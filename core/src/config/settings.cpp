#include "akseq/config/settings.h"
#include "akseq/base/path_text.h"  // pathText: UTF-8 text for a native path

#include <algorithm>
#include <array>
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

bool parseDouble(std::string_view text, double& out) {
  const std::string value = trim(text);
  if (value.empty()) return false;
  std::size_t consumed = 0;
  double parsed = 0.0;
  try {
    parsed = std::stod(value, &consumed);
  } catch (...) {
    return false;
  }
  if (consumed != value.size()) return false;
  if (!(parsed == parsed)) return false;   // NaN, written as `parsed != parsed` so no <cmath> is needed
  out = parsed;
  return true;
}

// THE MIDI CONSOLIDATION MODE, as the stable ids the export options use. An unknown value falls back to `off`
// (the historical layout) rather than to a guessed mode: a hand-edited or newer file must never silently change
// the track layout the user sees.
std::string normalizeConsolidation(std::string_view text) {
  const std::string value = trim(text);
  if (value == "pack_idle" || value == "match_volume_pan" || value == "same_instrument") return value;
  return "off";
}

// Fixed precision, so a round trip cannot drift by a rounding step and slowly zoom the app in over many
// launches. Six places is finer than any scale the UI can produce and short enough to read in the file.
// A STRING VALUE, quoted and escaped when it needs to be. Unquoted when it does not, so the common case stays
// as readable as it was before this existed.
//
// `needsQuoting` is deliberately conservative: a value is quoted if it is empty, has leading or trailing space,
// begins with `#` (which the reader treats as a comment) or `[` (which a section header would), or contains a
// character that has to be escaped. Quoting more often than strictly necessary costs nothing but a pair of
// quotes; quoting too rarely loses data.
bool needsQuoting(const std::string& value) {
  if (value.empty()) return true;
  // LEADING OR TRAILING WHITESPACE needs quotes because the reader trims an unquoted value.
  if (value.front() == ' ' || value.back() == ' ' || value.front() == '\t' || value.back() == '\t') {
    return true;
  }
  // A leading `#` is a comment and a leading `[` looks like a section header, to a reader that has not seen a
  // quote yet.
  if (value.front() == '#' || value.front() == '[') return true;
  // AND A NEWLINE HAS TO BE QUOTED, because an unquoted value ends at one. A backslash does NOT, and that is
  // deliberate: quoting every Windows path would put every folder name in the file inside quotes for no reason,
  // and the format's own header promises the file is readable.
  for (const char c : value) {
    if (c == '"' || c == '\n' || c == '\r') return true;
  }
  return false;
}

// TWO ESCAPES, AND ONLY TWO. Every escape added to this set makes a literal backslash in a Windows path more
// ambiguous, and `\n` was exactly that mistake: it turned `C:\new` into a newline. A newline needs no escape
// because it is unambiguous inside quotes; it is written literally and the reader spans lines for it.
std::string escapeValue(const std::string& value) {
  std::string out;
  out.reserve(value.size() + 2);
  for (const char c : value) {
    switch (c) {
      case '\\': out += "\\\\"; break;
      case '"': out += "\\\""; break;
      default: out += c; break;
    }
  }
  return out;
}

std::string unescapeValue(const std::string& value) {
  std::string out;
  out.reserve(value.size());
  for (std::size_t i = 0; i < value.size(); ++i) {
    if (value[i] != '\\' || i + 1 >= value.size()) {
      out += value[i];
      continue;
    }
    // AN UNKNOWN ESCAPE KEEPS BOTH CHARACTERS. `\n` is not an escape here, so a hand-written `C:\new` stays a
    // Windows path rather than becoming a newline — the bug this whole change exists to fix.
    switch (value[i + 1]) {
      case '\\': out += '\\'; ++i; break;
      case '"': out += '"'; ++i; break;
      default: out += '\\'; break;
    }
  }
  return out;
}

// A string value: quoted and escaped, or bare when it is already safe.
void appendStr(std::string& out, const char* key, const std::string& value) {
  out += key;
  out += '=';
  if (needsQuoting(value)) {
    out += '"';
    out += escapeValue(value);
    out += '"';
  } else {
    out += value;
  }
  out += '\n';
}

void appendBool(std::string& out, const char* key, bool value) {
  // Written directly rather than through ppendInt, which is declared BELOW this point: the file groups the
  // typed helpers together and a forward declaration for one line would be noise.
  out += key;
  out += '=';
  out += value ? '1' : '0';
  out += '\n';
}

