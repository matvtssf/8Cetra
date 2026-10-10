#include "song_panel.h"

#include "akseq/config/driver.h"
#include "akseq/codec/snes/akao_snes_v1.h"  // psxReverbInfo(): the preset names and delays the dialog shows
#include "akseq/loc/loc.h"  // every user-visible word in this pane comes from the catalog

#include <QFontMetrics>
#include <QFrame>
#include <QHBoxLayout>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMessageBox>
#include <QMouseEvent>
#include <QPainter>
#include <QPushButton>
#include <QScreen>
#include <QSizePolicy>
#include <QStringList>
#include <QVBoxLayout>

#include <algorithm>
#include <functional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace akseq::ui {

namespace {

// ===============================================================================================
// THE PALETTE GAPS, NAMED ONCE.
//
// Inventory §1.12.4 gives each element an RGB value; theme.h gives each role a TOKEN, and most line
// up exactly (panel background 26,29,37 -> panelBg 25,29,37; the section rule 40,47,61 -> gridLine
// 38,45,58; an idle field box 20,23,30 -> paneBg 19,22,29). Six roles do not, and they are all here
// rather than scattered:
//
//   1. The Win32 "this driver is playable", "within budget" and "the bank fits" text is GREEN
//      (180,226,186 / 168,210,176 / the meter's under-fill 64,138,104). The palette has no positive/
//      `ok` token: `positive()` is `effectVibrato`, the palette's only green. It is a LANE colour,
//      which is the gap.
//   2. The Win32 "another driver", "over budget", "priority still to do" and loop text is AMBER
//      (226,176,96 / 255,200,120 / 226,196,140). The palette's named `warning` is a RED (224,118,96),
//      which is the right token for a meter that has genuinely overflowed — the Win32 drew that one
//      red too (198,96,72) — but not for "this driver is not the current one". `caution()` is
//      `effectVelocity`, the palette's only amber: the second lane-colour gap.
//   3. The section heading tone (122,138,170) and the field label tone (126,138,162) are their own
//      grey-blue; the palette's `textDim` (150,161,180) is the nearest text level and is used for
//      both.
//   4. The drop-down's recessed surface (24,32,46) and its rim (58,72,96) have no control token of
//      their own: `panelAltBg` (32,37,47) and `border` (48,56,72) are used.
//   5. The Win32's New Song button is the tab's primary action and its palette has no primary-button
//      surface: it takes `controlBg` like Folder and is marked by its bright `accentHover` label.
//   6. The catalog has no UNIT for the memory figures (the Win32 hardcoded "KiB"; `song.aram.over`'s
//      `{over}` was built as "N KiB"). `kib()` therefore returns the NUMBER and every size on this
//      panel is read as KiB against the `driver.score.aram`/`song.aram.used`/`song.aram.total` words
//      around it. A key such as `song.aram.unit = KiB` is needed; see the report.
//
// If the Lead adds `ok`/`caution` tokens, `positive()` and `caution()` are the only two lines here
// that change.
QColor positive(const Theme& theme) { return theme.effectVibrato; }
QColor caution(const Theme& theme) { return theme.effectVelocity; }

// A metric used by all three painted controls.
constexpr int kRowHeight = 22;     // inventory elements 5, 12, 27: a field box / menu row is 22px
constexpr int kMeterHeight = 18;   // element 19
constexpr int kMenuInset = 2;      // element 27: the 2px inset around a menu row

// Every label's colour is either set ONCE by the pane-wide stylesheet in `applyStyle()` — through the
// object names below — or set per label here when it changes with the facts: the channels figure is
// green within budget and amber over it, the loop is amber only when there is one, and the over/under
// note swaps colour and sentence together. Splitting them that way is what lets `setTheme` restyle the
// whole pane without every static colour having to be re-stated: the stylesheet is rebuilt, the four
// facts-dependent labels go through `setTextColour` again in `refresh()`. The colour is always a
// `QColor::name()` of a Theme token, so no literal colour enters the pane (docs/16 §16.6).
void setTextColour(QWidget* widget, const QColor& colour) {
  widget->setStyleSheet(QStringLiteral("color: %1;").arg(colour.name()));
}

// Which pane-wide rule a readout's VALUE takes. `Dynamic` means no rule at all: the label is coloured
// from the facts in `refresh()`.
enum class ReadoutRole { Value, Dim, Dynamic };

const char* readoutRoleName(ReadoutRole role) {
  switch (role) {
    case ReadoutRole::Value: return "songValue";
    case ReadoutRole::Dim: return "songDim";
    case ReadoutRole::Dynamic: return nullptr;
  }
  return nullptr;
}

// A duration as m:ss. The shell's own transport readout formats time the same way
// (`shell.cpp:372`), and the Win32 Song tab's "%.2f s" cannot be ported as it stands: the "s" is a
// hardcoded English unit with no catalog key. Digits and a colon are layout, not words.
QString formatTime(double seconds) {
  const long long total = static_cast<long long>(seconds <= 0.0 ? 0.0 : seconds + 0.5);
  return QStringLiteral("%1:%2").arg(total / 60).arg(total % 60, 2, 10, QLatin1Char('0'));
}

// A byte count as whole KiB — the number only; the unit is the catalog's business (see gap 6 above).
//
// ROUNDED TO NEAREST, and that is deliberate rather than tidier-looking. The ARAM readout is a total over the
// same bytes these parts are printed from, and truncating each part independently made the parts sum to less
// than the total they are under — the Prelude's bank 483,216 B + sequence + a 9,904 B echo line printed as
// "471 / 5 / 9 = 485" beneath a readout of 486. Rounding each to nearest makes the printed parts add up to the
// printed total, which is the only way a breakdown can be read as one.
QString kib(long long bytes) {
  if (bytes < 0) bytes = 0;
  return QString::number((bytes + 512) / 1024);
}

// A SECTION HEADING and its 1px rule (element 4). One helper, so the eye learns the section rhythm
// once and no heading can be drawn at a different weight or rule colour than the others. Both take
// their colours from the pane-wide stylesheet by object name, so `setTheme` moves every heading at once.
//
// REMEMBER THE CATALOG KEY ON THE LABEL. `SongPanel::retranslate` re-words this pane after a language change
// by walking its labels for this property. Recording it here rather than threading a recorder through three
// helpers and every call site is what keeps the change to one line per helper (docs/21).
//
// The keys arrive as `std::string_view` and are NOT null-terminated, so the length is passed explicitly: a
// bare `fromLatin1(view.data())` would read whatever follows the view in memory.
void markLabel(QLabel* label, std::string_view key) {
  label->setProperty("locKey", QString::fromLatin1(key.data(), static_cast<int>(key.size())));
}

void addSection(QBoxLayout* column, std::string_view headingKey) {
  auto* holder = new QWidget();
  auto* box = new QVBoxLayout(holder);
  box->setContentsMargins(0, metrics::kPadSmall, 0, 0);
  box->setSpacing(2);

  auto* heading = new QLabel(QString::fromStdString(akseq::loc::tr(headingKey)), holder);
  markLabel(heading, headingKey);
  heading->setObjectName(QStringLiteral("songHeading"));
  box->addWidget(heading);

  auto* rule = new QFrame(holder);
  rule->setObjectName(QStringLiteral("songRule"));
  rule->setFixedHeight(1);
  box->addWidget(rule);

  column->addWidget(holder);
}

// A READOUT: a label above a value (element 6), returned so the caller can update the VALUE. The label
// is static catalog text and nothing in this pane changes one, so it is not handed back.
QLabel* addReadout(QBoxLayout* box, std::string_view labelKey, ReadoutRole role) {
  auto* cell = new QWidget();
  auto* column = new QVBoxLayout(cell);
  column->setContentsMargins(0, 0, 0, 0);
  column->setSpacing(1);

  auto* label = new QLabel(QString::fromStdString(akseq::loc::tr(labelKey)), cell);
  markLabel(label, labelKey);
  label->setObjectName(QStringLiteral("songCaption"));
  // Wrapped: the catalog's own labels are longer in some locales than in English ("HARDWARE CHANNELS"
  // against its Japanese), and a caption that forces its column wider would squeeze the other two.
  label->setWordWrap(true);
  column->addWidget(label);

  // Selectable: a bank name or a byte count is something the user may want to copy, and a readout that
  // cannot be copied is a screenshot. It is still not editable — the panel does not own the song.
  auto* value = new QLabel(cell);
  value->setTextInteractionFlags(Qt::TextSelectableByMouse);
  value->setWordWrap(true);
  if (const char* roleName = readoutRoleName(role)) {
    value->setObjectName(QString::fromLatin1(roleName));
  }
  column->addWidget(value);

  box->addWidget(cell, 1);
  return value;
}

// A FIELD: a label above a 22px box (elements 5 and 8). READ-ONLY, and that is a deliberate boundary:
// the interface this panel was built to carries no edit signal, so a field that accepted typing could
// not deliver the edit anywhere. The Win32 shell's "active field" amber rim is still honoured — a
// read-only field takes focus, so `:focus` is the state it maps onto.
QLineEdit* addField(QBoxLayout* box, std::string_view labelKey) {
  auto* cell = new QWidget();
  auto* column = new QVBoxLayout(cell);
  column->setContentsMargins(0, 0, 0, 0);
  column->setSpacing(1);

  auto* label = new QLabel(QString::fromStdString(akseq::loc::tr(labelKey)), cell);
  markLabel(label, labelKey);
  label->setObjectName(QStringLiteral("songCaption"));
  label->setWordWrap(true);
  column->addWidget(label);

  auto* field = new QLineEdit(cell);
  field->setObjectName(QStringLiteral("songField"));
  field->setReadOnly(true);
  field->setFixedHeight(kRowHeight);
  field->setFrame(false);
  column->addWidget(field);

  box->addWidget(cell, 1);
  return field;
}

}  // namespace

