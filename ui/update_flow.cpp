// The update check's UI-side flow. See update_flow.h for the split between this and core/update.

#include "update_flow.h"

#include "theme.h"
#include "update_dialog.h"

#include "akseq/loc/loc.h"
#include "akseq/update/http_client.h"
#include "akseq/update/update_feed.h"
#include "akseq/update/update_install.h"
#include "akseq/update/update_state.h"

#include <QByteArray>
#include <QCoreApplication>
#include <QDialog>
#include <QTimer>
#include <QWidget>

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>
#include <thread>
#include <utility>

namespace akseq::ui {
namespace {

QString locText(const char* key) { return QString::fromUtf8(akseq::loc::tr(key).c_str()); }

QString locText(const char* key, std::initializer_list<akseq::loc::Substitution> substitutes) {
  return QString::fromUtf8(akseq::loc::tr(key, substitutes).c_str());
}

// The worker's result crosses threads through this: `done` is the release/acquire flag, the outcome is written
// before it and read after it.
struct CheckShared {
  std::atomic<int> done{0};
  UpdateCheckOutcome outcome;
};

void resolveOutcome(UpdateCheckOutcome* outcome, const std::string& sourceOverride, bool userInitiated) {
  outcome->userInitiated = userInitiated;
  const update::UpdatePaths paths = update::resolveUpdatePaths();
  std::string gateError;
  const update::ReleaseGate gate = update::readReleaseGate(paths.appDir, &gateError);
  update::UpdatePreferences prefs;
  update::loadUpdatePreferences(paths.stateFile, &prefs, nullptr);
  const bool allowPrerelease = prefs.channel == "beta" || gate.channel == "beta";

  std::string source = sourceOverride;
  if (source.empty()) {
    if (!gate.enabled) {
      outcome->kind = UpdateCheckOutcome::Kind::Disabled;
      outcome->error = gateError.empty() ? "this build has no release.json, so updates are disabled" : gateError;
      return;
    }
    source = update::effectiveFeedUrl(gate);
  }
  outcome->source = source;

  std::string body;
  std::string error;
  const update::HttpOutcome fetched = update::fetchText(source, update::kMaxFeedBytes, &body, &error);
  if (fetched != update::HttpOutcome::Ok) {
    outcome->kind = UpdateCheckOutcome::Kind::Failed;
    outcome->error = error.empty() ? "the update feed could not be read" : error;
    return;
  }
  update::ReleaseInfo release;
  std::string feedError;
  if (!update::parseReleaseFeed(body, &release, &feedError)) {
    outcome->kind = UpdateCheckOutcome::Kind::Failed;
    outcome->error = feedError;
    return;
  }

  const update::Version current = update::currentVersion();
  outcome->currentVersion = current.display();
  outcome->availableVersion = release.version.display();
  outcome->notes = release.notes;
  outcome->pageUrl = release.pageUrl;
  outcome->feedBody = body;

  // A manual check shows what the feed says even for a version the user skipped; only the automatic launch
  // check honours the skip. That is the difference between "you asked" and "we volunteered".
  const update::UpdateDecision decision =
      update::decideUpdate(current, release, allowPrerelease,
                           userInitiated ? std::string_view() : std::string_view(prefs.skippedVersion));
  switch (decision) {
    case update::UpdateDecision::Newer:
      outcome->kind = UpdateCheckOutcome::Kind::Available;
      break;
    case update::UpdateDecision::Skipped:
      outcome->kind = UpdateCheckOutcome::Kind::Skipped;
      break;
    case update::UpdateDecision::Prerelease:
      // On the stable channel a beta is not an update for this user: report it as current.
      outcome->kind = UpdateCheckOutcome::Kind::UpToDate;
      break;
    case update::UpdateDecision::UpToDate:
    case update::UpdateDecision::Older:
      outcome->kind = UpdateCheckOutcome::Kind::UpToDate;
      break;
  }

  // The check time is recorded only on a successful answer (including "up to date"), so a failed check is
  // retried next launch rather than suppressed for a day.
  prefs.lastCheckUnix = update::nowUnixSeconds();
  update::saveUpdatePreferences(paths.stateFile, prefs, nullptr);
}

}  // namespace

bool shouldAutoCheckAtStartup(bool checkRun) {
  // The verification/screenshot/report runs must not depend on GitHub: they are deterministic checks, and an
  // update prompt appearing mid-capture would corrupt exactly the thing those flags exist to measure.
  if (checkRun) return false;
  if (!qgetenv("AKSEQ_NO_UPDATE_CHECK").isEmpty()) return false;
  const update::UpdatePaths paths = update::resolveUpdatePaths();
  std::string gateError;
  const update::ReleaseGate gate = update::readReleaseGate(paths.appDir, &gateError);
  if (!gate.enabled) return false;  // a development build: updates are off, and it says so nowhere
  update::UpdatePreferences prefs;
  update::loadUpdatePreferences(paths.stateFile, &prefs, nullptr);
  return update::autoCheckDue(prefs, update::nowUnixSeconds());
}

void checkForUpdatesAsync(QWidget* context, std::string sourceOverride, bool userInitiated,
                          std::function<void(UpdateCheckOutcome)> onFinished) {
  if (context == nullptr || !onFinished) return;
  auto shared = std::make_shared<CheckShared>();
  // The timer is parented to the calling widget: closing/destroying the window stops the polling and drops the
  // callback (Qt disconnects it), while the worker thread keeps its own shared_ptr and finishes harmlessly.
  auto* timer = new QTimer(context);
  timer->setInterval(120);
  QObject::connect(timer, &QTimer::timeout, context,
                   [timer, shared, onFinished = std::move(onFinished)]() mutable {
                     if (shared->done.load(std::memory_order_acquire) == 0) return;
                     timer->stop();
                     timer->deleteLater();
                     onFinished(shared->outcome);
                   });
  timer->start();
  std::thread([shared, sourceOverride = std::move(sourceOverride), userInitiated]() {
    resolveOutcome(&shared->outcome, sourceOverride, userInitiated);
    shared->done.store(1, std::memory_order_release);
  }).detach();
}

void presentUpdateCheckResult(QWidget* parent, const Theme& theme, UpdateCheckOutcome outcome) {
  const auto showMessage = [&theme, parent](const QString& title, const QString& message) {
    UpdateMessageDialog dialog(theme, parent, title, message);
    dialog.exec();
  };

  switch (outcome.kind) {
    case UpdateCheckOutcome::Kind::Disabled:
      if (outcome.userInitiated) {
        showMessage(locText("update.title"), locText("update.error.disabled"));
      }
      return;
    case UpdateCheckOutcome::Kind::Failed:
      // An automatic check that could not reach the server stays silent: no offline machine should be told
      // about a "problem" it cannot act on. Only the user's own "check for updates" reports the failure.
      if (outcome.userInitiated) {
        showMessage(locText("update.checkFailed"), QString::fromUtf8(outcome.error.c_str()));
      }
      return;
    case UpdateCheckOutcome::Kind::UpToDate:
      if (outcome.userInitiated) {
        showMessage(locText("update.title"),
                    locText("update.upToDate", {{"current", outcome.currentVersion}}));
      }
      return;
    case UpdateCheckOutcome::Kind::Skipped:
      return;
    case UpdateCheckOutcome::Kind::Available:
      break;
  }

  UpdateDialog dialog(theme, parent, std::move(outcome));
  if (dialog.exec() != QDialog::Accepted || !dialog.packageReady()) {
    return;  // closed, "later", or the transfer failed: the staged folder is cleaned up by the next launch
  }

  // THE NORMAL CLOSE PATH RUNS FIRST. A user with an unsaved song must get the save prompt; skipping it to
  // finish an update would trade a file for a version number.
  if (parent != nullptr && !parent->close()) return;

  const update::UpdatePaths paths = update::resolveUpdatePaths();
  update::ApplyRequest request;
  request.appDir = paths.appDir;
  request.stagingDir = dialog.stagingDir();
  request.logFile = paths.logFile;
  request.waitPid = static_cast<std::uint32_t>(QCoreApplication::applicationPid());
  request.relaunch = true;

  std::string detail;
  const std::filesystem::path currentExe(QCoreApplication::applicationFilePath().toStdWString());
  if (!update::spawnSwapper(currentExe, request, &detail)) {
    update::appendUpdateLog(paths.logFile, "update: could not start the swapper: " + detail);
    if (parent != nullptr) {
      parent->show();
      parent->raise();
    }
    showMessage(locText("update.installFailed"), QString::fromUtf8(detail.c_str()));
    return;
  }
  // The swapper waits for this process to exit and then swaps the folder and starts the new build. Quitting is
  // the last step; there is nothing left for this build to say.
  QCoreApplication::quit();
}

}  // namespace akseq::ui
