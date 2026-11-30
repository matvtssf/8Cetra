#include "loading_progress.h"

#include <QCloseEvent>
#include <QEventLoop>
#include <QFrame>
#include <QHBoxLayout>
#include <QKeyEvent>
#include <QLabel>
#include <QMetaObject>
#include <QProgressBar>
#include <QShowEvent>
#include <QTimer>
#include <QVBoxLayout>
#include <QWidget>

#include <algorithm>
#include <exception>
#include <thread>

namespace akseq::ui {

namespace {

thread_local LoadingProgressDialog* gActiveLoadingDialog = nullptr;

class ActiveDialogScope {
 public:
  explicit ActiveDialogScope(LoadingProgressDialog* dialog) noexcept : prev_(gActiveLoadingDialog) {
    gActiveLoadingDialog = dialog;
  }
  ~ActiveDialogScope() { gActiveLoadingDialog = prev_; }
  ActiveDialogScope(const ActiveDialogScope&) = delete;
  ActiveDialogScope& operator=(const ActiveDialogScope&) = delete;

 private:
  LoadingProgressDialog* prev_ = nullptr;
};

}  // namespace

void LoadingProgressReporter::setIndeterminate(std::string detail) {
  {
    std::lock_guard<std::mutex> lock(mutex_);
    state_.determinate = false;
    state_.percent = 0;
    if (!detail.empty()) {
      state_.hasDetail = true;
      state_.detail = std::move(detail);
    }
  }
  dirty_.store(true, std::memory_order_release);
}

void LoadingProgressReporter::setProgress(int percent, std::string detail) {
  {
    std::lock_guard<std::mutex> lock(mutex_);
    state_.determinate = true;
    state_.percent = std::clamp(percent, 0, 100);
    if (!detail.empty()) {
      state_.hasDetail = true;
      state_.detail = std::move(detail);
    }
  }
  dirty_.store(true, std::memory_order_release);
}

void LoadingProgressReporter::setTitle(std::string title) {
  {
    std::lock_guard<std::mutex> lock(mutex_);
    state_.hasTitle = true;
    state_.title = std::move(title);
  }
  dirty_.store(true, std::memory_order_release);
}

bool LoadingProgressReporter::takeUpdate(LoadingProgressSnapshot& out) {
  if (!dirty_.exchange(false, std::memory_order_acq_rel)) return false;
  std::lock_guard<std::mutex> lock(mutex_);
  out = state_;
  state_.hasTitle = false;
  state_.hasDetail = false;
  return true;
}

LoadingProgressDialog::LoadingProgressDialog(const Theme& theme, const QString& title,
                                             const QString& detail, QWidget* parent)
    : QDialog(parent) {
  setWindowTitle(title);
  setWindowFlags(Qt::Dialog | Qt::FramelessWindowHint);
  setWindowModality(Qt::WindowModal);
  setFixedWidth(440);
  setStyleSheet(theme.dialogStyleSheet());

  auto* column = new QVBoxLayout(this);
  column->setContentsMargins(18, 18, 18, 18);
  column->setSpacing(12);

  auto* headerFrame = new QFrame(this);
  headerFrame->setObjectName(QStringLiteral("dialogHeaderStrip"));
  auto* headerLayout = new QVBoxLayout(headerFrame);
  headerLayout->setContentsMargins(0, 0, 0, 0);
  headerLayout->setSpacing(4);

  auto* titleRow = new QHBoxLayout();
  titleRow->setContentsMargins(0, 0, 0, 0);
  titleRow->setSpacing(8);

  titleLabel_ = new QLabel(title, headerFrame);
  titleLabel_->setObjectName(QStringLiteral("openCardTitle"));
  titleRow->addWidget(titleLabel_, 1);

  percentLabel_ = new QLabel(QString(), headerFrame);
  percentLabel_->setObjectName(QStringLiteral("openCardDesc"));
  percentLabel_->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
  titleRow->addWidget(percentLabel_);

  headerLayout->addLayout(titleRow);

  detailLabel_ = new QLabel(detail, headerFrame);
  detailLabel_->setObjectName(QStringLiteral("openCardDesc"));
  detailLabel_->setWordWrap(true);
  detailLabel_->setVisible(!detail.isEmpty());
  headerLayout->addWidget(detailLabel_);

  column->addWidget(headerFrame);

  progressBar_ = new QProgressBar(this);
  progressBar_->setTextVisible(false);
  progressBar_->setFixedHeight(14);
  progressBar_->setRange(0, 0);
  column->addWidget(progressBar_);

  adjustSize();
  centerOverParent();
}

void LoadingProgressDialog::setTitle(const QString& title) {
  setWindowTitle(title);
  if (titleLabel_ != nullptr) titleLabel_->setText(title);
}

void LoadingProgressDialog::setDetail(const QString& detail) {
  if (detailLabel_ != nullptr) {
    detailLabel_->setText(detail);
    detailLabel_->setVisible(!detail.isEmpty());
  }
}

void LoadingProgressDialog::setIndeterminate() {
  if (progressBar_ != nullptr) {
    progressBar_->setRange(0, 0);
  }
  if (percentLabel_ != nullptr) {
    percentLabel_->clear();
  }
}

void LoadingProgressDialog::setProgress(int percent, const QString& detail) {
  const int clamped = std::clamp(percent, 0, 100);
  if (progressBar_ != nullptr) {
    if (progressBar_->minimum() != 0 || progressBar_->maximum() != 100) {
      progressBar_->setRange(0, 100);
    }
    progressBar_->setValue(clamped);
  }
  if (percentLabel_ != nullptr) {
    percentLabel_->setText(QStringLiteral("%1%").arg(clamped));
  }
  if (!detail.isEmpty()) setDetail(detail);
}

void LoadingProgressDialog::applySnapshot(const LoadingProgressSnapshot& snapshot) {
  if (snapshot.hasTitle) {
    setTitle(QString::fromStdString(snapshot.title));
  }
  if (snapshot.determinate) {
    setProgress(snapshot.percent,
                snapshot.hasDetail ? QString::fromStdString(snapshot.detail) : QString());
  } else {
    setIndeterminate();
    if (snapshot.hasDetail) {
      setDetail(QString::fromStdString(snapshot.detail));
    }
  }
}

void LoadingProgressDialog::finishAndClose() {
  locked_ = false;
  close();
}

QString LoadingProgressDialog::titleText() const {
  return titleLabel_ != nullptr ? titleLabel_->text() : QString();
}

QString LoadingProgressDialog::detailText() const {
  return detailLabel_ != nullptr ? detailLabel_->text() : QString();
}

QString LoadingProgressDialog::percentText() const {
  return percentLabel_ != nullptr ? percentLabel_->text() : QString();
}

LoadingProgressDialog* LoadingProgressDialog::activeDialog() noexcept {
  return gActiveLoadingDialog;
}

void LoadingProgressDialog::reject() {
  if (!locked_) QDialog::reject();
}

void LoadingProgressDialog::showEvent(QShowEvent* event) {
  QDialog::showEvent(event);
  centerOverParent();
}

void LoadingProgressDialog::closeEvent(QCloseEvent* event) {
  if (locked_) {
    event->ignore();
    return;
  }
  QDialog::closeEvent(event);
}

void LoadingProgressDialog::keyPressEvent(QKeyEvent* event) {
  if (locked_ && event->key() == Qt::Key_Escape) {
    event->ignore();
    return;
  }
  QDialog::keyPressEvent(event);
}

void LoadingProgressDialog::centerOverParent() {
  if (parentWidget() == nullptr) return;
  const QPoint center = parentWidget()->frameGeometry().center();
  move(center.x() - width() / 2, center.y() - height() / 2);
}

void runTaskWithLoadingProgress(QWidget* parent, const Theme& theme, bool suppressModals,
                                const QString& title, const QString& initialDetail,
                                const std::function<void(LoadingProgressReporter&)>& task) {
  if (gActiveLoadingDialog != nullptr) {
    if (!title.isEmpty()) gActiveLoadingDialog->setTitle(title);
    if (!initialDetail.isEmpty()) gActiveLoadingDialog->setDetail(initialDetail);
    LoadingProgressReporter nestedReporter;
    task(nestedReporter);
    return;
  }

  if (suppressModals || parent == nullptr || !parent->isVisible()) {
    LoadingProgressReporter reporter;
    task(reporter);
    return;
  }

  LoadingProgressDialog dlg(theme, title, initialDetail, parent);
  ActiveDialogScope activeScope(&dlg);
  dlg.show();

  LoadingProgressReporter reporter;
  QEventLoop loop;
  std::atomic<bool> done{false};
  std::exception_ptr thrown;

  QTimer pollTimer;
  pollTimer.setInterval(33);
  QObject::connect(&pollTimer, &QTimer::timeout, &dlg, [&]() {
    LoadingProgressSnapshot snap;
    if (reporter.takeUpdate(snap)) {
      dlg.applySnapshot(snap);
    }
    if (done.load(std::memory_order_acquire)) {
      loop.quit();
    }
  });
  pollTimer.start();

  std::thread worker([&]() {
    try {
      task(reporter);
    } catch (...) {
      thrown = std::current_exception();
    }
    done.store(true, std::memory_order_release);
    QMetaObject::invokeMethod(&loop, "quit", Qt::QueuedConnection);
  });

  if (!done.load(std::memory_order_acquire)) {
    loop.exec();
  }
  worker.join();
  pollTimer.stop();

  LoadingProgressSnapshot finalSnap;
  if (reporter.takeUpdate(finalSnap)) {
    dlg.applySnapshot(finalSnap);
  }
  dlg.finishAndClose();

  if (thrown) {
    std::rethrow_exception(thrown);
  }
}

}  // namespace akseq::ui