// ===============================================================================================
// AramMeter — elements 19 and 20: the bar, and the reading drawn in it.
//
// The bar answers "how full is it" before the digits are read — that is why the Win32 shell drew a bar
// rather than another number. The reading sits INSIDE the bar, inset 6px from the left, exactly as the
// Win32 drew it, so the two cannot separate.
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
    const QRect box = rect();
    painter.fillRect(box, theme_.windowBg);

    // A TOTAL OF ZERO IS "NO FIGURE ESTABLISHED", not "nothing fits and everything overflows": three of
    // the six drivers in the registry record no sample memory yet (driver.h: NES entries). Guarding here
    // is what keeps the meter from painting a full red bar for a driver whose budget is simply unknown.
    const bool over = totalBytes_ > 0 && usedBytes_ > totalBytes_;
    const long long capacity = totalBytes_ > 0 ? totalBytes_ : 1;
    double fraction = static_cast<double>(usedBytes_) / static_cast<double>(capacity);
    fraction = std::clamp(fraction, 0.0, 1.0);
    if (fraction > 0.0) {
      QRect filled = box;
      filled.setWidth(static_cast<int>(fraction * static_cast<double>(box.width())));
      painter.fillRect(filled, over ? theme_.warning : positive(theme_));
    }

    painter.setPen(theme_.border);
    painter.drawRect(box.adjusted(0, 0, -1, -1));

    if (!text_.isEmpty()) {
      painter.setPen(theme_.textPrimary);
      painter.drawText(box.adjusted(6, 0, -6, 0), Qt::AlignLeft | Qt::AlignVCenter, text_);
    }
  }

 private:
  Theme theme_;
  QString text_;
  long long usedBytes_ = 0;
  long long totalBytes_ = 0;
};

// ===============================================================================================
// DriverDropDown — elements 11, 12 and 13: the box, the value and the chevron.
//
// Painted rather than styled because THE VALUE'S COLOUR IS A FACT, not a state a stylesheet can know:
// the driver this build plays is green, any other is amber (element 12). The chevron is a third colour
// again (element 13). It takes focus and opens on Space/Return/the down arrow, which the Win32 control
// had no way to do at all — a mouse-only control is a control half the users do not have.
// ===============================================================================================
class SongPanel::DriverDropDown : public QWidget {
 public:
  explicit DriverDropDown(const Theme& theme, QWidget* parent = nullptr)
      : QWidget(parent), theme_(theme) {
    setMinimumHeight(kRowHeight);
    setFocusPolicy(Qt::StrongFocus);
    setCursor(Qt::PointingHandCursor);
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
  }

