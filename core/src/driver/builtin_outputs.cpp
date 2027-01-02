// Akao Sequencer — the built-in OUTPUT drivers.
//
// v1 ships the FF7 writer (VERSION_1_0) plus the FF8 (VERSION_3_1) and FF9 (VERSION_3_2) writers added by
// the V3.x encoder round (docs/83 Sections 5-6), and the FF4/FF5/FF6 writers (AKAO SNES V1/V3/V4) added
// by the SPC-output round (docs/87). The FF7 writer is a genuine adapter of the existing, byte-exact
// encoder: it produces the sequence block the caller patches into its host image, which is what
// `edit::exportSong` already did internally. The V3 writers are pure data writers: they call
// `codec::akao::mapEffects` (the FF7-model -> V3.x effect map) and then `codec::akao::encodeV3Song` (the
// shared FF8/FF9 sequence + collection writer), and hand back bytes only. The SNES writers go through
// `codec::snes::exportSnesSpc`, which copies the user's own unedited `.spc` and replaces only the song's
// bytes — the same rule as FF8/FF9: never emit Square's driver, always build on the user's container.
//
// THE IDS ARE STABLE (docs/83 Section 2 rule 2) and are what the export dialog and the settings file
// persist: "ff7", "ff8", "ff9", "ff4", "ff5", "ff6", "ct" (Chrono Trigger's V4-CT target) and "rd"
// (Radical Dreamers' V4-BSGAME target, docs/137) — an id is APPENDED, never renamed, which is why
// FF4/FF5/FF6 keep the ids they shipped with.
#include "akseq/driver/registry.h"

#include "it_drivers.h"  // the Impulse Tracker (.it) adapters (docs/138)
#include "akseq/driver/genesis_drivers.h"  // VGM/VGZ output targets and the VGM input adapter
#include "akseq/codec/n64/n64_output.h"  // the N64 MML writers (docs/165-170)

#include "akseq/codec/akao/akao_encode.h"
#include "akseq/codec/akao/akao_effect_map.h"
#include "akseq/codec/akao/akao_ff8_import.h"
#include "akseq/codec/akao/akao_v3_encode.h"
#include "akseq/codec/ps2/square_ps2_export.h"  // the ffx PSF2 writer (docs/122 §122.2.8)
#include "akseq/codec/snes/snes_spc.h"
#include "akseq/codec/snes/ninspc_spc_encode.h"
#include "akseq/codec/snes/sd2_suzuki_spc_encode.h"
#include "akseq/codec/snes/suzuki_spc_encode.h"
#include "akseq/codec/snes/lufia_spc_encode.h"
#include "akseq/codec/snes/snes_export_base.h"  // which supplied base (if any) the caller handed us
#include "akseq/play/akao_bank.h"
#include "akseq/play/ps1_sample_transcode.h"
#include "akseq/play/snes_sample_transplant.h"
#include "akseq/play/streamed_sample_animation.h"
#include "akseq/play/target_bake.h"
#include "akseq/psf/psf_file.h"  // FfxOutputDriver::canEncode parses the user's ffx.psf2lib

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <exception>
#include <string>
#include <utility>
#include <algorithm>
#include <vector>
#if defined(_WIN32)
#include <process.h>
#include <windows.h>
#else
#include <pthread.h>
#include <thread>
#endif

namespace akseq::driver {
namespace {

// FF9's measured text geometry (docs/69 Section 2): the sequence block is at text 0xF0000 and the
// collection at text 0x110000, so the driver base the encoder needs is the first 0xF0000 text bytes.
constexpr std::size_t kFf9BaseTextBytes = 0xF0000;
// The measured FF8 song-collection SPU destination (docs/62 Section 6.1: 0x2B000 for all 86 songs) and
// FF9's measured default (docs/72 Section 1: 0x3100 in 106/108 documents).
constexpr std::uint32_t kFf8CollectionSpuDest = 0x2B000;
constexpr std::uint32_t kFf9CollectionSpuDest = 0x3100;


class Ff7OutputDriver final : public OutputDriver {
 public:
  [[nodiscard]] std::string_view id() const noexcept override { return "ff7"; }
  [[nodiscard]] config::AkaoVersion version() const noexcept override {
    return config::AkaoVersion::V1_0;
  }
  [[nodiscard]] config::ChannelAllocation allocation() const noexcept override {
    return config::ChannelAllocation::OneToOne;
  }
  [[nodiscard]] bool wantsDriverBase() const noexcept override { return false; }

  [[nodiscard]] bool canEncode(const OutputRequest& request) const noexcept override {
    // The FF7 writer speaks the FF7 model: AKAO opcodes only. A NES-source model carries source bytes
    // (`Sequence::driver == Nes`) and has to be converted first (docs/39); refusing is the honest answer.
    return request.sequence != nullptr &&
           request.sequence->driver == codec::akao::SourceDriver::Akao;
  }

  [[nodiscard]] base::Result<OutputResult> encode(const OutputRequest& request) const override {
    OutputResult result;
    if (!canEncode(request)) {
      result.report.diagnostics.emplace_back(
          "FF7 output: the model carries non-AKAO source opcodes; convert the song first");
      return {.value = std::move(result), .error = {.code = base::Code::UnsupportedValue,
                                                    .detail = "non-AKAO source opcodes"}};
    }
    // An image-less model (an import) needs its byte layout before `encode` can check it: the caller
    // normally hands one over already laid out; deriving it here keeps the driver usable on its own.
    codec::akao::Sequence laidOut;
    const codec::akao::Sequence* toEncode = request.sequence;
    if (request.sequence->length == 0) {
      laidOut = *request.sequence;
      codec::akao::layoutImageLessSequence(laidOut);
      toEncode = &laidOut;
    }
    // THE NOISE KEY ZONES (docs/172 section 6): a bank whose streamed-noise row carries the plan's
    // three pitch zones names them with `0xA1` ProgramChanges, because the FF7 driver's 128-record
    // table IS its multi-zone mechanism -- each zone row is its own record with its own base-pitch
    // table over the SAME sample bytes. The host-image export path (edit::exportSong) reaches this
    // encode for its sequence bytes, so the zone events ride along without the shell changing. The
    // pass is idempotent (a second run emits nothing), so a caller that already baked the zones (the
    // PSF writer's pre-fit pass) does not double-write.
    codec::akao::Sequence zoned;
    if (request.bank != nullptr && !request.bank->noiseKeySplits.empty()) {
      zoned = play::bakeNoiseKeyZonesIntoSequence(*toEncode, *request.bank,
                                                  &result.report.diagnostics);
      toEncode = &zoned;
    }
    auto encoded = codec::akao::encode(*toEncode);
    if (!encoded.ok()) {
      result.report.diagnostics.emplace_back("FF7 output: encode failed: " + encoded.error.detail);
      return {.value = std::move(result), .error = encoded.error};
    }
    result.form = OutputForm::SequenceBlock;
    result.bytes = std::move(encoded.value);
    // The FF7 target's vocabulary IS the model's vocabulary, so every event is an identity write.
    for (const auto& track : request.sequence->tracks) result.report.identity += static_cast<int>(track.events.size());
    return {.value = std::move(result), .error = {}};
  }
};

// The two checks both V3.x writers share. They are deliberately separate from `canEncode` so the
// failure diagnostic can name the missing piece instead of a generic refusal.
struct V3Readiness {
  bool ok = false;
  std::string reason;
};

V3Readiness v3Readiness(const OutputRequest& request) {
  if (request.sequence == nullptr) {
    return {false, "no sequence was supplied"};
  }
  if (request.sequence->driver != codec::akao::SourceDriver::Akao) {
    return {false,
            "the model carries non-AKAO source opcodes; convert the song before exporting it to a "
            "V3.x driver"};
  }
  if (request.bank == nullptr || request.bank->articulations.empty()) {
    return {false, "the target needs a sample bank, and the song has none"};
  }
  return {true, {}};
}

// Copy the effect-map accounting into the output contract the export dialog reads.
void fillReport(const codec::akao::EffectMapReport& mapped, OutputReport& report) {
  report.identity = mapped.identity;
  report.relocated = mapped.relocated;
  report.converted = mapped.converted;
  report.approximated = mapped.approximated;
  report.dropped = mapped.dropped;
  report.diagnostics.insert(report.diagnostics.end(), mapped.diagnostics.begin(),
                            mapped.diagnostics.end());
}

// =============================================================================
// FF8 (VERSION_3_1) — a per-song MiniPSF overlay, `_lib=ff8.psflib`
// =============================================================================
class Ff8OutputDriver final : public OutputDriver {
 public:
  [[nodiscard]] std::string_view id() const noexcept override { return "ff8"; }
  [[nodiscard]] config::AkaoVersion version() const noexcept override {
    return config::AkaoVersion::V3_1;
  }
  [[nodiscard]] config::ChannelAllocation allocation() const noexcept override {
    return config::ChannelAllocation::LowestPriority;
  }
  [[nodiscard]] bool wantsDriverBase() const noexcept override { return true; }

  [[nodiscard]] bool canEncode(const OutputRequest& request) const noexcept override {
    if (!v3Readiness(request).ok) return false;
    if (request.bank->samples.empty()) return false;
    // The user's own flattened FF8 container (the psflib/applied base). The marker check is the same
    // structural predicate the FF8 input driver uses; the app never embeds or emits the driver.
    return !request.driverBase.empty() && codec::akao::looksLikeFf8Image(request.driverBase);
  }

  [[nodiscard]] base::Result<OutputResult> encode(const OutputRequest& request) const override {
    OutputResult result;
    const V3Readiness readiness = v3Readiness(request);
    if (!readiness.ok) {
      result.report.diagnostics.push_back("FF8 output: " + readiness.reason);
      return {.value = std::move(result),
              .error = {.code = base::Code::UnsupportedValue, .detail = readiness.reason}};
    }
    if (!canEncode(request)) {
      const std::string reason =
          "FF8 output needs the user's flattened ff8.psflib as the driver base (the container that "
          "carries the V3.1 driver); none was supplied or it does not carry the FF8 boot patch";
      result.report.diagnostics.push_back(reason);
      return {.value = std::move(result),
              .error = {.code = base::Code::UnsupportedValue, .detail = reason}};
    }

    codec::akao::V3EncodeOptions options;
    options.version = config::AkaoVersion::V3_1;
    options.form = codec::akao::V3Form::Ff8Overlay;
    options.sequenceId = request.sequence->id == 0 ? 1 : request.sequence->id;
    options.reverbType = request.sequence->reverbType == 0 ? 4 : request.sequence->reverbType;
    options.collectionId = options.sequenceId;  // docs/62 Section 3: the sample-set id is the id
    options.spuDest = kFf8CollectionSpuDest;
    options.startArt = 64;  // FF8 song collection arts occupy [64, 128); 0..63 are driver collections 0 & 5
    options.masterVolume = 127;
    options.trimTrailingZeroBlocks = true;

    codec::akao::MappedSequence mapped =
        codec::akao::mapEffects(*request.sequence, config::AkaoVersion::V3_1, request.bank);
    fillReport(mapped.report, result.report);

    // THE USER'S TRADE FOR A PLAYSTATION TARGET (the user, 2026-10-22: "On PS1 and PS2 though it should
    // be used as a sample that eats the aram budget"). No driver-side streaming exists on the
    // PlayStation, so the exported collection carries the backup noise as a REAL sample: the whole
    // reference recording, looped at the measured long loop point, its bytes charged to the ARAM
    // profile. The plan's bank is what is written; its report lines state the trade and the charge.
    const play::StreamedSampleExportPlan streamedPlan = play::buildStreamedSampleExportPlan(
        *request.bank, play::StreamedSampleExportTarget::PlayStation1);

    auto encoded = codec::akao::encodeV3Song(mapped.sequence, streamedPlan.bank, options);
    if (!encoded.ok()) {
      result.report.diagnostics.push_back("FF8 output: " + encoded.error.detail);
      return {.value = std::move(result), .error = encoded.error};
    }
    result.form = OutputForm::Overlay;
    result.libraryName = "ff8.psflib";
    result.bytes = std::move(encoded.value.bytes);
    for (const std::string& line : encoded.value.diagnostics) {
      result.report.diagnostics.push_back(line);
    }
    result.report.diagnostics.push_back(
        "FF8 overlay: sequence block " + std::to_string(encoded.value.sequence.bytes.size()) +
            " byte(s), collection at overlay offset " +
            std::to_string(encoded.value.collectionOffset) + ", " +
            std::to_string(encoded.value.collection.arts) + " art(s), " +
            std::to_string(encoded.value.collection.sampleSize) + " sample byte(s); place it in a " +
            "MiniPSF with _lib=ff8.psflib");
    for (const std::string& line : streamedPlan.report) {
      result.report.diagnostics.push_back(line);
    }
    return {.value = std::move(result), .error = {}};
  }
};

// =============================================================================
// FF9 (VERSION_3_2) — a text tail the caller prefixes with the user's 0xF0000-byte base
// =============================================================================
class Ff9OutputDriver final : public OutputDriver {
 public:
  [[nodiscard]] std::string_view id() const noexcept override { return "ff9"; }
  [[nodiscard]] config::AkaoVersion version() const noexcept override {
    return config::AkaoVersion::V3_2;
  }
  [[nodiscard]] config::ChannelAllocation allocation() const noexcept override {
    return config::ChannelAllocation::LowestPriority;
  }
  [[nodiscard]] bool wantsDriverBase() const noexcept override { return true; }

