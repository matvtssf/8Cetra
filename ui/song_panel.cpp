#include "song_panel.h"

#include "akseq/config/driver.h"
#include "akseq/codec/snes/akao_snes_v1.h"
#include "akseq/loc/loc.h"

#include <QFont>
#include <QFontMetrics>
#include <QFrame>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QKeyEvent>
#include <QLabel>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QPushButton>
#include <QScreen>
#include <QScrollArea>
#include <QSizePolicy>
#include <QVBoxLayout>

#include <algorithm>
#include <functional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace akseq::ui {

namespace {

QColor positive(const Theme& theme) { return theme.effectVibrato; }
QColor caution(const Theme& theme) { return theme.effectVelocity; }

constexpr int kMeterHeight = 16;
constexpr int kMenuInset = 2;

QString formatTime(double seconds) {
  const long long total = static_cast<long long>(seconds <= 0.0 ? 0.0 : seconds + 0.5);
  return QStringLiteral("%1:%2").arg(total / 60).arg(total % 60, 2, 10, QLatin1Char('0'));
}

QString kib(long long bytes) {
  if (bytes < 0) bytes = 0;
  return QString::number((bytes + 512) / 1024);
}

void markLabel(QLabel* label, std::string_view key) {
  label->setProperty("locKey", QString::fromLatin1(key.data(), static_cast<int>(key.size())));
}

// Helper to construct a modern card frame with a distinct header strip.
QFrame* createCardFrame(QWidget* parent, const QString& titleText, std::string_view titleKey,
                        QWidget** headerRightWidget = nullptr) {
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

  auto* title = new QLabel(titleText, header);
  title->setObjectName(QStringLiteral("songCardTitle"));
  if (!titleKey.empty()) {
    markLabel(title, titleKey);
  }
  headerLayout->addWidget(title);
  headerLayout->addStretch(1);

  if (headerRightWidget != nullptr && *headerRightWidget != nullptr) {
    headerLayout->addWidget(*headerRightWidget);
  }

  cardLayout->addWidget(header);
  return card;
}

// Helper to construct a key-value row within a card.
void addCardDetailRow(QVBoxLayout* layout, const QString& labelText, std::string_view labelKey,
                      QWidget* valueWidget, const QString& hintText = QString()) {
  auto* row = new QWidget();
  auto* rowLayout = new QHBoxLayout(row);
  rowLayout->setContentsMargins(0, 7, 0, 7);
  rowLayout->setSpacing(12);

  auto* labelCol = new QVBoxLayout();
  labelCol->setContentsMargins(0, 0, 0, 0);
  labelCol->setSpacing(2);

  auto* label = new QLabel(labelText, row);
  label->setObjectName(QStringLiteral("songRowLabel"));
  if (!labelKey.empty()) {
    markLabel(label, labelKey);
  }
  labelCol->addWidget(label);

  if (!hintText.isEmpty()) {
    auto* hint = new QLabel(hintText, row);
    hint->setObjectName(QStringLiteral("songRowHint"));
    labelCol->addWidget(hint);
  }

  rowLayout->addLayout(labelCol, 1);
  rowLayout->addWidget(valueWidget, 0, Qt::AlignRight | Qt::AlignVCenter);

  layout->addWidget(row);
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
      painter.fillPath(fillPath, over ? theme_.warning : positive(theme_));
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
// DriverDropDown — Styled interactive dropdown matching modern web design.
// ===============================================================================================
class SongPanel::DriverDropDown : public QWidget {
 public:
  explicit DriverDropDown(const Theme& theme, QWidget* parent = nullptr)
      : QWidget(parent), theme_(theme) {
    setMinimumHeight(30);
    setMinimumWidth(260);
    setFocusPolicy(Qt::StrongFocus);
    setCursor(Qt::PointingHandCursor);
    setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Fixed);
  }

  std::function<void()> onOpen;

  void setTheme(const Theme& theme) {
    theme_ = theme;
    update();
  }

  void setValue(const QString& text, bool currentDriver) {
    value_ = text;
    currentDriver_ = currentDriver;
    update();
  }

 protected:
  void paintEvent(QPaintEvent*) override {
    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing, true);
    const QRectF box = rect();
    const qreal radius = 2.0;

    QPainterPath path;
    path.addRoundedRect(box.adjusted(0.5, 0.5, -0.5, -0.5), radius, radius);

    painter.fillPath(path, hasFocus() ? theme_.controlBgHover : theme_.panelAltBg);
    painter.setPen(hasFocus() ? caution(theme_) : (hovered_ ? theme_.accent : theme_.border));
    painter.drawPath(path);

    painter.setFont(font());
    painter.setPen(currentDriver_ ? positive(theme_) : caution(theme_));
    const QRectF textRect = box.adjusted(12, 0, -28, 0);
    painter.drawText(textRect, Qt::AlignLeft | Qt::AlignVCenter, value_);

    // Chevron arrow
    const qreal cx = box.right() - 14;
    const qreal cy = box.center().y();
    QPolygonF arrow;
    arrow << QPointF(cx - 4, cy - 2) << QPointF(cx + 4, cy - 2) << QPointF(cx, cy + 3);
    painter.setBrush(theme_.textDim);
    painter.setPen(Qt::NoPen);
    painter.drawPolygon(arrow);
  }