  // The panel sets this to open its menu; a callback rather than a signal so this class needs no moc
  // and cannot be connected to by anything outside the pane that owns it.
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
    const QRect box = rect();
    painter.fillRect(box, theme_.panelAltBg);
    painter.setPen(theme_.border);
    painter.drawRect(box.adjusted(0, 0, -1, -1));

    // Element 12: the value occupies the box inset 6 left / 20 right, so it cannot run under the
    // chevron, and it is elided rather than clipped.
    const QRect valueBox = box.adjusted(6, 0, -20, 0);
    painter.setPen(currentDriver_ ? positive(theme_) : caution(theme_));
    painter.drawText(valueBox, Qt::AlignLeft | Qt::AlignVCenter,
                     fontMetrics().elidedText(value_, Qt::ElideRight, valueBox.width()));

    const QRect chevronBox(box.right() - 18, box.top(), 16, box.height());
    painter.setPen(theme_.textDim);
    painter.drawText(chevronBox, Qt::AlignCenter, QString(QChar(u'\u25BC')));
  }

  void mousePressEvent(QMouseEvent* event) override {
    if (event->button() == Qt::LeftButton && onOpen) onOpen();
  }

  void keyPressEvent(QKeyEvent* event) override {
    switch (event->key()) {
      case Qt::Key_Space:
      case Qt::Key_Return:
      case Qt::Key_Enter:
      case Qt::Key_Down:
        if (onOpen) onOpen();
        return;
      default:
        break;
    }
    QWidget::keyPressEvent(event);
  }

 private:
  Theme theme_;
  QString value_;
  bool currentDriver_ = false;
};

// ===============================================================================================
// DriverMenu — elements 26 and 27: the menu, drawn over everything.
//
// A Qt::Popup widget is its own top-level window, so "over everything" is what the window system does
// rather than a z-order trick, and a click anywhere else closes it (Qt's own popup grab) — the Win32
// shell had to hand-code both. Two independent markers, as the Win32 had: the row of the driver the
// song is ON is filled (element 27's "selected"), and the text is green for the driver this BUILD plays
// and near-white for the rest. Those are different questions and the menu answers both.
// ===============================================================================================
class SongPanel::DriverMenu : public QWidget {
 public:
  struct Item {
    QString text;
    QString id;
    bool buildPlays = false;  // status == Current: this is the driver the app implements
    bool songOn = false;      // this is the driver the song is currently set to
  };

  DriverMenu(const Theme& theme, std::vector<Item> items, QWidget* parent = nullptr)
      : QWidget(parent, Qt::Popup), theme_(theme), items_(std::move(items)) {
    setMouseTracking(true);
    setFocusPolicy(Qt::StrongFocus);

    // Wide enough for the longest label, floored at 260 and capped at 460 — the inventory's own bounds
    // (menuW = min(max(sheetWidth/2,260),420)) expressed as what the content needs, since a Qt label
    // has no reason to be cut to a Win32 pixel guess.
    QFontMetrics textMetrics(theme_.uiFont());
    int menuWidth = 260;
    for (const Item& item : items_) {
      menuWidth = std::max(menuWidth, textMetrics.horizontalAdvance(item.text) + 24);
    }
    setFixedSize(std::min(menuWidth, 460),
                 static_cast<int>(items_.size()) * kRowHeight + kMenuInset * 2);
  }

  std::function<void(const QString&)> onPicked;

 protected:
  void paintEvent(QPaintEvent*) override {
    QPainter painter(this);
    const QRect box = rect();
    painter.fillRect(box, theme_.panelAltBg);

    for (std::size_t i = 0; i < items_.size(); ++i) {
      const QRect row = itemRect(i);
      if (row.bottom() > box.bottom()) break;
      if (static_cast<int>(i) == hovered_ || items_[i].songOn) {
        painter.fillRect(row, theme_.controlBgHover);
      }
      painter.setPen(items_[i].buildPlays ? positive(theme_) : theme_.textPrimary);
      painter.drawText(row.adjusted(8, 0, -6, 0), Qt::AlignLeft | Qt::AlignVCenter,
                       fontMetrics().elidedText(items_[i].text, Qt::ElideRight, row.width() - 14));
    }

    // The rim goes on last, or the filled row would paint over it.
    painter.setPen(theme_.borderStrong);
    painter.drawRect(box.adjusted(0, 0, -1, -1));
  }

  void mouseMoveEvent(QMouseEvent* event) override {
    const int hot = indexAt(event->position().toPoint());
    if (hot != hovered_) {
      hovered_ = hot;
      update();
    }
  }

  void mousePressEvent(QMouseEvent* event) override {
    const int picked = indexAt(event->position().toPoint());
    // Hidden BEFORE the pick is reported: the shell's answer may rebuild this pane, and a menu still on
    // screen over a rebuilt panel is the "control that does nothing" failure in a different costume.
    hide();
    if (picked >= 0 && onPicked) onPicked(items_[static_cast<std::size_t>(picked)].id);
  }

  void keyPressEvent(QKeyEvent* event) override {
    if (event->key() == Qt::Key_Escape) {
      hide();
      return;
    }
    QWidget::keyPressEvent(event);
  }

 private:
  [[nodiscard]] QRect itemRect(std::size_t index) const {
    const int top = kMenuInset + static_cast<int>(index) * kRowHeight;
    return QRect(kMenuInset, top, width() - kMenuInset * 2, kRowHeight);
  }

  [[nodiscard]] int indexAt(const QPoint& point) const {
    for (std::size_t i = 0; i < items_.size(); ++i) {
      if (itemRect(i).contains(point)) return static_cast<int>(i);
    }
    return -1;
  }

  Theme theme_;
  std::vector<Item> items_;
  int hovered_ = -1;
};

// ===============================================================================================

SongPanel::SongPanel(const Theme& theme, QWidget* parent) : QWidget(parent) {
  theme_ = theme;
  // The font is set on the pane and INHERITED: no child carries a font of its own, so `setTheme` moves
  // every label, button and painted control at once and none of them can drift to a stale point size.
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
  // The static label colours come from the stylesheet `applyStyle` just rebuilt; the four that depend on
  // the facts are re-applied below. Running the same path a fact change does is what stops a theme change
  // leaving half the pane on the old palette.
  refresh();
}