  [[nodiscard]] bool canEncode(const OutputRequest& request) const noexcept override {
    if (!v3Readiness(request).ok) return false;
    if (request.bank->samples.empty()) return false;
    // The prefix's own content cannot be validated structurally (it carries no magic; the two AKAO
    // structures live at text 0xF0000 and 0x110000, docs/69 Section 8), so the driver's job is to
    // require the right SPAN and let the caller validate the template it extracted it from.
    return request.driverBase.size() >= kFf9BaseTextBytes;
  }

  [[nodiscard]] base::Result<OutputResult> encode(const OutputRequest& request) const override {
    OutputResult result;
    const V3Readiness readiness = v3Readiness(request);
    if (!readiness.ok) {
      result.report.diagnostics.push_back("FF9 output: " + readiness.reason);
      return {.value = std::move(result),
              .error = {.code = base::Code::UnsupportedValue, .detail = readiness.reason}};
    }
    if (!canEncode(request)) {
      const std::string reason =
          "FF9 output needs the user's own driver base: the first 0xF0000 text bytes of a flattened "
          "FF9 document (psfinfo --ff9-extract-base); the base supplied is " +
          std::to_string(request.driverBase.size()) + " byte(s)";
      result.report.diagnostics.push_back(reason);
      return {.value = std::move(result),
              .error = {.code = base::Code::UnsupportedValue, .detail = reason}};
    }

    codec::akao::V3EncodeOptions options;
    options.version = config::AkaoVersion::V3_2;
    options.form = codec::akao::V3Form::Ff9TextTail;
    options.sequenceId = request.sequence->id == 0 ? 1 : request.sequence->id;
    options.reverbType = request.sequence->reverbType == 0 ? 4 : request.sequence->reverbType;
    options.collectionId = 0;
    options.spuDest = kFf9CollectionSpuDest;
    options.startArt = 0;
    options.masterVolume = 127;
    // THE MEASURED BASE RULE (docs/109 Section 7). The FF9 output is laid over the user's own driver
    // prefix, and each FF9 document's pruned image executes/renders only what its own song needed: a
    // converted song's vibrato can render flat, or a command byte can desynchronise that image. The
    // measured capability of this exact prefix drives the map's translation/drop/refusal so a silence
    // is never exported silently.
    const codec::akao::V3DriverCapabilities capabilities =
        codec::akao::capabilitiesOfBase(request.driverBase);
    options.driverCapabilities = &capabilities;
    if (!capabilities.known) {
      result.report.diagnostics.push_back(
          "FF9 base capability: the driver prefix is not one of the measured corpus documents; its "
          "command and LFO-form support cannot be verified, so the export is written unchanged (the "
          "modulation may render flat). Measured bases are listed in docs/109.");
    }

    codec::akao::MappedSequence mapped =
        codec::akao::mapEffects(*request.sequence, config::AkaoVersion::V3_2, request.bank);
    fillReport(mapped.report, result.report);

    // THE USER'S TRADE FOR A PLAYSTATION TARGET: the same target-aware plan as FF8 -- the backup noise
    // becomes a REAL looping sample with its measured long loop point, charged to the ARAM profile.
    const play::StreamedSampleExportPlan streamedPlan = play::buildStreamedSampleExportPlan(
        *request.bank, play::StreamedSampleExportTarget::PlayStation1);

    auto encoded = codec::akao::encodeV3Song(mapped.sequence, streamedPlan.bank, options);
    if (!encoded.ok()) {
      result.report.diagnostics.push_back("FF9 output: " + encoded.error.detail);
      return {.value = std::move(result), .error = encoded.error};
    }
    result.form = OutputForm::TextImage;
    result.bytes = std::move(encoded.value.bytes);
    for (const std::string& line : encoded.value.diagnostics) {
      result.report.diagnostics.push_back(line);
    }
    if (encoded.value.translatedModulatorForms != 0 ||
        encoded.value.droppedModulatorEvents != 0) {
      result.report.diagnostics.push_back(
          "FF9 base capability: " + std::to_string(encoded.value.translatedModulatorForms) +
          " modulator form(s) translated to a form the base renders, " +
          std::to_string(encoded.value.droppedModulatorEvents) +
          " modulator event(s) dropped because no form of their class is audible on this base");
    }
    result.report.diagnostics.push_back(
        "FF9 text tail: " + std::to_string(result.bytes.size()) +
            " byte(s); the caller prepends the first " + std::to_string(kFf9BaseTextBytes) +
            " byte(s) of the driver base and wraps the PSF header; " +
            std::to_string(encoded.value.collection.arts) + " art(s), " +
            std::to_string(encoded.value.collection.sampleSize) + " sample byte(s)");
    // THE USER'S TRADE FOR A PLAYSTATION TARGET (docs/94 section 6D4): no in-sample animator exists on
    // the PlayStation, so a driver-streamed row is written as the real looping sample the target-aware
    // plan adds (or, with no such row, the bank's own sample bytes) -- and the plan's report states the
    // trade and the ARAM charge.
    for (const std::string& line : streamedPlan.report) {
      result.report.diagnostics.push_back(line);
    }
    return {.value = std::move(result), .error = {}};
  }
};

// =============================================================================
// FF4 / FF5 / FF6 (AKAO SNES V1 / V3 / V4) — a complete .spc built on the user's own unedited driver
// =============================================================================
//
// THE USER'S RULE (2026-10-18): "enable FF4 5 and 6 as output drivers, when SPCs are exported when those
// drivers are used, they follow the unedited driver." So these writers are the SNES family's version of
// FF8/FF9's data-only export: the caller supplies the user's own `.spc` snapshot of the same game
// (`OutputRequest::driverBase`), and the encoder in `codec::snes::exportSnesSpc` copies that snapshot's
// driver, tables, sample bank and PC/register state and replaces only the song's own ARAM bytes, its
// track pointers and the S-DSP echo registers. The app never emits, embeds or redistributes the driver.
//
// THE THREE IDS ARE STABLE like every other driver id ("ff4", "ff5", "ff6"), the versions are the SNES
// enum family (`SnesV1`/`SnesV3`/`SnesV4`, docs/44 §1), and the allocation is `OneToOne`: the S-DSP has
// eight voices and the V1/V3/V4 drivers map track N onto voice N (docs/77 §3.8) — the lowest-priority
// allocator is FF8/FF9's, not this family's.
struct SnesReadiness {
  bool ok = false;
  std::string reason;
};

SnesReadiness snesReadiness(const OutputRequest& request) {
  if (request.sequence == nullptr) {
    return {false, "no sequence was supplied"};
  }
  if (request.sequence->driver != codec::akao::SourceDriver::Akao) {
    return {false,
            "the model carries non-AKAO source opcodes; convert the song before exporting it to a SNES "
            "driver"};
  }
  if (request.driverBase.empty()) {
    return {false,
            "the target follows the user's own unedited .spc snapshot: no driver base was supplied (the "
            "loaded document, or a file the user chose, is the driver)"};
  }
  return {true, {}};
}

// One encode body for the three SNES drivers: they differ only in the id/version they carry and in the
// encoder they dispatch to (the ids are the registry's API, docs/83 §2 rule 2). Runs on the deep-stack worker
// `encodeSnesSnapshot` provides (see below).
base::Result<OutputResult> encodeSnesSnapshotBody(const OutputRequest& request, std::string_view driverId,
                                                  OutputForm form) {
  OutputResult result;
  const SnesReadiness readiness = snesReadiness(request);
  if (!readiness.ok) {
    result.report.diagnostics.push_back(std::string(driverId) + " output: " + readiness.reason);
    return {.value = std::move(result),
            .error = {.code = base::Code::UnsupportedValue, .detail = readiness.reason}};
  }
  // The cheap structural check belongs here so the export dialog's failure is a message rather than a
  // mid-write surprise (docs/84 §3 `canEncode`). The game-specific probe runs inside the encoder, which
  // is the only code that knows what each driver's ARAM looks like.
  auto base = codec::snes::SpcSnapshot::fromBytes(request.driverBase);
  if (!base.ok()) {
    result.report.diagnostics.push_back(std::string(driverId) + " output: " + base.error.detail);
    return {.value = std::move(result), .error = base.error};
  }

  // BAKE A FOREIGN MODEL FOR THIS DRIVER BEFORE WRITING IT. The user, 2026-10-19: converting FF7 999 to
  // FF5/FF6 and exporting lost the drums, because the writer received the unbaked model and the SNES
  // encoders drop the drum-mode markers they cannot express. Playback already bakes (`Playback::load`); the
  // exporter must run the SAME rule set or the sequencer and the file disagree. The bank passed to the bake
  // is the one the caller is using; when that bank carries no percussion rows for the target (the FF7
  // project bank after a plain conversion), a target bank is built from the supplied snapshot and the bake
  // is retried with it, so the drum hits land on the game's own kit rows.
  codec::akao::Sequence bakedStorage;
  const codec::akao::Sequence* toWrite = request.sequence;
  // THE BAKE'S OWN BANK, when it produced one: the FF4 GAIN bake returns a COPY whose articulation records
  // differ from the input bank's. The PS1 -> SNES transcode must read the same articulations playback/export
  // just baked, so this is hoisted out of the bake block rather than re-derived from `request.bank`.
  std::shared_ptr<const play::AkaoBank> bakedBank;
  const auto nonOwning = [](const play::AkaoBank* bank) {
    return std::shared_ptr<const play::AkaoBank>(bank, [](const play::AkaoBank*) {});
  };
  if (!request.sourceDriverId.empty() && request.sourceDriverId != driverId) {
    play::TargetBakeResult baked =
        play::bakeForTargetDriver(*request.sequence, nonOwning(request.bank), driverId,
                                request.sourceDriverId);
    std::shared_ptr<const play::AkaoBank> fallbackBank;
    if (baked.report.baked && baked.report.drumHitsBaked == 0 &&
        baked.report.drumHitsUnmapped > 0) {
      fallbackBank = play::buildSnesAutoBankForImport({}, request.driverBase);
      if (fallbackBank != nullptr && !fallbackBank->empty()) {
        play::TargetBakeResult retried =
            play::bakeForTargetDriver(*request.sequence, fallbackBank, driverId, request.sourceDriverId);
        if (retried.report.baked && retried.report.drumHitsBaked > baked.report.drumHitsBaked) {
          baked = std::move(retried);
        }
      }
    }
    if (baked.report.baked) {
      char bakeLine[320];
      std::snprintf(bakeLine, sizeof(bakeLine),
                    "%s output: baked the model for this driver - %d drum hit(s) as notes (%d unmapped), "
                    "%d slur(s)->pitch, %d legato dropped, %d ADSR field(s) folded, %d tremolo->volume, "
                    "%d event(s) dropped",
                    std::string(driverId).c_str(), baked.report.drumHitsBaked,
                    baked.report.drumHitsUnmapped, baked.report.slursToPitchShift,
                    baked.report.legatoDropped, baked.report.adsrEventsBaked,
                    baked.report.tremoloBakedToVolume, baked.report.droppedEvents);
      result.report.diagnostics.push_back(bakeLine);
      for (const std::string& line : baked.report.diagnostics) {
        result.report.diagnostics.push_back("bake: " + line);
      }
      bakedStorage = std::move(baked.sequence);
      toWrite = &bakedStorage;
      if (baked.bank != nullptr) bakedBank = baked.bank;
    }
  }

  codec::snes::SpcExportOptions options;
  options.title = request.title;
  options.programMap = request.programMap;
  // DID THE CALLER HAND US 8CETRA'S OWN SUPPLIED REFERENCE SNAPSHOT? The shell falls back to
  // `suppliedSnesExportBase(driverId)` when it has no better base; that image is ONE song's capture, so the
  // driver tables that are per-song rather than global (CT's `$1F80` envelope pairs and `$F120` kit) are
  // that capture's. The encoder cannot tell by itself where the bytes came from, so the driver — which
  // knows both spans — answers, and the export report names the limitation instead of hiding it.
  {
    const std::span<const std::uint8_t> supplied =
        codec::snes::suppliedSnesExportBase(driverId);
    options.baseIsSuppliedReference =
        !supplied.empty() && supplied.size() == request.driverBase.size() &&
        std::equal(supplied.begin(), supplied.end(), request.driverBase.begin());
  }
  // THE BASE THE WRITER GETS: the caller's own snapshot, byte for byte, unless a CROSS-SNES export has to carry
  // the SOURCE game's used samples into it (below).
  std::span<const std::uint8_t> baseForWriter = request.driverBase;

  // ---- PS1 -> SNES: THE FILE'S PROGRAM OPERANDS MUST NAME THE TARGET SNAPSHOT'S OWN SAMPLE SLOTS -----------
  //
  // The user's conversion rule for PlayStation sources: "if I import an FF7 song into FF4, I expect the FF4
  // samples to be playing" -- the TARGET game's bank, through the mapping modal. Playback already resolves that
  // bank (`Playback::load` + `AkaoBank::articulationForProgram`), but the exported `.spc` keeps the SUPPLIED
  // TARGET SNAPSHOT's sample bank while the SNES writers copy the MODEL's program number into the driver's
  // operand byte. An FF7 program number is not a DIR slot, so the file addressed resident boot samples -- the
  // user's "the exported SPC is jumbled" half of bug 3. Here the model's programs are translated to the slots of
  // the target snapshot's own directory through the same bank the Player sounds:
  //     program -> AkaoBank::articulationForProgram(program) -> AkaoArticulation::sourceDirSlot
  // `sourceDirSlot` is 0xFFFF for a bank built from a cartridge alone (no snapshot directory was ever read), and
  // such a program is NAMED in the diagnostics rather than guessed at -- the writer then falls back to the
  // model's own operand for it, and the export report says how many that was.
  //
  // FOR FF4 the operand IS the DIR index (0x40..0x4F for the song window), which is what makes the "operand(s)
  // below 0x40 select a resident boot sample" warning disappear; for FF5/FF6 the operand is the SRCN/slot, the
  // same number `sourceDirSlot` records.
  const auto isSnesDriverId = [](std::string_view id) {
    // "ct" AND "rd" ARE THE FOURTH AND FIFTH SNES WRITER IDS: Chrono Trigger's V4-CT target and Radical
    // Dreamers' V4-BSGAME target. Both share the V4 encoder (and the S-DSP's eight voices / 64 KiB ARAM
    // model) with FF6, and both must be named here so the cross-SNES and PS1 -> SNES sample routes
    // recognise them as Super Famicom targets rather than treating them as PSX ones.
    return id == "ff4" || id == "ff5" || id == "ff6" || id == "ct" || id == "rd";
  };
  const auto isAnySnesSourceId = [&isSnesDriverId](std::string_view id) {
    return isSnesDriverId(id) || config::isSnesWriterDriverId(id) || id == "smas" || id == "mmx1" ||
           id == "mmx2" || id == "mmx3" || id == "capcomv3" || id == "konamisnes" ||
           id == "konaminspc" || id == "snesmod" || id == "ctpsx";
  };

  // ---- PS1 -> SNES CONVERT: THE USED SOURCE SAMPLES, ENCODED AS BRR INTO THE TARGET SNAPSHOT --------------
  //
  // THE USER'S CONVERSION RULE (2026-10-19): an FF7 song converted to FF4 must play/export "with FF7 SAMPLES
  // through the FF4 driver" - "the only samples exported to SPC should be the ones used in the song and ONLY
  // them". So when the caller sets `transcodeSourceSamples`, the exported snapshot carries the USED PS1
  // samples decoded/resampled/encoded as BRR; it does NOT keep the target game's library, and the legacy
  // block below (which maps model programs onto the TARGET SNAPSHOT's own DIR slots) must not run.
  // `play::transcodePs1SamplesToBrr` writes the payloads into free ARAM, re-points the target S-DSP
  // directory at them, zeroes every other assignable slot, and returns the program map the writer must use.
  // A transcode that cannot be done FAILS the export with its reason; falling back to the target's samples
  // is exactly the defect this route exists to prevent.
  const std::string sourceGame = request.sourceGameId.empty() ? request.sourceDriverId : request.sourceGameId;
  const auto residentNoiseBaseSlot = [](const play::AkaoBank& bank, std::size_t artIdx,
                                        std::string_view targetId) -> std::uint16_t {
    const int splitIdx = bank.noiseSplitIndexForArticulation(artIdx);
    if (splitIdx < 0 || static_cast<std::size_t>(splitIdx) >= bank.noiseKeySplits.size()) {
      return 0xFFFFu;
    }
    const play::AkaoBank::NoiseKeySplit& split =
        bank.noiseKeySplits[static_cast<std::size_t>(splitIdx)];
    if (split.baseArticulation < 0 ||
        static_cast<std::size_t>(split.baseArticulation) >= bank.articulations.size()) {
      return 0xFFFFu;
    }
    const std::uint16_t baseSlot =
        bank.articulations[static_cast<std::size_t>(split.baseArticulation)].sourceDirSlot;
    const std::uint16_t residentCount = (targetId == "ct") ? 9u : 8u;
    return (baseSlot != 0xFFFFu && baseSlot < residentCount) ? baseSlot : 0xFFFFu;
  };
  const auto allUsedProgramsHaveBrrOffsets =
      [&residentNoiseBaseSlot](const codec::akao::Sequence& seq, const play::AkaoBank* bank,
                               std::span<const std::uint8_t> image,
                               std::string_view allowResidentNoiseForTarget) -> bool {
    if (bank == nullptr || bank->articulations.empty() || image.empty()) return false;
    constexpr int kMaxSpcTracks = 8;
    const std::size_t tracks = std::min<std::size_t>(seq.tracks.size(),
                                                     static_cast<std::size_t>(kMaxSpcTracks));
    for (std::size_t t = 0; t < tracks; ++t) {
      int currentProgram = -1;
      for (const codec::akao::Event& event : seq.tracks[t].events) {
        if (event.opcode == 0xA1) {
          currentProgram = static_cast<int>(event.raw[0]);
          continue;
        }
        if (event.category != codec::akao::Category::Note || currentProgram < 0) continue;
        const std::size_t artIdx = bank->articulationForProgram(currentProgram);
        if (artIdx >= bank->articulations.size()) return false;
        const play::AkaoArticulation& art = bank->articulations[artIdx];
        if (art.sourceBrrOffset == 0 || art.sourceBrrBytes < 18u) {
          if (!allowResidentNoiseForTarget.empty() &&
              residentNoiseBaseSlot(*bank, artIdx, allowResidentNoiseForTarget) != 0xFFFFu) {
            continue;
          }
          return false;
        }
        if (static_cast<std::uint64_t>(art.sourceBrrOffset) + art.sourceBrrBytes > image.size()) {
          return false;
        }
      }
    }
    return true;
  };
  const auto allUsedProgramsHaveDirSlots =
      [&residentNoiseBaseSlot](const codec::akao::Sequence& seq, const play::AkaoBank* bank,
                               std::string_view targetId) -> bool {
    if (bank == nullptr || bank->articulations.empty()) return false;
    constexpr int kMaxSpcTracks = 8;
    const std::size_t tracks = std::min<std::size_t>(seq.tracks.size(),
                                                     static_cast<std::size_t>(kMaxSpcTracks));
    for (std::size_t t = 0; t < tracks; ++t) {
      for (const codec::akao::Event& event : seq.tracks[t].events) {
        if (event.opcode != 0xA1) continue;
        const std::size_t artIdx = bank->articulationForProgram(static_cast<int>(event.raw[0]));
        if (artIdx >= bank->articulations.size()) return false;
        if (bank->articulations[artIdx].sourceDirSlot == 0xFFFFu &&
            residentNoiseBaseSlot(*bank, artIdx, targetId) == 0xFFFFu) {
          return false;
        }
      }
    }
    return true;
  };
  const bool targetSupportsTransplant = isSnesDriverId(driverId);
  const bool arrangedTargetTransplant =
      request.arrangedTargetBank && targetSupportsTransplant && !request.sourceSampleImage.empty() &&
      sourceGame == driverId && request.bank != nullptr &&
      allUsedProgramsHaveBrrOffsets(*toWrite, request.bank, request.sourceSampleImage, driverId);
  const bool arrangedNeedsTranscode =
      request.arrangedTargetBank && targetSupportsTransplant && !arrangedTargetTransplant &&
      request.bank != nullptr && !request.bank->articulations.empty() &&
      (!request.sourceSampleImage.empty() ||
       !allUsedProgramsHaveDirSlots(*toWrite, request.bank, driverId));
  const bool crossSnesCandidate =
      !request.arrangedTargetBank && targetSupportsTransplant &&
      isAnySnesSourceId(request.sourceDriverId) && request.sourceDriverId != driverId;
  const bool crossSnesCanTransplant =
      crossSnesCandidate && !request.sourceSampleImage.empty() &&
      (isSnesDriverId(request.sourceDriverId) ||
       allUsedProgramsHaveBrrOffsets(*toWrite, request.bank, request.sourceSampleImage, {}));
  const bool crossSnesNeedsTranscode =
      crossSnesCandidate && !crossSnesCanTransplant &&
      request.bank != nullptr && !request.bank->articulations.empty();
  std::vector<std::uint8_t> transcodedBase;  // outlives `baseForWriter` only inside this call
  bool transcodedNow = false;
  if ((request.transcodeSourceSamples && targetSupportsTransplant && !crossSnesCanTransplant) ||
      arrangedNeedsTranscode || crossSnesNeedsTranscode) {
    // THE BANK THE BAKE PRODUCED IS AUTHORITATIVE when there is one: the FF4 GAIN bake returns a copy whose
    // articulation records differ from the input bank's while sharing its sample addresses, so the
    // transcoder must read the BAKED articulations (their spuStart/spuLoop/envelope are what the exported
    // song plays).
    const play::AkaoBank* transcodeBank = bakedBank ? bakedBank.get() : request.bank;
    if (transcodeBank == nullptr || transcodeBank->articulations.empty()) {
      const std::string reason = std::string(driverId) +
                                 " output: PS1 -> SNES Convert was requested but no source sample bank was "
                                 "supplied, so the used PS1 samples cannot be encoded; refusing rather than "
                                 "writing the target game's samples";
      result.report.diagnostics.push_back(reason);
      return {.value = std::move(result),
              .error = {.code = base::Code::UnsupportedValue, .detail = reason}};
    }
    play::Ps1TranscodeOptions transcodeOptions;
    transcodeOptions.targetDriverId = driverId;
    transcodeOptions.targetBaseSpc = request.driverBase;
    transcodeOptions.sourceBank = transcodeBank;
    transcodeOptions.sequence = toWrite;  // the BAKED model: its ProgramChange operands are what is written
    transcodeOptions.programMap = request.programMap;
    constexpr int kMaxSpcTracks = 8;  // the S-DSP's voices, the same bound the writers use
    transcodeOptions.maxTracks = kMaxSpcTracks;
    play::Ps1TranscodeResult transcoded = play::transcodePs1SamplesToBrr(transcodeOptions);
    if (!transcoded.ok()) {
      const std::string reason = std::string(driverId) + " output: " + transcoded.error;
      result.report.diagnostics.push_back(reason);
      return {.value = std::move(result),
              .error = {.code = base::Code::UnsupportedValue, .detail = reason}};
    }
    transcodedBase = std::move(transcoded.baseSpc);
    const bool writeTranscodeTables = arrangedNeedsTranscode || crossSnesNeedsTranscode ||
                                      driverId == "ct" || driverId == "rd";
    if (writeTranscodeTables && transcodedBase.size() >= codec::snes::kSpcSnapshotSize) {
      constexpr std::size_t kAramBase = 0x100u;
      for (const auto& [program, slot] : transcoded.programMap) {
        if (slot < 0) continue;
        std::uint16_t tune = 0x0000u;
        std::uint8_t adsr1 = 0xFFu;
        std::uint8_t adsr2 = 0xE0u;
        for (const play::Ps1BrrSample& s : transcoded.samples) {
          if (s.targetSlot == slot && s.hasTuningWord) {
            tune = s.tuningWord;
            break;
          }
        }
        const std::size_t artIdx = transcodeBank->articulationForProgram(program);
        if (artIdx < transcodeBank->articulations.size()) {
          const play::AkaoArticulation& art = transcodeBank->articulations[artIdx];
          if (arrangedNeedsTranscode && art.hasSourceTuningWord) tune = art.sourceTuningWord;
          if (art.hasSourceAdsr) {
            adsr1 = art.sourceAdsr1;
            adsr2 = art.sourceAdsr2;
          }
        }
        if (driverId == "ff6" && slot < 64) {
          const std::size_t tuneAt = kAramBase + 0x1A00u + 2u * static_cast<std::size_t>(slot);
          transcodedBase[tuneAt] = static_cast<std::uint8_t>(tune & 0xFFu);
          transcodedBase[tuneAt + 1u] = static_cast<std::uint8_t>((tune >> 8) & 0xFFu);
          const std::size_t adsrAt = kAramBase + 0x1A80u + 2u * static_cast<std::size_t>(slot);
          transcodedBase[adsrAt] = adsr1;
          transcodedBase[adsrAt + 1u] = adsr2;
        } else if (driverId == "ff4" && arrangedNeedsTranscode && slot < 256) {
          transcodedBase[kAramBase + 0xFF00u + static_cast<std::size_t>(slot)] =
              static_cast<std::uint8_t>(tune & 0xFFu);
        } else if (driverId == "ff5" && slot < 64) {
          const std::size_t tuneAt = kAramBase + 0x1A00u + 2u * static_cast<std::size_t>(slot);
          transcodedBase[tuneAt] = static_cast<std::uint8_t>(tune & 0xFFu);
          transcodedBase[tuneAt + 1u] = static_cast<std::uint8_t>((tune >> 8) & 0xFFu);
          if (slot >= 32 && slot <= 41) {
            const std::size_t adsrAt = kAramBase + 0x1AC0u + 2u * static_cast<std::size_t>(slot - 32);
            transcodedBase[adsrAt] = adsr1;
            transcodedBase[adsrAt + 1u] = adsr2;
          }
        } else if (driverId == "ct" && slot < 64) {
          const std::size_t tuneAt = kAramBase + 0x1F00u + 2u * static_cast<std::size_t>(slot);
          transcodedBase[tuneAt] = static_cast<std::uint8_t>(tune & 0xFFu);
          transcodedBase[tuneAt + 1u] = static_cast<std::uint8_t>((tune >> 8) & 0xFFu);
          const std::size_t adsrAt = kAramBase + 0x1F80u + 2u * static_cast<std::size_t>(slot);
          transcodedBase[adsrAt] = adsr1;
          transcodedBase[adsrAt + 1u] = adsr2;
        } else if (driverId == "rd" && slot < 64) {
          const std::size_t tuneAt = kAramBase + 0x2300u + 2u * static_cast<std::size_t>(slot);
          transcodedBase[tuneAt] = static_cast<std::uint8_t>(tune & 0xFFu);
          transcodedBase[tuneAt + 1u] = static_cast<std::uint8_t>((tune >> 8) & 0xFFu);
          const std::size_t adsrAt = kAramBase + 0x2380u + 2u * static_cast<std::size_t>(slot);
          transcodedBase[adsrAt] = adsr1;
          transcodedBase[adsrAt + 1u] = adsr2;
        }
      }
    }
    for (const std::string& line : transcoded.diagnostics) {
      result.report.diagnostics.push_back(line);
    }
    options.programMap = transcoded.programMap;
    baseForWriter = std::span<const std::uint8_t>(transcodedBase);
    transcodedNow = true;
  }

  const bool ps1ToSnesExport =
      !transcodedNow && !request.transcodeSourceSamples && request.sourceSampleImage.empty() &&
      isSnesDriverId(driverId) && (request.arrangedTargetBank || !isSnesDriverId(request.sourceDriverId)) &&
      request.bank != nullptr && !request.bank->articulations.empty();
  if (ps1ToSnesExport) {
    constexpr int kMaxSpcTracks = 8;  // the S-DSP's voices, the same bound the writers use
    std::vector<int> programs;
    const std::size_t tracks = std::min<std::size_t>(toWrite->tracks.size(),
                                                     static_cast<std::size_t>(kMaxSpcTracks));
    for (std::size_t track = 0; track < tracks; ++track) {
      for (const codec::akao::Event& event : toWrite->tracks[track].events) {
        if (event.opcode == 0xA1) programs.push_back(static_cast<int>(event.raw[0]));
      }
    }
    std::sort(programs.begin(), programs.end());
    programs.erase(std::unique(programs.begin(), programs.end()), programs.end());
    std::map<int, int> mappedPrograms = request.programMap;  // the caller's own entries win
    std::size_t translated = 0;
    std::string unknownPrograms;
    std::size_t unknownCount = 0;
    for (const int program : programs) {
      if (mappedPrograms.count(program) != 0) continue;
      const std::size_t articulation = request.bank->articulationForProgram(program);
      if (articulation >= request.bank->articulations.size()) {
        unknownPrograms += " " + std::to_string(program);
        ++unknownCount;
        continue;
      }
      std::uint16_t slot = request.bank->articulations[articulation].sourceDirSlot;
      if (slot == 0xFFFFu) {
        slot = residentNoiseBaseSlot(*request.bank, articulation, driverId);
      }
      if (slot == 0xFFFFu) {
        unknownPrograms += " " + std::to_string(program);
        ++unknownCount;
        continue;
      }
      mappedPrograms[program] = static_cast<int>(slot);
      ++translated;
    }
    options.programMap = mappedPrograms;
    if (!programs.empty()) {
      std::string line = std::string(driverId) + " output: PS1 -> SNES program map: " +
                         std::to_string(translated) +
                         " program(s) translated to the target snapshot's sample-directory slots";
      if (unknownCount > 0) {
        line += "; " + std::to_string(unknownCount) +
                " left unmapped (their articulation was not built from a snapshot, so no slot is recorded; "
                "the model's own operand is written for them):" + unknownPrograms;
      }
      result.report.diagnostics.push_back(std::move(line));
    }
  }

  // ---- THE SOURCE GAME'S USED SAMPLES, AS THEIR ORIGINAL BRR BYTES, CARRIED INTO THE TARGET SNAPSHOT ------
  //
  // The user's conversion rule of 2026-10-19: SNES -> a DIFFERENT SNES keeps the SOURCE game's sample set, so
  // the exported `.spc` must be the TARGET driver's snapshot carrying the source samples, not the target's own
  // library. `play::transplantSnesSamples` copies the used payloads verbatim (no BRR decode/re-encode),
  // re-points the target's S-DSP directory at them, and hands back the program map the writer must use so the
  // operands it emits address those directory entries. A transplant that cannot be done is REFUSED here rather
  // than falling back to the target's samples, because that fallback is the defect being fixed.
  //
  // TWO TRIGGERS, both the caller's, as the shell contract states:
  //
  //   * CROSS-SNES: a different SNES source driver, both ends on the SNES trio, and a source image to read.
  //   * SAME-GAME FROM A CARTRIDGE: source driver == target, a source image supplied, and it is a ROM. A ROM
  //     import has NO snapshot of its own song, so the base the writer gets (the supplied reference snapshot or
  //     a `--driver-base` file) belongs to a DIFFERENT song of the same game -- its sample bank is the wrong
  //     song's. That is the user's bug-3 identity half: "if the samples aren't modified, they shouldn't even be
  //     CHANGING the samples ... Only unique new samples should be used". The SAME-GAME `.spc` route (a song
  //     opened from its own snapshot, no source image) keeps the base bank byte for byte -- the
  //     `ff4_spc_export` / `ff4_free_space` / `ff4_sample_bytes` contract -- because there the base IS the
  //     song's document.
  // WHICH KIND OF IMAGE: the caller's label, or its own size when the label is empty (a `.spc` is 65,920 bytes,
  // every cartridge this family runs on is >= 1 MiB, so the two cannot be confused).
  const bool sourceImageIsRom =
      request.sourceSampleKind == "rom" ||
      (request.sourceSampleKind.empty() && request.sourceSampleImage.size() >= 0x100000u);
  const bool sameGameRomExport =
      !request.sourceSampleImage.empty() && isSnesDriverId(driverId) &&
      request.sourceDriverId == driverId &&
      (sourceImageIsRom ||
       request.sourceSampleImage.size() != request.driverBase.size() ||
       !std::equal(request.sourceSampleImage.begin(), request.sourceSampleImage.end(),
                   request.driverBase.begin()));
  std::vector<std::uint8_t> transplantedBase;  // outlives `baseForWriter` only inside this call
  if (!transcodedNow && (crossSnesCanTransplant || sameGameRomExport || arrangedTargetTransplant)) {
    play::SnesTransplantOptions transplantOptions;
    transplantOptions.targetDriverId = driverId;
    transplantOptions.sourceGameId = sourceGame;
    transplantOptions.sourceImage = request.sourceSampleImage;
    transplantOptions.sourceImageKind = request.sourceSampleKind;
    // THE SOURCE BANK IS THE CALLER'S `bank` ON THIS PATH (the shell keeps the SOURCE game's bank for an
    // SNES -> SNES conversion and for a ROM import), and it is what joins the model's programs to the source
    // image's BRR records.
    transplantOptions.sourceBank = request.bank;
    transplantOptions.programMap = request.programMap;
    transplantOptions.writeTargetSlotTables =
        arrangedTargetTransplant || (driverId == "ct" || driverId == "rd");
    play::SnesTransplantResult transplanted =
        play::transplantSnesSamples(request.driverBase, *toWrite, transplantOptions);
    if (!transplanted.ok()) {
      const std::string reason = std::string(driverId) + " output: " + transplanted.error;
      result.report.diagnostics.push_back(reason);
      return {.value = std::move(result),
              .error = {.code = base::Code::UnsupportedValue, .detail = reason}};
    }
    transplantedBase = std::move(transplanted.baseSpc);
    for (const std::string& line : transplanted.diagnostics) {
      result.report.diagnostics.push_back(line);
    }
    options.programMap = transplanted.programMap;
    baseForWriter = std::span<const std::uint8_t>(transplantedBase);
  }

  auto exported = codec::snes::exportSnesSpc(driverId, *toWrite, baseForWriter, options);
  if (!exported.ok()) {
    result.report.diagnostics.push_back(std::string(driverId) + " output: " + exported.error.detail);
    return {.value = std::move(result), .error = exported.error};
  }
  result.form = form;
  result.bytes = std::move(exported.value.spc);
  result.report.converted += exported.value.eventsWritten;
  result.report.dropped += exported.value.droppedEvents;
  for (const std::string& line : exported.value.diagnostics) {
    result.report.diagnostics.push_back(line);
  }
  // Honest wording about the samples: a transplanted export did NOT keep the base's bank, it replaced the
  // target's own song bank with the SOURCE game's used samples; the PS1 -> SNES Convert route replaced it
  // with the used PS1 samples encoded as BRR; the plain path did keep it.
  const bool transplantedNow =
      !transcodedNow && (crossSnesCanTransplant || sameGameRomExport || arrangedTargetTransplant);
  const char* samplesLine =
      arrangedTargetTransplant
          ? "driver kept; arranged target samples transplanted from the target game's image"
          : transplantedNow
                ? "driver kept; samples transplanted from the source game's image"
                : transcodedNow
                      ? (arrangedNeedsTranscode
                             ? "driver kept; arranged target samples transcoded to BRR into the snapshot"
                             : crossSnesNeedsTranscode
                                   ? "driver kept; used source samples transcoded to BRR into the snapshot"
                                   : "driver kept; used PS1 samples decoded, resampled and encoded as BRR into the snapshot")
                      : "driver and samples kept";
  result.report.diagnostics.push_back(
      std::string(driverId) + " snapshot: " + std::to_string(exported.value.tracksWritten) +
      " track(s), " + std::to_string(exported.value.notesWritten) + " note(s), " +
      std::to_string(result.bytes.size()) + " byte(s), built on the " +
      std::to_string(request.driverBase.size()) + "-byte unedited snapshot (" + samplesLine + ")");
  // THE USER'S TRADE, SAID IN THE REPORT (docs/94 section 6D4): an SNES target runs the game's own driver,
  // so a payload the driver rewrites in real time is not written as data here -- the base snapshot's bytes
  // stay and the driver performs the rewrite. The capture evidence travels with the bank, so the report can
  // also state that this song's played samples were measured static (which is every song captured so far).
  if (request.bank != nullptr) {
    for (std::string& line : play::streamedSampleExportReport(*request.bank, /*snesTarget=*/true)) {
      result.report.diagnostics.push_back(std::move(line));
    }
  }
  return {.value = std::move(result), .error = {}};
}

// THE SNES ENCODE CHAIN NEEDS ITS OWN STACK, AND THIS IS WHY.
//
// `codec::snes::SpcSnapshot` is 65,920 bytes and `SpcFile` is 64 KiB of ARAM plus the DSP registers, and both
// travel BY VALUE (`base::Result<T>` holds `T` inline). The FF4 writer's base probe keeps several of them live
// at once, and the cross-SNES sample transplant adds two more parse results on top. MEASURED 2026-10-19: a
// same-game FF4 ROM export through `Ff4OutputDriver::encode` overflowed the default 1 MiB main-thread stack in
// a RELEASE test binary and the process died with 0xC00000FD; the SAME call on a 16 MiB stack is clean. The Qt
// main thread offers no larger guarantee (same default), so the fix cannot be "call it from a shallower frame":
// the SNES writers get a stack sized for their own value types.
//
// THE WORK IS A PURE FUNCTION of the arguments, so moving it to a worker with no shared state changes nothing
// observable: same inputs, same bytes, same diagnostics. If the thread cannot be created the body runs inline
// (the old behaviour) rather than failing the export for a reason the user cannot act on.
struct SnesEncodeJob {
  const OutputRequest* request = nullptr;
  std::string_view driverId;
  OutputForm form = OutputForm::SpcSnapshot;
  base::Result<OutputResult> result;
};

struct SnesEncodeTrampoline {
#if defined(_WIN32)
  static unsigned __stdcall run(void* raw) {
#else
  static void* run(void* raw) {
#endif
    auto* work = static_cast<SnesEncodeJob*>(raw);
    try {
      work->result = encodeSnesSnapshotBody(*work->request, work->driverId, work->form);
    } catch (const std::exception& ex) {
      work->result.error = base::Error{base::Code::UnsupportedValue,
                                       std::string(work->driverId) + " output threw: " + ex.what(), 0};
    } catch (...) {
      work->result.error = base::Error{base::Code::UnsupportedValue,
                                       std::string(work->driverId) + " output threw an unknown exception", 0};
    }
    return 0;
  }
};

#if !defined(_WIN32)
bool runOnPosixStack16Mib(void* (*fn)(void*), void* arg) {
  pthread_attr_t attr;
  if (pthread_attr_init(&attr) != 0) return false;
  (void)pthread_attr_setstacksize(&attr, 16u * 1024u * 1024u);
  pthread_t thr{};
  const int rc = pthread_create(&thr, &attr, fn, arg);
  pthread_attr_destroy(&attr);
  if (rc != 0) return false;
  (void)pthread_join(thr, nullptr);
  return true;
}
#endif

base::Result<OutputResult> encodeSnesSnapshot(const OutputRequest& request, std::string_view driverId,
                                              OutputForm form) {
  SnesEncodeJob job;
  job.request = &request;
  job.driverId = driverId;
  job.form = form;
#if defined(_WIN32)
  // RESERVED, NOT COMMITTED: 16 MiB of address space for one export, committed only as the frames are used.
  constexpr unsigned kSnesEncodeStackBytes = 16u * 1024u * 1024u;
  const std::uintptr_t handle =
      _beginthreadex(nullptr, kSnesEncodeStackBytes, &SnesEncodeTrampoline::run, &job, 0, nullptr);
  if (handle == 0) {
    return base::Result<OutputResult>{
        OutputResult{},
        base::Error{base::Code::Io,
                    std::string(driverId) + " output: failed to create 16 MiB encoder worker thread", 0}};
  }
  WaitForSingleObject(reinterpret_cast<HANDLE>(handle), INFINITE);
  CloseHandle(reinterpret_cast<HANDLE>(handle));
#else
  // macOS pthreads default to 512 KiB stack; reserve 16 MiB explicitly on POSIX just as on Windows.
  if (!runOnPosixStack16Mib(&SnesEncodeTrampoline::run, &job)) {
    return base::Result<OutputResult>{
        OutputResult{},
        base::Error{base::Code::Io,
                    std::string(driverId) + " output: failed to create 16 MiB encoder worker thread", 0}};
  }
#endif
  return std::move(job.result);
}

class Ff4OutputDriver final : public OutputDriver {
 public:
  [[nodiscard]] std::string_view id() const noexcept override { return "ff4"; }
  [[nodiscard]] config::AkaoVersion version() const noexcept override {
    return config::AkaoVersion::SnesV1;
  }
  // The S-DSP sounds eight voices, one per track (docs/77 §3.8): this is not the FF8/FF9 allocator.
  [[nodiscard]] config::ChannelAllocation allocation() const noexcept override {
    return config::ChannelAllocation::OneToOne;
  }
  [[nodiscard]] bool wantsDriverBase() const noexcept override { return true; }
  [[nodiscard]] bool canEncode(const OutputRequest& request) const noexcept override {
    return snesReadiness(request).ok && !request.driverBase.empty();
  }
  [[nodiscard]] base::Result<OutputResult> encode(const OutputRequest& request) const override {
    return encodeSnesSnapshot(request, id(), OutputForm::SpcSnapshot);
  }
};

class Ff5OutputDriver final : public OutputDriver {
 public:
  [[nodiscard]] std::string_view id() const noexcept override { return "ff5"; }
  [[nodiscard]] config::AkaoVersion version() const noexcept override {
    return config::AkaoVersion::SnesV3;
  }
  [[nodiscard]] config::ChannelAllocation allocation() const noexcept override {
    return config::ChannelAllocation::OneToOne;
  }
  [[nodiscard]] bool wantsDriverBase() const noexcept override { return true; }
  [[nodiscard]] bool canEncode(const OutputRequest& request) const noexcept override {
    return snesReadiness(request).ok && !request.driverBase.empty();
  }
  [[nodiscard]] base::Result<OutputResult> encode(const OutputRequest& request) const override {
    return encodeSnesSnapshot(request, id(), OutputForm::SpcSnapshot);
  }
};

class Ff6OutputDriver final : public OutputDriver {
 public:
  [[nodiscard]] std::string_view id() const noexcept override { return "ff6"; }
  [[nodiscard]] config::AkaoVersion version() const noexcept override {
    return config::AkaoVersion::SnesV4;
  }
  [[nodiscard]] config::ChannelAllocation allocation() const noexcept override {
    return config::ChannelAllocation::OneToOne;
  }
  [[nodiscard]] bool wantsDriverBase() const noexcept override { return true; }
  [[nodiscard]] bool canEncode(const OutputRequest& request) const noexcept override {
    return snesReadiness(request).ok && !request.driverBase.empty();
  }
  [[nodiscard]] base::Result<OutputResult> encode(const OutputRequest& request) const override {
    return encodeSnesSnapshot(request, id(), OutputForm::SpcSnapshot);
  }
};

// =============================================================================
// CHRONO TRIGGER (AKAO SNES V4-CT) — the V4 writer bound to CT's own unmodified driver
// =============================================================================
//
// THE USER'S DECISION (2026-10-20): build a native CT output driver instead of writing CT songs through
// FF6's driver. An exported `.spc` runs the game's own driver, so CT's native features only exist under CT's
// V4-CT: its pan effect, the twelve-entry percussion kit at ARAM `$F120`, the driver-resident PWM instrument
// 16, and the `$1F00`/`$1F80` per-program tuning/envelope tables (docs/94). Writing CT music through FF6's
// driver would have to bake all of that into per-tick events, which is exactly the memory-heavy path the user
// rejected ("it's better to have the native driver handle effects than bake them into the sequence due to
// memory limits").
//
// THE ENCODER IS THE SAME VARIANT-AWARE V4 WRITER (`exportFf6Spc`): CT's driver is a rearranged copy of V4
// (docs/94 §2), so the walk, the loop vocabulary and every effect command except `$F9-$FD` are shared. What
// makes `ct` a separate OUTPUT target is (a) the Song List can name it Chrono Trigger rather than Final
// Fantasy VI, (b) a CT source defaults to it, and (c) its base is REQUIRED to be a CT snapshot — the variant
// guard in `exportSnesSpc` refuses an FF6 base by name, because a file written for the wrong driver would
// boot it and misread CT's command lengths.
class CtOutputDriver final : public OutputDriver {
 public:
  [[nodiscard]] std::string_view id() const noexcept override { return "ct"; }
  [[nodiscard]] config::AkaoVersion version() const noexcept override {
    return config::AkaoVersion::SnesV4;
  }
  // The S-DSP sounds eight voices, one per track; CT's driver is the same V4 family as FF6's (docs/77 §3.8).
  [[nodiscard]] config::ChannelAllocation allocation() const noexcept override {
    return config::ChannelAllocation::OneToOne;
  }
  [[nodiscard]] bool wantsDriverBase() const noexcept override { return true; }

