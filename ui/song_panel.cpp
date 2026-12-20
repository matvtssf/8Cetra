#include <QSettings>
#include "song_panel.h"

#include "akseq/config/driver.h"
#include "akseq/chip/spu2_reverb.h"  // the measured FFX SPU2 room the DSP card names for an ffx song
#include "akseq/driver/driver.h"  // driverSupportsReverb: the reverb-hardware law by output driver
#include "akseq/driver/driver_repository.h"  // driverIsReadOnly: the read-only output-driver state
#include "akseq/codec/snes/akao_snes_v1.h"
#include "akseq/loc/loc.h"
#include "aram_pane.h"
#include "dialog_chrome.h"

#include <QApplication>
#include <QClipboard>
#include <QComboBox>
#include <QDialog>
#include <QFont>
#include <QFrame>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QPushButton>
#include <QScrollArea>
#include <QSizePolicy>
#include <QStringList>
#include <QVBoxLayout>
#include <QWindow>

// The QFontMetrics / QKeyEvent / QMouseEvent / QScreen / <functional> / <utility> / <vector> includes that
// used to sit here were for the driver dropdown and its pop-up menu, both of which are gone: the choice is
// a modal the shell owns now, and the row is a label and a button.
#include <algorithm>
#include <array>
#include <string>
#include <string_view>

namespace akseq::ui {

namespace {

QColor positive(const Theme& theme) { return theme.effectVibrato; }
QColor caution(const Theme& theme) { return theme.effectVelocity; }

constexpr int kMeterHeight = 16;

QString formatTime(double seconds) {
  const long long total = static_cast<long long>(seconds <= 0.0 ? 0.0 : seconds + 0.5);
  return QStringLiteral("%1:%2").arg(total / 60).arg(total % 60, 2, 10, QLatin1Char('0'));
}

QString kib(long long bytes) {
  if (bytes < 0) bytes = 0;
  return QString::number((bytes + 512) / 1024);
}

QString formatMbt(int tick, int tpb, int num) {
  tick = std::max(0, tick);
  tpb = std::max(1, tpb);
  num = std::max(1, num);
  const int perBar = tpb * num;
  const int bar = (tick / perBar) + 1;
  const int beat = ((tick % perBar) / tpb) + 1;
  const int within = tick % tpb;
  return QStringLiteral("%1:%2:%3")
      .arg(bar, 3, 10, QLatin1Char('0'))
      .arg(beat, 2, 10, QLatin1Char('0'))
      .arg(within, 3, 10, QLatin1Char('0'));
}

// THE IMPORT NOTE'S ONE VISIBLE LINE (the user, 2026-10-21: "what's with that novel in the notes
// section? :)"). `SongFacts::importNote` is the driver's FULL report -- for an NDS import that is ~20
// technical lines (bank budget, loop grid, encoder SNR, every effect tally) -- and showing all of it in
// the pane turned the row into a wall of text. The row's contract is one sentence: what this file does
// not contain. So the pane shows the first line that SAYS SOMETHING MUSICAL (warnings and loss claims
// first: the FF6 TRUNCATED sentences can sit anywhere in a decoder's list) and keeps the full report in
// the label's tooltip, where it stays available without occupying the page.
//
// THE SENTENCE ITSELF IS THE CATALOG'S NOW (docs/21 Part III). Before this round the classified line was
// printed verbatim -- English decoder prose such as "decoder: song data region: $1B00..$49DE ... a track
// is truncated if ..." -- inside an otherwise Japanese pane. The decoder's report is DIAGNOSTIC detail
// (docs/07 §7.4/§7.9 keeps error/diagnostic text stable and untranslated so tests and bug reports can
// match it), so the row shows a localized CLASSIFICATION and the full English report stays on the
// tooltip. A user reading Japanese learns what matters -- the music is incomplete, or approximated, or
// was converted -- and can still get the exact decoder sentence from the tooltip.
const char* classifyImportNote(const QString& full) {
  static const char* const kTruncation[] = {"TRUNCATED", "WARNING", "not in the sequence",
                                            "does not contain", "cannot be played", nullptr};
  static const char* const kApproximation[] = {"no reverb", "dry", "cannot be represented",
                                               "approximated", "not carried", nullptr};
  static const char* const kTally[] = {"dropped", "NOT followed", "will not", "reported", nullptr};
  for (const char* keyword : kTruncation) {
    if (full.contains(QLatin1String(keyword), Qt::CaseInsensitive)) {
      return "song.importNote.class.truncated";
    }
  }
  for (const char* keyword : kApproximation) {
    if (full.contains(QLatin1String(keyword), Qt::CaseInsensitive)) {
      return "song.importNote.class.approximated";
    }
  }
  for (const char* keyword : kTally) {
    if (full.contains(QLatin1String(keyword), Qt::CaseInsensitive)) {
      return "song.importNote.class.tally";
    }
  }
  return "song.importNote.class.generic";
}

QStringList splitImportNoteLines(const QString& raw) {
  QStringList lines;
  for (const QString& line : raw.split(QLatin1Char('\n'))) {
    const QString trimmed = line.trimmed();
    if (!trimmed.isEmpty()) lines.push_back(trimmed);
  }
  return lines;
}

class ImportNotesDialog final : public QDialog {
 public:
  ImportNotesDialog(const Theme& theme, const QString& summary, const QStringList& notes,
                    const QString& fullText, QWidget* parent = nullptr)
      : QDialog(parent) {
    const QString title = QString::fromStdString(
        akseq::loc::tr("song.importNote.dialog.title", {{"count", std::to_string(notes.size())}}));
    setWindowTitle(title);
    setWindowFlags(Qt::Dialog | Qt::FramelessWindowHint);
    setMinimumSize(620, 420);
    resize(720, 520);

    auto* column = new QVBoxLayout(this);
    column->setContentsMargins(18, 16, 18, 18);
    column->setSpacing(12);

    auto* topRow = new QHBoxLayout();
    topRow->setContentsMargins(0, 0, 0, 0);
    auto* dialogTitle = new QLabel(title, this);
    dialogTitle->setObjectName(QStringLiteral("dialogHeaderTitle"));
    topRow->addWidget(dialogTitle);
    topRow->addStretch(1);
    topRow->addWidget(makeModalCloseButton(this));
    column->addLayout(topRow);

    if (!summary.isEmpty()) {
      auto* summaryLabel = new QLabel(summary, this);
      summaryLabel->setObjectName(QStringLiteral("dialogNote"));
      summaryLabel->setWordWrap(true);
      summaryLabel->setStyleSheet(QStringLiteral("color: %1;").arg(caution(theme).name()));
      column->addWidget(summaryLabel);
    }

    auto* scroll = new QScrollArea(this);
    scroll->setWidgetResizable(true);
    scroll->setFrameShape(QFrame::NoFrame);
    auto* listHost = new QWidget(scroll);
    auto* listLayout = new QVBoxLayout(listHost);
    listLayout->setContentsMargins(0, 0, 4, 0);
    listLayout->setSpacing(8);

    const QString indexStyle = QStringLiteral("color: %1; font-family: monospace; font-weight: bold;")
                                   .arg(theme.textDim.name());
    for (int i = 0; i < notes.size(); ++i) {
      auto* card = new QFrame(listHost);
      card->setObjectName(QStringLiteral("dialogCard"));
      auto* cardLayout = new QHBoxLayout(card);
      cardLayout->setContentsMargins(12, 8, 12, 8);
      cardLayout->setSpacing(10);

      auto* indexLabel = new QLabel(QStringLiteral("#%1").arg(i + 1), card);
      indexLabel->setStyleSheet(indexStyle);
      indexLabel->setAlignment(Qt::AlignTop | Qt::AlignLeft);
      cardLayout->addWidget(indexLabel, 0, Qt::AlignTop);

      auto* noteLabel = new QLabel(notes.at(i), card);
      noteLabel->setWordWrap(true);
      noteLabel->setTextInteractionFlags(Qt::TextSelectableByMouse);
      cardLayout->addWidget(noteLabel, 1);

      listLayout->addWidget(card);
    }
    listLayout->addStretch(1);
    scroll->setWidget(listHost);
    column->addWidget(scroll, 1);

    auto* footer = new QHBoxLayout();
    footer->setContentsMargins(0, 0, 0, 0);
    footer->setSpacing(10);
    auto* copyButton =
        new QPushButton(QString::fromStdString(akseq::loc::tr("song.importNote.dialog.copy")), this);
    copyButton->setCursor(Qt::PointingHandCursor);
    connect(copyButton, &QPushButton::clicked, this, [fullText]() {
      if (QClipboard* clipboard = QApplication::clipboard()) {
        clipboard->setText(fullText);
      }
    });
    footer->addWidget(copyButton);
    footer->addStretch(1);

    auto* closeButton =
        new QPushButton(QString::fromStdString(akseq::loc::tr("dialog.close")), this);
    closeButton->setDefault(true);
    closeButton->setCursor(Qt::PointingHandCursor);
    connect(closeButton, &QPushButton::clicked, this, &QDialog::accept);
    footer->addWidget(closeButton);
    column->addLayout(footer);

    setStyleSheet(theme.dialogStyleSheet());
  }