  void enterEvent(QEnterEvent*) override {
    hovered_ = true;
    update();
  }

  void leaveEvent(QEvent*) override {
    hovered_ = false;
    update();
  }

  void mousePressEvent(QMouseEvent* event) override {
    if (event->button() == Qt::LeftButton && onOpen) {
      onOpen();
    }
  }

  void keyPressEvent(QKeyEvent* event) override {
    if ((event->key() == Qt::Key_Space || event->key() == Qt::Key_Return ||
         event->key() == Qt::Key_Down) &&
        onOpen) {
      onOpen();
      return;
    }
    QWidget::keyPressEvent(event);
  }

 private:
  Theme theme_;
  QString value_;
  bool currentDriver_ = false;
  bool hovered_ = false;
};

// ===============================================================================================
// DriverMenu — Pop-up menu for choosing target driver.
// ===============================================================================================
class SongPanel::DriverMenu : public QWidget {
 public:
  struct Item {
    QString text;
    QString id;
    bool buildPlays = false;
    bool songOn = false;
  };

  DriverMenu(const Theme& theme, std::vector<Item> items, QWidget* parent = nullptr)
      : QWidget(parent, Qt::Popup | Qt::FramelessWindowHint),
        theme_(theme),
        items_(std::move(items)) {
    setAttribute(Qt::WA_DeleteOnClose);
    setFocusPolicy(Qt::StrongFocus);
    setMouseTracking(true);

    QFontMetrics fm(theme_.uiFont());
    int maxTextWidth = 0;
    for (const Item& it : items_) {
      maxTextWidth = std::max(maxTextWidth, fm.horizontalAdvance(it.text));
    }
    const int w = maxTextWidth + 36;
    const int h = static_cast<int>(items_.size()) * 26 + kMenuInset * 2;
    resize(std::max(w, 240), h);
  }

  std::function<void(const QString& id)> onPicked;

 protected:
  void paintEvent(QPaintEvent*) override {
    QPainter painter(this);
    const QRect box = rect();
    painter.fillRect(box, theme_.panelBg);
    painter.setPen(theme_.borderStrong);
    painter.drawRect(box.adjusted(0, 0, -1, -1));

    painter.setFont(theme_.uiFont());
    for (int i = 0; i < static_cast<int>(items_.size()); ++i) {
      const QRect row(kMenuInset, kMenuInset + i * 26, width() - kMenuInset * 2, 26);
      if (i == hover_) {
        painter.fillRect(row, theme_.controlBgHover);
      }
      painter.setPen(items_[i].buildPlays ? positive(theme_) : caution(theme_));
      painter.drawText(row.adjusted(12, 0, -12, 0), Qt::AlignLeft | Qt::AlignVCenter, items_[i].text);
    }
  }

  void mouseMoveEvent(QMouseEvent* event) override {
    const int row = (event->pos().y() - kMenuInset) / 26;
    const int next = (row >= 0 && row < static_cast<int>(items_.size())) ? row : -1;
    if (next != hover_) {
      hover_ = next;
      update();
    }
  }

  void mousePressEvent(QMouseEvent* event) override {
    if (event->button() == Qt::LeftButton && hover_ >= 0 &&
        hover_ < static_cast<int>(items_.size())) {
      pick(hover_);
    }
  }

