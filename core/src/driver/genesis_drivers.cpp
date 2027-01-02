#include "akseq/driver/genesis_drivers.h"

#include "akseq/codec/genesis/genesis_export.h"
#include "akseq/codec/genesis/genesis_import.h"
#include "akseq/codec/genesis/cda_import.h"
#include "akseq/driver/driver.h"
#include "akseq/driver/import_hub.h"
#include "akseq/play/hub_schedule.h"

#include <array>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <utility>

namespace akseq::driver {
namespace {

namespace genesis = akseq::codec::genesis;

bool looksLikeMp3(std::span<const std::uint8_t> image) noexcept {
  if (image.size() >= 4 && image[0] == 0xFF && (image[1] & 0xE0) == 0xE0) return true;
  return image.size() >= 3 && image[0] == 'I' && image[1] == 'D' && image[2] == '3';
}

std::string fileStem(const std::string& path) {
  std::size_t start = path.find_last_of("/\\");
  start = start == std::string::npos ? 0 : start + 1;
  std::size_t dot = path.find_last_of('.');
  if (dot == std::string::npos || dot < start) dot = path.size();
  return path.substr(start, dot - start);
}

class GenesisInputDriver final : public InputDriver {
 public:
  [[nodiscard]] std::string_view id() const noexcept override { return "genesis"; }
  [[nodiscard]] config::AkaoVersion version() const noexcept override {
    return config::AkaoVersion::Genesis;
  }
  [[nodiscard]] InputKind kind() const noexcept override { return InputKind::ModuleFile; }

  [[nodiscard]] bool canRead(const InputBytes& bytes) const noexcept override {
    if (bytes.kind != InputKind::ModuleFile || bytes.image.size() < 2) return false;
    if (bytes.image.size() >= 4 && bytes.image[0] == 'V' && bytes.image[1] == 'g' &&
        bytes.image[2] == 'm' && bytes.image[3] == ' ') {
      return true;
    }
    if (bytes.image[0] == 0x1F && bytes.image[1] == 0x8B) return true;  // .vgz; read() validates the stream
    return looksLikeMp3(bytes.image);                                    // Sonic CD CD-DA sidecar
  }

  [[nodiscard]] base::Result<ImportedSong> read(const InputBytes& bytes,
                                                const ImportOptions& options) const override {
    if (bytes.kind != InputKind::ModuleFile) {
      return {.value = {},
              .error = {base::Code::UnsupportedValue,
                        "the genesis input driver reads a standalone VGM/VGZ file"}};
    }
    genesis::GenesisImportOptions importOptions;
    importOptions.maxSeconds = options.maxSeconds;
    if (looksLikeMp3(bytes.image)) {
      std::string title = fileStem(bytes.path);
      if (title.empty()) title = "CD audio";
      genesis::GenesisCdaImportReport report;
      return genesis::importGenesisCda(bytes.image, title, options.maxSeconds, &report);
    }
    auto imported = genesis::importGenesisVgm(bytes.image, importOptions);
    if (!imported.ok()) return imported;
    if (imported.value.sourceDriverId.empty()) imported.value.sourceDriverId = std::string(id());
    return imported;
  }
};

// The three Genesis-family catalogue targets (genesis, segacd, genesis32x) share
// one host-side VGM compiler: no 68k/Z80 driver is embedded because VGM is a
// timed register-write log.  The chip profile the user selects in the Samples
// to FM / Song Info surfaces decides which rows the bank carries (FM, PSG,
// YM2612 DAC, RF5C164, 32X PWM); the writer declares only the chips actually used.
class GenesisOutputDriver final : public OutputDriver {
 public:
  explicit GenesisOutputDriver(std::string_view id) : id_(id) {}

  [[nodiscard]] std::string_view id() const noexcept override { return id_; }
  [[nodiscard]] config::AkaoVersion version() const noexcept override {
    return config::AkaoVersion::Genesis;
  }
  [[nodiscard]] config::ChannelAllocation allocation() const noexcept override {
    return config::ChannelAllocation::OneToOne;
  }
  [[nodiscard]] bool wantsDriverBase() const noexcept override { return false; }
  [[nodiscard]] bool isReadOnly() const noexcept override { return false; }
  [[nodiscard]] bool canEncode(const OutputRequest& request) const noexcept override {
    return request.sequence != nullptr && request.bank != nullptr && !request.bank->empty();
  }

