#include "reverb_dialog.h"
#include "dialog_chrome.h"

#include "akseq/chip/spu_reverb.h"
#include "akseq/chip/spu2_reverb.h"
#include "akseq/codec/snes/akao_snes_v1.h"
#include "akseq/loc/loc.h"

#include <QDialogButtonBox>
#include <QFont>
#include <QHeaderView>
#include <QLabel>
#include <QMouseEvent>
#include <QPushButton>  // `QDialogButtonBox::button()` returns one, and setText needs the complete type
#include <QTableWidget>
#include <QTableWidgetItem>
#include <QVBoxLayout>
#include <QWindow>

#include <span>

namespace akseq::ui {

namespace {

QString text(const char* key) { return QString::fromStdString(akseq::loc::tr(key)); }

QString text(const char* key, std::initializer_list<akseq::loc::Substitution> values) {
  return QString::fromStdString(akseq::loc::tr(key, values));
}

// Milliseconds with one decimal. One decimal rather than none because the whole point of the first two columns
// is comparing presets that sit 10-20 ms apart (Half Echo 79.9 against Studio Small 90.3), and rounding those to
// "80" and "90" would hide the thing being compared.
QString ms(double value) { return QString::number(value, 'f', 1); }

// A whole-table cell that cannot be edited. `setFlags` on the ITEM, not just `NoEditTriggers` on the view:
// the view's trigger policy stops the interaction but leaves each item nominally editable, and a check that
// reads `item->flags()` would report a table the user cannot type into as though it were a spreadsheet.
QTableWidgetItem* cell(const QString& text, bool bold) {
  auto* item = new QTableWidgetItem(text);
  item->setFlags(Qt::ItemIsEnabled | Qt::ItemIsSelectable);
  if (bold) {
    QFont font;
    font.setBold(true);
    item->setFont(font);
  }
  return item;
}

}  // namespace

ReverbDialog::ReverbDialog(const Theme& theme, const QString& effectName, int currentType,
                           bool derivedFromFf4Echo, double ff4EchoDelayMs,
                           const QString& sourceDriverId, QWidget* parent)
    : QDialog(parent), theme_(theme), currentType_(currentType) {
  setWindowTitle(text("reverb.title", {{"effect", effectName.toStdString()}}));
  setWindowFlags(Qt::Dialog | Qt::FramelessWindowHint);
  setModal(true);
  setMinimumWidth(620);
  setStyleSheet(theme.dialogStyleSheet());

  auto* column = new QVBoxLayout(this);
  column->setContentsMargins(18, 18, 18, 18);
  column->setSpacing(12);

  // Modern Hero Header Strip
  auto* headerFrame = new QFrame(this);
  headerFrame->setObjectName(QStringLiteral("dialogHeaderStrip"));
  auto* headerLayout = new QVBoxLayout(headerFrame);
  headerLayout->setContentsMargins(14, 12, 14, 12);
  headerLayout->setSpacing(4);

  auto* titleRow = new QHBoxLayout();
  titleRow->setContentsMargins(0, 0, 0, 0);

  auto* title =
      new QLabel(text("reverb.title", {{"effect", effectName.toStdString()}}), headerFrame);
  title->setObjectName(QStringLiteral("openCardTitle"));
  titleRow->addWidget(title);
  titleRow->addStretch(1);

  auto* closeBtn = makeModalCloseButton(this);
  titleRow->addWidget(closeBtn);

  headerLayout->addLayout(titleRow);

  auto* note = new QLabel(text("reverb.note.song"), headerFrame);
  note->setWordWrap(true);
  note->setObjectName(QStringLiteral("openCardDesc"));
  headerLayout->addWidget(note);

  column->addWidget(headerFrame);

  table_ = new QTableWidget(this);
  table_->setObjectName(QStringLiteral("reverbTable"));
  table_->setColumnCount(4);
  table_->setHorizontalHeaderLabels({text("reverb.col.preset"), text("reverb.col.tap"),
                                     text("reverb.col.extent"), text("reverb.col.aram")});
  table_->verticalHeader()->setVisible(false);
  table_->setSelectionBehavior(QAbstractItemView::SelectRows);
  table_->setSelectionMode(QAbstractItemView::SingleSelection);
  table_->setEditTriggers(QAbstractItemView::NoEditTriggers);
  table_->setShowGrid(false);
  table_->setAlternatingRowColors(false);
  table_->horizontalHeader()->setSectionResizeMode(0, QHeaderView::Stretch);
  table_->horizontalHeader()->setStretchLastSection(false);
  for (int c = 1; c < 4; ++c) {
    table_->horizontalHeader()->setSectionResizeMode(c, QHeaderView::ResizeToContents);
  }
  table_->horizontalHeader()->setFixedHeight(30);
  table_->verticalHeader()->setDefaultSectionSize(30);

  // THE ROWS COME FROM THE CONVERTER'S OWN TABLE.
  const std::span<const akseq::chip::PsxReverbPreset> presets = akseq::chip::psxPresets();
  table_->setRowCount(static_cast<int>(presets.size()));
  int currentRow = -1;
  for (int row = 0; row < static_cast<int>(presets.size()); ++row) {
    const akseq::chip::PsxReverbPreset& preset = presets[static_cast<std::size_t>(row)];
    types_.push_back(preset.type);

    const bool isCurrent = static_cast<int>(preset.type) == currentType_;
    if (isCurrent) currentRow = row;

    QString name = QStringLiteral("%1: %2").arg(preset.type).arg(QString::fromUtf8(preset.name));
    if (isCurrent) name += QStringLiteral("  [") + text("reverb.current") + QStringLiteral("]");

    const auto* hardware = akseq::chip::spu::reverbPresetForType(preset.type);
    const std::size_t bufferBytes =
        hardware != nullptr ? akseq::chip::spu::reverbBufferBytes(*hardware) : 0u;
    const QString buffer = QStringLiteral("%1 %2")
                               .arg(QString::number(static_cast<double>(bufferBytes) / 1024.0, 'f', 1))
                               .arg(text("song.aram.unit"));

    table_->setItem(row, 0, cell(name, isCurrent));
    table_->setItem(row, 1, cell(QStringLiteral("%1 %2").arg(ms(preset.shortestPathMs), text("reverb.unit.ms")),
                                 isCurrent));
    table_->setItem(row, 2, cell(QStringLiteral("%1 %2").arg(ms(preset.longestPathMs), text("reverb.unit.ms")),
                                 isCurrent));
    table_->setItem(row, 3, cell(buffer, isCurrent));
  }
  table_->selectRow(currentRow >= 0 ? currentRow : 0);
  table_->setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
  {
    int rowsHeight = table_->horizontalHeader()->height() + 2 * table_->frameWidth();
    for (int row = 0; row < table_->rowCount(); ++row) rowsHeight += table_->rowHeight(row);
    table_->setFixedHeight(rowsHeight + 6);
  }
  column->addWidget(table_);

  if (derivedFromFf4Echo) {
    auto* derived = new QLabel(
        text("reverb.note.derived", {{"delay", QString::number(ff4EchoDelayMs, 'f', 0).toStdString()}}), this);
    derived->setWordWrap(true);
    derived->setObjectName(QStringLiteral("dialogNote"));
    column->addWidget(derived);
  }

  // THE FFX DRIVER'S OWN REVERB, SHOWN NEXT TO THE PS1 PRESETS (the user, 2026-10-22: "if there's
  // templates or presets used that the music driver lists, it will need to show those with the
  // reverb settings too"). The real hardware is two independent SPU2 reverb units (one per 24-voice
  // core) writing into the 2 MB sample RAM — and as of item 5 this build PLAYS that unit
  // (chip/spu2_reverb.h, PCSX2's algorithm), so the dialog shows the driver's own measured
  // parameters: the area window and coefficients extracted from the oracle trace, next to the
  // PS1 preset table whose "Studio Large" row is the same coefficient set.
  if (sourceDriverId == QLatin1String("ffx")) {
    auto* ffxNote = new QLabel(text("reverb.note.ffx"), this);
    ffxNote->setWordWrap(true);
    ffxNote->setObjectName(QStringLiteral("dialogNote"));
    column->addWidget(ffxNote);

    // THE MEASURED PARAMETERS, straight from the configs the Player runs — never retyped. ONE PER CORE:
    // the FFX driver writes TWO independent windows (core 0 and core 1), and the Player now runs both
    // units, each fed its own core's voice sends (the P3 per-core split), so the dialog lists both. It
    // used to print core 0 alone, which read as if the second core's room existed only on paper.
    // THE SONG'S ROOM (measured per music id; the import stores it in `reverbType`, which this
    // dialog's `currentType_` is). Generated from the same field the Player reads, so the dialog and
    // the audio cannot describe different rooms: 102 In Zanarkand shows the longer Hall window
    // (0xFA910 / 0x56F0 halfwords) instead of the 109 Battle startup default it used to print.
    const int roomType =
        (currentType_ >= 1 && currentType_ < 7) ? currentType_ : 3;
    for (std::size_t core = 0; core < akseq::chip::spu::kSpu2ReverbCores; ++core) {
      const akseq::chip::spu::Spu2ReverbConfig rc =
          akseq::chip::spu::spu2ReverbConfigForPreset(roomType, static_cast<int>(core));
      const quint32 span = akseq::chip::spu::spu2ReverbSpan(rc);
      QString params;
      params += QStringLiteral("%1\n").arg(QString::fromUtf8(rc.name));
      params += QStringLiteral("ESA 0x%1  EEA 0x%2  window %3 halfwords (%4 KiB)\n")
                    .arg(rc.esa, 8, 16, QLatin1Char('0'))
                    .arg(rc.eea, 8, 16, QLatin1Char('0'))
                    .arg(span)
                    .arg(span * 2.0 / 1024.0, 0, 'f', 1);
      params += QStringLiteral("IIR 0x%1  COMB 0x%2 0x%3 0x%4 0x%5  WALL 0x%6  APF 0x%7 0x%8\n")
                    .arg(rc.iirVol & 0xFFFF, 4, 16, QLatin1Char('0'))
                    .arg(rc.comb1Vol & 0xFFFF, 4, 16, QLatin1Char('0'))
                    .arg(rc.comb2Vol & 0xFFFF, 4, 16, QLatin1Char('0'))
                    .arg(rc.comb3Vol & 0xFFFF, 4, 16, QLatin1Char('0'))
                    .arg(rc.comb4Vol & 0xFFFF, 4, 16, QLatin1Char('0'))
                    .arg(rc.wallVol & 0xFFFF, 4, 16, QLatin1Char('0'))
                    .arg(rc.apf1Vol & 0xFFFF, 4, 16, QLatin1Char('0'))
                    .arg(rc.apf2Vol & 0xFFFF, 4, 16, QLatin1Char('0'));
      params += QStringLiteral("IN_COEF 0x%1 0x%2  EVOLL/R 0x%3 / 0x%4  APF sizes %5 / %6")
                    .arg(rc.inCoefL & 0xFFFF, 4, 16, QLatin1Char('0'))
                    .arg(rc.inCoefR & 0xFFFF, 4, 16, QLatin1Char('0'))
                    .arg(rc.evoll & 0xFFFF, 4, 16, QLatin1Char('0'))
                    .arg(rc.evolr & 0xFFFF, 4, 16, QLatin1Char('0'))
                    .arg(rc.apf1Size)
                    .arg(rc.apf2Size);
      auto* paramLabel = new QLabel(params, this);
      paramLabel->setWordWrap(true);
      paramLabel->setObjectName(QStringLiteral("dialogNote"));
      QFont mono = paramLabel->font();
      mono.setFamily(QStringLiteral("Consolas"));
      mono.setStyleHint(QFont::Monospace);
      paramLabel->setFont(mono);
      column->addWidget(paramLabel);
    }
  }

  auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, this);
  auto* okBtn = buttons->button(QDialogButtonBox::Ok);
  okBtn->setText(text("dialog.ok"));
  okBtn->setObjectName(QStringLiteral("primaryButton"));
  okBtn->setDefault(true);
  buttons->button(QDialogButtonBox::Cancel)->setText(text("dialog.cancel"));
  connect(buttons, &QDialogButtonBox::accepted, this, &QDialog::accept);
  connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
  column->addWidget(buttons);
}