  void keyPressEvent(QKeyEvent* event) override {
    switch (event->key()) {
      case Qt::Key_Up:
        hover_ = hover_ <= 0 ? static_cast<int>(items_.size()) - 1 : hover_ - 1;
        update();
        break;
      case Qt::Key_Down:
        hover_ = (hover_ + 1) % static_cast<int>(items_.size());
        update();
        break;
      case Qt::Key_Return:
      case Qt::Key_Space:
        if (hover_ >= 0 && hover_ < static_cast<int>(items_.size())) pick(hover_);
        break;
      case Qt::Key_Escape:
        close();
        break;
      default:
        QWidget::keyPressEvent(event);
    }
  }

 private:
  void pick(int index) {
    const QString id = items_[index].id;
    close();
    if (onPicked) onPicked(id);
  }

  Theme theme_;
  std::vector<Item> items_;
  int hover_ = -1;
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
  if (driverDown_ != nullptr) driverDown_->setTheme(theme_);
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

  auto makeKpiTile = [this, kpiRow](std::string_view captionKey,
                                    QLabel** valOut, QLabel** unitOut,
                                    const QString& subtext) -> QFrame* {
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

    auto* sub = new QLabel(subtext, tile);
    sub->setObjectName(QStringLiteral("songKpiSub"));
    tileLayout->addWidget(sub);

    kpiRow->addWidget(tile, 1);
    return tile;
  };

  makeKpiTile("song.section.timing", &kpiLengthValue_, &kpiLengthUnit_,
              "Total playback duration");
  // THE CAPTION IS A CAPTION, NOT A VALUE TEMPLATE. `transport.bpm` is "{value} bpm" - a string with a
  // placeholder for a formatted number - so using it as the tile's static caption printed the literal
  // "{value} bpm" above the value the code sets separately (`kpiTempoValue_->setText(number)`). The
  // catalog's plain-text tempo caption is the right key, and it already exists.
  makeKpiTile("insert.tempo.bpm", &kpiTempoValue_, &kpiTempoUnit_,
              "Master sequence tempo");
  makeKpiTile("driver.score.tracks", &kpiTracksValue_, nullptr,
              "Hardware channels allocated");
  makeKpiTile("song.tracks", &kpiNotesValue_, nullptr,
              "Across all sequence events");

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
  // ---------------------------------------------------------------------------------------------
  aramStatusBadge_ = new QLabel(contentWidget_);
  aramStatusBadge_->setObjectName(QStringLiteral("songBadgeGreen"));
  QWidget* aramBadgePtr = aramStatusBadge_;
  aramCard_ = createCardFrame(contentWidget_, QStringLiteral("SPU SAMPLE MEMORY (ARAM)"),
                              "song.section.memory", &aramBadgePtr);

  auto* aramBody = new QWidget(aramCard_);
  auto* aramBodyLayout = new QVBoxLayout(aramBody);
  aramBodyLayout->setContentsMargins(18, 16, 18, 16);
  aramBodyLayout->setSpacing(12);

  // Budget Header Row
  auto* budgetRow = new QHBoxLayout();
  budgetRow->setContentsMargins(0, 0, 0, 0);

  auto* budgetLabel = new QLabel(QStringLiteral("Allocation Budget"), aramBody);
  budgetLabel->setObjectName(QStringLiteral("songRowLabel"));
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

  auto addBreakdownCell = [](QHBoxLayout* row, const QString& title, QLabel** valOut) {
    auto* cell = new QVBoxLayout();
    cell->setContentsMargins(0, 0, 0, 0);
    cell->setSpacing(2);

    auto* k = new QLabel(title);
    k->setObjectName(QStringLiteral("songBreakdownKey"));
    cell->addWidget(k);

    auto* v = new QLabel(QStringLiteral("0 KiB"));
    v->setObjectName(QStringLiteral("songBreakdownVal"));
    v->setTextInteractionFlags(Qt::TextSelectableByMouse);
    cell->addWidget(v);
    *valOut = v;

    row->addLayout(cell, 1);
  };

  addBreakdownCell(breakdownLayout, QStringLiteral("SAMPLE BANK"), &aramBankVal_);
  addBreakdownCell(breakdownLayout, QStringLiteral("OPCODES"), &aramOpcodesVal_);
  addBreakdownCell(breakdownLayout, QStringLiteral("DRIVER RUNTIME"), &aramDriverVal_);
  addBreakdownCell(breakdownLayout, QStringLiteral("ECHO BUFFER"), &aramEchoVal_);

