#include <QSettings>
#include "song_panel.h"

#include "akseq/config/driver.h"
#include "akseq/chip/spu2_reverb.h"  // the measured FFX SPU2 room the DSP card names for an ffx song
#include "akseq/driver/driver.h"  // driverSupportsReverb: the reverb-hardware law by output driver
#include "akseq/codec/snes/akao_snes_v1.h"
#include "akseq/loc/loc.h"
#include "aram_pane.h"

#include <QComboBox>
#include <QFont>
#include <QFrame>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QPainter>
#include <QPainterPath>
#include <QPushButton>
#include <QScrollArea>
#include <QSizePolicy>
#include <QVBoxLayout>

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
                          std::string_view hintKey = {}, QLabel** labelOut = nullptr) {
  auto* row = new QWidget();
  auto* rowLayout = new QHBoxLayout(row);
  rowLayout->setContentsMargins(0, 7, 0, 7);
  rowLayout->setSpacing(12);

  auto* labelCol = new QVBoxLayout();
  labelCol->setContentsMargins(0, 0, 0, 0);
  labelCol->setSpacing(2);

  auto* label = new QLabel(row);
  label->setObjectName(QStringLiteral("songRowLabel"));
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
  rowLayout->addWidget(valueWidget, 0, Qt::AlignRight | Qt::AlignVCenter);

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
  // 1. HERO HEADER CARD: Song Identity, Source Provenance & Architecture Badges
  // =============================================================================================
  heroCard_ = new QFrame(contentWidget_);
  heroCard_->setObjectName(QStringLiteral("songHeroCard"));
  auto* heroLayout = new QHBoxLayout(heroCard_);
  heroLayout->setContentsMargins(22, 18, 22, 18);
  heroLayout->setSpacing(18);

  // Title & Metadata
  auto* titleGroup = new QVBoxLayout();
  titleGroup->setContentsMargins(0, 0, 0, 0);
  titleGroup->setSpacing(4);

  heroTitle_ = new QLabel(heroCard_);
  heroTitle_->setObjectName(QStringLiteral("songHeroTitle"));
  heroTitle_->setTextInteractionFlags(Qt::TextSelectableByMouse);
  titleGroup->addWidget(heroTitle_);

  auto* subRow = new QHBoxLayout();
  subRow->setContentsMargins(0, 0, 0, 0);
  subRow->setSpacing(8);

  auto* srcLabel = new QLabel(heroCard_);
  srcLabel->setObjectName(QStringLiteral("songDim"));
  markLabel(srcLabel, "song.filename");
  subRow->addWidget(srcLabel);

  heroFileName_ = new QLabel(heroCard_);
  heroFileName_->setObjectName(QStringLiteral("songHeroFileName"));
  heroFileName_->setTextInteractionFlags(Qt::TextSelectableByMouse);
  subRow->addWidget(heroFileName_);

  auto* dotSep = new QLabel(QStringLiteral("•"), heroCard_);
  dotSep->setObjectName(QStringLiteral("songFaint"));
  subRow->addWidget(dotSep);

  auto* bnkLabel = new QLabel(heroCard_);
  bnkLabel->setObjectName(QStringLiteral("songDim"));
  markLabel(bnkLabel, "song.bank");
  subRow->addWidget(bnkLabel);

  heroBankName_ = new QLabel(heroCard_);
  heroBankName_->setObjectName(QStringLiteral("songHeroBankName"));
  heroBankName_->setTextInteractionFlags(Qt::TextSelectableByMouse);
  subRow->addWidget(heroBankName_);

  subRow->addStretch(1);
  titleGroup->addLayout(subRow);
  heroLayout->addLayout(titleGroup, 1);

  // Badges
  auto* badgesCol = new QHBoxLayout();
  badgesCol->setContentsMargins(0, 0, 0, 0);
  badgesCol->setSpacing(8);
  badgesCol->setAlignment(Qt::AlignRight | Qt::AlignVCenter);

  heroVersionBadge_ = new QLabel(heroCard_);
  heroVersionBadge_->setObjectName(QStringLiteral("songBadgeAccent"));
  badgesCol->addWidget(heroVersionBadge_);

  heroSystemBadge_ = new QLabel(heroCard_);
  heroSystemBadge_->setObjectName(QStringLiteral("songBadgeGreen"));
  badgesCol->addWidget(heroSystemBadge_);

  heroStatusBadge_ = new QLabel(heroCard_);
  heroStatusBadge_->setObjectName(QStringLiteral("songBadgeDim"));
  badgesCol->addWidget(heroStatusBadge_);

  heroLayout->addLayout(badgesCol);
  mainCol->addWidget(heroCard_);

  // =============================================================================================
  // 2. KPI METRIC TILES: 4 high-impact metric cards
  // =============================================================================================
  auto* kpiRow = new QHBoxLayout();
  kpiRow->setContentsMargins(0, 0, 0, 0);
  kpiRow->setSpacing(14);

  auto makeKpiTile = [this, kpiRow](std::string_view captionKey, QLabel** valOut, QLabel** unitOut,
                                    std::string_view subKey) -> QFrame* {
    auto* tile = new QFrame(contentWidget_);
    tile->setObjectName(QStringLiteral("songKpiCard"));
    auto* tileLayout = new QVBoxLayout(tile);
    tileLayout->setContentsMargins(16, 14, 16, 14);
    tileLayout->setSpacing(4);

    auto* caption = new QLabel(QString::fromStdString(akseq::loc::tr(captionKey)), tile);
    caption->setObjectName(QStringLiteral("songKpiCaption"));
    markLabel(caption, captionKey);
    tileLayout->addWidget(caption);

    auto* valRow = new QHBoxLayout();
    valRow->setContentsMargins(0, 0, 0, 0);
    valRow->setSpacing(6);

    auto* val = new QLabel(tile);
    val->setObjectName(QStringLiteral("songKpiValue"));
    val->setTextInteractionFlags(Qt::TextSelectableByMouse);
    valRow->addWidget(val);
    *valOut = val;

    if (unitOut != nullptr) {
      auto* unit = new QLabel(tile);
      unit->setObjectName(QStringLiteral("songKpiUnit"));
      valRow->addWidget(unit, 0, Qt::AlignBaseline);
      *unitOut = unit;
    }

    valRow->addStretch(1);
    tileLayout->addLayout(valRow);

    auto* sub = new QLabel(QString::fromStdString(akseq::loc::tr(subKey)), tile);
    sub->setObjectName(QStringLiteral("songKpiSub"));
    markLabel(sub, subKey);
    tileLayout->addWidget(sub);

    kpiRow->addWidget(tile, 1);
    return tile;
  };

  makeKpiTile("song.section.timing", &kpiLengthValue_, &kpiLengthUnit_, "song.kpi.length.sub");
  // THE CAPTION IS A CAPTION, NOT A VALUE TEMPLATE. `transport.bpm` is "{value} bpm" - a string with a
  // placeholder for a formatted number - so using it as the tile's static caption printed the literal
  // "{value} bpm" above the value the code sets separately (`kpiTempoValue_->setText(number)`). The
  // catalog's plain-text tempo caption is the right key, and it already exists.
  makeKpiTile("insert.tempo.bpm", &kpiTempoValue_, &kpiTempoUnit_, "song.kpi.tempo.sub");
  if (QFrame* tracksTile =
          makeKpiTile("driver.score.tracks", &kpiTracksValue_, nullptr, "song.kpi.tracks.sub")) {
    kpiTracksSub_ = tracksTile->findChild<QLabel*>(QStringLiteral("songKpiSub"));
  }
  makeKpiTile("song.tracks", &kpiNotesValue_, nullptr, "song.kpi.notes.sub");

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
  aramStatusBadge_ = new QLabel(contentWidget_);
  aramStatusBadge_->setObjectName(QStringLiteral("songBadgeGreen"));
  QWidget* aramBadgePtr = aramStatusBadge_;
  // NO TITLE KEY: the title names the budget's CHIP (filled by `refresh`), so a keyed caption would be
  // re-resolved to the generic word on a language switch and lose the machine's name.
  aramCard_ = createCardFrame(contentWidget_, std::string_view(), &aramBadgePtr, &aramCardTitle_);
  // The heading's own hint: the badge next to it is the fit sentence, and "which memory" is the question a
  // bare "WITHIN BUDGET" cannot answer.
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
  // WHOSE BUDGET, filled on every refresh from the driver the figures came from. The row above the meter is
  // the only place a reader can learn that the total belongs to the Super Famicom rather than to the
  // PlayStation the Songs tab names as the session driver.
  aramBudgetOwnerVal_ = new QLabel(aramBody);
  aramBudgetOwnerVal_->setObjectName(QStringLiteral("songRowHint"));
  budgetRow->addWidget(aramBudgetOwnerVal_);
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
  addCardDetailRow(driverBodyLayout, "song.row.driverArch", driverAkaoVer_,
                   "song.row.driverArch.hint");

  // ---- THE IMPORT NOTE: WHAT THE SONG DOES NOT CONTAIN --------------------------------------------
  //
  // WHY THIS ROW EXISTS. A source can hold music the sequence ALONE cannot decide, and the app has to say
  // so where the user looks rather than only in a diagnostic list. The case that forced it is FF6's
  // `$FC CpuControlledJump`: the handler reads a real destination from the sequence and jumps only if a
  // bit in `dp $DD` is set -- a cell the GAME CPU writes and the sequence never contains. THE CONSEQUENCE
  // IS MUSICAL, not technical: `Dancing Mad` gates a first region and then a second, so the app must never
  // present that song as one song with one loop, and `116 The Phantom Train` loses the music after its
  // gate entirely. docs/51 measures both.
  //
  // BEFORE THIS ROW the information existed only in `Sequence::diagnostics`, which was printed by the
  // headless check and by NOTHING a user sees -- so the truncation was invisible in the running app. That
  // is the same shape as the FF3 volume decay docs/11 records, where a note reached no surface for weeks
  // while every test was green.
  //
  // IT IS HIDDEN WHEN THERE IS NOTHING TO SAY, so a song with a complete import is unchanged: an empty
  // label would still take a row's height and read as a blank field.
  importNote_ = new QLabel(driverBody);
  importNote_->setObjectName(QStringLiteral("songMonoValue"));
  importNote_->setWordWrap(true);
  importNote_->setTextInteractionFlags(Qt::TextSelectableByMouse);
  importNoteRow_ = addCardDetailRow(driverBodyLayout, "song.importNote", importNote_,
                                    "song.importNote.hint");
  importNote_->setVisible(false);
  if (importNoteRow_ != nullptr) {
    importNoteRow_->setVisible(false);
  }

  // ---- THE CENTRAL FORMAT (docs/189 item A/B) ------------------------------------------------------
  //
  // The migration's whole claim is that ONE neutral document sits between the inputs and the outputs; this row is where
  // a user can see it, per song: "projected: N tracks, M notes" for a family the hub covers, or a refusal BY NAME for
  // one it does not (Lufia today). The English diagnostic report - the projection gaps and the selected output
  // driver's fidelity ledger - rides on the tooltip, exactly like the import note, and the row disappears when the
  // session has no hub at all.
  hub_ = new QLabel(driverBody);
  hub_->setObjectName(QStringLiteral("songMonoValue"));
  hub_->setWordWrap(true);
  hub_->setTextInteractionFlags(Qt::TextSelectableByMouse);
  hubRow_ = addCardDetailRow(driverBodyLayout, "song.hub", hub_, "song.hub.hint");
  hub_->setVisible(false);
  if (hubRow_ != nullptr) {
    hubRow_->setVisible(false);
  }

  // Channel allocation rule
  auto* allocRule = new QLabel(QString::fromStdString(akseq::loc::tr("song.value.allocRule.direct")),
                               driverBody);
  allocRule->setObjectName(QStringLiteral("songMonoValue"));
  addCardDetailRow(driverBodyLayout, "song.row.allocRule", allocRule, "song.row.allocRule.hint");

  driverCard_->layout()->addWidget(driverBody);
  leftCol->addWidget(driverCard_);
  leftCol->addStretch(1);

  // ---------------------------------------------------------------------------------------------
  // Card C: DSP Reverb & Echo (Right Column)
  // ---------------------------------------------------------------------------------------------
  // THE CARD'S WORD FOLLOWS THE RUNNING HARDWARE, so the title is NOT given a catalog key here: a keyed
  // label is re-resolved by `retranslate()` from the format's word, which would overwrite the session's
  // (Reverb on PS1, Echo on SNES). `setEffectName`/`applyEffectNameLabels` own this label instead.
  auto* dspBadge = new QLabel(QString::fromStdString(akseq::loc::tr("song.card.reverb.badge")),
                              contentWidget_);
  dspBadge->setObjectName(QStringLiteral("songBadgeDim"));
  markLabel(dspBadge, "song.card.reverb.badge");
  QWidget* dspBadgePtr = dspBadge;
  reverbCardTitle_ = nullptr;
  // NO TITLE KEY: the card's word follows the RUNNING hardware (Reverb on PS1, Echo on SNES) and is owned
  // by `applyEffectNameLabels`, so a keyed caption would be re-resolved to a fixed word on a switch.
  reverbCard_ = createCardFrame(contentWidget_, std::string_view(), &dspBadgePtr, &reverbCardTitle_);
  // NAMED FOR THE HEADLESS READBACK (`effectCardReport`), and because a card whose title is re-worded from
  // the running driver is exactly the kind of label a check has to be able to find.
  if (reverbCardTitle_ != nullptr) reverbCardTitle_->setObjectName(QStringLiteral("songReverbCardTitle"));

  auto* reverbBody = new QWidget(reverbCard_);
  auto* reverbBodyLayout = new QVBoxLayout(reverbBody);
  reverbBodyLayout->setContentsMargins(18, 14, 18, 14);
  reverbBodyLayout->setSpacing(4);

  reverbButton_ = new QPushButton(reverbBody);
  reverbButton_->setObjectName(QStringLiteral("songReverbButton"));
  reverbButton_->setCursor(Qt::PointingHandCursor);
  connect(reverbButton_, &QPushButton::clicked, this, &SongPanel::reverbRequested);

  // The two effect rows' captions are worded from the running hardware's own name (set by
  // `applyEffectNameLabels`), so they pass NO caption key and are not marked for the catalog walk.
  reverbPresetRow_ = addCardDetailRow(reverbBodyLayout, "", reverbButton_, "song.row.reverb.preset.hint",
                                      &reverbPresetLabel_);
  if (reverbPresetLabel_ != nullptr) {
    reverbPresetLabel_->setObjectName(QStringLiteral("songReverbPresetLabel"));
  }

  reverbDelayVal_ = new QLabel(reverbBody);
  reverbDelayVal_->setObjectName(QStringLiteral("songMonoValue"));
  reverbDelayVal_->setTextInteractionFlags(Qt::TextSelectableByMouse);
  addCardDetailRow(reverbBodyLayout, "", reverbDelayVal_, std::string_view(), &reverbDelayLabel_);

  reverbBufferVal_ = new QLabel(reverbBody);
  reverbBufferVal_->setObjectName(QStringLiteral("songMonoValue"));
  reverbBufferVal_->setTextInteractionFlags(Qt::TextSelectableByMouse);
  reverbBufferRow_ = addCardDetailRow(reverbBodyLayout, "song.row.reverb.buffer", reverbBufferVal_);

  reverbModeLabel_ = new QLabel(reverbBody);
  reverbModeLabel_->setObjectName(QStringLiteral("songMonoValue"));
  addCardDetailRow(reverbBodyLayout, "song.row.reverb.mode", reverbModeLabel_);

  // THE S-DSP ECHO DETAILS (the user's audit, 2026-10-25: "no echo being used. We need to support the echo
  // it has and put the details in the Song Info menu"). The S-DSP's echo is a delay line with feedback, an
  // output volume, a per-voice routing mask and an eight-tap FIR - a different object from the PS1 preset
  // above (docs/132 §2.6a), so its registers get their own rows. `applyEchoRows()` shows them only when the
  // loaded document carries a present `Sequence::snesEcho`, and hides the two PS1-only rows at the same
  // time; a card can therefore never show a PlayStation preset beside an echo delay line.
  const auto makeEchoValue = [reverbBody]() {
    auto* value = new QLabel(reverbBody);
    value->setObjectName(QStringLiteral("songMonoValue"));
    value->setTextInteractionFlags(Qt::TextSelectableByMouse);
    return value;
  };
  echoEnabledVal_ = makeEchoValue();
  echoEnabledRow_ = addCardDetailRow(reverbBodyLayout, "song.row.reverb.echoEnabled", echoEnabledVal_,
                                     "song.row.reverb.echoEnabled.hint");
  echoDelayVal_ = makeEchoValue();
  echoDelayRow_ = addCardDetailRow(reverbBodyLayout, "song.row.reverb.echoDelay", echoDelayVal_,
                                   "song.row.reverb.echoDelay.hint");
  echoFeedbackVal_ = makeEchoValue();
  echoFeedbackRow_ = addCardDetailRow(reverbBodyLayout, "song.row.reverb.echoFeedback", echoFeedbackVal_,
                                      "song.row.reverb.echoFeedback.hint");
  echoVolumeVal_ = makeEchoValue();
  echoVolumeRow_ = addCardDetailRow(reverbBodyLayout, "song.row.reverb.echoVolume", echoVolumeVal_,
                                    "song.row.reverb.echoVolume.hint");
  echoRoutingVal_ = makeEchoValue();
  echoRoutingRow_ = addCardDetailRow(reverbBodyLayout, "song.row.reverb.echoRouting", echoRoutingVal_,
                                     "song.row.reverb.echoRouting.hint");
  echoFirVal_ = makeEchoValue();
  echoFirRow_ = addCardDetailRow(reverbBodyLayout, "song.row.reverb.echoFir", echoFirVal_,
                                 "song.row.reverb.echoFir.hint");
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
  loopRangeVal_->setTextInteractionFlags(Qt::TextSelectableByMouse);
  addCardDetailRow(loopBodyLayout, "song.row.loopRange", loopRangeVal_);

  polyphonyVal_ = new QLabel(loopBody);
  polyphonyVal_->setObjectName(QStringLiteral("songMonoValue"));
  polyphonyVal_->setTextInteractionFlags(Qt::TextSelectableByMouse);
  addCardDetailRow(loopBodyLayout, "song.row.polyphony", polyphonyVal_, {}, &polyphonyRowLabel_);

  docStateVal_ = new QLabel(loopBody);
  docStateVal_->setObjectName(QStringLiteral("songMonoValue"));
  addCardDetailRow(loopBodyLayout, "song.row.docState", docStateVal_);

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
      "QPushButton#songReverbButton, QPushButton#songChangeButton { background: %4; color: %6;"
      " border: 1px solid %3; border-radius: 4px; padding: 6px 14px; font-size: " AKSEQ_QSS_PX_12 "; font-weight: 600; }"
      "QPushButton#songReverbButton:hover, QPushButton#songChangeButton:hover { background: %13;"
      " border-color: %5; color: %15; }"
      "QPushButton#songReverbButton:pressed, QPushButton#songChangeButton:pressed { background: %14; }"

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
    heroFileName_->setText(QStringLiteral("—"));
    heroBankName_->setText(QStringLiteral("—"));
    heroVersionBadge_->setText(QString());
    heroSystemBadge_->setText(QString());
    heroStatusBadge_->setText(QString());
    kpiLengthValue_->setText(QStringLiteral("0:00"));
    kpiTempoValue_->setText(QStringLiteral("0.00"));
    kpiTracksValue_->setText(QStringLiteral("0"));
    kpiNotesValue_->setText(QStringLiteral("0"));
    driverAkaoVer_->setText(QStringLiteral("—"));
    // A SESSION FACT, SO IT SURVIVES HAVING NO SONG: the row keeps naming the driver in force rather than
    // blanking to a dash, which is also what keeps the Change modal reachable from an empty session.
    updateCurrentDriverRow();
    aramStatusBadge_->setText(QString());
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
    reverbBufferVal_->setText(QStringLiteral("—"));
    // WITH NO SONG there is no echo state either: the S-DSP rows hide and the PS1-only rows come back, so an
    // empty session's card is the shape it always had.
    applyEchoRows();
    loopBadge_->setText(QStringLiteral("—"));
    loopRangeVal_->setText(QStringLiteral("—"));
    polyphonyVal_->setText(QStringLiteral("0"));
    docStateVal_->setText(QStringLiteral("—"));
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
  heroTitle_->setText(facts_.title.isEmpty()
                          ? QString::fromStdString(akseq::loc::tr("song.title.untitled"))
                          : facts_.title);
  heroFileName_->setText(facts_.fileName.isEmpty() ? QStringLiteral("—") : facts_.fileName);
  heroBankName_->setText(facts_.bankName.isEmpty() ? QStringLiteral("—") : facts_.bankName);

  // THE BADGE NAMES THE GENERATION, FROM THE REGISTRY, AND THE PREFIX IS PART OF THE NAME.
  //
  // It used to have a second branch here that hardcoded "SNES AKAO V1/V3/V4" per driver id, because the
  // registry carried `AkaoVersion::Unknown` for the SNES line and the badge had to say something true.
  // The user, 2026-10-14: "The akao version field needs to be updated for FF1/2/3/4/5/6/7." Every driver
  // now has its real generation, so that branch is gone and this one reads it — which also removes the
  // way it could disagree with the codec, the tests and the docs.
  //
  // `akaoVersionDisplayName` is the single place the "AKAO " prefix lives, so the badge and the Driver
  // Architecture row below it cannot disagree about how a generation is written.
  if (knownDriver && driver->akaoVersion != akseq::config::AkaoVersion::Unknown) {
    heroVersionBadge_->setText(
        QString::fromLatin1(akseq::config::akaoVersionDisplayName(driver->akaoVersion)));
    heroVersionBadge_->show();
  } else {
    heroVersionBadge_->hide();
  }

  // THE CHIP THE BADGES NAME, FROM THE REGISTRY'S ONE CHIP LAW (`driverChipLabel`), NOT AN ID LIST.
  // The branch used to test `driverId == "ff4" || "ff5" || "ff6"` — an id list over the OUTPUT driver's
  // chip — so a Suzuki or N-SPC song (ids outside that list) fell through and badged "PS1 SPU /
  // PlayStation 1" over S-DSP music, the same defect class the FFX branch below exists for. The chip
  // law keys off the driver row itself (aramBytes under 512 KiB = SNES/SFC, SquarePs2 = PS2), the same
  // rule the ARAM card's title and the effect vocabulary already follow, so the badges cannot disagree
  // with either.
  const std::string chipLabel =
      knownDriver ? std::string(akseq::config::driverChipLabel(*driver)) : std::string();
  if (chipLabel == "SNES/SFC") {
    heroSystemBadge_->setText(QString::fromStdString(akseq::loc::tr("song.badge.snes")));
    driverArchBadge_->setText(QString::fromStdString(akseq::loc::tr("song.arch.snes")));
  } else if (chipLabel == "PS2") {
    // THE PS2 IS ITS OWN CHIP, not a PS1 with more memory. The user's plan §122.2.6 asks for a "PS2
    // chip label"; before this branch every non-SNES song badged "PS1 SPU", so an FFX import showed
    // PlayStation 1 hardware beside the SPU2's 2 MB sample budget.
    heroSystemBadge_->setText(QString::fromStdString(akseq::loc::tr("song.badge.ps2")));
    driverArchBadge_->setText(QString::fromStdString(akseq::loc::tr("song.arch.ps2")));
  } else if (chipLabel == "N64") {
    // THE NINTENDO 64 IS ITS OWN CHIP (user report 2026-11-12: "the Song Info tab is saying that the N64
    // drivers are PlayStation 1 drivers (they're not)"). `driverChipLabel` already answered "N64" from the
    // N64Mml generation, but this badge branch only knew SNES and PS2, so the N64 word fell through to the
    // PlayStation else-branch below - the same defect class this block replaced for the S-DSP and the SPU2.
    // The N64's sound is synthesised by the RSP running the audio microcode, so the badge names the RSP.
    heroSystemBadge_->setText(QString::fromStdString(akseq::loc::tr("song.badge.n64")));
    driverArchBadge_->setText(QString::fromStdString(akseq::loc::tr("song.arch.n64")));
  } else if (chipLabel == "GC") {
    // THE GAMECUBE IS ITS OWN CHIP (user report 2026-11-14: "we have so many dumb little things ... that makes
    // people think this is a playstation sound player"). `driverChipLabel` already answered "GC" from the
    // JAudio generation, but this badge branch did not know it, so a GC/Wii session badged "PS1 SPU /
    // PlayStation 1" over its GameCube DSP engine. Same defect class as the N64/SPU2 branches above.
    heroSystemBadge_->setText(QString::fromStdString(akseq::loc::tr("song.badge.gc")));
    driverArchBadge_->setText(QString::fromStdString(akseq::loc::tr("song.arch.gc")));
  } else if (chipLabel == "PC") {
    heroSystemBadge_->setText(QString::fromStdString(akseq::loc::tr("song.badge.pc")));
    driverArchBadge_->setText(QString::fromStdString(akseq::loc::tr("song.arch.pc")));
  } else if (chipLabel == "PSX") {
    // PSX IS EXPLICIT NOW (the user's 2026-11-14 sweep request). The old final else branch defaulted every
    // chip label it did not recognise to "PS1 SPU / PlayStation 1", which is how N64/SPU2/GC sessions ended
    // up badged as a PlayStation; an unrecognised or absent driver must show NO chip rather than invent one.
    heroSystemBadge_->setText(QString::fromStdString(akseq::loc::tr("song.badge.ps1")));
    driverArchBadge_->setText(QString::fromStdString(akseq::loc::tr("song.arch.ps1")));
  } else {
    // No catalogue row / no chip word: the pane already says the driver is unknown elsewhere; a badge that
    // guessed PlayStation here is exactly the template defect this sweep exists to remove.
    heroSystemBadge_->hide();
    driverArchBadge_->hide();
  }

  heroStatusBadge_->setText(QString::fromStdString(
      akseq::loc::tr(facts_.dirty ? "song.badge.modified" : "song.badge.clean")));

  // 1b. THE IMPORT NOTE, which is the one row a user needs when the file they opened does not hold all of
  // its own music. Both the label and its row disappear when there is nothing to say, so a complete import
  // is unchanged rather than carrying a blank field.
  //
  // THE PANE SHOWS A LOCALIZED CLASSIFICATION, NOT THE DECODER'S SENTENCE. `SongFacts::importNote` is the
  // importer's own English report (docs/07 §7.4/§7.9 keeps that diagnostic text stable and untranslated so
  // tests and bug reports can match it); printing it verbatim made an otherwise Japanese pane carry a
  // paragraph of English, which is the defect the user reported. The row says in Japanese whether the music
  // is incomplete / approximated / was converted, and the complete report rides on the tooltip.
  if (importNote_ != nullptr) {
    const bool hasNote = !facts_.importNote.trimmed().isEmpty();
    importNote_->setText(hasNote ? QString::fromStdString(akseq::loc::tr(classifyImportNote(facts_.importNote)))
                                 : QString());
    importNote_->setToolTip(hasNote ? facts_.importNote : QString());
    importNote_->setVisible(hasNote);
    if (importNoteRow_ != nullptr) importNoteRow_->setVisible(hasNote);
    // A WARNING COLOUR, NOT THE NEUTRAL ONE. This row says the music is incomplete, which is a different
    // claim from the facts around it, and a reader scanning the pane has to be able to tell the two apart
    // without reading the sentence.
    importNote_->setStyleSheet(hasNote ? QStringLiteral("color: %1;").arg(caution(theme_).name())
                                       : QString());
  }

  // 1b2. THE CENTRAL FORMAT ROW: the song's hub projection, or the named refusal. The value is localized and the
  // counts come from the session's carrier; the English report rides on the tooltip (same rule as the import note).
  if (hub_ != nullptr) {
    const bool showHub = facts_.hubProjected || facts_.hubRefused;
    QString hubText;
    if (facts_.hubProjected) {
      hubText = QString::fromStdString(akseq::loc::tr(
          "song.hub.projected", {{"tracks", std::to_string(facts_.hubTracks)},
                                 {"notes", std::to_string(facts_.hubNotes)}}));
      if (facts_.hubGaps > 0) {
        hubText += QStringLiteral(" · ") + QString::fromStdString(akseq::loc::tr(
                                            "song.hub.namedGaps",
                                            {{"gaps", std::to_string(facts_.hubGaps)}}));
      }
    } else if (facts_.hubRefused) {
      hubText = QString::fromStdString(akseq::loc::tr("song.hub.refused"));
    }
    hub_->setText(hubText);
    hub_->setToolTip(facts_.hubDetail);
    hub_->setVisible(showHub);
    if (hubRow_ != nullptr) hubRow_->setVisible(showHub);
  }

  // 2. KPI Metrics
  kpiLengthValue_->setText(formatTime(facts_.lengthSeconds));
  kpiLengthUnit_->setText(QString::fromStdString(akseq::loc::tr("song.unit.length")));

  kpiTempoValue_->setText(QString::number(facts_.bpm, 'f', 2));
  kpiTempoUnit_->setText(QString::fromStdString(akseq::loc::tr("song.unit.tempo")));

  if (facts_.maxTracks > 0) {
    kpiTracksValue_->setText(QStringLiteral("%1 / %2").arg(facts_.trackCount).arg(facts_.maxTracks));
  } else {
    kpiTracksValue_->setText(QString::number(facts_.trackCount));
  }

  kpiNotesValue_->setText(QString::number(facts_.noteCount));

  // 3. The driver in force, then the architecture of the song's own engine.
  updateCurrentDriverRow();

  // The version, from the registry — no per-driver fallback, because every driver in it now carries a
  // real generation (the 2026-10-14 request: "The akao version field needs to be updated for
  // FF1/2/3/4/5/6/7"). The old `driverId == "ff4"` special case existed only because the SNES entries
  // were `Unknown`, and a special case per game is how this row and the Song List drifted apart.
  //
  // THE DISPLAY NAME, NOT THE BARE ONE: `akaoVersionDisplayName` carries the "AKAO " prefix for the
  // PlayStation generations only, because the SNES names already say their hardware. Feeding the bare name
  // to a template that adds the prefix produced "AKAO SNES AKAO V3" here, which a look at the pane caught.
  driverAkaoVer_->setText(
      knownDriver && driver->akaoVersion != akseq::config::AkaoVersion::Unknown
          ? QString::fromStdString(akseq::loc::tr(
                "driver.version",
                {{"version", std::string(akseq::config::akaoVersionDisplayName(driver->akaoVersion))}}))
          : QStringLiteral("—"));

  // 4. Memory (ARAM)
  //
  // THE COLOURS ARE THE USER'S RULE (docs/87 §3): "the font colour for the used RAM and percentage out of what's
  // available should also be red. For example, 499K / 64K (780%) would have the 499K and the 780% be red. ...
  // anywhere between 60 to 64K would be yellow." So the USED figure and the PERCENTAGE are coloured and the
  // LIMIT is left alone, exactly as the ribbon's pane does — and both surfaces classify through the SAME
  // `aramBudgetState`, from the same `MainWindow::aramFigures()` numbers, so they cannot disagree.
  const AramBudgetState budgetState = aramBudgetState(facts_.aramUsedBytes, facts_.aramTotalBytes);
  const bool overBudget = budgetState == AramBudgetState::OverLimit;
  aramStatusBadge_->setText(QString::fromStdString(
      akseq::loc::tr(overBudget ? "song.badge.overBudget" : "song.badge.withinBudget")));
  aramStatusBadge_->setObjectName(overBudget ? QStringLiteral("songBadgeAmber") : QStringLiteral("songBadgeGreen"));
  // OVER BUDGET IS RED, not the mixing amber: it is the same hardware-limit state the readout and the VU
  // strip's unreachable channels paint with `danger`.
  aramStatusBadge_->setStyleSheet(
      QStringLiteral("color: %1;")
          .arg(overBudget ? theme_.danger.name()
                          : (budgetState == AramBudgetState::NearLimit ? theme_.caution.name()
                                                                       : positive(theme_).name())));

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
      // RICH TEXT so the limit keeps its normal colour: colouring the whole label would make the TARGET look
      // wrong, when it is the song that exceeds it.
      const QColor colour =
          budgetState == AramBudgetState::OverLimit ? theme_.danger : theme_.caution;
      aramBudgetVal_->setText(
          QStringLiteral("<span style=\"color:%1;\">%2</span> / %3 (<span style=\"color:%1;\">%4%</span>)")
              .arg(colour.name(), usedText, limitText)
              .arg(pct));
    }
  }
  // THE CARD'S TITLE NAMES THE CHIP THE BUDGET BELONGS TO. It used to say SPU for every session, so a Super
  // Famicom target's 64 KiB read as a PlayStation total that had somehow shrunk. The chip word comes from the
  // registry (`driverChipLabel`, via SongFacts) — the same source the budget owner is named from.
  if (aramCardTitle_ != nullptr) {
    aramCardTitle_->setText(
        facts_.aramChipLabel.isEmpty()
            ? QString::fromStdString(akseq::loc::tr("song.card.memory.title"))
            : QString::fromStdString(akseq::loc::tr("song.card.memory.titleChip",
                                                    {{"chip", facts_.aramChipLabel.toStdString()}})));
  }
  // THE BUDGET'S OWNER, beside the total it belongs to. The value is the driver's title, filled by the shell
  // from the driver `aramFigures` took the limit from — never typed here, so the name and the number cannot
  // describe two different machines.
  if (aramBudgetOwnerVal_ != nullptr) {
    aramBudgetOwnerVal_->setText(facts_.aramBudgetOwner.isEmpty()
                                     ? QString()
                                     : QStringLiteral("(%1)").arg(facts_.aramBudgetOwner));
    aramBudgetOwnerVal_->setToolTip(
        facts_.aramBudgetOwner.isEmpty()
            ? QString()
            : QString::fromStdString(akseq::loc::tr("song.budget.owner.hint")));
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
    reverbBufferVal_->setText(QStringLiteral("—"));
    if (reverbModeLabel_ != nullptr) {
      reverbModeLabel_->setText(QString::fromStdString(akseq::loc::tr("song.value.reverb.modeGc")));
    }
  } else   if (facts_.currentDriverId == QStringLiteral("n64") && !facts_.n64ReverbText.isEmpty()) {
    // THE NINTENDO 64 SESSION RUNS THE SOURCE ENGINE'S OWN REVERB (docs/171 §171.3, docs/187): a cleanroom
    // simulation of the AL aux bus whose rows come from the game's own tables (SM64 `gAudioSessionPresets`,
    // Zelda64 `sReverbSettings`), not the PS1 SPU preset the generic branch below would name. The user,
    // 2026-11-12: the two rows said "—", "not very informative" — they now carry the engine's actual delay
    // line and ring buffer, the algorithm facts, and what the loaded song's STREAM asks for. The preset
    // control is disabled because which scene preset the game selects is game state, not a user choice here;
    // its tooltip names the decompiled table the numbers came from.
    reverbButton_->setText(facts_.n64ReverbText);
    reverbButton_->setToolTip(facts_.n64ReverbCitation.isEmpty()
                                  ? QString::fromStdString(akseq::loc::tr("song.row.reverb.preset.hint"))
                                  : facts_.n64ReverbCitation);
    reverbDelayVal_->setText(facts_.n64ReverbDelayText.isEmpty() ? QStringLiteral("—")
                                                                : facts_.n64ReverbDelayText);
    reverbBufferVal_->setText(facts_.n64ReverbBufferText.isEmpty() ? QStringLiteral("—")
                                                                  : facts_.n64ReverbBufferText);
    reverbButton_->setEnabled(false);
    if (reverbModeLabel_ != nullptr) {
      // THE UNIT THAT IS SOUNDING, not the SPU2's word: the N64 session runs the source engine's AL aux
      // bus, so the processing-mode row must not say "Per-core SPU2 Hardware Reverb" (which is what the
      // generic branch wrote here before). It now carries the real feedback/leak/filter numbers and the
      // song's carried sends.
      reverbModeLabel_->setText(facts_.n64ReverbModeText.isEmpty()
                                    ? QStringLiteral("N64 AL aux-bus reverb (source engine simulation)")
                                    : facts_.n64ReverbModeText);
    }
  } else if (facts_.currentDriverId == QStringLiteral("ffx")) {
    // THE SONG'S OWN ROOM, not one fixed room for every FFX song: the driver selects a preset per song
    // (measured: 68 of 92 keep the startup Studio Large, 24 switch the whole area to Hall), the import
    // stores it in `sequence.reverbType`, and the Player configures the two SPU2 units from it. The card
    // must name what is sounding, so the config is GENERATED from that same field (chip/spu2_reverb.h).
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
    reverbDelayVal_->setText(
        QString::fromStdString(akseq::loc::tr("song.value.reverb.halfwords", {{"count", std::to_string(span0)}})));
    // 16-bit samples: one window's byte size is span x 2; both cores are resident.
    reverbBufferVal_->setText(QString::fromStdString(akseq::loc::tr(
        "song.value.reverb.bytes2x",
        {{"bytes", std::to_string(static_cast<qulonglong>(span0) * 2ull * 2ull)},
         {"span", std::to_string(static_cast<qulonglong>(span0) * 2ull)}})));
    reverbModeLabel_->setText(QString::fromStdString(
        akseq::loc::tr("song.value.reverb.modeSpu2", {{"effect", effectName_.toStdString()}})));
    reverbButton_->setEnabled(facts_.loaded);
  } else if (effectIsSnes_ && facts_.snesEcho.present) {
    // THE S-DSP ECHO (the user's audit, 2026-10-25: "no echo being used. We need to support the echo it has
    // and put the details in the Song Info menu"). The loaded document carries the whole echo unit
    // (`Sequence::snesEcho`, docs/132 §2.6a), so the card shows THAT instead of a PlayStation preset: the
    // delay row is the EDL in its own 16 ms units, and `applyEchoRows()` fills the register rows below
    // (enabled, EDL, EFB, EVOL, EON, FIR and the state's source). The PS1 preset button and its buffer-size
    // row are hidden by that call - the S-DSP echo has no preset, and its buffer IS the delay line the EDL
    // states. The button is disabled while it is hidden so a stale tab order cannot click it.
    reverbButton_->setEnabled(false);
    reverbButton_->setText(QString::fromStdString(
        akseq::loc::tr(facts_.snesEcho.enabled ? "instrument.switch.on" : "instrument.switch.off")));
    const int edl = static_cast<int>(facts_.snesEcho.delay & 0x0F);
    reverbDelayVal_->setText(QString::fromStdString(akseq::loc::tr(
        "song.value.reverb.echoDelay", {{"edl", std::to_string(edl)}, {"ms", std::to_string(edl * 16)}})));
    reverbBufferVal_->setText(QStringLiteral("—"));
  } else {
    const char* presetName = nullptr;
    double extentMs = 0.0;
    for (const akseq::chip::PsxReverbPreset& preset : akseq::chip::psxPresets()) {
      if (static_cast<int>(preset.type) == facts_.reverbType) {
        presetName = preset.name;
        extentMs = preset.longestPathMs;
      }
    }

    // THE HARDWARE GATE (the user's 2026-11-07 report: a song converted to the Impulse Tracker driver
    // still offered the reverb preset dropdown in Song Info). `currentDriverId` is the driver in force —
    // the same id the Player's reverb gate reads — and a driver with no reverb unit (`it`, the NDS rows)
    // has nothing for a preset to change, so the button is disabled and says why, rather than opening a
    // modal whose choice cannot sound.
    const bool reverbHardware =
        akseq::driver::driverSupportsReverb(facts_.currentDriverId.toStdString());
    if (!reverbHardware) {
      reverbButton_->setText(QString::fromStdString(
          akseq::loc::tr("song.value.reverb.noHardware", {{"effect", effectName_.toStdString()}})));
      reverbDelayVal_->setText(QStringLiteral("—"));
    } else if (presetName != nullptr) {
      reverbButton_->setText(QString::fromStdString(akseq::loc::tr(
          "song.value.reverb.button",
          {{"preset", std::string(presetName)}, {"delay", QString::number(extentMs, 'f', 1).toStdString()}})));
      reverbDelayVal_->setText(QStringLiteral("%1 ms").arg(QString::number(extentMs, 'f', 1)));
    } else {
      reverbButton_->setText(QString::fromStdString(akseq::loc::tr("song.value.reverb.bypassed")));
      reverbDelayVal_->setText(QStringLiteral("0.0 ms"));
    }
    reverbButton_->setEnabled(facts_.loaded && reverbHardware);
    // THE PS1 UNIT'S BUFFER IS THE SEQUENCE'S CHARGED ECHO AREA. The SPU2 branch above sets its own
    // two-window total; this line must stay inside the PS1 branch or it overwrites the SPU2 figure
    // (measured: the FFX card read 9,904 B - the import's backup-noise charge - instead of the two
    // 28,640-byte rooms).
    reverbBufferVal_->setText(QString::fromStdString(akseq::loc::tr(
        "song.value.reverb.bytes", {{"bytes", std::to_string(facts_.aramEchoBytes)}})));
  }
  // THE ECHO REGISTERS' VALUES AND THE TWO MACHINES' ROWS ARE DECIDED IN ONE PLACE, so a tab order or a
  // language switch cannot leave a PS1 preset row beside an S-DSP echo (see applyEchoRows).
  applyEchoRows();

  // 6. Playback & Polyphony
  if (facts_.hasLoop) {
    loopBadge_->setText(QString::fromStdString(akseq::loc::tr("song.loop.enabled")));
    loopBadge_->setStyleSheet(QStringLiteral("color: %1;").arg(caution(theme_).name()));
    loopRangeVal_->setText(QString::fromStdString(akseq::loc::tr(
        "song.loop.range",
        {{"start", std::to_string(facts_.loopStart)}, {"end", std::to_string(facts_.loopEnd)}})));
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

  docStateVal_->setText(QString::fromStdString(
      akseq::loc::tr(facts_.dirty ? "song.value.doc.modified" : "song.value.doc.clean")));

  // THE CHANNEL-MODEL WORDS LAST, after every value is in: the user's 2026-11-12 point was that the N64 has
  // two hardware output channels and mixes in software, so this pane must not caption a software-channel
  // budget "Hardware channels allocated".
  applyChannelModelWords();
}

