// WinHTTP implementation of the updater's network half. See http_client.h for the contract.

#include "akseq/update/http_client.h"
#include "akseq/base/path_text.h"  // pathText: UTF-8 text for a native path

#include <algorithm>
#include <cstddef>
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
#include <winhttp.h>
#endif

namespace akseq::update {
namespace {

#ifdef _WIN32

std::string windowsErrorText(DWORD code) {
  switch (code) {
    case ERROR_WINHTTP_TIMEOUT:
      return "the connection timed out";
    case ERROR_WINHTTP_NAME_NOT_RESOLVED:
      return "the host name could not be resolved";
    case ERROR_WINHTTP_CANNOT_CONNECT:
      return "the server refused the connection";
    case ERROR_WINHTTP_CONNECTION_ERROR:
      return "the connection failed";
    case ERROR_WINHTTP_SECURE_FAILURE:
      return "TLS certificate validation failed";
    case ERROR_WINHTTP_INVALID_URL:
      return "the URL is invalid";
    case ERROR_WINHTTP_REDIRECT_FAILED:
      return "the redirect policy refused the redirect";
    default:
      break;
  }
  return "WinHTTP error " + std::to_string(static_cast<unsigned long>(code));
}

bool toWide(std::string_view text, std::wstring* out) {
  if (out == nullptr) return false;
  out->clear();
  if (text.empty()) return true;
  const int writable = MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0);
  if (writable <= 0) return false;
  out->resize(static_cast<std::size_t>(writable));
  const int written = MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), out->data(), writable);
  return written == writable;
}

std::string toUtf8(const std::wstring& text) {
  if (text.empty()) return std::string();
  const int writable = WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0, nullptr, nullptr);
  if (writable <= 0) return std::string();
  std::string out(static_cast<std::size_t>(writable), '\0');
  WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), out.data(), writable, nullptr, nullptr);
  return out;
}

// RAII for WinHTTP handles; the updater must not leak a handle on any error path.
struct WinHttpHandle {
  HINTERNET handle = nullptr;
  WinHttpHandle() = default;
  explicit WinHttpHandle(HINTERNET h) : handle(h) {}
  WinHttpHandle(const WinHttpHandle&) = delete;
  WinHttpHandle& operator=(const WinHttpHandle&) = delete;
  WinHttpHandle(WinHttpHandle&& other) noexcept : handle(other.handle) { other.handle = nullptr; }
  WinHttpHandle& operator=(WinHttpHandle&& other) noexcept {
    if (this != &other) {
      if (handle != nullptr) WinHttpCloseHandle(handle);
      handle = other.handle;
      other.handle = nullptr;
    }
    return *this;
  }
  ~WinHttpHandle() {
    if (handle != nullptr) WinHttpCloseHandle(handle);
  }
  [[nodiscard]] bool valid() const { return handle != nullptr; }
};

struct ParsedUrl {
  std::wstring host;
  std::wstring path;
  INTERNET_PORT port = 0;
  bool secure = false;
  bool valid = false;
};

ParsedUrl parseUrl(const std::wstring& url) {
  ParsedUrl parsed;
  URL_COMPONENTS components{};
  components.dwStructSize = sizeof(components);
  wchar_t hostBuffer[256] = {};
  wchar_t pathBuffer[4096] = {};
  components.lpszHostName = hostBuffer;
  components.dwHostNameLength = static_cast<DWORD>(std::size(hostBuffer));
  components.lpszUrlPath = pathBuffer;
  components.dwUrlPathLength = static_cast<DWORD>(std::size(pathBuffer));
  if (!WinHttpCrackUrl(url.c_str(), static_cast<DWORD>(url.size()), 0, &components)) return parsed;
  if (components.nScheme != INTERNET_SCHEME_HTTPS && components.nScheme != INTERNET_SCHEME_HTTP) return parsed;
  parsed.host = hostBuffer;
  parsed.path = pathBuffer;
  if (parsed.path.empty()) parsed.path = L"/";
  parsed.port = components.nPort;
  parsed.secure = components.nScheme == INTERNET_SCHEME_HTTPS;
  parsed.valid = !parsed.host.empty();
  return parsed;
}

bool isAllowedRemoteUpdateHost(std::wstring_view host) {
  std::wstring lowered(host);
  for (wchar_t& c : lowered) {
    if (c >= L'A' && c <= L'Z') c = static_cast<wchar_t>(c - L'A' + L'a');
  }
  while (!lowered.empty() && lowered.back() == L'.') lowered.pop_back();
  if (lowered == L"api.github.com" || lowered == L"github.com" ||
      lowered == L"objects.githubusercontent.com" ||
      lowered == L"release-assets.githubusercontent.com") {
    return true;
  }
  constexpr std::wstring_view kSuffix = L".githubusercontent.com";
  return lowered.size() > kSuffix.size() &&
         lowered.compare(lowered.size() - kSuffix.size(), kSuffix.size(), kSuffix) == 0;
}

