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

#include <cmath>
#include <cstdio>
#include <string>

namespace {

int g_checks = 0;
int g_failures = 0;

// How many lines a formatted settings file has. Used to prove a value did not INJECT one.
int lineCount(const std::string& text) {
  int n = 1;
  for (const char c : text) {
    if (c == '\n') ++n;
  }
  return n;
}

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
    check(s.autosaveEnabled, "autosave defaults on");
    check(s.autosaveIntervalMinutes == 10, "autosave defaults to 10 minutes");
    check(s.projectEmbedSamples, "sample embedding defaults on");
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
    a.audioDriver = "asio";
    a.audioDeviceId = "SSL ASIO Driver 1";
    a.audioSampleRate = 96000;
    a.audioBits = 24;
    a.audioBufferFrames = 256;
    a.audioQuality = "high";
    a.midiInput = "SSL 2+ MIDI";
    a.midiOutput = "Microsoft GS Wavetable Synth";
    a.midiSf2Consolidation = "match_volume_pan";
    a.mcpActive = true;
    a.mcpPort = 4000;
    a.vstBridgeEnabled = true;
    a.vstBridgeInstallPath = "C:/Program Files/Common Files/VST3";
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
    check(b.dividerPercentRack == a.dividerPercentRack, "rack divider");
    check(b.notationZoom == a.notationZoom, "notation zoom");
    check(b.arrangementZoom == a.arrangementZoom, "arrangement zoom");
    check(b.loop == a.loop, "loop");
    // THE AUDIO OUTPUT, THE MCP SEAM AND THE VST SWITCH. Every one of these is a user choice the
    // Preferences pane writes, so a field that does not round-trip is a setting that silently resets -
    // which is the failure this check exists to catch.
    check(b.audioDriver == a.audioDriver, "the audio driver id");
    check(b.audioDeviceId == a.audioDeviceId, "the audio device id, spaces and all");
    check(b.audioSampleRate == a.audioSampleRate, "the sample rate");
    check(b.audioBits == a.audioBits, "the bit depth");
    check(b.audioBufferFrames == a.audioBufferFrames, "the buffer size");
    check(b.audioQuality == a.audioQuality, "the quality mode");
    check(b.midiInput == a.midiInput, "the MIDI input name");
    check(b.midiOutput == a.midiOutput, "the MIDI output name");
    check(b.midiSf2Consolidation == a.midiSf2Consolidation, "the MIDI consolidation mode");
    check(b.mcpActive == a.mcpActive, "the MCP switch");
    check(b.mcpPort == a.mcpPort, "the MCP port");
    check(b.vstBridgeEnabled == a.vstBridgeEnabled, "the VST bridge switch");
    check(b.vstBridgeInstallPath == a.vstBridgeInstallPath, "the VST install path");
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

  // ---- STRING VALUES THAT USED TO BE LOST -------------------------------------------------------
  //
  // The writer put `songFolder` into the file RAW. The reader splits on newlines, treats a leading `#` as a
  // comment, and trims. So these three cases silently changed or destroyed the user's own data:
  //
  //   * a folder called `#albums` was read as a comment, and the app forgot where the music was;
  //   * a folder ending in a space came back without it, which on Windows can be a DIFFERENT directory;
  //   * a folder containing a newline injected an arbitrary settings line.
  //
  // Each is a round trip through the real formatter and parser, so the check cannot pass while the file on disk
  // would lose the value.
  {
    const std::string awkward[] = {
        "#albums",                    // a leading '#' is a comment to the reader
        "C:\\Music\\Albums ",           // a trailing space: a different path on Windows
        "line1\nline2",                // a newline: used to inject settings lines
        "quote\"inside",              // the quoting character itself
        "back\\slash",                // the escape character itself
        "  both ends  ",              // leading and trailing
        "tab\there",                   // a tab
        "plain",                      // the common case, which must stay unquoted
        "",                           // empty is a real value: "no folder remembered"
    };
    for (const std::string& raw : awkward) {
      Settings a;
      a.songFolder = raw;
      const std::string text = formatSettings(a);
      const Settings b = parseSettings(text);
      check(b.songFolder == raw, "songFolder round-trips: '" + raw + "'");

      // AND THE FILE MUST NOT HAVE GAINED A LINE BEYOND THE VALUE'S OWN. Measured against an empty folder, plus
      // one physical line per newline INSIDE the value — because a quoted value spans lines rather than escaping
      // them, so its own newlines legitimately add lines and anything more would be an injected key.
      //
      // Two earlier versions of this check were wrong: the first compared with a hard-coded 14 (the line count
      // of a DEFAULT object, so every case "failed"), and the second demanded no added lines at all, which a
      // multi-line value cannot satisfy and still round-trip.
      Settings empty;
      empty.songFolder.clear();
      const int baseLines = lineCount(formatSettings(empty));
      int ownNewlines = 0;
      for (const char c : raw) {
        if (c == '\n') ++ownNewlines;
      }
      check(lineCount(text) == baseLines + ownNewlines, "no injected lines for: '" + raw + "'");
    }

    // A PLAIN VALUE STAYS UNQUOTED, so the file remains as readable and hand-editable as its header promises.
    Settings plain;
    plain.songFolder = "C:\\Music";
    check(formatSettings(plain).find("songFolder=C:\\Music\n") != std::string::npos,
          "an ordinary path is written unquoted");
  }