  aramBodyLayout->addWidget(breakdownFrame);
  aramCard_->layout()->addWidget(aramBody);
  leftCol->addWidget(aramCard_);

  // ---------------------------------------------------------------------------------------------
  // Card B: Sound Engine Driver (Left Column)
  // ---------------------------------------------------------------------------------------------
  driverArchBadge_ = new QLabel(contentWidget_);
  driverArchBadge_->setObjectName(QStringLiteral("songBadgeAccent"));
  QWidget* driverBadgePtr = driverArchBadge_;
  driverCard_ = createCardFrame(contentWidget_, QStringLiteral("SOUND ENGINE DRIVER"),
                                "song.section.driver", &driverBadgePtr);

  auto* driverBody = new QWidget(driverCard_);
  auto* driverBodyLayout = new QVBoxLayout(driverBody);
  driverBodyLayout->setContentsMargins(18, 14, 18, 14);
  driverBodyLayout->setSpacing(4);

  // Target Driver Dropdown Row
  driverDown_ = new DriverDropDown(theme_, driverBody);
  driverDown_->onOpen = [this]() { openDriverMenu(); };
  addCardDetailRow(driverBodyLayout, QStringLiteral("Target Driver System"), "driver.label",
                   driverDown_, QStringLiteral("Music system registry & hardware limits"));

  // Architecture version row
  driverAkaoVer_ = new QLabel(driverBody);
  driverAkaoVer_->setObjectName(QStringLiteral("songMonoValue"));
  driverAkaoVer_->setTextInteractionFlags(Qt::TextSelectableByMouse);
  addCardDetailRow(driverBodyLayout, QStringLiteral("Driver Architecture"), "driver.version",
                   driverAkaoVer_, QStringLiteral("Sound sequence instruction set"));

  // Channel allocation rule
  auto* allocRule = new QLabel(QStringLiteral("Direct 1:1 Channel Allocation"), driverBody);
  allocRule->setObjectName(QStringLiteral("songMonoValue"));
  addCardDetailRow(driverBodyLayout, QStringLiteral("Channel Allocation Rule"), "driver.alloc",
                   allocRule, QStringLiteral("Track to voice mapping"));

  driverCard_->layout()->addWidget(driverBody);
  leftCol->addWidget(driverCard_);
  leftCol->addStretch(1);

  // ---------------------------------------------------------------------------------------------
  // Card C: DSP Reverb & Echo (Right Column)
  // ---------------------------------------------------------------------------------------------
  auto* dspBadge = new QLabel(QStringLiteral("HARDWARE DSP"), contentWidget_);
  dspBadge->setObjectName(QStringLiteral("songBadgeDim"));
  QWidget* dspBadgePtr = dspBadge;
  reverbCard_ = createCardFrame(contentWidget_, QStringLiteral("DSP REVERB & ECHO"),
                                "song.reverb", &dspBadgePtr);

  auto* reverbBody = new QWidget(reverbCard_);
  auto* reverbBodyLayout = new QVBoxLayout(reverbBody);
  reverbBodyLayout->setContentsMargins(18, 14, 18, 14);
  reverbBodyLayout->setSpacing(4);

  reverbButton_ = new QPushButton(reverbBody);
  reverbButton_->setObjectName(QStringLiteral("songReverbButton"));
  reverbButton_->setCursor(Qt::PointingHandCursor);
  reverbButton_->setToolTip(QString::fromStdString(akseq::loc::tr("reverb.hint")));
  connect(reverbButton_, &QPushButton::clicked, this, &SongPanel::reverbRequested);

  addCardDetailRow(reverbBodyLayout, QStringLiteral("Reverb Preset"), "song.reverb",
                   reverbButton_, QStringLiteral("SPU delay line configuration"));

  reverbDelayVal_ = new QLabel(reverbBody);
  reverbDelayVal_->setObjectName(QStringLiteral("songMonoValue"));
  reverbDelayVal_->setTextInteractionFlags(Qt::TextSelectableByMouse);
  addCardDetailRow(reverbBodyLayout, QStringLiteral("Echo Delay Line"), "", reverbDelayVal_);

  reverbBufferVal_ = new QLabel(reverbBody);
  reverbBufferVal_->setObjectName(QStringLiteral("songMonoValue"));
  reverbBufferVal_->setTextInteractionFlags(Qt::TextSelectableByMouse);
  addCardDetailRow(reverbBodyLayout, QStringLiteral("Delay Line Buffer Size"), "", reverbBufferVal_);