void appendDouble(std::string& out, const char* key, double value) {
  char buf[64];
  std::snprintf(buf, sizeof(buf), "%.6f", value);
  out += key;
  out += '=';
  out += buf;
  out += '\n';
}

void appendInt(std::string& out, const char* key, int value) {
  out += key;
  out += '=';
  out += std::to_string(value);
  out += '\n';
}

}  // namespace

namespace {

// The bounds a HAND-EDITED settings file is held to. The panes clamp their own controls; these are the
// backstop for a value that never went through a control at all.
constexpr double kMaxTimelinePixelsPerTick = 8.0;   // one tick per eighth of a pixel is already absurd
constexpr double kMinVerticalZoom = 0.2;
constexpr double kMaxVerticalZoom = 8.0;

}  // namespace

namespace {

// How much of the window must overlap a screen to count as reachable: a strip of title bar wide enough to aim
// at and tall enough to hit.
constexpr int kReachableW = 160;
constexpr int kReachableH = 24;

[[nodiscard]] bool rectsOverlap(int ax, int ay, int aw, int ah, const WindowRect& b) noexcept {
  const int ix = std::max(0, std::min(ax + aw, b.x + b.width) - std::max(ax, b.x));
  const int iy = std::max(0, std::min(ay + ah, b.y + b.height) - std::max(ay, b.y));
  return ix >= kReachableW && iy >= kReachableH;
}

}  // namespace

bool windowRectIsReachable(int x, int y, int w, int h,
                           const std::vector<WindowRect>& screens) noexcept {
  // NO SCREENS AT ALL is not "unreachable", it is "the caller could not tell us" - a headless run, or a
  // platform-plugin failure. Returning false there would throw away a perfectly good saved position, so the
  // geometry is accepted and the window manager does what it can.
  if (screens.empty()) return true;
  // A window with no usable title strip cannot be grabbed. Checked on the WINDOW's own size, not on the
  // overlap, so a saved 0x0 does not pass by vacuous arithmetic.
  if (w <= 0 || h <= 0) return false;
  const int titleH = std::min(h, kReachableH);
  for (const WindowRect& screen : screens) {
    if (screen.width <= 0 || screen.height <= 0) continue;
    if (rectsOverlap(x, y, w, titleH, screen)) return true;
  }
  return false;
}