  [[nodiscard]] bool canEncode(const OutputRequest& request) const noexcept override {
    return snesReadiness(request).ok && !request.driverBase.empty();
  }

  [[nodiscard]] base::Result<OutputResult> encode(const OutputRequest& request) const override {
    return encodeSnesSnapshot(request, id(), OutputForm::SpcSnapshot);
  }
};

// =============================================================================
// RADICAL DREAMERS (AKAO SNES V4-BSGAME) — the V4 writer bound to RD's own unmodified driver
// =============================================================================
//
// THE USER'S PHASE-C REQUEST (2026-10-24): Radical Dreamers must default to its OWN native `rd` output
// driver, not FF7; FF7 stays selectable but is never the default. RD runs an AKAO SNES V4 variant that
// VGMTrans calls `AKAOSNES_V4_BSGAME`: the same walk, note ladder, loop vocabulary and `$C4-$F3` commands
// as FF6, but its own static-table positions, its own song location (header $2400, region $2424) and
// seven different `$F4-$FF` commands (docs/137). That is the `ct` shape exactly, so the encoder is the
// shared variant-aware V4 writer through `exportRdSpc` (rd_spc_encode.cpp), which REQUIRES an RD base —
// a file written for another V4 driver would boot the wrong driver and misread those commands.
//
// SAMPLES: the exported file plays the supplied RD base snapshot's own sample bank. A same-game `.spc`
// source is that song's own capture, so the samples are exact; a cross-source export keeps RD's bank and
// its report names the trade (the Lead's 2026-10-24 scope decision: no PS1 -> BRR transcode for RD this
// round, and nothing is silently substituted).
class RdOutputDriver final : public OutputDriver {
 public:
  [[nodiscard]] std::string_view id() const noexcept override { return "rd"; }
  [[nodiscard]] config::AkaoVersion version() const noexcept override {
    return config::AkaoVersion::SnesV4;
  }
  // The S-DSP sounds eight voices, one per track; RD's driver is the same V4 family as FF6's (docs/77 §3.8).
  [[nodiscard]] config::ChannelAllocation allocation() const noexcept override {
    return config::ChannelAllocation::OneToOne;
  }
  [[nodiscard]] bool wantsDriverBase() const noexcept override { return true; }
  [[nodiscard]] bool canEncode(const OutputRequest& request) const noexcept override {
    return snesReadiness(request).ok && !request.driverBase.empty();
  }
  [[nodiscard]] base::Result<OutputResult> encode(const OutputRequest& request) const override {
    return encodeSnesSnapshot(request, id(), OutputForm::SpcSnapshot);
  }
};

// =============================================================================
// N-SPC (Nintendo SPC700) — ActRaiser / ActRaiser 2 / Super Mario World (docs/132)
// =============================================================================
//
// THE USER'S RULING THIS ROUND IMPLEMENTS: "input drivers must target same output target if it
// exists (ie: ActRaiser N-SPC targets ActRaiser N-SPC if there's an output with it). NOT FF7 by
// default", and, mid-round, "this is not to be mapped to FF7, it's to be mapped to ITS OWN OUTPUT
// DRIVER ... It can convert to FF7 later". So these writers accept exactly the N-SPC landing
// (`SourceDriver::NinSnes`, the source's own bytes) and refuse everything else by name — the
// cross-family conversion is a later decision, not a silent map.
//
// THE ENCODE IS ITS OWN BODY, not `encodeSnesSnapshotBody`: that body is the AKAO SNES pipeline
// (its readiness gate requires an AKAO model, its bake/sample routes speak AKAO program maps).
// The N-SPC writer needs none of that — its model already carries the target's own bytes — so it
// runs one readiness check and the codec writer. It runs on the same 16 MiB stack discipline as
// the AKAO SNES body: the writer parses the base snapshot and re-decodes it by value.
base::Result<OutputResult> encodeNinSpcSnapshot(const OutputRequest& request,
                                                std::string_view driverId) {
  // The body's outcome: a result, or the named reason it refused. Kept out of `OutputResult`
  // so a refusal is never mistaken for a successful empty export.
  struct Outcome {
    OutputResult result;
    std::string error;
  };
  struct Job {
    const OutputRequest* request = nullptr;
    std::string_view driverId;
    Outcome outcome;
  };
  Job job;
  job.request = &request;
  job.driverId = driverId;
  // The 16 MiB stack, for the same measured reason the AKAO SNES body cites above: the writer
  // parses and re-decodes the base snapshot by value. The trampoline mirrors SnesEncodeJob's.
  struct NinSpcEncodeTrampoline {
    static unsigned __stdcall run(void* raw) {
      auto* work = static_cast<Job*>(raw);
      try {
        const OutputRequest& req = *work->request;
        OutputResult& out = work->outcome.result;
        if (req.sequence == nullptr ||
            req.sequence->driver != codec::akao::SourceDriver::NinSnes) {
          work->outcome.error =
              std::string(work->driverId) +
              " output: the model must be an N-SPC landing (its own driver's bytes, docs/132 section "
              "1); this build does not convert another family's song into an N-SPC driver";
          return 0u;
        }
        if (req.driverBase.empty()) {
          work->outcome.error =
              std::string(work->driverId) +
              " output: this target follows the user's own unedited snapshot of the same game, and "
              "none was supplied";
          return 0u;
        }
        codec::snes::SpcExportOptions options;
        options.title = req.title;
        auto exported =
            codec::snes::exportNinSpcSpc(work->driverId, *req.sequence, req.driverBase, options);
        if (!exported.ok()) {
          work->outcome.error = std::string(work->driverId) + " output: " + exported.error.detail;
          return 0u;
        }
        out.form = OutputForm::SpcSnapshot;
        out.bytes = std::move(exported.value.spc);
        out.report.converted += exported.value.eventsWritten;
        out.report.dropped += exported.value.droppedEvents;
        for (std::string& line : exported.value.diagnostics) {
          out.report.diagnostics.push_back(std::move(line));
        }
        out.report.diagnostics.push_back(
            std::string(work->driverId) + " snapshot: " +
            std::to_string(exported.value.tracksWritten) + " track(s), " +
            std::to_string(exported.value.notesWritten) + " note(s), " +
            std::to_string(out.bytes.size()) + " byte(s), built on the " +
            std::to_string(req.driverBase.size()) +
            "-byte unedited snapshot (driver and samples kept)");
      } catch (const std::exception& ex) {
        work->outcome.error = std::string(work->driverId) + " output threw: " + ex.what();
      } catch (...) {
        work->outcome.error = std::string(work->driverId) + " output threw an unknown exception";
      }
      return 0u;
    }
  };
#if defined(_WIN32)
  constexpr unsigned kSnesEncodeStackBytes = 16u * 1024u * 1024u;
  const std::uintptr_t handle =
      _beginthreadex(nullptr, kSnesEncodeStackBytes, &NinSpcEncodeTrampoline::run, &job, 0, nullptr);
  if (handle == 0) {
    job.outcome.error =
        std::string(driverId) + " output: failed to create 16 MiB encoder worker thread";
  } else {
    WaitForSingleObject(reinterpret_cast<HANDLE>(handle), INFINITE);
    CloseHandle(reinterpret_cast<HANDLE>(handle));
  }
#else
  if (!runOnPosixStack16Mib([](void* raw) -> void* {
        NinSpcEncodeTrampoline::run(raw);
        return nullptr;
      }, &job)) {
    job.outcome.error =
        std::string(driverId) + " output: failed to create 16 MiB encoder worker thread";
  }
#endif

  if (job.outcome.error.empty()) {
    return {.value = std::move(job.outcome.result), .error = {}};
  }
  job.outcome.result.report.diagnostics.push_back(job.outcome.error);
  return {.value = std::move(job.outcome.result),
          .error = {.code = base::Code::UnsupportedValue, .detail = job.outcome.error}};
}

class NinSpcOutputDriver final : public OutputDriver {
 public:
  NinSpcOutputDriver(const char* id, config::AkaoVersion version) : id_(id), version_(version) {}
  [[nodiscard]] std::string_view id() const noexcept override { return id_; }
  [[nodiscard]] config::AkaoVersion version() const noexcept override { return version_; }
  // The SPC700 sounds eight voices, one per track; the section header is eight pointers.
  [[nodiscard]] config::ChannelAllocation allocation() const noexcept override {
    return config::ChannelAllocation::OneToOne;
  }
  [[nodiscard]] bool wantsDriverBase() const noexcept override { return true; }
  [[nodiscard]] bool canEncode(const OutputRequest& request) const noexcept override {
    return request.sequence != nullptr &&
           request.sequence->driver == codec::akao::SourceDriver::NinSnes &&
           !request.driverBase.empty();
  }
  [[nodiscard]] base::Result<OutputResult> encode(const OutputRequest& request) const override {
    return encodeNinSpcSnapshot(request, id_);
  }