  // A HAND-EDITED value with an escape the writer never emits keeps its backslash rather than eating it:
  // `C:\new` typed by hand must not become a newline.
  {
    const Settings s = parseSettings("songFolder=\"C:\\new\"\n");
    check(s.songFolder == "C:\\new", "an unknown escape keeps the backslash");
  }

  // ---- THE VIEW IS REMEMBERED ---------------------------------------------------------------------
  //
  // These keys existed in the parser and the writer with NOTHING reading or setting them. A round trip is what
  // says they now carry the view, including the three per-pane vertical zooms.
  {
    Settings a;
    a.timelinePixelsPerTick = 0.2;
    a.zoomArrangementV = 1.5;
    a.zoomPianoRollV = 1.75;
    a.zoomEffectRackV = 1.25;
    const Settings b = parseSettings(formatSettings(a));
    check(std::abs(b.timelinePixelsPerTick - 0.2) < 1e-6, "the horizontal scale round-trips");
    check(std::abs(b.zoomArrangementV - 1.5) < 1e-6, "the arrangement's vertical zoom round-trips");
    check(std::abs(b.zoomPianoRollV - 1.75) < 1e-6, "the notation's vertical zoom round-trips");
    check(std::abs(b.zoomEffectRackV - 1.25) < 1e-6, "the rack's vertical zoom round-trips");

    // 0 means "fit", and a file written before these keys existed holds nothing — so the default must be 0 and
    // must not become a scale nobody chose.
    const Settings fresh = parseSettings("locale=en\n");
    check(fresh.timelinePixelsPerTick == 0.0, "an older settings file means fit, not a scale");
    check(fresh.zoomArrangementV == 1.0, "and the vertical zooms default to 1.0");
  }

  // ---- WINDOW POSITIONING, AND ITS FAIL-SAFES -----------------------------------------------------
  //
  // The user asked for the geometry to be remembered, "with fail-safes in case it can't be done..like if someone
  // tries to open the app on a monitor that no longer exists. Or, if someone opens the app and the resolution
  // is too low for how big the app opens up at." These are those fail-safes, checked as geometry rather than by
  // moving a real window onto a monitor that would have to be unplugged to test.
  {
    using akseq::config::WindowRect;
    using akseq::config::windowRectIsReachable;
    // One 1920x1080 screen with a 40px taskbar at the bottom.
    const std::vector<WindowRect> one{{0, 0, 1920, 1040}};

    check(windowRectIsReachable(100, 100, 1280, 800, one),
          "a window fully on the only screen is reachable");
    check(windowRectIsReachable(0, 0, 1920, 1040, one), "a window filling the screen is reachable");

    // THE MONITOR THAT NO LONGER EXISTS: a position on a second screen that has been unplugged.
    check(!windowRectIsReachable(2400, 200, 1280, 800, one),
          "a position on a screen that is gone is NOT reachable");
    check(!windowRectIsReachable(-2000, 0, 1280, 800, one),
          "a position left of every screen is NOT reachable");

    // PARTLY ON IS STILL REACHABLE, which is the point of not demanding the whole rectangle: a window
    // deliberately hung off an edge is normal and must keep its position.
    check(windowRectIsReachable(-1000, 100, 1280, 800, one),
          "a window hanging off the left edge is still reachable");
    check(windowRectIsReachable(1700, 100, 1280, 800, one),
          "a window hanging off the right edge is still reachable");

    // BUT NOT WHEN ONLY A SLIVER IS: four pixels of a window is not something a user can aim at.
    check(!windowRectIsReachable(1916, 100, 1280, 800, one),
          "4px onto the screen is NOT reachable - too little to grab");
    check(!windowRectIsReachable(100, 1036, 1280, 800, one),
          "4px of title strip above the taskbar is NOT reachable");
    // A window entirely BELOW the screen is the classic "lost window".
    check(!windowRectIsReachable(100, 1200, 1280, 800, one), "a window below the screen is NOT reachable");

    // NO SCREENS IS "UNKNOWN", NOT "UNREACHABLE": a headless run must not throw away a good saved position.
    check(windowRectIsReachable(100, 100, 1280, 800, {}), "no screens reported means reachable, not lost");

    // TWO SCREENS, and a window on the second one is fine.
    const std::vector<WindowRect> two{{0, 0, 1920, 1040}, {1920, 0, 1920, 1040}};
    check(windowRectIsReachable(2400, 200, 1280, 800, two), "a window on the second screen is reachable");
    check(!windowRectIsReachable(4000, 200, 1280, 800, two), "and one beyond both is not");
  }

