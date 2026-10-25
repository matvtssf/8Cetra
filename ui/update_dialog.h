// THE UPDATE DIALOG (docs/146). See update_flow.h for how it is reached; see core/update for what it calls.
//
// One dialog with four faces rather than four dialogs: the offer, the download, the "ready to restart" state and
// the failure all describe the SAME update, and a chain of separate modals would lose that continuity (and give
// the user four windows to dismiss). A second, small class carries the plain "up to date" / "check failed"
// messages, which are answers rather than steps.
#pragma once

#include <QDialog>
#include <filesystem>
#include <memory>
#include <string>

#include "update_flow.h"

class QLabel;
class QProgressBar;
class QPushButton;
class QStackedWidget;
class QTextBrowser;
class QTimer;

namespace akseq::ui {

struct Theme;

class UpdateDialog : public QDialog {
 public:
  UpdateDialog(const Theme& theme, QWidget* parent, UpdateCheckOutcome outcome);

  // True once the package is downloaded, verified, unpacked and validated, and "restart" is the only thing
  // left. The flow reads these after exec() returns and hands the staging folder to the swapper.
  [[nodiscard]] bool packageReady() const { return packageReady_; }
  [[nodiscard]] const std::filesystem::path& stagingDir() const { return stagingDir_; }
  [[nodiscard]] const std::string& availableVersion() const { return outcome_.availableVersion; }

 protected:
  void mousePressEvent(QMouseEvent* event) override;
  void reject() override;

 private:
  struct DownloadJob;
  struct JobShared;

  void buildLayout();
  void showOfferPage();
  void showProgressPage(const QString& phaseText);
  void showReadyPage();
  void showErrorPage(const QString& message);
  void startDownload();
  void cancelDownload();
  void pollDownload();

  const Theme& theme_;
  UpdateCheckOutcome outcome_;
  struct ReleaseAssets {
    std::string zipUrl;
    std::string zipName;
    std::string checksumUrl;
    std::string checksumBody;
    std::string manifestUrl;
    std::string expectedSha256;
  };
  ReleaseAssets assets_;
  bool releaseUsable_ = false;
  bool packageReady_ = false;
  std::filesystem::path stagingDir_;
  std::filesystem::path updatesDir_;
  std::filesystem::path logFile_;
  std::filesystem::path appDir_;
  std::shared_ptr<JobShared> job_;
  QTimer* pollTimer_ = nullptr;

  QStackedWidget* pages_ = nullptr;
  QTextBrowser* notes_ = nullptr;
  QLabel* versionLabel_ = nullptr;
  QLabel* phaseLabel_ = nullptr;
  QProgressBar* progress_ = nullptr;
  QLabel* readyLabel_ = nullptr;
  QLabel* errorLabel_ = nullptr;
  QPushButton* downloadButton_ = nullptr;
  QPushButton* laterButton_ = nullptr;
  QPushButton* skipButton_ = nullptr;
  QPushButton* cancelButton_ = nullptr;
  QPushButton* restartButton_ = nullptr;
  QPushButton* closeButton_ = nullptr;
};

// A one-answer dialog: "you have the latest version", "the check could not reach the server", or "the update
// was not installed because ...". Modal, themed, one Close button.
class UpdateMessageDialog : public QDialog {
 public:
  UpdateMessageDialog(const Theme& theme, QWidget* parent, const QString& title, const QString& message);
};

}  // namespace akseq::ui
