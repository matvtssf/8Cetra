// The self-installer's filesystem and process half. See update_install.h for the design and why the swap
// happens in a copy of the executable running from outside the folder it replaces.

#include "akseq/update/update_install.h"
#include "akseq/base/path_text.h"  // pathText: UTF-8 text for a native path

#include "akseq/base/sha256.h"
#include "akseq/update/json.h"
#include "akseq/update/update_feed.h"
#include "akseq/update/update_state.h"
#ifdef AKSEQ_HAVE_UPDATE_ZIP
#include "akseq/update/zip_reader.h"
#endif

#include <algorithm>
#include <cstdint>
#include <fstream>
#include <iterator>
#include <string>
#include <system_error>
#include <vector>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#endif

namespace akseq::update {
namespace {

std::string lowerAscii(std::string_view text) {
  std::string out(text);
  for (char& c : out) {
    if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
  }
  return out;
}

// A path relative to the package/application root, '/'-separated and lower-cased: the key every preservation
// and verification comparison uses. Manifest paths are published with '/' because that is the ZIP spelling.
std::string normaliseRelative(const std::filesystem::path& relative) {
  std::string text = relative.generic_string();
  for (char& c : text) {
    if (c == '\\') c = '/';
  }
  return lowerAscii(text);
}

bool pathHasTraversal(const std::filesystem::path& relative) {
  for (const std::filesystem::path& part : relative) {
    if (part == "..") return true;
  }
  return false;
}

#ifdef _WIN32
std::wstring wideFromUtf8(std::string_view text) {
  if (text.empty()) return std::wstring();
  const int writable = MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0);
  if (writable <= 0) return std::wstring();
  std::wstring out(static_cast<std::size_t>(writable), L'\0');
  MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), out.data(), writable);
  return out;
}

std::string utf8FromWide(std::wstring_view text) {
  if (text.empty()) return std::string();
  const int writable = WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0,
                                           nullptr, nullptr);
  if (writable <= 0) return std::string();
  std::string out(static_cast<std::size_t>(writable), '\0');
  WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), out.data(), writable, nullptr, nullptr);
  return out;
}
#endif

std::filesystem::path pathFromUtf8(std::string_view text) {
#ifdef _WIN32
  return std::filesystem::path(wideFromUtf8(text));
#else
  return std::filesystem::path(std::string(text));
#endif
}

std::string utf8OfPath(const std::filesystem::path& path) {
#ifdef _WIN32
  return utf8FromWide(path.wstring());
#else
  return akseq::base::pathText(path);
#endif
}

// Minimal JSON string quoting for the swapper's config file. The file carries paths, so backslashes and quotes
// are the characters that matter; control characters are escaped so any path round-trips.
std::string jsonEscape(std::string_view text) {
  std::string out;
  out.reserve(text.size() + 8);
  for (const char c : text) {
    switch (c) {
      case '\\':
        out += "\\\\";
        break;
      case '"':
        out += "\\\"";
        break;
      case '\n':
        out += "\\n";
        break;
      case '\r':
        out += "\\r";
        break;
      case '\t':
        out += "\\t";
        break;
      default:
        out.push_back(c);
        break;
    }
  }
  return out;
}

#ifdef AKSEQ_HAVE_UPDATE_ZIP
std::string zipErrorName(ZipError error) {
  switch (error) {
    case ZipError::Ok:
      return "ok";
    case ZipError::Io:
      return "i/o error";
    case ZipError::Format:
      return "not a valid zip";
    case ZipError::Unsupported:
      return "unsupported zip feature";
    case ZipError::TooLarge:
      return "archive too large";
    case ZipError::UnsafePath:
      return "unsafe entry path";
    case ZipError::CrcMismatch:
      return "checksum mismatch";
    case ZipError::DecompressFailed:
      return "decompression failed";
  }
  return "unknown zip error";
}
#endif  // AKSEQ_HAVE_UPDATE_ZIP

void logLine(const std::filesystem::path& logFile, const std::string& message) {
  if (!logFile.empty()) appendUpdateLog(logFile, message);
}

#ifdef _WIN32

std::wstring quoteArgument(const std::wstring& value) {
  // Double any embedded quote, then wrap. Paths cannot contain '"' on Windows, but a command line that is
  // assembled by string concatenation has to be correct for every argument it can receive, not most.
  std::wstring escaped;
  escaped.reserve(value.size() + 2);
  for (const wchar_t c : value) {
    if (c == L'"') escaped.push_back(L'\\');
    escaped.push_back(c);
  }
  return L"\"" + escaped + L"\"";
}

std::string windowsErrorText(DWORD code) {
  return "Windows error " + std::to_string(static_cast<unsigned long>(code));
}