 private:
  const char* id_;
  config::AkaoVersion version_;
};

const Ff7OutputDriver kFf7Output;
const Ff8OutputDriver kFf8Output;
const Ff9OutputDriver kFf9Output;
const Ff4OutputDriver kFf4Output;
const Ff5OutputDriver kFf5Output;
const Ff6OutputDriver kFf6Output;
const CtOutputDriver kCtOutput;
// RADICAL DREAMERS' own native writer (the user's Phase-C default target for an RD session, docs/137).
const RdOutputDriver kRdOutput;
// The N-SPC writers (docs/132): one class, three profiles, one id each — the ids the source
// drivers land under, so `outputTargetForSource`'s same-id rule answers the user's ruling.
const NinSpcOutputDriver kActraiserOutput{"actraiser", config::AkaoVersion::NinSpcSpc700};
const NinSpcOutputDriver kActraiser2Output{"actraiser2", config::AkaoVersion::NinSpcSpc700};
const NinSpcOutputDriver kSmwOutput{"smw", config::AkaoVersion::NinSpcSpc700};
const NinSpcOutputDriver kAlttpOutput{"alttp", config::AkaoVersion::NinSpcSpc700};

// =============================================================================
// FFX (Square PS2 / SPU2) — a complete .minipsf2, `_lib=ffx.psf2lib` (docs/122 §122.2.8)
// =============================================================================
//
// The user's 2026-10-21 decision: "FF10 music importing should target its own FF10 output
// driver and we should be able to export to psf2". The writer emits the BGM sequence, the
// WD bank and the PSF2 container (codec/ps2/square_ps2_export.cpp — the exact inverse of
// the input driver's mappings); the DRIVER BINARY is the user's own ffx.psf2lib, which
// this build never emits or embeds (dossier D9). `driverBase` for this driver is therefore
// the RAW psf2lib file bytes (not a flattened PS-X EXE — a PSF2 has no program section),
// validated by parsing it.
class FfxOutputDriver final : public OutputDriver {
 public:
  [[nodiscard]] std::string_view id() const noexcept override { return "ffx"; }
  [[nodiscard]] config::AkaoVersion version() const noexcept override {
    return config::AkaoVersion::SquarePs2;
  }
  [[nodiscard]] config::ChannelAllocation allocation() const noexcept override {
    return config::ChannelAllocation::LowestPriority;
  }
  [[nodiscard]] bool wantsDriverBase() const noexcept override { return true; }