  [[nodiscard]] base::Result<OutputResult> encode(const OutputRequest& request) const override {
    OutputResult result;
    if (!canEncode(request)) {
      result.report.diagnostics.emplace_back(
          std::string(id_) + " VGM export: a song sequence and a non-empty bank are required");
      return {.value = std::move(result),
              .error = {.code = base::Code::UnsupportedValue,
                        .detail = "VGM export needs a song sequence and a non-empty instrument bank"}};
    }
    // A session hub is the preferred schedule because it already carries the
    // landed timing, expression lanes and loop range.  For a writer called
    // directly without a session (tests, plugin callers) project the model
    // through the same carrier the load path uses rather than inventing a
    // second event walk.
    akseq::hub::HubScore projected;
    const akseq::hub::HubScore* score = request.hub;
    if (score == nullptr || score->tracks.empty()) {
      const std::string sourceDriver =
          request.sourceDriverId.empty() ? std::string(id_) : request.sourceDriverId;
      akseq::driver::HubCarrierResult carrier =
          projectToHub(*request.sequence, request.bank, sourceDriver, "", request.velocities);
      if (!carrier.projected || carrier.score.tracks.empty()) {
        std::string reason = "VGM export: the session could not be projected to a hub schedule";
        if (!carrier.report.empty()) reason += " (" + carrier.report.front() + ")";
        result.report.diagnostics.emplace_back(reason);
        return {.value = std::move(result),
                .error = {.code = base::Code::UnsupportedValue, .detail = reason}};
      }
      projected = std::move(carrier.score);
      score = &projected;
    }
    akseq::play::HubSchedule plan = akseq::play::scheduleFromHub(*score);
    if (plan.tracks.empty()) {
      const std::string reason = "VGM export: the song has no tracks to schedule";
      result.report.diagnostics.emplace_back(reason);
      return {.value = std::move(result),
              .error = {.code = base::Code::UnsupportedValue, .detail = reason}};
    }
    auto exported = akseq::codec::genesis::exportGenesisVgm(
        plan, *request.bank, request.instrumentModel);
    if (!exported.ok()) {
      const std::string reason = "VGM export: " + exported.error.detail;
      result.report.diagnostics.emplace_back(reason);
      return {.value = std::move(result),
              .error = {.code = exported.error.code, .detail = reason}};
    }
    result.form = OutputForm::VgmFile;
    result.bytes = std::move(exported.value.bytes);
    result.report.identity = exported.value.fmNotes + exported.value.psgNotes +
                             exported.value.rf5c164Notes + exported.value.pwmNotes +
                             exported.value.dacNotes;
    result.report.diagnostics = exported.value.diagnostics;
    result.report.diagnostics.emplace_back(
        "VGM 1.71: " + std::to_string(result.bytes.size()) + " bytes, " +
        std::to_string(exported.value.fmNotes) + " FM, " +
        std::to_string(exported.value.psgNotes) + " PSG, " +
        std::to_string(exported.value.dacNotes) + " DAC, " +
        std::to_string(exported.value.rf5c164Notes) + " RF5C164, " +
        std::to_string(exported.value.pwmNotes) + " PWM note(s)");
    return {.value = std::move(result), .error = {}};
  }

 private:
  std::string_view id_;
};

const GenesisInputDriver kGenesisInput;
const std::array<GenesisOutputDriver, 4> kGenesisOutputs{{
    GenesisOutputDriver("genesis"),
    GenesisOutputDriver("segacd"),
    GenesisOutputDriver("genesis32x"),
    GenesisOutputDriver("segacd32x"),
}};

}  // namespace

const InputDriver* builtinGenesisInputDriver() noexcept { return &kGenesisInput; }
const OutputDriver* builtinGenesisOutputDriver(std::size_t index) noexcept {
  return index < kGenesisOutputs.size() ? &kGenesisOutputs[index] : nullptr;
}

}  // namespace akseq::driver