bool queryFinalRequestUrl(HINTERNET request, std::wstring* outUrl) {
  if (outUrl == nullptr) return false;
  outUrl->clear();
  DWORD byteLen = 0;
  if (WinHttpQueryOption(request, WINHTTP_OPTION_URL, nullptr, &byteLen)) return false;
  if (GetLastError() != ERROR_INSUFFICIENT_BUFFER || byteLen < sizeof(wchar_t) || byteLen > 65536) {
    return false;
  }
  std::wstring buf(byteLen / sizeof(wchar_t), L'\0');
  if (!WinHttpQueryOption(request, WINHTTP_OPTION_URL, buf.data(), &byteLen)) return false;
  const std::size_t nul = buf.find(L'\0');
  if (nul != std::wstring::npos) buf.resize(nul);
  *outUrl = std::move(buf);
  return !outUrl->empty();
}

// The session and request half shared by fetchText/downloadUrl. On success the caller owns `request` and
// must close it; on failure `error` names the stage.
bool openRequest(std::string_view urlText, WinHttpHandle* session, WinHttpHandle* request, std::string* error) {
  std::wstring url;
  if (!toWide(urlText, &url)) {
    if (error != nullptr) *error = "the URL is not valid UTF-8";
    return false;
  }
  const ParsedUrl parsed = parseUrl(url);
  if (!parsed.valid) {
    if (error != nullptr) *error = "not an http(s) URL: " + std::string(urlText);
    return false;
  }
  // The release feed and its package are published over TLS. Plain http is refused rather than silently
  // downgrading, because the payload is executable. (Local-file sources never reach this function.)
  if (!parsed.secure) {
    if (error != nullptr) *error = "refusing to download over plain http: " + std::string(urlText);
    return false;
  }
  if (!isAllowedRemoteUpdateHost(parsed.host)) {
    if (error != nullptr) *error = "refusing to contact untrusted update host: " + toUtf8(parsed.host);
    return false;
  }

  *session = WinHttpHandle(WinHttpOpen(L"8Cetra updater", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, WINHTTP_NO_PROXY_NAME,
                                       WINHTTP_NO_PROXY_BYPASS, 0));
  if (!session->valid()) {
    if (error != nullptr) *error = "WinHttpOpen failed: " + windowsErrorText(GetLastError());
    return false;
  }
  WinHttpSetTimeouts(session->handle, 15000, 15000, 30000, 30000);

  WinHttpHandle connection(WinHttpConnect(session->handle, parsed.host.c_str(), parsed.port, 0));
  if (!connection.valid()) {
    if (error != nullptr) *error = "cannot connect to " + toUtf8(parsed.host) + ": " + windowsErrorText(GetLastError());
    return false;
  }
  WinHttpHandle opened(WinHttpOpenRequest(connection.handle, L"GET", parsed.path.c_str(), nullptr, WINHTTP_NO_REFERER,
                                          WINHTTP_DEFAULT_ACCEPT_TYPES, WINHTTP_FLAG_SECURE));
  if (!opened.valid()) {
    if (error != nullptr) *error = "WinHttpOpenRequest failed: " + windowsErrorText(GetLastError());
    return false;
  }
  // GitHub answers asset downloads with a redirect to its CDN. Follow redirects, but never https -> http.
  DWORD redirectPolicy = WINHTTP_OPTION_REDIRECT_POLICY_DISALLOW_HTTPS_TO_HTTP;
  WinHttpSetOption(opened.handle, WINHTTP_OPTION_REDIRECT_POLICY, &redirectPolicy, sizeof(redirectPolicy));
  // The GitHub API asks for a JSON accept header; a release-asset download works with the same request.
  const wchar_t* headers = L"Accept: application/vnd.github+json, application/octet-stream, */*\r\n";
  if (!WinHttpSendRequest(opened.handle, headers, static_cast<DWORD>(-1), WINHTTP_NO_REQUEST_DATA, 0, 0, 0)) {
    if (error != nullptr) *error = "WinHttpSendRequest failed: " + windowsErrorText(GetLastError());
    return false;
  }
  if (!WinHttpReceiveResponse(opened.handle, nullptr)) {
    if (error != nullptr) *error = "the server did not answer: " + windowsErrorText(GetLastError());
    return false;
  }
  std::wstring finalUrl;
  if (!queryFinalRequestUrl(opened.handle, &finalUrl)) {
    if (error != nullptr) *error = "could not verify the final update URL after redirects";
    return false;
  }
  const ParsedUrl finalParsed = parseUrl(finalUrl);
  if (!finalParsed.valid || !finalParsed.secure || !isAllowedRemoteUpdateHost(finalParsed.host)) {
    if (error != nullptr) *error = "refusing redirect to untrusted update URL: " + toUtf8(finalUrl);
    return false;
  }
  DWORD status = 0;
  DWORD statusSize = static_cast<DWORD>(sizeof(status));
  if (!WinHttpQueryHeaders(opened.handle, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                           WINHTTP_HEADER_NAME_BY_INDEX, &status, &statusSize, WINHTTP_NO_HEADER_INDEX)) {
    if (error != nullptr) *error = "cannot read the HTTP status: " + windowsErrorText(GetLastError());
    return false;
  }
  if (status != 200) {
    if (error != nullptr) *error = "the server answered HTTP " + std::to_string(static_cast<unsigned long>(status)) +
                                   " for " + std::string(urlText);
    return false;
  }
  *request = WinHttpHandle(opened.handle);
  opened.handle = nullptr;
  return true;
}

