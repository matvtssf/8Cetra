// Akao Sequencer — unified, themed, non-freezing loading progress dialog.
//
// Keeps the Qt event loop alive on the GUI thread while file reading, disc scanning, ROM locating,
// or driver importing runs on a worker thread, so Windows never flags the window as "(Not Responding)"
// and every long load shows either a determinate percentage or a smooth themed indeterminate bar.
#pragma once

#include "theme.h"

#include <QDialog>
#include <QString>

#include <atomic>
#include <functional>
#include <mutex>
#include <optional>
#include <string>
#include <type_traits>
#include <utility>

class QCloseEvent;
class QKeyEvent;
class QLabel;
class QProgressBar;
class QShowEvent;
class QWidget;

namespace akseq::ui {

struct LoadingProgressSnapshot {
  bool determinate = false;
  int percent = 0;
  bool hasTitle = false;
  std::string title;
  bool hasDetail = false;
  std::string detail;
};

// Thread-safe progress sink passed to background loading tasks.
class LoadingProgressReporter {
 public:
  void setIndeterminate(std::string detail = {});
  void setProgress(int percent, std::string detail = {});
  void setTitle(std::string title);
  [[nodiscard]] bool takeUpdate(LoadingProgressSnapshot& out);

 private:
  std::mutex mutex_;
  std::atomic<bool> dirty_{false};
  LoadingProgressSnapshot state_;
};

// Frameless, Theme-styled modal progress dialog. Dismissal is locked while loading is in flight.
class LoadingProgressDialog final : public QDialog {
  Q_OBJECT
 public:
  LoadingProgressDialog(const Theme& theme, const QString& title, const QString& detail,
                        QWidget* parent = nullptr);

  void setTitle(const QString& title);
  void setDetail(const QString& detail);
  void setIndeterminate();
  void setProgress(int percent, const QString& detail = {});
  void applySnapshot(const LoadingProgressSnapshot& snapshot);
  void finishAndClose();

  [[nodiscard]] QProgressBar* progressBar() const noexcept { return progressBar_; }
  [[nodiscard]] QString titleText() const;
  [[nodiscard]] QString detailText() const;
  [[nodiscard]] QString percentText() const;
  [[nodiscard]] bool isLocked() const noexcept { return locked_; }

  [[nodiscard]] static LoadingProgressDialog* activeDialog() noexcept;

 public slots:
  void reject() override;

 protected:
  void showEvent(QShowEvent* event) override;
  void closeEvent(QCloseEvent* event) override;
  void keyPressEvent(QKeyEvent* event) override;

 private:
  void centerOverParent();

  QLabel* titleLabel_ = nullptr;
  QLabel* percentLabel_ = nullptr;
  QLabel* detailLabel_ = nullptr;
  QProgressBar* progressBar_ = nullptr;
  bool locked_ = true;
};

// Runs `task` synchronously when `suppressModals` is true or `parent` is null/hidden (e.g. headless
// checks and CLI runs), or on a worker thread with a modal `LoadingProgressDialog` otherwise.
// Nested calls reuse the already-open dialog synchronously without spawning nested event loops.
void runTaskWithLoadingProgress(QWidget* parent, const Theme& theme, bool suppressModals,
                                const QString& title, const QString& initialDetail,
                                const std::function<void(LoadingProgressReporter&)>& task);

template <class Fn>
auto runWithLoadingProgress(QWidget* parent, const Theme& theme, bool suppressModals,
                            const QString& title, const QString& initialDetail, Fn&& work)
    -> std::decay_t<decltype(work(std::declval<LoadingProgressReporter&>()))> {
  using ResultT = std::decay_t<decltype(work(std::declval<LoadingProgressReporter&>()))>;
  if constexpr (std::is_void_v<ResultT>) {
    runTaskWithLoadingProgress(parent, theme, suppressModals, title, initialDetail,
                               [&](LoadingProgressReporter& reporter) { work(reporter); });
  } else {
    std::optional<ResultT> result;
    runTaskWithLoadingProgress(parent, theme, suppressModals, title, initialDetail,
                               [&](LoadingProgressReporter& reporter) {
                                 result.emplace(work(reporter));
                               });
    return std::move(*result);
  }
}

}  // namespace akseq::ui