 protected:
  void mousePressEvent(QMouseEvent* event) override {
    if (event->button() == Qt::LeftButton && event->position().y() < 36 && windowHandle() != nullptr) {
      windowHandle()->startSystemMove();
      event->accept();
      return;
    }
    QDialog::mousePressEvent(event);
  }
};

void markLabel(QLabel* label, std::string_view key) {
  label->setProperty("locKey", QString::fromLatin1(key.data(), static_cast<int>(key.size())));
}

// Helper to construct a modern card frame with a distinct header strip. The title is resolved through
// the catalog from `titleKey`; pass an EMPTY key for a card whose title is not a catalog value (the
// memory card names the budget's chip, the effect card names the running hardware) and fill it later.
QFrame* createCardFrame(QWidget* parent, std::string_view titleKey,
                        QWidget** headerRightWidget = nullptr, QLabel** titleOut = nullptr) {
  auto* card = new QFrame(parent);
  card->setObjectName(QStringLiteral("songCard"));

  auto* cardLayout = new QVBoxLayout(card);
  cardLayout->setContentsMargins(0, 0, 0, 0);
  cardLayout->setSpacing(0);

  auto* header = new QFrame(card);
  header->setObjectName(QStringLiteral("songCardHeader"));
  auto* headerLayout = new QHBoxLayout(header);
  headerLayout->setContentsMargins(16, 10, 16, 10);
  headerLayout->setSpacing(8);

  auto* title = new QLabel(header);
  title->setObjectName(QStringLiteral("songCardTitle"));
  if (!titleKey.empty()) {
    title->setText(QString::fromStdString(akseq::loc::tr(titleKey)));
    markLabel(title, titleKey);
  }
  if (titleOut != nullptr) *titleOut = title;
  headerLayout->addWidget(title);
  headerLayout->addStretch(1);

  if (headerRightWidget != nullptr && *headerRightWidget != nullptr) {
    headerLayout->addWidget(*headerRightWidget);
  }

  cardLayout->addWidget(header);
  return card;
}

// Helper to construct a key-value row within a card. BOTH labels are resolved through the catalog and
// remember their keys, so `retranslate()` re-words them on a live language switch -- the round that
// translated this pane found five rows whose captions were English literals in a Japanese window.
//
// RETURNS THE ROW, so a caller can hide it. An empty value would still take a row's height and read as a
// blank field, which is worse than no row: the import-note row below is hidden whenever there is nothing
// to say, and that needs the row widget rather than only the value label.
//
// An EMPTY `labelKey` leaves the caption for the caller (the two effect rows are worded from the
// running hardware's own name, not a catalog value); `hintKey` may be empty for a row with no hint.
QWidget* addCardDetailRow(QVBoxLayout* layout, std::string_view labelKey, QWidget* valueWidget,
                          std::string_view hintKey = {}, QLabel** labelOut = nullptr,
                          bool topAlign = false) {
  auto* row = new QWidget();
  auto* rowLayout = new QHBoxLayout(row);
  rowLayout->setContentsMargins(0, 7, 0, 7);
  rowLayout->setSpacing(12);

  auto* labelCol = new QVBoxLayout();
  labelCol->setContentsMargins(0, 0, 0, 0);
  labelCol->setSpacing(2);
  if (topAlign) labelCol->setAlignment(Qt::AlignTop);

  auto* label = new QLabel(row);
  label->setObjectName(QStringLiteral("songRowLabel"));
  if (topAlign) label->setAlignment(Qt::AlignTop | Qt::AlignLeft);
  if (!labelKey.empty()) {
    label->setText(QString::fromStdString(akseq::loc::tr(labelKey)));
    markLabel(label, labelKey);
  }
  if (labelOut != nullptr) *labelOut = label;
  labelCol->addWidget(label);

  if (!hintKey.empty()) {
    auto* hint = new QLabel(QString::fromStdString(akseq::loc::tr(hintKey)), row);
    hint->setObjectName(QStringLiteral("songRowHint"));
    markLabel(hint, hintKey);
    labelCol->addWidget(hint);
  }

  rowLayout->addLayout(labelCol, 1);
  rowLayout->addWidget(valueWidget, 0, Qt::AlignRight | (topAlign ? Qt::AlignTop : Qt::AlignVCenter));

  layout->addWidget(row);
  return row;
}

}  // namespace

// ===============================================================================================
// AramMeter — High-definition modern progress bar for SPU memory utilization.
// ===============================================================================================
class SongPanel::AramMeter : public QWidget {
 public:
  explicit AramMeter(const Theme& theme, QWidget* parent = nullptr) : QWidget(parent), theme_(theme) {
    setFixedHeight(kMeterHeight);
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
  }

  void setTheme(const Theme& theme) {
    theme_ = theme;
    update();
  }

  void setReading(const QString& text, long long usedBytes, long long totalBytes) {
    text_ = text;
    usedBytes_ = usedBytes;
    totalBytes_ = totalBytes;
    update();
  }

 protected:
  void paintEvent(QPaintEvent*) override {
    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing, true);
    const QRectF box = rect();
    const qreal radius = 2.0;

    // Track background
    QPainterPath trackPath;
    trackPath.addRoundedRect(box.adjusted(0.5, 0.5, -0.5, -0.5), radius, radius);
    painter.fillPath(trackPath, theme_.paneBg);

    const bool over = totalBytes_ > 0 && usedBytes_ > totalBytes_;
    const long long capacity = totalBytes_ > 0 ? totalBytes_ : 1;
    double fraction = static_cast<double>(usedBytes_) / static_cast<double>(capacity);
    fraction = std::clamp(fraction, 0.0, 1.0);
    if (fraction > 0.0) {
      QRectF fillBox = box.adjusted(1.0, 1.0, -1.0, -1.0);
      fillBox.setWidth(fraction * (box.width() - 2.0));
      QPainterPath fillPath;
      fillPath.addRoundedRect(fillBox, radius - 1.0, radius - 1.0);
      // `danger` is the Theme's hardware-limit red (the VU strip's 9-24 and the ARAM readout use it too), not
      // the mixing `warning`: an over-budget export target and an audio-device warning are different facts.
      painter.fillPath(fillPath, over ? theme_.danger : positive(theme_));
    }

    // Border
    painter.setPen(theme_.border);
    painter.drawPath(trackPath);
  }

 private:
  Theme theme_;
  QString text_;
  long long usedBytes_ = 0;
  long long totalBytes_ = 0;
};

// ===============================================================================================
// SongPanel implementation
// ===============================================================================================

SongPanel::SongPanel(const Theme& theme, QWidget* parent) : QWidget(parent), theme_(theme) {
  setFont(theme_.uiFont());
  build();
  applyStyle();
  refresh();
}

void SongPanel::setTheme(const Theme& theme) {
  theme_ = theme;
  setFont(theme_.uiFont());
  applyStyle();
  if (meter_ != nullptr) meter_->setTheme(theme_);
  refresh();
}