std::uint64_t declaredContentLength(HINTERNET request) {
  DWORD length = 0;
  DWORD size = static_cast<DWORD>(sizeof(length));
  if (WinHttpQueryHeaders(request, WINHTTP_QUERY_CONTENT_LENGTH | WINHTTP_QUERY_FLAG_NUMBER,
                          WINHTTP_HEADER_NAME_BY_INDEX, &length, &size, WINHTTP_NO_HEADER_INDEX)) {
    return length;
  }
  return 0;
}

// Reads the response into either a string or a file, in both cases enforcing the byte cap and reporting
// progress. `sink` receives each chunk; it returns false to abort (write failure).
template <typename Sink>
HttpOutcome receiveBody(HINTERNET request, std::uint64_t maxBytes, const ProgressFn& progress, Sink sink,
                        std::string* error) {
  const std::uint64_t total = declaredContentLength(request);
  if (total > maxBytes) {
    if (error != nullptr) *error = "the server declared " + std::to_string(total) + " bytes, past the limit";
    return HttpOutcome::Failed;
  }
  std::vector<std::uint8_t> buffer(64 * 1024);
  std::uint64_t received = 0;
  for (;;) {
    DWORD available = 0;
    if (!WinHttpQueryDataAvailable(request, &available)) {
      if (error != nullptr) *error = "the transfer failed: " + windowsErrorText(GetLastError());
      return HttpOutcome::Failed;
    }
    if (available == 0) break;
    if (received + available > maxBytes) {
      if (error != nullptr) *error = "the response is larger than the allowed limit";
      return HttpOutcome::Failed;
    }
    const DWORD want = available < buffer.size() ? available : static_cast<DWORD>(buffer.size());
    DWORD got = 0;
    if (!WinHttpReadData(request, buffer.data(), want, &got)) {
      if (error != nullptr) *error = "the transfer was interrupted: " + windowsErrorText(GetLastError());
      return HttpOutcome::Failed;
    }
    if (got == 0) break;
    if (!sink(buffer.data(), static_cast<std::size_t>(got))) {
      if (error != nullptr) *error = "the downloaded data could not be written";
      return HttpOutcome::Failed;
    }
    received += got;
    if (progress && !progress(received, total)) return HttpOutcome::Cancelled;
  }
  return HttpOutcome::Ok;
}

#endif  // _WIN32

// UTF-8 text -> filesystem path. `std::filesystem::path(std::string)` would interpret the bytes in the
// process's ANSI code page on Windows, which turns a non-ASCII user folder into a different path.
std::filesystem::path pathFromUtf8(std::string_view text) {
#ifdef _WIN32
  std::wstring wide;
  if (toWide(text, &wide)) return std::filesystem::path(wide);
  return std::filesystem::path(std::string(text));
#else
  return std::filesystem::path(std::string(text));
#endif
}

}  // namespace

std::string_view schemeOf(std::string_view source) {
  const std::size_t colon = source.find("://");
  if (colon == std::string_view::npos) return std::string_view();
  return source.substr(0, colon);
}

bool isUncOrNetworkPath(std::string_view source) {
  if (source.size() >= 2 && ((source[0] == '\\' && source[1] == '\\') || (source[0] == '/' && source[1] == '/'))) {
    return true;
  }
  // file://host/share or file:////server/share
  if (source.size() >= 7) {
    std::string prefix(source.substr(0, 7));
    for (char& c : prefix) {
      if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    }
    if (prefix == "file://") {
      std::string_view rest = source.substr(7);
      if (rest.empty()) return false;
      if (rest.front() == '/') {
        // file:///C:/... is local; file:////server/... is UNC.
        if (rest.size() >= 2 && (rest[1] == '/' || rest[1] == '\\')) return true;
        return false;
      }
      // file://host/... where host != localhost
      const std::size_t slash = rest.find_first_of("/\\");
      std::string host(slash == std::string_view::npos ? rest : rest.substr(0, slash));
      for (char& c : host) {
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
      }
      return host != "localhost";
    }
  }
  return false;
}