void SongPanel::build() {
  auto* column = new QVBoxLayout(this);
  column->setContentsMargins(metrics::kPad, metrics::kPad, metrics::kPad, metrics::kPad);
  column->setSpacing(metrics::kPadSmall);

  // ---- elements 1 and 2: the two buttons ------------------------------------------------
  //
  // These sat in the Win32 shell's sidebar column, beside the song list, so the whole tab was one screen:
  // choose a folder, make a new song, read what is loaded. In the Qt shell the buttons and the LIST are
  // both here now, because the shell's fixed left column is gone — "I don't want the file list as a left
  // column thing, I want it as a list in the Song tab". Reassembling the Win32 arrangement is the point:
  // the sidebar was that arrangement split across two columns by the toolkit, not by the design.
  auto* actions = new QHBoxLayout();
  actions->setSpacing(metrics::kPadSmall);

  folder_ = new QPushButton(QString::fromStdString(akseq::loc::tr("action.open")), this);
  folder_->setObjectName(QStringLiteral("songOpen"));
  folder_->setMinimumWidth(120);
  connect(folder_, &QPushButton::clicked, this, &SongPanel::folderRequested);
  actions->addWidget(folder_);

  newSong_ = new QPushButton(QString::fromStdString(akseq::loc::tr("action.newSong")), this);
  newSong_->setObjectName(QStringLiteral("songAction"));
  newSong_->setMinimumWidth(140);
  connect(newSong_, &QPushButton::clicked, this, &SongPanel::newSongRequested);
  actions->addWidget(newSong_);
  actions->addStretch(1);
  column->addLayout(actions);

  // ---- the song list, to the LEFT of the details, in this tab ---------------------------
  //
  // A ROW OF TWO COLUMNS, not a column of two rows: the list is a navigator and the details are what it
  // navigates, so side by side is how they read. The list takes the narrower share and does not stretch,
  // because a file name is a bounded thing and the facts beside it are not.
  auto* listAndDetail = new QHBoxLayout();
  listAndDetail->setSpacing(metrics::kPad);

  songList_ = new QListWidget(this);
  songList_->setObjectName(QStringLiteral("songList"));
  songList_->setUniformItemSizes(true);
  songList_->setFrameShape(QFrame::NoFrame);
  // 220 is the width the old left column gave the list (kSidebarWidth minus the rail), so moving it does
  // not change how much of a file name is readable.
  songList_->setFixedWidth(220);
  listAndDetail->addWidget(songList_);

  // ---- element 3: the detail panel, its background and its rim --------------------------
  detail_ = new QFrame(this);
  detail_->setObjectName(QStringLiteral("songDetail"));
  detail_->setFrameShape(QFrame::NoFrame);
  auto* detailColumn = new QVBoxLayout(detail_);
  detailColumn->setContentsMargins(12, 10, 12, 10);
  detailColumn->setSpacing(metrics::kPadSmall);
  // The details go into the two-column row beside the list, not straight into the pane column.
  listAndDetail->addWidget(detail_, 1);
  column->addLayout(listAndDetail, 1);

  // ---- element 7: the line that says there is nothing to describe ------------------------
  //
  // The Win32 shell drew ONLY this when no song was loaded, and the Qt panel keeps that shape: the whole
  // body is hidden rather than shown full of zeroes. Six empty fields would look like a song with no
  // title, no bank and a zero-length arrangement — a lie about a song that does not exist.
  nothing_ = new QLabel(QString::fromStdString(akseq::loc::tr("song.nothing")), detail_);
  markLabel(nothing_, "song.nothing");
  nothing_->setObjectName(QStringLiteral("songFaint"));
  // CENTRED, VERTICALLY AND HORIZONTALLY. The user's report: "In the Song tab, the 'no song is loaded' is not
  // centered." It was a plain widget in a top-aligned column, so it sat in the top-left corner of a large
  // empty panel — which reads as a caption for content that failed to appear rather than as the state of the
  // tab. The two stretches are what centre it: with the body hidden they take all the height between them,
  // and the body takes it back the moment a song is loaded.
  detailColumn->addStretch(1);
  detailColumn->addWidget(nothing_, 0, Qt::AlignHCenter);
  detailColumn->addStretch(1);

  body_ = new QWidget(detail_);
  auto* bodyColumn = new QVBoxLayout(body_);
  bodyColumn->setContentsMargins(0, 0, 0, 0);
  bodyColumn->setSpacing(metrics::kPadSmall);
  detailColumn->addWidget(body_, 1);

  // ---- elements 4, 5, 6, 8, 9: the SONG section -----------------------------------------
  addSection(bodyColumn, "song.section.identity");
  {
    // Element 8: the two fields share the width, so a long title cannot squeeze the file name to
    // nothing. `title` is what the user calls the song; `filename` is what an export will write, which
    // is why both are on screen — the Win32 note said the same thing.
    auto* fields = new QHBoxLayout();
    fields->setSpacing(12);
    title_ = addField(fields, "song.title");
    fileName_ = addField(fields, "song.filename");
    bodyColumn->addLayout(fields);
  }
  // Element 9: the file the song came from, its bank, and where the bank came from. The Win32 wrote
  // "file   (bank)" with hardcoded brackets; the punctuation here is a middle dot, which is layout
  // rather than a translated bracket style, and `bankSource` is a fact the inventory has room for.
  //
  // In its own row rather than straight into the column: a readout cell is laid out to TAKE the width it
  // is given, so a cell added to a vertical column would also swallow the column's spare height and push
  // the DRIVER section down the pane.
  {
    auto* row = new QHBoxLayout();
    bank_ = addReadout(row, "song.bank", ReadoutRole::Dim);
    bodyColumn->addLayout(row);
  }

  // ---- elements 10-17: the DRIVER section ------------------------------------------------
  addSection(bodyColumn, "song.section.driver");
  {
    auto* row = new QHBoxLayout();
    row->setSpacing(metrics::kPadSmall);

    // Element 10: the label keeps its own column so the drop-down starts at the same x on every row
    // below it, the way the Win32's 96px label box did.
    auto* driverLabel = new QLabel(QString::fromStdString(akseq::loc::tr("driver.label")), body_);
    markLabel(driverLabel, "driver.label");
    driverLabel->setObjectName(QStringLiteral("songCaption"));
    driverLabel->setFixedWidth(96);
    row->addWidget(driverLabel);

    // Elements 11-13 in one painted control, because the value inside it is coloured by a fact.
    driverDown_ = new DriverDropDown(theme_, body_);
    driverDown_->onOpen = [this]() { openDriverMenu(); };
    row->addWidget(driverDown_, 1);

    // Element 14: the Change button. A PLACEHOLDER and it says so — migration rewrites a song for
    // another driver's opcode set and no such rewrite exists yet. The Win32 shell showed a modal box
    // with the catalog's own explanation; the same two sentences are used here, so the button is
    // honest rather than silent.
    change_ = new QPushButton(QString::fromStdString(akseq::loc::tr("driver.change")), body_);
    change_->setObjectName(QStringLiteral("songChange"));
    change_->setToolTip(QString::fromStdString(akseq::loc::tr("driver.change.hint")));
    connect(change_, &QPushButton::clicked, this, [this]() {
      QMessageBox::information(this,
                               QString::fromStdString(akseq::loc::tr("driver.dialog.title")),
                               QString::fromStdString(akseq::loc::tr("driver.dialog.note")));
    });
    row->addWidget(change_);
    bodyColumn->addLayout(row);
  }
  {
    // Elements 15 and 16: the AKAO version the song is encoded in, and the driver's channel-allocation
    // rule — the explanation the user asked for by name ("we need to explain that channels are
    // typically mapped 1 to 1 in this driver").
    auto* row = new QHBoxLayout();
    row->setSpacing(metrics::kPadSmall);
    version_ = new QLabel(body_);
    version_->setObjectName(QStringLiteral("songDim"));
    row->addWidget(version_, 1);
    alloc_ = new QLabel(body_);
    alloc_->setObjectName(QStringLiteral("songValue"));
    row->addWidget(alloc_, 2);
    bodyColumn->addLayout(row);
  }
  // Element 17: the channel-priority effect, stated as MISSING only where it really is.
  //
  // THIS LINE USED TO BE A LIE ABOUT THIS BUILD. It is gated on `channelPriorityEffect`, which is true for FF7 as
  // well — so the pane told the user "NOT IMPLEMENTED YET - needs the effect that alternates a channel so a
  // release rings" while the line directly ABOVE it said the same release "may take another channel", and the
  // player has in fact implemented exactly that since `0xF8 AlternateVoiceOn`: alternate voices are allocated,
  // notes alternate between primary and alternate, and the release rate is applied (`Player`, and
  // tests/alternate_voice.cpp on Tifa's Theme, 18 songs use it). A pane that denies a working feature is worse
  // than one that omits it, and the two adjacent sentences contradicted each other on screen.
  //
  // What is NOT implemented is the OTHER rule: `ChannelAllocation::LowestPriority` — FF8's and FF9's "take the
  // lowest-priority free voice, whatever the track" — which exists only as a registry value and is implemented
  // nowhere in `core/`. That is what this note now says, and what it is gated on.
  priority_ = new QLabel(QString::fromStdString(akseq::loc::tr("driver.priority.todo")), body_);
  markLabel(priority_, "driver.priority.todo");
  priority_->setObjectName(QStringLiteral("songWarn"));
  priority_->setWordWrap(true);
  bodyColumn->addWidget(priority_);

  // ---- elements 18-23: the MEMORY section ------------------------------------------------
  addSection(bodyColumn, "song.section.memory");
  {
    // Element 18: THE THREE NUMBERS THE USER ASKED TO SEE TOGETHER, and they are three different
    // numbers: TRACKS is the song's own part count (bounded only by the driver's track mask),
    // HARDWARE CHANNELS is what the driver can sound against what the song needs, and ARAM is sample
    // memory. Collapsing them is the mistake `core/include/akseq/config/driver.h` exists to prevent.
    auto* row = new QHBoxLayout();
    row->setSpacing(12);
    tracks_ = addReadout(row, "driver.score.tracks", ReadoutRole::Dynamic);
    channels_ = addReadout(row, "driver.score.channels", ReadoutRole::Dynamic);
    aram_ = addReadout(row, "driver.score.aram", ReadoutRole::Value);
    bodyColumn->addLayout(row);
  }
  // Elements 19 and 20: the bar and the reading inside it.
  meter_ = new AramMeter(theme_, body_);
  bodyColumn->addWidget(meter_);

  // Element 21: what the number is made of. The driver figure is an ESTIMATE and is marked with a
  // locale-neutral tilde rather than the Win32's hardcoded English "(est.)".
  breakdown_ = new QLabel(body_);
  breakdown_->setObjectName(QStringLiteral("songDim"));
  breakdown_->setWordWrap(true);
  bodyColumn->addWidget(breakdown_);

  // Element 22: over budget, or fits. The user: "We should not have limits (everything should always
  // play back), but we should show hardware limits at the very least." So this is a WARNING and never a
  // refusal. Its colour depends on the answer, so it is one of the four facts-coloured labels.
  note_ = new QLabel(body_);
  note_->setWordWrap(true);
  bodyColumn->addWidget(note_);

  // ---- THE REVERB PRESET --------------------------------------------------------------------------------
  //
  // IN THE MEMORY SECTION, because it is the one figure here that is a SETTING: the "echo" share of the ARAM
  // budget is the chosen preset's delay line, so this row is what the budget responds to. A READOUT plus a
  // button rather than a drop-down, so the numbers live in the dialog where they can be compared side by side;
  // a combo box would show six names and none of the reasons to prefer one.
  //
  // IT IS SONG-WIDE. `Sequence::reverbType` is one halfword in the sequence header, so this belongs in the pane
  // that describes the SONG — not on a track's effect lane, which is a time series for one track.
  {
    auto* row = new QHBoxLayout();
    row->setSpacing(metrics::kPadSmall);
    reverb_ = addReadout(row, "song.reverb", ReadoutRole::Value);
    reverbButton_ = new QPushButton(QStringLiteral("..."), body_);
    reverbButton_->setObjectName(QStringLiteral("songReverbButton"));
    reverbButton_->setToolTip(QString::fromStdString(akseq::loc::tr("reverb.hint")));
    reverbButton_->setFixedWidth(28);
    connect(reverbButton_, &QPushButton::clicked, this, &SongPanel::reverbRequested);
    row->addWidget(reverbButton_, 0, Qt::AlignBottom);
    bodyColumn->addLayout(row);
  }

  // Element 23: the two export ceilings the user named, as their own lines.
  limitChannels_ = new QLabel(QString::fromStdString(akseq::loc::tr("driver.limit.channels")), body_);
  markLabel(limitChannels_, "driver.limit.channels");
  limitChannels_->setObjectName(QStringLiteral("songDim"));
  limitChannels_->setWordWrap(true);
  bodyColumn->addWidget(limitChannels_);

  limitAram_ = new QLabel(QString::fromStdString(akseq::loc::tr("driver.limit.aram")), body_);
  markLabel(limitAram_, "driver.limit.aram");
  limitAram_->setObjectName(QStringLiteral("songDim"));
  limitAram_->setWordWrap(true);
  bodyColumn->addWidget(limitAram_);

  // ---- element 24: the song's own derived facts ------------------------------------------
  //
  // THREE SELF-CONTAINED PHRASES RATHER THAN LABEL + VALUE, and that is the one structural change from
  // the inventory. Two of the three Win32 "labels" here were not labels: `transport.bpm` is the
  // sentence "{value} bpm" and `transport.position` is "{elapsed} / {total}". Drawn as a label they
  // printed their own placeholders, because `loc::tr` leaves an unresolved placeholder visible
  // (`core/src/loc/loc.cpp:39`) — a visible defect the inventory's own §F #4 class records. Qt fills
  // them, so each cell reads as the sentence it is. The LENGTH is the total half of the position
  // sentence; the shell's own ribbon shows the same pair ("0:00 / 1:23") while stopped.
  {
    auto* row = new QHBoxLayout();
    row->setSpacing(12);
    length_ = new QLabel(body_);
    length_->setObjectName(QStringLiteral("songValue"));
    row->addWidget(length_, 1);

    bpm_ = new QLabel(body_);
    bpm_->setObjectName(QStringLiteral("songValue"));
    row->addWidget(bpm_, 1);

    // The loop is amber when there IS one and dim when there is not, so it is the third
    // facts-coloured label and takes no role from the stylesheet.
    loop_ = new QLabel(body_);
    row->addWidget(loop_, 1);
    bodyColumn->addLayout(row);
  }

  // Element 25: edited or clean. The panel cannot know when an edit reached disk, so it reports the
  // fact it was given — a marker that never clears is worse than none.
  state_ = new QLabel(body_);
  state_->setObjectName(QStringLiteral("songDim"));
  bodyColumn->addWidget(state_);

  // The content ends at the top of the pane, so a tall window does not stretch the gaps between the
  // three sections into three separate places.
  bodyColumn->addStretch(1);
}