void SongPanel::build() {
  auto* rootLayout = new QVBoxLayout(this);
  rootLayout->setContentsMargins(0, 0, 0, 0);
  rootLayout->setSpacing(0);

  scrollArea_ = new QScrollArea(this);
  scrollArea_->setObjectName(QStringLiteral("songScrollArea"));
  scrollArea_->setWidgetResizable(true);
  scrollArea_->setFrameShape(QFrame::NoFrame);
  rootLayout->addWidget(scrollArea_);

  auto* outerContainer = new QWidget(scrollArea_);
  outerContainer->setObjectName(QStringLiteral("songOuterContainer"));
  auto* outerLayout = new QHBoxLayout(outerContainer);
  outerLayout->setContentsMargins(metrics::kPad, metrics::kPad, metrics::kPad, metrics::kPad);
  outerLayout->setSpacing(0);

  contentWidget_ = new QWidget(outerContainer);
  contentWidget_->setObjectName(QStringLiteral("songContentWidget"));
  contentWidget_->setMaximumWidth(1280);
  contentWidget_->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
  outerLayout->addWidget(contentWidget_, 1, Qt::AlignHCenter | Qt::AlignTop);

  scrollArea_->setWidget(outerContainer);

  auto* mainCol = new QVBoxLayout(contentWidget_);
  mainCol->setContentsMargins(16, 12, 16, 24);
  mainCol->setSpacing(16);

  // =============================================================================================
  // 1. HERO HEADER CARD: Song Identity & Normalized Folder Path
  // =============================================================================================
  heroCard_ = new QFrame(contentWidget_);
  heroCard_->setObjectName(QStringLiteral("songHeroCard"));
  auto* heroLayout = new QHBoxLayout(heroCard_);
  heroLayout->setContentsMargins(22, 18, 22, 18);
  heroLayout->setSpacing(18);

  // Title & Folder Path
  auto* titleGroup = new QVBoxLayout();
  titleGroup->setContentsMargins(0, 0, 0, 0);
  titleGroup->setSpacing(4);

  heroTitle_ = new QLabel(heroCard_);
  heroTitle_->setObjectName(QStringLiteral("songHeroTitle"));
  heroTitle_->setTextInteractionFlags(Qt::TextSelectableByMouse);
  titleGroup->addWidget(heroTitle_);

  heroFileName_ = new QLabel(heroCard_);
  heroFileName_->setObjectName(QStringLiteral("songHeroFileName"));
  heroFileName_->setTextInteractionFlags(Qt::TextSelectableByMouse);
  heroFileName_->setVisible(false);
  titleGroup->addWidget(heroFileName_);

  heroLayout->addLayout(titleGroup, 1);
  mainCol->addWidget(heroCard_);

  // =============================================================================================
  // 2. KPI METRIC TILES: 4 high-impact metric cards
  // =============================================================================================
  auto* kpiRow = new QHBoxLayout();
  kpiRow->setContentsMargins(0, 0, 0, 0);
  kpiRow->setSpacing(14);

  auto makeKpiTile = [this, kpiRow](std::string_view captionKey, QLabel** valOut) -> QFrame* {
    auto* tile = new QFrame(contentWidget_);
    tile->setObjectName(QStringLiteral("songKpiCard"));
    auto* tileLayout = new QVBoxLayout(tile);
    tileLayout->setContentsMargins(16, 14, 16, 14);
    tileLayout->setSpacing(4);

    auto* caption = new QLabel(QString::fromStdString(akseq::loc::tr(captionKey)), tile);
    caption->setObjectName(QStringLiteral("songKpiCaption"));
    markLabel(caption, captionKey);
    tileLayout->addWidget(caption);

    auto* val = new QLabel(tile);
    val->setObjectName(QStringLiteral("songKpiValue"));
    val->setTextInteractionFlags(Qt::TextSelectableByMouse);
    tileLayout->addWidget(val);
    *valOut = val;

    kpiRow->addWidget(tile, 1);
    return tile;
  };

  makeKpiTile("song.section.timing", &kpiLengthValue_);
  makeKpiTile("song.kpi.tempo", &kpiTempoValue_);
  makeKpiTile("driver.score.tracks", &kpiTracksValue_);
  makeKpiTile("song.kpi.notes", &kpiNotesValue_);

  mainCol->addLayout(kpiRow);

  // =============================================================================================
  // 3. TWO-COLUMN DASHBOARD GRID
  // =============================================================================================
  auto* gridRow = new QHBoxLayout();
  gridRow->setContentsMargins(0, 0, 0, 0);
  gridRow->setSpacing(16);

  auto* leftCol = new QVBoxLayout();
  leftCol->setContentsMargins(0, 0, 0, 0);
  leftCol->setSpacing(16);

  auto* rightCol = new QVBoxLayout();
  rightCol->setContentsMargins(0, 0, 0, 0);
  rightCol->setSpacing(16);

  gridRow->addLayout(leftCol, 6);
  gridRow->addLayout(rightCol, 5);
  mainCol->addLayout(gridRow);

  // ---------------------------------------------------------------------------------------------
  // Card A: SPU Sample Memory (ARAM) (Left Column)
  //
  // WHOSE MEMORY THIS IS, in the user's words: *"the amount of RAM used for the samples used in that song only.
  // That being said samples may swap in and out at any time based on what the musician uses from the master
  // sound library, the usage should be re-evaluated if that's the case"*, and *"the total RAM should be what the
  // current driver's hardware supports, which is FF7, which is PSX, which is 512K"*. So the card shows the
  // LOADED SONG's working set — its own samples, resolved live through the driver's program map — against the
  // CURRENT OUTPUT driver's maximum, with the imported library's total named beside it rather than shown as the
  // number itself. The card reads the same `MainWindow::aramFigures()` the ribbon's pane reads, so the two
  // surfaces cannot disagree.
  // ---------------------------------------------------------------------------------------------
  // NO TITLE KEY: the title names the budget's CHIP (filled by `refresh`), so a keyed caption would be
  // re-resolved to the generic word on a language switch and lose the machine's name.
  aramCard_ = createCardFrame(contentWidget_, std::string_view(), nullptr, &aramCardTitle_);
  // The heading's own hint: the fit state is conveyed by the meter color.
  aramCard_->setToolTip(QString::fromStdString(akseq::loc::tr("song.card.memory.hint")));

  auto* aramBody = new QWidget(aramCard_);
  auto* aramBodyLayout = new QVBoxLayout(aramBody);
  aramBodyLayout->setContentsMargins(18, 16, 18, 16);
  aramBodyLayout->setSpacing(12);

  // Budget Header Row
  auto* budgetRow = new QHBoxLayout();
  budgetRow->setContentsMargins(0, 0, 0, 0);

  auto* budgetLabel =
      new QLabel(QString::fromStdString(akseq::loc::tr("song.row.allocBudget")), aramBody);
  budgetLabel->setObjectName(QStringLiteral("songRowLabel"));
  markLabel(budgetLabel, "song.row.allocBudget");
  budgetRow->addWidget(budgetLabel);
  budgetRow->addStretch(1);

  aramBudgetVal_ = new QLabel(aramBody);
  aramBudgetVal_->setObjectName(QStringLiteral("songMonoHighlight"));
  aramBudgetVal_->setTextInteractionFlags(Qt::TextSelectableByMouse);
  budgetRow->addWidget(aramBudgetVal_);
  aramBodyLayout->addLayout(budgetRow);

  // High-definition progress meter
  meter_ = new AramMeter(theme_, aramBody);
  aramBodyLayout->addWidget(meter_);

  // Breakdown grid (4 sub-stats)
  auto* breakdownFrame = new QFrame(aramBody);
  breakdownFrame->setObjectName(QStringLiteral("songBreakdownFrame"));
  auto* breakdownLayout = new QHBoxLayout(breakdownFrame);
  breakdownLayout->setContentsMargins(12, 10, 12, 10);
  breakdownLayout->setSpacing(8);

  auto addBreakdownCell = [](QHBoxLayout* row, std::string_view titleKey, std::string_view hintKey,
                             QLabel** valOut) {
    auto* cell = new QVBoxLayout();
    cell->setContentsMargins(0, 0, 0, 0);
    cell->setSpacing(2);

    const QString hint = QString::fromStdString(akseq::loc::tr(hintKey));
    auto* k = new QLabel(QString::fromStdString(akseq::loc::tr(titleKey)));
    k->setObjectName(QStringLiteral("songBreakdownKey"));
    markLabel(k, titleKey);
    if (!hint.isEmpty()) k->setToolTip(hint);
    cell->addWidget(k);

    auto* v = new QLabel(QStringLiteral("0 KiB"));
    v->setObjectName(QStringLiteral("songBreakdownVal"));
    v->setTextInteractionFlags(Qt::TextSelectableByMouse);
    // THE HINT GOES ON BOTH, because the value is what the pointer lands on and the label is what the eye
    // reaches for. The four hints say which parts are measured and which is an estimate, which is the one thing
    // a four-cell breakdown cannot show by itself.
    if (!hint.isEmpty()) v->setToolTip(hint);
    cell->addWidget(v);
    *valOut = v;

    row->addLayout(cell, 1);
  };

  addBreakdownCell(breakdownLayout, "song.breakdown.samples", "song.breakdown.samples.hint",
                   &aramBankVal_);
  addBreakdownCell(breakdownLayout, "song.breakdown.opcodes", "song.breakdown.opcodes.hint",
                   &aramOpcodesVal_);
  addBreakdownCell(breakdownLayout, "song.breakdown.driver", "song.breakdown.driver.hint",
                   &aramDriverVal_);
  addBreakdownCell(breakdownLayout, "song.breakdown.echo", "song.breakdown.echo.hint",
                   &aramEchoVal_);

  // NO EXPLANATORY SENTENCE UNDER THE CELLS. There used to be one — a hardcoded English paragraph
  // ("Counted: the loaded song's working set in %1 — %2 articulation(s) used by this song + the sequence +
  // the driver runtime + echo, against %3. The imported bank holds %4 articulation(s) / %5 KiB.") — and the
  // user, 2026-10-14: *"That needs to be removed, it's too sloppy, too much info and is not needed (someone
  // didn't even put in a japanese version of it but I still don't want it)"*. It is gone rather than
  // translated: the four cells above say what they measure, the badge names the budget's owner, and the
  // sentences were doing the job the labels already do.
  aramBodyLayout->addWidget(breakdownFrame);
  aramCard_->layout()->addWidget(aramBody);
  leftCol->addWidget(aramCard_);

  // ---------------------------------------------------------------------------------------------
  // Card B: Sound Engine Driver (Left Column)
  // ---------------------------------------------------------------------------------------------
  driverArchBadge_ = new QLabel(contentWidget_);
  driverArchBadge_->setObjectName(QStringLiteral("songBadgeAccent"));
  QWidget* driverBadgePtr = driverArchBadge_;
  driverCard_ = createCardFrame(contentWidget_, "song.card.driver.title", &driverBadgePtr);

  auto* driverBody = new QWidget(driverCard_);
  auto* driverBodyLayout = new QVBoxLayout(driverBody);
  driverBodyLayout->setContentsMargins(18, 14, 18, 14);
  driverBodyLayout->setSpacing(4);

  // THE DRIVER IN FORCE: A READOUT PLUS ONE BUTTON.
  //
  // This row used to be a dropdown showing the SONG's driver id under a heading the catalogue rendered as
  // "DRIVER MODE", with a hover hint that read "driver migration is not implemented yet: the Change button
  // is a placeholder" — and picking an entry only printed a status line. Both halves were wrong, and the
  // user named the first: "The 'Target driver system' is the wrong context ... What we should have in that
  // section is: 'Current Driver System' and to the right of that, instead of a dropdown, we put the label
  // of what current sound driver the sequencer is in ... and then have a 'Change' button to the right of
  // it". So: the value is the driver IN FORCE (facts_.currentDriverId — a session fact, not the song's
  // origin), the subtext is gone, and the choice lives behind the button, which opens a modal that offers
  // only drivers this build can actually play (driver_change_dialog.h).
  driverCurrentValue_ = new QLabel(driverBody);
  driverCurrentValue_->setObjectName(QStringLiteral("songMonoValue"));
  driverCurrentValue_->setTextInteractionFlags(Qt::TextSelectableByMouse);

  driverChangeButton_ = new QPushButton(driverBody);
  driverChangeButton_->setObjectName(QStringLiteral("songChangeButton"));
  driverChangeButton_->setCursor(Qt::PointingHandCursor);
  connect(driverChangeButton_, &QPushButton::clicked, this, &SongPanel::driverChangeRequested);

  // THE VALUE AND ITS BUTTON SHARE THE ROW'S RIGHT-HAND SLOT, which is why they arrive as one widget: a
  // card row holds a single value, and stacking the two here leaves `addCardDetailRow` — and every other
  // row on the pane — unchanged.
  auto* driverValueRow = new QWidget(driverBody);
  auto* driverValueLayout = new QHBoxLayout(driverValueRow);
  driverValueLayout->setContentsMargins(0, 0, 0, 0);
  driverValueLayout->setSpacing(10);
  driverValueLayout->addWidget(driverCurrentValue_);
  driverValueLayout->addWidget(driverChangeButton_);
  // The label's text is the catalogue's own word rather than a literal that a later retranslate() corrects:
  // the hints and headings around it are Qt-era English replaced at runtime, and this row should not add
  // another one. The key travels with it so a language switch re-words it.
  addCardDetailRow(driverBodyLayout, "driver.current", driverValueRow);

  // Architecture version row
  driverAkaoVer_ = new QLabel(driverBody);
  driverAkaoVer_->setObjectName(QStringLiteral("songMonoValue"));
  driverAkaoVer_->setTextInteractionFlags(Qt::TextSelectableByMouse);
  addCardDetailRow(driverBodyLayout, "song.row.driverArch", driverAkaoVer_);

  // READ-ONLY OUTPUT DRIVER: the Info tab states it plainly, because there is no native writer to
  // export with. Hidden for writable drivers so the card keeps its ordinary shape.
  driverReadOnlyVal_ = new QLabel(driverBody);
  driverReadOnlyVal_->setObjectName(QStringLiteral("songMonoValue"));
  driverReadOnlyVal_->setTextInteractionFlags(Qt::TextSelectableByMouse);
  driverReadOnlyRow_ = addCardDetailRow(driverBodyLayout, "song.row.driverExport", driverReadOnlyVal_);
  driverReadOnlyVal_->setStyleSheet(QStringLiteral("color: %1;").arg(caution(theme_).name()));
  driverReadOnlyVal_->setVisible(false);
  if (driverReadOnlyRow_ != nullptr) driverReadOnlyRow_->setVisible(false);

  // ---- THE IMPORT NOTE: ACTION BUTTON OPENING THE FULL NOTES MODAL (SUMMARY LIVES IN THE MODAL) --
  importNoteButton_ = new QPushButton(driverBody);
  importNoteButton_->setObjectName(QStringLiteral("songImportNotesButton"));
  importNoteButton_->setCursor(Qt::PointingHandCursor);
  importNoteButton_->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
  connect(importNoteButton_, &QPushButton::clicked, this, &SongPanel::openImportNotesDialog);
  importNoteRow_ = addCardDetailRow(driverBodyLayout, "song.importNote", importNoteButton_);
  importNoteButton_->setVisible(false);
  if (importNoteRow_ != nullptr) {
    importNoteRow_->setVisible(false);
  }

  // Channel allocation rule
  allocRuleVal_ = new QLabel(driverBody);
  allocRuleVal_->setObjectName(QStringLiteral("songMonoValue"));
  allocRuleVal_->setTextInteractionFlags(Qt::TextSelectableByMouse);
  addCardDetailRow(driverBodyLayout, "song.row.allocRule", allocRuleVal_);

  driverCard_->layout()->addWidget(driverBody);
  leftCol->addWidget(driverCard_);
  leftCol->addStretch(1);

  // ---------------------------------------------------------------------------------------------
  // Card C: Hardware DSP (Right Column)
  // ---------------------------------------------------------------------------------------------
  // Card title is HARDWARE DSP on the left (matching other cards' songCardTitle styling), and the
  // active effect type badge (DSP ECHO / DSP REVERB) sits on the right using songBadgeAccent.
  reverbEffectBadge_ = new QLabel(contentWidget_);
  reverbEffectBadge_->setObjectName(QStringLiteral("songBadgeAccent"));
  QWidget* reverbBadgePtr = reverbEffectBadge_;
  reverbCard_ = createCardFrame(contentWidget_, "song.card.reverb.badge", &reverbBadgePtr);

  auto* reverbBody = new QWidget(reverbCard_);
  auto* reverbBodyLayout = new QVBoxLayout(reverbBody);
  reverbBodyLayout->setContentsMargins(18, 14, 18, 14);
  reverbBodyLayout->setSpacing(4);

  reverbDelayVal_ = new QLabel(reverbBody);
  reverbDelayVal_->setObjectName(QStringLiteral("songMonoValue"));
  reverbDelayVal_->setTextInteractionFlags(Qt::TextSelectableByMouse);
  addCardDetailRow(reverbBodyLayout, "", reverbDelayVal_, std::string_view(), &reverbDelayLabel_);

  reverbModeLabel_ = new QLabel(reverbBody);
  reverbModeLabel_->setObjectName(QStringLiteral("songMonoValue"));
  addCardDetailRow(reverbBodyLayout, "song.row.reverb.mode", reverbModeLabel_);

  reverbButton_ = new QPushButton(reverbBody);
  reverbButton_->setObjectName(QStringLiteral("songReverbButton"));
  reverbButton_->setCursor(Qt::PointingHandCursor);
  connect(reverbButton_, &QPushButton::clicked, this, &SongPanel::reverbRequested);

  // The two effect rows' captions are worded from the running hardware's own name (set by
  // `applyEffectNameLabels`), so they pass NO caption key and are not marked for the catalog walk.
  reverbPresetRow_ = addCardDetailRow(reverbBodyLayout, "", reverbButton_, std::string_view(),
                                      &reverbPresetLabel_);
  if (reverbPresetLabel_ != nullptr) {
    reverbPresetLabel_->setObjectName(QStringLiteral("songReverbPresetLabel"));
  }

  // THE S-DSP ECHO DETAILS (the user's audit, 2026-10-25: "no echo being used. We need to support the echo
  // it has and put the details in the Song Info menu").
  const auto makeEchoValue = [reverbBody]() {
    auto* value = new QLabel(reverbBody);
    value->setObjectName(QStringLiteral("songMonoValue"));
    value->setTextInteractionFlags(Qt::TextSelectableByMouse);
    return value;
  };
  echoEnabledVal_ = makeEchoValue();
  echoEnabledRow_ = addCardDetailRow(reverbBodyLayout, "song.row.reverb.echoEnabled", echoEnabledVal_);
  echoDelayVal_ = makeEchoValue();
  echoDelayRow_ = addCardDetailRow(reverbBodyLayout, "song.row.reverb.echoDelay", echoDelayVal_);
  echoFeedbackVal_ = makeEchoValue();
  echoFeedbackRow_ = addCardDetailRow(reverbBodyLayout, "song.row.reverb.echoFeedback", echoFeedbackVal_);
  echoVolumeVal_ = makeEchoValue();
  echoVolumeRow_ = addCardDetailRow(reverbBodyLayout, "song.row.reverb.echoVolume", echoVolumeVal_);
  echoRoutingVal_ = makeEchoValue();
  echoRoutingRow_ = addCardDetailRow(reverbBodyLayout, "song.row.reverb.echoRouting", echoRoutingVal_);
  echoFirVal_ = makeEchoValue();
  echoFirRow_ = addCardDetailRow(reverbBodyLayout, "song.row.reverb.echoFir", echoFirVal_);
  echoSourceVal_ = makeEchoValue();
  echoSourceRow_ = addCardDetailRow(reverbBodyLayout, "song.row.reverb.echoSource", echoSourceVal_);

  reverbCard_->layout()->addWidget(reverbBody);
  rightCol->addWidget(reverbCard_);
  applyEffectNameLabels();

  // ---------------------------------------------------------------------------------------------
  // Card D: Playback & Loop Structure (Right Column)
  // ---------------------------------------------------------------------------------------------
  loopCard_ = createCardFrame(contentWidget_, "song.card.loop.title");

  auto* loopBody = new QWidget(loopCard_);
  auto* loopBodyLayout = new QVBoxLayout(loopBody);
  loopBodyLayout->setContentsMargins(18, 14, 18, 14);
  loopBodyLayout->setSpacing(4);

  loopBadge_ = new QLabel(loopBody);
  loopBadge_->setObjectName(QStringLiteral("songBadgeDim"));
  addCardDetailRow(loopBodyLayout, "song.row.loopState", loopBadge_);

  loopRangeVal_ = new QLabel(loopBody);
  loopRangeVal_->setObjectName(QStringLiteral("songMonoValue"));
  loopRangeVal_->setAlignment(Qt::AlignRight | Qt::AlignTop);
  loopRangeVal_->setTextInteractionFlags(Qt::TextSelectableByMouse);
  addCardDetailRow(loopBodyLayout, "song.row.loopRange", loopRangeVal_, {}, nullptr, true);

  polyphonyVal_ = new QLabel(loopBody);
  polyphonyVal_->setObjectName(QStringLiteral("songMonoValue"));
  polyphonyVal_->setTextInteractionFlags(Qt::TextSelectableByMouse);
  addCardDetailRow(loopBodyLayout, "song.row.polyphony", polyphonyVal_, {}, &polyphonyRowLabel_);

  loopCard_->layout()->addWidget(loopBody);
  rightCol->addWidget(loopCard_);
  rightCol->addStretch(1);
}

