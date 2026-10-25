// THE UPDATE CHECK'S UI-SIDE FLOW (docs/146).
//
// The network, version decision and install logic live in core/update and know nothing about Qt. This file is
// the thin scheduler between that code and the window: it runs the check off the UI thread, decides whether a
// dialog is warranted, and performs the "close, hand off to the swapper, quit" sequence. It exists as its own
// pair of files so the shell only needs two calls (startup and the Help menu) instead of owning any of it.
#pragma once

#include <cstdint>
#include <functional>
#include <string>

class QWidget;

namespace akseq::ui {

struct Theme;

struct UpdateCheckOutcome {
  enum class Kind : std::uint8_t {
    Disabled,  // this build has no release.json: a development build, updates are off
    UpToDate,
    Available,
    Skipped,   // newer exists but the user pressed "Skip this version"
    Failed,
  };

  Kind kind = Kind::Disabled;
  bool userInitiated = false;
  std::string currentVersion;
  std::string availableVersion;
  std::string notes;
  std::string pageUrl;
  std::string source;      // the feed that answered
  std::string feedBody;    // kept so the install step does not fetch the feed a second time
  std::string error;
};

// Should a launch check at all? True only for a packaged release (release.json beside the exe), an ordinary
// interactive launch, and when the last check is older than a day. `checkRun` is main.cpp's existing
// "this is a --screenshot/--selftest/--report run" flag: a network check in one of those would make a
// verification run depend on GitHub.
bool shouldAutoCheckAtStartup(bool checkRun);

// Runs the check on a background thread. `context` owns the callback and the poll timer: if it is destroyed
// before the check finishes, the callback is never invoked. `sourceOverride` is the `--update-source` value
// (a local file or a URL); empty means "use the release gate's feed".
void checkForUpdatesAsync(QWidget* context, std::string sourceOverride, bool userInitiated,
                          std::function<void(UpdateCheckOutcome)> onFinished);

// Presents a finished check. For Available it runs the offer/download/install dialog and, when the user asks to
// restart, closes the main window through the NORMAL close path (so a song-save prompt is not skipped), spawns
// the swapper and quits. Failed/UpToDate only speak when the check was user-initiated.
void presentUpdateCheckResult(QWidget* parent, const Theme& theme, UpdateCheckOutcome outcome);

}  // namespace akseq::ui