  // THE FLOOR, and the low-resolution case: a saved size larger than the screen is clamped, never below 640x480.
  {
    Settings s;
    s.windowW = 4000;
    s.windowH = 3000;
    akseq::config::clampSettings(s);
    check(s.windowW == 4000, "an oversized window is not clamped by the reader - the screen decides that");

    Settings tiny;
    tiny.windowW = 10;
    tiny.windowH = 10;
    akseq::config::clampSettings(tiny);
    check(tiny.windowW == akseq::config::kMinWindowWidth, "a too-narrow saved width is raised to the floor");
    check(tiny.windowH == akseq::config::kMinWindowHeight, "a too-short saved height is raised to the floor");
    check(akseq::config::kMinWindowWidth == 640 && akseq::config::kMinWindowHeight == 480,
          "the floor is the agreed 640x480");

    // MINUS ONE MEANS "NONE REMEMBERED" and must survive the clamp: turning it into 0 would put the window in
    // the top-left corner on a first run instead of letting the window manager choose.
    Settings fresh;
    fresh.windowX = -1;
    fresh.windowY = -1;
    akseq::config::clampSettings(fresh);
    check(fresh.windowX == -1 && fresh.windowY == -1, "-1 survives the clamp as 'no position remembered'");

    Settings nonsense;
    nonsense.windowX = -500;
    nonsense.windowY = -900;
    akseq::config::clampSettings(nonsense);
    check(nonsense.windowX == -1 && nonsense.windowY == -1, "any other negative becomes -1, not a real place");
  }

  // AND THE GEOMETRY ROUND-TRIPS THROUGH THE FILE, which is what "remember my position" needs.
  {
    Settings a;
    a.windowX = 120;
    a.windowY = 64;
    a.windowW = 1100;
    a.windowH = 720;
    a.windowMaximized = true;
    const Settings b = parseSettings(formatSettings(a));
    check(b.windowX == 120 && b.windowY == 64, "the position round-trips");
    check(b.windowW == 1100 && b.windowH == 720, "the size round-trips");
    check(b.windowMaximized, "and so does the maximised flag");
  }