  [[nodiscard]] bool canEncode(const OutputRequest& request) const noexcept override {
    if (request.bank == nullptr || request.sequence == nullptr) return false;
    if (request.bank->samples.empty() || request.bank->articulations.empty()) return false;
    if (request.driverBase.empty()) return false;
    const auto parsed = psf::parse(request.driverBase);
    if (!parsed.ok() || !parsed.value.isPsf2) return false;
    // The bundle must carry the game's driver module — a random PSF2 (or a song member) is
    // not a lib.
    return !parsed.value.psf2File("ffxpatch.irx").empty();
  }

  [[nodiscard]] base::Result<OutputResult> encode(const OutputRequest& request) const override {
    OutputResult result;
    if (!canEncode(request)) {
      const std::string reason =
          "FFX output needs your own ffx.psf2lib as the driver base (the PSF2 bundle that "
          "carries ffxpatch.irx/libsd.irx); none was supplied or it does not parse as that library";
      result.report.diagnostics.push_back(reason);
      return {.value = std::move(result),
              .error = {.code = base::Code::UnsupportedValue, .detail = reason}};
    }
    codec::ps2::Psf2EncodeOptions options;
    options.title = request.title;
    // THE BANK THE WD WRITER CAN CARRY, compacted to the sequence's own program span first. The
    // shared bank carries COLLECTION rows (drum kits) whose samples sit beyond the main sample
    // section — row 93 of the FF7 host bank starts at 0x80000 while the section ends at 0x77020 —
    // and a WD region needs a section-relative offset, so an uncompacted bank was refused outright:
    // every foreign-bank export to ffx died before a byte was written (measured 2026-11-06). The
    // compaction is the same one the FF7 host-image splice uses (`psfBankRewrite`), keyed on the
    // sequence's max 0xA1: unused collection rows drop, used rows keep their samples. A USED row
    // whose samples are still out of section is a real refusal, named with its row and address.
    int maxProgram = -1;
    for (const auto& track : request.sequence->tracks) {
      for (const auto& e : track.events) {
        if (e.opcode == 0xA1 && e.operandBytes >= 1) {
          maxProgram = (std::max)(maxProgram, static_cast<int>(e.raw[0]));
        }
      }
    }
    // THE STREAMED ROWS SURVIVE THE COMPACTION. The streamed-sample trade ("the exported bank
    // carries the backup noise as a REAL sample") is a PLAYER feature the export exists to
    // preserve: a song that does not name the streamed row in its first pass still sounds like
    // the session only if the row travels. Without this, the FF6-102 fixture's slot-16 row sat
    // above the model's max 0xA1 and the compaction dropped it — the export lost the trade and
    // the streamed_samples gate caught it (measured 2026-11-06).
    for (const auto& stream : request.bank->streamedSamples) {
      for (std::size_t i = 0; i < request.bank->articulations.size(); ++i) {
        if (request.bank->articulations[i].spuStart == stream.startAddress) {
          maxProgram = (std::max)(maxProgram, static_cast<int>(i));
          break;
        }
      }
    }
    const std::size_t programSpan =
        static_cast<std::size_t>((std::max)(maxProgram + 1, 1));
    // THE USER'S TRADE ON PS2: "On PS1 and PS2 though it should be used as a sample that eats the aram
    // budget." There is no driver-side streaming on the SPU2 side either, so the plan adds the backup
    // noise as a REAL looping sample (the measured long loop, 44.1 kHz SPU-ADPCM) against the 2 MiB
    // profile, and its report states the byte charge. THE PS2 PLAN RUNS FIRST: the compaction's own
    // internal streamed conversion is worded for the PS1 splice and would otherwise consume the
    // streamed rows before this target's plan could name its trade (the streamed_samples gate caught
    // that ordering, measured 2026-11-06). The WD bank the writer builds is the plan's bank, compacted
    // to the used span.
    const play::StreamedSampleExportPlan streamedPlan = play::buildStreamedSampleExportPlan(
        *request.bank, play::StreamedSampleExportTarget::PlayStation2);
    const play::AkaoBank usedBank =
        play::compactBankForExport(streamedPlan.bank, programSpan);
    auto encoded = codec::ps2::encodePsf2Container(*request.sequence, usedBank, options);
    if (!encoded.ok()) {
      result.report.diagnostics.push_back("FFX output: " + encoded.error.detail);
      return {.value = std::move(result), .error = encoded.error};
    }
    result.form = OutputForm::Psf2Container;
    result.libraryName = "ffx.psf2lib";
    result.bytes = std::move(encoded.value.file);
    // The OutputReport counts (docs/83 §the effect-mapping accounting): the mapped control
    // events are "identity" (same value, target opcode), the tempo period->BPM and the bend
    // reconstruction are "converted", the reverb-on consumption and any dropped model opcode
    // are "dropped" with their names carried in the diagnostics the encoder produced.
    result.report.identity = encoded.value.notesWritten + result.report.identity;
    result.report.converted = encoded.value.tempoEvents + encoded.value.bendEvents;
    for (const std::string& line : encoded.value.diagnostics) {
      result.report.diagnostics.push_back(line);
      if (line.rfind("square-ps2-out: dropped", 0) == 0 ||
          line.rfind("square-ps2-out: 0xC2/0xC3", 0) == 0) {
        ++result.report.dropped;
      }
    }
    for (const std::string& line : streamedPlan.report) {
      result.report.diagnostics.push_back(line);
    }
    return {.value = std::move(result), .error = {}};
  }
};

const FfxOutputDriver kFfxOutput;

// =============================================================================
// PENDING NATIVE WRITERS — SD2 / SD3 / SMRPG (docs/133/134, Target policy)
// =============================================================================
//
// These games' `.spc` output drivers are the Phase C follow-up. Until they land, the target
// policy requires that the games NEVER default to ff7: an export must say the native writer is
// pending rather than silently baking through another game's driver. The registry's same-id rule
// answers `outputTargetForSource("sd2")` with THIS stub, so the session's target is "sd2" and an
// export attempt reports the pending sentence. When the real writer registers under the same id,
// the first registration wins and this class is unused.
class PendingSnesOutputDriver final : public OutputDriver {
 public:
  PendingSnesOutputDriver(const char* id, const char* displayName,
                          config::AkaoVersion version)
      : id_(id), displayName_(displayName), version_(version) {}
  [[nodiscard]] std::string_view id() const noexcept override { return id_; }
  [[nodiscard]] config::AkaoVersion version() const noexcept override { return version_; }
  [[nodiscard]] config::ChannelAllocation allocation() const noexcept override {
    return config::ChannelAllocation::OneToOne;
  }
  [[nodiscard]] bool wantsDriverBase() const noexcept override { return true; }
  [[nodiscard]] bool isReadOnly() const noexcept override { return true; }
  [[nodiscard]] bool canEncode(const OutputRequest&) const noexcept override {
    // NEVER. The writer does not exist; `encode`'s refusal is the user-visible answer.
    return false;
  }
  [[nodiscard]] base::Result<OutputResult> encode(const OutputRequest&) const override {
    OutputResult result;
    const std::string reason = std::string(displayName_) +
                               " targets its own native `.spc` writer, which is PENDING (Phase C); "
                               "no implicit fallback driver was used — pick an explicit cross-target "
                               "to convert elsewhere";
    result.report.diagnostics.push_back(reason);
    return {.value = std::move(result),
            .error = {.code = base::Code::UnsupportedValue, .detail = reason}};
  }