// Starts `exe` and, when `capturePath` is set, redirects its stdout/stderr there. Returns the process id;
// 0 means creation failed. The caller owns nothing: handles are closed here.
DWORD startProcess(const std::filesystem::path& exe, const std::wstring& arguments, const std::filesystem::path& workingDir,
                   const std::filesystem::path* capturePath, std::string* detail) {
  std::wstring command = quoteArgument(exe.wstring()) + L" " + arguments;
  STARTUPINFOW startup{};
  startup.cb = sizeof(startup);
  HANDLE capture = nullptr;
  SECURITY_ATTRIBUTES security{};
  if (capturePath != nullptr) {
    security.nLength = sizeof(security);
    security.bInheritHandle = TRUE;
    capture = CreateFileW(capturePath->wstring().c_str(), GENERIC_WRITE | GENERIC_READ,
                          FILE_SHARE_READ | FILE_SHARE_WRITE, &security, CREATE_ALWAYS, FILE_ATTRIBUTE_TEMPORARY,
                          nullptr);
    if (capture == INVALID_HANDLE_VALUE) {
      if (detail != nullptr) *detail = "cannot create the output capture file";
      return 0;
    }
    startup.dwFlags |= STARTF_USESTDHANDLES;
    startup.hStdOutput = capture;
    startup.hStdError = capture;
    startup.hStdInput = nullptr;
  }
  PROCESS_INFORMATION process{};
  const BOOL created = CreateProcessW(exe.wstring().c_str(), command.data(), nullptr, nullptr,
                                      capturePath != nullptr ? TRUE : FALSE, CREATE_NO_WINDOW, nullptr,
                                      workingDir.wstring().c_str(), &startup, &process);
  if (capture != nullptr) CloseHandle(capture);
  if (!created) {
    if (detail != nullptr) *detail = "cannot start " + utf8OfPath(exe) + ": " + windowsErrorText(GetLastError());
    return 0;
  }
  CloseHandle(process.hThread);
  CloseHandle(process.hProcess);
  return process.dwProcessId;
}

#endif  // _WIN32

// Reads a small text file without assuming it exists.
std::string readSmallFile(const std::filesystem::path& path) {
  std::ifstream in(path, std::ios::binary);
  if (!in) return std::string();
  return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
}

// A RUNNABLE 64-BIT WINDOWS IMAGE, CHECKED FROM ITS HEADERS BEFORE ANY CreateProcess.
//
// WHY THIS EXISTS. Windows does not fail silently for every invalid .exe: a file it interprets as a 16-bit
// application pops the system "Unsupported 16-Bit Application" dialog, which needs a human to click OK. That
// dialog appeared on the user's desktop during the updater's own rollback test, where a fake "8Cetra.exe" was
// staged on purpose to force a failed launch. A corrupt or hostile download must never be able to do that:
// reading the MZ/PE headers is a few bytes, needs no OS call, and turns "the new build cannot start" into a
// silent, loggable rollback.
bool isRunnable64BitExecutable(const std::filesystem::path& path) {
  std::ifstream in(path, std::ios::binary);
  if (!in) return false;
  unsigned char dos[64] = {};
  in.read(reinterpret_cast<char*>(dos), static_cast<std::streamsize>(sizeof(dos)));
  if (in.gcount() != static_cast<std::streamsize>(sizeof(dos))) return false;
  if (dos[0] != 'M' || dos[1] != 'Z') return false;
  const std::uint32_t peOffset = static_cast<std::uint32_t>(dos[0x3C]) |
                                 (static_cast<std::uint32_t>(dos[0x3D]) << 8) |
                                 (static_cast<std::uint32_t>(dos[0x3E]) << 16) |
                                 (static_cast<std::uint32_t>(dos[0x3F]) << 24);
  // A sanity bound: the COFF header cannot live inside the DOS header, and a corrupt offset must not seek to 4 GB.
  if (peOffset < 64 || peOffset > 1024u * 1024u) return false;
  in.seekg(static_cast<std::streamoff>(peOffset), std::ios::beg);
  unsigned char coff[6] = {};  // "PE\0\0" + the Machine field
  in.read(reinterpret_cast<char*>(coff), static_cast<std::streamsize>(sizeof(coff)));
  if (in.gcount() != static_cast<std::streamsize>(sizeof(coff))) return false;
  if (coff[0] != 'P' || coff[1] != 'E' || coff[2] != 0 || coff[3] != 0) return false;
  const std::uint16_t machine = static_cast<std::uint16_t>(coff[4]) | (static_cast<std::uint16_t>(coff[5]) << 8);
  // IMAGE_FILE_MACHINE_AMD64. A 32-bit image is refused as firmly as garbage: this application is 64-bit, so a
  // 32-bit payload is the wrong build, not an older one.
  return machine == 0x8664u;
}

}  // namespace