  auto* dspModeVal = new QLabel(QStringLiteral("Global SPU Hardware Echo"), reverbBody);
  dspModeVal->setObjectName(QStringLiteral("songMonoValue"));
  addCardDetailRow(reverbBodyLayout, QStringLiteral("Processing Mode"), "", dspModeVal);

  reverbCard_->layout()->addWidget(reverbBody);
  rightCol->addWidget(reverbCard_);

  // ---------------------------------------------------------------------------------------------
  // Card D: Playback & Loop Structure (Right Column)
  // ---------------------------------------------------------------------------------------------
  loopCard_ = createCardFrame(contentWidget_, QStringLiteral("PLAYBACK & LOOP STRUCTURE"),
                              "song.section.timing");

  auto* loopBody = new QWidget(loopCard_);
  auto* loopBodyLayout = new QVBoxLayout(loopBody);
  loopBodyLayout->setContentsMargins(18, 14, 18, 14);
  loopBodyLayout->setSpacing(4);

  loopBadge_ = new QLabel(loopBody);
  loopBadge_->setObjectName(QStringLiteral("songBadgeDim"));
  addCardDetailRow(loopBodyLayout, QStringLiteral("Looping State"), "instrument.loop", loopBadge_);

  loopRangeVal_ = new QLabel(loopBody);
  loopRangeVal_->setObjectName(QStringLiteral("songMonoValue"));
  loopRangeVal_->setTextInteractionFlags(Qt::TextSelectableByMouse);
  addCardDetailRow(loopBodyLayout, QStringLiteral("Loop Range"), "", loopRangeVal_);

  polyphonyVal_ = new QLabel(loopBody);
  polyphonyVal_->setObjectName(QStringLiteral("songMonoValue"));
  polyphonyVal_->setTextInteractionFlags(Qt::TextSelectableByMouse);
  addCardDetailRow(loopBodyLayout, QStringLiteral("Hardware Polyphony"), "driver.score.channels", polyphonyVal_);

  docStateVal_ = new QLabel(loopBody);
  docStateVal_->setObjectName(QStringLiteral("songMonoValue"));
  addCardDetailRow(loopBodyLayout, QStringLiteral("Document State"), "", docStateVal_);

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
      "QFrame#songHeroCard { background: %2; border: 1px solid %3; border-radius: 4px; }"
      "QLabel#songHeroTitle { color: %6; font-size: 20px; font-weight: bold; }"
      "QLabel#songHeroFileName { color: %7; font-weight: 600; font-family: monospace; }"
      "QLabel#songHeroBankName { color: %8; font-weight: 500; }"

      // Badges
      // PLAIN TEXT, NO PLATE. A pill with a face and a rim made four little boxes across the header;
      // the words carry the state and the colour already separates them, so the box was decoration.
      "QLabel#songBadgeAccent { color: %7; font-size: 11px; font-weight: bold; }"
      "QLabel#songBadgeGreen { color: %9; font-size: 11px; font-weight: bold; }"
      "QLabel#songBadgeAmber { color: %10; font-size: 11px; font-weight: bold; }"
      "QLabel#songBadgeDim { color: %8; font-size: 11px; font-weight: bold; }"

      // KPI Metric Tiles
      "QFrame#songKpiCard { background: %2; border: 1px solid %3; border-radius: 3px; }"
      "QLabel#songKpiCaption { color: %8; font-size: 11px; font-weight: bold; letter-spacing: 0.5px; }"
      "QLabel#songKpiValue { color: %6; font-size: 22px; font-weight: bold; font-family: monospace; }"
      "QLabel#songKpiUnit { color: %8; font-size: 11px; font-weight: 500; }"
      "QLabel#songKpiSub { color: %11; font-size: 11px; }"

      // Cards
      "QFrame#songCard { background: %2; border: 1px solid %3; border-radius: 3px; }"
      "QFrame#songCardHeader { background: %12; border-bottom: 1px solid %3;"
      " border-top-left-radius: 3px; border-top-right-radius: 3px; }"
      "QLabel#songCardTitle { color: %6; font-size: 12px; font-weight: bold; letter-spacing: 0.5px; }"