void SongPanel::applyStyle() {
  // Cohesive modern web-inspired stylesheet referencing Theme tokens exclusively.
  const QString qss = QStringLiteral(
      "QLabel { background: transparent; }"
      "QScrollArea#songScrollArea { background: %1; border: none; }"
      "QWidget#songOuterContainer { background: %1; }"
      "QWidget#songContentWidget { background: %1; }"

      // Hero Card
      "QFrame#songHeroCard { background: %2; border: 1px solid %3; border-radius: 6px; }"
      "QLabel#songHeroTitle { color: %6; font-size: " AKSEQ_QSS_PX_20 "; font-weight: bold; }"
      "QLabel#songHeroFileName { color: %7; font-weight: 600; font-family: monospace; }"
      "QLabel#songHeroBankName { color: %8; font-weight: 500; }"

      // Badges
      // PLAIN TEXT, NO PLATE. A pill with a face and a rim made four little boxes across the header;
      // the words carry the state and the colour already separates them, so the box was decoration.
      "QLabel#songBadgeAccent { color: %7; font-size: " AKSEQ_QSS_PX_11 "; font-weight: bold; }"
      "QLabel#songBadgeGreen { color: %9; font-size: " AKSEQ_QSS_PX_11 "; font-weight: bold; }"
      "QLabel#songBadgeAmber { color: %10; font-size: " AKSEQ_QSS_PX_11 "; font-weight: bold; }"
      "QLabel#songBadgeDim { color: %8; font-size: " AKSEQ_QSS_PX_11 "; font-weight: bold; }"

      // KPI Metric Tiles
      "QFrame#songKpiCard { background: %2; border: 1px solid %3; border-radius: 5px; }"
      "QLabel#songKpiCaption { color: %8; font-size: " AKSEQ_QSS_PX_11 "; font-weight: bold; letter-spacing: 0.5px; }"
      "QLabel#songKpiValue { color: %6; font-size: " AKSEQ_QSS_PX_22 "; font-weight: bold; font-family: monospace; }"
      "QLabel#songKpiUnit { color: %8; font-size: " AKSEQ_QSS_PX_11 "; font-weight: 500; }"
      "QLabel#songKpiSub { color: %11; font-size: " AKSEQ_QSS_PX_11 "; }"

      // Cards
      "QFrame#songCard { background: %2; border: 1px solid %3; border-radius: 5px; }"
      "QFrame#songCardHeader { background: %12; border-bottom: 1px solid %3;"
      " border-top-left-radius: 5px; border-top-right-radius: 5px; }"
      "QLabel#songCardTitle { color: %6; font-size: " AKSEQ_QSS_PX_12 "; font-weight: bold; letter-spacing: 0.5px; }"

      // Card Rows
      "QLabel#songRowLabel { color: %6; font-size: " AKSEQ_QSS_PX_12 "; font-weight: 600; }"
      "QLabel#songRowHint { color: %8; font-size: " AKSEQ_QSS_PX_11 "; }"
      "QLabel#songMonoValue { color: %6; font-size: " AKSEQ_QSS_PX_12 "; font-weight: 600; font-family: monospace; }"
      "QLabel#songMonoHighlight { color: %6; font-size: " AKSEQ_QSS_PX_13 "; font-weight: bold; font-family: monospace; }"

      // Breakdown Box
      "QFrame#songBreakdownFrame { background: %12; border: 1px solid %3; border-radius: 4px; }"
      "QLabel#songBreakdownKey { color: %11; font-size: " AKSEQ_QSS_PX_10 "; font-weight: bold; letter-spacing: 0.4px; }"
      "QLabel#songBreakdownVal { color: %8; font-size: " AKSEQ_QSS_PX_12 "; font-weight: 600; font-family: monospace; }"

      // Card action buttons. The Change button beside "Current Driver System" shares this rule with the
      // reverb button on purpose: they are the same kind of control (a row action that opens a modal), and
      // a second rule would be a second place for their padding to drift apart.
      "QPushButton#songReverbButton, QPushButton#songChangeButton, QPushButton#songImportNotesButton { background: %4; color: %6;"
      " border: 1px solid %3; border-radius: 4px; padding: 6px 14px; font-size: " AKSEQ_QSS_PX_12 "; font-weight: 600; }"
      "QPushButton#songReverbButton:hover, QPushButton#songChangeButton:hover, QPushButton#songImportNotesButton:hover { background: %13;"
      " border-color: %5; color: %15; }"
      "QPushButton#songReverbButton:pressed, QPushButton#songChangeButton:pressed, QPushButton#songImportNotesButton:pressed { background: %14; }"

      // General Text
      "QLabel#songDim { color: %8; font-size: " AKSEQ_QSS_PX_11 "; }"
      "QLabel#songFaint { color: %11; font-size: " AKSEQ_QSS_PX_11 "; }")
      .arg(theme_.windowBg.name())          // %1
      .arg(theme_.panelBg.name())           // %2
      .arg(theme_.border.name())            // %3
      .arg(theme_.panelAltBg.name())        // %4
      .arg(theme_.accent.name())            // %5
      .arg(theme_.textPrimary.name())       // %6
      .arg(theme_.accentHover.name())       // %7
      .arg(theme_.textDim.name())           // %8
      .arg(positive(theme_).name())         // %9
      .arg(caution(theme_).name())          // %10
      .arg(theme_.textFaint.name())         // %11
      .arg(theme_.paneBg.name())            // %12
      .arg(theme_.controlBgHover.name())    // %13
      .arg(theme_.controlBgPressed.name())   // %14
      .arg(theme_.textOnAccent.name());      // %15

  setStyleSheet(qss);
}

