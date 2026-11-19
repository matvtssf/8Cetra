#include "akseq/project/recovery.h"

#include "akseq/base/path_text.h"

#include <algorithm>
#include <cstdlib>
#include <fstream>
#include <string_view>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#else
#include <cerrno>
#include <csignal>
#include <unistd.h>
#endif

namespace akseq::project {
namespace {

std::string envString(const char* name) {
#ifdef _MSC_VER
  char* buf = nullptr;
  std::size_t len = 0;
  if (_dupenv_s(&buf, &len, name) == 0 && buf != nullptr) {
    std::string out(buf);
    std::free(buf);
    return out;
  }
  return {};
#else
  const char* val = std::getenv(name);
  return val == nullptr ? std::string() : std::string(val);
#endif
}

std::string escapeField(std::string_view text) {
  std::string out;
  out.reserve(text.size());
  for (const char c : text) {
    switch (c) {
      case '\\': out += "\\\\"; break;
      case '\n': out += "\\n"; break;
      case '\r': out += "\\r"; break;
      default: out += c; break;
    }
  }
  return out;
}

std::string unescapeField(std::string_view text) {
  std::string out;
  out.reserve(text.size());
  for (std::size_t i = 0; i < text.size(); ++i) {
    if (text[i] == '\\' && i + 1 < text.size()) {
      switch (text[i + 1]) {
        case '\\': out += '\\'; ++i; break;
        case 'n': out += '\n'; ++i; break;
        case 'r': out += '\r'; ++i; break;
        default: out += text[i]; break;
      }
    } else {
      out += text[i];
    }
  }
  return out;
}

bool parseU64(const std::string& text, std::uint64_t& out) {
  if (text.empty()) return false;
  char* end = nullptr;
  const unsigned long long val = std::strtoull(text.c_str(), &end, 10);
  if (end == text.c_str() || *end != '\0') return false;
  out = static_cast<std::uint64_t>(val);
  return true;
}

bool parseI64(const std::string& text, std::int64_t& out) {
  if (text.empty()) return false;
  char* end = nullptr;
  const long long val = std::strtoll(text.c_str(), &end, 10);
  if (end == text.c_str() || *end != '\0') return false;
  out = static_cast<std::int64_t>(val);
  return true;
}

bool writeTextAtomic(const std::filesystem::path& target,
                     const std::string& content,
                     std::string* error) {
  std::error_code ec;
  if (target.has_parent_path()) {
    std::filesystem::create_directories(target.parent_path(), ec);
  }
#ifdef _WIN32
  const std::filesystem::path temp =
      target.parent_path() / (target.filename().string() + ".tmp-" + std::to_string(currentProcessId()));
  const std::wstring tmpW = temp.wstring();
  const std::wstring dstW = target.wstring();
  HANDLE file = CreateFileW(tmpW.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                            FILE_ATTRIBUTE_NORMAL, nullptr);
  if (file == INVALID_HANDLE_VALUE) {
    if (error != nullptr) *error = "Failed to open recovery metadata for writing";
    return false;
  }
  const char* ptr = content.data();
  std::size_t remaining = content.size();
  while (remaining > 0) {
    const DWORD chunk = static_cast<DWORD>(std::min<std::size_t>(remaining, 1u << 20));
    DWORD written = 0;
    if (!WriteFile(file, ptr, chunk, &written, nullptr) || written != chunk) {
      CloseHandle(file);
      DeleteFileW(tmpW.c_str());
      if (error != nullptr) *error = "Failed to write recovery metadata";
      return false;
    }
    ptr += written;
    remaining -= written;
  }
  if (!FlushFileBuffers(file)) {
    CloseHandle(file);
    DeleteFileW(tmpW.c_str());
    if (error != nullptr) *error = "Failed to flush recovery metadata";
    return false;
  }
  CloseHandle(file);
  if (!MoveFileExW(tmpW.c_str(), dstW.c_str(),
                   MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
    DeleteFileW(tmpW.c_str());
    if (error != nullptr) *error = "Failed to replace recovery metadata";
    return false;
  }
  return true;
#else
  const std::filesystem::path temp = target.parent_path() / (target.filename().string() + ".tmp");
  {
    std::ofstream out(temp, std::ios::binary | std::ios::trunc);
    if (!out) {
      if (error != nullptr) *error = "Failed to open recovery metadata for writing";
      return false;
    }
    out.write(content.data(), static_cast<std::streamsize>(content.size()));
    out.flush();
    if (!out) {
      std::filesystem::remove(temp, ec);
      if (error != nullptr) *error = "Failed to write recovery metadata";
      return false;
    }
  }
  std::filesystem::rename(temp, target, ec);
  if (ec) {
    std::filesystem::remove(temp, ec);
    if (error != nullptr) *error = "Failed to replace recovery metadata";
    return false;
  }
  return true;
#endif
}

RecoveryMetadata parseMetaFile(const std::filesystem::path& metaFile, std::uint64_t fallbackPid) {
  RecoveryMetadata meta;
  meta.pid = fallbackPid;
  std::ifstream in(metaFile, std::ios::binary);
  if (!in) return meta;
  std::string line;
  while (std::getline(in, line)) {
    if (!line.empty() && line.back() == '\r') line.pop_back();
    const std::size_t eq = line.find('=');
    if (eq == std::string::npos) continue;
    const std::string key = line.substr(0, eq);
    const std::string val = unescapeField(line.substr(eq + 1));
    if (key == "pid") {
      std::uint64_t parsed = 0;
      if (parseU64(val, parsed)) meta.pid = parsed;
    } else if (key == "savedUnixSeconds") {
      std::int64_t parsed = 0;
      if (parseI64(val, parsed)) meta.savedUnixSeconds = parsed;
    } else if (key == "songTitle") {
      meta.songTitle = val;
    } else if (key == "sourceDriver") {
      meta.sourceDriver = val;
    } else if (key == "targetDriver") {
      meta.targetDriver = val;
    } else if (key == "projectPath") {
      meta.projectPath = val;
    } else if (key == "songPath") {
      meta.songPath = val;
    }
  }
  return meta;
}

}  // namespace

std::filesystem::path resolveRecoveryRootDir() {
  const std::string overrideDir = envString("AKSEQ_RECOVERY_DIR");
  if (!overrideDir.empty()) {
    return std::filesystem::path(overrideDir);
  }
  const std::string appData = envString("APPDATA");
  if (!appData.empty()) {
    return std::filesystem::path(appData) / "8Cetra" / "recovery";
  }
  std::error_code ec;
  return std::filesystem::current_path(ec) / "8Cetra_recovery";
}

std::uint64_t currentProcessId() noexcept {
#ifdef _WIN32
  return static_cast<std::uint64_t>(GetCurrentProcessId());
#else
  return static_cast<std::uint64_t>(::getpid());
#endif
}

bool isProcessAlive(std::uint64_t pid) noexcept {
  if (pid == 0) return false;
  if (pid == currentProcessId()) return true;
#ifdef _WIN32
  if (pid > 0xFFFFFFFFull) return false;
  HANDLE proc = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, static_cast<DWORD>(pid));
  if (proc != nullptr) {
    DWORD exitCode = 0;
    const BOOL ok = GetExitCodeProcess(proc, &exitCode);
    CloseHandle(proc);
    return ok != 0 && exitCode == STILL_ACTIVE;
  }
  return GetLastError() == ERROR_ACCESS_DENIED;
#else
  const int rc = ::kill(static_cast<pid_t>(pid), 0);
  if (rc == 0) return true;
  return errno == EPERM;
#endif
}

std::filesystem::path sessionDirForPid(const std::filesystem::path& rootDir, std::uint64_t pid) {
  return rootDir / ("session-" + std::to_string(pid));
}

bool writeRecoverySession(const std::filesystem::path& rootDir,
                          const Project& project,
                          const RecoveryMetadata& meta,
                          std::string* error) {
  const std::uint64_t pid = meta.pid != 0 ? meta.pid : currentProcessId();
  const std::filesystem::path dir = sessionDirForPid(rootDir, pid);
  std::error_code ec;
  std::filesystem::create_directories(dir, ec);
  if (!std::filesystem::is_directory(dir, ec)) {
    if (error != nullptr) *error = "Could not create recovery directory: " + base::pathText(dir);
    return false;
  }

  // Always embed full sample bytes into recovery snapshots so a crash after toggling off
  // sample embedding on normal saves still recovers all sound banks completely.
  Project embedded = project;
  embedded.embedSamples = true;

  const std::filesystem::path projFile = dir / "recovery.8ct";
  if (!saveProject(base::pathText(projFile), embedded, error).has_value()) {
    return false;
  }

  std::string metaText;
  metaText.reserve(256);
  metaText += "pid=" + std::to_string(pid) + "\n";
  metaText += "savedUnixSeconds=" + std::to_string(meta.savedUnixSeconds) + "\n";
  metaText += "songTitle=" + escapeField(meta.songTitle) + "\n";
  metaText += "sourceDriver=" + escapeField(meta.sourceDriver) + "\n";
  metaText += "targetDriver=" + escapeField(meta.targetDriver) + "\n";
  metaText += "projectPath=" + escapeField(meta.projectPath) + "\n";
  metaText += "songPath=" + escapeField(meta.songPath) + "\n";

  const std::filesystem::path metaFile = dir / "session.txt";
  return writeTextAtomic(metaFile, metaText, error);
}

std::vector<RecoveryEntry> scanRecoverableSessions(
    const std::filesystem::path& rootDir,
    std::function<bool(std::uint64_t)> aliveCheck) {
  std::vector<RecoveryEntry> entries;
  std::error_code ec;
  if (rootDir.empty() || !std::filesystem::is_directory(rootDir, ec)) {
    return entries;
  }
  const auto checkAlive = aliveCheck ? aliveCheck : std::function<bool(std::uint64_t)>(isProcessAlive);
  for (const auto& entry : std::filesystem::directory_iterator(rootDir, ec)) {
    if (ec) break;
    if (!entry.is_directory(ec)) continue;
    const std::string name = entry.path().filename().string();
    constexpr std::string_view kPrefix = "session-";
    if (name.rfind(kPrefix, 0) != 0 || name.size() <= kPrefix.size()) continue;
    std::uint64_t folderPid = 0;
    if (!parseU64(name.substr(kPrefix.size()), folderPid) || folderPid == 0) continue;

    const std::filesystem::path projFile = entry.path() / "recovery.8ct";
    if (!std::filesystem::is_regular_file(projFile, ec)) continue;
    const std::uintmax_t size = std::filesystem::file_size(projFile, ec);
    if (ec || size == 0) continue;

    const std::filesystem::path metaFile = entry.path() / "session.txt";
    RecoveryMetadata meta = std::filesystem::is_regular_file(metaFile, ec)
                                ? parseMetaFile(metaFile, folderPid)
                                : RecoveryMetadata{folderPid};
    if (meta.pid == 0) meta.pid = folderPid;
    if (checkAlive(meta.pid)) continue;

    RecoveryEntry out;
    out.sessionDir = entry.path();
    out.projectFile = projFile;
    out.metaFile = metaFile;
    out.meta = std::move(meta);
    entries.push_back(std::move(out));
  }

  std::sort(entries.begin(), entries.end(),
            [](const RecoveryEntry& a, const RecoveryEntry& b) {
              if (a.meta.savedUnixSeconds != b.meta.savedUnixSeconds) {
                return a.meta.savedUnixSeconds > b.meta.savedUnixSeconds;
              }
              return a.meta.pid > b.meta.pid;
            });
  return entries;
}

bool removeRecoverySession(const std::filesystem::path& sessionDir) {
  if (sessionDir.empty()) return false;
  std::error_code ec;
  std::filesystem::remove_all(sessionDir, ec);
  return !ec;
}

bool markCleanExitAndRemove(const std::filesystem::path& rootDir, std::uint64_t pid) {
  if (rootDir.empty()) return false;
  const std::uint64_t resolvedPid = pid != 0 ? pid : currentProcessId();
  return removeRecoverySession(sessionDirForPid(rootDir, resolvedPid));
}

}  // namespace akseq::project