void SongPanel::applyStyle() {
  // THE PANE-WIDE STYLESHEET holds the frame's surface and rim, the three buttons, the two fields, and
  // the colours of every label whose colour is fixed. The four labels whose colour IS a fact are set in
  // `refresh()`. Colours are `.name()` of a Theme token (docs/16 §16.6), never a literal.
  const QString frame = QStringLiteral(
                            "QFrame#songDetail { background: %1; border: 1px solid %2;"
                            " border-radius: %3px; }"
                            "QPushButton { border-radius: %3px; padding: 3px 10px; }"
                            "QPushButton#songOpen, QPushButton#songFolder { background: %4; color: %5;"
                            " border: 1px solid %2; }"
                            "QPushButton#songOpen:hover, QPushButton#songFolder:hover { background: %6; }"
                            "QPushButton#songOpen:pressed, QPushButton#songFolder:pressed { background: %7; }"
                            "QPushButton#songChange { background: %4; color: %5;"
                            " border: 1px solid %2; }"
                            "QPushButton#songChange:hover { background: %6; }"
                            "QPushButton#songChange:pressed { background: %7; }")
                            .arg(theme_.panelBg.name())
                            .arg(theme_.border.name())
                            .arg(metrics::kRadius)
                            .arg(theme_.controlBg.name())
                            .arg(theme_.textPrimary.name())
                            .arg(theme_.controlBgHover.name())
                            .arg(theme_.controlBgPressed.name());

  // The New Song button is the pane's PRIMARY action and the palette has no primary-button surface: it
  // is marked by its bright `accentHover` label over the same control surface, with the raised border.
  const QString action = QStringLiteral(
                             "QPushButton#songAction { background: %1; color: %2;"
                             " border: 1px solid %3; }"
                             "QPushButton#songAction:hover { background: %4; }"
                             "QPushButton#songAction:pressed { background: %5; }")
                             .arg(theme_.controlBg.name())
                             .arg(theme_.accentHover.name())
                             .arg(theme_.borderStrong.name())
                             .arg(theme_.controlBgHover.name())
                             .arg(theme_.controlBgPressed.name());

  // A read-only field is still a field: idle it is the recessed `paneBg` with the standard rim, and on
  // focus it takes the Win32 "active field" pair — the raised control surface with the amber rim.
  const QString fields = QStringLiteral(
                             "QLineEdit#songField { background: %1; color: %2;"
                             " border: 1px solid %3; border-radius: %4px; padding: 1px 4px; }"
                             "QLineEdit#songField:focus { background: %5; color: %6;"
                             " border: 1px solid %6; }")
                             .arg(theme_.paneBg.name())
                             .arg(theme_.textPrimary.name())
                             .arg(theme_.border.name())
                             .arg(metrics::kRadius)
                             .arg(theme_.controlBgHover.name())
                             .arg(caution(theme_).name());

  // THE LABELS THAT NEVER CHANGE COLOUR. They take it from these six rules, so `setTheme` moves them
  // with the sheet. The four labels whose colour IS a fact (tracks, channels, the over/under note and
  // the loop) carry no role at all and are coloured by `refresh()` — a pane-wide rule for them would
  // have to be rebuilt on every `setFacts`.
  const QString labels = QStringLiteral(
                             "QLabel#songHeading { color: %1; font-weight: bold; }"
                             "QLabel#songCaption { color: %1; }"
                             "QLabel#songDim { color: %1; }"
                             "QLabel#songFaint { color: %2; }"
                             "QLabel#songValue { color: %3; }"
                             "QLabel#songWarn { color: %4; }"
                             "QFrame#songRule { background: %5; border: none; }")
                             .arg(theme_.textDim.name())
                             .arg(theme_.textFaint.name())
                             .arg(theme_.textPrimary.name())
                             .arg(caution(theme_).name())
                             .arg(theme_.gridLine.name());

  setStyleSheet(frame + action + fields + labels);
}