void SongPanel::setFacts(const SongFacts& facts) {
  facts_ = facts;
  refresh();
}

// THE "CURRENT DRIVER SYSTEM" ROW: the driver the sequencer is in, plus the Change button's own word.
//
// IT READS `currentDriverId`, NOT `driverId`. The first is the driver in force (a session fact); the second
// is where the song came from, and a ROM import stamps its provenance id there ("ff1"/"ff4"). Reading the
// second is what printed "FINAL FANTASY IV   [FUTURE]" over a song the PlayStation driver was playing -
// the "wrong context" the user reported.
void SongPanel::updateCurrentDriverRow() {
  if (driverCurrentValue_ == nullptr || driverChangeButton_ == nullptr) return;
  // The button's word is set here rather than once at build time because a language switch walks LABELS
  // (`retranslate`), and this is a QPushButton. `refresh()` runs at the end of that walk, so the button
  // re-words with everything else instead of keeping the language it was built under.
  driverChangeButton_->setText(QString::fromStdString(akseq::loc::tr("driver.change")));
  const std::string id = facts_.currentDriverId.toStdString();
  if (const akseq::config::MusicSystemDriver* running = akseq::config::driverById(id)) {
    driverCurrentValue_->setText(QString::fromStdString(akseq::loc::tr(running->title)));
    driverCurrentValue_->setStyleSheet(QStringLiteral("color: %1;").arg(positive(theme_).name()));
  } else {
    // Not a driver this build has: a stale id, or a build whose registry dropped one. Say so rather than
    // drawing a name nothing can resolve.
    driverCurrentValue_->setText(QString::fromStdString(akseq::loc::tr("driver.unknown")));
    driverCurrentValue_->setStyleSheet(QStringLiteral("color: %1;").arg(caution(theme_).name()));
  }
}

