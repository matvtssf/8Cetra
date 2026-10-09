#include "akseq/config/settings.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <system_error>

namespace akseq::config {
namespace {

std::string trim(std::string_view text) {
  const std::size_t first = text.find_first_not_of(" \t\r\n");
  if (first == std::string_view::npos) return {};
  const std::size_t last = text.find_last_not_of(" \t\r\n");
  return std::string(text.substr(first, last - first + 1));
}

// Integers are parsed strictly: "42abc" is not 42. A permissive parse turns a typo into a silent
// setting, and the whole point of clamping and diagnostics is that nonsense is visible.
bool parseInt(std::string_view text, int& out) {
  const std::string value = trim(text);
  if (value.empty()) return false;
  std::size_t consumed = 0;
  long parsed = 0;
  try {
    parsed = std::stol(value, &consumed, 10);
  } catch (...) {
    return false;
  }
  if (consumed != value.size()) return false;
  if (parsed < -100000000L || parsed > 100000000L) return false;
  out = static_cast<int>(parsed);
  return true;
}

bool parseBool(std::string_view text, bool& out) {
  const std::string value = trim(text);
  if (value == "1" || value == "true" || value == "yes") {
    out = true;
    return true;
  }
  if (value == "0" || value == "false" || value == "no") {
    out = false;
    return true;
  }
  return false;
}

void appendInt(std::string& out, const char* key, int value) {
  out += key;
  out += '=';
  out += std::to_string(value);
  out += '\n';
}

}  // namespace

void clampSettings(Settings& settings) noexcept {
  if (settings.locale != "en" && settings.locale != "ja") settings.locale = "en";
  if (settings.tagCodePage != "system" && settings.tagCodePage != "shift-jis" &&
      settings.tagCodePage != "utf-8") {
    settings.tagCodePage = "system";
  }
  if (settings.windowW < 0) settings.windowW = 1440;
  if (settings.windowH < 0) settings.windowH = 900;
  settings.windowW = std::clamp(settings.windowW, kMinWindowSize, kMaxWindowSize);
  settings.windowH = std::clamp(settings.windowH, kMinWindowSize, kMaxWindowSize);
  settings.dividerPercent =
      std::clamp(settings.dividerPercent, kMinDividerPercent, kMaxDividerPercent);
  settings.arrangementZoom = std::clamp(settings.arrangementZoom, kMinZoom, kMaxZoom);
  // 0 is a real value here - it means "fit the pane" - so it is clamped separately rather than being
  // treated as an out-of-range zoom.
  if (settings.notationZoom != 0) {
    settings.notationZoom = std::clamp(settings.notationZoom, kMinZoom, kMaxZoom);
  }
  if (settings.lastSong < -1) settings.lastSong = -1;
  // The reverb wet level. 0 is legitimate - it silences the effect entirely, which is how someone
  // checks that what they are hearing really is the reverb - so the low bound is 0 rather than 1.
  settings.reverbWet = std::clamp(settings.reverbWet, 0, 400);
}

Settings parseSettings(std::string_view text) {
  Settings settings;
  std::size_t start = 0;
  while (start <= text.size()) {
    const std::size_t end = text.find('\n', start);
    const std::string_view line =
        (end == std::string_view::npos) ? text.substr(start) : text.substr(start, end - start);
    const std::string trimmed = trim(line);
    if (!trimmed.empty() && trimmed[0] != '#') {
      const std::size_t equals = trimmed.find('=');
      if (equals == std::string::npos) {
        settings.diagnostics.push_back("no '=' in: " + trimmed);
      } else {
        const std::string key = trim(trimmed.substr(0, equals));
        const std::string value = trim(trimmed.substr(equals + 1));
        bool ok = true;
        if (key == "locale") {
          settings.locale = value;
        } else if (key == "tagCodePage") {
          settings.tagCodePage = value;
        } else if (key == "songFolder") {
          settings.songFolder = value;
        } else if (key == "lastSong") {
          ok = parseInt(value, settings.lastSong);
        } else if (key == "windowX") {
          ok = parseInt(value, settings.windowX);
        } else if (key == "windowY") {
          ok = parseInt(value, settings.windowY);
        } else if (key == "windowW") {
          ok = parseInt(value, settings.windowW);
        } else if (key == "windowH") {
          ok = parseInt(value, settings.windowH);
        } else if (key == "windowMaximized") {
          ok = parseBool(value, settings.windowMaximized);
        } else if (key == "dividerPercent") {
          ok = parseInt(value, settings.dividerPercent);
        } else if (key == "notationZoom") {
          ok = parseInt(value, settings.notationZoom);
        } else if (key == "arrangementZoom") {
          ok = parseInt(value, settings.arrangementZoom);
        } else if (key == "loop") {
          ok = parseBool(value, settings.loop);
        } else if (key == "reverbWet") {
          ok = parseInt(value, settings.reverbWet);
        } else if (key == "driver") {
          // THE MUSIC SYSTEM DRIVER, by its STABLE ID ("ff7", "ff8"), never by its display name: the
          // name is a translation and a settings file must not break when the language changes. The id
          // is validated by the caller against the registry rather than here, because core's settings
          // module must not depend on the registry - a file naming a driver this build does not have is
          // a real state, and the app decides what to do about it.
          settings.driver = value;
        } else {
          // An unknown key is ignored rather than diagnosed: it is what a NEWER version's file looks
          // like to this one, and calling that an error would train the user to ignore the diagnostics.
          ok = true;
        }
        if (!ok) settings.diagnostics.push_back("bad value for '" + key + "': " + value);
      }
    }
    if (end == std::string_view::npos) break;
    start = end + 1;
  }
  clampSettings(settings);
  return settings;
}

std::string formatSettings(const Settings& settings) {
  Settings value = settings;
  clampSettings(value);

  std::string out;
  out.reserve(512);
  out += "# Akao Sequencer settings. Written by the app; safe to read and edit by hand.\n";
  out += "# Delete this file to return to defaults.\n";
  out += "#\n";
  out += "# reverbWet is a PERCENTAGE of the level the driver's own 0xEA asks for. 100 is what the\n";
  out += "# player does by default. The number it is a percentage OF is an inference rather than a\n";
  out += "# reading - the driver sets the reverb up when a song starts, which the emulation never\n";
  out += "# reaches - so if the reverb sounds too loud or too quiet, change this. 0 silences it.\n";
  out += "locale=";
  out += value.locale;
  out += '\n';
  out += "tagCodePage=";
  out += value.tagCodePage;
  out += '\n';
  out += "songFolder=";
  out += value.songFolder;
  out += '\n';
  appendInt(out, "lastSong", value.lastSong);
  appendInt(out, "windowX", value.windowX);
  appendInt(out, "windowY", value.windowY);
  appendInt(out, "windowW", value.windowW);
  appendInt(out, "windowH", value.windowH);
  out += "windowMaximized=";
  out += value.windowMaximized ? "1" : "0";
  out += '\n';
  appendInt(out, "dividerPercent", value.dividerPercent);
  appendInt(out, "notationZoom", value.notationZoom);
  appendInt(out, "arrangementZoom", value.arrangementZoom);
  out += "loop=";
  out += value.loop ? "1" : "0";
  out += '\n';
  // Written out with the comments above it in mind: it is a number the user is expected to tune by
  // ear, not an internal detail, so it belongs in the file rather than behind a dialog.
  appendInt(out, "reverbWet", value.reverbWet);
  // THE DRIVER, as a stable id. Written out so the Song tab's choice survives a restart, which is what
  // makes it a MODE rather than a label - and written as an id so a Japanese build reads the same file.
  out += "driver=";
  out += value.driver;
  out += '\n';
  return out;
}

Result<Settings> loadSettings(const std::filesystem::path& path) {
  std::error_code ec;
  if (!std::filesystem::exists(path, ec)) {
    // The normal first run. Not a failure: defaults are a valid answer and reporting an error would
    // make every first launch look broken.
    return Result<Settings>{Settings{}, Error{}};
  }
  std::ifstream in(path, std::ios::binary);
  if (!in) {
    return Result<Settings>{
        Settings{}, Error{Code::Io, "cannot read settings: " + path.string()}};
  }
  std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
  return Result<Settings>{parseSettings(text), Error{}};
}

Result<bool> saveSettings(const std::filesystem::path& path, const Settings& settings) {
  std::error_code ec;
  if (path.has_parent_path()) {
    std::filesystem::create_directories(path.parent_path(), ec);
    // Reported rather than ignored: when the directory cannot be made, the failure that surfaces is
    // "cannot open the file", which points at the wrong thing entirely.
    if (!std::filesystem::is_directory(path.parent_path())) {
      return Result<bool>{false, Error{Code::Io, "cannot create " + path.parent_path().string() +
                                                    ": " + ec.message()}};
    }
    ec.clear();
  }
  // Temp-then-rename. A settings file half-written by a crash loads as a mixture of old and new, and
  // that is a state the user cannot diagnose or repair.
  std::filesystem::path temp = path;
  temp += ".tmp";
  {
    std::ofstream out(temp, std::ios::binary | std::ios::trunc);
    if (!out) {
      return Result<bool>{false, Error{Code::Io, "cannot write settings: " + temp.string()}};
    }
    const std::string text = formatSettings(settings);
    out.write(text.data(), static_cast<std::streamsize>(text.size()));
    if (!out.good()) {
      return Result<bool>{false, Error{Code::Io, "write failed for " + temp.string()}};
    }
  }
  std::filesystem::rename(temp, path, ec);
  if (ec) {
    std::filesystem::remove(temp, ec);
    return Result<bool>{false, Error{Code::Io, "cannot replace " + path.string()}};
  }
  return Result<bool>{true, Error{}};
}

}  // namespace akseq::config