 private:
  const char* id_;
  const char* displayName_;
  config::AkaoVersion version_;
};

// THE REAL WRITERS (docs/133 section 5 Phase C, docs/134) — the verbatim-first contract the
// N-SPC writers use: an unmodified song exports as the user's own snapshot (fingerprint-proven),
// an edited song is refused BY NAME with the native re-encode stated as the follow-up. The
// `PendingSnesOutputDriver` stubs above are superseded for these three ids; the class stays for
// any future family that needs the never-ff7 answer before its writer exists.
class Sd2SuzukiOutputDriver final : public OutputDriver {
 public:
  Sd2SuzukiOutputDriver(const char* id, config::AkaoVersion version) : id_(id), version_(version) {}
  [[nodiscard]] std::string_view id() const noexcept override { return id_; }
  [[nodiscard]] config::AkaoVersion version() const noexcept override { return version_; }
  [[nodiscard]] config::ChannelAllocation allocation() const noexcept override {
    return config::ChannelAllocation::OneToOne;
  }
  [[nodiscard]] bool wantsDriverBase() const noexcept override { return true; }
  [[nodiscard]] bool canEncode(const OutputRequest& request) const noexcept override {
    return request.sequence != nullptr && !request.driverBase.empty();
  }
  [[nodiscard]] base::Result<OutputResult> encode(const OutputRequest& request) const override {
    // The 16 MiB stack, same measured reason as the other SNES bodies: the writer parses and
    // re-decodes the base by value.
    struct Job {
      const OutputRequest* request = nullptr;
      std::string_view driverId;
      OutputResult result;
      std::string error;
    };
    Job job;
    job.request = &request;
    job.driverId = id_;
    struct Trampoline {
      static unsigned __stdcall run(void* raw) {
        auto* work = static_cast<Job*>(raw);
        try {
          const OutputRequest& req = *work->request;
          codec::snes::SpcExportOptions options;
          options.title = req.title;
          auto exported = work->driverId == "sd2"
                              ? codec::snes::exportSd2Spc(*req.sequence, req.driverBase, options)
                              : codec::snes::exportSuzukiSpc(work->driverId, *req.sequence,
                                                             req.driverBase, options);
          // THE SD2 RE-ENCODER (docs/189 189.10.1, Phase C): an EDITED SD2 song no longer needs to be refused by
          // name - the writer has the measured start pair and placement now, so it falls back to the V3-SD2 encoder.
          // The unedited path above stays first, so the byte-exact verbatim export is unchanged.
          bool sd2ReEncoded = false;
          bool suzukiReEncoded = false;
          if (!exported.ok() &&
              exported.error.detail.find("EDITED after import") != std::string::npos) {
            auto snapshot = codec::snes::SpcSnapshot::fromBytes(req.driverBase);
            if (snapshot.ok()) {
              // THE RE-ENCODERS TAKE THE LANDED SOURCE-BYTE MODEL when the caller has it (docs/189; EditRequest
              // carries both halves because the verbatim fingerprint needs the prepared copy). Feeding the bridged
              // copy to a source-dialect encoder encodes the wrong vocabulary - measured, not theorised.
              const codec::akao::Sequence& editedModel =
                  req.sourceByteSequence != nullptr ? *req.sourceByteSequence : *req.sequence;
              if (work->driverId == "sd2") {
                exported = codec::snes::exportSd2SpcSequence(editedModel, snapshot.value, options);
                sd2ReEncoded = exported.ok();
              } else if (work->driverId == "sd3" || work->driverId == "smrpg") {
                // THE SUZUKI RE-ENCODER (docs/189 189.10.3): the driver's own song-load pattern + 9 is the measured
                // self-contained start section; the encoder writes the header/pointers and the unrolled streams.
                const std::vector<std::uint8_t> baseBytes = snapshot.value.toBytes();
                exported = codec::snes::exportSuzukiSequence(work->driverId, editedModel,
                                                             std::span<const std::uint8_t>(baseBytes), options);
                suzukiReEncoded = exported.ok();
              }
            }
          }
          if (!exported.ok()) {
            work->error = std::string(work->driverId) + " output: " + exported.error.detail;
            return 0u;
          }
          work->result.form = OutputForm::SpcSnapshot;
          work->result.bytes = std::move(exported.value.spc);
          work->result.report.converted += exported.value.eventsWritten;
          work->result.report.dropped += exported.value.droppedEvents;
          for (std::string& line : exported.value.diagnostics) {
            work->result.report.diagnostics.push_back(std::move(line));
          }
          work->result.report.diagnostics.push_back(
              std::string(work->driverId) + " snapshot: " +
              std::to_string(exported.value.tracksWritten) + " track(s), " +
              std::to_string(exported.value.notesWritten) + " note(s), " +
              std::to_string(work->result.bytes.size()) +
              ((sd2ReEncoded || suzukiReEncoded) ? std::string(" byte(s), RE-ENCODED from the edited model (the base snapshot's driver and "
                                          "samples are kept; the report above names the start-path limitation)")
                            : std::string(" byte(s), built on the user's own unedited snapshot (driver and samples "
                                          "kept)")));
        } catch (const std::exception& ex) {
          work->error = std::string(work->driverId) + " output threw: " + ex.what();
        } catch (...) {
          work->error = std::string(work->driverId) + " output threw an unknown exception";
        }
        return 0u;
      }
    };
#if defined(_WIN32)
    constexpr unsigned kSnesEncodeStackBytes = 16u * 1024u * 1024u;
    const std::uintptr_t handle = _beginthreadex(nullptr, kSnesEncodeStackBytes,
                                                 &Trampoline::run, &job, 0, nullptr);
    if (handle == 0) {
      job.error = std::string(id_) + " output: failed to create 16 MiB encoder worker thread";
    } else {
      WaitForSingleObject(reinterpret_cast<HANDLE>(handle), INFINITE);
      CloseHandle(reinterpret_cast<HANDLE>(handle));
    }
#else
    if (!runOnPosixStack16Mib([](void* raw) -> void* {
          Trampoline::run(raw);
          return nullptr;
        }, &job)) {
      job.error = std::string(id_) + " output: failed to create 16 MiB encoder worker thread";
    }
#endif
    if (job.error.empty()) {
      return {.value = std::move(job.result), .error = {}};
    }
    job.result.report.diagnostics.push_back(job.error);
    return {.value = std::move(job.result),
            .error = {.code = base::Code::UnsupportedValue, .detail = job.error}};
  }