void SongPanel::refresh() {
  if (!facts_.loaded) {
    heroTitle_->setText(QStringLiteral("—"));
    heroFileName_->setText(QString());
    heroFileName_->setVisible(false);
    lastChipBadgeText_.clear();
    kpiLengthValue_->setText(QStringLiteral("0:00"));
    kpiTempoValue_->setText(QStringLiteral("0.00"));
    kpiTracksValue_->setText(QStringLiteral("0"));
    kpiNotesValue_->setText(QStringLiteral("0"));
    driverAkaoVer_->setText(QStringLiteral("—"));
    if (driverReadOnlyVal_ != nullptr) {
      driverReadOnlyVal_->setText(QStringLiteral("—"));
      driverReadOnlyVal_->setVisible(false);
    }
    if (driverReadOnlyRow_ != nullptr) driverReadOnlyRow_->setVisible(false);
    if (allocRuleVal_ != nullptr) allocRuleVal_->setText(QStringLiteral("—"));
    // A SESSION FACT, SO IT SURVIVES HAVING NO SONG: the row keeps naming the driver in force rather than
    // blanking to a dash, which is also what keeps the Change modal reachable from an empty session.
    updateCurrentDriverRow();
    aramBudgetVal_->setText(QStringLiteral("0 / 0 KiB"));
    // THE CARD'S TITLE FOLLOWS THE BUDGET'S CHIP (docs/87 §3); with no song there is no budget, so the generic
    // SAMPLE MEMORY wording avoids naming a machine nothing is loaded for.
    if (aramCardTitle_ != nullptr) {
      aramCardTitle_->setText(QString::fromStdString(akseq::loc::tr("song.card.memory.title")));
    }
    meter_->setReading(QString(), 0, 0);
    aramBankVal_->setText(QStringLiteral("0 KiB"));
    aramOpcodesVal_->setText(QStringLiteral("0 KiB"));
    aramDriverVal_->setText(QStringLiteral("0 KiB"));
    aramEchoVal_->setText(QStringLiteral("0 KiB"));
    reverbButton_->setText(QStringLiteral("—"));
    reverbDelayVal_->setText(QStringLiteral("—"));
    lastReverbBufferText_ = QStringLiteral("—");
    // WITH NO SONG there is no echo state either: the S-DSP rows hide and the PS1-only rows come back, so an
    // empty session's card is the shape it always had.
    applyEchoRows();
    loopBadge_->setText(QStringLiteral("—"));
    loopRangeVal_->setText(QStringLiteral("—"));
    polyphonyVal_->setText(QStringLiteral("0"));
    return;
  }

  // THE ARCHITECTURE ROWS FOLLOW THE DRIVER IN FORCE (the user's 2026-11-07 report: an SMRPG import
  // converted to the FF7 output driver still badged "Suzuki SPC700"). `facts_.driverId` is PROVENANCE —
  // where the song came from — and the pane shows provenance elsewhere (file name, bank name, import
  // note); but the Driver Architecture row, the AKAO generation badge and the chip badge describe the
  // machine that is MAKING THE SOUND, which is the session's output driver. The two ids are the same on
  // load, so an unconverted song is unchanged; after a driver change the output wins, the same law the
  // ARAM card's budget owner and chip title already follow.
  const QString displayDriverId =
      facts_.currentDriverId.isEmpty() ? facts_.driverId : facts_.currentDriverId;
  const std::string driverId = displayDriverId.toStdString();
  const akseq::config::MusicSystemDriver* driver = akseq::config::driverById(driverId);
  const bool knownDriver = driver != nullptr;

  // 1. Hero Card
  QString titleText = facts_.title.isEmpty()
                          ? QString::fromStdString(akseq::loc::tr("song.title.untitled"))
                          : facts_.title;
  if (facts_.dirty) titleText += QStringLiteral(" *");
  heroTitle_->setText(titleText);

  const bool hasFolder = !facts_.folderPath.isEmpty();
  heroFileName_->setText(hasFolder ? facts_.folderPath : QString());
  heroFileName_->setVisible(hasFolder);

  const std::string chipLabel =
      knownDriver ? std::string(akseq::config::driverChipLabel(*driver)) : std::string();
  if (chipLabel == "SNES/SFC") {
    lastChipBadgeText_ = QString::fromStdString(akseq::loc::tr("song.badge.snes"));
    driverArchBadge_->setText(QString::fromStdString(akseq::loc::tr("song.arch.snes")));
    driverArchBadge_->show();
  } else if (chipLabel == "PS2") {
    lastChipBadgeText_ = QString::fromStdString(akseq::loc::tr("song.badge.ps2"));
    driverArchBadge_->setText(QString::fromStdString(akseq::loc::tr("song.arch.ps2")));
    driverArchBadge_->show();
  } else if (chipLabel == "N64") {
    lastChipBadgeText_ = QString::fromStdString(akseq::loc::tr("song.badge.n64"));
    driverArchBadge_->setText(QString::fromStdString(akseq::loc::tr("song.arch.n64")));
    driverArchBadge_->show();
  } else if (chipLabel == "GC") {
    lastChipBadgeText_ = QString::fromStdString(akseq::loc::tr("song.badge.gc"));
    driverArchBadge_->setText(QString::fromStdString(akseq::loc::tr("song.arch.gc")));
    driverArchBadge_->show();
  } else if (chipLabel == "PC") {
    lastChipBadgeText_ = QString::fromStdString(akseq::loc::tr("song.badge.pc"));
    driverArchBadge_->setText(QString::fromStdString(akseq::loc::tr("song.arch.pc")));
    driverArchBadge_->show();
  } else if (chipLabel == "PSX") {
    lastChipBadgeText_ = QString::fromStdString(akseq::loc::tr("song.badge.ps1"));
    driverArchBadge_->setText(QString::fromStdString(akseq::loc::tr("song.arch.ps1")));
    driverArchBadge_->show();
  } else {
    lastChipBadgeText_.clear();
    driverArchBadge_->hide();
  }

  // 1b. Import Note (hidden when empty; full summary & per-note list live inside ImportNotesDialog)
  if (importNoteButton_ != nullptr) {
    const QStringList notes = splitImportNoteLines(facts_.importNote);
    const bool hasNote = !notes.isEmpty();
    importNoteButton_->setText(hasNote ? QString::fromStdString(akseq::loc::tr(
                                             "song.importNote.viewButton",
                                             {{"count", std::to_string(notes.size())}}))
                                       : QString());
    importNoteButton_->setVisible(hasNote);
    if (importNoteRow_ != nullptr) importNoteRow_->setVisible(hasNote);
  }

  // 2. KPI Metrics
  kpiLengthValue_->setText(formatTime(facts_.lengthSeconds));
  kpiTempoValue_->setText(QString::number(facts_.bpm, 'f', 2));

  if (facts_.maxTracks > 0) {
    kpiTracksValue_->setText(QStringLiteral("%1 / %2").arg(facts_.trackCount).arg(facts_.maxTracks));
  } else {
    kpiTracksValue_->setText(QString::number(facts_.trackCount));
  }

  kpiNotesValue_->setText(QString::number(facts_.noteCount));

  // 3. The driver in force, then the architecture and allocation rule of the output driver.
  updateCurrentDriverRow();

  driverAkaoVer_->setText(
      knownDriver && driver->akaoVersion != akseq::config::AkaoVersion::Unknown
          ? QString::fromStdString(akseq::loc::tr(
                "driver.version",
                {{"version", std::string(akseq::config::akaoVersionDisplayName(driver->akaoVersion))}}))
          : QStringLiteral("—"));

  const bool readOnlyDriver = akseq::driver::driverIsReadOnly(driverId);
  if (driverReadOnlyVal_ != nullptr) {
    driverReadOnlyVal_->setText(QString::fromStdString(akseq::loc::tr("song.value.driverReadOnly")));
    driverReadOnlyVal_->setVisible(readOnlyDriver);
  }
  if (driverReadOnlyRow_ != nullptr) driverReadOnlyRow_->setVisible(readOnlyDriver);

  if (allocRuleVal_ != nullptr) {
    const char* allocKey =
        (knownDriver && driver->allocation == akseq::config::ChannelAllocation::LowestPriority)
            ? "song.value.allocRule.priority"
            : "song.value.allocRule.direct";
    allocRuleVal_->setText(QString::fromStdString(akseq::loc::tr(allocKey)));
  }

  // 4. Memory (ARAM)
  const AramBudgetState budgetState = aramBudgetState(facts_.aramUsedBytes, facts_.aramTotalBytes);
  const QString usedText = QStringLiteral("%1 KiB").arg(kib(facts_.aramUsedBytes));
  if (facts_.aramTotalBytes <= 0) {
    aramBudgetVal_->setText(usedText);
  } else {
    const long long cap = facts_.aramTotalBytes;
    const int pct = static_cast<int>((static_cast<double>(facts_.aramUsedBytes) / static_cast<double>(cap)) * 100.0);
    const QString limitText = QStringLiteral("%1 KiB").arg(kib(facts_.aramTotalBytes));
    if (budgetState == AramBudgetState::Normal) {
      aramBudgetVal_->setText(
          QStringLiteral("%1 / %2 (%3%)").arg(usedText, limitText).arg(pct));
    } else {
      const QColor colour =
          budgetState == AramBudgetState::OverLimit ? theme_.danger : theme_.caution;
      aramBudgetVal_->setText(
          QStringLiteral("<span style=\"color:%1;\">%2</span> / %3 (<span style=\"color:%1;\">%4%</span>)")
              .arg(colour.name(), usedText, limitText)
              .arg(pct));
    }
  }
  if (aramCardTitle_ != nullptr) {
    aramCardTitle_->setText(
        facts_.aramChipLabel.isEmpty()
            ? QString::fromStdString(akseq::loc::tr("song.card.memory.title"))
            : QString::fromStdString(akseq::loc::tr("song.card.memory.titleChip",
                                                    {{"chip", facts_.aramChipLabel.toStdString()}})));
  }

  meter_->setReading(QString(), facts_.aramUsedBytes, facts_.aramTotalBytes);

  aramBankVal_->setText(QStringLiteral("%1 KiB").arg(kib(facts_.aramSamplesBytes)));
  aramOpcodesVal_->setText(QStringLiteral("%1 KiB").arg(kib(facts_.aramOpcodesBytes)));
  aramDriverVal_->setText(QStringLiteral("%1 KiB").arg(kib(facts_.aramDriverBytes)));
  aramEchoVal_->setText(QStringLiteral("%1 KiB").arg(kib(facts_.aramEchoBytes)));

  // WHICH MEMORY THE FOUR CELLS ABOVE ARE A FRACTION OF. Four numbers and a percentage cannot say whose
  // budget they are measured against, and that is exactly the question the user's report asks. The sentence
  // names what was COUNTED (the resident bank) and what it was measured AGAINST (the driver's budget) — the
  // budget owner itself is named by the badge in the header, and both come from the same call.
  // (The "Counted: ..." paragraph that used to live here was removed at the user's request on 2026-10-14 —
  // see the note where its label was created. Nothing replaces it: the cells and the badge carry the facts.)

  // 5. DSP Reverb
  //
  // AN FFX SONG RUNS THE SPU2'S OWN REVERB, NOT THE PS1 PRESET in the sequence header. The FFX driver's
  // room was measured from the oracle's register dump (docs/123, commit 17bbfe0: two independent per-core
  // units, Studio Large coefficients, one 14,320-halfword area window each) and the Player runs it for an
  // ffx source (`useSpu2Reverb`). Before this branch the card said "Hall (504.5 ms)" / "Global SPU Hardware
  // Reverb" beside the SPU2's 2 MB sample budget — the PS1 model's numbers for a machine that is not
  // playing. Read the MEASURED configs, so the card and the modal cannot describe different rooms.
  // THE SPU2 BRANCH FOLLOWS THE OUTPUT DRIVER, NOT THE SOURCE (the same 2026-11-07 report). The key was
  // `facts_.driverId` — provenance — so an FFX song played through a PS1 target still showed the two
  // SPU2 core windows, and the SPU2 rooms were the one machine the card named from where the file came
  // from. The Player configures the SPU2 from the TARGET (`useSpu2Reverb`, keyed on the playback
  // target id), so the card keys on the same id.
  if (facts_.currentDriverId == QStringLiteral("gc")) {
    // THE GAMECUBE DSP REVERB IS THE ENGINE'S CLEAN-ROOM AUX ROOM (docs/194 §194.13). AX has no reverb of its own:
    // the game mixes an AUX bus and supplies the effect's parameters at runtime, which are not in the archive, so
    // the engine runs a NAMED clean-room stand-in room and the card says exactly that. The control stays disabled
    // because there is no game preset to choose; the card must not read "declared but unmeasured" any more, since
    // the effect now exists (before this branch a GC session fell into the PlayStation preset branch and the card
    // read "Global SPU Hardware Reverb" - the user's 2026-11-14 report).
    // THE EFFECT IS PER SONG AND THE USER CHOOSES IT (2026-11-15): the source states the send amount, never
    // delay-vs-reverb, and one global stand-in is wrong for half the corpus ("songs that should have reverb are
    // playing delay now, and songs that should have delay were playing reverb before"). Clicking cycles
    // delay -> reverb -> off; the choice is stored under gc/auxEffect2/<document> and playback reads it on the next
    // engine build.
    const QString effect = QSettings()
                               .value(QStringLiteral("gc/auxEffect2/") + facts_.title, QStringLiteral("room"))
                               .toString();
    const char* label = effect == QStringLiteral("room")   ? "song.value.reverb.gcRoom"
                        : effect == QStringLiteral("off") ? "song.value.reverb.gcOff"
                                                           : "song.value.reverb.gcDelay";
    reverbButton_->setEnabled(true);
    reverbButton_->setText(QString::fromStdString(akseq::loc::tr(label)));
    reverbButton_->setToolTip(QString::fromStdString(akseq::loc::tr("song.value.reverb.gcEffectHint")));
    reverbDelayVal_->setText(QStringLiteral("—"));
    lastReverbBufferText_ = QStringLiteral("—");
    if (reverbModeLabel_ != nullptr) {
      reverbModeLabel_->setText(QString::fromStdString(akseq::loc::tr("song.value.reverb.modeGc")));
    }
  } else if (facts_.currentDriverId == QStringLiteral("n64") && !facts_.n64ReverbText.isEmpty()) {
    reverbButton_->setText(facts_.n64ReverbText);
    reverbButton_->setToolTip(facts_.n64ReverbCitation.isEmpty()
                                  ? QString::fromStdString(akseq::loc::tr("song.row.reverb.preset.hint"))
                                  : facts_.n64ReverbCitation);
    lastReverbBufferText_ = facts_.n64ReverbBufferText.isEmpty() ? QStringLiteral("—")
                                                                 : facts_.n64ReverbBufferText;
    if (facts_.n64ReverbDelayText.isEmpty()) {
      reverbDelayVal_->setText(QStringLiteral("—"));
    } else if (!facts_.n64ReverbBufferText.isEmpty()) {
      reverbDelayVal_->setText(
          QStringLiteral("%1 (%2)").arg(facts_.n64ReverbDelayText, facts_.n64ReverbBufferText));
    } else {
      reverbDelayVal_->setText(facts_.n64ReverbDelayText);
    }
    reverbButton_->setEnabled(false);
    if (reverbModeLabel_ != nullptr) {
      reverbModeLabel_->setText(facts_.n64ReverbModeText.isEmpty()
                                    ? QStringLiteral("N64 AL aux-bus reverb (source engine simulation)")
                                    : facts_.n64ReverbModeText);
    }
  } else if (facts_.currentDriverId == QStringLiteral("ffx")) {
    const int roomType = (facts_.reverbType >= 1 && facts_.reverbType < 7) ? facts_.reverbType : 3;
    const akseq::chip::spu::Spu2ReverbConfig core0 =
        akseq::chip::spu::spu2ReverbConfigForPreset(roomType, 0);
    const akseq::chip::spu::Spu2ReverbConfig core1 =
        akseq::chip::spu::spu2ReverbConfigForPreset(roomType, 1);
    const akseq::chip::spu::ReverbPreset* roomPreset =
        akseq::chip::spu::reverbPresetForType(static_cast<unsigned>(roomType));
    const QString roomName =
        roomPreset != nullptr ? QString::fromUtf8(roomPreset->name) : QStringLiteral("Studio Large");
    const std::uint32_t span0 = akseq::chip::spu::spu2ReverbSpan(core0);
    const std::uint32_t span1 = akseq::chip::spu::spu2ReverbSpan(core1);
    reverbButton_->setText(QString::fromStdString(akseq::loc::tr(
        "song.value.reverb.buttonSpu2", {{"preset", roomName.toStdString()}})));
    reverbButton_->setToolTip(QString::fromStdString(akseq::loc::tr(
        "song.value.reverb.spu2hint",
        {{"esa0", QString::number(core0.esa, 16).toStdString()},
         {"span0", std::to_string(span0)},
         {"esa1", QString::number(core1.esa, 16).toStdString()},
         {"span1", std::to_string(span1)},
         {"preset", roomName.toStdString()}})));
    const qulonglong totalBytes = static_cast<qulonglong>(span0) * 4ull;
    const QString delayBase = QString::fromStdString(
        akseq::loc::tr("song.value.reverb.halfwords", {{"count", std::to_string(span0)}}));
    reverbDelayVal_->setText(QStringLiteral("%1 (%2 KiB)")
                                 .arg(delayBase, kib(static_cast<long long>(totalBytes))));
    lastReverbBufferText_ = QString::fromStdString(akseq::loc::tr(
        "song.value.reverb.bytes2x",
        {{"bytes", std::to_string(totalBytes)},
         {"span", std::to_string(static_cast<qulonglong>(span0) * 2ull)}}));
    reverbModeLabel_->setText(QString::fromStdString(
        akseq::loc::tr("song.value.reverb.modeSpu2", {{"effect", effectName_.toStdString()}})));
    reverbButton_->setEnabled(facts_.loaded);
  } else if (effectIsSnes_ && facts_.snesEcho.present) {
    reverbButton_->setEnabled(false);
    reverbButton_->setText(QString::fromStdString(
        akseq::loc::tr(facts_.snesEcho.enabled ? "instrument.switch.on" : "instrument.switch.off")));
    const int edl = static_cast<int>(facts_.snesEcho.delay & 0x0F);
    reverbDelayVal_->setText(QString::fromStdString(akseq::loc::tr(
        "song.value.reverb.echoDelay", {{"edl", std::to_string(edl)}, {"ms", std::to_string(edl * 16)}})));
    lastReverbBufferText_ = QStringLiteral("—");
  } else {
    const char* presetName = nullptr;
    double extentMs = 0.0;
    for (const akseq::chip::PsxReverbPreset& preset : akseq::chip::psxPresets()) {
      if (static_cast<int>(preset.type) == facts_.reverbType) {
        presetName = preset.name;
        extentMs = preset.longestPathMs;
      }
    }

    const bool reverbHardware =
        akseq::driver::driverSupportsReverb(facts_.currentDriverId.toStdString());
    if (!reverbHardware) {
      reverbButton_->setText(QString::fromStdString(
          akseq::loc::tr("song.value.reverb.noHardware", {{"effect", effectName_.toStdString()}})));
      reverbDelayVal_->setText(QStringLiteral("—"));
    } else {
      QString delayText;
      if (presetName != nullptr) {
        reverbButton_->setText(QString::fromStdString(akseq::loc::tr(
            "song.value.reverb.button",
            {{"preset", std::string(presetName)}, {"delay", QString::number(extentMs, 'f', 1).toStdString()}})));
        delayText = QStringLiteral("%1 ms").arg(QString::number(extentMs, 'f', 1));
      } else {
        reverbButton_->setText(QString::fromStdString(akseq::loc::tr("song.value.reverb.bypassed")));
        delayText = QStringLiteral("0.0 ms");
      }
      if (facts_.aramEchoBytes > 0) {
        delayText += QStringLiteral(" (%1 KiB)").arg(kib(facts_.aramEchoBytes));
      }
      reverbDelayVal_->setText(delayText);
    }
    reverbButton_->setEnabled(facts_.loaded && reverbHardware);
    lastReverbBufferText_ = QString::fromStdString(akseq::loc::tr(
        "song.value.reverb.bytes", {{"bytes", std::to_string(facts_.aramEchoBytes)}}));
  }
  // THE ECHO REGISTERS' VALUES AND THE TWO MACHINES' ROWS ARE DECIDED IN ONE PLACE, so a tab order or a
  // language switch cannot leave a PS1 preset row beside an S-DSP echo (see applyEchoRows).
  applyEchoRows();

  // 6. Playback & Polyphony
  const bool hasLoops = facts_.hasLoop || !facts_.loopRanges.empty();
  if (hasLoops) {
    loopBadge_->setText(QString::fromStdString(akseq::loc::tr("song.loop.enabled")));
    loopBadge_->setStyleSheet(QStringLiteral("color: %1;").arg(caution(theme_).name()));
    QStringList rangeLines;
    if (!facts_.loopRanges.empty()) {
      for (const SongFacts::LoopRangeFact& r : facts_.loopRanges) {
        rangeLines.push_back(QString::fromStdString(akseq::loc::tr(
            "song.loop.range",
            {{"start", formatMbt(r.startTick, facts_.ticksPerBeat, facts_.meterNumerator).toStdString()},
             {"end", formatMbt(r.endTick, facts_.ticksPerBeat, facts_.meterNumerator).toStdString()}})));
      }
    } else {
      rangeLines.push_back(QString::fromStdString(akseq::loc::tr(
          "song.loop.range",
          {{"start", formatMbt(facts_.loopStart, facts_.ticksPerBeat, facts_.meterNumerator).toStdString()},
           {"end", formatMbt(facts_.loopEnd, facts_.ticksPerBeat, facts_.meterNumerator).toStdString()}})));
    }
    loopRangeVal_->setText(rangeLines.join(QLatin1Char('\n')));
  } else {
    loopBadge_->setText(QString::fromStdString(akseq::loc::tr("song.loop.none")));
    loopBadge_->setStyleSheet(QStringLiteral("color: %1;").arg(theme_.textDim.name()));
    loopRangeVal_->setText(QStringLiteral("—"));
  }

  polyphonyVal_->setText(
      facts_.channelsBudget > 0
          ? QStringLiteral("%1 %2")
                .arg(facts_.channelsUsed)
                .arg(QString::fromStdString(akseq::loc::tr(
                    "song.channels.of", {{"count", std::to_string(facts_.channelsBudget)}})))
          : QString::number(facts_.channelsUsed));

  // THE CHANNEL-MODEL WORDS LAST, after every value is in: the user's 2026-11-12 point was that the N64 has
  // two hardware output channels and mixes in software, so this pane must not caption a software-channel
  // budget "Hardware channels allocated".
  applyChannelModelWords();
}

