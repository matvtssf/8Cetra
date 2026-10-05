// Akao Sequencer — persisted settings.
//
// Everything the app lets the user choose was forgotten on exit, including the interface language and
// the tag code page - and the code page is how a Western user reads a Japanese file's title at all, so
// losing it means re-finding it every session (docs/07 §7.2 asks for the override to be persisted).
//
// The checks below are mostly about the ways a settings file goes wrong rather than the happy path:
// one bad line must not discard every other setting, an unknown key must be ignored rather than
// diagnosed, and a hand-edited value must be clamped so a corrupt file cannot produce a window the
// user can reach no way to fix.
//
// Fixture-free: text in, settings out.

#include "akseq/config/settings.h"

#include <cstdio>
#include <string>

namespace {

int g_checks = 0;
int g_failures = 0;

void check(bool condition, const std::string& what) {
  ++g_checks;
  if (!condition) {
    ++g_failures;
    std::printf("  FAIL: %s\n", what.c_str());
  }
}

using akseq::config::Settings;

}  // namespace

int main() {
  using namespace akseq::config;
  std::printf("settings: persistence\n");

  std::printf("[1] an empty or absent document yields defaults, not an error\n");
  {
    const Settings s = parseSettings("");
    check(s.locale == "en", "the default locale");
    check(s.tagCodePage == "system", "the default code page is the system's");
    check(s.windowW == 1440 && s.windowH == 900, "a sensible default window size");
    check(s.lastSong == -1, "no song remembered");
    check(s.diagnostics.empty(), "and nothing to report");
  }

  std::printf("[2] a round trip preserves every field\n");
  {
    Settings a;
    a.locale = "ja";
    a.tagCodePage = "shift-jis";
    a.songFolder = "D:/PSF/FF7";
    a.lastSong = 41;
    a.windowX = 120;
    a.windowY = 80;
    a.windowW = 1600;
    a.windowH = 1000;
    a.windowMaximized = true;
    a.dividerPercent = 55;
    a.notationZoom = 65;
    a.arrangementZoom = 130;
    a.loop = false;
    const std::string text = formatSettings(a);
    const Settings b = parseSettings(text);
    check(b.locale == a.locale, "locale");
    check(b.tagCodePage == a.tagCodePage, "tagCodePage");
    check(b.songFolder == a.songFolder, "songFolder");
    check(b.lastSong == a.lastSong, "lastSong");
    check(b.windowX == a.windowX && b.windowY == a.windowY, "window position");
    check(b.windowW == a.windowW && b.windowH == a.windowH, "window size");
    check(b.windowMaximized == a.windowMaximized, "maximized");
    check(b.dividerPercent == a.dividerPercent, "divider");
    check(b.notationZoom == a.notationZoom, "notation zoom");
    check(b.arrangementZoom == a.arrangementZoom, "arrangement zoom");
    check(b.loop == a.loop, "loop");
    check(b.diagnostics.empty(), "a file the app wrote reads back with no diagnostics");
    // Deterministic, so a file that has not changed does not show up as a diff.
    check(formatSettings(a) == text, "formatting is deterministic");
    check(formatSettings(b) == text, "and idempotent through a round trip");
  }

  std::printf("[3] 0 and -1 are different values, and both survive\n");
  {
    // -1 means "no saved position"; 0 is a real screen coordinate. Treating 0 as absent would force
    // the window to the default corner on every launch for anyone working on their primary monitor.
    Settings a;
    a.windowX = 0;
    a.windowY = 0;
    const Settings b = parseSettings(formatSettings(a));
    check(b.windowX == 0, "windowX 0 is preserved, not treated as absent");
    check(b.windowY == 0, "windowY 0 is preserved");
    // notationZoom 0 means "fit the pane", which is a real choice and must not be clamped to 5.
    Settings c;
    c.notationZoom = 0;
    check(parseSettings(formatSettings(c)).notationZoom == 0, "notation zoom 0 means fit, and stays 0");
  }

  std::printf("[4] a malformed line is a diagnostic, not a wipe\n");
  {
    const Settings s = parseSettings(
        "locale=ja\n"
        "this line has no equals sign\n"
        "lastSong=7\n");
    check(s.locale == "ja", "the setting before the bad line survived");
    check(s.lastSong == 7, "and the setting after it did too");
    check(s.diagnostics.size() == 1, "exactly one diagnostic");
    if (!s.diagnostics.empty()) {
      check(s.diagnostics[0].find("no '='") != std::string::npos, "and it says what was wrong");
    }
  }

  std::printf("[5] a bad value is reported and the default kept\n");
  {
    const Settings s = parseSettings("lastSong=not a number\nwindowW=12abc\n");
    check(s.diagnostics.size() == 2, "both bad values reported");
    check(s.lastSong == -1, "the default survives a bad integer");
    // A value that is not a number is REJECTED, so the field keeps its default - it is not parsed as
    // 12 and then clamped up to 480. Rejecting and clamping are different, and only one of them is
    // right for a typo.
    check(s.windowW == Settings{}.windowW, "12abc was rejected, leaving the default rather than 12");
  }

  std::printf("[6] out-of-range values are clamped, so a corrupt file cannot break the window\n");
  {
    Settings s = parseSettings(
        "windowW=999999\nwindowH=-400\ndividerPercent=900\narrangementZoom=0\nnotationZoom=100000\n");
    check(s.windowW == kMaxWindowSize, "an enormous window width is clamped");
    check(s.windowH == 900, "a negative height falls back to the default");
    check(s.dividerPercent == kMaxDividerPercent, "a divider past the bottom is clamped");
    check(s.arrangementZoom == kMinZoom, "zoom 0 is clamped up to the minimum");
    check(s.notationZoom == kMaxZoom, "an enormous zoom is clamped down");
    // An unrecognised locale or code page is not a crash, it is the default.
    const Settings t = parseSettings("locale=fr\ntagCodePage=ebcdic\n");
    check(t.locale == "en", "an unsupported locale falls back");
    check(t.tagCodePage == "system", "an unsupported code page falls back");
  }

  std::printf("[7] an unknown key is ignored, not diagnosed\n");
  {
    const Settings s = parseSettings(
        "locale=ja\n"
        "someFutureSetting=42\n"
        "lastSong=3\n");
    check(s.diagnostics.empty(), "a newer version's key is not an error");
    check(s.locale == "ja" && s.lastSong == 3, "and does not disturb the rest");
  }

  std::printf("[8] comments and blank lines are ignored\n");
  {
    const Settings s = parseSettings(
        "# a comment\n"
        "\n"
        "  locale=ja  \n"
        "\tlastSong=9\t\n"
        "#another\n");
    check(s.locale == "ja", "a value surrounded by spaces is trimmed");
    check(s.lastSong == 9, "tabs are trimmed too");
    check(s.diagnostics.empty(), "comments and blanks are not diagnostics");
  }

  std::printf("[9] saving and loading through a file\n");
  {
    // The working directory, not the system temp directory. Under the development harness the temp
    // path arrives in its 8.3 short form and creating a directory through it is denied, which says
    // something about the harness rather than about this code - and a test that cannot write anywhere
    // proves nothing. Writing beside the build output is a real filesystem write either way.
    const std::filesystem::path path =
        std::filesystem::current_path() / "akseq-settings-test";
    std::error_code ec;
    std::filesystem::remove_all(path, ec);
    const std::filesystem::path file = path / "settings.txt";

    // A missing file is the normal first run.
    auto missing = loadSettings(file);
    check(missing.ok(), "a missing settings file is not an error");
    check(missing.ok() && missing.value.locale == "en", "and yields defaults");

    Settings a;
    a.locale = "ja";
    a.tagCodePage = "shift-jis";
    a.lastSong = 12;
    auto saved = saveSettings(file, a);
    check(saved.ok(), std::string("saving succeeds") +
                          (saved.ok() ? "" : (": " + saved.error.detail)));
    auto loaded = loadSettings(file);
    check(loaded.ok(), std::string("loading what was saved succeeds") +
                           (loaded.ok() ? "" : (": " + loaded.error.detail)));
    check(loaded.ok() && loaded.value.locale == "ja", "locale round-tripped through the file");
    check(loaded.ok() && loaded.value.tagCodePage == "shift-jis", "code page round-tripped");
    check(loaded.ok() && loaded.value.lastSong == 12, "song round-tripped");
    // The temp file must not be left behind.
    check(!std::filesystem::exists(path / "settings.txt.tmp", ec),
          "the temporary file is gone after the rename");

    std::filesystem::remove_all(path, ec);
  }

  std::printf("\nchecks: %d passed, %d failed\n", g_checks - g_failures, g_failures);
  return g_failures == 0 ? 0 : 1;
}