void clampSettings(Settings& settings) noexcept {
  if (settings.locale != "en" && settings.locale != "ja") settings.locale = "en";
  if (settings.tagCodePage != "system" && settings.tagCodePage != "shift-jis" &&
      settings.tagCodePage != "utf-8") {
    settings.tagCodePage = "system";
  }
  // A WIDTH AND A HEIGHT RULE, not one number for both. A single `kMinWindowSize` let a 480-wide window pass
  // whenever its height happened to be 480, and the layout cannot survive 480 wide.
  if (settings.windowW < 0) settings.windowW = 1440;
  if (settings.windowH < 0) settings.windowH = 900;
  settings.windowW = std::clamp(settings.windowW, kMinWindowWidth, kMaxWindowSize);
  settings.windowH = std::clamp(settings.windowH, kMinWindowHeight, kMaxWindowSize);
  // -1 MEANS "NONE REMEMBERED" and must survive the clamp: clamping it to 0 would turn "let the window manager
  // choose" into "open at the top-left corner", which the field's own comment warns about.
  if (settings.windowX < -1) settings.windowX = -1;
  if (settings.windowY < -1) settings.windowY = -1;
  settings.dividerPercent =
      std::clamp(settings.dividerPercent, kMinDividerPercent, kMaxDividerPercent);
  settings.dividerPercentRack =
      std::clamp(settings.dividerPercentRack, kMinDividerPercent, kMaxDividerPercent);
  if (settings.dividerPercent + settings.dividerPercentRack > 90) {
    settings.dividerPercentRack = std::max(kMinDividerPercent, 90 - settings.dividerPercent);
  }
  settings.arrangementZoom = std::clamp(settings.arrangementZoom, kMinZoom, kMaxZoom);
  settings.timelineOrigin = std::clamp(settings.timelineOrigin, kMinTimelineOrigin, kMaxTimelineOrigin);
  // 0 is a real value here - it means "fit the pane" - so it is clamped separately rather than being
  // treated as an out-of-range zoom.
  if (settings.notationZoom != 0) {
    settings.notationZoom = std::clamp(settings.notationZoom, kMinZoom, kMaxZoom);
  }
  // THE TIMELINE VIEW. 0 means "fit", which is also what a settings file written before these keys existed
  // contains — so an existing install keeps the behaviour it had rather than jumping to a scale nobody chose.
  // A NON-ZERO SCALE MEANS THE USER CHOSE ONE. Before `timelineFit` existed a file held only a scale, so the
  // mode is inferred in `parseSettings`, which is the only place that knows whether the key was present.
  if (settings.timelinePixelsPerTick < 0.0) settings.timelinePixelsPerTick = 0.0;
  if (settings.timelinePixelsPerTick > kMaxTimelinePixelsPerTick) {
    settings.timelinePixelsPerTick = kMaxTimelinePixelsPerTick;
  }
  // The three vertical zooms, each clamped to the range its pane's own buttons can reach.
  settings.zoomArrangementV = std::clamp(settings.zoomArrangementV, kMinVerticalZoom, kMaxVerticalZoom);
  settings.zoomPianoRollV = std::clamp(settings.zoomPianoRollV, kMinVerticalZoom, kMaxVerticalZoom);
  settings.zoomEffectRackV = std::clamp(settings.zoomEffectRackV, kMinVerticalZoom, kMaxVerticalZoom);

  if (settings.lastSong < -1) settings.lastSong = -1;
  // The reverb wet level. 0 is legitimate - it silences the effect entirely, which is how someone
  // checks that what they are hearing really is the reverb - so the low bound is 0 rather than 1.
  settings.reverbWet = std::clamp(settings.reverbWet, 0, 400);
  // THE MIDI/SF2 PITCH-WHEEL RANGE (docs/205): written as RPN 0 and used to scale every bend, so a value of 0
  // would make every bend a division by zero and a value above 96 is outside what RPN 0's two data bytes state
  // usefully. The range is the one control on the modal a user could type anything into.
  if (!(settings.midiSf2BendRange >= 1.0) || !(settings.midiSf2BendRange <= 96.0)) {
    settings.midiSf2BendRange = std::clamp(settings.midiSf2BendRange, 1.0, 96.0);
    if (!(settings.midiSf2BendRange >= 1.0)) settings.midiSf2BendRange = 12.0;
  }
  // THE MIDI CONSOLIDATION MODE. Validate here as well as in the parser, because a caller (a test, a future
  // migration) can assign the field directly and the export then reads a mode it has no path for.
  settings.midiSf2Consolidation = normalizeConsolidation(settings.midiSf2Consolidation);

  // ---- the audio output ------------------------------------------------------------------------
  //
  // VALIDATED HERE, NOT TRUSTED. A hand-edited file can name a driver, a rate or a buffer this build
  // has no path for, and the values reach a device-open call where an impossible number is a failed
  // start rather than a clamped one. So:
  //   * the driver and quality are STABLE IDS ("wasapi"/"asio", "normal"/"high") and anything else
  //     falls back to the default rather than to a guessed match;
  //   * the rate must be one the pane offers, or 0 (which means "the driver's own", ASIO only);
  //   * the width is 16 or 24 - the two the write path implements;
  //   * the buffer is 0 (backend default) or inside the offered ladder;
  //   * the MCP port is 0 (off) or a legal TCP port.
  {
    if (settings.audioDriver != "wasapi" && settings.audioDriver != "asio") {
      settings.audioDriver = "wasapi";
    }
    if (settings.audioQuality != "normal" && settings.audioQuality != "high") {
      settings.audioQuality = "normal";
    }
    if (settings.audioBits != 16 && settings.audioBits != 24) settings.audioBits = 16;

    // The rate ladder, written out rather than taken from the audio layer: `config` must not depend
    // on the device layer, and the two lists are the same three numbers the catalogue documents.
    const bool knownRate = settings.audioSampleRate == 0 || settings.audioSampleRate == 44100 ||
                           settings.audioSampleRate == 48000 || settings.audioSampleRate == 96000;
    if (!knownRate) settings.audioSampleRate = 44100;

    const bool knownBuffer =
        settings.audioBufferFrames == 0 || (settings.audioBufferFrames >= 32 &&
                                            settings.audioBufferFrames <= 2048 &&
                                            (settings.audioBufferFrames &
                                             (settings.audioBufferFrames - 1)) == 0);
    if (!knownBuffer) settings.audioBufferFrames = 0;

    if (settings.mcpPort != 0 && (settings.mcpPort < 1024 || settings.mcpPort > 65535)) {
      settings.mcpPort = 0;
    }
  }
  const auto trimPaths = [](std::vector<std::string>& list) {
    std::erase_if(list, [](const std::string& item) { return item.empty(); });
    if (list.size() > Settings::kMaxRecentEntries) {
      list.resize(Settings::kMaxRecentEntries);
    }
  };
  trimPaths(settings.recentFiles);
  trimPaths(settings.recentFolders);
  std::erase_if(settings.recentSongs, [](const Settings::RecentSongEntry& item) {
    return item.sourcePath.empty() && item.label.empty();
  });
  if (settings.recentSongs.size() > Settings::kMaxRecentEntries) {
    settings.recentSongs.resize(Settings::kMaxRecentEntries);
  }
  settings.autosaveIntervalMinutes =
      std::clamp(settings.autosaveIntervalMinutes, kMinAutosaveMinutes, kMaxAutosaveMinutes);
}

