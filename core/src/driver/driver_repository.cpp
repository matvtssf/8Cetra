#include "akseq/driver/driver_repository.h"

#include "akseq/base/path_text.h"
#include "akseq/codec/snes/snes_export_base.h"
#include "akseq/config/driver.h"
#include "akseq/driver/registry.h"

#include <fstream>
#include <system_error>

namespace akseq::driver {
namespace {

template <class T>
base::Result<T> failResult(base::Code code, std::string detail) {
  return base::Result<T>{T{}, base::Error{code, std::move(detail), 0}};
}

constexpr int kMaxWalkDepth = 6;

bool isDirectory(const std::filesystem::path& p) {
  std::error_code ec;
  return std::filesystem::is_directory(p, ec);
}

bool isRegularFile(const std::filesystem::path& p) {
  std::error_code ec;
  return std::filesystem::is_regular_file(p, ec);
}

}  // namespace

std::filesystem::path libraryRootPath() {
  std::error_code ec;
  std::filesystem::path here = std::filesystem::current_path(ec);
  for (int depth = 0; depth < kMaxWalkDepth && !ec && !here.empty(); ++depth) {
    const std::filesystem::path candidate = here / "library";
    if (isDirectory(candidate)) return candidate;
    const std::filesystem::path parent = here.parent_path();
    if (parent == here) break;
    here = parent;
  }
  // Default to a folder beside current working directory
  return std::filesystem::current_path(ec) / "library";
}

std::filesystem::path driverDirectory(std::string_view driverId) {
  return libraryRootPath() / "drivers" / std::string(driverId);
}

std::filesystem::path soundBankDirectory(std::string_view gameId) {
  return libraryRootPath() / "banks" / std::string(gameId);
}

std::filesystem::path sampleDirectory() {
  return libraryRootPath() / "samples";
}

std::filesystem::path samplePath(std::string_view name) {
  const std::filesystem::path candidate = sampleDirectory() / std::string(name);
  if (isRegularFile(candidate)) return candidate;
  return {};
}

std::filesystem::path driverEnginePath(std::string_view driverId) {
  const std::filesystem::path dir = driverDirectory(driverId);
  if (!isDirectory(dir)) return {};
  const std::filesystem::path bin = dir / "driver.bin";
  if (isRegularFile(bin)) return bin;
  if (driverId == "ff8" && isRegularFile(dir / "ff8.psflib")) return dir / "ff8.psflib";
  if (driverId == "ffx" && isRegularFile(dir / "ffx.psf2lib")) return dir / "ffx.psf2lib";
  return {};
}

bool hasDriverEngine(std::string_view driverId) {
  return !driverEnginePath(driverId).empty();
}

base::Result<std::vector<std::uint8_t>> loadDriverEngine(std::string_view driverId) {
  const std::filesystem::path target = driverEnginePath(driverId);
  if (target.empty()) {
    return failResult<std::vector<std::uint8_t>>(
        base::Code::Io, "No driver engine stored for " + std::string(driverId));
  }

  std::ifstream in(target, std::ios::binary);
  if (!in) {
    return failResult<std::vector<std::uint8_t>>(
        base::Code::Io, "Cannot open " + akseq::base::pathText(target));
  }
  std::vector<std::uint8_t> bytes((std::istreambuf_iterator<char>(in)),
                                  std::istreambuf_iterator<char>());
  return base::Result<std::vector<std::uint8_t>>{std::move(bytes), base::Error{}};
}

bool storeDriverEngine(std::string_view driverId, std::span<const std::uint8_t> bytes) {
  if (bytes.empty() || driverId.empty()) return false;
  std::error_code ec;
  const std::filesystem::path dir = driverDirectory(driverId);
  std::filesystem::create_directories(dir, ec);
  if (ec) return false;

  std::string filename = "driver.bin";
  if (driverId == "ff8") filename = "ff8.psflib";
  else if (driverId == "ffx") filename = "ffx.psf2lib";

  const std::filesystem::path target = dir / filename;
  std::ofstream out(target, std::ios::binary | std::ios::trunc);
  if (!out) return false;
  out.write(reinterpret_cast<const char*>(bytes.data()),
            static_cast<std::streamsize>(bytes.size()));
  return out.good();
}

bool isDriverUnlocked(std::string_view driverId) {
  const OutputDriver* driver = outputDriverById(driverId);
  if (driver == nullptr) return false;
  if (!driver->wantsDriverBase()) return true;

  // SNES writers have built-in reference snapshots
  if (config::akaoVersionFamily(driver->version()) == config::AkaoVersionFamily::Snes) {
    if (!codec::snes::suppliedSnesExportBase(driverId).empty()) return true;
  }

  // Otherwise requires stored driver engine
  return hasDriverEngine(driverId);
}

std::string driverRequirementDescription(std::string_view driverId) {
  if (driverId == "ff8") return "Requires FF8 sound driver (open an FF8 PSF / ff8.psflib)";
  if (driverId == "ff9") return "Requires FF9 sound driver (open an FF9 PSF)";
  if (driverId == "ffx") return "Requires FFX sound driver (open an FFX PSF2 / ffx.psf2lib)";
  return "Requires " + std::string(driverId) + " sound driver";
}

}  // namespace akseq::driver
