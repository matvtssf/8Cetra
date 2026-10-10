#include "reverb_dialog.h"

#include "akseq/chip/spu_reverb.h"
#include "akseq/codec/snes/akao_snes_v1.h"
#include "akseq/loc/loc.h"

#include <QDialogButtonBox>
#include <QFont>
#include <QHeaderView>
#include <QLabel>
#include <QPushButton>  // `QDialogButtonBox::button()` returns one, and setText needs the complete type
#include <QTableWidget>
#include <QTableWidgetItem>
#include <QVBoxLayout>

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

ReverbDialog::ReverbDialog(const Theme& theme, int currentType, bool derivedFromFf4Echo, double ff4EchoDelayMs,
                           QWidget* parent)
    : QDialog(parent), theme_(theme), currentType_(currentType) {
  setWindowTitle(text("reverb.title"));
  setModal(true);
  setMinimumWidth(560);
  // The shared dialog stylesheet, so this modal matches the Open and Tempo modals rather than coming out in
  // Qt's default light styling.
  setStyleSheet(theme.dialogStyleSheet());

  auto* column = new QVBoxLayout(this);

  // THE SCOPE, SAID OUT LOUD. Reached from the Songs tab because the preset is a song-header field; saying so
  // here is what stops the dialog reading as a setting for the selected track.
  auto* note = new QLabel(text("reverb.note.song"), this);
  note->setWordWrap(true);
  note->setObjectName(QStringLiteral("dialogNote"));
  column->addWidget(note);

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

  // THE ROWS COME FROM THE CONVERTER'S OWN TABLE. `psxReverbInfo()` is what `ff4EchoToPsx` matches against, so
  // a preset's numbers here are the numbers the derivation used - not a second copy that could drift.
  const std::span<const akseq::codec::snes::PsxReverbInfo> presets = akseq::codec::snes::psxReverbInfo();
  table_->setRowCount(static_cast<int>(presets.size()));
  int currentRow = -1;
  for (int row = 0; row < static_cast<int>(presets.size()); ++row) {
    const akseq::codec::snes::PsxReverbInfo& preset = presets[static_cast<std::size_t>(row)];
    types_.push_back(preset.type);

    const bool isCurrent = static_cast<int>(preset.type) == currentType_;
    if (isCurrent) currentRow = row;

    // The type number is shown because it is what the header stores and what the MML view prints as
    // `#reverb N` - a user who reads "Half Echo" here and "#reverb 6" there needs the two to connect.
    QString name = QStringLiteral("%1  %2").arg(preset.type).arg(QString::fromUtf8(preset.name));
    if (isCurrent) name += QStringLiteral("  ") + text("reverb.current");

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
  // FALL BACK TO THE FIRST ROW when the header names a preset this build cannot reach (0, or past the table):
  // every row is still a legal choice, and a dialog that opened with nothing selected would apply a type the
  // user never saw.
  table_->selectRow(currentRow >= 0 ? currentRow : 0);
  // THE TABLE IS AS TALL AS ITS ROWS, not as tall as the dialog. A QTableWidget's default policy expands it to
  // whatever space is left, and the Japanese dialog - which is the taller of the two once the provenance line
  // wraps - drew six rows and then a band of empty table, which reads as a seventh preset that failed to load.
  table_->setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
  {
    int rowsHeight = table_->horizontalHeader()->sizeHint().height() + 2 * table_->frameWidth();
    for (int row = 0; row < table_->rowCount(); ++row) rowsHeight += table_->rowHeight(row) + 1;
    table_->setFixedHeight(rowsHeight);
  }
  column->addWidget(table_);

  // THE PROVENANCE, for a preset nobody chose. An FF4 import's preset is the output of a nearest-extent match on
  // the S-DSP echo delay, and saying which delay - and what the match could not carry across - is the difference
  // between a setting and a guess.
  if (derivedFromFf4Echo) {
    auto* derived = new QLabel(
        text("reverb.note.derived", {{"delay", QString::number(ff4EchoDelayMs, 'f', 0).toStdString()}}), this);
    derived->setWordWrap(true);
    derived->setObjectName(QStringLiteral("dialogNote"));
    column->addWidget(derived);
  }

  auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, this);
  buttons->button(QDialogButtonBox::Ok)->setText(text("dialog.ok"));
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
  for (const akseq::codec::snes::PsxReverbInfo& preset : akseq::codec::snes::psxReverbInfo()) {
    if (static_cast<int>(preset.type) == chosen) name = preset.name;
  }
  return QStringLiteral("reverb preset %1 (type %2), was type %3, of %4 reachable")
      .arg(QString::fromUtf8(name))
      .arg(chosen)
      .arg(currentType_)
      .arg(types_.size());
}

}  // namespace akseq::ui