 private:
  const char* id_;
  config::AkaoVersion version_;
};

// THE LUFIA WRITER (docs/179, docs/189 189.10.2): the same verbatim-first/re-encode contract as the SD2 and Suzuki
// writers, implemented by `exportLufiaSpc` (byte-identical for an unedited song; a measured Neverland re-encode for an
// edited one). The landed source-byte model is taken from `OutputRequest::sourceByteSequence` when the shell carries it.
class LufiaOutputDriver final : public OutputDriver {
 public:
  LufiaOutputDriver(const char* id, config::AkaoVersion version) : id_(id), version_(version) {}
  [[nodiscard]] std::string_view id() const noexcept override { return id_; }
  [[nodiscard]] config::AkaoVersion version() const noexcept override { return version_; }
  [[nodiscard]] config::ChannelAllocation allocation() const noexcept override {
    return config::ChannelAllocation::OneToOne;
  }
  [[nodiscard]] bool wantsDriverBase() const noexcept override { return true; }
  [[nodiscard]] bool canEncode(const OutputRequest& request) const noexcept override {
    return request.sequence != nullptr && !request.driverBase.empty();
  }
  [[nodiscard]] base::Result<OutputResult> encode(const OutputRequest& request) const override {
    OutputResult result;
    if (request.sequence == nullptr) {
      const std::string reason = std::string(id_) + " output: no song model was supplied";
      result.report.diagnostics.push_back(reason);
      return {.value = std::move(result), .error = {.code = base::Code::UnsupportedValue, .detail = reason}};
    }
    if (request.driverBase.empty()) {
      const std::string reason = std::string(id_) + " output: no unedited driver-base snapshot was supplied";
      result.report.diagnostics.push_back(reason);
      return {.value = std::move(result), .error = {.code = base::Code::UnsupportedValue, .detail = reason}};
    }
    const codec::akao::Sequence& model =
        request.sourceByteSequence != nullptr ? *request.sourceByteSequence : *request.sequence;
    codec::snes::SpcExportOptions options;
    options.title = request.title;
    auto exported = codec::snes::exportLufiaSpc(id_, model, request.driverBase, options);
    if (!exported.ok()) {
      result.report.diagnostics.push_back(std::string(id_) + " output: " + exported.error.detail);
      return {.value = std::move(result), .error = exported.error};
    }
    result.form = OutputForm::SpcSnapshot;
    result.bytes = std::move(exported.value.spc);
    result.report.converted += exported.value.eventsWritten;
    result.report.dropped += exported.value.droppedEvents;
    for (std::string& line : exported.value.diagnostics) {
      result.report.diagnostics.push_back(std::move(line));
    }
    result.report.diagnostics.push_back(
        std::string(id_) + " snapshot: " + std::to_string(exported.value.tracksWritten) + " track(s), " +
        std::to_string(exported.value.notesWritten) + " note(s), " + std::to_string(result.bytes.size()) +
        " byte(s), " +
        (exported.value.diagnostics.empty() || exported.value.diagnostics.front().find("UNEDITED") == std::string::npos
             ? std::string("RE-ENCODED from the edited landed model (the base's driver, tables and samples are kept)")
             : std::string("built on the user's own unedited snapshot (driver, tables and samples kept)")));
    return {.value = std::move(result), .error = {}};
  }