void SongPanel::applyChannelModelWords() {
  const bool software = facts_.softwareChannels;
  if (polyphonyRowLabel_ != nullptr) {
    polyphonyRowLabel_->setText(QString::fromStdString(
        akseq::loc::tr(software ? "song.row.polyphony.software" : "song.row.polyphony")));
  }
}

// THE S-DSP ECHO ROWS' CONTENT AND VISIBILITY, ONE PLACE.
//
// WHY IT IS ONE FUNCTION. The card carries two DIFFERENT hardware effects (docs/132 §2.6a): the PlayStation
// SPU's global reverb (a preset index) and the Super Famicom S-DSP's echo (a delay line with feedback, an
// output volume, a per-voice routing mask and an eight-tap FIR). A card that showed a preset number beside
// an echo delay line would be two machines in one pane, which is the defect class this project shipped once
// already when the pane named a PS1 preset for every SNES import. So the same call that fills the echo
// registers also decides which machine's rows are visible: the echo rows when the loaded document carries a
// present `Sequence::snesEcho`, the PS1 rows otherwise (and with no song, the PS1 rows, so an empty session
// looks as it always did).
//
// THE UNITS ARE THE REGISTERS', because both consumers (the Player and the `.spc` writers) want the register
// value: EDL is the delay in 16 ms units, EFB is a SIGNED 8-bit amount (0xA6 = -90, negative = attenuation),
// EVOL is 0..127, EON is a bit per voice. EDL is shown with its equivalent delay as well - "15" alone does not
// say 240 ms - and the FIR is either the flat curve (the S-DSP's NULL filter, `7F 00 ... 00`) or the eight
// signed bytes.
void SongPanel::applyEchoRows() {
  const bool show = facts_.loaded && effectIsSnes_ && facts_.snesEcho.present;
  // The PS1-only preset row is hidden when displaying the S-DSP echo registers.
  if (reverbPresetRow_ != nullptr) reverbPresetRow_->setVisible(!show);
  QWidget* const echoRows[] = {echoEnabledRow_, echoDelayRow_, echoFeedbackRow_, echoVolumeRow_,
                               echoRoutingRow_, echoFirRow_,   echoSourceRow_};
  for (QWidget* row : echoRows) {
    if (row != nullptr) row->setVisible(show);
  }
  if (!show) return;

  const auto& echo = facts_.snesEcho;
  if (echoEnabledVal_ != nullptr) {
    echoEnabledVal_->setText(QString::fromStdString(
        akseq::loc::tr(echo.enabled ? "instrument.switch.on" : "instrument.switch.off")));
    echoEnabledVal_->setStyleSheet(QStringLiteral("color: %1;")
                                       .arg(echo.enabled ? positive(theme_).name() : theme_.textDim.name()));
  }
  if (echoDelayVal_ != nullptr) {
    // THE EDL ROW HAD NO VALUE (2026-10-25 audit round): the seven N-SPC echo rows were created and the
    // six other values were filled, but this one was left blank — the card showed "Delay (EDL) / EDL x
    // 16 ms" with an empty value column while the line above it already computed "2 x 16 ms = 32 ms".
    // Show the raw 4-bit register and its millisecond equivalent, the same wording the PSX reverb card
    // uses for this register.
    const int edl = static_cast<int>(echo.delay & 0x0F);
    echoDelayVal_->setText(QString::fromStdString(akseq::loc::tr(
        "song.value.reverb.echoDelay", {{"edl", std::to_string(edl)}, {"ms", std::to_string(edl * 16)}})));
  }
  if (echoFeedbackVal_ != nullptr) {
    // EFB IS A SIGNED 8-BIT REGISTER (S-DSP): 0xA6 is -90, not 38. Masking bit 7 away (the earlier `& 0x7F`)
    // read the hardware's attenuation as a positive feedback amount, which is what the Mesen-confirmed register
    // map correction (nspc-decode, 2026-10-25) exists to stop. The model stores the raw byte; show its
    // two's-complement value, which is the number the hardware register holds.
    echoFeedbackVal_->setText(
        QString::number(static_cast<int>(static_cast<std::int8_t>(echo.feedback))));
  }
  if (echoVolumeVal_ != nullptr) {
    echoVolumeVal_->setText(QString::number(static_cast<int>(echo.volume & 0x7F)));
  }
  if (echoRoutingVal_ != nullptr) {
    // The EON register, and the voices it names: "0x7F" alone does not say which channels feed the echo, and
    // the register IS a voice mask (bit v routes voice v).
    QString voices;
    for (int voice = 0; voice < 8; ++voice) {
      if ((echo.routingMask & (1u << voice)) == 0) continue;
      if (!voices.isEmpty()) voices += QStringLiteral(",");
      voices += QString::number(voice + 1);
    }
    if (voices.isEmpty()) voices = QStringLiteral("-");
    echoRoutingVal_->setText(QStringLiteral("0x") +
                             QString::number(static_cast<uint>(echo.routingMask), 16)
                                 .rightJustified(2, QLatin1Char('0'))
                                 .toUpper() +
                             QStringLiteral(" (") + voices + QStringLiteral(")"));
  }
  if (echoFirVal_ != nullptr) {
    // THE FLAT CURVE IS THE NULL FILTER: seven zeros and 0x7F, the S-DSP's own "all-pass free" setting.
    constexpr std::array<std::uint8_t, 8> kFlat = {0x7F, 0, 0, 0, 0, 0, 0, 0};
    if (echo.fir == kFlat) {
      echoFirVal_->setText(
          QString::fromStdString(akseq::loc::tr("song.value.reverb.echoFirFlat")));
    } else {
      QString text;
      for (std::size_t i = 0; i < echo.fir.size(); ++i) {
        if (i != 0) text += QLatin1Char(' ');
        text += QString::number(static_cast<int>(echo.fir[i]), 16)
                    .rightJustified(2, QLatin1Char('0'))
                    .toUpper();
      }
      echoFirVal_->setText(text);
    }
  }
  if (echoSourceVal_ != nullptr) {
    // The state's provenance is an UNTRANSLATED diagnostic (docs/132 §2.6a): it names the profile and the
    // registers it was read from, and the tree keeps format diagnostics out of the catalogues.
    echoSourceVal_->setText(QString::fromStdString(echo.source));
  }
}