// Is a `key=value` line's value an UNTERMINATED quoted string? If so the value continues on the next line, and
// the caller must join them — which is what makes a literal newline inside a value possible without an escape
// for it. Only two characters are escaped (backslash and quote), so `\n` in a value is a Windows path and NOT
// a newline; the price of that is this scan.
bool valueIsUnterminatedQuote(std::string_view line) {
  const std::size_t equals = line.find('=');
  if (equals == std::string_view::npos) return false;
  std::string_view rest = line.substr(equals + 1);
  // Leading blanks before the quote do not change what it is.
  std::size_t i = 0;
  while (i < rest.size() && (rest[i] == ' ' || rest[i] == '\t')) ++i;
  if (i >= rest.size() || rest[i] != '"') return false;
  for (++i; i < rest.size(); ++i) {
    if (rest[i] == '\\') {
      ++i;  // the escaped character is part of the value
      continue;
    }
    if (rest[i] == '"') return false;  // closed on this line
  }
  return true;  // opened and never closed: it continues below
}

Settings parseSettings(std::string_view text) {
  Settings settings;
  std::array<std::string, Settings::kMaxRecentEntries> recentFilesSlots;
  std::array<std::string, Settings::kMaxRecentEntries> recentFoldersSlots;
  std::array<Settings::RecentSongEntry, Settings::kMaxRecentEntries> recentSongsSlots;
  // WAS THE MODE KEY ACTUALLY IN THE FILE? A default cannot answer that, and the answer decides whether a
  // remembered scale belongs to a user who chose it or is a leftover from before the mode existed.
  //
  // AUDIT 06 L-02: this used to be `text.find("timelineFit=")`. That is a raw substring test: a
  // hand-edited `timelineFit = 1` (spaces around `=`, which the parser below accepts after trimming) was
  // parsed as true but missed here, so the inference could then force it back to false; and the literal
  // text inside any comment or another value produced a false positive. The flag is set while parsing the
  // keys, which is the only place that knows what a key actually is.
  bool hasModeKey = false;
  // THE NEW CONSOLIDATION KEY WINS over the legacy boolean when both are present (a hand-edited file during a
  // migration). The legacy key is only read when the new one has not been seen.
  bool hasConsolidationKey = false;
  std::size_t start = 0;
  while (start <= text.size()) {
    std::size_t end = text.find('\n', start);
    if (end == std::string_view::npos) end = text.size();
    // JOIN CONTINUATION LINES for an unterminated quoted value. A newline inside a value is written literally
    // rather than escaped, so this is where it is put back together.
    while (end < text.size() && valueIsUnterminatedQuote(text.substr(start, end - start))) {
      const std::size_t next = text.find('\n', end + 1);
      if (next == std::string_view::npos) {
        end = text.size();
        break;
      }
      end = next;
    }
    const std::string_view line = text.substr(start, end - start);
    const std::string trimmed = trim(line);
    if (!trimmed.empty() && trimmed[0] != '#') {
      const std::size_t equals = trimmed.find('=');
      if (equals == std::string::npos) {
        settings.diagnostics.push_back("no '=' in: " + trimmed);
      } else {
        const std::string key = trim(trimmed.substr(0, equals));
        // UNQUOTE FIRST, and only trim when the value was NOT quoted: trimming a quoted value would throw away
        // the very spaces the quotes exist to preserve.
        const std::string raw = trimmed.substr(equals + 1);
        std::string value;
        if (!raw.empty() && raw.front() == '"') {
          // SCAN TO THE CLOSING QUOTE, SKIPPING ESCAPED ONES. A plain `find('"', 1)` stops at the quote inside
          // `\"`, so a value containing a quote character was truncated at exactly the character the escaping
          // exists to protect — and the test for it failed until this loop replaced the search.
          std::size_t close = std::string::npos;
          for (std::size_t i = 1; i < raw.size(); ++i) {
            if (raw[i] == '\\') {
              ++i;  // the escaped character is part of the value, whatever it is
              continue;
            }
            if (raw[i] == '"') {
              close = i;
              break;
            }
          }
          value = close == std::string::npos ? unescapeValue(raw.substr(1))
                                             : unescapeValue(raw.substr(1, close - 1));
        } else {
          value = trim(raw);
        }
        bool ok = true;
        if (key == "locale") {
          settings.locale = value;
        } else if (key == "tagCodePage") {
          settings.tagCodePage = value;
        } else if (key == "metronomeOn") {
          ok = parseBool(value, settings.metronomeOn);
        } else if (key == "metronomeSounds") {
          settings.metronomeSounds = value == "beep" ? "beep" : "nostalgic";
        } else if (key == "metronomeLeadIn") {
          ok = parseInt(value, settings.metronomeLeadIn);
          settings.metronomeLeadIn = std::clamp(settings.metronomeLeadIn, 0, 8);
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
        } else if (key == "dividerPercentRack") {
          ok = parseInt(value, settings.dividerPercentRack);
        } else if (key == "notationZoom") {
          ok = parseInt(value, settings.notationZoom);
        } else if (key == "timelineFit") {
          ok = parseBool(value, settings.timelineFit);
          hasModeKey = true;  // the key was present, whatever spacing it was written with
        } else if (key == "timelinePixelsPerTick") {
      ok = parseDouble(value, settings.timelinePixelsPerTick);
    } else if (key == "zoomArrangementV") {
      ok = parseDouble(value, settings.zoomArrangementV);
    } else if (key == "zoomPianoRollV") {
      ok = parseDouble(value, settings.zoomPianoRollV);
    } else if (key == "zoomEffectRackV") {
      ok = parseDouble(value, settings.zoomEffectRackV);
    } else if (key == "arrangementZoom") {
          ok = parseInt(value, settings.arrangementZoom);
    } else if (key == "timelineOrigin") {
          ok = parseInt(value, settings.timelineOrigin);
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
        } else if (key == "audioDriver") {
          // A STABLE ID, never the pane's translated row text: "WASAPI" must not become "WASAPI" in
          // English and ワサピ in Japanese with the file following the language.
          settings.audioDriver = value;
        } else if (key == "audioDeviceId") {
          // The DEVICE ID IS QUOTED BY THE WRITER, so a friendly name containing spaces or `#`
          // survives; the unquoting happened above. It is opaque and must not be interpreted here.
          settings.audioDeviceId = value;
        } else if (key == "audioSampleRate") {
          ok = parseInt(value, settings.audioSampleRate);
        } else if (key == "audioBits") {
          ok = parseInt(value, settings.audioBits);
        } else if (key == "audioBufferFrames") {
          ok = parseInt(value, settings.audioBufferFrames);
        } else if (key == "audioQuality") {
          settings.audioQuality = value;
        } else if (key == "midiInput") {
          settings.midiInput = value;
        } else if (key == "midiOutput") {
          settings.midiOutput = value;
        } else if (key == "midiSf2Vibrato") {
          settings.midiSf2Vibrato = value == "pitch_wheel" ? "pitch_wheel" : "modulation";
        } else if (key == "midiSf2BendRange") {
          ok = parseDouble(value, settings.midiSf2BendRange);
        } else if (key == "midiSf2SlursToWheel") {
          ok = parseBool(value, settings.midiSf2SlursToWheel);
        } else if (key == "midiSf2SlidesToWheel") {
          ok = parseBool(value, settings.midiSf2SlidesToWheel);
        } else if (key == "midiSf2Envelopes") {
          ok = parseBool(value, settings.midiSf2Envelopes);
        } else if (key == "midiSf2Velocity") {
          ok = parseBool(value, settings.midiSf2Velocity);
        } else if (key == "midiSf2VolumeSlides") {
          ok = parseBool(value, settings.midiSf2VolumeSlides);
        } else if (key == "midiSf2GmEffects") {
          ok = parseBool(value, settings.midiSf2GmEffects);
        } else if (key == "midiSf2LoopMarkers") {
          ok = parseBool(value, settings.midiSf2LoopMarkers);
        } else if (key == "midiSf2Consolidation") {
          settings.midiSf2Consolidation = normalizeConsolidation(value);
          hasConsolidationKey = true;
        } else if (key == "midiSf2ConsolidateInstruments") {
          // BACKWARD COMPATIBILITY (2026-12-03): the old checkbox was a boolean. `true` was exactly the new
          // `same_instrument` mode; `false` is `off`. Never written again, only read.
          bool legacy = false;
          ok = parseBool(value, legacy);
          if (ok && !hasConsolidationKey) {
            settings.midiSf2Consolidation = legacy ? "same_instrument" : "off";
          }
        } else if (key == "midiSf2PercussionDrumChannel") {
          ok = parseBool(value, settings.midiSf2PercussionDrumChannel);
        } else if (key == "mcpActive") {
          ok = parseBool(value, settings.mcpActive);
        } else if (key == "mcpPort") {
          ok = parseInt(value, settings.mcpPort);
        } else if (key == "vstBridgeEnabled") {
          ok = parseBool(value, settings.vstBridgeEnabled);
        } else if (key == "vstBridgeInstallPath") {
          settings.vstBridgeInstallPath = value;
        } else if (key == "autosaveEnabled") {
          ok = parseBool(value, settings.autosaveEnabled);
        } else if (key == "autosaveIntervalMinutes") {
          ok = parseInt(value, settings.autosaveIntervalMinutes);
        } else if (key == "projectEmbedSamples") {
          ok = parseBool(value, settings.projectEmbedSamples);
        } else if (key.rfind("recentFile", 0) == 0 && key.size() == 11 &&
                   key[10] >= '0' && key[10] <= '9') {
          recentFilesSlots[static_cast<std::size_t>(key[10] - '0')] = value;
        } else if (key.rfind("recentFolder", 0) == 0 && key.size() == 13 &&
                   key[12] >= '0' && key[12] <= '9') {
          recentFoldersSlots[static_cast<std::size_t>(key[12] - '0')] = value;
        } else if (key.rfind("recentSong", 0) == 0 && key.size() >= 12 &&
                   key[10] >= '0' && key[10] <= '9' && key[11] == '.') {
          auto& slot = recentSongsSlots[static_cast<std::size_t>(key[10] - '0')];
          const std::string_view field(key.data() + 12, key.size() - 12);
          if (field == "kind") slot.kind = value;
          else if (field == "index") ok = parseInt(value, slot.songIndex);
          else if (field == "source") slot.sourcePath = value;
          else if (field == "label") slot.label = value;
          else if (field == "grouped") ok = parseBool(value, slot.groupOpen);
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
  for (const auto& path : recentFilesSlots) {
    if (!path.empty()) settings.recentFiles.push_back(path);
  }
  for (const auto& path : recentFoldersSlots) {
    if (!path.empty()) settings.recentFolders.push_back(path);
  }
  for (const auto& entry : recentSongsSlots) {
    if (!entry.sourcePath.empty() || !entry.label.empty()) settings.recentSongs.push_back(entry);
  }
  // THE INFERENCE, where both facts are known: the key was absent, and a scale was recorded.
  if (!hasModeKey && settings.timelinePixelsPerTick > 0.0) settings.timelineFit = false;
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
  out += "#\n";
  out += "# THE METRONOME. `metronomeOn` is the transport switch, `metronomeSounds` is `nostalgic` (the\n";
  out += "# Final Fantasy V metronome in sound/) or `beep`, and `metronomeLeadIn` is the count-in in measures.\n";
  appendBool(out, "metronomeOn", value.metronomeOn);
  appendStr(out, "metronomeSounds", value.metronomeSounds);
  appendInt(out, "metronomeLeadIn", value.metronomeLeadIn);
  appendStr(out, "locale", value.locale);
  appendStr(out, "tagCodePage", value.tagCodePage);
  // THE LINE THAT USED TO LOSE DATA. A folder called `#songs`, one with a trailing space, or one containing a
  // newline all round-trip now.
  appendStr(out, "songFolder", value.songFolder);
  appendInt(out, "lastSong", value.lastSong);
  appendInt(out, "windowX", value.windowX);
  appendInt(out, "windowY", value.windowY);
  appendInt(out, "windowW", value.windowW);
  appendInt(out, "windowH", value.windowH);
  appendBool(out, "windowMaximized", value.windowMaximized);
  appendInt(out, "dividerPercent", value.dividerPercent);
  appendInt(out, "dividerPercentRack", value.dividerPercentRack);
  appendInt(out, "notationZoom", value.notationZoom);
  appendInt(out, "arrangementZoom", value.arrangementZoom);
  appendInt(out, "timelineOrigin", value.timelineOrigin);
  appendBool(out, "timelineFit", value.timelineFit);
  appendDouble(out, "timelinePixelsPerTick", value.timelinePixelsPerTick);
  appendDouble(out, "zoomArrangementV", value.zoomArrangementV);
  appendDouble(out, "zoomPianoRollV", value.zoomPianoRollV);
  appendDouble(out, "zoomEffectRackV", value.zoomEffectRackV);
  appendBool(out, "loop", value.loop);
  // Written out with the comments above it in mind: it is a number the user is expected to tune by
  // ear, not an internal detail, so it belongs in the file rather than behind a dialog.
  appendInt(out, "reverbWet", value.reverbWet);
  // THE DRIVER, as a stable id. Written out so the Song tab's choice survives a restart, which is what
  // makes it a MODE rather than a label - and written as an id so a Japanese build reads the same file.
  appendStr(out, "driver", value.driver);

  // ---- the audio output ------------------------------------------------------------------------
  //
  // Written as the IDS AND NUMBERS the pane chose, never as its row text: a translated row label in a
  // settings file stops matching the moment the language changes.
  out += "#\n# Audio output. `audioDriver` is `wasapi` or `asio`; `audioDeviceId` is the endpoint or\n";
  out += "# ASIO driver the pane chose (empty means the system default output). `audioSampleRate`\n";
  out += "# of 0 means the ASIO driver's own clock. `audioBufferFrames` of 0 means the backend\n";
  out += "# default. `audioQuality` is `normal` or `high`, where high asks for exclusive mode.\n";
  appendStr(out, "audioDriver", value.audioDriver);
  appendStr(out, "audioDeviceId", value.audioDeviceId);
  appendInt(out, "audioSampleRate", value.audioSampleRate);
  appendInt(out, "audioBits", value.audioBits);
  appendInt(out, "audioBufferFrames", value.audioBufferFrames);
  appendStr(out, "audioQuality", value.audioQuality);
  appendStr(out, "midiInput", value.midiInput);
  appendStr(out, "midiOutput", value.midiOutput);

  out += "#\n# The MIDI/SF2 export (docs/205). `midiSf2Vibrato` is `modulation` (CC1 depth ramp, the LFO\n";
  out += "# rate baked into the SF2 in Hz) or `pitch_wheel` (the LFO sampled into bend events).\n";
  out += "# `midiSf2BendRange` is the pitch-wheel range in semitones (1..96), sent as RPN 0.\n";
  out += "# `midiSf2Consolidation` is `off`, `pack_idle`, `match_volume_pan` or `same_instrument`.\n";
  appendStr(out, "midiSf2Vibrato", value.midiSf2Vibrato);
  appendDouble(out, "midiSf2BendRange", value.midiSf2BendRange);
  appendBool(out, "midiSf2SlursToWheel", value.midiSf2SlursToWheel);
  appendBool(out, "midiSf2SlidesToWheel", value.midiSf2SlidesToWheel);
  appendBool(out, "midiSf2Envelopes", value.midiSf2Envelopes);
  appendBool(out, "midiSf2Velocity", value.midiSf2Velocity);
  appendBool(out, "midiSf2VolumeSlides", value.midiSf2VolumeSlides);
  appendBool(out, "midiSf2GmEffects", value.midiSf2GmEffects);
  appendBool(out, "midiSf2LoopMarkers", value.midiSf2LoopMarkers);
  // The 4-mode layout choice. `midiSf2ConsolidateInstruments` (the old boolean) is still READ by the parser above
  // but never written, so an existing file keeps its choice exactly once.
  appendStr(out, "midiSf2Consolidation", value.midiSf2Consolidation);
  appendBool(out, "midiSf2PercussionDrumChannel", value.midiSf2PercussionDrumChannel);

  out += "#\n# The MCP debug seam. `mcpActive` starts the server at launch; it binds 127.0.0.1 only.\n";
  appendBool(out, "mcpActive", value.mcpActive);
  appendInt(out, "mcpPort", value.mcpPort);

  out += "#\n# The VST bridge is not implemented yet; these record the switch and its install path.\n";
  appendBool(out, "vstBridgeEnabled", value.vstBridgeEnabled);
  appendStr(out, "vstBridgeInstallPath", value.vstBridgeInstallPath);

  out += "#\n# Project autosave (interval in minutes, 1..120) and .8ct session sample embedding.\n";
  appendBool(out, "autosaveEnabled", value.autosaveEnabled);
  appendInt(out, "autosaveIntervalMinutes", value.autosaveIntervalMinutes);
  appendBool(out, "projectEmbedSamples", value.projectEmbedSamples);

  out += "#\n# Recent history (up to 10 entries each: files, folders, individual songs).\n";
  for (std::size_t i = 0; i < value.recentFiles.size(); ++i) {
    const std::string key = "recentFile" + std::to_string(i);
    appendStr(out, key.c_str(), value.recentFiles[i]);
  }
  for (std::size_t i = 0; i < value.recentFolders.size(); ++i) {
    const std::string key = "recentFolder" + std::to_string(i);
    appendStr(out, key.c_str(), value.recentFolders[i]);
  }
  for (std::size_t i = 0; i < value.recentSongs.size(); ++i) {
    const auto& entry = value.recentSongs[i];
    const std::string prefix = "recentSong" + std::to_string(i) + ".";
    appendStr(out, (prefix + "kind").c_str(), entry.kind);
    appendInt(out, (prefix + "index").c_str(), entry.songIndex);
    appendStr(out, (prefix + "source").c_str(), entry.sourcePath);
    appendStr(out, (prefix + "label").c_str(), entry.label);
    // Written only when set, so a file with no group opens stays byte-identical to the previous
    // format and an absent key parses as false (the writer's own round-trip contract).
    if (entry.groupOpen) appendBool(out, (prefix + "grouped").c_str(), true);
  }
  return out;
}

Result<Settings> loadSettings(const std::filesystem::path& path) {
  std::error_code ec;
  const bool exists = std::filesystem::exists(path, ec);
  // AUDIT 06 L-01: `exists(path, ec)` reports an IO/permission error through `ec` and returns false, which
  // the old code read as "first run" -- so a settings file the process could not stat was silently replaced
  // by defaults for that run. A real error is reported; only an absent file is a first run.
  if (ec) {
    return Result<Settings>{
        Settings{}, Error{Code::Io, "cannot stat settings: " + akseq::base::pathText(path) + " (" + ec.message() + ")"}};
  }
  if (!exists) {
    // The normal first run. Not a failure: defaults are a valid answer and reporting an error would
    // make every first launch look broken.
    return Result<Settings>{Settings{}, Error{}};
  }
  std::ifstream in(path, std::ios::binary);
  if (!in) {
    return Result<Settings>{
        Settings{}, Error{Code::Io, "cannot read settings: " + akseq::base::pathText(path)}};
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
      return Result<bool>{false, Error{Code::Io, "cannot create " + akseq::base::pathText(path.parent_path()) +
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
      // AUDIT 06 L-03: the failure paths used to leave the half-created temp file behind. Remove it; the
      // rename-failure path already did.
      std::error_code removeEc;
      std::filesystem::remove(temp, removeEc);
      return Result<bool>{false, Error{Code::Io, "cannot write settings: " + akseq::base::pathText(temp)}};
    }
    const std::string text = formatSettings(settings);
    out.write(text.data(), static_cast<std::streamsize>(text.size()));
    if (!out.good()) {
      std::error_code removeEc;
      std::filesystem::remove(temp, removeEc);
      return Result<bool>{false, Error{Code::Io, "write failed for " + akseq::base::pathText(temp)}};
    }
  }
  std::filesystem::rename(temp, path, ec);
  if (ec) {
    std::filesystem::remove(temp, ec);
    return Result<bool>{false, Error{Code::Io, "cannot replace " + akseq::base::pathText(path)}};
  }
  return Result<bool>{true, Error{}};
}

}  // namespace akseq::config