 private:
  const char* id_;
  config::AkaoVersion version_;
};

const Sd2SuzukiOutputDriver kSd2Output{"sd2", config::AkaoVersion::SnesV3};
const Sd2SuzukiOutputDriver kSd3Output{"sd3", config::AkaoVersion::SuzukiSnes};
const Sd2SuzukiOutputDriver kSmrpgOutput{"smrpg", config::AkaoVersion::SuzukiSnes};
const LufiaOutputDriver kLufia1Output{"lufia1", config::AkaoVersion::LufiaSnes};
const LufiaOutputDriver kLufia2Output{"lufia2", config::AkaoVersion::LufiaSnes};
// MEGA MAN X2 (docs/237): the pending stub closes the list the same way — an `mmx2` source
// resolves to itself through the same-id rule, never ff7. THIS IS NOT COSMETIC: with no writer,
// an MMX2 session's target fell to ff7 and the load path's chord adaptation REPLACED the
// landed document with an ff7-shaped hub projection (measured 2026-12-08: the --spc report
// showed 24 single-note tracks where the driver decoded 8). The catalogue row's
// `writesSpcSnapshot` stays FALSE until a real writer emits bytes.
// CAPCOM SNES V3 — ONE OUTPUT FOR MEGA MAN X 1/2/3 (2026-12-12, the owner's consolidation). The three
// input ids keep their own readers; they all resolve here through `kSourceOutputTargets`. The writer is
// still pending, so `writesSpcSnapshot` stays false; the row exists so the target list has one Capcom
// entry instead of one per game and no Capcom session can fall back to ff7.
const PendingSnesOutputDriver kCapcomV3Output{"capcomv3", "Capcom SNES V3", config::AkaoVersion::CapcomSnesV3};
const PendingSnesOutputDriver kKonamiNinSpcOutput{"konaminspc", "Konami N-SPC", config::AkaoVersion::NinSpcSpc700};
const PendingSnesOutputDriver kKonamiSnesOutput{"konamisnes", "Konami SNES", config::AkaoVersion::KonamiSnes};
const PendingSnesOutputDriver kSnesModOutput{"snesmod", "SNESMOD", config::AkaoVersion::SnesMod};

}  // namespace

// THE GAMECUBE DSP OUTPUT DRIVER (2026-11-14). Its EXPORT is a named refusal: this increment lands the GC
// playback engine (play::GcDspRenderer), not the GCJ1 set writer. The driver exists so the output-target
// pickers offer it and the same-id rule routes a `gc` session to its own engine instead of ff9.
class GcOutput final : public OutputDriver {
 public:
  [[nodiscard]] std::string_view id() const noexcept override { return "gc"; }
  [[nodiscard]] config::AkaoVersion version() const noexcept override { return config::AkaoVersion::JAudio; }
  [[nodiscard]] config::ChannelAllocation allocation() const noexcept override {
    return config::ChannelAllocation::OneToOne;
  }
  [[nodiscard]] bool wantsDriverBase() const noexcept override { return false; }
  [[nodiscard]] bool isReadOnly() const noexcept override { return true; }
  [[nodiscard]] bool canEncode(const OutputRequest&) const noexcept override { return false; }
  [[nodiscard]] base::Result<OutputResult> encode(const OutputRequest&) const override {
    OutputResult result;
    result.report.diagnostics.emplace_back(
        "GC output: the GameCube DSP target is a PLAYBACK engine in this build; writing a GCJ1 set is a "
        "separate increment");
    return {.value = std::move(result),
            .error = {.code = base::Code::UnsupportedValue,
                      .detail = "GameCube JAudio set export is not implemented yet"}};
  }
};

const GcOutput kGcOutput;

// THE XENOGEARS SMD/WDS OUTPUT DRIVER (2026-12-18, owner: "if there's a xenogears output driver, why
// does xenogears default to FF9 conversion? Please output it to its own driver"). It is a PLAYBACK
// target, like the GameCube row above: the imported XG song already carries its own sample bank, and
// routing it through this driver makes the Player use the XG catalogue row's OneToOne channel policy
// instead of FF9's LowestPriority dynamic allocator. Writing an XG PSF needs a driver-base container
// and a native SMD/WDS encoder, neither of which is landed; export reports a named refusal rather than
// silently converting the session to FF9.
class XgOutput final : public OutputDriver {
 public:
  [[nodiscard]] std::string_view id() const noexcept override { return "xgpsx"; }
  [[nodiscard]] config::AkaoVersion version() const noexcept override {
    return config::AkaoVersion::SquareSmdWds;
  }
  [[nodiscard]] config::ChannelAllocation allocation() const noexcept override {
    return config::ChannelAllocation::OneToOne;
  }
  [[nodiscard]] bool wantsDriverBase() const noexcept override { return false; }
  [[nodiscard]] bool isReadOnly() const noexcept override { return true; }
  [[nodiscard]] bool canEncode(const OutputRequest&) const noexcept override { return false; }
  [[nodiscard]] base::Result<OutputResult> encode(const OutputRequest&) const override {
    OutputResult result;
    result.report.diagnostics.emplace_back(
        "XG output: the Xenogears SMD/WDS target is a PLAYBACK driver in this build; writing an XG "
        "PSF is a separate increment");
    return {.value = std::move(result),
            .error = {.code = base::Code::UnsupportedValue,
                      .detail = "Xenogears SMD/WDS export is not implemented yet"}};
  }
};

const XgOutput kXgOutput;

std::span<const OutputDriver* const> builtinOutputDrivers() noexcept {
  // ORDER IS THE CATALOGUE ORDER and the fallback rule (`docs/86`): the first entry is the LOWEST target,
  // so FF1-FF3 (which have no writer) keep resolving to ff7 no matter how the list grows. FF4/FF5/FF6
  // now have their own writers, so an FF4/FF5/FF6 song targets its own game rather than the fallback —
  // which is the same rule the user gave for FF8/FF9 ("every game's driver set should target its
  // corresponding output target if it exists"). `ct` joins them for Chrono Trigger's rearranged V4-CT
  // driver: a CT source id ``"ct"`` (the shell sets it from the probe's variant) targets it, and every
  // other id keeps its existing resolution.
  // The N-SPC writers close the list (docs/132 section 1): an `actraiser`/`actraiser2`/`smw`
  // source targets its own writer through the same-id rule, never FF7 — the user's 2026-10-22
  // ruling as registry data.
  // The pending SD2/Suzuki stubs close the list (docs/133/134): `sd2`/`sd3`/`smrpg` resolve to
  // themselves through the same-id rule — never ff7 — and an export through them reports the
  // native writer as pending.
  static const OutputDriver* const kOutputs[] = {&kFf7Output, &kFf8Output,  &kFf9Output, &kFf4Output,
                                                 &kFf5Output, &kFf6Output,  &kCtOutput, &kRdOutput,
                                                 &kFfxOutput, &kActraiserOutput, &kActraiser2Output,
                                                 &kSmwOutput, &kAlttpOutput, &kKonamiNinSpcOutput, &kSd2Output, &kSd3Output,
                                                 &kSmrpgOutput, &kLufia1Output, &kLufia2Output,
                                                 &kCapcomV3Output, &kKonamiSnesOutput, &kSnesModOutput,
                                                 builtinItOutputDriver(),
                                                 // NINTENDO 64 (docs/165-170): the sequence writer + anchor
                                                 // passthrough. Appended last, so the lowest-target fallback
                                                 // (kOutputs[0] = ff7) is untouched; an `n64` session resolves
                                                 // to this writer through the same-id rule.
                                                 codec::n64::builtinN64OutputDriver(),
                                                 // GAMECUBE (2026-11-14): the GC DSP playback target's
                                                 // output driver (export is a named refusal).
                                                 &kGcOutput,
                                                 // XENOGEARS (2026-12-18): its own playback target so
                                                 // an xgpsx session no longer targets FF9's allocator.
                                                 &kXgOutput,
                                                 builtinGenesisOutputDriver(0),
                                                 builtinGenesisOutputDriver(1),
                                                 builtinGenesisOutputDriver(2),
                                                 builtinGenesisOutputDriver(3)};
  return kOutputs;
}

}  // namespace akseq::driver