std::string sanitizeVersionComponent(std::string_view version) {
  std::string safeVersion(version);
  for (char& c : safeVersion) {
    const bool keep = (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                      c == '.' || c == '-' || c == '_';
    if (!keep) c = '_';
  }
  if (safeVersion.empty() || safeVersion == "." || safeVersion == ".." ||
      safeVersion.find("..") != std::string::npos) {
    safeVersion = "next";
  }
  return safeVersion;
}

std::filesystem::path stagingDirFor(const std::filesystem::path& appDir, std::string_view version) {
  return appDir.parent_path() / (akseq::base::pathText(appDir.filename()) + ".update-" + sanitizeVersionComponent(version));
}

bool appDirIsWritable(const std::filesystem::path& appDir, std::string* why) {
  std::error_code ec;
  if (!std::filesystem::is_directory(appDir, ec)) {
    if (why != nullptr) *why = "the application folder does not exist";
    return false;
  }
  // The staging folder is a sibling and the swap renames both, so the PARENT must accept a new directory
  // just as much as the application folder accepts a new file.
  const std::filesystem::path parent = appDir.parent_path();
  if (parent.empty()) {
    if (why != nullptr) *why = "the application folder is a drive root";
    return false;
  }
  const std::filesystem::path probeDir = parent / (std::filesystem::path(".8cetra-write-probe-") += std::to_string(nowUnixSeconds()));
  std::filesystem::create_directories(probeDir, ec);
  if (ec) {
    if (why != nullptr) *why = "cannot create a folder beside the application (" + ec.message() + ")";
    return false;
  }
  std::filesystem::remove_all(probeDir, ec);

  const std::filesystem::path probeFile = appDir / ".8cetra-write-probe.txt";
  {
    std::ofstream out(probeFile, std::ios::binary | std::ios::trunc);
    if (!out) {
      if (why != nullptr) *why = "the application folder is not writable";
      return false;
    }
    out << "probe\n";
  }
  std::filesystem::remove(probeFile, ec);
  return true;
}

bool verifyFileSha256(const std::filesystem::path& file, std::string_view expectedHex, std::string* detail) {
  std::ifstream in(file, std::ios::binary);
  if (!in) {
    if (detail != nullptr) *detail = "cannot read " + utf8OfPath(file);
    return false;
  }
  akseq::base::Sha256 hasher;
  std::vector<char> buffer(1024 * 1024);
  for (;;) {
    in.read(buffer.data(), static_cast<std::streamsize>(buffer.size()));
    const std::streamsize got = in.gcount();
    if (got <= 0) break;
    hasher.update(std::span<const std::uint8_t>(reinterpret_cast<const std::uint8_t*>(buffer.data()),
                                                static_cast<std::size_t>(got)));
  }
  if (in.bad()) {
    if (detail != nullptr) *detail = "short read on " + utf8OfPath(file);
    return false;
  }
  const std::string actual = hasher.hex();
  if (actual != lowerAscii(expectedHex)) {
    if (detail != nullptr) {
      *detail = "SHA-256 mismatch for " + utf8OfPath(file) + ": expected " + lowerAscii(expectedHex) + ", got " + actual;
    }
    return false;
  }
  return true;
}

bool verifyFileSha256Text(const std::filesystem::path& file, std::string_view checksumFileBody, std::string* detail) {
  // "<hex>  <filename>" per the sha256sum convention; some tools emit extra whitespace or a leading "*".
  std::string_view body = checksumFileBody;
  while (!body.empty() && (body.front() == ' ' || body.front() == '\t' || body.front() == '\r' || body.front() == '\n')) {
    body.remove_prefix(1);
  }
  const std::size_t hexEnd = body.find_first_of(" \t\r\n");
  std::string_view hex = hexEnd == std::string_view::npos ? body : body.substr(0, hexEnd);
  if (hex.size() > 0 && hex.front() == '*') hex.remove_prefix(1);
  if (hex.size() != 64) {
    if (detail != nullptr) *detail = "the published checksum is not a SHA-256 digest";
    return false;
  }
  return verifyFileSha256(file, hex, detail);
}

bool PackageManifest::contains(std::string_view relativePath) const {
  const std::string wanted = lowerAscii(relativePath);
  for (const File& file : files) {
    if (lowerAscii(file.path) == wanted) return true;
  }
  return false;
}

bool loadPackageManifest(const std::filesystem::path& manifestPath, PackageManifest* out, std::string* error) {
  if (error != nullptr) error->clear();
  if (out == nullptr) return false;
  *out = PackageManifest{};
  JsonValue root;
  std::string parseError;
  if (!parseJsonFile(manifestPath, &root, &parseError)) {
    if (error != nullptr) *error = "the package manifest is unusable: " + parseError;
    return false;
  }
  if (!root.isObject()) {
    if (error != nullptr) *error = "the package manifest is not a JSON object";
    return false;
  }
  (void)root.findString("version", &out->version);
  const std::vector<JsonValue>* files = nullptr;
  if (root.findArray("files", &files) && files != nullptr) {
    for (const JsonValue& element : *files) {
      if (!element.isObject()) continue;
      PackageManifest::File file;
      if (!element.findString("path", &file.path) || file.path.empty()) continue;
      (void)element.findString("sha256", &file.sha256);
      // A manifest path is attacker-reachable if the release asset is replaced; refuse traversal here so
      // every consumer of `files` can treat the strings as package-relative.
      const std::filesystem::path relative = std::filesystem::path(file.path);
      if (relative.is_absolute() || pathHasTraversal(relative)) {
        if (error != nullptr) *error = "the package manifest contains an unsafe path: " + file.path;
        return false;
      }
      out->files.push_back(std::move(file));
    }
  }
  return true;
}

bool normalizeStagedPayload(const std::filesystem::path& stagingDir, std::string* detail) {
  std::error_code ec;
  if (std::filesystem::is_regular_file(stagingDir / kAppExeName, ec)) return true;  // already a payload root
  std::vector<std::filesystem::path> directories;
  for (std::filesystem::directory_iterator it(stagingDir, std::filesystem::directory_options::skip_permission_denied, ec), end;
       it != end; it.increment(ec)) {
    if (ec) {
      if (detail != nullptr) *detail = "cannot read the unpacked update (" + ec.message() + ")";
      return false;
    }
    std::error_code entryError;
    if (it->is_directory(entryError) && !entryError) directories.push_back(it->path());
  }
  // A flat archive with several top-level entries is not the wrapped shape; the validation step names what is
  // actually missing. Only the unambiguous single-wrapper case is rewritten here.
  if (directories.size() != 1) return true;
  const std::filesystem::path root = directories.front();
  if (!std::filesystem::is_regular_file(root / kAppExeName, ec)) return true;
  std::vector<std::filesystem::path> entries;
  for (std::filesystem::directory_iterator it(root, std::filesystem::directory_options::skip_permission_denied, ec), end;
       it != end; it.increment(ec)) {
    if (ec) {
      if (detail != nullptr) *detail = "cannot read the unpacked update's wrapper folder (" + ec.message() + ")";
      return false;
    }
    entries.push_back(it->path());
  }
  for (const std::filesystem::path& entry : entries) {
    const std::filesystem::path destination = stagingDir / entry.filename();
    std::error_code existsError;
    if (std::filesystem::exists(destination, existsError)) {
      if (detail != nullptr) *detail = "the unpacked update has a duplicate entry: " + utf8OfPath(entry.filename());
      return false;
    }
    std::filesystem::rename(entry, destination, existsError);
    if (existsError) {
      if (detail != nullptr) *detail = "cannot unwrap " + utf8OfPath(entry.filename()) + " (" + existsError.message() + ")";
      return false;
    }
  }
  std::filesystem::remove(root, ec);
  return true;
}

bool extractPackage(const std::filesystem::path& packagePath, const std::filesystem::path& stagingDir,
                    std::string* detail) {
  std::error_code ec;
  std::filesystem::remove_all(stagingDir, ec);
  std::filesystem::create_directories(stagingDir, ec);
  if (ec) {
    if (detail != nullptr) *detail = "cannot create the staging folder (" + ec.message() + ")";
    return false;
  }
#ifdef AKSEQ_HAVE_UPDATE_ZIP
  const ZipResult result = extractArchiveFile(packagePath, stagingDir);
  if (!result) {
    if (detail != nullptr) *detail = "cannot unpack the update (" + zipErrorName(result.error) + ": " + result.detail + ")";
    std::filesystem::remove_all(stagingDir, ec);
    return false;
  }
  // The published archive wraps its contents in an `8Cetra/` directory; the rest of the installer wants the
  // payload at the root, so unwrap that one level here rather than teaching every step about it.
  if (!normalizeStagedPayload(stagingDir, detail)) {
    std::filesystem::remove_all(stagingDir, ec);
    return false;
  }
  return true;
#else
  // A build configured before the archive reader landed. Refuse rather than install an unverified folder.
  (void)packagePath;
  if (detail != nullptr) *detail = "this build has no ZIP reader, so the update cannot be unpacked";
  std::filesystem::remove_all(stagingDir, ec);
  return false;
#endif
}

bool validateStagedPayload(const std::filesystem::path& stagingDir, std::string_view expectedVersion,
                           const PackageManifest* manifest, std::string* detail) {
  const std::filesystem::path exe = stagingDir / kAppExeName;
  std::error_code ec;
  if (!std::filesystem::is_regular_file(exe, ec)) {
    if (detail != nullptr) *detail = "the update package does not contain " + std::string(kAppExeName);
    return false;
  }
  // BEFORE probeExeVersion, which is the first thing that would CreateProcess it: see isRunnable64BitExecutable
  // for the system dialog an invalid image produces.
  if (!isRunnable64BitExecutable(exe)) {
    if (detail != nullptr) {
      *detail = std::string(kAppExeName) + " in the update package is not a runnable 64-bit executable";
    }
    return false;
  }
  // BEFORE probing or executing anything, verify expectedVersion and all manifest file hashes so no
  // tampered executable is ever launched.
  Version expected;
  if (!parseVersion(expectedVersion, &expected)) {
    if (detail != nullptr) *detail = "cannot parse expected version '" + std::string(expectedVersion) + "'";
    return false;
  }
  std::size_t verified = 0;
  if (manifest != nullptr) {
    if (!manifest->version.empty()) {
      Version manifestVersion;
      if (parseVersion(manifest->version, &manifestVersion)) {
        if (manifestVersion.major != expected.major || manifestVersion.minor != expected.minor ||
            manifestVersion.patch != expected.patch) {
          if (detail != nullptr) {
            *detail = "the package manifest is for version " + manifest->version + ", not " + std::string(expectedVersion);
          }
          return false;
        }
      }
    }
    for (const PackageManifest::File& file : manifest->files) {
      const std::filesystem::path relative = std::filesystem::path(file.path);
      if (relative.is_absolute() || pathHasTraversal(relative)) {
        if (detail != nullptr) *detail = "the package manifest contains an unsafe path: " + file.path;
        return false;
      }
      const std::filesystem::path staged = stagingDir / relative;
      if (!std::filesystem::is_regular_file(staged, ec)) {
        if (detail != nullptr) *detail = "the update package is missing " + file.path;
        return false;
      }
      if (!file.sha256.empty()) {
        std::string mismatch;
        if (!verifyFileSha256(staged, file.sha256, &mismatch)) {
          if (detail != nullptr) *detail = mismatch;
          return false;
        }
      }
      ++verified;
    }
  }
  const std::string probed = probeExeVersion(exe);
  if (probed.empty()) {
    if (detail != nullptr) *detail = "the updated 8Cetra.exe could not be run to confirm its version";
    return false;
  }
  Version actual;
  if (!parseVersion(probed, &actual)) {
    if (detail != nullptr) *detail = "cannot compare versions: expected '" + std::string(expectedVersion) + "', probed '" + probed + "'";
    return false;
  }
  if (expected.major != actual.major || expected.minor != actual.minor || expected.patch != actual.patch) {
    if (detail != nullptr) {
      *detail = "the update package is version " + probed + " but the release advertised " + std::string(expectedVersion);
    }
    return false;
  }
  if (manifest == nullptr) {
    if (detail != nullptr) *detail = "no package manifest was published; the version check passed";
    return true;
  }
  if (detail != nullptr) *detail = std::to_string(verified) + " packaged file(s) verified";
  return true;
}

bool preserveUserFiles(const std::filesystem::path& appDir, const std::filesystem::path& stagingDir,
                       const PackageManifest* oldManifest, std::string* detail) {
  std::error_code ec;
  if (!std::filesystem::is_directory(appDir, ec)) {
    if (detail != nullptr) *detail = "the application folder does not exist";
    return false;
  }
  std::size_t copied = 0;
  for (std::filesystem::recursive_directory_iterator it(appDir, std::filesystem::directory_options::skip_permission_denied, ec), end;
       it != end; it.increment(ec)) {
    if (ec) break;
    const std::filesystem::directory_entry& entry = *it;
    std::error_code entryError;
    if (!entry.is_regular_file(entryError) || entryError) continue;
    const std::filesystem::path relative = std::filesystem::relative(entry.path(), appDir, entryError);
    if (entryError || relative.empty() || pathHasTraversal(relative)) continue;
    const std::string key = normaliseRelative(relative);
    // A file the OLD package shipped is replaced by the new version (or deliberately dropped); only files
    // the package never shipped are the user's and must survive.
    if (oldManifest != nullptr && oldManifest->contains(key)) continue;
    const std::filesystem::path destination = stagingDir / relative;
    std::error_code existsError;
    if (std::filesystem::exists(destination, existsError)) continue;  // the new package owns this path
    std::filesystem::create_directories(destination.parent_path(), entryError);
    if (entryError) {
      if (detail != nullptr) *detail = "cannot keep " + key + " (" + entryError.message() + ")";
      return false;
    }
    std::filesystem::copy_file(entry.path(), destination, std::filesystem::copy_options::none, entryError);
    if (entryError) {
      if (detail != nullptr) *detail = "cannot keep " + key + " (" + entryError.message() + ")";
      return false;
    }
    ++copied;
  }
  if (detail != nullptr) *detail = "kept " + std::to_string(copied) + " file(s) that the package does not ship";
  return true;
}

std::string probeExeVersion(const std::filesystem::path& exePath) {
#ifdef _WIN32
  std::error_code ec;
  if (!std::filesystem::is_regular_file(exePath, ec)) return std::string();
  // Never CreateProcess an image that is not a PE64: Windows answers some invalid files with a modal
  // "Unsupported 16-Bit Application" dialog, which a background update has no business showing anyone.
  if (!isRunnable64BitExecutable(exePath)) return std::string();
  // THE CAPTURE FILE LIVES BESIDE THE EXE BEING PROBED, not in %TEMP%. The staged payload is already a folder
  // the update owns and can write, and a temporary directory is not guaranteed writable to the application on
  // every profile (the end-to-end test's environment denies it) -- a probe that needs a writable %TEMP% would
  // refuse a perfectly good payload for a reason that has nothing to do with the payload.
  const std::filesystem::path capture =
      exePath.parent_path() / (".8cetra-version-" + std::to_string(GetCurrentProcessId()) + ".txt");
  std::string detail;
  const DWORD pid = startProcess(exePath, L"--version", exePath.parent_path(), &capture, &detail);
  if (pid == 0) return std::string();
  HANDLE process = OpenProcess(SYNCHRONIZE | PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
  if (process != nullptr) {
    const DWORD waited = WaitForSingleObject(process, 15000);
    DWORD exitCode = 1;
    GetExitCodeProcess(process, &exitCode);
    CloseHandle(process);
    if (waited == WAIT_TIMEOUT) {
      HANDLE killer = OpenProcess(PROCESS_TERMINATE, FALSE, pid);
      if (killer != nullptr) {
        TerminateProcess(killer, 1);
        CloseHandle(killer);
      }
      std::filesystem::remove(capture, ec);
      return std::string();
    }
    if (exitCode != 0) {
      std::filesystem::remove(capture, ec);
      return std::string();
    }
  }
  const std::string output = readSmallFile(capture);
  std::filesystem::remove(capture, ec);
  // THE BANNER STARTS WITH THE PRODUCT NAME, WHOSE "8" IS NOT A VERSION DIGIT. `--version` prints
  // "8Cetra 0.8.2"; taking the first digit found parsed that leading 8 as a bare major version and failed --
  // which is how the first real end-to-end update refused its own correctly built payload with "could not be
  // run to confirm its version". Scan for a major.minor[.patch] token instead, starting at a digit that is not
  // embedded in a word.
  const auto isDigit = [](char c) { return c >= '0' && c <= '9'; };
  const auto isWordChar = [](char c) {
    return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
  };
  for (std::size_t start = 0; start < output.size(); ++start) {
    if (!isDigit(output[start])) continue;
    if (start > 0 && isWordChar(output[start - 1])) continue;
    std::size_t end = start;
    int dots = 0;
    while (end < output.size()) {
      const char c = output[end];
      if (isDigit(c)) {
        ++end;
      } else if (c == '.' && dots < 2) {
        ++dots;
        ++end;
      } else {
        break;
      }
    }
    if (dots < 1) continue;  // a bare number ("8") is not a version
    Version parsed;
    if (parseVersion(std::string_view(output).substr(start, end - start), &parsed)) return parsed.string();
    start = end > start ? end - 1 : start;
  }
  return std::string();
#else
  (void)exePath;
  return std::string();
#endif
}

bool waitForProcessExit(std::uint32_t pid, std::uint32_t timeoutMs) {
#ifdef _WIN32
  if (pid == 0) return true;
  HANDLE process = OpenProcess(SYNCHRONIZE, FALSE, pid);
  if (process == nullptr) return true;  // already gone, or never existed
  const DWORD waited = WaitForSingleObject(process, timeoutMs);
  CloseHandle(process);
  return waited == WAIT_OBJECT_0;
#else
  (void)pid;
  (void)timeoutMs;
  return true;
#endif
}

ApplyResult applyUpdate(const ApplyRequest& request) {
  ApplyResult result;
  std::error_code ec;
  const auto fail = [&result, &request](const std::string& message) {
    result.ok = false;
    result.detail = message;
    logLine(request.logFile, "apply-update failed: " + message);
    return result;
  };

  if (request.appDir.filename().empty() || request.appDir.parent_path().empty()) {
    return fail("the application folder is a drive root and cannot be replaced");
  }
  if (!std::filesystem::is_directory(request.appDir, ec)) {
    return fail("the application folder does not exist: " + utf8OfPath(request.appDir));
  }
  if (!std::filesystem::is_directory(request.stagingDir, ec)) {
    return fail("the staged update does not exist: " + utf8OfPath(request.stagingDir));
  }
  logLine(request.logFile, "apply-update: replacing " + utf8OfPath(request.appDir) + " with " + utf8OfPath(request.stagingDir));

  if (request.waitPid != 0 && !waitForProcessExit(request.waitPid, 120000)) {
    return fail("the running application did not exit");
  }

  std::string writableWhy;
  if (!appDirIsWritable(request.appDir, &writableWhy)) {
    return fail("cannot replace this installation in place: " + writableWhy);
  }

  // The backup lives beside the application, so the rename stays on one volume and cannot half-copy.
  const std::filesystem::path parent = request.appDir.parent_path();
  std::filesystem::path backup = parent / (akseq::base::pathText(request.appDir.filename()) + "-old-" + std::to_string(nowUnixSeconds()));
  for (int attempt = 0; attempt < 100 && std::filesystem::exists(backup, ec); ++attempt) {
    backup = parent / (akseq::base::pathText(request.appDir.filename()) + "-old-" + std::to_string(nowUnixSeconds()) + "-" +
                       std::to_string(attempt));
    ec.clear();
  }
  result.backupDir = backup;

  if (request.dryRun) {
    result.ok = true;
    result.detail = "dry run: would move " + utf8OfPath(request.appDir) + " to " + utf8OfPath(backup) +
                    " and stage the new build in its place";
    logLine(request.logFile, result.detail);
    return result;
  }

  std::filesystem::rename(request.appDir, backup, ec);
  if (ec) {
    return fail("cannot move the old installation aside (" + ec.message() + ")");
  }
  logLine(request.logFile, "apply-update: old installation moved to " + utf8OfPath(backup));

  std::filesystem::rename(request.stagingDir, request.appDir, ec);
  if (ec) {
    std::error_code restoreError;
    std::filesystem::rename(backup, request.appDir, restoreError);
    result.detail = "cannot move the new build into place (" + ec.message() + ")";
    if (restoreError) {
      result.detail += "; AND THE OLD INSTALLATION COULD NOT BE RESTORED: " + restoreError.message();
      result.backupDir = backup;  // leave the path in the result so the UI/log can tell the user where it is
    } else {
      result.detail += "; the old installation was restored";
      result.backupDir.clear();
    }
    return fail(result.detail);
  }
  logLine(request.logFile, "apply-update: new build staged in place at " + utf8OfPath(request.appDir));

  if (!request.relaunch) {
    result.ok = true;
    result.detail = "updated in place";
    logLine(request.logFile, "apply-update: done (no relaunch requested)");
    return result;
  }

  // ONE ROLLBACK PATH, used by every way the new build can fail to run. It renames the moved-aside installation
  // back and reports why; the rejected folder is kept as "-failed-" so the log (and a human) can see what it was.
  const auto rollback = [&result, &request, &backup, &parent](const std::string& message) {
    std::filesystem::path failed = parent / (akseq::base::pathText(request.appDir.filename()) + "-failed-" + std::to_string(nowUnixSeconds()));
    std::error_code moveError;
    std::filesystem::rename(request.appDir, failed, moveError);
    std::filesystem::rename(backup, request.appDir, moveError);
    result.rolledBack = true;
    result.ok = false;
    result.detail = message + "; the old installation was restored";
    logLine(request.logFile, "apply-update rollback: " + result.detail);
    return result;
  };

  const std::filesystem::path newExe = request.appDir / kAppExeName;
  // Header check before CreateProcess: an invalid image can produce the modal "Unsupported 16-Bit Application"
  // dialog instead of a clean failure (see isRunnable64BitExecutable).
  if (!isRunnable64BitExecutable(newExe)) {
    return rollback("the new build is not a runnable 64-bit executable");
  }
#ifdef _WIN32
  std::string startDetail;
  const DWORD pid = startProcess(newExe, L"", request.appDir, nullptr, &startDetail);
  if (pid == 0) {
    // The new build cannot even start: put the old one back and say so. This is the difference between a
    // failed update and a broken installation.
    return rollback("the new build could not start (" + startDetail + ")");
  }

  // A new build that dies within a few seconds is a broken build, not a slow start: roll back and keep the
  // log entry. A window that appears (and stays) is the confirmation.
  HANDLE process = OpenProcess(SYNCHRONIZE | PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
  bool diedEarly = false;
  DWORD exitCode = 0;
  if (process != nullptr) {
    const DWORD waited = WaitForSingleObject(process, 5000);
    if (waited == WAIT_OBJECT_0) {
      GetExitCodeProcess(process, &exitCode);
      diedEarly = true;
    }
    CloseHandle(process);
  }
  if (diedEarly) {
    return rollback("the new build exited immediately (code " +
                    std::to_string(static_cast<unsigned long>(exitCode)) + ")");
  }

  result.ok = true;
  result.relaunched = true;
  result.detail = "updated in place; the new build is running";
#else
  result.ok = true;
  result.relaunched = false;
  result.detail = "updated in place";
#endif
  logLine(request.logFile, "apply-update: " + result.detail);
  return result;
}

bool spawnSwapper(const std::filesystem::path& currentExe, const ApplyRequest& request, std::string* detail) {
#ifdef _WIN32
  std::error_code ec;
  const std::filesystem::path tempRoot = std::filesystem::temp_directory_path(ec);
  if (ec) {
    if (detail != nullptr) *detail = "no temporary folder (" + ec.message() + ")";
    return false;
  }
  const std::filesystem::path swapperDir =
      tempRoot / ("8Cetra-update-" + std::to_string(GetCurrentProcessId()) + "-" + std::to_string(nowUnixSeconds()));
  std::filesystem::create_directories(swapperDir, ec);
  if (ec) {
    if (detail != nullptr) *detail = "cannot create " + utf8OfPath(swapperDir) + " (" + ec.message() + ")";
    return false;
  }
  const std::filesystem::path swapper = swapperDir / "8CetraUpdater.exe";
  std::filesystem::copy_file(currentExe, swapper, std::filesystem::copy_options::overwrite_existing, ec);
  if (ec) {
    if (detail != nullptr) *detail = "cannot copy the updater (" + ec.message() + ")";
    return false;
  }
  // THE SWAPPER MUST BE RUNNABLE FROM ITS TEMPORARY FOLDER. This copy is not the package: it sits alone in the
  // temporary directory, and the executable's Qt/MSVC imports resolve from ITS OWN folder, not from the
  // application's. The first end-to-end update died here silently -- the swapper never started, so the
  // application quit and nothing was swapped. Copy the runtime DLLs beside it; the plugins are not needed
  // because the swapper's mode runs before any QApplication exists.
  for (std::filesystem::directory_iterator it(request.appDir,
                                             std::filesystem::directory_options::skip_permission_denied, ec),
       end;
       it != end; it.increment(ec)) {
    if (ec) break;
    std::error_code entryError;
    if (!it->is_regular_file(entryError) || entryError) continue;
    std::string extension = akseq::base::pathText(it->path().extension());
    for (char& c : extension) {
      if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    }
    if (extension != ".dll") continue;
    std::filesystem::copy_file(it->path(), swapperDir / it->path().filename(),
                               std::filesystem::copy_options::overwrite_existing, entryError);
    if (entryError) {
      if (detail != nullptr) {
        *detail = "cannot copy the update helper's runtime (" + utf8OfPath(it->path().filename()) + ": " +
                  entryError.message() + ")";
      }
      return false;
    }
  }
  const std::filesystem::path configPath = swapperDir / kSwapperConfigName;
  if (!writeSwapperConfig(configPath, request, detail)) return false;

  // The only argument is the ASCII flag; the paths are in the config beside the copy, so a non-ASCII
  // %TEMP% or application folder survives the hand-off.
  std::string startDetail;
  if (startProcess(swapper, L"--apply-update", swapperDir, nullptr, &startDetail) == 0) {
    if (detail != nullptr) *detail = startDetail;
    return false;
  }
  logLine(request.logFile, "apply-update: swapper started from " + utf8OfPath(swapper));
  return true;
#else
  (void)currentExe;
  (void)request;
  if (detail != nullptr) *detail = "self-install is only implemented on Windows";
  return false;
#endif
}

bool writeSwapperConfig(const std::filesystem::path& configPath, const ApplyRequest& request, std::string* detail) {
  std::ofstream out(configPath, std::ios::binary | std::ios::trunc);
  if (!out) {
    if (detail != nullptr) *detail = "cannot write " + utf8OfPath(configPath);
    return false;
  }
  out << "{\n"
      << "  \"staging\": \"" << jsonEscape(utf8OfPath(request.stagingDir)) << "\",\n"
      << "  \"target\": \"" << jsonEscape(utf8OfPath(request.appDir)) << "\",\n"
      << "  \"log\": \"" << jsonEscape(utf8OfPath(request.logFile)) << "\",\n"
      << "  \"wait_pid\": " << request.waitPid << ",\n"
      << "  \"relaunch\": " << (request.relaunch ? "true" : "false") << "\n"
      << "}\n";
  if (!out) {
    if (detail != nullptr) *detail = "cannot write " + utf8OfPath(configPath);
    return false;
  }
  return true;
}

bool readSwapperConfig(const std::filesystem::path& configPath, ApplyRequest* request, std::string* detail) {
  if (request == nullptr) {
    if (detail != nullptr) *detail = "no destination for the swapper configuration";
    return false;
  }
  *request = ApplyRequest{};
  JsonValue root;
  std::string parseError;
  if (!parseJsonFile(configPath, &root, &parseError) || !root.isObject()) {
    if (detail != nullptr) *detail = "the swapper configuration is unusable: " + parseError;
    return false;
  }
  std::string staging;
  std::string target;
  std::string logPath;
  if (!root.findString("staging", &staging) || !root.findString("target", &target)) {
    if (detail != nullptr) *detail = "the swapper configuration does not name both folders";
    return false;
  }
  (void)root.findString("log", &logPath);
  std::uint64_t waitPid = 0;
  (void)root.findUint64("wait_pid", &waitPid);
  bool relaunch = false;
  (void)root.findBool("relaunch", &relaunch);
  request->stagingDir = pathFromUtf8(staging);
  request->appDir = pathFromUtf8(target);
  request->logFile = pathFromUtf8(logPath);
  request->waitPid = static_cast<std::uint32_t>(waitPid);
  request->relaunch = relaunch;
  return true;
}

std::filesystem::path swapperConfigPathForCurrentExe() {
  return appDirectory() / kSwapperConfigName;
}

void confirmInstallation(const std::filesystem::path& appDir) {
  std::error_code ec;
  const std::filesystem::path parent = appDir.parent_path();
  if (parent.empty()) return;
  const std::string base = akseq::base::pathText(appDir.filename());
  std::vector<std::filesystem::path> doomed;
  for (std::filesystem::directory_iterator it(parent, std::filesystem::directory_options::skip_permission_denied, ec), end;
       it != end; it.increment(ec)) {
    if (ec) break;
    std::error_code entryError;
    if (!it->is_directory(entryError) || entryError) continue;
    const std::string name = akseq::base::pathText(it->path().filename());
    const bool oldBackup = name.rfind(base + "-old-", 0) == 0;
    const bool failedAttempt = name.rfind(base + "-failed-", 0) == 0;
    // Stale staging folders belong to an attempt that never completed; the current launch means it did not.
    const bool staleStaging = name.rfind(base + ".update-", 0) == 0;
    if (oldBackup || failedAttempt || staleStaging) doomed.push_back(it->path());
  }
  for (const std::filesystem::path& path : doomed) {
    std::error_code removeError;
    std::filesystem::remove_all(path, removeError);
  }
}

}  // namespace akseq::update