  // THE AUDIO SETTINGS ARE VALIDATED, NOT TRUSTED. A hand-edited or truncated file can name a driver,
  // a rate or a period this build has no path for; those values reach a device-open call where an
  // impossible number is a failed start. The clamp must turn each back into a value the backend can
  // actually be asked for.
  {
    Settings bad;
    bad.audioDriver = "coreaudio";        // not a driver this build has
    bad.audioQuality = "insane";          // not a mode
    bad.audioBits = 20;                   // the write path implements 16 and 24
    bad.audioSampleRate = 22050;          // not offered
    bad.audioBufferFrames = 100;          // not on the ladder
    bad.mcpPort = 80;                     // a privileged port the seam must not take
    akseq::config::clampSettings(bad);
    check(bad.audioDriver == "wasapi", "an unknown driver falls back to WASAPI");
    check(bad.audioQuality == "normal", "an unknown quality falls back to Normal");
    check(bad.audioBits == 16, "a width the write path cannot produce becomes 16");
    check(bad.audioSampleRate == 44100, "an unoffered rate becomes 44100");
    check(bad.audioBufferFrames == 0, "an off-ladder buffer becomes the backend default");
    check(bad.mcpPort == 0, "a privileged MCP port is refused");

    // The legitimate values must survive, or the clamp would erase every choice the pane makes.
    Settings good;
    good.audioDriver = "asio";
    good.audioQuality = "high";
    good.audioBits = 24;
    good.audioSampleRate = 96000;
    good.audioBufferFrames = 2048;
    good.mcpPort = 3456;
    // A rate of 0 means "the ASIO driver's own", which is a real choice and must survive too.
    akseq::config::clampSettings(good);
    check(good.audioDriver == "asio" && good.audioQuality == "high" && good.audioBits == 24 &&
              good.audioSampleRate == 96000 && good.audioBufferFrames == 2048 &&
              good.mcpPort == 3456,
          "every legitimate audio choice survives the clamp");

    Settings driverDefault;
    driverDefault.audioDriver = "asio";
    driverDefault.audioSampleRate = 0;
    akseq::config::clampSettings(driverDefault);
    check(driverDefault.audioSampleRate == 0, "rate 0 ('driver default') is a real value, not a bad one");
  }

  // AUDIT 06 L-02: the mode key is detected while PARSING keys, not with a "timelineFit=" substring test.
  // A hand-edited file with spaces around '=' used to parse as true and then be forced false by the
  // inference; the literal text in a comment could also produce a false positive.
  {    const Settings spaced = parseSettings("timelineFit = 1\ntimelinePixelsPerTick = 2.5\n");
    check(spaced.timelineFit, "timelineFit=1 with spaces around '=' keeps the explicit value");
    check(std::abs(spaced.timelinePixelsPerTick - 2.5) < 1e-9, "the scale beside it parses");
    const Settings legacy = parseSettings("timelinePixelsPerTick=2.5\n");
    check(!legacy.timelineFit,
          "a genuinely absent mode key with a scale still infers the pre-mode 'chosen scale' rule");
    const Settings commented = parseSettings("# timelineFit=1 is the new key\nwindowX=10\n");
    check(commented.windowX == 10, "a commented mention of the key does not break parsing");
  }

  {
    Settings rec;
    for (int i = 0; i < 12; ++i) {
      rec.recentFiles.push_back("C:\\Music\\song_" + std::to_string(i) + ".minipsf");
      rec.recentFolders.push_back("C:\\Music\\folder_" + std::to_string(i));
      rec.recentSongs.push_back({"snes", i, "C:\\Music\\ff4.sfc", "Song #" + std::to_string(i)});
    }
    const Settings back = parseSettings(formatSettings(rec));
    check(back.recentFiles.size() == Settings::kMaxRecentEntries &&
              back.recentFolders.size() == Settings::kMaxRecentEntries &&
              back.recentSongs.size() == Settings::kMaxRecentEntries,
          "recent history caps at 10 entries each across serialize/parse");
    check(back.recentFiles.front() == "C:\\Music\\song_0.minipsf" &&
              back.recentFolders.front() == "C:\\Music\\folder_0" &&
              back.recentSongs.front().kind == "snes" && back.recentSongs.front().songIndex == 0 &&
              back.recentSongs.front().label == "Song #0",
          "recent file, folder, and song entries round-trip intact");
    check(!back.recentSongs.front().groupOpen,
          "a plain recent-song entry round-trips as a single-document open");
  }