void ReverbDialog::selectRowForCheck(int row) {
  if (table_ == nullptr) return;
  if (row < 0 || row >= table_->rowCount()) return;
  table_->selectRow(row);
}

void ReverbDialog::mousePressEvent(QMouseEvent* event) {
  if (event->button() == Qt::LeftButton && event->position().y() < 36 && windowHandle() != nullptr) {
    windowHandle()->startSystemMove();
    event->accept();
    return;
  }
  QDialog::mousePressEvent(event);
}

int ReverbDialog::chosenType() const {
  const int row = table_ != nullptr ? table_->currentRow() : -1;
  if (row >= 0 && row < static_cast<int>(types_.size())) {
    return static_cast<int>(types_[static_cast<std::size_t>(row)]);
  }
  return currentType_;
}

QString ReverbDialog::summary() const {
  const int chosen = chosenType();
  const char* name = "?";
  for (const akseq::chip::PsxReverbPreset& preset : akseq::chip::psxPresets()) {
    if (static_cast<int>(preset.type) == chosen) name = preset.name;
  }
  // The word the user sees is "Echo" now (2026-10-18: "All UI elements that mention 'Reverb' should
  // turn into 'Echo'"); the type number is still the header's `reverbType` field.
  return QStringLiteral("echo preset %1 (type %2), was type %3, of %4 reachable")
      .arg(QString::fromUtf8(name))
      .arg(chosen)
      .arg(currentType_)
      .arg(types_.size());
}

}  // namespace akseq::ui
