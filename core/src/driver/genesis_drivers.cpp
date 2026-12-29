#include "akseq/driver/genesis_drivers.h"

#include "akseq/codec/genesis/genesis_import.h"
#include "akseq/codec/genesis/cda_import.h"
#include "akseq/driver/driver.h"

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

// The three Genesis-family catalogue targets (genesis, segacd, genesis32x) are
// playback-only in this build: VGM/native export is disabled until a real driver
// output decision is made.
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
  [[nodiscard]] bool isReadOnly() const noexcept override { return true; }
  [[nodiscard]] bool canEncode(const OutputRequest&) const noexcept override { return false; }

  [[nodiscard]] base::Result<OutputResult> encode(const OutputRequest&) const override {
    OutputResult result;
    result.report.diagnostics.emplace_back(
        std::string(id_) + " output: Genesis-family targets are playback-only in this build (VGM/native export disabled)");
    return {.value = std::move(result),
            .error = {.code = base::Code::UnsupportedValue,
                      .detail = "Sega Genesis / Sega CD / 32X native export is disabled (playback-only)"}};
  }

 private:
  std::string_view id_;
};

const GenesisInputDriver kGenesisInput;
const std::array<GenesisOutputDriver, 3> kGenesisOutputs{{
    GenesisOutputDriver("genesis"),
    GenesisOutputDriver("segacd"),
    GenesisOutputDriver("genesis32x"),
}};

}  // namespace

const InputDriver* builtinGenesisInputDriver() noexcept { return &kGenesisInput; }
const OutputDriver* builtinGenesisOutputDriver(std::size_t index) noexcept {
  return index < kGenesisOutputs.size() ? &kGenesisOutputs[index] : nullptr;
}

}  // namespace akseq::driver
