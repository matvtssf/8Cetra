// A native path's text for a message, a report or a log - NEVER `path::string()`.
//
// `std::filesystem::path::string()` narrows through the process ANSI code page on Windows: it silently
// mis-decodes every name outside it and THROWS `filesystem_error` for one it cannot encode. In a core error
// path that throw is uncaught and aborts the process (measured 2026-10-25: `psf::loadChain`'s failure sentence
// built itself from `path.string()`, so opening an SPC folder holding a Japanese filename crashed the app
// 250 ms after the load). `u8string()` has no such narrowing, so this is the one conversion error text may use.
//
// The UI's own inverse (`akseq::ui::pathText`) is separate because it returns QString; this one is UTF-8 text
// for a `std::string` message, which is what every core Result detail is.
#pragma once

#include <filesystem>
#include <string>

namespace akseq::base {

[[nodiscard]] inline std::string pathText(const std::filesystem::path& path) {
#ifdef _WIN32
  const std::u8string utf8 = path.u8string();
  return std::string(reinterpret_cast<const char*>(utf8.data()), utf8.size());
#else
  return path.string();
#endif
}

}  // namespace akseq::base
