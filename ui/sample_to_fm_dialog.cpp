#include "sample_to_fm_dialog.h"

#include "akseq/loc/loc.h"
#include "dialog_chrome.h"

#include <QAbstractItemView>
#include <QFrame>
#include <QHeaderView>
#include <QHBoxLayout>
#include <QLabel>
#include <QMouseEvent>
#include <QPushButton>
#include <QTableWidget>
#include <QTableWidgetItem>
#include <QVBoxLayout>

namespace akseq::ui {

namespace {

[[nodiscard]] QString locText(const char* key) {
  return QString::fromStdString(akseq::loc::tr(key));
}

}  // namespace

SampleToFmDialog::SampleToFmDialog(const Theme& theme,
                                   const akseq::play::AkaoBank* sourceBank,
                                   QWidget* parent)
    : QDialog(parent), theme_(theme) {
  setWindowTitle(locText("smp2fm.title"));
  setWindowFlags(Qt::Dialog | Qt::FramelessWindowHint);
  setModal(true);
  setMinimumSize(620, 440);
  resize(660, 480);
  setStyleSheet(theme_.dialogStyleSheet());

  auto* root = new QVBoxLayout(this);
  root->setContentsMargins(16, 14, 16, 14);
  root->setSpacing(10);

  // Header
  auto* header = new QHBoxLayout();
  auto* title = new QLabel(locText("smp2fm.title"), this);
  title->setObjectName(QStringLiteral("dialogTitle"));
  header->addWidget(title);
  header->addStretch(1);
  header->addWidget(makeModalCloseButton(this));
  root->addLayout(header);

  // Status banner
  auto* banner = new QFrame(this);
  banner->setFrameShape(QFrame::StyledPanel);
  auto* bannerLayout = new QVBoxLayout(banner);
  bannerLayout->setContentsMargins(12, 10, 12, 10);
  bannerLayout->setSpacing(4);

  auto* bannerTitle = new QLabel(locText("smp2fm.banner"), banner);
  bannerTitle->setObjectName(QStringLiteral("panelHeader"));
  bannerLayout->addWidget(bannerTitle);

  auto* desc = new QLabel(locText("smp2fm.description"), banner);
  desc->setWordWrap(true);
  bannerLayout->addWidget(desc);
  root->addWidget(banner);

  // Planned pipeline checklist
  auto* plannedHeader = new QLabel(locText("smp2fm.planned.title"), this);
  plannedHeader->setObjectName(QStringLiteral("panelHeader"));
  root->addWidget(plannedHeader);

  auto* plannedBody = new QLabel(locText("smp2fm.planned.items"), this);
  plannedBody->setWordWrap(true);
  root->addWidget(plannedBody);

  // Read-only table of sampled instruments in current bank
  auto* table = new QTableWidget(this);
  table->setColumnCount(4);
  table->setHorizontalHeaderLabels({
      locText("smp2fm.col.index"),
      locText("smp2fm.col.name"),
      locText("smp2fm.col.frames"),
      locText("smp2fm.col.rate"),
  });
  table->setSelectionBehavior(QAbstractItemView::SelectRows);
  table->setEditTriggers(QAbstractItemView::NoEditTriggers);
  table->verticalHeader()->setVisible(false);
  table->horizontalHeader()->setSectionResizeMode(0, QHeaderView::ResizeToContents);
  table->horizontalHeader()->setSectionResizeMode(1, QHeaderView::Stretch);
  table->horizontalHeader()->setSectionResizeMode(2, QHeaderView::ResizeToContents);
  table->horizontalHeader()->setSectionResizeMode(3, QHeaderView::ResizeToContents);

  int rowCount = 0;
  if (sourceBank != nullptr) {
    const std::size_t n = sourceBank->articulations.size();
    for (std::size_t i = 0; i < n; ++i) {
      const bool isFm = i < sourceBank->genesisPatches.size() &&
                        sourceBank->genesisPatches[i].kind == akseq::config::GenesisVoiceKind::Fm &&
                        sourceBank->genesisPatches[i].hasFm;
      if (isFm) continue;
      const std::size_t frames = i < sourceBank->sourcePcm.size() ? sourceBank->sourcePcm[i].pcm.size() : 0u;
      const unsigned rate = (i < sourceBank->sourcePcm.size() && sourceBank->sourcePcm[i].sampleRate > 0u)
                                ? sourceBank->sourcePcm[i].sampleRate
                                : sourceBank->articulations[i].storedRateHz;
      const QString name = (i < sourceBank->articulationNames.size() && !sourceBank->articulationNames[i].empty())
                               ? QString::fromStdString(sourceBank->articulationNames[i])
                               : QStringLiteral("Sample %1").arg(i + 1u);
      table->insertRow(rowCount);
      auto* idxItem = new QTableWidgetItem(QString::number(i + 1u));
      idxItem->setTextAlignment(Qt::AlignCenter);
      table->setItem(rowCount, 0, idxItem);
      table->setItem(rowCount, 1, new QTableWidgetItem(name));
      table->setItem(rowCount, 2, new QTableWidgetItem(frames > 0u ? QString::number(frames) : QStringLiteral("--")));
      table->setItem(rowCount, 3, new QTableWidgetItem(rate > 0u ? QStringLiteral("%1 Hz").arg(rate) : QStringLiteral("--")));
      ++rowCount;
    }
  }
  root->addWidget(table, 1);

  if (rowCount == 0) {
    auto* emptyNote = new QLabel(locText("smp2fm.empty"), this);
    emptyNote->setWordWrap(true);
    root->addWidget(emptyNote);
  }

  // Footer
  auto* footer = new QHBoxLayout();
  footer->addStretch(1);
  auto* convertBtn = new QPushButton(locText("smp2fm.convertDisabled"), this);
  convertBtn->setEnabled(false);
  footer->addWidget(convertBtn);
  auto* closeBtn = new QPushButton(locText("smp2fm.close"), this);
  closeBtn->setDefault(true);
  connect(closeBtn, &QPushButton::clicked, this, &QDialog::accept);
  footer->addWidget(closeBtn);
  root->addLayout(footer);
}

void SampleToFmDialog::mousePressEvent(QMouseEvent* event) {
  if (event->button() == Qt::LeftButton && event->position().y() < 42.0) {
    dragging_ = true;
    dragOffset_ = event->globalPosition().toPoint() - frameGeometry().topLeft();
    event->accept();
    return;
  }
  QDialog::mousePressEvent(event);
}

void SampleToFmDialog::mouseMoveEvent(QMouseEvent* event) {
  if (dragging_) {
    move(event->globalPosition().toPoint() - dragOffset_);
    event->accept();
    return;
  }
  QDialog::mouseMoveEvent(event);
}

void SampleToFmDialog::mouseReleaseEvent(QMouseEvent* event) {
  dragging_ = false;
  QDialog::mouseReleaseEvent(event);
}

}  // namespace akseq::ui