  // THE GROUP-OPEN RECENTS LAW (2026-12-07): an entry recorded by "Open Group" must carry that fact
  // through the settings file, because the file is the only thing that survives a restart — and the
  // restore reads it to re-run the group open rather than the member document its index names.
  {
    Settings rec;
    rec.recentSongs.push_back({"gc", 3, "C:\\Games\\mm9.gcset", "SEQ_STAGESELECT", true});
    rec.recentSongs.push_back({"gc", 4, "C:\\Games\\mm9.gcset", "SEQ_STAGESELECT_S2", false});
    const Settings back = parseSettings(formatSettings(rec));
    check(back.recentSongs.size() == 2 && back.recentSongs[0].groupOpen &&
              !back.recentSongs[1].groupOpen,
          "a group-open flag round-trips on the entry that set it and stays off beside it");
    check(back.recentSongs[0].kind == "gc" && back.recentSongs[0].songIndex == 3 &&
              back.recentSongs[0].sourcePath == "C:\\Games\\mm9.gcset" &&
              back.recentSongs[0].label == "SEQ_STAGESELECT",
          "the group entry's other fields survive the round-trip unchanged");
    // A file written by a build before the field existed must parse exactly as before: no key, no
    // group — an old install must not start opening groups it never recorded.
    const Settings legacy = parseSettings(
        "recentSong0.kind=gc\nrecentSong0.index=3\nrecentSong0.source=C:\\Games\\mm9.gcset\n"
        "recentSong0.label=SEQ_STAGESELECT\n");
    check(legacy.recentSongs.size() == 1 && !legacy.recentSongs[0].groupOpen,
          "an old file without the grouped key parses as a single-document entry");
  }

  {
    Settings a;
    a.autosaveEnabled = false;
    a.autosaveIntervalMinutes = 25;
    a.projectEmbedSamples = false;
    const Settings b = parseSettings(formatSettings(a));
    check(!b.autosaveEnabled, "autosaveEnabled=false round-trips");
    check(b.autosaveIntervalMinutes == 25, "autosaveIntervalMinutes=25 round-trips");
    check(!b.projectEmbedSamples, "projectEmbedSamples=false round-trips");

    const Settings clampedLow = parseSettings("autosaveIntervalMinutes=0\n");
    const Settings clampedHigh = parseSettings("autosaveIntervalMinutes=999\n");
    check(clampedLow.autosaveIntervalMinutes == kMinAutosaveMinutes,
          "autosaveIntervalMinutes clamps below min to 1");
    check(clampedHigh.autosaveIntervalMinutes == kMaxAutosaveMinutes,
          "autosaveIntervalMinutes clamps above max to 120");
  }

  // THE MIDI CONSOLIDATION MODE (2026-12-03): the old checkbox was a boolean; the new field is a 4-mode string.
  // An existing file must keep its choice exactly once, and an unknown value must fall back to `off` rather than
  // silently choosing a different track layout.
  {
    const Settings legacyOn = parseSettings("midiSf2ConsolidateInstruments=1\n");
    check(legacyOn.midiSf2Consolidation == "same_instrument",
          "legacy consolidateInstruments=true migrates to same_instrument");
    const Settings legacyOff = parseSettings("midiSf2ConsolidateInstruments=0\n");
    check(legacyOff.midiSf2Consolidation == "off", "legacy consolidateInstruments=false migrates to off");
    const Settings legacyInvalid = parseSettings("midiSf2ConsolidateInstruments=maybe\n");
    check(legacyInvalid.midiSf2Consolidation == "off",
          "a bad legacy boolean leaves the historical off layout");
    const Settings invalid = parseSettings("midiSf2Consolidation=invented_mode\n");
    check(invalid.midiSf2Consolidation == "off", "an unknown consolidation mode falls back to off");
    const Settings newWins =
        parseSettings("midiSf2ConsolidateInstruments=1\nmidiSf2Consolidation=pack_idle\n");
    check(newWins.midiSf2Consolidation == "pack_idle", "the new key wins over the legacy boolean");
    const Settings newBeforeLegacy =
        parseSettings("midiSf2Consolidation=match_volume_pan\nmidiSf2ConsolidateInstruments=1\n");
    check(newBeforeLegacy.midiSf2Consolidation == "match_volume_pan",
          "a later legacy key does not overwrite the new key");
    Settings direct;
    direct.midiSf2Consolidation = "not_a_mode";
    const Settings clamped = parseSettings(formatSettings(direct));
    check(clamped.midiSf2Consolidation == "off", "formatSettings/clampSettings sanitise an invalid mode");
    check(formatSettings(legacyOn).find("midiSf2Consolidation=same_instrument") != std::string::npos,
          "a migrated file writes the new key");
    check(formatSettings(legacyOn).find("midiSf2ConsolidateInstruments=") == std::string::npos,
          "the legacy boolean is never written again");
  }

  std::printf("\nchecks: %d passed, %d failed\n", g_checks - g_failures, g_failures);
  return g_failures == 0 ? 0 : 1;
}