// Two static catalogue labels are worded by the DRIVER, not by the song: the Tracks tile's subtitle and the
// Playback card's polyphony row. The console rows keep the catalogue's hardware words; the N64 and Impulse
// Tracker rows name software channels (registry: `driverChannelsAreSoftware`). Called from `refresh()` so a
// driver change, a language switch and a load all settle to the same words.
void SongPanel::applyChannelModelWords() {
  const bool software = facts_.softwareChannels;
  if (kpiTracksSub_ != nullptr) {
    kpiTracksSub_->setText(QString::fromStdString(
        akseq::loc::tr(software ? "song.kpi.tracks.sub.software" : "song.kpi.tracks.sub")));
  }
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
  // The PS1-only rows: a preset button and an echo-buffer size computed from the PS1 model's charged area.
  if (reverbPresetRow_ != nullptr) reverbPresetRow_->setVisible(!show);
  if (reverbBufferRow_ != nullptr) reverbBufferRow_->setVisible(!show);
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
  // THE VALUES, NOT THE ROW LABELS: `--selftest-ui` asks whether the card names the running hardware's
  // effect, and for the PS2's card the delivered fact is the measured room ("Studio Large (SPU2 core 0 +
  // core 1)", "Per-core SPU2 Hardware Reverb"), not the word "Reverb Preset". Both are read back from the
  // rendered widgets, so a card that was built but never fed shows up here.
  return QStringLiteral("title='%1' preset='%2' delay='%3' buffer='%4' mode='%5'")
      .arg(reverbCardTitle_ != nullptr ? reverbCardTitle_->text() : QStringLiteral("?"))
      .arg(reverbButton_ != nullptr ? reverbButton_->text() : QStringLiteral("?"))
      .arg(reverbDelayVal_ != nullptr ? reverbDelayVal_->text() : QStringLiteral("?"))
      .arg(reverbBufferVal_ != nullptr ? reverbBufferVal_->text() : QStringLiteral("?"))
      .arg(reverbModeLabel_ != nullptr ? reverbModeLabel_->text() : QStringLiteral("?"));
}