void SongPanel::setEffectName(const QString& name, bool superFamicom) {
  effectName_ = name;
  effectIsSnes_ = superFamicom;
  applyEffectNameLabels();
  // THE CARD'S BODY FOLLOWS THE FAMILY TOO, NOT JUST ITS WORDS. `applyEffectNameLabels` re-words the
  // title and the row labels, but the branch in `refresh()` that fills the VALUES (a PS1 preset button
  // vs the echo registers) and the visibility decision in `applyEchoRows()` both read `effectIsSnes_`
  // at refresh time. The shell refreshes the pane BEFORE it pushes the output target
  // (`onDriverChange`: refreshSongPanel, then pushOutputTargetToDisplays -> applyEffectNamesToUi), so
  // the values were computed with the PREVIOUS family and only the title changed: an SMRPG song
  // switched to FF7 output kept its S-DSP echo rows under a card now titled "Reverb" (the user's
  // 2026-11-07 report). Re-running refresh() re-derives the whole card from the facts and the new
  // family; the unloaded branch is handled and there is no recursion (refresh never calls this).
  refresh();
}

QString SongPanel::effectCardReport() const {
  return QStringLiteral("title='%1' preset='%2' delay='%3' buffer='%4' mode='%5'")
      .arg(reverbEffectBadge_ != nullptr ? reverbEffectBadge_->text() : QStringLiteral("?"))
      .arg(reverbButton_ != nullptr ? reverbButton_->text() : QStringLiteral("?"))
      .arg(reverbDelayVal_ != nullptr ? reverbDelayVal_->text() : QStringLiteral("?"))
      .arg(lastReverbBufferText_.isEmpty() ? QStringLiteral("?") : lastReverbBufferText_)
      .arg(reverbModeLabel_ != nullptr ? reverbModeLabel_->text() : QStringLiteral("?"));
}

void SongPanel::applyEffectNameLabels() {
  if (reverbEffectBadge_ != nullptr) {
    reverbEffectBadge_->setText(QString::fromStdString(
        akseq::loc::tr(effectIsSnes_ ? "song.card.reverb.titleEcho" : "song.card.reverb.titleReverb")));
  }
  if (reverbPresetLabel_ != nullptr) {
    reverbPresetLabel_->setText(QString::fromStdString(akseq::loc::tr(
        "song.row.reverb.preset", {{"effect", effectName_.toStdString()}})));
  }
  if (reverbDelayLabel_ != nullptr) {
    reverbDelayLabel_->setText(QString::fromStdString(akseq::loc::tr(
        "song.row.reverb.delay", {{"effect", effectName_.toStdString()}})));
  }
  if (reverbModeLabel_ != nullptr) {
    // NOT THE SAME UNIT with two words: the PlayStation SPU's effect is a global reverb network; the
    // Super Famicom's is the S-DSP's echo delay line. The row's sentence says which machine is doing it.
    reverbModeLabel_->setText(QString::fromStdString(akseq::loc::tr(
        effectIsSnes_ ? "song.value.reverb.modeSnes" : "song.value.reverb.modePs1",
        {{"effect", effectName_.toStdString()}})));
  }
  if (reverbButton_ != nullptr) {
    reverbButton_->setToolTip(QString::fromStdString(
        akseq::loc::tr("reverb.hint", {{"effect", effectName_.toStdString()}})));
  }
}

void SongPanel::openImportNotesDialog() {
  const QStringList notes = splitImportNoteLines(facts_.importNote);
  if (notes.isEmpty()) return;
  const QString summary =
      QString::fromStdString(akseq::loc::tr(classifyImportNote(facts_.importNote)));
  ImportNotesDialog dialog(theme_, summary, notes, facts_.importNote, this);
  dialog.exec();
}

void SongPanel::retranslate() {
  for (QLabel* label : findChildren<QLabel*>()) {
    const QVariant key = label->property("locKey");
    if (!key.isValid()) continue;
    label->setText(QString::fromStdString(akseq::loc::tr(key.toString().toStdString())));
  }
  // AFTER the catalog walk, so the hardware's word is not overwritten by the format's: the card title and the
  // rows that carry the effect's name are owned by `applyEffectNameLabels`, not by a locale key.
  applyEffectNameLabels();
  refresh();
}

// The pop-up driver menu that used to live here is gone with the dropdown: the choice is now a modal the
// shell owns (`driver_change_dialog.h`), which is the same shape as New Song and offers only drivers this
// build can actually play.

QString SongPanel::summary() const {
  const QString counts =
      QStringLiteral("loaded=%1 driver=%2 currentDriver=%3 tracks=%4 notes=%5 channels=%6/%7")
          .arg(facts_.loaded ? 1 : 0)
          .arg(facts_.driverId.isEmpty() ? QStringLiteral("-") : facts_.driverId)
          .arg(facts_.currentDriverId.isEmpty() ? QStringLiteral("-") : facts_.currentDriverId)
          .arg(facts_.trackCount)
          .arg(facts_.noteCount)
          .arg(facts_.channelsUsed)
          .arg(facts_.channelsBudget);
  // THE CENTRAL FORMAT AS RENDERED (docs/189 item A/B): the counts the hub row shows, so a check can prove the pane is
  // reading the session carrier rather than only that the carrier exists.
  const QString hub = QStringLiteral(" hubProjected=%1 hubTracks=%2 hubNotes=%3 hubGaps=%4")
                          .arg(facts_.hubProjected ? 1 : 0)
                          .arg(facts_.hubTracks)
                          .arg(facts_.hubNotes)
                          .arg(facts_.hubGaps);
  // THE CHIP BADGE AS RENDERED. `--report`/`--selftest-ui` read this line, and the chip is the one row that
  // must not disagree with the hardware the budget belongs to: a PS2 song badged "PS1 SPU" is the defect
  // plan 122 §122.2.6's "PS2 chip label" exists to prevent. Read from the LABEL, not from the driver id, so
  // a missing branch in setFacts shows up here as the wrong word.
  const QString chip =
      QStringLiteral(" chip=\"%1\" arch=\"%2\"")
          .arg(lastChipBadgeText_)
          .arg(driverArchBadge_ != nullptr ? driverArchBadge_->text() : QStringLiteral("-"));
  // TEN VALUES, CHAINED IN TWO CALLS ON PURPOSE: a single `.arg(a…j)` cannot serve `%10` — Qt resolves the
  // lowest placeholder first and `%1` is a prefix of `%10`, which is the classic way to print a number in the
  // wrong slot. Splitting keeps every placeholder unambiguous.
  const QString memory =
      QStringLiteral(" aramKiB=%1/%2 songSamplesKiB=%3 libraryKiB=%4 driverKiB=%5 opcodesKiB=%6 echoKiB=%7 "
                     "songArt=%8 bankArt=%9")
          .arg(kib(facts_.aramUsedBytes))
          .arg(kib(facts_.aramTotalBytes))
          .arg(kib(facts_.aramSamplesBytes))
          .arg(kib(facts_.aramLibraryBytes))
          .arg(kib(facts_.aramDriverBytes))
          .arg(kib(facts_.aramOpcodesBytes))
          .arg(kib(facts_.aramEchoBytes))
          .arg(facts_.aramSongArticulations)
          .arg(facts_.aramBankArticulations) +
      QStringLiteral(" unmappedPrograms=%1").arg(facts_.aramUnmappedPrograms);
  // THE N64 REVERB'S RENDERED NUMBERS ride in the readback too (user report 2026-11-12: the delay/buffer
  // rows were dashes). Rows, not facts: the strings below are what `setFacts` actually put on the labels.
  const QString reverb =
      facts_.n64ReverbText.isEmpty()
          ? QStringLiteral(" reverbType=%1").arg(facts_.reverbType)
          : QStringLiteral(" reverbType=%1 n64Reverb=\"%2\" n64Delay=\"%3\" n64Buffer=\"%4\"")
                .arg(facts_.reverbType)
                .arg(facts_.n64ReverbText, facts_.n64ReverbDelayText, facts_.n64ReverbBufferText);
  const QString channelWord =
      QStringLiteral(" channelWord=\"%1\"")
          .arg(QString::fromStdString(akseq::loc::tr(
              facts_.softwareChannels ? "song.kpi.tracks.sub.software" : "song.kpi.tracks.sub")));
  const QString playback =
      QStringLiteral(" playbackEngine=\"%1\" playbackDeclaredEngine=\"%2\" playbackFallback=%3")
          .arg(facts_.playbackEngine, facts_.playbackDeclaredEngine)
          .arg(facts_.playbackFallback ? 1 : 0);
  const QString memoryOwner = facts_.aramBudgetOwner.isEmpty()
                                  ? QString()
                                  : QStringLiteral("(%1)").arg(facts_.aramBudgetOwner);
  const QString memoryCard =
      QStringLiteral(" memoryTitle=\"%1\" memoryOwner=\"%2\"")
          .arg(aramCardTitle_ != nullptr ? aramCardTitle_->text() : QString())
          .arg(memoryOwner);
  const QString derived =
      QStringLiteral(" lengthSeconds=%1 bpm=%2 loop=%3 dirty=%4 title=\"%5\"")
          .arg(QString::number(facts_.lengthSeconds, 'f', 2))
          .arg(QString::number(facts_.bpm, 'f', 2))
          .arg(facts_.hasLoop ? QStringLiteral("%1..%2").arg(facts_.loopStart).arg(facts_.loopEnd)
                              : QStringLiteral("-"))
          .arg(facts_.dirty ? 1 : 0)
          .arg(facts_.title) +
      channelWord;
  // ---- THE IMPORT NOTE, REPORTED BY ITS RENDERED STATE RATHER THAN BY ITS MODEL ---------------------
  //
  // `--report` is how a script reads this pane, and for the import note the question is not "was the
  // string set" but "would a user SEE it" -- a row whose widget is hidden, or whose text was set into a
  // label the layout never shows, is invisible in exactly the way this row exists to prevent. So the
  // report prints BOTH facts: the word count of the text and whether the row widget is VISIBLE right now
  // (`isVisibleTo`, which accounts for every ancestor and not just this widget's own flag).
  //
  // Measured through this line: importing `116 The Phantom Train` (whose tracks all stop at an `$FC`)
  // reports importNoteWords=31 importNoteVisible=1, while `316 The Prelude` (which terminates) reports
  // importNoteWords=0 importNoteVisible=0. Before the row existed the count was 0 for both.
  const QString importNote =
      QStringLiteral(" importNoteWords=%1 importNoteVisible=%2")
          .arg(facts_.importNote.isEmpty()
                   ? 0
                   : facts_.importNote.split(QLatin1Char(' '), Qt::SkipEmptyParts).size())
          .arg((importNoteRow_ != nullptr && importNoteRow_->isVisibleTo(const_cast<SongPanel*>(this)))
                   ? 1
                   : 0);
  return counts + hub + chip + memory + playback + memoryCard + reverb + derived + importNote;
}

}  // namespace akseq::ui