bool sourceIsLocal(std::string_view source) {
  if (isUncOrNetworkPath(source)) return false;
  const std::string_view scheme = schemeOf(source);
  if (scheme.empty()) return true;  // a bare path
  std::string lowered(scheme);
  for (char& c : lowered) {
    if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
  }
  return lowered == "file";
}

HttpOutcome fetchText(std::string_view source, std::size_t maxBytes, std::string* body, std::string* error) {
  if (error != nullptr) error->clear();
  if (body == nullptr) {
    if (error != nullptr) *error = "no destination for the feed";
    return HttpOutcome::Failed;
  }
  body->clear();
  if (source.empty()) {
    if (error != nullptr) *error = "no update source";
    return HttpOutcome::Failed;
  }
  if (isUncOrNetworkPath(source)) {
    if (error != nullptr) *error = "refusing UNC/network path as update source";
    return HttpOutcome::Failed;
  }
  if (sourceIsLocal(source)) {
    std::string path(source);
    constexpr std::string_view kFileScheme = "file://";
    if (path.rfind(kFileScheme, 0) == 0) {
      path = path.substr(kFileScheme.size());
      // file:///C:/x -> C:/x
      if (path.size() >= 3 && path[0] == '/' && path[2] == ':') path.erase(0, 1);
      while (!path.empty() && path[0] == '/') path.erase(0, 1);
    }
    std::error_code ec;
    const std::uintmax_t size = std::filesystem::file_size(pathFromUtf8(path), ec);
    if (ec) {
      if (error != nullptr) *error = "cannot read " + path + " (" + ec.message() + ")";
      return HttpOutcome::Failed;
    }
    if (size > maxBytes) {
      if (error != nullptr) *error = path + " is larger than the feed limit";
      return HttpOutcome::Failed;
    }
    std::ifstream in(pathFromUtf8(path), std::ios::binary);
    if (!in) {
      if (error != nullptr) *error = "cannot open " + path;
      return HttpOutcome::Failed;
    }
    body->assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
    if (body->size() > maxBytes) {
      if (error != nullptr) *error = path + " is larger than the feed limit";
      return HttpOutcome::Failed;
    }
    return HttpOutcome::Ok;
  }

#ifdef _WIN32
  WinHttpHandle session;
  WinHttpHandle request;
  if (!openRequest(source, &session, &request, error)) return HttpOutcome::Failed;
  const HttpOutcome outcome = receiveBody(
      request.handle, maxBytes, ProgressFn{},
      [body](const std::uint8_t* data, std::size_t size) {
        body->append(reinterpret_cast<const char*>(data), size);
        return true;
      },
      error);
  return outcome;
#else
  if (error != nullptr) *error = "this platform has no HTTP client; point --update-source at a local file";
  return HttpOutcome::Unsupported;
#endif
}

HttpOutcome downloadUrl(std::string_view url, const std::filesystem::path& destination,
                        const ProgressFn& progress, std::uint64_t maxBytes, std::string* error) {
  if (error != nullptr) error->clear();
#ifdef _WIN32
  WinHttpHandle session;
  WinHttpHandle request;
  if (!openRequest(url, &session, &request, error)) return HttpOutcome::Failed;

  std::error_code ec;
  if (!destination.parent_path().empty()) std::filesystem::create_directories(destination.parent_path(), ec);
  std::ofstream out(destination, std::ios::binary | std::ios::trunc);
  if (!out) {
    if (error != nullptr) *error = "cannot write " + akseq::base::pathText(destination);
    return HttpOutcome::Failed;
  }
  const HttpOutcome outcome = receiveBody(
      request.handle, maxBytes, progress,
      [&out](const std::uint8_t* data, std::size_t size) {
        out.write(reinterpret_cast<const char*>(data), static_cast<std::streamsize>(size));
        return static_cast<bool>(out);
      },
      error);
  out.close();
  if (outcome != HttpOutcome::Ok) {
    std::error_code removeError;
    std::filesystem::remove(destination, removeError);  // never leave a half package behind
  }
  return outcome;
#else
  (void)url;
  (void)destination;
  (void)progress;
  (void)maxBytes;
  if (error != nullptr) *error = "this platform has no HTTP client; point --update-source at a local file";
  return HttpOutcome::Unsupported;
#endif
}

}  // namespace akseq::update
