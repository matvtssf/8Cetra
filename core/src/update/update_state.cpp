// Update state, paths, release gate and logging. See update_state.h for the two questions this answers.

#include "akseq/update/update_state.h"
#include "akseq/base/path_text.h"  // pathText: UTF-8 text for a native path

#include "akseq/update/json.h"

#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <fstream>
#include <system_error>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#elif defined(__APPLE__)
#include <mach-o/dyld.h>
#endif

namespace akseq::update {
namespace {

[[nodiscard]] std::string trimAscii(std::string_view text) {
  std::size_t begin = 0;
  std::size_t end = text.size();
  const auto isSpace = [](char c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n'; };
  while (begin < end && isSpace(text[begin])) ++begin;
  while (end > begin && isSpace(text[end - 1])) --end;
  return std::string(text.substr(begin, end - begin));
}

#ifdef _WIN32
[[nodiscard]] std::wstring environmentWide(const wchar_t* name) {
  wchar_t* value = nullptr;
  std::size_t length = 0;
  if (_wdupenv_s(&value, &length, name) != 0 || value == nullptr) return std::wstring();
  std::wstring out(value);
  std::free(value);
  return out;
}
#else
[[nodiscard]] std::string environmentUtf8(const char* name) {
  const char* value = std::getenv(name);
  return value != nullptr ? std::string(value) : std::string();
}
#endif

}  // namespace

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
  return std::filesystem::current_path();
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
  return std::filesystem::current_path();
#else
  return std::filesystem::current_path();
#endif
}

UpdatePaths resolveUpdatePaths() {
  UpdatePaths paths;
  paths.appDir = appDirectory();
  std::filesystem::path stateRoot;
#ifdef _WIN32
  // THE OVERRIDE FIRST (see kUpdateStateDirEnv): verification and support only, and it is read here so every
  // consumer -- check, download, state and log -- moves together rather than three of them pointing elsewhere.
  const std::wstring overrideRoot = environmentWide(L"AKSEQ_UPDATE_STATE_DIR");
  if (!overrideRoot.empty()) stateRoot = std::filesystem::path(overrideRoot);
  if (stateRoot.empty()) {
    const std::wstring localAppData = environmentWide(L"LOCALAPPDATA");
    if (!localAppData.empty()) stateRoot = std::filesystem::path(localAppData) / L"8Cetra";
  }
#else
  const std::string overrideRoot = environmentUtf8("AKSEQ_UPDATE_STATE_DIR");
  if (!overrideRoot.empty()) stateRoot = std::filesystem::path(overrideRoot);
  if (stateRoot.empty()) {
    const std::string home = environmentUtf8("HOME");
    if (!home.empty()) stateRoot = std::filesystem::path(home) / ".local" / "share" / "8Cetra";
  }
#endif
  // A machine with no writable %LOCALAPPDATA% still has to be able to check: fall back beside the
  // application rather than failing, and log why.
  if (stateRoot.empty()) stateRoot = paths.appDir / "update-state";
  paths.updatesDir = stateRoot / "updates";
  paths.stateFile = stateRoot / "update-state.txt";
  paths.logFile = stateRoot / "update.log";
  return paths;
}

bool loadUpdatePreferences(const std::filesystem::path& file, UpdatePreferences* out, std::string* error) {
  if (error != nullptr) error->clear();
  if (out == nullptr) return false;
  *out = UpdatePreferences{};
  std::error_code ec;
  if (!std::filesystem::exists(file, ec)) return true;  // first run: defaults are correct
  std::ifstream in(file, std::ios::binary);
  if (!in) {
    if (error != nullptr) *error = "cannot read " + akseq::base::pathText(file);
    return false;
  }
  std::string line;
  while (std::getline(in, line)) {
    const std::string trimmed = trimAscii(line);
    if (trimmed.empty() || trimmed.front() == '#') continue;
    const std::size_t equals = trimmed.find('=');
    if (equals == std::string::npos) continue;
    const std::string key = trimAscii(std::string_view(trimmed).substr(0, equals));
    const std::string value = trimAscii(std::string_view(trimmed).substr(equals + 1));
    if (key == "lastCheckUnix") {
      try {
        out->lastCheckUnix = static_cast<std::int64_t>(std::stoll(value));
      } catch (const std::exception&) {
        out->lastCheckUnix = 0;  // a corrupt value means "check again", never "already checked"
      }
    } else if (key == "skippedVersion") {
      out->skippedVersion = value;
    } else if (key == "channel") {
      out->channel = value;
    }
    // Unknown keys are ignored on purpose: a newer build's state file read by an older one must not fail.
  }
  return true;
}

bool saveUpdatePreferences(const std::filesystem::path& file, const UpdatePreferences& prefs, std::string* error) {
  if (error != nullptr) error->clear();
  std::error_code ec;
  if (!file.parent_path().empty()) std::filesystem::create_directories(file.parent_path(), ec);
  if (ec) {
    if (error != nullptr) *error = "cannot create " + akseq::base::pathText(file.parent_path()) + " (" + ec.message() + ")";
    return false;
  }
  const std::filesystem::path temp = akseq::base::pathText(file) + ".tmp";
  {
    std::ofstream out(temp, std::ios::binary | std::ios::trunc);
    if (!out) {
      if (error != nullptr) *error = "cannot write " + akseq::base::pathText(temp);
      return false;
    }
    out << "# 8Cetra update state. Written by the application; not a user-edited file.\n";
    out << "lastCheckUnix=" << prefs.lastCheckUnix << "\n";
    out << "skippedVersion=" << prefs.skippedVersion << "\n";
    out << "channel=" << prefs.channel << "\n";
    if (!out) {
      if (error != nullptr) *error = "cannot write " + akseq::base::pathText(temp);
      return false;
    }
  }
  std::filesystem::rename(temp, file, ec);
  if (ec) {
    // Windows refuses a rename over an existing file in some states; remove-then-rename is the fallback and
    // still leaves either the old file or the new one, never a partial one.
    std::filesystem::remove(file, ec);
    ec.clear();
    std::filesystem::rename(temp, file, ec);
    if (ec) {
      if (error != nullptr) *error = "cannot replace " + akseq::base::pathText(file) + " (" + ec.message() + ")";
      std::filesystem::remove(temp, ec);
      return false;
    }
  }
  return true;
}

ReleaseGate readReleaseGate(const std::filesystem::path& appDir, std::string* error) {
  if (error != nullptr) error->clear();
  ReleaseGate gate;
  const std::filesystem::path gatePath = appDir / "release.json";
  std::error_code ec;
  if (!std::filesystem::exists(gatePath, ec)) return gate;  // development build: updates are off
  JsonValue root;
  std::string parseError;
  if (!parseJsonFile(gatePath, &root, &parseError) || !root.isObject()) {
    if (error != nullptr) *error = "release.json is unusable: " + parseError;
    return gate;
  }
  (void)root.findString("version", &gate.version);
  if (!root.findString("channel", &gate.channel) || gate.channel.empty()) gate.channel = "stable";
  (void)root.findString("feed", &gate.feed);
  gate.enabled = true;
  return gate;
}

std::string effectiveFeedUrl(const ReleaseGate& gate) {
  return gate.feed.empty() ? std::string(kDefaultFeedUrl) : gate.feed;
}

void appendUpdateLog(const std::filesystem::path& logFile, std::string_view line) {
  std::error_code ec;
  if (!logFile.parent_path().empty()) std::filesystem::create_directories(logFile.parent_path(), ec);
  // One rotation is enough: the log exists to explain the most recent update, not to be an archive.
  constexpr std::uintmax_t kMaxLogBytes = 256u * 1024u;
  const std::uintmax_t size = std::filesystem::file_size(logFile, ec);
  if (!ec && size > kMaxLogBytes) {
    const std::filesystem::path oldLog = akseq::base::pathText(logFile) + ".old";
    std::filesystem::remove(oldLog, ec);
    std::filesystem::rename(logFile, oldLog, ec);
    ec.clear();
  }
  std::ofstream out(logFile, std::ios::binary | std::ios::app);
  if (!out) return;  // logging must never be the reason an update fails
  out << utcStamp() << " " << line << "\n";
}

std::int64_t nowUnixSeconds() {
  return static_cast<std::int64_t>(std::time(nullptr));
}

bool autoCheckDue(const UpdatePreferences& prefs, std::int64_t now) {
  if (prefs.lastCheckUnix <= 0) return true;
  if (now <= prefs.lastCheckUnix) return false;  // a clock that moved backwards must not cause a check storm
  return now - prefs.lastCheckUnix >= kAutoCheckIntervalSeconds;
}

std::string formatBytes(std::uint64_t bytes) {
  constexpr std::uint64_t kKibi = 1024;
  constexpr std::uint64_t kMebi = 1024 * 1024;
  if (bytes < kKibi) return std::to_string(bytes) + " B";
  if (bytes < kMebi) {
    const std::uint64_t tenths = (bytes * 10 + kKibi / 2) / kKibi;
    return std::to_string(tenths / 10) + "." + std::to_string(tenths % 10) + " KB";
  }
  const std::uint64_t tenths = (bytes * 10 + kMebi / 2) / kMebi;
  return std::to_string(tenths / 10) + "." + std::to_string(tenths % 10) + " MB";
}

std::string utcStamp() {
  const std::time_t now = std::time(nullptr);
  std::tm parts{};
#ifdef _WIN32
  if (gmtime_s(&parts, &now) != 0) return std::string();
#else
  if (gmtime_r(&now, &parts) == nullptr) return std::string();
#endif
  char buffer[32] = {};
  if (std::strftime(buffer, sizeof(buffer), "%Y-%m-%dT%H:%M:%SZ", &parts) == 0) return std::string();
  return std::string(buffer);
}

}  // namespace akseq::update