void SongPanel::setFacts(const SongFacts& facts) {
  facts_ = facts;
  refresh();
}

void SongPanel::refresh() {
  const bool loaded = facts_.loaded;
  nothing_->setVisible(!loaded);
  body_->setVisible(loaded);

  // The registry is the single source of a driver's NAME, STATUS, version, allocation rule and its
  // channel-priority declaration; the numbers (channels, ARAM, track limit) arrive in the facts,
  // because the shell has already resolved them against the loaded song. An id this build does not have
  // is a REAL state — a settings file written by a later build — so it is said, not silently shown as
  // FF7 (which is what the Win32 readouts did).
  const std::string driverId = facts_.driverId.toStdString();
  const akseq::config::MusicSystemDriver* driver = akseq::config::driverById(driverId);
  const bool knownDriver = driver != nullptr;

  // ---- SONG ------------------------------------------------------------------------------
  title_->setText(facts_.title);
  fileName_->setText(facts_.fileName);
  QStringList provenance;
  if (!facts_.fileName.isEmpty()) provenance += facts_.fileName;
  if (!facts_.bankName.isEmpty()) provenance += facts_.bankName;
  if (!facts_.bankSource.isEmpty()) provenance += facts_.bankSource;
  bank_->setText(provenance.join(QStringLiteral("   ·   ")));

  // ---- DRIVER ----------------------------------------------------------------------------
  driverDown_->setValue(
      knownDriver
          ? QStringLiteral("%1   [%2]")
                .arg(QString::fromStdString(akseq::loc::tr(driver->title)))
                .arg(QString::fromStdString(
                    akseq::loc::tr(akseq::config::driverStatusKey(driver->status))))
          : QString::fromStdString(akseq::loc::tr("driver.unknown")),
      knownDriver && driver->status == akseq::config::DriverStatus::Current);

  version_->setText(
      knownDriver
          ? QString::fromStdString(akseq::loc::tr(
                "driver.version",
                {{"version", std::string(akseq::config::akaoVersionName(driver->akaoVersion))}}))
          : QString());
  alloc_->setText(
      knownDriver
          ? QString::fromStdString(
                akseq::loc::tr(akseq::config::channelAllocationKey(driver->allocation)))
          : QString());
  priority_->setVisible(knownDriver &&
                        driver->allocation == akseq::config::ChannelAllocation::LowestPriority);

  // ---- MEMORY ----------------------------------------------------------------------------
  //
  // TRACKS and the driver's own track limit. `maxTracks` 0 means "no architectural limit" (driver.h),
  // and then there is no second number to show rather than a misleading "/ 0".
  const bool tracksOver = facts_.maxTracks > 0 && facts_.trackCount > facts_.maxTracks;
  tracks_->setText(facts_.maxTracks > 0
                       ? QStringLiteral("%1 / %2").arg(facts_.trackCount).arg(facts_.maxTracks)
                       : QString::number(facts_.trackCount));
  setTextColour(tracks_, tracksOver ? caution(theme_) : theme_.textPrimary);

  // HARDWARE CHANNELS: what the song needs, against what the driver can sound. The Win32 showed the
  // BUDGET here and repeated it inside its own warning ("24   (of 24)"); the fact that matters is the
  // pair, and `song.channels.of` is the catalog's own "of {count}" suffix for exactly this comparison.
  const bool channelsOver =
      facts_.channelsBudget > 0 && facts_.channelsUsed > facts_.channelsBudget;
  channels_->setText(
      facts_.channelsBudget > 0
          ? QStringLiteral("%1 %2")
                .arg(facts_.channelsUsed)
                .arg(QString::fromStdString(akseq::loc::tr(
                    "song.channels.of", {{"count", std::to_string(facts_.channelsBudget)}})))
          : QString::number(facts_.channelsUsed));
  setTextColour(channels_, channelsOver ? caution(theme_) : positive(theme_));

  aram_->setText(kib(facts_.aramTotalBytes));

  meter_->setReading(QStringLiteral("%1 %2  /  %3 %4")
                         .arg(QString::fromStdString(akseq::loc::tr("song.aram.used")))
                         .arg(kib(facts_.aramUsedBytes))
                         .arg(QString::fromStdString(akseq::loc::tr("song.aram.total")))
                         .arg(kib(facts_.aramTotalBytes)),
                     facts_.aramUsedBytes, facts_.aramTotalBytes);

  // TWO PARTS, NOT THREE. The middle one printed the driver's estimated resident share as
  // `DRIVER MODE ~0` — a caption meant to name the driver, used as a size label, over a number that is always
  // zero because the estimate it came from was removed from the budget. A row whose value never changes and
  // whose label belongs to something else is furniture, not information.
  breakdown_->setText(QStringLiteral("%1 %2    %3 %4")
                          .arg(QString::fromStdString(akseq::loc::tr("song.bank")))
                          .arg(kib(facts_.aramBankBytes))
                          .arg(QString::fromStdString(akseq::loc::tr("song.opcodes")))
                          .arg(kib(facts_.aramOpcodesBytes)));

  // A total of zero is "no budget established", not "everything overflows" — the same guard the meter
  // makes, for the same reason (the NES registry entries record no sample memory).
  const bool overMemory =
      facts_.aramTotalBytes > 0 && facts_.aramUsedBytes > facts_.aramTotalBytes;
  if (overMemory) {
    note_->setText(QString::fromStdString(akseq::loc::tr(
        "song.aram.over",
        {{"over", kib(facts_.aramUsedBytes - facts_.aramTotalBytes).toStdString()}})));
    setTextColour(note_, caution(theme_));
  } else {
    note_->setText(QString::fromStdString(akseq::loc::tr("song.aram.fit")));
    setTextColour(note_, theme_.textDim);
  }

  // ---- THE REVERB PRESET: the one row in this section made of a SETTING ----------------------------------
  //
  // The preset's own extent is shown beside its name because that is the number a user is choosing between: the
  // seven presets are fixed characters with different tails, and "Half Echo" alone says nothing about how long
  // it is. The name itself is NOT translated — it is the hardware's own name for the register set, the same
  // choice `akaoVersionName` and the instrument names make.
  if (reverb_ != nullptr) {
    const char* presetName = nullptr;
    double extentMs = 0.0;
    for (const akseq::codec::snes::PsxReverbInfo& preset : akseq::codec::snes::psxReverbInfo()) {
      if (static_cast<int>(preset.type) == facts_.reverbType) {
        presetName = preset.name;
        extentMs = preset.longestPathMs;
      }
    }
    if (presetName != nullptr) {
      reverb_->setText(QStringLiteral("%1  %2 %3")
                           .arg(QString::fromUtf8(presetName))
                           .arg(QString::number(extentMs, 'f', 1))
                           .arg(QString::fromStdString(akseq::loc::tr("reverb.unit.ms"))));
    } else {
      // Type 0, or a type past the table, means NO reverb — a state rather than a missing value. A dash says so
      // without inventing a preset name for it.
      reverb_->setText(QStringLiteral("-"));
    }
    if (reverbButton_ != nullptr) reverbButton_->setEnabled(facts_.loaded);
  }

  // ---- the derived facts ------------------------------------------------------------------
  length_->setText(QString::fromStdString(akseq::loc::tr(
      "transport.position",
      {{"elapsed", formatTime(0.0).toStdString()},
       {"total", formatTime(facts_.lengthSeconds).toStdString()}})));
  bpm_->setText(QString::fromStdString(akseq::loc::tr(
      "transport.bpm", {{"value", QString::number(facts_.bpm, 'f', 2).toStdString()}})));
  loop_->setText(facts_.hasLoop
                     ? QStringLiteral("%1 %2..%3")
                           .arg(QString::fromStdString(akseq::loc::tr("instrument.loop")))
                           .arg(facts_.loopStart)
                           .arg(facts_.loopEnd)
                     : QString::fromStdString(akseq::loc::tr("transport.loop.none")));
  setTextColour(loop_, facts_.hasLoop ? caution(theme_) : theme_.textDim);

  state_->setText(
      QString::fromStdString(akseq::loc::tr(facts_.dirty ? "status.edited" : "status.clean")));
}

