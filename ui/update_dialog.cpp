// The update offer/download/install dialog. See update_dialog.h for the shape and core/update for the work.

#include "update_dialog.h"

#include "io_dialogs.h"  // pathUtf8: the update paths are logs, never narrowed
#include "theme.h"

#include "akseq/loc/loc.h"
#include "akseq/update/http_client.h"
#include "akseq/update/update_feed.h"
#include "akseq/update/update_install.h"
#include "akseq/update/update_state.h"

#include <QApplication>
#include <QDesktopServices>
#include <QDialogButtonBox>
#include <QDir>
#include <QFont>
#include <QFrame>
#include <QHBoxLayout>
#include <QLabel>
#include <QMouseEvent>
#include <QProgressBar>
#include <QPushButton>
#include <QScrollBar>
#include <QStackedWidget>
#include <QTextBrowser>
#include <QTimer>
#include <QUrl>
#include <QVBoxLayout>
#include <QWindow>

#include <atomic>
#include <cstdint>
#include <fstream>
#include <memory>
#include <thread>
#include <utility>

namespace akseq::ui {
namespace {

QString locText(const char* key) { return QString::fromUtf8(akseq::loc::tr(key).c_str()); }

QString locText(const char* key, std::initializer_list<akseq::loc::Substitution> substitutes) {
  return QString::fromUtf8(akseq::loc::tr(key, substitutes).c_str());
}

QString textStyle(const Theme& theme) {
  return QStringLiteral("QLabel { background: transparent; color: %1; }").arg(theme.textPrimary.name());
}

// THE AUTOMATION AID FOR THE END-TO-END UPDATE PROOF (docs/146). With AKSEQ_UPDATE_AUTO_ACCEPT set, this dialog
// presses its own Download and then its own Restart: exactly the two clicks a person would make, so the
// self-installer can be driven against a real package with nobody at the keyboard. Unset, none of it is
// reachable; the environment-variable pattern is the same one the app's screenshot checks already use.
bool autoAcceptUpdate(bool feedIsLocal) {
  // Never allow environment-variable auto-accept against a remote HTTPS feed.
  return feedIsLocal && !qEnvironmentVariableIsEmpty("AKSEQ_UPDATE_AUTO_ACCEPT");
}

std::string sanitizePathPart(std::string_view raw, std::string_view fallback) {
  std::string out(raw);
  for (char& c : out) {
    const bool safe = (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                      c == '.' || c == '-' || c == '_';
    if (!safe) c = '_';
  }
  if (out.empty() || out == "." || out == ".." || out.find("..") != std::string::npos) {
    return std::string(fallback);
  }
  return out;
}

// The transfer phases, in the order the worker walks them. Kept as plain integers in an atomic because the
// worker must not touch Qt objects: the dialog polls this value on the UI thread instead.
enum class Phase : int {
  Download = 0,
  Verify = 1,
  Extract = 2,
  Validate = 3,
  Preserve = 4,
  Ready = 5,
  Failed = 6,
  Cancelled = 7,
};

QString phaseText(Phase phase) {
  switch (phase) {
    case Phase::Download:
      return locText("update.phase.download");
    case Phase::Verify:
      return locText("update.phase.verify");
    case Phase::Extract:
      return locText("update.phase.extract");
    case Phase::Validate:
      return locText("update.phase.validate");
    case Phase::Preserve:
      return locText("update.phase.preserve");
    case Phase::Ready:
      return locText("update.phase.ready");
    case Phase::Failed:
      return locText("update.phase.failed");
    case Phase::Cancelled:
      return locText("update.phase.cancelled");
  }
  return QString();
}

// One file's URL is either a feed URL or a local path (the tests and `--update-source` use the latter). Local
// copies are not a "network" step, so they are kept here rather than in the WinHTTP client.
bool copyFromSource(const std::string& source, const std::filesystem::path& destination,
                    bool allowLocal, const update::ProgressFn& progress, std::string* error) {
  if (update::isUncOrNetworkPath(source)) {
    if (error != nullptr) *error = "refusing UNC/network path from update feed";
    return false;
  }
  if (update::sourceIsLocal(source)) {
    if (!allowLocal) {
      if (error != nullptr) *error = "refusing local asset path from a remote update feed";
      return false;
    }
    std::string path(source);
    constexpr std::string_view kFile = "file://";
    if (path.rfind(kFile, 0) == 0) path = path.substr(kFile.size());
    if (path.size() >= 3 && path[0] == '/' && path[2] == ':') path.erase(0, 1);  // file:///C:/... -> C:/...
    if (progress) progress(0, 0);
    std::error_code ec;
    std::filesystem::copy_file(std::filesystem::path(path), destination,
                               std::filesystem::copy_options::overwrite_existing, ec);
    if (ec) {
      if (error != nullptr) *error = "cannot copy " + source + " (" + ec.message() + ")";
      return false;
    }
    return true;
  }
  const update::HttpOutcome outcome = update::downloadUrl(source, destination, progress, update::kMaxPackageBytes, error);
  if (outcome == update::HttpOutcome::Cancelled) {
    if (error != nullptr) *error = "cancelled";
    return false;
  }
  return outcome == update::HttpOutcome::Ok;
}

}  // namespace

struct UpdateDialog::JobShared {
  std::atomic<int> phase{static_cast<int>(Phase::Download)};
  std::atomic<std::uint64_t> received{0};
  std::atomic<std::uint64_t> total{0};
  std::atomic<bool> cancel{false};
  std::string error;  // written before the phase store, read after the phase load
};

struct UpdateDialog::DownloadJob {
  std::string zipUrl;
  std::string zipName;
  std::string checksumUrl;
  std::string expectedSha;
  std::string manifestUrl;
  std::string version;
  bool feedIsLocal = false;
  std::filesystem::path stagingDir;
  std::filesystem::path updatesDir;
  std::filesystem::path appDir;
  std::filesystem::path logFile;
};

UpdateDialog::UpdateDialog(const Theme& theme, QWidget* parent, UpdateCheckOutcome outcome)
    : QDialog(parent), theme_(theme), outcome_(std::move(outcome)) {
  const update::UpdatePaths paths = update::resolveUpdatePaths();
  appDir_ = paths.appDir;
  updatesDir_ = paths.updatesDir;
  logFile_ = paths.logFile;

  // The release is re-parsed from the feed body rather than passed down as a second structure: the body is
  // the authority, and a copied struct would be one more thing that can disagree with it.
  update::ReleaseInfo release;
  std::string parseError;
  if (!outcome_.feedBody.empty() && update::parseReleaseFeed(outcome_.feedBody, &release, &parseError)) {
    const update::ReleaseAsset* zip = release.zipAsset();
    const update::ReleaseAsset* checksum = release.checksumAsset();
    const update::ReleaseAsset* manifest = release.manifestAsset();
    if (zip != nullptr) {
      assets_.zipUrl = zip->url;
      assets_.zipName = zip->name;
      assets_.expectedSha256 = zip->sha256;
    }
    if (checksum != nullptr) assets_.checksumUrl = checksum->url;
    if (manifest != nullptr) assets_.manifestUrl = manifest->url;
    releaseUsable_ = !assets_.zipUrl.empty() && (!assets_.expectedSha256.empty() || !assets_.checksumUrl.empty());
    stagingDir_ = update::stagingDirFor(appDir_, release.version.string());
  }

  setWindowTitle(locText("update.title"));
  setWindowFlags(Qt::Dialog | Qt::FramelessWindowHint);
  setModal(true);
  // WIDE ENOUGH FOR A CHANGELOG, not just a sentence. The notes area is the release's own changelog (tens of
  // KB, many headings and bullets); at the old 640x520 it showed about a dozen plain-text lines at a time, which
  // made "what's new" a scrolling chore instead of an answer. The rest of the dialog is unchanged and still fits
  // a 1366x768 laptop.
  setFixedSize(760, 640);
  setStyleSheet(theme.dialogStyleSheet());
  buildLayout();

  if (!releaseUsable_) {
    showErrorPage(locText("update.error.noPackage"));
  } else {
    showOfferPage();
    // The automated proof clicks the same button a user would, once the offer page has been laid out.
    if (autoAcceptUpdate(update::sourceIsLocal(outcome_.source))) {
      QTimer::singleShot(600, this, [this]() {
        if (downloadButton_ != nullptr) downloadButton_->click();
      });
    }
  }
}

void UpdateDialog::buildLayout() {
  auto* column = new QVBoxLayout(this);
  column->setContentsMargins(18, 16, 18, 18);
  column->setSpacing(12);

  // Header: title plus the frameless close button. The whole top strip is a drag handle (mousePressEvent).
  auto* header = new QHBoxLayout();
  header->setContentsMargins(0, 0, 0, 0);
  auto* title = new QLabel(locText("update.title"), this);
  QFont titleFont = title->font();
  titleFont.setPointSize(titleFont.pointSize() + 2);
  titleFont.setBold(true);
  title->setFont(titleFont);
  title->setStyleSheet(textStyle(theme_));
  header->addWidget(title);
  header->addStretch(1);
  auto* close = new QPushButton(QStringLiteral("\u2715"), this);
  close->setFixedSize(26, 26);
  close->setCursor(Qt::PointingHandCursor);
  close->setStyleSheet(QStringLiteral(
                           "QPushButton { background: transparent; border: none; color: %1; font-size: 13px; }"
                           "QPushButton:hover { color: %2; }")
                           .arg(theme_.textDim.name(), theme_.textPrimary.name()));
  connect(close, &QPushButton::clicked, this, &QDialog::reject);
  header->addWidget(close);
  column->addLayout(header);

  pages_ = new QStackedWidget(this);
  column->addWidget(pages_, 1);

  // ---- offer page ---------------------------------------------------------------------------------
  auto* offer = new QWidget(pages_);
  auto* offerLayout = new QVBoxLayout(offer);
  offerLayout->setContentsMargins(0, 0, 0, 0);
  offerLayout->setSpacing(10);

  auto* card = new QFrame(offer);
  card->setObjectName(QStringLiteral("dialogCard"));
  auto* cardLayout = new QVBoxLayout(card);
  cardLayout->setContentsMargins(18, 16, 18, 16);
  cardLayout->setSpacing(8);

  versionLabel_ = new QLabel(card);
  versionLabel_->setWordWrap(true);
  versionLabel_->setStyleSheet(textStyle(theme_));
  QFont versionFont = versionLabel_->font();
  versionFont.setPointSize(versionFont.pointSize() + 1);
  versionLabel_->setFont(versionFont);
  cardLayout->addWidget(versionLabel_);

  auto* notesHeading = new QLabel(locText("update.notes.heading"), card);
  notesHeading->setStyleSheet(QStringLiteral("QLabel { background: transparent; color: %1; }").arg(theme_.textDim.name()));
  cardLayout->addWidget(notesHeading);

  notes_ = new QTextBrowser(card);
  notes_->setOpenExternalLinks(false);
  notes_->setFrameShape(QFrame::NoFrame);
  notes_->setMinimumHeight(300);
  notes_->setStyleSheet(QStringLiteral("QTextBrowser { background: %1; color: %2; border: 1px solid %3; "
                                       "border-radius: 4px; padding: 8px; }")
                            .arg(theme_.panelBg.name(), theme_.textPrimary.name(), theme_.border.name()));
  cardLayout->addWidget(notes_, 1);
  offerLayout->addWidget(card, 1);

  auto* offerButtons = new QHBoxLayout();
  laterButton_ = new QPushButton(locText("update.later"), offer);
  skipButton_ = new QPushButton(locText("update.skip"), offer);
  downloadButton_ = new QPushButton(locText("update.download"), offer);
  downloadButton_->setObjectName(QStringLiteral("primaryButton"));
  downloadButton_->setDefault(true);
  offerButtons->addWidget(skipButton_);
  offerButtons->addWidget(laterButton_);
  offerButtons->addStretch(1);
  offerButtons->addWidget(downloadButton_);
  offerLayout->addLayout(offerButtons);
  pages_->addWidget(offer);

  connect(laterButton_, &QPushButton::clicked, this, &QDialog::reject);
  connect(skipButton_, &QPushButton::clicked, this, [this]() {
    // Remember exactly one skipped version. The next release must still be offered, so the value is a version
    // number and not a boolean.
    update::UpdatePaths paths = update::resolveUpdatePaths();
    update::UpdatePreferences prefs;
    update::loadUpdatePreferences(paths.stateFile, &prefs, nullptr);
    prefs.skippedVersion = outcome_.availableVersion;
    update::saveUpdatePreferences(paths.stateFile, prefs, nullptr);
    reject();
  });
  connect(downloadButton_, &QPushButton::clicked, this, &UpdateDialog::startDownload);

  // ---- progress page ------------------------------------------------------------------------------
  auto* progressPage = new QWidget(pages_);
  auto* progressLayout = new QVBoxLayout(progressPage);
  progressLayout->setContentsMargins(0, 0, 0, 0);
  progressLayout->setSpacing(12);
  progressLayout->addStretch(1);
  phaseLabel_ = new QLabel(progressPage);
  phaseLabel_->setAlignment(Qt::AlignCenter);
  phaseLabel_->setStyleSheet(textStyle(theme_));
  progressLayout->addWidget(phaseLabel_);
  progress_ = new QProgressBar(progressPage);
  progress_->setTextVisible(false);
  progress_->setRange(0, 1000);
  progress_->setFixedHeight(10);
  progress_->setStyleSheet(QStringLiteral(
                               "QProgressBar { background: %1; border: 1px solid %2; border-radius: 4px; }"
                               "QProgressBar::chunk { background: %3; border-radius: 3px; }")
                               .arg(theme_.controlBg.name(), theme_.border.name(), theme_.accent.name()));
  progressLayout->addWidget(progress_);
  auto* cancelRow = new QHBoxLayout();
  cancelRow->addStretch(1);
  cancelButton_ = new QPushButton(locText("update.cancel"), progressPage);
  cancelRow->addWidget(cancelButton_);
  cancelRow->addStretch(1);
  progressLayout->addLayout(cancelRow);
  progressLayout->addStretch(2);
  pages_->addWidget(progressPage);
  connect(cancelButton_, &QPushButton::clicked, this, &UpdateDialog::cancelDownload);

  // ---- ready page ---------------------------------------------------------------------------------
  auto* readyPage = new QWidget(pages_);
  auto* readyLayout = new QVBoxLayout(readyPage);
  readyLayout->setContentsMargins(0, 0, 0, 0);
  readyLayout->setSpacing(12);
  readyLayout->addStretch(1);
  readyLabel_ = new QLabel(readyPage);
  readyLabel_->setWordWrap(true);
  readyLabel_->setAlignment(Qt::AlignCenter);
  readyLabel_->setStyleSheet(textStyle(theme_));
  readyLayout->addWidget(readyLabel_);
  auto* readyButtons = new QHBoxLayout();
  readyButtons->addStretch(1);
  auto* readyLater = new QPushButton(locText("update.later"), readyPage);
  restartButton_ = new QPushButton(locText("update.restart"), readyPage);
  restartButton_->setObjectName(QStringLiteral("primaryButton"));
  restartButton_->setDefault(true);
  readyButtons->addWidget(readyLater);
  readyButtons->addWidget(restartButton_);
  readyButtons->addStretch(1);
  readyLayout->addLayout(readyButtons);
  readyLayout->addStretch(2);
  pages_->addWidget(readyPage);
  connect(readyLater, &QPushButton::clicked, this, &QDialog::reject);
  connect(restartButton_, &QPushButton::clicked, this, &QDialog::accept);

  // ---- error page ---------------------------------------------------------------------------------
  auto* errorPage = new QWidget(pages_);
  auto* errorLayout = new QVBoxLayout(errorPage);
  errorLayout->setContentsMargins(0, 0, 0, 0);
  errorLayout->setSpacing(12);
  errorLayout->addStretch(1);
  errorLabel_ = new QLabel(errorPage);
  errorLabel_->setWordWrap(true);
  errorLabel_->setAlignment(Qt::AlignCenter);
  errorLabel_->setStyleSheet(QStringLiteral("QLabel { background: transparent; color: %1; }").arg(theme_.warning.name()));
  errorLayout->addWidget(errorLabel_);
  auto* errorButtons = new QHBoxLayout();
  errorButtons->addStretch(1);
  closeButton_ = new QPushButton(locText("update.close"), errorPage);
  errorButtons->addWidget(closeButton_);
  errorButtons->addStretch(1);
  errorLayout->addLayout(errorButtons);
  errorLayout->addStretch(2);
  pages_->addWidget(errorPage);
  connect(closeButton_, &QPushButton::clicked, this, &QDialog::reject);
}

void UpdateDialog::showOfferPage() {
  pages_->setCurrentIndex(0);
  versionLabel_->setText(locText("update.available", {{"version", outcome_.availableVersion},
                                                      {"current", outcome_.currentVersion}}));
  // THE RELEASE BODY IS MARKDOWN, AND IT IS THE CHANGELOG. A release is published with
  // docs/releases/<version>.md as its body (tools/publish_release.ps1 -NotesFile), so the notes are headings,
  // bold lead-ins and bullets. Rendering them as plain text showed the '#' and '**' markers and turned "what's
  // new" into raw markup; setMarkdown renders the same document the release page shows. The body is JSON-parsed
  // and length-capped before it reaches here, and Qt's markdown reader executes nothing, so a hostile feed can
  // at worst produce ugly notes.
  if (outcome_.notes.empty()) {
    notes_->setPlainText(locText("update.notes.empty"));
  } else {
    notes_->setMarkdown(QString::fromUtf8(outcome_.notes.c_str()));
  }
  // A CAPTURE AID, INERT UNLESS SET: scroll the changelog to its end before the screenshot timer fires. The
  // offer page otherwise photographs only the first screen, which cannot show that the notes are COMPLETE --
  // the failure this dialog exists to avoid (a cap cutting the newest entries) looked identical from the top.
  if (!qEnvironmentVariableIsEmpty("AKSEQ_SHOT_NOTES_END")) {
    QTimer::singleShot(600, this, [this]() {
      if (notes_ != nullptr && notes_->verticalScrollBar() != nullptr) {
        notes_->verticalScrollBar()->setValue(notes_->verticalScrollBar()->maximum());
      }
    });
  }
}

void UpdateDialog::showProgressPage(const QString& phaseTextValue) {
  pages_->setCurrentIndex(1);
  phaseLabel_->setText(phaseTextValue);
  progress_->setRange(0, 1000);
  progress_->setValue(0);
  cancelButton_->setEnabled(true);
}

void UpdateDialog::showReadyPage() {
  pages_->setCurrentIndex(2);
  readyLabel_->setText(locText("update.ready", {{"version", outcome_.availableVersion}}));
}

void UpdateDialog::showErrorPage(const QString& message) {
  pages_->setCurrentIndex(3);
  errorLabel_->setText(message);
}

void UpdateDialog::startDownload() {
  if (!releaseUsable_ || job_ != nullptr) return;
  showProgressPage(phaseText(Phase::Download));

  auto job = std::make_shared<JobShared>();
  job_ = job;

  // Everything the worker needs is COPIED out of the dialog first: the dialog can be closed (and destroyed)
  // while the transfer is in flight, and a worker touching `this` after that is a crash.
  DownloadJob download;
  download.zipUrl = assets_.zipUrl;
  download.zipName = assets_.zipName;
  download.checksumUrl = assets_.checksumUrl;
  download.expectedSha = assets_.expectedSha256;
  download.manifestUrl = assets_.manifestUrl;
  download.version = outcome_.availableVersion;
  download.feedIsLocal = update::sourceIsLocal(outcome_.source);
  download.stagingDir = stagingDir_;
  download.updatesDir = updatesDir_;
  download.appDir = appDir_;
  download.logFile = logFile_;

  std::thread([job, download]() {
    // EVERY FAILURE IS WRITTEN TO update.log, because the dialog can only show a sentence and this is the
    // record a support report needs. The same log carries the swapper's steps, so a failed update reads as one
    // story: what was attempted, which path was refused, and what the operating system said.
    const auto log = [&download](const std::string& message) {
      if (!download.logFile.empty()) update::appendUpdateLog(download.logFile, message);
    };
    const auto fail = [&job, &log](const std::string& message) {
      log("update failed: " + message);
      job->error = message;
      job->phase.store(static_cast<int>(Phase::Failed), std::memory_order_release);
    };
    const auto cancelled = [&job]() {
      job->phase.store(static_cast<int>(Phase::Cancelled), std::memory_order_release);
    };
    std::error_code ec;
    log("update: version " + download.version + ", staging " + akseq::ui::pathUtf8(download.stagingDir) + ", downloads " +
        akseq::ui::pathUtf8(download.updatesDir));
    const std::string safeVersion = sanitizePathPart(download.version, "next");
    const std::filesystem::path downloadDir = download.updatesDir / safeVersion;
    std::filesystem::create_directories(downloadDir, ec);
    if (ec) {
      fail("cannot create the download folder '" + akseq::ui::pathUtf8(downloadDir) + "' (" + ec.message() + ")");
      return;
    }
    const std::string fallbackZipName = "8Cetra-" + safeVersion + "-win64.zip";
    const std::string safeZipName = sanitizePathPart(download.zipName, fallbackZipName);
    const std::filesystem::path packagePath = downloadDir / safeZipName;
    const update::ProgressFn progress = [&job](std::uint64_t received, std::uint64_t total) {
      job->received.store(received, std::memory_order_relaxed);
      job->total.store(total, std::memory_order_relaxed);
      return !job->cancel.load(std::memory_order_relaxed);
    };

    job->phase.store(static_cast<int>(Phase::Download), std::memory_order_release);
    std::string error;
    if (!copyFromSource(download.zipUrl, packagePath, download.feedIsLocal, progress, &error)) {
      if (job->cancel.load()) {
        cancelled();
      } else {
        fail("the update could not be downloaded: " + error);
      }
      return;
    }
    if (job->cancel.load()) {
      cancelled();
      return;
    }

    // THE HASH IS PART OF THE TRUST. Without a published digest the download is refused: TLS alone proves the
    // server, not that the asset is the build the release notes describe.
    job->phase.store(static_cast<int>(Phase::Verify), std::memory_order_release);
    std::string expected = download.expectedSha;
    if (expected.empty() && !download.checksumUrl.empty()) {
      if (update::isUncOrNetworkPath(download.checksumUrl) ||
          (!download.feedIsLocal && update::sourceIsLocal(download.checksumUrl))) {
        fail("refusing local/UNC checksum path from a remote update feed");
        return;
      }
      std::string checksumBody;
      std::string fetchError;
      if (update::fetchText(download.checksumUrl, update::kMaxFeedBytes, &checksumBody, &fetchError) != update::HttpOutcome::Ok) {
        fail("the release's checksum could not be read: " + fetchError);
        return;
      }
      std::size_t begin = 0;
      while (begin < checksumBody.size() && (checksumBody[begin] == ' ' || checksumBody[begin] == '\n' || checksumBody[begin] == '\r')) {
        ++begin;
      }
      const std::size_t end = checksumBody.find_first_of(" \t\r\n", begin);
      expected = checksumBody.substr(begin, end == std::string::npos ? std::string::npos : end - begin);
    }
    if (expected.size() != 64) {
      fail(locText("update.error.noChecksum").toStdString());
      return;
    }
    std::string mismatch;
    if (!update::verifyFileSha256(packagePath, expected, &mismatch)) {
      fail(mismatch);
      return;
    }
    if (job->cancel.load()) {
      cancelled();
      return;
    }

    job->phase.store(static_cast<int>(Phase::Extract), std::memory_order_release);
    std::string detail;
    if (!update::extractPackage(packagePath, download.stagingDir, &detail)) {
      fail(detail);
      return;
    }

    job->phase.store(static_cast<int>(Phase::Validate), std::memory_order_release);
    update::PackageManifest manifest;
    bool haveManifest = false;
    if (!download.manifestUrl.empty()) {
      if (update::isUncOrNetworkPath(download.manifestUrl) ||
          (!download.feedIsLocal && update::sourceIsLocal(download.manifestUrl))) {
        fail("refusing local/UNC manifest path from a remote update feed");
        return;
      }
      std::string manifestBody;
      std::string fetchError;
      if (update::fetchText(download.manifestUrl, update::kMaxFeedBytes, &manifestBody, &fetchError) != update::HttpOutcome::Ok) {
        fail("the package manifest could not be read: " + fetchError);
        return;
      }
      const std::filesystem::path manifestPath = downloadDir / "files.json";
      {
        std::ofstream out(manifestPath, std::ios::binary | std::ios::trunc);
        if (!out) {
          fail("cannot write the package manifest");
          return;
        }
        out.write(manifestBody.data(), static_cast<std::streamsize>(manifestBody.size()));
      }
      std::string manifestError;
      if (!update::loadPackageManifest(manifestPath, &manifest, &manifestError)) {
        fail(manifestError);
        return;
      }
      haveManifest = true;
    }
    if (!update::validateStagedPayload(download.stagingDir, download.version, haveManifest ? &manifest : nullptr, &detail)) {
      fail(detail);
      return;
    }

    job->phase.store(static_cast<int>(Phase::Preserve), std::memory_order_release);
    update::PackageManifest oldManifest;
    bool haveOldManifest = false;
    {
      const std::filesystem::path oldManifestPath = download.appDir / update::kPackageManifestName;
      if (std::filesystem::exists(oldManifestPath, ec)) {
        std::string oldError;
        if (update::loadPackageManifest(oldManifestPath, &oldManifest, &oldError)) haveOldManifest = true;
      }
    }
    if (!update::preserveUserFiles(download.appDir, download.stagingDir, haveOldManifest ? &oldManifest : nullptr, &detail)) {
      fail(detail);
      return;
    }

    log("update: staged and verified " + download.version + " at " + akseq::ui::pathUtf8(download.stagingDir));
    job->phase.store(static_cast<int>(Phase::Ready), std::memory_order_release);
  }).detach();

  pollTimer_ = new QTimer(this);
  pollTimer_->setInterval(120);
  connect(pollTimer_, &QTimer::timeout, this, &UpdateDialog::pollDownload);
  pollTimer_->start();
}

void UpdateDialog::cancelDownload() {
  if (job_ == nullptr) return;
  job_->cancel.store(true, std::memory_order_relaxed);
  cancelButton_->setEnabled(false);
  phaseLabel_->setText(locText("update.cancelling"));
}

void UpdateDialog::pollDownload() {
  if (job_ == nullptr || pollTimer_ == nullptr) return;
  const Phase phase = static_cast<Phase>(job_->phase.load(std::memory_order_acquire));
  if (phase == Phase::Failed) {
    pollTimer_->stop();
    showErrorPage(QString::fromUtf8(job_->error.c_str()));
    return;
  }
  if (phase == Phase::Cancelled) {
    pollTimer_->stop();
    showOfferPage();
    return;
  }
  if (phase == Phase::Ready) {
    pollTimer_->stop();
    packageReady_ = true;
    showReadyPage();
    // The second click of the automated proof: "Restart and install".
    if (autoAcceptUpdate(update::sourceIsLocal(outcome_.source))) {
      QTimer::singleShot(500, this, [this]() { accept(); });
    }
    return;
  }
  phaseLabel_->setText(phaseText(phase));
  const std::uint64_t total = job_->total.load(std::memory_order_relaxed);
  const std::uint64_t received = job_->received.load(std::memory_order_relaxed);
  if (phase == Phase::Download) {
    if (total > 0) {
      progress_->setRange(0, 1000);
      progress_->setValue(static_cast<int>(received * 1000 / total));
    } else {
      progress_->setRange(0, 0);  // no declared length: an indeterminate bar, not a lying 0%
    }
  } else {
    progress_->setRange(0, 0);
  }
}

void UpdateDialog::reject() {
  if (job_ != nullptr) job_->cancel.store(true, std::memory_order_relaxed);
  QDialog::reject();
}

void UpdateDialog::mousePressEvent(QMouseEvent* event) {
  // Same frameless drag rule as the About modal: the top strip moves the window.
  if (event->button() == Qt::LeftButton && event->position().y() < 36 && windowHandle() != nullptr) {
    windowHandle()->startSystemMove();
    event->accept();
    return;
  }
  QDialog::mousePressEvent(event);
}

UpdateMessageDialog::UpdateMessageDialog(const Theme& theme, QWidget* parent, const QString& title,
                                         const QString& message)
    : QDialog(parent) {
  setWindowTitle(title);
  setWindowFlags(Qt::Dialog | Qt::FramelessWindowHint);
  setModal(true);
  setFixedWidth(520);
  setStyleSheet(theme.dialogStyleSheet());
  auto* column = new QVBoxLayout(this);
  column->setContentsMargins(18, 16, 18, 18);
  column->setSpacing(12);
  auto* heading = new QLabel(title, this);
  QFont headingFont = heading->font();
  headingFont.setBold(true);
  heading->setFont(headingFont);
  heading->setStyleSheet(QStringLiteral("QLabel { background: transparent; color: %1; }").arg(theme.textPrimary.name()));
  column->addWidget(heading);
  auto* body = new QLabel(message, this);
  body->setWordWrap(true);
  body->setTextInteractionFlags(Qt::TextSelectableByMouse);
  body->setStyleSheet(QStringLiteral("QLabel { background: transparent; color: %1; }").arg(theme.textDim.name()));
  column->addWidget(body);
  auto* buttons = new QDialogButtonBox(QDialogButtonBox::Close, this);
  // NO qtbase_ja TRANSLATOR IS LOADED, so Qt's standard Close text is English; use the catalog's word.
  buttons->button(QDialogButtonBox::Close)->setText(locText("dialog.close"));
  connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
  column->addWidget(buttons);
  adjustSize();
}

}  // namespace akseq::ui
