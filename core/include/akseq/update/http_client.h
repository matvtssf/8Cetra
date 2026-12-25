// THE UPDATER'S NETWORK HALF: fetching the feed and downloading the package (docs/146).
//
// WinHTTP rather than Qt Network, deliberately. The update code has to work in the process that applies the
// swap too, which runs before any QApplication exists and must not depend on the GUI toolkit; and
// `tools/package_dist.ps1` ships whatever `windeployqt` deploys, so keeping the network client in the Qt-free
// core means a build without Qt can still verify the update logic. WinHTTP uses the platform's TLS stack
// with certificate validation left ON -- this file has no option to turn it off, because an updater that can
// be told to trust anything is a remote code execution hole with a progress bar.
#pragma once

#include <cstdint>
#include <filesystem>
#include <functional>
#include <string>
#include <string_view>

namespace akseq::update {

enum class HttpOutcome : std::uint8_t {
  Ok,
  Cancelled,
  Failed,
  Unsupported,  // this platform has no HTTP client
};

// Called while receiving; returning false cancels the transfer (the function then returns Cancelled).
using ProgressFn = std::function<bool(std::uint64_t received, std::uint64_t total)>;

// A feed source is either an https URL or a local filesystem path (also `file://`). The local form is what
// makes the whole self-update path testable, and it is what `--update-source` points at while the release
// repository is still private.
[[nodiscard]] bool isUncOrNetworkPath(std::string_view source);
[[nodiscard]] bool sourceIsLocal(std::string_view source);
[[nodiscard]] std::string_view schemeOf(std::string_view source);

// Read a URL or local file into memory, refusing more than `maxBytes`. For a local path the file size is
// checked before reading; for a URL the declared length is checked if present and the actual length always.
HttpOutcome fetchText(std::string_view source, std::size_t maxBytes, std::string* body, std::string* error);

// GET an https URL and write the body to `destination`. The file is opened only after the response status is
// accepted, so an HTTP error cannot leave an empty "downloaded" package behind. `maxBytes` caps the body.
// `progress` may be empty.
HttpOutcome downloadUrl(std::string_view url, const std::filesystem::path& destination,
                        const ProgressFn& progress, std::uint64_t maxBytes, std::string* error);

// The feed's hard cap: a few KiB in practice, so anything larger is a broken or hostile endpoint.
inline constexpr std::size_t kMaxFeedBytes = 4u * 1024u * 1024u;
// The package cap. The shipped build is ~18 MB; 512 MB gives room for future data without letting a feed
// make the updater fill the disk.
inline constexpr std::uint64_t kMaxPackageBytes = 512ull * 1024ull * 1024ull;

}  // namespace akseq::update