// RE-WORD THE PANE (docs/21).
//
// THE DEFECT THIS CLOSES, seen in a screenshot rather than inferred: after switching to Japanese at runtime,
// the menus, the ribbon and the File pane were Japanese while this tab still read "Open…", "New Song…" and
// "no song is loaded". Every one of those words is built once in `build()`, and nothing re-ran those lookups.
//
// TWO HALVES, because the pane has two kinds of word. The captions and headings are static catalog text, and
// each remembers its key as a `locKey` property (set where it is created), so the walk below re-resolves them
// all without a second table of keys. The rest are SENTENCES ABOUT THE SONG — the driver title, the ARAM
// breakdown, the length row — and those re-resolve inside `refresh()`, which is why it is called last rather
// than the wording being repeated here.
void SongPanel::retranslate() {
  for (QLabel* label : findChildren<QLabel*>()) {
    const QVariant key = label->property("locKey");
    if (!key.isValid()) continue;
    label->setText(QString::fromStdString(akseq::loc::tr(key.toString().toStdString())));
  }
  if (folder_ != nullptr) folder_->setText(QString::fromStdString(akseq::loc::tr("action.open")));
  if (newSong_ != nullptr) newSong_->setText(QString::fromStdString(akseq::loc::tr("action.newSong")));
  if (change_ != nullptr) {
    change_->setText(QString::fromStdString(akseq::loc::tr("driver.change")));
    change_->setToolTip(QString::fromStdString(akseq::loc::tr("driver.change.hint")));
  }
  // The "..." button is punctuation and needs no re-wording, but its TOOLTIP is a sentence and would otherwise
  // stay in the language the pane was built in (docs/21).
  if (reverbButton_ != nullptr) {
    reverbButton_->setToolTip(QString::fromStdString(akseq::loc::tr("reverb.hint")));
  }
  refresh();
}