void SongPanel::applyEffectNameLabels() {
  // "DSP REVERB"/"DSP ECHO" - the badge beside it says HARDWARE DSP, and the name follows the machine the
  // session is playing through. The two words are separate catalog entries rather than one template with
  // `.toUpper()`, because Japanese has no case and a template would have to carry the Latin word's casing
  // in a substitution.
  if (reverbCardTitle_ != nullptr) {
    reverbCardTitle_->setText(QString::fromStdString(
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
          .arg(heroSystemBadge_ != nullptr ? heroSystemBadge_->text() : QStringLiteral("-"))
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
  // THE CHANNEL-MODEL WORD AS RENDERED, so `--selftest-n64` can prove the N64 pane says software channels
  // (user, 2026-11-12) rather than only that the fact was set: read from the built tile's subtitle label.
  const QString channelWord =
      QStringLiteral(" channelWord=\"%1\"")
          .arg(kpiTracksSub_ != nullptr ? kpiTracksSub_->text() : QStringLiteral("-"));
  // THE PLAYBACK UNIT AS RENDERED (docs/189 D189-5/D189-6): the running engine, the declared engine the
  // selected output driver names, and whether the PS1 SPU fallback is sounding it. Plus the memory card's own
  // title and owner text, so a gate reads what the pane SAYS rather than what a fact field holds. The falsifier
  // is the old rendering: "N64 SAMPLE MEMORY (ARAM)" over the PS1's 512 KiB with no fallback sentence.
  const QString playback =
      QStringLiteral(" playbackEngine=\"%1\" playbackDeclaredEngine=\"%2\" playbackFallback=%3")
          .arg(facts_.playbackEngine, facts_.playbackDeclaredEngine)
          .arg(facts_.playbackFallback ? 1 : 0);
  const QString memoryCard =
      QStringLiteral(" memoryTitle=\"%1\" memoryOwner=\"%2\"")
          .arg(aramCardTitle_ != nullptr ? aramCardTitle_->text() : QString())
          .arg(aramBudgetOwnerVal_ != nullptr ? aramBudgetOwnerVal_->text() : QString());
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