      // Card Rows
      "QLabel#songRowLabel { color: %6; font-size: 12px; font-weight: 600; }"
      "QLabel#songRowHint { color: %8; font-size: 11px; }"
      "QLabel#songMonoValue { color: %6; font-size: 12px; font-weight: 600; font-family: monospace; }"
      "QLabel#songMonoHighlight { color: %6; font-size: 13px; font-weight: bold; font-family: monospace; }"

      // Breakdown Box
      "QFrame#songBreakdownFrame { background: %12; border: 1px solid %3; border-radius: 2px; }"
      "QLabel#songBreakdownKey { color: %11; font-size: 10px; font-weight: bold; letter-spacing: 0.4px; }"
      "QLabel#songBreakdownVal { color: %8; font-size: 12px; font-weight: 600; font-family: monospace; }"

      // Reverb Action Button
      "QPushButton#songReverbButton { background: %4; color: %6; border: 1px solid %3;"
      " border-radius: 2px; padding: 6px 14px; font-size: 12px; font-weight: 600; }"
      "QPushButton#songReverbButton:hover { background: %13; border-color: %5; color: #ffffff; }"
      "QPushButton#songReverbButton:pressed { background: %14; }"

      // General Text
      "QLabel#songDim { color: %8; font-size: 11px; }"
      "QLabel#songFaint { color: %11; font-size: 11px; }")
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
      .arg(theme_.controlBgPressed.name()); // %14

  setStyleSheet(qss);
}