void SongPanel::openDriverMenu() {
  // ONE MENU AT A TIME. It lives as a child of this pane, so closing it and re-opening it after a theme
  // change cannot leave a stale copy of the palette on screen.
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

  // Element 26: directly under the drop-down, clamped to the screen. A menu that opens off the bottom of
  // the display is a menu whose last driver cannot be chosen.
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
  // Built in three pieces, each with single-digit placeholders: a `%10`-and-up template is the one place
  // Qt's `arg()` can be misread, and a diagnostic line is not worth a subtle bug.
  const QString counts = QStringLiteral("loaded=%1 driver=%2 tracks=%3 notes=%4 channels=%5/%6")
                             .arg(facts_.loaded ? 1 : 0)
                             .arg(facts_.driverId.isEmpty() ? QStringLiteral("-") : facts_.driverId)
                             .arg(facts_.trackCount)
                             .arg(facts_.noteCount)
                             .arg(facts_.channelsUsed)
                             .arg(facts_.channelsBudget);
  // THE SAME FORMATTER THE PANE AND THE VISIBLE ROWS USE, not a second `/ 1024`. This line is the headless
  // evidence for what the ARAM pane says, so a diagnostic that rounds differently from the thing it is evidence
  // FOR is worse than no diagnostic: it read "bankKiB=471" under a pane printing "samples 472K", and every
  // number quoted from a report would have been a kilobyte off the number on screen.
  const QString memory = QStringLiteral(" aramKiB=%1/%2 bankKiB=%3 driverKiB=%4 opcodesKiB=%5")
                             .arg(kib(facts_.aramUsedBytes))
                             .arg(kib(facts_.aramTotalBytes))
                             .arg(kib(facts_.aramBankBytes))
                             .arg(kib(facts_.aramDriverBytes))
                             .arg(kib(facts_.aramOpcodesBytes));
  // The reverb preset's TYPE, not its name: a diagnostic line, and the type is the value the header holds and
  // the edit writes — the name is for the screen.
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
