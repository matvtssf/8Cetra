#include "akseq/driver/driver_repository.h"

#include "akseq/base/path_text.h"
#include "akseq/codec/snes/snes_export_base.h"
#include "akseq/config/driver.h"
#include "akseq/driver/registry.h"

#include <cstdlib>
#include <fstream>
#include <system_error>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#elif defined(__APPLE__)
#include <mach-o/dyld.h>
#endif

namespace akseq::driver {
namespace {

std::filesystem::path appDirectory() {
#ifdef _WIN32
  std::wstring path;
  for (int attempt = 0; attempt < 4; ++attempt) {
    path.resize(static_cast<std::size_t>(MAX_PATH) * (attempt + 1));
    const DWORD written = GetModuleFileNameW(nullptr, path.data(), static_cast<DWORD>(path.size()));
    if (written == 0) break;
    if (written < path.size()) {
      path.resize(written);
      std::filesystem::path exePath(path);
      return exePath.parent_path();
    }
  }
#elif defined(__APPLE__)
  std::uint32_t size = 0;
  (void)_NSGetExecutablePath(nullptr, &size);
  if (size > 0) {
    std::string buf(size, '\0');
    if (_NSGetExecutablePath(buf.data(), &size) == 0) {
      std::error_code ec;
      const auto canon = std::filesystem::weakly_canonical(std::filesystem::path(buf.c_str()), ec);
      return (ec ? std::filesystem::path(buf.c_str()) : canon).parent_path();
    }
  }
#endif
  std::error_code ec;
  return std::filesystem::current_path(ec);
}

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

bool isSafePathSegment(std::string_view segment) noexcept {
  if (segment.empty() || segment == "." || segment == "..") return false;
  for (const char c : segment) {
    if (c == '/' || c == '\\' || c == ':' || c == '\0') return false;
  }
  return true;
}

bool writeFileAtomic(const std::filesystem::path& target,
                     std::span<const std::uint8_t> bytes) {
  std::error_code ec;
  std::filesystem::path tmp = target;
  tmp += ".tmp";
  {
    std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
    if (!out) return false;
    out.write(reinterpret_cast<const char*>(bytes.data()),
              static_cast<std::streamsize>(bytes.size()));
    out.flush();
    if (!out.good()) {
      out.close();
      std::filesystem::remove(tmp, ec);
      return false;
    }
    out.close();
    if (!out) {
      std::filesystem::remove(tmp, ec);
      return false;
    }
  }
  std::filesystem::rename(tmp, target, ec);
  if (ec) {
    std::filesystem::remove(tmp, ec);
    return false;
  }
  return true;
}

}  // namespace

std::filesystem::path libraryRootPath() {
  std::error_code ec;
  // A CHECK RUN MAY REDIRECT THE LIBRARY ROOT (`AKSEQ_LIBRARY_DIR`), so a verification can exercise the cache
  // question and the stores without writing into the user's real cache — and without leaving a stored cache
  // behind that would make the NEXT interactive load silently skip the question ("an existing cache is left
  // alone"). Deliberately first, so a redirected run cannot fall back to the real directory. The same
  // _dupenv_s rule as `AKSEQ_INSTRUMENT_DIR` (instrument_catalog.cpp): MSVC deprecates getenv and the returned
  // pointer is a buffer another thread could invalidate.
  std::string overrideDir;
#if defined(_MSC_VER)
  char* raw = nullptr;
  std::size_t rawLen = 0;
  if (_dupenv_s(&raw, &rawLen, "AKSEQ_LIBRARY_DIR") == 0 && raw != nullptr) {
    overrideDir.assign(raw);
    std::free(raw);
  }
#else
  const char* raw = std::getenv("AKSEQ_LIBRARY_DIR");
  if (raw != nullptr) overrideDir.assign(raw);
#endif
  if (!overrideDir.empty()) return std::filesystem::path(overrideDir);

  // 1. Check beside executable first
  const std::filesystem::path exeDir = appDirectory();
  if (isDirectory(exeDir / "library")) {
    return exeDir / "library";
  }

  // 2. Search upward from current working directory
  std::filesystem::path here = std::filesystem::current_path(ec);
  for (int depth = 0; depth < kMaxWalkDepth && !ec && !here.empty(); ++depth) {
    const std::filesystem::path candidate = here / "library";
    if (isDirectory(candidate)) return candidate;
    const std::filesystem::path parent = here.parent_path();
    if (parent == here) break;
    here = parent;
  }
  // Default to a folder beside executable or current working directory
  if (!exeDir.empty()) return exeDir / "library";
  return std::filesystem::current_path(ec) / "library";
}

std::filesystem::path driverDirectory(std::string_view driverId) {
  if (!isSafePathSegment(driverId)) return {};
  return libraryRootPath() / "drivers" / std::string(driverId);
}

std::filesystem::path soundBankDirectory(std::string_view gameId) {
  if (!isSafePathSegment(gameId)) return {};
  return libraryRootPath() / "banks" / std::string(gameId);
}

std::filesystem::path sampleDirectory() {
  return libraryRootPath() / "samples";
}

std::filesystem::path samplePath(std::string_view name) {
  if (!isSafePathSegment(name)) return {};
  const std::filesystem::path candidate = sampleDirectory() / std::string(name);
  if (isRegularFile(candidate)) return candidate;
  return {};
}

std::filesystem::path driverEnginePath(std::string_view driverId) {
  const std::filesystem::path dir = driverDirectory(driverId);
  if (dir.empty() || !isDirectory(dir)) return {};
  // FF9's container store wins over an older raw driver.bin the moment it exists (the FF9 load
  // migrates the raw store; see the ff9 naming note in storeDriverEngine).
  if (driverId == "ff9") {
    const std::filesystem::path container = dir / "ff9.psf";
    if (isRegularFile(container)) return container;
  }
  const std::filesystem::path bin = dir / "driver.bin";
  if (isRegularFile(bin)) return bin;
  if (driverId == "ff8" && isRegularFile(dir / "ff8.psflib")) return dir / "ff8.psflib";
  // THE FF9 STORE IS THE USER'S OWN .psf CONTAINER since the 2026-11-12 Zelda round: the export's
  // base check and the FF9 writer's self-contained compose both need a parseable FF9 document (the
  // PS-X EXE boot header is the user's own file's), and the older raw 0xF0000 prefix store could
  // serve neither. `driver.bin` stays first so an old raw store still answers (the FF9 load migrates
  // it to the container shape on its next store decision).
  if (driverId == "ff9" && isRegularFile(dir / "ff9.psf")) return dir / "ff9.psf";
  if (driverId == "ffx" && isRegularFile(dir / "ffx.psf2lib")) return dir / "ffx.psf2lib";
  return {};
}

bool hasDriverEngine(std::string_view driverId) {
  return !driverEnginePath(driverId).empty();
}

bool hasGameCache(std::string_view gameId) {
  if (!isSafePathSegment(gameId)) return false;
  if (hasDriverEngine(gameId)) return true;
  const std::filesystem::path bankDir = soundBankDirectory(gameId);
  if (isDirectory(bankDir)) {
    std::error_code ec;
    auto iter = std::filesystem::directory_iterator(bankDir, ec);
    if (!ec && iter != std::filesystem::directory_iterator()) return true;
  }
  // Also check if loose sample library or instrument json exists under library/banks/<gameId>.*
  const std::filesystem::path rootBanks = libraryRootPath() / "banks";
  if (isDirectory(rootBanks)) {
    std::string prefix = std::string(gameId) + ".";
    std::error_code ec;
    for (const auto& entry : std::filesystem::directory_iterator(rootBanks, ec)) {
      if (entry.is_regular_file(ec)) {
        std::string filename = entry.path().filename().string();
        if (filename.rfind(prefix, 0) == 0) return true;
      }
    }
  }
  const std::filesystem::path driverDir = driverDirectory(gameId);
  if (isDirectory(driverDir)) {
    std::error_code ec;
    auto iter = std::filesystem::directory_iterator(driverDir, ec);
    if (!ec && iter != std::filesystem::directory_iterator()) return true;
  }
  return false;
}

bool clearGameCache(std::string_view gameId) {
  if (!isSafePathSegment(gameId)) return false;
  std::error_code ec;
  bool removedAny = false;
  const std::filesystem::path bankDir = soundBankDirectory(gameId);
  if (!bankDir.empty() && std::filesystem::exists(bankDir, ec)) {
    ec.clear();
    if (std::filesystem::remove_all(bankDir, ec) > 0) removedAny = true;
  }
  ec.clear();
  const std::filesystem::path rootBanks = libraryRootPath() / "banks";
  if (isDirectory(rootBanks)) {
    const std::string prefix = std::string(gameId) + ".";
    std::vector<std::filesystem::path> looseToRemove;
    for (const auto& entry : std::filesystem::directory_iterator(rootBanks, ec)) {
      if (entry.is_regular_file(ec)) {
        const std::string filename = entry.path().filename().string();
        if (filename.rfind(prefix, 0) == 0) looseToRemove.push_back(entry.path());
      }
    }
    for (const auto& path : looseToRemove) {
      ec.clear();
      if (std::filesystem::remove(path, ec)) removedAny = true;
    }
  }
  ec.clear();
  const std::filesystem::path driverDir = driverDirectory(gameId);
  if (!driverDir.empty() && std::filesystem::exists(driverDir, ec)) {
    ec.clear();
    if (std::filesystem::remove_all(driverDir, ec) > 0) removedAny = true;
  }
  return removedAny;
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
  if (in.bad()) {
    return failResult<std::vector<std::uint8_t>>(
        base::Code::Io, "I/O error reading " + akseq::base::pathText(target));
  }
  return base::Result<std::vector<std::uint8_t>>{std::move(bytes), base::Error{}};
}

bool storeDriverEngine(std::string_view driverId, std::span<const std::uint8_t> bytes) {
  if (bytes.empty() || !isSafePathSegment(driverId)) return false;
  std::error_code ec;
  const std::filesystem::path dir = driverDirectory(driverId);
  if (dir.empty()) return false;
  std::filesystem::create_directories(dir, ec);
  if (ec) return false;

  std::string filename = "driver.bin";
  if (driverId == "ff8") filename = "ff8.psflib";
  // FF9's store is the user's own .psf CONTAINER since the 2026-11-12 Zelda round — the FF9 export's
  // base check and the writer's self-contained compose both need a parseable FF9 document (the boot
  // header is the user's own file's), and the older raw 0xF0000 prefix could serve neither.
  else if (driverId == "ff9") filename = "ff9.psf";
  else if (driverId == "ffx") filename = "ffx.psf2lib";

  return writeFileAtomic(dir / filename, bytes);
}

bool storeSoundBank(std::string_view gameId, std::span<const std::uint8_t> data,
                    std::string_view filename) {
  if (data.empty() || !isSafePathSegment(gameId) || !isSafePathSegment(filename)) return false;
  std::error_code ec;
  const std::filesystem::path dir = soundBankDirectory(gameId);
  if (dir.empty()) return false;
  std::filesystem::create_directories(dir, ec);
  if (ec) return false;

  return writeFileAtomic(dir / std::string(filename), data);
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

bool driverIsReadOnly(std::string_view driverId) {
  const OutputDriver* driver = outputDriverById(driverId);
  return driver != nullptr && driver->isReadOnly();
}

std::string driverRequirementDescription(std::string_view driverId) {
  if (driverId == "ff8") return "Requires FF8 sound driver (open an FF8 PSF / ff8.psflib)";
  if (driverId == "ff9") return "Requires FF9 sound driver (open an FF9 PSF)";
  if (driverId == "ffx") return "Requires FFX sound driver (open an FFX PSF2 / ffx.psf2lib)";
  return "Requires " + std::string(driverId) + " sound driver";
}

}  // namespace akseq::driver