void SongPanel::setFacts(const SongFacts& facts) {
  facts_ = facts;
  refresh();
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
    aramStatusBadge_->setText(QString());
    aramBudgetVal_->setText(QStringLiteral("0 / 0 KiB"));
    meter_->setReading(QString(), 0, 0);
    aramBankVal_->setText(QStringLiteral("0 KiB"));
    aramOpcodesVal_->setText(QStringLiteral("0 KiB"));
    aramDriverVal_->setText(QStringLiteral("0 KiB"));
    aramEchoVal_->setText(QStringLiteral("0 KiB"));
    reverbButton_->setText(QStringLiteral("—"));
    reverbDelayVal_->setText(QStringLiteral("—"));
    reverbBufferVal_->setText(QStringLiteral("—"));
    loopBadge_->setText(QStringLiteral("—"));
    loopRangeVal_->setText(QStringLiteral("—"));
    polyphonyVal_->setText(QStringLiteral("0"));
    docStateVal_->setText(QStringLiteral("—"));
    return;
  }

  const std::string driverId = facts_.driverId.toStdString();
  const akseq::config::MusicSystemDriver* driver = akseq::config::driverById(driverId);
  const bool knownDriver = driver != nullptr;

  // 1. Hero Card
  heroTitle_->setText(facts_.title.isEmpty() ? QStringLiteral("Untitled") : facts_.title);
  heroFileName_->setText(facts_.fileName.isEmpty() ? QStringLiteral("—") : facts_.fileName);
  heroBankName_->setText(facts_.bankName.isEmpty() ? QStringLiteral("—") : facts_.bankName);

  if (knownDriver && driver->akaoVersion != akseq::config::AkaoVersion::Unknown) {
    heroVersionBadge_->setText(QStringLiteral("AKAO %1")
                                   .arg(QString::fromLatin1(akseq::config::akaoVersionName(driver->akaoVersion))));
    heroVersionBadge_->show();
  } else if (driverId == "ff4") {
    heroVersionBadge_->setText(QStringLiteral("SNES AKAO V1"));
    heroVersionBadge_->show();
  } else {
    heroVersionBadge_->hide();
  }

  if (driverId == "ff4") {
    heroSystemBadge_->setText(QStringLiteral("SNES S-DSP"));
    driverArchBadge_->setText(QStringLiteral("Super Nintendo"));
  } else {
    heroSystemBadge_->setText(QStringLiteral("PS1 SPU"));
    driverArchBadge_->setText(QStringLiteral("PlayStation 1"));
  }

  heroStatusBadge_->setText(facts_.dirty ? QStringLiteral("MODIFIED") : QStringLiteral("CLEAN DECODED"));

  // 2. KPI Metrics
  kpiLengthValue_->setText(formatTime(facts_.lengthSeconds));
  kpiLengthUnit_->setText(QStringLiteral("m:ss"));

  kpiTempoValue_->setText(QString::number(facts_.bpm, 'f', 2));
  kpiTempoUnit_->setText(QStringLiteral("BPM"));

  if (facts_.maxTracks > 0) {
    kpiTracksValue_->setText(QStringLiteral("%1 / %2").arg(facts_.trackCount).arg(facts_.maxTracks));
  } else {
    kpiTracksValue_->setText(QString::number(facts_.trackCount));
  }

  kpiNotesValue_->setText(QString::number(facts_.noteCount));

  // 3. Driver Dropdown & Architecture
  driverDown_->setValue(
      knownDriver
          ? QStringLiteral("%1   [%2]")
                .arg(QString::fromStdString(akseq::loc::tr(driver->title)))
                .arg(QString::fromStdString(
                    akseq::loc::tr(akseq::config::driverStatusKey(driver->status))))
          : QString::fromStdString(akseq::loc::tr("driver.unknown")),
      knownDriver && driver->status == akseq::config::DriverStatus::Current);

  driverAkaoVer_->setText(
      knownDriver && driver->akaoVersion != akseq::config::AkaoVersion::Unknown
          ? QString::fromStdString(akseq::loc::tr(
                "driver.version",
                {{"version", std::string(akseq::config::akaoVersionName(driver->akaoVersion))}}))
          : (driverId == "ff4" ? QStringLiteral("SNES AKAO V1") : QStringLiteral("—")));

  // 4. Memory (ARAM)
  const bool overBudget = facts_.aramTotalBytes > 0 && facts_.aramUsedBytes > facts_.aramTotalBytes;
  aramStatusBadge_->setText(overBudget ? QStringLiteral("OVER BUDGET") : QStringLiteral("WITHIN BUDGET"));
  aramStatusBadge_->setObjectName(overBudget ? QStringLiteral("songBadgeAmber") : QStringLiteral("songBadgeGreen"));
  aramStatusBadge_->setStyleSheet(QStringLiteral("color: %1;")
                                      .arg(overBudget ? caution(theme_).name() : positive(theme_).name()));

  const long long cap = facts_.aramTotalBytes > 0 ? facts_.aramTotalBytes : 1;
  const int pct = static_cast<int>((static_cast<double>(facts_.aramUsedBytes) / static_cast<double>(cap)) * 100.0);
  aramBudgetVal_->setText(QStringLiteral("%1 KiB / %2 KiB (%3%)")
                              .arg(kib(facts_.aramUsedBytes))
                              .arg(kib(facts_.aramTotalBytes))
                              .arg(pct));

  meter_->setReading(QString(), facts_.aramUsedBytes, facts_.aramTotalBytes);

  aramBankVal_->setText(QStringLiteral("%1 KiB").arg(kib(facts_.aramBankBytes)));
  aramOpcodesVal_->setText(QStringLiteral("%1 KiB").arg(kib(facts_.aramOpcodesBytes)));
  aramDriverVal_->setText(QStringLiteral("%1 KiB").arg(kib(facts_.aramDriverBytes)));
  aramEchoVal_->setText(QStringLiteral("%1 KiB").arg(kib(facts_.aramEchoBytes)));

  // 5. DSP Reverb
  const char* presetName = nullptr;
  double extentMs = 0.0;
  for (const akseq::codec::snes::PsxReverbInfo& preset : akseq::codec::snes::psxReverbInfo()) {
    if (static_cast<int>(preset.type) == facts_.reverbType) {
      presetName = preset.name;
      extentMs = preset.longestPathMs;
    }
  }

  if (presetName != nullptr) {
    reverbButton_->setText(QStringLiteral("%1 (%2 ms)  •  Configure...")
                               .arg(QString::fromUtf8(presetName))
                               .arg(QString::number(extentMs, 'f', 1)));
    reverbDelayVal_->setText(QStringLiteral("%1 ms").arg(QString::number(extentMs, 'f', 1)));
  } else {
    reverbButton_->setText(QStringLiteral("None (Bypassed)  •  Configure..."));
    reverbDelayVal_->setText(QStringLiteral("0.0 ms"));
  }
  reverbButton_->setEnabled(facts_.loaded);

  reverbBufferVal_->setText(QStringLiteral("%1 Bytes").arg(facts_.aramEchoBytes));

  // 6. Playback & Polyphony
  if (facts_.hasLoop) {
    loopBadge_->setText(QStringLiteral("LOOPING ENABLED"));
    loopBadge_->setStyleSheet(QStringLiteral("color: %1;").arg(caution(theme_).name()));
    loopRangeVal_->setText(QStringLiteral("Tick %1 .. %2").arg(facts_.loopStart).arg(facts_.loopEnd));
  } else {
    loopBadge_->setText(QStringLiteral("NO LOOP DEFINED"));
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

  docStateVal_->setText(facts_.dirty ? QStringLiteral("Modified (Unsaved)") : QStringLiteral("Clean (Saved)"));
}

void SongPanel::retranslate() {
  for (QLabel* label : findChildren<QLabel*>()) {
    const QVariant key = label->property("locKey");
    if (!key.isValid()) continue;
    label->setText(QString::fromStdString(akseq::loc::tr(key.toString().toStdString())));
  }
  if (reverbButton_ != nullptr) {
    reverbButton_->setToolTip(QString::fromStdString(akseq::loc::tr("reverb.hint")));
  }
  refresh();
}

void SongPanel::openDriverMenu() {
  if (menu_ != nullptr) {
    menu_->hide();
    menu_->deleteLater();
    menu_ = nullptr;
  }

  std::vector<DriverMenu::Item> items;
  for (const akseq::config::MusicSystemDriver& driver : akseq::config::drivers()) {
    DriverMenu::Item item;
    item.text =
        QStringLiteral("%1   %2")
            .arg(QString::fromStdString(akseq::loc::tr(driver.title)),
                 QString::fromStdString(
                     akseq::loc::tr(akseq::config::driverStatusKey(driver.status))));
    item.id = QString::fromLatin1(driver.id.data(), static_cast<int>(driver.id.size()));
    item.buildPlays = driver.status == akseq::config::DriverStatus::Current;
    item.songOn = item.id == facts_.driverId;
    items.push_back(std::move(item));
  }
  if (items.empty()) return;

  menu_ = new DriverMenu(theme_, std::move(items), this);
  menu_->onPicked = [this](const QString& id) { emit driverChangeRequested(id); };

  const QPoint below = driverDown_->mapToGlobal(QPoint(0, driverDown_->height() + 2));
  menu_->move(below);
  const QScreen* display = screen();
  if (display != nullptr) {
    const QRect available = display->availableGeometry();
    QPoint target = menu_->pos();
    if (target.y() + menu_->height() > available.bottom()) {
      target.setY(std::max(available.top(),
                           driverDown_->mapToGlobal(QPoint(0, 0)).y() - menu_->height() - 2));
    }
    if (target.x() + menu_->width() > available.right()) {
      target.setX(std::max(available.left(), available.right() - menu_->width()));
    }
    menu_->move(target);
  }
  menu_->show();
  menu_->setFocus();
}

QString SongPanel::summary() const {
  const QString counts = QStringLiteral("loaded=%1 driver=%2 tracks=%3 notes=%4 channels=%5/%6")
                             .arg(facts_.loaded ? 1 : 0)
                             .arg(facts_.driverId.isEmpty() ? QStringLiteral("-") : facts_.driverId)
                             .arg(facts_.trackCount)
                             .arg(facts_.noteCount)
                             .arg(facts_.channelsUsed)
                             .arg(facts_.channelsBudget);
  const QString memory = QStringLiteral(" aramKiB=%1/%2 bankKiB=%3 driverKiB=%4 opcodesKiB=%5")
                             .arg(kib(facts_.aramUsedBytes))
                             .arg(kib(facts_.aramTotalBytes))
                             .arg(kib(facts_.aramBankBytes))
                             .arg(kib(facts_.aramDriverBytes))
                             .arg(kib(facts_.aramOpcodesBytes));
  const QString reverb = QStringLiteral(" reverbType=%1").arg(facts_.reverbType);
  const QString derived =
      QStringLiteral(" lengthSeconds=%1 bpm=%2 loop=%3 dirty=%4 title=\"%5\"")
          .arg(QString::number(facts_.lengthSeconds, 'f', 2))
          .arg(QString::number(facts_.bpm, 'f', 2))
          .arg(facts_.hasLoop ? QStringLiteral("%1..%2").arg(facts_.loopStart).arg(facts_.loopEnd)
                              : QStringLiteral("-"))
          .arg(facts_.dirty ? 1 : 0)
          .arg(facts_.title);
  return counts + memory + reverb + derived;
}

}  // namespace akseq::ui
