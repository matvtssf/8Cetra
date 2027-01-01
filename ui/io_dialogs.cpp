// Import / export for the Qt shell — implementation. See io_dialogs.h for the contract and the two
// Win32 bugs this shape exists to prevent (the unmasked WAV render, and the missing path encoding).
//
// EVERY function in this file has the same three-part shape, deliberately:
//   1. ask for a path (and return QUIETLY on cancel — a cancel is a decision, not a failure);
//   2. hand that path to the core's own call;
//   3. report through `QString* error` and return a bool, never an exception.
//
// Returning early on cancel leaves `*error` empty rather than setting it: a caller that wants to say
// "export cancelled" in the status bar asks `error->isEmpty()`, and a caller that only reports failures
// needs no special case for the dialog being dismissed.

#include "io_dialogs.h"
#include "dialog_chrome.h"
#include "loading_progress.h"
#include "midi_import_dialog.h"  // the MIDI import optimization modal (docs/153)

#include "playback.h"  // the audition columns call playAuditionFromBank on the shell's own player

#include "theme.h"

#include "akseq/base/error.h"
#include "akseq/chip/spu_reverb.h"  // the reverb presets this modal's reverb row offers
#include "akseq/edit/effect_lanes.h"
#include "akseq/edit/song_edit.h"
#include "akseq/loc/loc.h"
#include "akseq/midi/midi_io.h"
#include "akseq/play/player.h"
#include "akseq/psf/psf_file.h"
#include "akseq/sf2/sf2_export.h"

#include <chrono>
#include <cstdio>
#include <thread>
#include <QTimer>
#include <QByteArray>
#include <QCheckBox>  // the mapper's "noise" checkbox on the source's noise row
#include <QComboBox>
#include <QAbstractItemView>
#include <QCoreApplication>  // the driver-status document is found beside the executable first
#include <QDir>
#include <QEvent>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QFormLayout>
#include <QFrame>
#include <QHBoxLayout>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QMouseEvent>
#include <QTimer>
#include <QPushButton>
#include <QScrollArea>
#include <QSortFilterProxyModel>
#include <QStringList>
#include <QFontMetrics>
#include <QGridLayout>
#include <QSpinBox>
#include <QStandardItemModel>
#include <QStyle>
#include <QToolButton>
#include <QScreen>
#include <QVBoxLayout>
#include <QWidget>
#include <QWindow>  // startSystemMove: the frameless dialogs' own drag

#include <algorithm>
#include <cstddef>
#include <functional>
#include <memory>
#include <span>
#include <string>
#include <vector>

namespace akseq::ui {

// PLACEHOLDER: the modal preview engine was defined in this file; a git checkout destroyed it.
class ImportPreviewEngine {};



namespace {

// MAKES A QFrame BEHAVE AS A BUTTON, for the Open modal's two cards. A QPushButton with a layout inside it
// sizes from its own empty hint and squashes the layout (measured: the card's two lines overlapped into one
// unreadable band, and setting the height from the layout's hint did not fix it). A frame honours its layout
// properly, so the frame gets the layout and this gives it the click and keyboard behaviour a button has.
class CardClickFilter : public QObject {
 public:
  CardClickFilter(std::function<void()> onActivate, QObject* parent)
      : QObject(parent), onActivate_(std::move(onActivate)) {}

 protected:
  bool eventFilter(QObject* watched, QEvent* event) override {
    switch (event->type()) {
      case QEvent::MouseButtonPress: {
        // THE PRESS IS CONSUMED, so the release is guaranteed to arrive here even though the dialog's own
        // handler starts a system move on a left press. Without this the card's activation was decided by
        // whichever handler the platform delivered first, and a click on a card did nothing.
        auto* me = static_cast<QMouseEvent*>(event);
        if (me->button() == Qt::LeftButton) {
          pressed_ = true;
          return true;
        }
        break;
      }
      case QEvent::MouseButtonRelease: {
        auto* me = static_cast<QMouseEvent*>(event);
        // Release inside the card, which is what a button does - a press that drags off must not fire.
        if (me->button() == Qt::LeftButton && pressed_) {
          pressed_ = false;
          if (watched->isWidgetType()) {
            auto* w = static_cast<QWidget*>(watched);
            if (w->rect().contains(me->position().toPoint())) {
              onActivate_();
              return true;
            }
          }
        }
        break;
      }
      case QEvent::KeyPress: {
        auto* ke = static_cast<QKeyEvent*>(event);
        if (ke->key() == Qt::Key_Return || ke->key() == Qt::Key_Enter || ke->key() == Qt::Key_Space) {
          onActivate_();
          return true;
        }
        break;
      }
      default:
        break;
    }
    return QObject::eventFilter(watched, event);
  }

 private:
  std::function<void()> onActivate_;
  bool pressed_ = false;
};

// The SPU's native rate, the same constant the live path and the Win32 export used. Given to the Player
// and to `writeWav` from ONE place, so a WAV's header cannot claim a rate the render did not use.
constexpr unsigned kSampleRate = 44100;

// The core's `std::string` failure text as a `QString*` failure text.
void setError(QString* error, const std::string& message) {
  if (error != nullptr) *error = QString::fromStdString(message);
}

// A core error with no prose of its own (MIDI and SF2 set one; the edit path always does). The code name
// is the honest fallback — it is stable and machine-readable, which is more than an empty message is.
void setError(QString* error, const akseq::base::Error& failure) {
  if (error == nullptr) return;
  *error = failure.detail.empty() ? QString::fromStdString(akseq::base::codeName(failure.code))
                                  : QString::fromStdString(failure.detail);
}

// Ensure the chosen file carries `extension`. The dialog's own filter already suggests it and
// `DefaultSuffix` would apply it on close, but those are two separate mechanisms and a user who types a
// bare name into the filename box can bypass both — and the core writers key off the path they are
// given, not off a filter.
[[nodiscard]] QString withExtension(const QString& path, const QString& extension) {
  if (path.isEmpty()) return path;
  if (QFileInfo(path).suffix().compare(extension, Qt::CaseInsensitive) == 0) return path;
  return path + QLatin1Char('.') + extension;
}

// THE TRANSPOSE RANGE, in semitones. Raised from 24 to 48 when the FF4 set needed four octaves between the
// source sample and the FF7 one it maps to (docs/17): "36 semitones did not fit in the old range".
constexpr int kMaxTranspose = 48;

// THE FLOOR FOR THE VALUE BOX, in pixels. Three characters ("-48") plus the stylesheet's padding and a
// caret's worth of room: sized comfortably so the widest value fits without clipping or obscuring.
constexpr int kTransposeBoxMinWidth = 52;

// Auto-select text on click/focus so typing immediately replaces the existing number.
class TransposeInputFilter : public QObject {
 public:
  explicit TransposeInputFilter(QObject* parent = nullptr) : QObject(parent) {}

 protected:
  bool eventFilter(QObject* watched, QEvent* event) override {
    if (event->type() == QEvent::FocusIn) {
      if (auto* le = qobject_cast<QLineEdit*>(watched)) {
        QTimer::singleShot(0, le, &QLineEdit::selectAll);
      }
    } else if (event->type() == QEvent::MouseButtonPress) {
      if (auto* le = qobject_cast<QLineEdit*>(watched)) {
        if (!le->hasFocus()) {
          le->setFocus();
          le->selectAll();
          return true;
        }
      }
    }
    return QObject::eventFilter(watched, event);
  }
};

class TransposeSpinBox : public QSpinBox {
 public:
  explicit TransposeSpinBox(QWidget* parent = nullptr) : QSpinBox(parent) {
    setObjectName(QStringLiteral("mapTransposeBox"));
    setButtonSymbols(QAbstractSpinBox::NoButtons);
    setRange(-kMaxTranspose, kMaxTranspose);
    setKeyboardTracking(false);
    setAccelerated(true);
    setAlignment(Qt::AlignCenter);
    if (lineEdit() != nullptr) {
      lineEdit()->setAlignment(Qt::AlignCenter);
      lineEdit()->installEventFilter(new TransposeInputFilter(this));
    }
  }

 protected:
  void resizeEvent(QResizeEvent* event) override {
    QSpinBox::resizeEvent(event);
    if (lineEdit() != nullptr) {
      lineEdit()->setGeometry(rect().adjusted(2, 1, -2, -1));
    }
  }

  void focusInEvent(QFocusEvent* event) override {
    QSpinBox::focusInEvent(event);
    if (lineEdit() != nullptr) {
      QTimer::singleShot(0, lineEdit(), &QLineEdit::selectAll);
    }
  }

  void mousePressEvent(QMouseEvent* event) override {
    const bool hadFocus = hasFocus();
    QSpinBox::mousePressEvent(event);
    if (!hadFocus && lineEdit() != nullptr) {
      lineEdit()->selectAll();
    }
  }
};

// THE EMPTY IMAGE THE INPUT COLUMN PASSES.
const std::vector<std::uint8_t> kNoImage{};

// THE WIDEST VALUE THE BOX CAN SHOW, so the column is measured from the font rather than guessed. "-48" is
// the worst case and every row gets the same width, which is what makes the steppers line up in a column.
[[nodiscard]] QString transposeSampleText() { return QString::number(-kMaxTranspose); }

// ONE DROPDOWN'S SEARCH ROW. The mapping modal's dropdowns list the whole palette (90-odd entries
// against FF7), which is exactly the list you scroll when you know the first three letters. This
// controller puts a QLineEdit INTO the combo's popup container, above the list, and drives the
// combo's QSortFilterProxyModel from it: typing narrows the open list; the field clears each time the
// popup opens, so every open starts from the whole palette. Keys while the popup is open: typing
// filters, Up/Down move the highlight into the list, Enter accepts the highlighted row, Escape clears
// the field first and closes the popup only once it is already empty.
//
// The search row is added to Qt's own popup container layout (a QVBoxLayout over the view). If a Qt
// release ever changes that structure the casts below fail and the controller installs nothing - the
// combo stays a plain, whole-list combo rather than a broken one.
class ComboFilterController : public QObject {
 public:
  ComboFilterController(QComboBox* combo, QSortFilterProxyModel* proxy)
      : QObject(combo), combo_(combo), proxy_(proxy) {
    auto* container = qobject_cast<QFrame*>(combo->view()->parentWidget());
    // QT'S OWN CONTAINER LAYOUT IS A BARE QBoxLayout (TopToBottom), not a QVBoxLayout - casting to
    // the derived class failed and silently skipped the whole install (measured: layout class string
    // "QBoxLayout", qobject_cast<QVBoxLayout*> null). The base class is what the structure promises.
    auto* layout =
        container != nullptr ? qobject_cast<QBoxLayout*>(container->layout()) : nullptr;
    if (container == nullptr || layout == nullptr) return;
    container_ = container;
    search_ = new QLineEdit(container);
    search_->setObjectName(QStringLiteral("mapFilterBox"));
    search_->setPlaceholderText(
        QString::fromStdString(akseq::loc::tr("map.filter.placeholder")));
    search_->setClearButtonEnabled(true);
    layout->insertWidget(0, search_);
    connect(search_, &QLineEdit::textChanged, this, [this](const QString& text) {
      proxy_->setFilterFixedString(text);
      resizePopup();
    });
    container_->installEventFilter(this);
    search_->installEventFilter(this);
    // THE SELF-PHOTOGRAPH HOOK, the AKSEQ_NAMES_TRACE idiom: with AKSEQ_MAP_POPUP_SHOT set, the
    // first installed combo opens its popup and types the variable's value into the search row; with
    // AKSEQ_MAP_POPUP_SHOT_PATH also set, it then grabs the popup - the app's own widget grab, which
    // works wherever the dialog shots work - and saves it there. Both inert unless the variables are
    // set; one combo per process, whichever installs first.
    static bool selfShotTaken = false;
    if (!selfShotTaken && qEnvironmentVariableIsSet("AKSEQ_MAP_POPUP_SHOT")) {
      selfShotTaken = true;
      const QString needle = qEnvironmentVariable("AKSEQ_MAP_POPUP_SHOT");
      const QString shotPath = qEnvironmentVariable("AKSEQ_MAP_POPUP_SHOT_PATH");
      // THE SCHEDULE FITS THE SHOT FLOW: the dialog is built ~900 ms in and the app's own grab-and-
      // quit lands ~1800 ms in, so the popup opens 300 ms after construction, the text lands at
      // 500 ms, and the grab at 750 ms - all before the quit.
      QTimer::singleShot(300, this, [this]() {
        std::fprintf(stderr, "combo shot: showPopup\n");
        combo_->showPopup();
        std::fflush(stderr);
      });
      QTimer::singleShot(500, this, [this, needle]() {
        std::fprintf(stderr, "combo shot: setText\n");
        std::fflush(stderr);
        search_->setText(needle);
      });
      if (!shotPath.isEmpty()) {
        QTimer::singleShot(750, this, [this, shotPath]() {
          std::fprintf(stderr, "combo shot: grab\n");
          std::fflush(stderr);
          const QPixmap shot = combo_->view()->window()->grab();
          shot.save(shotPath);
          std::fprintf(stderr, "combo filter self-shot -> %s\n", shotPath.toUtf8().constData());
          std::fflush(stderr);
        });
      }
    }
  }

 protected:
  bool eventFilter(QObject* watched, QEvent* event) override {
    if (search_ == nullptr) return QObject::eventFilter(watched, event);
    if (event->type() == QEvent::Show && watched == container_) {
      // EVERY OPEN STARTS WHOLE: a filter left over from the last open must not hide rows the user
      // has forgotten about.
      if (!search_->text().isEmpty()) {
        search_->clear();
        proxy_->setFilterFixedString(QString());
      }
      resizePopup();
      QTimer::singleShot(0, search_, [search = search_]() { search->setFocus(); });
      return false;
    }
    if (event->type() == QEvent::KeyPress && watched == search_) {
      auto* key = static_cast<QKeyEvent*>(event);
      switch (key->key()) {
        case Qt::Key_Down:
        case Qt::Key_Up:
          moveHighlight(key->key() == Qt::Key_Down ? 1 : -1);
          return true;
        case Qt::Key_Return:
        case Qt::Key_Enter:
          accept();
          return true;
        case Qt::Key_Escape:
          if (!search_->text().isEmpty()) {
            search_->clear();
            proxy_->setFilterFixedString(QString());
            resizePopup();
            return true;  // the first Escape unmasks the list; the next one closes the popup
          }
          return false;
        default:
          break;
      }
    }
    return QObject::eventFilter(watched, event);
  }

 private:
  // THE POPUP RESIZES WITH ITS LIST, BUT ONLY IN HEIGHT. The width is pinned: it keeps whatever the
  // combo opened the popup at, at least the dropdown's own width, so opening does not flicker to a
  // smaller size and typing does not breathe the popup wider and narrower row by row. The height's
  // cap is the unfiltered size: the first Show finds the view already sized by the combo's own
  // maximum-visible-rows rule, and a filtered popup never grows past that - it only shrinks. A
  // top-level resize keeps its top-left corner, which is where the combo pinned it.
  void resizePopup() {
    QAbstractItemView* view = combo_->view();
    int rowHeight = view->sizeHintForRow(0);
    if (rowHeight <= 0) {
      // A LIST THAT JUST OPENED UNDER A FILTER MAY NOT HAVE REALIZED A ROW YET; the font's line
    // height is what a row spends anyway.
      rowHeight = view->fontMetrics().height() + 8;
    }
    if (unfilteredHeight_ <= 0) unfilteredHeight_ = view->height();
    const int viewHeight =
        qMin(proxy_->rowCount() * rowHeight + 2 * view->frameWidth(), unfilteredHeight_);
    const int width = qMax(container_->width(), combo_->width());
    container_->setFixedWidth(width);
    view->setFixedHeight(viewHeight);
    container_->adjustSize();
  }

  void moveHighlight(int delta) {
    QAbstractItemView* view = combo_->view();
    const QModelIndex current = view->currentIndex();
    const int row = qBound(0, (current.isValid() ? current.row() : -1) + delta,
                           proxy_->rowCount() - 1);
    if (row >= 0) view->setCurrentIndex(proxy_->index(row, 0));
  }

  void accept() {
    const QModelIndex current = combo_->view()->currentIndex();
    if (current.isValid()) combo_->setCurrentIndex(current.row());
    combo_->hidePopup();
  }

  QComboBox* combo_ = nullptr;
  QSortFilterProxyModel* proxy_ = nullptr;
  QFrame* container_ = nullptr;
  QLineEdit* search_ = nullptr;
  int unfilteredHeight_ = 0;
};

// INSTALLED ONE PER MAPPING ROW - see ComboFilterController. Heap-built and parented to the combo, so
// it lives and dies with the popup it manages; a combo whose popup structure does not match Qt's
// current one simply keeps the whole list, because the install is skipped rather than half-done.
void installComboFilter(QComboBox* combo, QSortFilterProxyModel* proxy) {
  new ComboFilterController(combo, proxy);
}

// THE VERTICAL STEPPER IS OURS, not Qt's spin buttons: the value box carries no buttons of its own and these
// two arrows drive it, one ABOVE the other. `modulation_dialog`'s pair does the same job, and the reason is
// the same in both places - Qt's own stepper is two arrows side by side, which doubles the column's width for
// a control that only ever moves one semitone at a time.
class StepArrowButton : public QToolButton {
 public:
  enum class Direction { Up, Down };

  StepArrowButton(Direction direction, const Theme& theme, QWidget* parent = nullptr)
      : QToolButton(parent), direction_(direction), theme_(theme) {
    setObjectName(QStringLiteral("mapStepArrow"));
    setAutoRaise(true);
    setFocusPolicy(Qt::NoFocus);
    setCursor(Qt::PointingHandCursor);
    setFixedSize(kArrowWidth, kArrowHeight);
    // The glyph is a triangle in the catalog's language-free sense: it names a direction, not a word.
    setText(direction == Direction::Up ? QStringLiteral("\u25b2") : QStringLiteral("\u25bc"));
    setToolTip(QString::fromStdString(akseq::loc::tr(
        direction == Direction::Up ? "map.transpose.up" : "map.transpose.down")));
  }

  void setTheme(const Theme& theme) {
    theme_ = theme;
    // NO FACE AT ALL: the two arrows are a stepper, not a pair of buttons, and a filled square behind each
    // one is what made the column read as a plate. Only the glyph is drawn, in the dim ink the transport's
    // own idle glyphs use.
    setStyleSheet(QStringLiteral("QToolButton#mapStepArrow { background: transparent; border: none;"
                                 " color: %1; padding: 0px; font-size: " AKSEQ_QSS_PX_8 "; }"
                                 "QToolButton#mapStepArrow:hover { color: %2; }")
                      .arg(theme_.textDim.name(), theme_.accentHover.name()));
  }

 private:
  static constexpr int kArrowWidth = 14;
  static constexpr int kArrowHeight = 11;
  Direction direction_;
  Theme theme_;
};

// A SQUARE AUDITION BUTTON, one per column per row. Deliberately the plainest thing that reads as a
// control: the same square side in every row, a glyph rather than a painted speaker, and the theme's own
// accent when it is the one playing. `StepArrowButton` above is its sibling in the transpose column, and the
// two are the same size so a row's controls line up.
class SquarePlayButton : public QToolButton {
 public:
  SquarePlayButton(const Theme& theme, const QString& tip, QWidget* parent = nullptr)
      : QToolButton(parent), theme_(theme) {
    setObjectName(QStringLiteral("mapPlayButton"));
    setFocusPolicy(Qt::NoFocus);
    setCursor(Qt::PointingHandCursor);
    // PERFECTLY SQUARE, and the same side as the transport's buttons are wide - so a row's control and the
    // transport's read as the same kind of object, which is what "same style as the transport" asks for.
    setFixedSize(kSide, kSide);
    setToolTip(tip);
    setPlaying(false);
    setTheme(theme);
  }

  void setTheme(const Theme& theme) {
    theme_ = theme;
    // THE MODAL'S OWN COLOUR, AND NO OUTLINE. A face a shade lighter than the surface reads as a raised
    // chip, and a rim around it draws a box in a dialog that is a list of rows - the user asked for neither.
    // The glyph IS the control; hover and the accent are the only two states that change anything, which is
    // the same relationship the transport's buttons have with their own bar.
    setStyleSheet(QStringLiteral("QToolButton#mapPlayButton { background: %1; color: %2;"
                                 " border: none; padding: 0px; font-size: %6px; }"
                                 "QToolButton#mapPlayButton:hover { background: %3; color: %5; }"
                                 "QToolButton#mapPlayButton[playing=\"true\"] { background: %4;"
                                 " color: %5; }")
                      .arg(theme_.panelBg.name(), theme_.textPrimary.name(),
                           theme_.controlBgHover.name(), theme_.accent.name(),
                           theme_.textOnAccent.name())
                      .arg(kGlyphPointSize));
  }

  // PLAY or STOP. One function owns both the glyph and the property the stylesheet keys off, so the button
  // cannot show PLAY while the engine is playing.
  void setPlaying(bool playing) {
    setText(playing ? QStringLiteral("\u25a0") : QStringLiteral("\u25b6"));
    setProperty("playing", playing ? "true" : "false");
    style()->unpolish(this);
    style()->polish(this);
  }

 private:
  static constexpr int kSide = metrics::kRowHeight + 8;  // square, and the transport's own button width
  // THE TRANSPORT'S GLYPH SIZE, which is what was asked for twice. 18px inside a 30px square is the same
  // proportion the transport's own buttons use, so the two read as the same control.
  static constexpr int kGlyphPointSize = 18;
  Theme theme_;
};

// A short bridge over the catalog, so a dialog title reads like the title it is. Named `locText` rather than
// `text` because `exportManifest` already declares a local `std::string text`, and a helper that is shadowed
// in one function is the kind of thing that compiles quietly and then misleads the next reader.
[[nodiscard]] QString locText(const char* key) {
  return QString::fromStdString(akseq::loc::tr(key));
}

// ---- THE DRIVER-STATUS DOCUMENT (docs/driver-status.md) ------------------------------------------------
//
// THE STATUS LIST IS CONTENT, NOT CODE. It says how complete each game's driver is, and the owner updates it
// as drivers improve. Burying those sentences in a C++ table meant a rebuild for every sentence change, which
// is what leaves a status list stale. So the list lives in a markdown document that the app reads at runtime:
// shipped beside `8Cetra.exe`, or `docs/driver-status.md` in a development run from the repository root.
//
// THE COMPILED TABLE BELOW IS THE FALLBACK, not the source: a source build with no document beside it still
// draws the dialog (localized through the catalog), and the document takes precedence the moment it exists.
// Format (see the document's own header): `## Group`, `### Game — ゲーム名`, then `en:` / `ja:` status lines.
struct DriverStatusRow {
  std::string gameEn;
  std::string gameJa;
  std::string statusEn;
  std::string statusJa;
};
struct DriverStatusGroup {
  std::string name;
  std::vector<DriverStatusRow> rows;
};

[[nodiscard]] QString driverStatusDocPath() {
  const QString appDir = QCoreApplication::applicationDirPath();
  const QStringList candidates = {
      appDir + QStringLiteral("/driver-status.md"),
      QDir::current().filePath(QStringLiteral("driver-status.md")),
      QDir::current().filePath(QStringLiteral("docs/driver-status.md")),
  };
  for (const QString& path : candidates) {
    if (QFile::exists(path)) return path;
  }
  return QString();
}

[[nodiscard]] std::vector<DriverStatusGroup> loadDriverStatusDoc() {
  std::vector<DriverStatusGroup> groups;
  const QString path = driverStatusDocPath();
  if (path.isEmpty()) return groups;
  QFile file(path);
  if (!file.open(QIODevice::ReadOnly)) return groups;
  const QString text = QString::fromUtf8(file.readAll());
  DriverStatusGroup* group = nullptr;
  DriverStatusRow* row = nullptr;
  for (const QString& rawLine : text.split(QLatin1Char('\n'))) {
    const QString line = rawLine.trimmed();
    if (line.startsWith(QLatin1String("## "))) {
      group = &groups.emplace_back(DriverStatusGroup{line.mid(3).trimmed().toStdString(), {}});
      row = nullptr;
    } else if (line.startsWith(QLatin1String("### ")) && group != nullptr) {
      DriverStatusRow entry;
      const QString title = line.mid(4).trimmed();
      // THE JAPANESE TITLE IS OPTIONAL: an English-only entry is shown in both locales rather than blanked.
      const int dash = title.indexOf(QStringLiteral(" — "));
      if (dash >= 0) {
        entry.gameEn = title.left(dash).trimmed().toStdString();
        entry.gameJa = title.mid(dash + 3).trimmed().toStdString();
      } else {
        entry.gameEn = title.toStdString();
      }
      group->rows.push_back(std::move(entry));
      row = &group->rows.back();
    } else if (row != nullptr && line.startsWith(QLatin1String("en:"))) {
      row->statusEn = line.mid(3).trimmed().toStdString();
    } else if (row != nullptr && line.startsWith(QLatin1String("ja:"))) {
      row->statusJa = line.mid(3).trimmed().toStdString();
    }
  }
  // A group with no entries would draw an empty card; a document with no entries at all uses the fallback.
  groups.erase(std::remove_if(groups.begin(), groups.end(),
                              [](const DriverStatusGroup& g) { return g.rows.empty(); }),
               groups.end());
  return groups;
}

// The compiled fallback: catalog KEYS (never English literals), so a source build without the document still
// shows translated titles and sentences. The group names are technical family identifiers and stay as they are.
[[nodiscard]] std::vector<DriverStatusGroup> fallbackDriverStatusGroups() {
  struct FallbackRow {
    const char* gameKey;
    const char* statusKey;
  };
  struct FallbackGroup {
    const char* name;
    std::vector<FallbackRow> rows;
  };
  static const FallbackGroup kGroups[] = {
      {"Akao",
       {
           {"open.driver_status.game.ff123", "open.driver_status.ff123"},
           {"open.driver_status.game.ff456", "open.driver_status.ff456"},
           {"open.driver_status.game.ctSnes", "open.driver_status.ctNoise"},
           {"open.driver_status.game.ff7", "open.driver_status.nearAudit"},
           {"open.driver_status.game.ff8", "open.driver_status.nearAudit"},
           {"open.driver_status.game.ff9", "open.driver_status.midAudit"},
       }},
      {"Suzuki SNES",
       {
           {"open.driver_status.game.sd2", "open.driver_status.sdEcho"},
           {"open.driver_status.game.sd3", "open.driver_status.sdEcho"},
           {"open.driver_status.game.smrpg", "open.driver_status.smrpg"},
       }},
      {"N-SPC",
       {
           {"open.driver_status.game.smw", "open.driver_status.beta"},
           {"open.driver_status.game.smas", "open.driver_status.beta"},
           {"open.driver_status.game.actraiser", "open.driver_status.actraiser"},
       }},
      {"Sony SEQ/VAB",
       {
           {"open.driver_status.game.ff12psx", "open.driver_status.midAudit"},
       }},
      {"TOSE SNTp",
       {
           {"open.driver_status.game.ctpsx", "open.driver_status.ctpsx"},
       }},
      {"Nintendo DS (SDAT)",
       {
           {"open.driver_status.game.ff34ds", "open.driver_status.ff34ds"},
           {"open.driver_status.game.ctds", "open.driver_status.ctds"},
       }},
      {"GameCube / Wii (JAudio)",
       {
           {"open.driver_status.game.gc", "open.driver_status.gc"},
       }},
  };
  std::vector<DriverStatusGroup> groups;
  for (const FallbackGroup& group : kGroups) {
    DriverStatusGroup out;
    out.name = group.name;
    for (const FallbackRow& row : group.rows) {
      const std::string game = locText(row.gameKey).toStdString();
      const std::string status = locText(row.statusKey).toStdString();
      out.rows.push_back(DriverStatusRow{game, game, status, status});
    }
    groups.push_back(std::move(out));
  }
  return groups;
}

// One filter per dialog, built as a list rather than a literal so the wildcard and the description
// cannot drift apart. The "All files" tail is catalogued too: it is the second line of every one of these
// dialogs, and it was the last English word in an otherwise translated dialog (docs/21).
[[nodiscard]] QString fileFilter(const QString& description, const QString& wildcards) {
  return QStringLiteral("%1 (%2);;%3").arg(description, wildcards, locText("io.filter.allFiles"));
}

// ASK, then MODIFY IN PLACE. Built as an instance rather than through `QFileDialog::getSaveFileName`
// because the static helper has no way to PRESELECT the suggested filename while still using the native
// dialog. `selectFile` is what puts the name in the box, and `selectedFiles()` reads the result back as
// a local path.
//
// The native dialog is used because that is what the platform expects of a save sheet: the Win32 shell
// went to the trouble of `IFileSaveDialog` for exactly this reason, and a Qt-styled dialog here would be
// a visible regression in shell integration for no gain.
[[nodiscard]] bool chooseSaveFile(QWidget* parent, const QString& title, const QString& filter,
                                  const QString& targetedSuffix, const QString& suggestedName,
                                  QString& chosenPath) {
  QFileDialog dialog(parent, title);
  dialog.setAcceptMode(QFileDialog::AcceptSave);
  dialog.setFileMode(QFileDialog::AnyFile);
  dialog.setNameFilter(filter);
  dialog.setDefaultSuffix(targetedSuffix);
  dialog.selectFile(suggestedName);
  dialog.setOption(QFileDialog::DontConfirmOverwrite, false);
  if (dialog.exec() != QDialog::Accepted) return false;

  const QStringList selected = dialog.selectedFiles();
  if (selected.isEmpty()) return false;
  chosenPath = selected.first();
  return !chosenPath.isEmpty();
}

[[nodiscard]] bool chooseOpenFile(QWidget* parent, const QString& title, const QString& filter,
                                  QString& chosenPath, const QString& startDir = QString()) {
  chosenPath = QFileDialog::getOpenFileName(parent, title, startDir, filter);
  return !chosenPath.isEmpty();
}

// ---------------------------------------------------------------------------
// WAV rendering
// ---------------------------------------------------------------------------

// THE SAME RENDER THE MONITOR PATH MAKES, INCLUDING MUTE, SOLO AND THE MIXER.
//
// This does NOT call `play::renderPcm`. That convenience wrapper builds a fresh `Player` and hands it no
// mask, which is precisely how the Win32 shell's export came to be the full mix — solo a track, export,
// and get every track back. The state is pushed onto the Player exactly as `Playback::load` does it, so
// what lands in the file is what the user was listening to.
[[nodiscard]] std::string formatMinSec(double seconds) {
  const int total = std::max(0, static_cast<int>(std::llround(seconds)));
  char buf[24];
  std::snprintf(buf, sizeof(buf), "%d:%02d", total / 60, total % 60);
  return std::string(buf);
}

[[nodiscard]] std::vector<std::int16_t> renderForExportImpl(
    const akseq::codec::akao::Sequence& seq, const akseq::play::PlayerOptions& options,
    const ExportRenderState& state, akseq::ui::LoadingProgressReporter* reporter = nullptr) {
  akseq::play::Player player(seq, options);
  player.setMutedTracks(state.muteMask);
  for (int track = 0; track < akseq::play::Player::kMixerTracks; ++track) {
    player.setTrackGain(track, state.gain[static_cast<std::size_t>(track)]);
    player.setTrackPan(track, state.pan[static_cast<std::size_t>(track)]);
  }
  player.setModulationScale(state.modulationScale);
  player.setReverbBypassed(state.reverbBypassed);

  // The frame count the Win32 export used, kept identical on purpose: the export must end where the song
  // says it ends, with the same tenth-of-a-second tail for the release.
  const double seconds = std::max(0.0, player.totalSeconds());
  const std::size_t frames = static_cast<std::size_t>(seconds * options.sampleRate) +
                             static_cast<std::size_t>(options.sampleRate) / 10;
  std::vector<std::int16_t> pcm(frames * 2, 0);
  if (frames == 0) return pcm;

  constexpr std::size_t kChunkFrames = 4096;
  const std::string totalText = formatMinSec(static_cast<double>(frames) / options.sampleRate);
  int lastPct = -1;
  if (reporter != nullptr) {
    lastPct = 0;
    reporter->setProgress(
        0, akseq::loc::tr("progress.export.wav.rendering",
                          {{"current", formatMinSec(0.0)}, {"total", totalText}}));
  }

  std::size_t done = 0;
  while (done < frames) {
    const std::size_t chunk = std::min(kChunkFrames, frames - done);
    player.render(pcm.data() + done * 2, chunk);
    done += chunk;
    if (reporter != nullptr) {
      const int pct = std::min(95, static_cast<int>((done * 95) / frames));
      if (pct != lastPct || done == frames) {
        lastPct = pct;
        reporter->setProgress(
            pct, akseq::loc::tr("progress.export.wav.rendering",
                                {{"current", formatMinSec(static_cast<double>(done) / options.sampleRate)},
                                 {"total", totalText}}));
      }
    }
  }
  return pcm;
}

}  // namespace

// ---------------------------------------------------------------------------
// Paths
// ---------------------------------------------------------------------------

std::string songPathString(const QString& path) { return path.toUtf8().toStdString(); }

std::filesystem::path songPath(const QString& path) {
  // From QString's UTF-16, not from a UTF-8 `std::string`. On Windows `std::filesystem::path`'s native
  // encoding is UTF-16, so `toStdWString()` is exact and lossless; `toStdString()` here would turn a
  // non-ASCII song path into one the OS cannot open.
  return std::filesystem::path(path.toStdWString());
}

QString pathText(const std::filesystem::path& path) {
  // THE ONLY LOSSLESS DIRECTION. `path::string()` is the reverse conversion and is documented to throw
  // when the native name cannot be represented in the narrow encoding - on Windows that is the process
  // ANSI code page, so a Japanese folder name throws on a Western machine and mis-decodes on a Japanese
  // one. `wstring()` has no such loss, and Qt's QString is UTF-16 natively, which is what Windows uses.
#ifdef _WIN32
  return QString::fromStdWString(path.wstring());
#else
  return QString::fromStdString(path.string());
#endif
}

std::string pathUtf8(const std::filesystem::path& path) {
  // UTF-8 on every platform: the core's text APIs and the settings file are UTF-8 by convention, and
  // `path::string()`'s narrow native encoding is neither UTF-8 nor guaranteed not to throw.
#ifdef _WIN32
  return pathText(path).toUtf8().toStdString();
#else
  return path.string();
#endif
}

std::filesystem::path pathFromUtf8(const std::string& text) {
  // The inverse of `pathUtf8()`. Going through QString::fromUtf8 is what makes a UTF-8 settings value a
  // real native path; `std::filesystem::path(std::string)` would re-read it through the ANSI code page.
#ifdef _WIN32
  return songPath(QString::fromUtf8(text.data(), static_cast<qsizetype>(text.size())));
#else
  return std::filesystem::path(text);
#endif
}

// ---------------------------------------------------------------------------
// Import
// ---------------------------------------------------------------------------

bool importMidi(QWidget* parent, const Theme& theme, akseq::codec::akao::Sequence& seq,
                const akseq::config::InstrumentModel& model, const std::string& initialTargetDriverId,
                const QString& catalogueLabel, const QString& path,
                std::string* chosenTargetDriverId, akseq::edit::NoteVelocities* velocities,
                std::vector<std::string>* report, std::vector<std::string>* applied,
                std::shared_ptr<const akseq::sf2::Sf2ImportResult>* patchLibrary, QString* error) {
  if (error != nullptr) error->clear();
  if (chosenTargetDriverId != nullptr) chosenTargetDriverId->clear();
  if (patchLibrary != nullptr) patchLibrary->reset();

  // STAGE 1 — analyse, then show the optimization modal (docs/153 §153.2). The analysis is the same parse
  // the converter reads, so the detected report the user approves and the conversion that runs cannot
  // disagree about the file. (The file is parsed twice — analysis and conversion; a .mid is kilobytes,
  // and the parsed-file overload lands with the converter rewrite.)
  akseq::midi::MidiAnalysis analysis;
  std::string failure;
  const std::string midiFilePath = songPathString(path);
  const QString midiFileName = QFileInfo(path).fileName();
  const bool analyzed = akseq::ui::runWithLoadingProgress(
      parent, theme, /*suppressModals=*/false, locText("progress.midi.title"), midiFileName,
      [&](akseq::ui::LoadingProgressReporter&) {
        return akseq::midi::analyzeMidiFile(midiFilePath, model, initialTargetDriverId, analysis,
                                            &failure);
      });
  if (!analyzed) {
    setError(error, failure.empty() ? std::string("MIDI analysis failed") : failure);
    return false;
  }
  // THE MODAL OWNS THE SOUND LIBRARY ROW (docs/160 §160.3): it re-analyses the same file against whichever
  // catalogue the user selects, so the model handed in only seeds the "Current instrument list" entry.
  MidiImportDialog dialog(theme, std::move(analysis), initialTargetDriverId, path, model,
                          catalogueLabel, parent);
  if (dialog.exec() != QDialog::Accepted) return false;
  // THE PICKER'S SELECTION IS THE TARGET THE CONVERSION RUNS FOR — it may differ from the id the modal
  // was seeded with, and the caller adopts the session with the same machine (see the header).
  const std::string targetDriverId = dialog.targetDriverId();
  if (chosenTargetDriverId != nullptr) *chosenTargetDriverId = targetDriverId;

  // STAGE 2 — convert with the chosen policies, into a LOCAL, then moved out on success only. A failed
  // import must not leave the caller's song half-replaced.
  akseq::codec::akao::Sequence imported;
  akseq::midi::MidiImportOptions options;
  options.targetDriverId = targetDriverId;
  // THE CATALOGUE THE MODAL ACTUALLY SHOWED is the one the conversion must resolve through: the user can
  // import a SoundFont or pick the GM numbering on the Sound library row, and both change the model the
  // detected pane was built from (docs/160 §160.2).
  options.choices = dialog.choices();
  const akseq::config::InstrumentModel effectiveModel = dialog.effectivePatchModel();
  std::vector<std::string> lines;
  std::vector<std::string> appliedLines;
  akseq::edit::NoteVelocities importedVelocities;
  const bool ok = akseq::ui::runWithLoadingProgress(
      parent, theme, /*suppressModals=*/false, locText("progress.midi.title"), midiFileName,
      [&](akseq::ui::LoadingProgressReporter&) {
        return akseq::midi::importMidi(midiFilePath, imported, effectiveModel, options, &failure,
                                       &importedVelocities, &lines, &appliedLines);
      });
  if (!ok) {
    setError(error, failure.empty() ? std::string("MIDI import failed") : failure);
    return false;
  }
  if (report != nullptr) *report = std::move(lines);
  if (applied != nullptr) *applied = std::move(appliedLines);
  // The Impulse Tracker target keeps velocity in the side table, not in the sequence: hand it back or the
  // imported accents are lost before they ever reach Playback/undo/export (audit finding).
  if (velocities != nullptr) *velocities = std::move(importedVelocities);
  // A SoundFont imported FROM INSIDE THE MODAL is the session's sound library from here on: the caller
  // adopts the parsed file (PCM included) like File > Import SoundFont does. The parse and the conversion
  // share one object, so the library the caller adopts is the catalogue the song was converted against.
  if (patchLibrary != nullptr) *patchLibrary = dialog.soundFontLibrary();
  seq = std::move(imported);
  return true;
}

// ---------------------------------------------------------------------------
// SoundFont (sound library)
// ---------------------------------------------------------------------------

QString chooseSoundFontFile(QWidget* parent, const QString& title) {
  QString path;
  const QString filter = fileFilter(locText("io.filter.soundfont"), QStringLiteral("*.sf2"));
  if (!chooseOpenFile(parent, title, filter, path)) return {};
  return path;
}

bool importSoundFont(QWidget* parent, const Theme& theme, akseq::sf2::Sf2ImportResult& out,
                     std::vector<std::string>* report, QString* error) {
  if (error != nullptr) error->clear();
  const QString path = chooseSoundFontFile(parent, locText("io.title.importSoundFont"));
  if (path.isEmpty()) return false;  // cancelled: *error stays empty, per the convention at the top
  std::string failure;
  const std::string sf2Path = songPathString(path);
  std::optional<akseq::sf2::Sf2ImportResult> imported = akseq::ui::runWithLoadingProgress(
      parent, theme, /*suppressModals=*/false, locText("progress.sf2.title"), QFileInfo(path).fileName(),
      [&](akseq::ui::LoadingProgressReporter&) {
        return akseq::sf2::importSf2File(sf2Path, &failure);
      });
  if (!imported.has_value()) {
    setError(error, failure.empty() ? std::string("SoundFont import failed") : failure);
    return false;
  }
  if (report != nullptr) *report = imported->report;
  out = std::move(*imported);
  return true;
}

// ---------------------------------------------------------------------------
// Export
// ---------------------------------------------------------------------------

bool exportMidi(QWidget* parent, const akseq::codec::akao::Sequence& seq,
                const akseq::config::InstrumentModel& model, const QString& suggestedName,
                const akseq::edit::NoteVelocities* velocities, QString* error) {
  if (error != nullptr) error->clear();

  // Matches the Win32 shell's own default, which fell back to "song" for a song with no source file.
  QString name = suggestedName.trimmed();
  if (name.isEmpty()) name = QStringLiteral("song.mid");

  QString path;
  const QString filter = fileFilter(locText("io.filter.midi"), QStringLiteral("*.mid"));
  if (!chooseSaveFile(parent, locText("io.title.exportMidi"), filter, QStringLiteral("mid"), name, path)) {
    return false;
  }
  path = withExtension(path, QStringLiteral("mid"));

  std::string failure;
  if (!akseq::midi::exportMidi(songPathString(path), seq, model, velocities, &failure)) {
    setError(error, failure.empty() ? std::string("MIDI export failed") : failure);
    return false;
  }
  return true;
}

bool chooseSf2SavePath(QWidget* parent, const QString& suggestedName, QString& path) {
  QString name = suggestedName.trimmed();
  if (name.isEmpty()) name = QStringLiteral("song.sf2");
  const QString filter = fileFilter(locText("io.filter.sf2"), QStringLiteral("*.sf2"));
  if (!chooseSaveFile(parent, locText("io.title.exportSf2"), filter, QStringLiteral("sf2"), name,
                      path)) {
    return false;
  }
  path = withExtension(path, QStringLiteral("sf2"));
  return true;
}

bool chooseMidiSavePath(QWidget* parent, const QString& suggestedName, QString& path) {
  QString name = suggestedName.trimmed();
  if (name.isEmpty()) name = QStringLiteral("song.mid");
  const QString filter = fileFilter(locText("io.filter.midi"), QStringLiteral("*.mid"));
  if (!chooseSaveFile(parent, locText("io.title.exportMidi"), filter, QStringLiteral("mid"), name, path)) {
    return false;
  }
  path = withExtension(path, QStringLiteral("mid"));
  return true;
}

bool exportSf2(QWidget* parent, const akseq::play::AkaoBank& bank,
               const akseq::config::InstrumentModel& model, const QString& suggestedName,
               QString* error, const akseq::codec::akao::Sequence* sequence) {
  if (error != nullptr) error->clear();

  QString name = suggestedName.trimmed();
  if (name.isEmpty()) name = QStringLiteral("song.sf2");

  QString path;
  const QString filter = fileFilter(locText("io.filter.sf2"), QStringLiteral("*.sf2"));
  if (!chooseSaveFile(parent, locText("io.title.exportSf2"), filter, QStringLiteral("sf2"), name,
                      path)) {
    return false;
  }
  path = withExtension(path, QStringLiteral("sf2"));

  std::string failure;
  if (!akseq::sf2::exportSf2(songPathString(path), bank, model, sequence, &failure)) {
    setError(error, failure.empty() ? std::string("SF2 export failed") : failure);
    return false;
  }
  return true;
}

bool chooseWavSavePath(QWidget* parent, const QString& suggestedName, QString& path) {
  QString name = suggestedName.trimmed();
  if (name.isEmpty()) name = QStringLiteral("song.wav");
  const QString filter = fileFilter(locText("io.filter.wav"), QStringLiteral("*.wav"));
  if (!chooseSaveFile(parent, locText("io.title.exportWav"), filter, QStringLiteral("wav"), name, path)) {
    return false;
  }
  path = withExtension(path, QStringLiteral("wav"));
  return true;
}

bool exportWavToPath(const QString& path, const akseq::codec::akao::Sequence& seq,
                     const std::vector<std::uint8_t>& image,
                     const std::shared_ptr<const akseq::play::AkaoBank>& bank, double playbackSeconds,
                     double fadeSeconds, const ExportRenderState& state, QString* error,
                     LoadingProgressReporter* reporter) {
  if (error != nullptr) error->clear();

  akseq::play::PlayerOptions options;
  options.sampleRate = kSampleRate;
  options.bank = bank;
  // The image is handed to the Player as a NON-OWNING span, so it has to outlive the render below —
  // which it does, because it is the caller's vector. The bank may be null: the Player then falls back
  // to its synthetic preview bank rather than failing the export.
  options.image = image;
  options.playbackSeconds = playbackSeconds;
  options.fadeSeconds = fadeSeconds;
  options.reverbWetPercent = state.reverbWetPercent;
  // THE FILE GETS THE QUALITY THE USER CHOSE. An export is the artefact that outlives the session, so
  // this is the surface where High quality matters most: the same interpolation and reverb
  // reconstruction the monitor path uses, rendered to disk.
  options.quality = state.quality;
  // THE FILE MUST MATCH THE MONITOR'S PITCH BEHAVIOUR: same shared policy function `Playback::load` uses.
  akseq::ui::applySourcePitchPolicy(options, state.targetDriverId, state.sourceDriverId);
  // EVERY TRACK IN THE PROJECT IS EXPORTED. The default OneToOne policy clamps the Player to 24 tracks
  // (one per PS1 voice); a project with more tracks would silently lose them in the file. Use the
  // dynamic allocator and the chip's full voice pool so tracks past 24 are rendered.
  if (seq.tracks.size() > 24) {
    options.allocation = akseq::config::ChannelAllocation::LowestPriority;
    options.hardwareVoices = 48;
    options.polyphonicTracks = true;
  }

  const std::vector<std::int16_t> pcm = renderForExportImpl(seq, options, state, reporter);
  if (reporter != nullptr) {
    reporter->setProgress(
        96, akseq::loc::tr("progress.export.wav.writing",
                           {{"file", QFileInfo(path).fileName().toStdString()}}));
  }
  if (pcm.empty()) {
    setError(error, "WAV export rendered 0 samples: " + path.toStdString());
    return false;
  }
  if (!akseq::play::writeWav(songPathString(path), pcm, kSampleRate)) {
    setError(error, "WAV export write failed: " + path.toStdString());
    return false;
  }
  if (reporter != nullptr) {
    reporter->setProgress(100, akseq::loc::tr("progress.export.wav.done"));
  }
  return true;
}

bool exportWav(QWidget* parent, const akseq::codec::akao::Sequence& seq,
               const std::vector<std::uint8_t>& image,
               const std::shared_ptr<const akseq::play::AkaoBank>& bank, double playbackSeconds,
               double fadeSeconds, const ExportRenderState& state, const QString& suggestedName,
               QString* error) {
  if (error != nullptr) error->clear();

  QString path;
  if (!chooseWavSavePath(parent, suggestedName, path)) {
    return false;
  }
  return exportWavToPath(path, seq, image, bank, playbackSeconds, fadeSeconds, state, error, nullptr);
}

bool exportPsf(QWidget* parent, const QString& sourcePath, const akseq::codec::akao::Sequence& edited,
               const std::vector<std::uint8_t>& flattened, const std::vector<akseq::edit::Shift>& shifts,
               const QString& suggestedName, QString* error) {
  if (error != nullptr) error->clear();

  // The container cannot be invented: `edit::exportSong` patches the sequence into the SOURCE song's own
  // program, preserving the tags, reserved bytes and library references that make the file loadable.
  // Without a source there is nothing to build from, and writing a fresh container instead would produce
  // exactly the "looks fine and will not load" file the Win32 comment warns about.
  if (sourcePath.isEmpty()) {
    setError(error, "No source song to build the PSF container from");
    return false;
  }

  QString name = suggestedName.trimmed();
  if (name.isEmpty()) {
    const QString stem = QFileInfo(sourcePath).completeBaseName();
    name = (stem.isEmpty() ? QStringLiteral("song") : stem) + QStringLiteral("_edited.minipsf");
  }

  QString path;
  const QString filter = fileFilter(locText("io.filter.psf"), QStringLiteral("*.minipsf *.psf"));
  if (!chooseSaveFile(parent, locText("io.title.exportPsf"), filter, QStringLiteral("minipsf"), name,
                      path)) {
    return false;
  }
  path = withExtension(path, QStringLiteral("minipsf"));

  const akseq::base::Result<akseq::edit::ExportReport> report =
      akseq::edit::exportSong(songPath(sourcePath), edited, flattened, songPath(path), shifts);
  if (!report.ok()) {
    setError(error, report.error.detail.empty() ? std::string("PSF export failed")
                                                : report.error.detail);
    return false;
  }
  return true;
}

bool exportManifest(QWidget* parent, const akseq::config::InstrumentModel& model,
                    const QString& suggestedName, QString* error) {
  if (error != nullptr) error->clear();

  QString name = suggestedName.trimmed();
  if (name.isEmpty()) name = QStringLiteral("instruments.manifest");

  QString path;
  const QString filter =
      fileFilter(locText("io.filter.manifest"), QStringLiteral("*.manifest *.txt *.json"));
  if (!chooseSaveFile(parent, locText("io.title.exportManifest"), filter,
                      QStringLiteral("manifest"), name, path)) {
    return false;
  }
  path = withExtension(path, QStringLiteral("manifest"));

  // `writeManifest`/`parseManifest` are the pair. The plan calls this "formatManifest", but no such
  // symbol exists in the tree — see io_dialogs.h.
  const std::string text = akseq::config::writeManifest(model);

  // UTF-8 bytes, exactly what the core produced: the manifest's values are user text and the parser is
  // told nothing about an encoding, so a conversion here would be a second interpretation of the same
  // bytes.
  const QByteArray bytes = QByteArray::fromStdString(text);
  QFile file(path);
  if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
    setError(error, "Could not open the manifest for writing: " + path.toStdString());
    return false;
  }
  const qint64 written = file.write(bytes);
  if (written != bytes.size() || !file.flush()) {
    setError(error, "The manifest was not written in full: " + path.toStdString());
    file.close();
    // A short write leaves a file the parser would half-read, which is worse than none — `writeManifest`
    // is a plain string, not a container with its own atomic write, so this is the one place in the
    // module that has to clean up after itself.
    file.remove();
    return false;
  }
  file.close();
  return true;
}

// ---------------------------------------------------------------------------
// Open Choice Modal
// ---------------------------------------------------------------------------

OpenChoiceDialog::OpenChoiceDialog(const Theme& theme, QWidget* parent)
    : QDialog(parent) {
  setWindowTitle(QString::fromStdString(akseq::loc::tr("open.title")));
  // NO OS CAPTION. The shell has no title bar and neither does this: the strip below is the dialog's own,
  // with the prompt on the left and a ✕ on the right, and a drag on that strip moves the window
  // (`mousePressEvent`). Putting the Win32 caption back is what made this modal look like a different
  // application from the window behind it.
  setWindowFlags(Qt::Dialog | Qt::FramelessWindowHint);
  setMinimumWidth(500);
  setStyleSheet(theme.dialogStyleSheet());

  auto* col = new QVBoxLayout(this);
  col->setContentsMargins(20, 18, 20, 20);
  col->setSpacing(12);

  auto* topRow = new QHBoxLayout();
  topRow->setContentsMargins(0, 0, 0, 0);

  auto* prompt = new QLabel(QString::fromStdString(akseq::loc::tr("open.prompt")), this);
  prompt->setObjectName(QStringLiteral("openPrompt"));
  topRow->addWidget(prompt);
  topRow->addStretch(1);

  // THE INFO BUTTON (the user, 2026-10-21): "an info button in the corner of the open modal which when
  // hovered shows a list of all games we've tested, but more games that used similar drivers may work".
  //
  // It sits LEFT of the ✕ so the close button keeps the far corner every other modal's close button
  // occupies — a reader who reaches for the corner expecting ✕ must not find an "i" there. The glyph is
  // a text `i` in the same 24x24 square as the ✕, styled by the same `modalCloseButton` object name, so
  // the two look like a matched pair rather than a modal plus a stray widget.
  //
  // IT DOES NOTHING ON CLICK and says so: a button that opens nothing would be a dead control, so the
  // tooltip carries the whole answer and the cursor stays a hand (it is still hoverable, which is what
  // was asked for). The list itself is `open.info` — one entry per hardware family, in the catalogue, so
  // it translates with the rest and cannot become a hardcoded English block in one locale.
  //
  // THE FIVE SUBSTITUTIONS ARE BUILT HERE, FROM THE REGISTRY THE APPLICATION ITSELF READS — and this is
  // the defect the first version of this button shipped with: it called `tr("open.info")` with NO
  // substitutions, and `loc::tr` leaves an unanswered hole VISIBLE (`{nes}` on screen), so the tooltip
  // the user hovered read "NES (2A03): {nes}". Every game name below is the registry's own `driver.title`
  // key resolved through `tr`, in `kDrivers` order, so the tooltip cannot name a game this build has no
  // driver for and cannot fall out of date when one is added — a hand-written list would be the same
  // sentence maintained in a second place.
  const auto registryList = [](const auto& idFilter) {
    std::string joined;
    for (const akseq::config::MusicSystemDriver& driver : akseq::config::drivers()) {
      if (!idFilter(driver.id)) continue;
      if (!joined.empty()) joined += ", ";
      joined += akseq::loc::tr(driver.title);
    }
    return joined;
  };
  const auto isFamily = [](akseq::config::AkaoVersionFamily family) {
    return [family](std::string_view id) {
      const auto* driver = akseq::config::driverById(id);
      return driver != nullptr && akseq::config::akaoVersionFamily(driver->akaoVersion) == family;
    };
  };
  // THE THREE NON-AKAO FAMILIES ANSWER `AkaoVersionFamily::None`, so they are selected by their enum
  // values rather than by family: `SonySeqVab`/`ToseSntp`/`SquareSmdWds` are the PlayStation systems,
  // `NdsSdat` is the DS's. Comparing ids against a literal list here (rather than the version enum)
  // would be a second copy of `kSourceOutputTargets`' membership; the enum value is the same fact the
  // import path branches on.
  const auto isPsxSystem = [](std::string_view id) {
    const auto* driver = akseq::config::driverById(id);
    if (driver == nullptr) return false;
    switch (driver->akaoVersion) {
      case akseq::config::AkaoVersion::SonySeqVab:
      case akseq::config::AkaoVersion::ToseSntp:
      case akseq::config::AkaoVersion::SquareSmdWds:
      case akseq::config::AkaoVersion::V1_0:
      case akseq::config::AkaoVersion::V1_2:
      case akseq::config::AkaoVersion::V2:
      case akseq::config::AkaoVersion::V3_0:
      case akseq::config::AkaoVersion::V3_1:
      case akseq::config::AkaoVersion::V3_2:
        return true;
      default:
        return false;
    }
  };
  const auto isNdsSystem = [](std::string_view id) {
    const auto* driver = akseq::config::driverById(id);
    return driver != nullptr && driver->akaoVersion == akseq::config::AkaoVersion::NdsSdat;
  };
  // THE PS2/SPU2 FAMILY (FINAL FANTASY X). A second PlayStation-class chip with its own driver, named as its
  // own hardware family in the tooltip rather than folded into PlayStation (SPU): what the build tested is the
  // SPU2 driver, and saying "PlayStation" alone would be claiming less than the truth (the user, 2026-10-24).
  const auto isPs2System = [](std::string_view id) {
    const auto* driver = akseq::config::driverById(id);
    return driver != nullptr && driver->akaoVersion == akseq::config::AkaoVersion::SquarePs2;
  };
  const auto isGcSystem = [](std::string_view id) {
    const auto* driver = akseq::config::driverById(id);
    return driver != nullptr && driver->akaoVersion == akseq::config::AkaoVersion::JAudio;
  };
  const std::string nesList = registryList(isFamily(akseq::config::AkaoVersionFamily::Nes));
  const std::string snesList = registryList(isFamily(akseq::config::AkaoVersionFamily::Snes));
  const std::string gcList = registryList(isGcSystem);
  const std::string psxList = registryList(isPsxSystem);
  const std::string ps2List = registryList(isPs2System);
  const std::string ndsList = registryList(isNdsSystem);
  const std::string infoTip = akseq::loc::tr(
      "open.info", {{"nes", nesList},
                    {"snes", snesList},
                    {"gc", gcList},
                    {"psx", psxList},
                    {"ps2", ps2List},
                    {"nds", ndsList}});
  auto* infoBtn = new QPushButton(QStringLiteral("i"), this);
  infoBtn->setObjectName(QStringLiteral("modalCloseButton"));
  infoBtn->setFixedSize(24, 24);
  infoBtn->setCursor(Qt::PointingHandCursor);
  const QString infoHint = QString::fromStdString(akseq::loc::tr("open.driver_status.hint"));
  infoBtn->setToolTip(infoHint);
  infoBtn->setAccessibleName(infoHint);
  connect(infoBtn, &QPushButton::clicked, this, [&theme, this]() {
    DriverStatusDialog dlg(theme, this);
    dlg.exec();
  });
  topRow->addWidget(infoBtn);

  auto* closeBtn = makeModalCloseButton(this);
  closeBtn->setToolTip(QString::fromStdString(akseq::loc::tr("dialog.cancel")));
  topRow->addWidget(closeBtn);

  col->addLayout(topRow);
  col->addSpacing(2);

  // A CARD. The two lines are laid out inside the button, inset by the card's own margins so the text is
  // not flush against the border, and both labels are flat (the stylesheet makes every QLabel
  // transparent). Repeating this twice is deliberate: two cards that must look identical are easier to
  // keep identical than a factory that both call sites would have to agree on.
  // A CARD. A `QFrame`, not a `QPushButton` with a layout inside it.
  //
  // A button that has no text and no icon sizes itself from its own (empty) hint and CLAMPS any layout
  // inside it - measured: the two labels collapsed into one overlapping line and `setFixedHeight` on the
  // layout's hint did not help, because the button had already clamped it. A frame has no such notion and
  // simply honours its layout, which is what makes this readable.
  //
  // The card is still one click target: the frame takes the mouse, and the labels inside are transparent
  // to it so a click anywhere on the card reaches the card.
  // A CARD: the PLATFORM on the left as plain bold text (no plate, no box), then the two sentences, then
  // a chevron marking it as a way in. The platform word is the one thing on the card that is not a
  // sentence, so it is the thing the eye lands on when scanning three choices.
  const auto addCard = [&](const char* badgeKey, const char* titleKey, const char* descKey,
                           OpenChoice choice) {
    auto* card = new QFrame(this);
    card->setObjectName(QStringLiteral("openCard"));
    card->setCursor(Qt::PointingHandCursor);
    card->setFocusPolicy(Qt::StrongFocus);
    card->setAttribute(Qt::WA_Hover, true);

    auto* cardRow = new QHBoxLayout(card);
    cardRow->setContentsMargins(16, 12, 16, 12);
    cardRow->setSpacing(14);

    // THE BADGE IS A CATALOG WORD TOO. It used to be a raw English literal ("FILE"/"FOLDER") over an
    // otherwise Japanese card; the badge is the card's one non-sentence word, so it is resolved from the
    // catalog like every other piece of text in this dialog (docs/21 Part III).
    auto* badge = new QLabel(locText(badgeKey), card);
    badge->setObjectName(QStringLiteral("openCardPlatformLabel"));
    badge->setMinimumWidth(82);
    badge->setAlignment(Qt::AlignLeft | Qt::AlignVCenter);
    badge->setAttribute(Qt::WA_TransparentForMouseEvents, true);
    cardRow->addWidget(badge);

    auto* textCol = new QVBoxLayout();
    textCol->setContentsMargins(0, 0, 0, 0);
    textCol->setSpacing(3);

    auto* cardTitle = new QLabel(QString::fromStdString(akseq::loc::tr(titleKey)), card);
    cardTitle->setObjectName(QStringLiteral("openCardTitle"));
    cardTitle->setAttribute(Qt::WA_TransparentForMouseEvents, true);
    textCol->addWidget(cardTitle);

    auto* cardDesc = new QLabel(QString::fromStdString(akseq::loc::tr(descKey)), card);
    cardDesc->setObjectName(QStringLiteral("openCardDesc"));
    cardDesc->setAttribute(Qt::WA_TransparentForMouseEvents, true);
    textCol->addWidget(cardDesc);

    cardRow->addLayout(textCol, 1);

    auto* arrow = new QLabel(QStringLiteral("\u203a"), card);
    arrow->setObjectName(QStringLiteral("openCardArrow"));
    arrow->setAttribute(Qt::WA_TransparentForMouseEvents, true);
    cardRow->addWidget(arrow, 0, Qt::AlignVCenter);

    auto onPick = [this, choice]() {
      choice_ = choice;
      accept();
    };
    card->installEventFilter(new CardClickFilter(std::move(onPick), card));
    col->addWidget(card);
  };

  // TWO CARDS, FILE FIRST (the user, 2026-10-21): "change that to 2 options for now. First option will
  // be called 'File' ... or 'Folder'".
  //
  // The badge is no longer a platform name (FC/NES, SFC/SNES, PSX) but the KIND OF THING being opened —
  // FILE / FOLDER — because with two cards the axis of choice is "one file I point at" versus "a folder
  // that holds the collection", not which console it came from. The old platforms are still reachable:
  // they live behind FILE, where the extension chooses the loader.
  addCard("open.category.file", "open.file", "open.file.desc", OpenChoice::File);
  addCard("open.category.folder", "open.folder", "open.folder.desc", OpenChoice::Folder);

  col->addSpacing(6);
  auto* cancelBtn = new QPushButton(QString::fromStdString(akseq::loc::tr("map.cancel")), this);
  connect(cancelBtn, &QPushButton::clicked, this, &QDialog::reject);
  col->addWidget(cancelBtn, 0, Qt::AlignRight);
}

// ---------------------------------------------------------------------------
// Instrument Mapping Modal
// ---------------------------------------------------------------------------

InstrumentMappingDialog::InstrumentMappingDialog(
    const Theme& theme,
    const std::vector<int>& usedSnesPrograms,
    const std::map<int, std::string>& snesNames,
    const std::map<int, int>& snesGmPatches,
    const akseq::config::InstrumentModel& ff7Model,
    QWidget* parent,
    const std::map<int, akseq::config::InstrumentKind>& snesKinds,
    const ImportPreviewBanks& previewBanks,
    const std::map<int, int>& preferredPrograms,
    const std::set<int>& noiseFlagRows,
    const std::map<int, int>& preferredTranspose,
    const std::map<int, int>& inputPrograms,
    int reverbChoice,
    bool offerMergeTracks,
    bool mergeTracksDefault,
    bool targetBankOutput,
    const std::string& targetDriverTitle,
    int consolidateBudget,
    const std::vector<std::string>& targetRowNames,
    bool offerConvertOriginal,
    int previewBaseKey)
    : QDialog(parent), banks_(previewBanks), preferredPrograms_(preferredPrograms),
      noiseFlagRows_(noiseFlagRows), preferredTranspose_(preferredTranspose),
      previewBaseKey_(std::max(0, std::min(127, previewBaseKey))), inputPrograms_(inputPrograms),
      reverbChoice_(reverbChoice), targetBankOutput_(targetBankOutput),
      targetDriverTitle_(targetDriverTitle), targetRowNames_(targetRowNames),
      offerConvertOriginal_(offerConvertOriginal), consolidateBudget_(consolidateBudget) {
  result_.mergeEmptyParts = mergeTracksDefault;
  setWindowTitle(QString::fromStdString(akseq::loc::tr("map.title")));
  // HOW MANY INSTRUMENTS THE CALLER HANDED IN. Zero is a state this modal can be IN and must be able to SAY
  // - a row tooltip that blames each name for a table that was never passed is a wrong diagnosis, and it is
  // the difference between a scoring problem and a wiring one.
  modelSize_ = static_cast<int>(ff7Model.instruments.size());

  // THE TARGET DRIVER'S BANK - the sound the OUTPUT column auditions and the sound the import will play
  // through. Resolved HERE, in the constructor, from the bank the caller passed as `ff7Bank` (the project's
  // own driver bank), NEVER from the source bank the input column is previewing: that is what makes the
  // mapping go FF4 -> FF7 rather than FF4 -> FF4.
  //
  // THIS ASSIGNMENT WAS MISSING and it is why neither play button made a sound: `startPreview` passed the
  // member to the engine and the member was never set, so the output column handed over a null bank and
  // `playAuditionFromBank` returned on its first line. The fallback keeps the button honest rather than
  // silently dead - if the caller gave us no target bank, the source is all there is to render, and
  // `targetIsSource_` says so.
  targetBank_ = banks_.targetBank;
  if (targetBank_ == nullptr) {
    targetBank_ = banks_.sourceBank;
    targetIsSource_ = targetBank_ != nullptr;
  }
  // TARGET-BANK LISTING MODE NEEDS A TARGET BANK. A caller that asked for it but supplied none would show an
  // empty OUTPUT column, which is worse than the FF7 catalogue; the mode is therefore honoured only when
  // there is a bank to list, and the caller's report says when it fell back (never silently).
  targetBankOutput_ = targetBankOutput_ && targetBank_ != nullptr;

  // EVERY INPUT ROW'S RESOLUTION, PRINTED AT CONSTRUCTION under the project's trace switch. No click needed:
  // "which bank does the INPUT button use, and what does it resolve to" is answerable the moment the modal
  // exists, and the answer for every row at once beats the answer for whichever button someone pressed.
  if (qEnvironmentVariableIsSet("AKSEQ_NAMES_TRACE")) {
    for (const int id : usedSnesPrograms) {
      int program = id;
      const auto mapped = inputPrograms_.find(id);
      if (mapped != inputPrograms_.end()) program = mapped->second;
      const bool inputBorrowed = banks_.sourceBank == nullptr;
      const std::shared_ptr<const akseq::play::AkaoBank>& inputBank =
          inputBorrowed ? targetBank_ : banks_.sourceBank;
      std::fprintf(stderr, "map input row %-4d -> bank=%-18s borrowed=%d program=%-4d ", id,
                   inputBorrowed ? "target(borrowed)" : "source", inputBorrowed ? 1 : 0, program);
      if (inputBank == nullptr) {
        std::fprintf(stderr, "articulation=-  name='(no bank)'\n");
      } else {
        const std::size_t art = inputBank->articulationForProgram(program);
        std::fprintf(stderr, "articulation=%zu of %zu  name='%s'\n", art,
                     inputBank->articulationCount(), inputBank->nameForArticulation(art).c_str());
      }
    }
    std::fflush(stderr);
  }
  // Whether the model handed in describes the TARGET bank (its articulation count matches) rather than the
  // source: a model built for the source carries the source's shape and names, which must not be used to
  // label the output column.
  modelDescribesTarget_ =
      targetBank_ != nullptr && !ff7Model.instruments.empty() &&
      static_cast<std::size_t>(ff7Model.instruments.size()) == targetBank_->articulationCount();
  setWindowFlags(Qt::Dialog | Qt::FramelessWindowHint);
  setMinimumWidth(540);
  setMinimumHeight(400);
  // It took a Theme and discarded it, so this modal came out in Qt's default styling. Same shared sheet as
  // the other modals.
  setStyleSheet(theme.dialogStyleSheet());

  // The modal's own additions to the shared dialog sheet: the column headings, the semitone box and the two
  // stepper arrows. Everything else comes from `Theme::dialogStyleSheet`, so this stays three rules.
  setStyleSheet(theme.dialogStyleSheet() +
                QStringLiteral("QWidget#mapRowCell { background: transparent; }"
                               // THE REVERB COMBO'S PLATE. Every row's dropdown lives inside the scroll area, where
                               // `Theme`'s stylesheet makes the chain transparent (`QScrollArea > QWidget >
                               // QWidget`), so those combos show the dialog's surface through them. The reverb
                               // combo sits OUTSIDE the scroll, in the dialog's own column, so it painted the
                               // theme's own combo face instead - the user's *"the reverb drop down is also
                               // darker, not sure why it has a different style"*. Transparent here is what makes
                               // the two match: same border, same surface behind, same look.
                               "QComboBox#mapReverbBox { background: transparent; }"
                               "QLabel#mapColumnHeader { color: %1; font-size: " AKSEQ_QSS_PX_11 "; font-weight: bold;"
                               " text-transform: uppercase; padding: 2px 4px; }"
                               "QLabel#mapRowLabel { color: %2; }"
                               "QSpinBox#mapTransposeBox { background: %3; color: %2;"
                               " border: 1px solid %4; border-radius: 4px; padding: 0px 2px; min-height: 22px; }"
                               "QSpinBox#mapTransposeBox:focus { border: 1px solid %5; }"
                               "QSpinBox#mapTransposeBox::up-button, QSpinBox#mapTransposeBox::down-button { width: 0px; height: 0px; border: none; }"
                               "QSpinBox#mapTransposeBox QLineEdit { background: transparent; border: none; padding: 0px; margin: 0px; min-height: 0px; color: %2; }")
                    // %3 IS THE CONTROL SURFACE, not `paneBg`. The transpose box is an input, and paneBg is
                    // the near-black the user reported as a black box; every other input in every modal now
                    // takes controlBg from the shared sheet, so this local override matches it.
                    .arg(theme.textDim.name(), theme.textPrimary.name(), theme.controlBg.name(),
                         theme.border.name(), theme.accent.name()));

  auto* col = new QVBoxLayout(this);
  col->setContentsMargins(18, 18, 18, 18);
  col->setSpacing(12);

  // THE HEADER IS A PASSIVE CARD (`dialogCard`, which has no hover state), not the clickable `openCard`.
  auto* headerFrame = new QFrame(this);
  headerFrame->setObjectName(QStringLiteral("dialogHeaderStrip"));
  auto* headerLayout = new QVBoxLayout(headerFrame);
  headerLayout->setContentsMargins(14, 12, 14, 12);
  headerLayout->setSpacing(4);

  auto* titleRow = new QHBoxLayout();
  titleRow->setContentsMargins(0, 0, 0, 0);

  auto* prompt = new QLabel(QString::fromStdString(akseq::loc::tr("map.prompt")), headerFrame);
  prompt->setObjectName(QStringLiteral("openCardTitle"));
  titleRow->addWidget(prompt);
  titleRow->addStretch(1);

  auto* closeBtn = makeModalCloseButton(this);
  titleRow->addWidget(closeBtn);

  headerLayout->addLayout(titleRow);

  auto* subprompt =
      new QLabel(QString::fromStdString(akseq::loc::tr("map.replaceSoundbank.desc")), headerFrame);
  subprompt->setObjectName(QStringLiteral("openCardDesc"));
  subprompt->setWordWrap(true);
  // THE HEADER SENTENCE DESCRIBES THE "CONVERT ORIGINAL" ANSWER (transcode and keep the native input
  // samples), so a target that is offered the mapping alone hides it rather than describing a button that
  // is not there.
  if (offerConvertOriginal_) headerLayout->addWidget(subprompt);
  else subprompt->hide();

  col->addWidget(headerFrame);

  auto* scroll = new QScrollArea(this);
  scroll->setWidgetResizable(true);
  scroll->setFrameShape(QFrame::NoFrame);
  // THE VIEWPORT IS A PLAIN QWidget: with no rule it paints the palette's darkest colour, which is the
  // "near-black band behind the rows" this modal was reported for.
  scroll->setStyleSheet(QStringLiteral("QScrollArea, QScrollArea > QWidget, QScrollArea > QWidget > QWidget"
                                       " { background: %1; }")
                            .arg(theme.panelBg.name()));
  auto* scrollWidget = new QWidget(scroll);

  // FIVE COLUMNS, IN THE ORDER THE DECISION IS MADE:
  //
  //   [ the input instrument ] [ its transpose ] [ the output instrument ]
  //
  // Colours, radii and padding come from the theme; the COLUMN WIDTHS are measured, because a dropdown that
  // elides its own text is a dropdown the user cannot read. Column 5 is the slack: a wider window leaves the
  // table where it is rather than spreading the columns apart.
  auto* grid = new QGridLayout(scrollWidget);
  grid->setContentsMargins(metrics::kPad, metrics::kPad, metrics::kPad, metrics::kPad);
  grid->setHorizontalSpacing(metrics::kPad);
  grid->setVerticalSpacing(metrics::kPadSmall);
  for (int c = 0; c <= 4; ++c) grid->setColumnStretch(c, 0);
  grid->setColumnStretch(5, 1);

  // THE COLUMN HEADINGS, from the catalog and marked so the runtime language switch re-words them.
  const auto addColumnHeader = [&](int column, const char* key, int span) -> QLabel* {
    auto* header = new QLabel(locText(key), scrollWidget);
    header->setObjectName(QStringLiteral("mapColumnHeader"));
    // LEFT, explicitly: a heading that drifted to the centre of its column would stop reading as the top of
    // the column it names, which is the whole job of a heading.
    header->setAlignment(Qt::AlignLeft | Qt::AlignVCenter);
    grid->addWidget(header, 0, column, 1, span);
    return header;
  };
  // THE THREE COLUMN HEADINGS sit over the three decisions. OUTPUT spans the dropdown AND its audition
  // button, because they are one column to the user; leaving INPUT out was what made the header read as two
  // stray words - the heading had no column under it yet.
  // THE INPUT HEADING IS OVER COLUMN 0, which is where the input instruments are LISTED - the name column
  // IS the input list. It sat over the button column before, which put a heading over a control and left
  // the list it names unlabelled. Left-aligned with the names beneath it, like the other two.
  addColumnHeader(0, "map.column.input", 1);
  addColumnHeader(2, "map.column.transpose", 1);
  QLabel* outputHeader = addColumnHeader(3, "map.column.output", 2);
  // WHICH BANK THE RIGHT-HAND COLUMN IS MAPPING INTO (the user's report: the modal mapped into FF7 samples
  // for every driver, so the bank in force was not visible anywhere). One label, from the driver's own
  // catalogue title, appended to the column heading it belongs to.
  if (targetBankOutput_ && !targetDriverTitle_.empty()) {
    outputHeader->setText(locText("map.column.output") + QStringLiteral(" · ") +
                          QString::fromStdString(akseq::loc::tr(targetDriverTitle_)));
    outputHeader->setToolTip(QString::fromStdString(akseq::loc::tr(targetDriverTitle_)));
  }

  // Collect all TARGET instruments for dropdown. ROW 0 IS NOT AN INSTRUMENT: it is the "no suggestion"
  // placeholder, and its program value is -1. The modal used to leave every row it could not match on
  // the FIRST instrument in this list, which reads as a deliberate choice and is not: with the
  // placeholder, "nothing matched" is a state the user can see and can leave alone.
  //
  // WHAT THE COLUMN LISTS IS THE USER'S POINT (2026-10-18): a song imported while FF4/FF5/FF6 is the output
  // driver must map into THAT DRIVER's samples, not the FF7 catalogue. In target-bank mode the items are the
  // target bank's own articulations, by their own names, and their value is the ARTICULATION INDEX (the shell
  // turns the mapping into the bank's program map). The last item, in every list, is the user's "Import from
  // input": one source sample copied into that target bank as a new articulation.
  QStringList ff7Options;
  std::vector<int> ff7ProgValues;
  ff7Options.push_back(QString::fromStdString(akseq::loc::tr("map.noSuggestion")));
  ff7ProgValues.push_back(-1);
  if (targetBankOutput_) {
    for (std::size_t art = 0; art < targetBank_->articulationCount(); ++art) {
      std::string name;
      // THE CALLER'S ROW LABELS WIN: the target-library resolver names a bank's rows from its game's
      // catalogue where the builder left them empty (FF7's image bank carries none at all, and FF5's
      // whole-library builder names only its first rows). A bank that names itself leaves `targetRowNames_`
      // empty and its own names are used, so no caller loses a name it already had.
      if (art < targetRowNames_.size()) name = targetRowNames_[art];
      if (name.empty()) name = targetBank_->nameForArticulation(art);
      if (name.empty()) name = akseq::loc::tr("map.unnamedInstrument", {{"id", std::to_string(art)}});
      ff7Options.push_back(QStringLiteral("%1: %2")
                               .arg(static_cast<int>(art))
                               .arg(QString::fromStdString(name)));
      ff7ProgValues.push_back(static_cast<int>(art));
    }
    ff7Options.push_back(QString::fromStdString(akseq::loc::tr("map.importFromInput")));
    ff7ProgValues.push_back(kImportFromInput);
  } else {
    for (const auto& inst : ff7Model.instruments) {
      QString label = QStringLiteral("%1: %2").arg(inst.program).arg(QString::fromStdString(inst.name));
      if (inst.generalMidiPatch >= 0) {
        label += QStringLiteral(" (GM %1)").arg(inst.generalMidiPatch);
      }
      ff7Options.push_back(label);
      ff7ProgValues.push_back(inst.program);
    }
    if (ff7ProgValues.size() == 1) {
      for (int p = 0; p < 128; ++p) {
        ff7Options.push_back(QString::fromStdString(
            akseq::loc::tr("map.program", {{"number", std::to_string(p)}})));
        ff7ProgValues.push_back(p);
      }
    }
  }
  // THE MEMBER GETS THE SAME LIST THE DROPDOWNS CARRY, and this assignment is the whole reason the OUTPUT
  // column could not honour a chosen program. `ff7Programs_` is declared in the header and read by
  // `startPreview` to turn a combo INDEX back into a program number, but nothing ever filled it: the
  // constructor built this local, filled every combo from it, and left the member empty. So
  // `idx < ff7Programs_.size()` was always false - even for index 0 - and the output audition silently
  // fell back to the row's SNES sample id, which an FF7 bank resolves as `snesId % articulationCount()`:
  // the wrong instrument, and never the one the user had selected.
  ff7Programs_ = ff7ProgValues;

  for (int snesId : usedSnesPrograms) {
    // The ROM often names a SNES program; when it does not, the fallback label is a catalog sentence rather
    // than an English "Instrument 12" built from a bare std::string (docs/21).
    std::string sName =
        akseq::loc::tr("map.unnamedInstrument", {{"id", std::to_string(snesId)}});
    auto itN = snesNames.find(snesId);
    if (itN != snesNames.end() && !itN->second.empty()) sName = itN->second;

    int gm = -1;
    auto itG = snesGmPatches.find(snesId);
    if (itG != snesGmPatches.end()) gm = itG->second;

    // THE KIND, which is a HARD FILTER in the search: a drum never answers a melodic name or the reverse.
    // A caller that knows the flag passes it; otherwise it is inferred from the name and the patch, and
    // FF4SNES/instruments.json marks its drums with patch 128, which is what makes that work.
    akseq::config::InstrumentKind kind = akseq::config::inferInstrumentKindFromName(sName, gm);
    const auto itK = snesKinds.find(snesId);
    if (itK != snesKinds.end()) kind = itK->second;

    QString label = QStringLiteral("#%1 %2").arg(snesId).arg(QString::fromStdString(sName));
    if (gm >= 0) label += QStringLiteral(" [GM %1]").arg(gm);

    auto* combo = new QComboBox(scrollWidget);
    combo->addItems(ff7Options);

    // THE CLOSEST FF7 SAMPLE, BY NAME. This replaced `instrumentForGm(0, gm)` followed by a substring
    // test: the GM lookup only searched bank 0 and the substring test only fired when the SNES name
    // happened to be contained in the FF7 name, so everything else landed on row 0.
    int bestIdx = 0;
    const akseq::config::InstrumentMatch match =
        akseq::config::matchInstrumentForName(ff7Model, sName, gm, 0, kind);
    if (match.instrument != nullptr) {
      for (std::size_t i = 0; i < ff7ProgValues.size(); ++i) {
        if (ff7ProgValues[i] == match.instrument->program) {
          bestIdx = static_cast<int>(i);
          break;
        }
      }
    }
    // THE CALLER'S OWN ANSWER WINS, AND IS NOT DRESSED UP AS A MATCH. The NES importer hands in
    // `nes_mapping.h`'s per-driver table: pulse 12.5 is moog, pulse 50 is Bsine, the triangle is triS, the
    // kick is kick. That is a decision, so the row starts on it and gets no "best match" suffix and no score
    // tooltip - claiming the name search found it would be a false statement about how it was chosen.
    bool preferredRow = false;
    if (const auto preferred = preferredPrograms_.find(snesId); preferred != preferredPrograms_.end()) {
      for (std::size_t i = 0; i < ff7ProgValues.size(); ++i) {
        if (ff7ProgValues[i] == preferred->second) {
          bestIdx = static_cast<int>(i);
          preferredRow = true;
          break;
        }
      }
    }
    // `bestIdx == 0` after the search means the winning program is not in the list at all, which a model
    // built from the same instruments cannot produce; it is treated as "no suggestion" rather than as a
    // match, so a marking can never land on the placeholder row.
    if (!preferredRow && match.instrument != nullptr && bestIdx > 0) {
      // MARKED, not just selected: the entry itself carries a suffix from the catalog, so a row that was
      // matched looks different from a row that was left alone. The score and the diagnostic reason go in
      // the tooltip - the sentence the user reads comes from `locales/*.txt`, the reason does not.
      const QString suffix = QString::fromStdString(
          akseq::loc::tr(match.approximate ? "map.matchApprox" : "map.matchBest"));
      QString marked = ff7Options[bestIdx];
      marked += QStringLiteral(" - ") + suffix;
      combo->setItemText(bestIdx, marked);
      // A MATCH WITH NO NAME EVIDENCE IS NOT "chosen by name": the tier says the name contributed
      // nothing and the GM patch alone decided, and the sentence the user reads has to say so or it is a
      // claim the search cannot support.
      QString tip = QString::fromStdString(akseq::loc::tr(
          match.nameTier > 0 ? "map.matchTooltip" : "map.matchGmTooltip",
          {{"score", std::to_string(match.score)}}));
      if (!match.reason.empty()) {
        tip += QStringLiteral("\n") + QString::fromStdString(match.reason);
      }
      if (match.drumFilterRejected) {
        tip += QStringLiteral("\n") + QString::fromStdString(akseq::loc::tr("map.matchKindRejected"));
      }
      combo->setItemData(bestIdx, tip, Qt::ToolTipRole);
      combo->setToolTip(tip);
    } else {
      // AN EMPTY MODEL IS NOT A NAME THAT MATCHED NOTHING: with no FF7 instruments handed in there is
      // nothing to match against, and "no FF7 instrument answers to this name" would blame the name.
      combo->setToolTip(
          locText(modelSize_ == 0 ? "map.noModel" : "map.noSuggestion.desc"));
    }
    combo->setCurrentIndex(bestIdx);
    // THE FILTER VIEW: the row's list, seen through a proxy that the popup's own search field
    // (installComboFilter, below) drives. The list is REBUILT into a model this dialog owns rather
    // than wrapping the combo's own model: setModel deletes the combo's default model, so a proxy
    // whose source was THAT model pointed at freed rows and every dropdown rendered blank (measured:
    // currentText() empty on all rows). Each carried-over item keeps its text, its per-item tooltip,
    // and its program number under Qt::UserRole - the role `currentData()` reads - so the readback
    // and the preview stay DATA-KEYED no matter how a search narrows the list (the placeholder row
    // carries -1, which both readers already treat as "no suggestion"). The selected row is re-set
    // after the swap; with the filter empty, source and proxy rows are identical.
    auto* source = new QStandardItemModel(combo);
    for (int i = 0; i < combo->count(); ++i) {
      auto* item = new QStandardItem(combo->itemText(i));
      // THE ROLE IS NOT THE DEFAULT, AND THAT WAS THE DEFECT. `QStandardItem::setData(value)` defaults to
      // `Qt::UserRole + 1`, while `QComboBox::currentData()` (and `itemData`) read `Qt::UserRole` - so every
      // rebuilt item's program was invisible to both readers: `currentData()` came back invalid, the OUTPUT
      // preview fell back to the row's SOURCE program (the user: "the play button for the output samples
      // doesn't play what's listed in the dropdown") and `collectResult` stored an identity mapping for every
      // row. The program MUST live under the role `currentData()` reads; the filter proxy only reshuffles
      // rows, so data-keying also keeps a narrowed list from mis-mapping a choice.
      item->setData(ff7ProgValues[static_cast<std::size_t>(i)], Qt::UserRole);
      const QVariant tip = combo->itemData(i, Qt::ToolTipRole);
      if (tip.isValid()) item->setToolTip(tip.toString());
      source->appendRow(item);
    }
    auto* proxy = new QSortFilterProxyModel(combo);
    proxy->setSourceModel(source);
    proxy->setFilterCaseSensitivity(Qt::CaseInsensitive);
    const int selectedRow = combo->currentIndex();
    combo->setModel(proxy);
    combo->setCurrentIndex(selectedRow);
    installComboFilter(combo, proxy);
    // "IMPORT FROM INPUT" IS AN ACTION, NOT A VALUE. The item exists so a row whose sample the target bank
    // does not have can bring that ONE source sample in (the user's request); choosing it must not leave the
    // dropdown on a sentinel, so the handler copies the sample in and re-points the row at the NEW
    // articulation. Connected on `activated` (a user's choice), never on programmatic selection.
    if (targetBankOutput_) {
      connect(combo, qOverload<int>(&QComboBox::activated), this, [this, snesId](int) {
        const std::optional<int> chosen = chosenProgramFor(snesId);
        if (chosen.has_value() && *chosen == kImportFromInput) {
          performImportFromInput(snesId);
        } else {
          scheduleSongPreviewRefresh();
        }
      });
    } else {
      connect(combo, qOverload<int>(&QComboBox::currentIndexChanged), this, [this](int) {
        scheduleSongPreviewRefresh();
      });
    }
    combos_[snesId] = combo;
    rowLabels_[snesId] = label;
    // THE ROW'S RESULT, IN WORDS, under the same trace switch the input resolution uses above. Added
    // because the FF6 defect was reported as "the modal still shows instrument numbers and not the brr
    // samples", and the screenshot of that modal renders every glyph as a box when no font is installed --
    // so "which label did the row get, and did the OUTPUT column find anything" was unanswerable from the
    // photograph. `label` is what the INPUT cell shows; `suggested` is the entry actually selected.
    if (qEnvironmentVariableIsSet("AKSEQ_NAMES_TRACE")) {
      std::fprintf(stderr, "map output row %-4d input='%s' suggested='%s'%s\n", snesId,
                   label.toUtf8().constData(), combo->currentText().toUtf8().constData(),
                   match.instrument != nullptr ? "" : "  (NO MATCH)");
      std::fflush(stderr);
    }

    // ---- THE TRANSPOSE COLUMN: a value box with OUR two arrows stacked at its right ----
    //
    // The box is `NoButtons` because Qt's stepper is two arrows SIDE BY SIDE, which reads as a different
    // control from the transport's and doubles the column width. Typing is still allowed and still
    // committed on focus-out (`keyboardTracking(false)`), because a half-typed number is not a transpose.
    auto* transposeCell = new QWidget(scrollWidget);
    // THE CELLS ARE TRANSPARENT. The dialog's own rule paints every nested widget of the scroll area with
    // the panel surface (it is what stopped the "darker panel than the app" report), and these two little
    // containers were caught by it: a dark plate wider than the two arrows standing in it. Naming them is
    // what scopes the exception.
    transposeCell->setObjectName(QStringLiteral("mapRowCell"));
    auto* transposeRow = new QHBoxLayout(transposeCell);
    transposeRow->setContentsMargins(0, 0, 0, 0);
    transposeRow->setSpacing(0);

    auto* box = new TransposeSpinBox(transposeCell);
    // THE ROW'S STARTING TRANSPOSE, when the caller knows one. Empty for the FF4 import — the user's "default
    // ONLY FOR FF123" — and filled from the NES importer's per-driver table for a NES import.
    const auto startTranspose = preferredTranspose_.find(snesId);
    box->setValue(startTranspose != preferredTranspose_.end() ? startTranspose->second : 0);
    // THE RANGE COMES FROM THE CODE. The sentence used to say "-24 to +24" while the box allowed 48, so
    // the tooltip contradicted the control it described; a substitution cannot drift.
    box->setToolTip(QString::fromStdString(akseq::loc::tr(
        "map.transpose.hint",
        {{"range", "-" + std::to_string(kMaxTranspose) + " to +" + std::to_string(kMaxTranspose)}})));
    transposeRow->addWidget(box);

    auto* stepColumn = new QWidget(transposeCell);
    stepColumn->setObjectName(QStringLiteral("mapRowCell"));
    auto* stepLayout = new QVBoxLayout(stepColumn);
    stepLayout->setContentsMargins(0, 0, 0, 0);
    stepLayout->setSpacing(0);
    auto* stepUp = new StepArrowButton(StepArrowButton::Direction::Up, theme, stepColumn);
    auto* stepDown = new StepArrowButton(StepArrowButton::Direction::Down, theme, stepColumn);
    stepUp->setTheme(theme);
    stepDown->setTheme(theme);
    stepLayout->addWidget(stepUp);
    stepLayout->addWidget(stepDown);
    transposeRow->addWidget(stepColumn);
    connect(stepUp, &QToolButton::clicked, box, &QSpinBox::stepUp);
    connect(stepDown, &QToolButton::clicked, box, &QSpinBox::stepDown);
    connect(box, qOverload<int>(&QSpinBox::valueChanged), this, [this](int) {
      scheduleSongPreviewRefresh();
    });

    transpose_[snesId] = box;
    stepUp_[snesId] = stepUp;
    stepDown_[snesId] = stepDown;

    // ---- THE TWO AUDITION COLUMNS: the source sample on the left of the row, the mapped result on the
    // right. INPUT plays the ORIGINAL sample at the pitch the input driver plays it (the transpose is
    // ignored there by design); OUTPUT plays through the target bank with this row's transpose applied.
    auto* inputPlay = new SquarePlayButton(
        theme, QString::fromStdString(akseq::loc::tr("map.preview.hint")), scrollWidget);
    auto* outputPlay = new SquarePlayButton(
        theme, QString::fromStdString(akseq::loc::tr("map.preview.output.hint")), scrollWidget);
    inputPlay_[snesId] = inputPlay;
    outputPlay_[snesId] = outputPlay;
    connect(inputPlay, &QToolButton::clicked, this,
            [this, snesId, inputPlay]() { startPreview(snesId, false, inputPlay); });
    connect(outputPlay, &QToolButton::clicked, this,
            [this, snesId, outputPlay]() { startPreview(snesId, true, outputPlay); });

    const int line = static_cast<int>(grid->rowCount());
    auto* name = new QLabel(label, scrollWidget);
    name->setObjectName(QStringLiteral("mapRowLabel"));
    grid->addWidget(name, line, 0);
    grid->addWidget(inputPlay, line, 1);
    grid->addWidget(transposeCell, line, 2);
    // THE "NOISE" CHECKBOX SITS BESIDE THE INSTRUMENT, INSIDE THE SAME CELL — never a new grid column. The user:
    // *"your output previews for the noise extended the noise dropdowns ... That extension pushed the play
    // preview buttons off of the modal that they're clipped out of view."* A fifth column widened every row and
    // pushed the audition buttons past the edge, so the checkbox shares the OUTPUT cell with the combo instead:
    // the combo keeps its own styling (the transparent rule below) and the cell's width does not change.
    if (noiseFlagRows_.count(snesId) != 0) {
      auto* cell = new QWidget(scrollWidget);
      cell->setObjectName(QStringLiteral("mapRowCell"));  // transparent: the rule in this dialog's sheet
      auto* cellRow = new QHBoxLayout(cell);
      cellRow->setContentsMargins(0, 0, 0, 0);
      cellRow->setSpacing(6);
      cellRow->addWidget(combo, 1);
      auto* noiseBox = new QCheckBox(QString::fromStdString(akseq::loc::tr("map.noiseFlag")), cell);
      noiseBox->setObjectName(QStringLiteral("mapNoiseBox"));
      noiseBox->setChecked(true);  // "keep it enabled"
      // THE LABEL ON THE LEFT, THE BOX ON THE RIGHT. RightToLeft does that without a second widget: Qt draws a
      // check box's text first and its indicator last in an RTL layout.
      noiseBox->setLayoutDirection(Qt::RightToLeft);
      noiseBox->setToolTip(QString::fromStdString(akseq::loc::tr("map.noiseFlag.hint")));
      noiseBoxes_[snesId] = noiseBox;
      connect(noiseBox, &QCheckBox::toggled, this, [this](bool) {
        scheduleSongPreviewRefresh();
      });
      cellRow->addWidget(noiseBox, 0);
      grid->addWidget(cell, line, 3);
    } else {
      grid->addWidget(combo, line, 3);
    }
    grid->addWidget(outputPlay, line, 4);
  }

  // THE WIDTHS, ONCE, FROM THE FONT. Every dropdown is as wide as the widest entry in the whole column -
  // including the " - closest match" suffix this dialog appends itself - so no row can elide its own text
  // and the play buttons and steppers line up down the pane.
  {
    int widestText = 0;
    for (const auto& [id, combo] : combos_) {
      (void)id;
      const QFontMetrics metrics(combo->font());
      for (int i = 0; i < combo->count(); ++i) {
        widestText = std::max(widestText, metrics.horizontalAdvance(combo->itemText(i)));
      }
    }
    // THE CHROME THE TEXT SITS IN, from the style and the dialog sheet rather than from a guess: the arrow Qt
    // reserves (PM_ScrollBarExtent), the sheet's own 8px padding a side, the border, and a small cushion -
    // the first version assumed 6px of padding and every combo elided its last character.
    const int chrome = scrollWidget->style()->pixelMetric(QStyle::PM_ScrollBarExtent, nullptr, scrollWidget) +
                       2 * 8 + 2 + 6;
    for (auto& [id, combo] : combos_) {
      (void)id;
      combo->setMinimumWidth(widestText + chrome);
    }
    // And the value box, sized for the WIDEST VALUE THE RANGE CAN PRODUCE - "-48", three characters with
    // the sign - rather than for zero. Measured from the font with the stylesheet's own padding (4px a
    // side), the border, and an allowance for the caret, with a floor so a small display font cannot shrink
    // it to the point where "-48" is clipped. A fixed width is what makes every row's box the same width,
    // which is what lets the boxes and the steppers line up as one column.
    const QFontMetrics valueMetrics(font());
    const int boxWidth =
        std::max(kTransposeBoxMinWidth,
                 valueMetrics.horizontalAdvance(transposeSampleText()) + 2 * 4 + 2 + 6);
    for (auto& [id, box] : transpose_) {
      (void)id;
      box->setFixedWidth(boxWidth);
    }
  }
  // THE SLACK GOES BELOW THE LAST ROW. A QGridLayout spreads spare height across its rows when nothing
  // claims it, which is what pushed the rows apart and made the list look like it was hanging from the
  // bottom of the pane instead of starting at the top.
  grid->setRowStretch(grid->rowCount(), 1);

  // WIDE ENOUGH FOR ITS OWN TABLE. The two audition columns cost horizontal room, and with no minimum
  // the longest entry in the output column began to elide - "no suggestion (leave unchanged" - which is a
  // dropdown whose text the user cannot read. Asked of the widget that has to fit (its minimum plus the
  // scrollbar it may need), and CAPPED by the screen: a translation wider than the display must get a
  // scrollbar rather than a window whose right edge is off screen.
  //
  // ⚠ IT DID NOT DO THAT, AND THE COMMENT WAS TRUE OF THE INTENT RATHER THAN THE CODE. `scroll` was given
  // `contentMinimum` unconditionally, and the DIALOG's minimum was then capped by the screen -- so on a
  // display narrower than the table the DIALOG stopped at the screen while the SCROLL AREA inside it kept
  // asking for the full width. The result is a viewport wider than its own window: the right-hand column
  // is laid out past the edge and is simply not on screen, with no scrollbar to reach it, because the
  // scroll area believes it already has the room. MEASURED on the 800x800 offscreen display with an FF6
  // song: `wanted at least 887x177, got 752x400` -- 135px of the instrument column laid out where nobody
  // can see or scroll to it.
  //
  // So the CAP IS APPLIED TO THE SCROLL AREA, which is the widget that would otherwise overflow, and the
  // dialog is sized from the result. On a display with room nothing changes (887 <= 1872, so the table
  // gets its full width). On a narrow one the viewport takes what fits and the horizontal scrollbar
  // appears, which is what this block always said should happen.
  //
  // THE DIALOG'S WIDTH IS THEN ASKED OF THE LAYOUT RATHER THAN SUMMED BY HAND. Adding the scroll area's
  // width to the column's margins looked right and was 3px short -- a `QScrollArea` frame that no margin
  // in this file accounts for -- which left the dialog reporting `wanted 755, got 752` and still clipping
  // a sliver. `minimumSizeHint()` after the cap is the layout's own answer and cannot drift from it.
  {
    const int contentMinimum =
        scrollWidget->minimumSizeHint().width() + metrics::kScrollBarThickness;
    const QMargins margins = col->contentsMargins();
    const QScreen* screen = QGuiApplication::primaryScreen();
    const int available =
        screen != nullptr ? screen->availableGeometry().width() - 48 : contentMinimum;
    const int roomForViewport = std::max(240, available - margins.left() - margins.right());
    scroll->setMinimumWidth(std::min(contentMinimum, roomForViewport));
    setMinimumWidth(std::max(540, std::min(minimumSizeHint().width(), available)));
  }

  scroll->setWidget(scrollWidget);
  col->addWidget(scroll, 1);

  // ===================== THE REVERB ROW =====================
  //
  // The preset the import will write into the sequence HEADER (`Sequence::reverbType`) — the other half of the
  // reverb, whose per-track `0xC2 ReverbOn` the import emits for every track. The rows are the driver's own
  // `spu_reverb.h` table, plus the "none" entry the Songs tab's own Reverb modal offers, so the two places a
  // user can set this cannot name a preset differently. Only built when the caller asks for it: -1 means the
  // FF4 mapping modal gains nothing, which is the user's "ONLY FOR FF123".
  //
  // NOT IN TARGET-BANK MODE. When the OUTPUT column is a SNES driver's own bank (FF4/FF5/FF6), the echo is that
  // driver's hardwired S-DSP setting (`codec::snes::reverbToEcho`: FF4 EDL 5/EFB 0x46, FF5/FF6 EDL 5/EFB 0x64,
  // EVOL 0x19, identity FIR) and `Playback::load` applies it in place of the PS1 reverb. Offering a PS1 reverb
  // preset here would claim the FF4 path uses "Hall", which is exactly the driver-fidelity confusion this round
  // removed from the Export modal. The row is therefore hidden rather than repurposed.
  if (reverbChoice_ >= 0 && !targetBankOutput_) {
    auto* reverbRow = new QHBoxLayout();
    reverbRow->setContentsMargins(12, 0, 12, 6);
    auto* reverbLabel = new QLabel(QString::fromStdString(akseq::loc::tr("map.reverb")), this);
    reverbLabel->setObjectName(QStringLiteral("mapColumnHeader"));
    reverbLabel->setToolTip(QString::fromStdString(akseq::loc::tr("map.reverb.hint")));
    auto* reverbBox = new QComboBox(this);
    reverbBox->setObjectName(QStringLiteral("mapReverbBox"));
    reverbBox->setToolTip(QString::fromStdString(akseq::loc::tr("map.reverb.hint")));
    reverbBox->addItem(QString::fromStdString(akseq::loc::tr("map.reverb.none")), 0);
    // THE TYPE IS THE TABLE INDEX: `reverbPresetForType` returns `&kReverbPresets[type]` and refuses 0, so the
    // four reachable presets are indices 1..4 and index 0 (Room) is deliberately not offered — the text on each
    // row is the preset's own name, so the number beside it is never the only thing naming it.
    for (std::size_t i = 1; i < akseq::chip::spu::kReverbPresetCount; ++i) {
      const akseq::chip::spu::ReverbPreset& preset = akseq::chip::spu::kReverbPresets[i];
      reverbBox->addItem(QStringLiteral("%1: %2").arg(static_cast<int>(i)).arg(QString::fromUtf8(preset.name)),
                         static_cast<int>(i));
    }
    const int wanted = reverbBox->findData(reverbChoice_);
    if (wanted >= 0) reverbBox->setCurrentIndex(wanted);
    reverbBox_ = reverbBox;
    connect(reverbBox_, qOverload<int>(&QComboBox::currentIndexChanged), this, [this](int) {
      scheduleSongPreviewRefresh();
    });
    reverbRow->addWidget(reverbLabel, 0);
    reverbRow->addStretch(1);
    reverbRow->addWidget(reverbBox, 0);
    col->addLayout(reverbRow);
  }

  // ONE place that reads the rows into the result, so the two accept buttons cannot drift apart. A row
  // left on the "no suggestion" placeholder is OMITTED from the mapping rather than stored as a guess:
  // the converter then applies its own default for that program, which is the behaviour the mapping had
  // before for an unknown id, but here it is a state the user chose on purpose and can see.
  //
  // THE PASS IS A MEMBER (`collectResult`) rather than a lambda local to this constructor, because the gated
  // check must read the SAME answer the buttons return: a check that re-derived the mapping could agree with
  // the audio while the result the import consumes was wrong. See its definition below the constructor.
  const auto collect = [this]() { collectResult(); };

  // THE FF8 CONSOLIDATION OPTION, above the action bar. Checked by default, because a static conversion
  // otherwise has to drop tracks in a song that has more than 24 of them; the user's words: "merge tracks
  // with empty parts together to fit all tracks". It is OFFERED only by the FF8 caller, so the FF4/FF5/FF6
  // modals are byte-for-byte the dialogs they were.
  if (offerMergeTracks) {
    // THE SAME SWITCH STYLE AS THE NES "noise" ROW. That control is a QCheckBox whose LABEL is on the LEFT
    // and whose indicator is on the RIGHT (`Qt::RightToLeft` moves it there without a second widget), named
    // `mapNoiseBox` and sized by the dialog sheet's checkbox rule. A bare full-width left-aligned checkbox
    // read as a stray form control rather than part of this modal, so this option is built the same way,
    // right-aligned like the row switches above it.
    auto* mergeRow = new QHBoxLayout();
    mergeRow->addStretch(1);
    mergeTracksBox_ = new QCheckBox(QString::fromStdString(akseq::loc::tr("map.mergeTracks")), this);
    mergeTracksBox_->setObjectName(QStringLiteral("mapNoiseBox"));
    mergeTracksBox_->setLayoutDirection(Qt::RightToLeft);
    // The noise switch sits on the scroll area's pane surface, so its default control face blends in; this
    // one sits on the dialog's own surface, where that same face shows as a pale strip around the label.
    mergeTracksBox_->setStyleSheet(QStringLiteral("QCheckBox { background: transparent; }"));
    mergeTracksBox_->setChecked(mergeTracksDefault);
    mergeTracksBox_->setToolTip(QString::fromStdString(akseq::loc::tr("map.mergeTracks.desc")));
    connect(mergeTracksBox_, &QCheckBox::toggled, this, [this](bool) {
      scheduleSongPreviewRefresh();
    });
    mergeRow->addWidget(mergeTracksBox_);
    col->addLayout(mergeRow);
  }

  // THE SNES-TARGET CONSOLIDATION OPTION (the user's 2026-10-19 scenario-1 report). An FF4/FF5/FF6 target has
  // the S-DSP's eight voices; a 13-track FF7 song would otherwise export its first eight tracks and truncate
  // the rest with no way to keep the parts. The user asked for exactly this control on the mapping modal:
  // "if any song over 8 tracks is opened, it should be giving an option on the mapping modal to try and
  // consolidate any tracks it can to 8 tracks then truncate the rest." Checked by default for the same
  // reason the FF8 option is: the alternative is silent truncation. Only a caller that passed a budget sees
  // it, so the FF7/PSX modals are unchanged. Same widget style as the FF8 option above.
  if (consolidateBudget_ > 0) {
    auto* consolidateRow = new QHBoxLayout();
    consolidateRow->addStretch(1);
    const std::string budget = std::to_string(consolidateBudget_);
    consolidateBox_ = new QCheckBox(
        QString::fromStdString(akseq::loc::tr("map.consolidateTracks", {{"budget", budget}})), this);
    consolidateBox_->setObjectName(QStringLiteral("mapConsolidateBox"));
    consolidateBox_->setLayoutDirection(Qt::RightToLeft);
    consolidateBox_->setStyleSheet(QStringLiteral("QCheckBox { background: transparent; }"));
    consolidateBox_->setChecked(true);
    consolidateBox_->setToolTip(
        QString::fromStdString(akseq::loc::tr("map.consolidateTracks.desc", {{"budget", budget}})));
    connect(consolidateBox_, &QCheckBox::toggled, this, [this](bool) {
      scheduleSongPreviewRefresh();
    });
    consolidateRow->addWidget(consolidateBox_);
    col->addLayout(consolidateRow);
  }

  // Bottom action bar
  auto* btnRow = new QHBoxLayout();

  // "CONVERT ORIGINAL" IS THE SOURCE-SAMPLE PATH and exists only for the SNES AKAO writers. Every other
  // output driver is offered the target-library mapping alone (`offerConvertOriginal_` false), so the modal
  // never presents a button whose answer the shell would have to refuse by name.
  if (offerConvertOriginal_) {
    auto* replaceBtn = new QPushButton(QString::fromStdString(akseq::loc::tr("map.replaceSoundbank")), this);
    replaceBtn->setToolTip(QString::fromStdString(akseq::loc::tr("map.replaceSoundbank.desc")));
    replaceBtn->setStyleSheet(QStringLiteral("font-weight: bold;"));
    replaceBtn->setDefault(true);
    connect(replaceBtn, &QPushButton::clicked, this, [this, collect]() {
      stopSongPreview();
      result_.accepted = true;
      result_.replaceSoundbank = true;
      // CONVERT. The label is "Convert Original", and for a source with its own LFO that is exactly what the
      // user described: "translates over the music from the FF6 music system into the current driver's
      // (including LFO)". So the source's own modulators are CARRIED, not replaced.
      result_.arrange = false;
      collect();
      accept();
    });
    btnRow->addWidget(replaceBtn);
  }

  previewRefreshTimer_ = new QTimer(this);
  previewRefreshTimer_->setSingleShot(true);
  connect(previewRefreshTimer_, &QTimer::timeout, this, [this]() {
    if (songPreviewPlaying_ && previewSongCallback_) {
      collectResult();
      previewSongCallback_(result_);
    }
  });

  previewSongBtn_ = new QPushButton(QString::fromStdString(akseq::loc::tr("modal.previewSong")), this);
  previewSongBtn_->setToolTip(QString::fromStdString(akseq::loc::tr("modal.previewSong.desc")));
  previewSongBtn_->setVisible(previewSongCallback_ != nullptr);
  connect(previewSongBtn_, &QPushButton::clicked, this, &InstrumentMappingDialog::toggleSongPreview);
  btnRow->addWidget(previewSongBtn_);

  btnRow->addStretch(1);

  auto* cancelBtn = new QPushButton(QString::fromStdString(akseq::loc::tr("map.cancel")), this);
  connect(cancelBtn, &QPushButton::clicked, this, [this]() {
    stopSongPreview();
    reject();
  });
  btnRow->addWidget(cancelBtn);

  auto* applyBtn = new QPushButton(QString::fromStdString(akseq::loc::tr("map.apply")), this);
  applyBtn->setToolTip(QString::fromStdString(akseq::loc::tr("map.apply.desc")));
  applyBtn->setStyleSheet(QStringLiteral("font-weight: bold;"));
  // With no "Convert Original" the mapping IS the answer, so this is the default button: Enter must not be
  // a no-op or cancel.
  if (!offerConvertOriginal_) applyBtn->setDefault(true);
  connect(applyBtn, &QPushButton::clicked, this, [this, collect]() {
    stopSongPreview();
    result_.accepted = true;
    result_.replaceSoundbank = false;
    // ARRANGE. The label is "Arrange to Driver", and the user's description of the ARRANGE button is:
    // "keeps the default FF7 vibrato, and re-maps the entire song to FF7's samples (as if you were
    // listening to the song in FF7 itself, it would take on FF7's stylistic choices and it would be
    // arranged)". So the source's LFO is DELIBERATELY DISCARDED -- that is what "takes on FF7's stylistic
    // choices" means for a modulator -- and the mapping goes onto the target's own palette.
    //
    // THE BUTTONS THE USER DESCRIBED THEREFORE ALREADY EXIST under these two labels; what was missing is
    // that `arrange` was never set, so both paths emitted the same modulators. It is set here, and it is
    // the ONLY difference the flag carries: the bank choice stays `replaceSoundbank`, which is the button's
    // own existing meaning ("Convert Original" replaces the bank, "Arrange to Driver" does not).
    result_.arrange = true;
    collect();
    accept();
  });
  btnRow->addWidget(applyBtn);

  col->addLayout(btnRow);

  // THE CHECK IS DRIVEN BY `setPlayback`, NOT FROM HERE - see that method's definition for why running it
  // from this constructor is what produced the misleading `pressed=1 peak=0`.
}

// THE ACCEPT BUTTONS' ONE READ PASS, as a member so the gated check can read the SAME answer instead of
// re-deriving it: a second derivation is a second chance to disagree with the audio, which this modal has now
// produced twice (the "input plays the 12.5% pulse" defect and the output/data-role one).
void InstrumentMappingDialog::collectResult() {
  result_.mapping.clear();
  result_.transpose.clear();
  result_.keepNoiseFlag = true;
  // THE REVERB ROW IS PART OF THE SAME ANSWER, read here so the two accept buttons cannot disagree about it
  // either: -1 stays -1 for a caller that built no row, and 0 is "none", which the shell turns into "no
  // per-track ReverbOn" rather than a preset the user did not ask for.
  if (reverbBox_ != nullptr) result_.reverbType = reverbBox_->currentData().toInt();
  // THE FF8 CONSOLIDATION CHECKBOX is part of the same answer: it changes what the conversion does to the
  // track list, so it has to be read by BOTH accept buttons exactly like the mapping is.
  if (mergeTracksBox_ != nullptr) result_.mergeEmptyParts = mergeTracksBox_->isChecked();
  // THE SNES CONSOLIDATION CHECKBOX is read the same way, and returns the CHANNEL BUDGET (0 = do not touch
  // the track list) so the caller cannot confuse "off" with "consolidate to zero".
  result_.consolidateToTracks =
      (consolidateBox_ != nullptr && consolidateBox_->isChecked()) ? consolidateBudget_ : 0;
  for (const auto& [snesId, combo] : combos_) {
    (void)combo;
    // DATA-KEYED, NOT ROW-KEYED: the selected item carries its program under Qt::UserRole, so the
    // instrument filter (which reshuffles the dropdown's rows) cannot mis-map a choice. This is the same
    // read the OUTPUT preview makes - see `chosenProgramFor`. No selection at all is a broken item model;
    // the placeholder row carries -1 and is left OUT of the mapping on purpose - the converter applies its
    // own default for that program.
    const std::optional<int> chosen = chosenProgramFor(snesId);
    if (!chosen.has_value()) {
      result_.mapping[snesId] = snesId;
    } else if (*chosen >= 0) {  // < 0 is the placeholder: no suggestion
      result_.mapping[snesId] = *chosen;
    }
    // THE TRANSPOSE IS READ IN THE SAME PASS, for the same reason the mapping is: the two are one answer
    // about one row, and a second pass is a second chance for them to disagree.
    const auto box = transpose_.find(snesId);
    if (box != transpose_.end() && box->second != nullptr) {
      box->second->interpretText();
      result_.transpose[snesId] = box->second->value();
    }
    // AND THE NOISE CHECKBOX, read in the same pass: ONE flag for the whole dialog, because there is one
    // noise channel -- false as soon as any of its rows is unchecked.
    const auto noiseBox = noiseBoxes_.find(snesId);
    if (noiseBox != noiseBoxes_.end() && noiseBox->second != nullptr && !noiseBox->second->isChecked()) {
      result_.keepNoiseFlag = false;
    }
  }
  // THE TARGET-BANK MODE IS PART OF THE SAME ANSWER: which kind of value `mapping` carries, and the bank the
  // imported samples live in. Set here so BOTH accept buttons and the gated check read one result.
  result_.targetBankMapping = targetBankOutput_;
  result_.targetBank = targetBankOutput_ ? targetBank_ : nullptr;
  result_.importedSamples = importedSampleCount_;
}

// THE ANSWER THE ACCEPT BUTTONS WOULD RETURN, for the gated demo. It runs `collectResult` - the buttons' own
// pass - so the check covers the readback the import consumes, not just the preview's local derivation.
std::map<int, int> InstrumentMappingDialog::mappingForCheck() {
  collectResult();
  return result_.mapping;
}

std::map<int, int> InstrumentMappingDialog::transposeForCheck() {
  collectResult();
  return result_.transpose;
}

// =====================================================================================================
// "IMPORT FROM INPUT" AND THE TARGET-BANK LISTING (the user's 2026-10-18 report)
// =====================================================================================================

int InstrumentMappingDialog::targetBankArticulationCount() const {
  return targetBank_ == nullptr ? 0 : static_cast<int>(targetBank_->articulationCount());
}

// KEEP "IMPORT FROM INPUT" LAST. An imported instrument is appended to every row's list just before that item
// by inserting at `rowCount() - 1`; every row shares the same order, so a later import still comes before the
// choice that creates it.
void InstrumentMappingDialog::appendTargetBankOption(int articulation, const QString& label) {
  for (auto& entry : combos_) {
    QComboBox* combo = entry.second;
    if (combo == nullptr) continue;
    auto* proxy = qobject_cast<QSortFilterProxyModel*>(combo->model());
    auto* source = proxy != nullptr ? qobject_cast<QStandardItemModel*>(proxy->sourceModel()) : nullptr;
    if (source == nullptr) continue;
    auto* item = new QStandardItem(label);
    item->setData(articulation, Qt::UserRole);
    const int row = std::max(0, source->rowCount() - 1);
    source->insertRow(row, item);
  }
}

void InstrumentMappingDialog::performImportFromInput(int snesId) {
  lastImportError_.clear();
  const auto comboIt = combos_.find(snesId);
  if (comboIt == combos_.end() || comboIt->second == nullptr) return;
  QComboBox* combo = comboIt->second;

  // WHICH SOURCE SAMPLE. The row's INPUT articulation, resolved the way `startPreview` resolves the input
  // column: the row id may be the source bank's program directly (FF4/FF5/FF6) or a caller-supplied program
  // (the NES mapper's voice rows).
  int program = snesId;
  if (const auto wanted = inputPrograms_.find(snesId); wanted != inputPrograms_.end()) program = wanted->second;
  const std::shared_ptr<const akseq::play::AkaoBank>& sourceBank = banks_.sourceBank;
  if (sourceBank == nullptr || sourceBank->empty()) {
    lastImportError_ = "the INPUT column has no bank, so there is no sample to import";
    combo->setCurrentIndex(0);
    return;
  }
  const std::size_t sourceArticulation = sourceBank->articulationForProgram(program);
  QString name = QString::fromStdString(sourceBank->nameForArticulation(sourceArticulation));
  if (name.isEmpty()) {
    const auto label = rowLabels_.find(snesId);
    name = label != rowLabels_.end() ? label->second : QStringLiteral("#%1").arg(snesId);
  }

  // THE MODAL'S OWN COPY OF THE TARGET BANK, made on the first import. The caller's shared bank is never
  // mutated: it may be the one the session is playing through, and an import is an edit to the OUTPUT set
  // that only this modal's answer should carry.
  if (!editableTargetBank_) {
    if (targetBank_ == nullptr) {
      lastImportError_ = "no target bank is loaded";
      combo->setCurrentIndex(0);
      return;
    }
    editableTargetBank_ = std::make_shared<akseq::play::AkaoBank>(*targetBank_);
  }
  const akseq::play::ImportedArticulation imported = akseq::play::importArticulationFromBank(
      *editableTargetBank_, *sourceBank, sourceArticulation, name.toStdString());
  if (!imported.ok()) {
    lastImportError_ = imported.error;
    combo->setCurrentIndex(0);
    return;
  }
  if (targetBankOutput_ && !editableTargetBank_->programMap.empty()) {
    if (editableTargetBank_->programMap.size() <= imported.articulation) {
      editableTargetBank_->programMap.resize(imported.articulation + 1u, -1);
    }
    editableTargetBank_->programMap[imported.articulation] =
        static_cast<std::int32_t>(imported.articulation);
  }
  ++importedSampleCount_;
  // THE OUTPUT PREVIEW AFTER AN IMPORT MUST PLAY THE NEW SAMPLE: the modal's target bank becomes the copy
  // that holds it (the member is a shared_ptr<const>, and the editable copy keeps ownership).
  targetBank_ = editableTargetBank_;
  const QString label = QStringLiteral("%1: %2")
                            .arg(static_cast<int>(imported.articulation))
                            .arg(name);
  appendTargetBankOption(static_cast<int>(imported.articulation), label);
  // POINT THIS ROW AT IT, through the data role, so the accept pass stores the new articulation.
  for (int i = 0; i < combo->count(); ++i) {
    if (combo->itemData(i, Qt::UserRole).toInt() == static_cast<int>(imported.articulation)) {
      combo->setCurrentIndex(i);
      break;
    }
  }
  scheduleSongPreviewRefresh();
}

std::vector<std::string> InstrumentMappingDialog::targetBankListingForCheck() const {
  std::vector<std::string> out;
  char buf[768];
  std::snprintf(buf, sizeof(buf),
                "target-bank: mode=%d driver='%s' articulation(s)=%d rows=%zu imported=%d",
                targetBankOutput_ ? 1 : 0, targetDriverTitle_.c_str(), targetBankArticulationCount(),
                combos_.size(), importedSampleCount_);
  out.push_back(buf);
  if (!targetBankOutput_) {
    out.push_back("target-bank: NOT in target-bank mode (the OUTPUT column is the FF7 catalogue)");
    return out;
  }
  if (!combos_.empty() && combos_.begin()->second != nullptr) {
    QComboBox* combo = combos_.begin()->second;
    // EVERY ITEM, because the check asserts WHICH bank the column lists - "a known FF4 name is present and a
    // FF7-only name is not" is a property of the whole list, and the first few entries cannot show it.
    std::string labels;
    for (int i = 0; i < combo->count(); ++i) {
      if (!labels.empty()) labels += " | ";
      labels += combo->itemText(i).toStdString();
    }
    std::string listLine = "target-bank output list: " + std::to_string(combo->count()) + " item(s); first: " +
                           labels;
    out.push_back(std::move(listLine));
    const bool hasImport = combo->count() > 0 &&
                           combo->itemData(combo->count() - 1, Qt::UserRole).toInt() == kImportFromInput;
    out.push_back(std::string("target-bank import choice: ") +
                  (hasImport ? "present (last item)" : "MISSING"));
  }
  for (const auto& entry : combos_) {
    const int snesId = entry.first;
    const std::optional<int> chosen = chosenProgramFor(snesId);
    const auto label = rowLabels_.find(snesId);
    std::snprintf(buf, sizeof(buf), "target-bank row %d: input='%s' output='%s' value=%d", snesId,
                  label != rowLabels_.end() ? label->second.toStdString().c_str() : "?",
                  entry.second == nullptr ? "?" : entry.second->currentText().toStdString().c_str(),
                  chosen.has_value() ? *chosen : -999);
    out.push_back(buf);
  }
  return out;
}

std::vector<std::string> InstrumentMappingDialog::importFromInputForCheck(int snesId) {
  std::vector<std::string> out;
  const int before = targetBankArticulationCount();
  performImportFromInput(snesId);
  const int after = targetBankArticulationCount();
  char buf[768];
  std::snprintf(buf, sizeof(buf),
                "target-bank import: row=%d articulation(s) %d -> %d, imported=%d%s", snesId, before, after,
                importedSampleCount_, lastImportError_.empty() ? "" : " FAILED");
  out.push_back(buf);
  if (!lastImportError_.empty()) out.push_back("target-bank import error: " + lastImportError_);
  const std::optional<int> chosen = chosenProgramFor(snesId);
  std::snprintf(buf, sizeof(buf), "target-bank import: row value now %d (bank articulation count %d)",
                chosen.has_value() ? *chosen : -999, after);
  out.push_back(buf);
  return out;
}

// WHERE THE AUDITION PLAYS, AND WHEN THE GATED CHECK RUNS.
//
// `setPlayback` is the first moment the dialog is BOTH fully constructed AND actually wired: the shell
// calls it immediately after construction at both of its call sites, so this is where the demo belongs.
//
// WHY NOT THE CONSTRUCTOR (the original defect the check was misreading). A demo run from the constructor
// drove `startPreview` with `playback_ == nullptr` - no engine at all. `previewCount_` was incremented
// outside the engine guard, so that ran anyway and the dump printed `pressed=1 peak=0`: the exact
// signature of "the press reaches the engine and the slot is silent", which is NOT what was happening.
// Nothing was rendering, because nothing could.
//
// WHY NOT A DEFERRED ZERO-TIMER, which was the first attempt at this fix. `QTimer::singleShot(0, ...)`
// does run after the caller's `setPlayback`, but the screenshot path DESTROYS its modal once the grab is
// finished, and the timer can then fire on freed memory: the dump printed uninitialised peaks
// (`peak=-1879048192`) from a dangling `this`. A synchronous run here cannot outlive the caller.
//
// DEFINED HERE RATHER THAN INLINE IN THE HEADER so that this translation unit owns the demo call and the
// header stays free of <QTimer> and of the playback layer's definition.
void InstrumentMappingDialog::setPlayback(Playback* playback) {
  playback_ = playback;
  if (qEnvironmentVariableIsSet("AKSEQ_MAP_PREVIEW_DEMO")) runPreviewDemo();
}

void InstrumentMappingDialog::setPreviewSongCallback(PreviewSongFn callback) {
  previewSongCallback_ = std::move(callback);
  if (previewSongBtn_ != nullptr) {
    previewSongBtn_->setVisible(previewSongCallback_ != nullptr);
  }
}

void InstrumentMappingDialog::stopSongPreview() {
  if (previewRefreshTimer_ != nullptr) previewRefreshTimer_->stop();
  if (!songPreviewPlaying_) return;
  songPreviewPlaying_ = false;
  if (stopPreviewSongCallback_) stopPreviewSongCallback_();
  if (previewSongBtn_ != nullptr) {
    previewSongBtn_->setText(QString::fromStdString(akseq::loc::tr("modal.previewSong")));
  }
}

void InstrumentMappingDialog::scheduleSongPreviewRefresh() {
  if (!songPreviewPlaying_ || !previewSongCallback_ || previewRefreshTimer_ == nullptr) return;
  previewRefreshTimer_->start(120);
}

void InstrumentMappingDialog::toggleSongPreview() {
  if (songPreviewPlaying_) {
    stopSongPreview();
    return;
  }
  if (!previewSongCallback_) return;
  stopPreview();
  collectResult();
  songPreviewPlaying_ = true;
  if (previewSongBtn_ != nullptr) {
    previewSongBtn_->setText(QString::fromStdString(akseq::loc::tr("modal.stopPreview")));
  }
  previewSongCallback_(result_);
}

// ONE SLOT. Pressing a button while another is playing stops that one first, and pressing the playing one
// stops it: a queue would play the previous instrument before the one the user just asked for.
void InstrumentMappingDialog::startPreview(int snesId, bool output, QToolButton* button) {
  if (button == nullptr) return;
  stopSongPreview();
  if (playingButton_ == button) {
    stopPreview();
    return;
  }
  stopPreview();

  // NO ENGINE, NO PREVIEW - and say so on the button rather than counting a press that rendered nothing.
  // This is the state the check used to drive the demo in (before `setPlayback`), and the guard is what
  // makes the reported count mean "the engine was reached" instead of "a handler ran": `previewCount_` is
  // incremented only past this point, so `pressed=1` can no longer be produced by a preview that never
  // reached the engine. `setPlayback`'s contract says a null pointer leaves the buttons present but inert,
  // which is exactly this, and the tooltip is where a user can see WHY the button does nothing.
  if (playback_ == nullptr) {
    setPreviewButton(button, false);
    return;
  }

  // WHICH BANK. The output column is the TARGET driver's sound - the whole point of the mapping is FF4 ->
  // FF7 - so it renders through `targetBank_`; the input column renders the source.
  //
  // IF A COLUMN'S OWN BANK IS ABSENT THE OTHER ONE STANDS IN, which is the fallback `ImportPreviewBanks`
  // promises in the header and which was NOT implemented: `playAuditionFromBank` returns on its first line
  // for a null bank, so a column whose bank the caller could not supply was a dead button rather than the
  // degraded-but-audible one the contract describes. That is the NES-import case - there is no FF4 bank to
  // build - and it is also the case a caller that hands in no banks at all produces.
  //
  // A BORROWING COLUMN ALSO BORROWS THE OTHER COLUMN'S QUESTION, because a program number is only
  // meaningful against the bank that resolves it: an FF4 sample id handed to the FF7 bank sounds whatever
  // that number happens to map to there. So the input column, when it borrows the target bank, previews the
  // program the row is mapped TO - the only kind of number that bank can express - and the gated dump marks
  // the borrowing, so a reader is not told the FF4 bank answered when it did not.
  const std::shared_ptr<const akseq::play::AkaoBank>& ownBank = output ? targetBank_ : banks_.sourceBank;
  const bool borrowed = ownBank == nullptr;
  const std::shared_ptr<const akseq::play::AkaoBank>& bank =
      borrowed ? (output ? banks_.sourceBank : targetBank_) : ownBank;

  // WHICH PROGRAM. The output column previews what this row is ABOUT to become; a row left on the "no
  // suggestion" placeholder previews the converter's own default for that program, which is what will
  // actually play after the import - so the button never auditions something the mapping will not do.
  //
  // THE CHOICE IS READ THROUGH ONE IMPLEMENTATION (`chosenProgramFor`), the same one the accept buttons'
  // readback uses. It used to be a local lambda reading `currentData()` directly, which is how this path and
  // the readback could both be fooled by a widget whose data lived under the wrong role: the reported
  // "the play button for the output samples doesn't play what's listed in the dropdown".
  const std::optional<int> chosenProgram = chosenProgramFor(snesId);
  const bool hasChosenProgram = chosenProgram.has_value() && *chosenProgram >= 0;
  int program = snesId;
  // ...UNLESS THE CALLER SAID WHICH PROGRAM THIS ROW'S SOURCE VOICE IS. The NES mapper's rows are numbered for
  // the user, while its bank answers (voice, instrument) program numbers, so the row's own id is not a program
  // there — asking for it played voice 0's neighbourhood, which is the reported "only the 12.5% pulse".
  if (const auto wanted = inputPrograms_.find(snesId); wanted != inputPrograms_.end()) {
    program = wanted->second;
  }
  if (output) {
    if (hasChosenProgram) program = *chosenProgram;
  } else if (borrowed) {
    // THE INPUT COLUMN BORROWING THE TARGET BANK must NOT ask for its own sample id: an FF4 sample id is
    // not an FF7 program, so it would sound whatever that number happens to map to in the FF7 bank. The
    // row's chosen mapping IS the honest thing to audition there, and the row's SNES id is the last resort
    // when nothing has been chosen - the same fallback the output column uses.
    program = hasChosenProgram ? *chosenProgram : snesId;
  }
  // THE IMAGE GOES WITH THE BANK THAT ANSWERED, not with the column: the drum kits (0xEC) live in the
  // sequence overlay, so the FF7 image is only meaningful beside the FF7 bank, and an empty image is what
  // the FF4 bank's own import renders with.
  const std::vector<std::uint8_t>& image = (output || borrowed) ? banks_.image : kNoImage;

  // THE ROW'S TRANSPOSE APPLIES TO THE OUTPUT ONLY, which is the contract in the header: the source is not
  // retuned, so the input button keeps the pitch the input driver plays it at.
  int key = previewBaseKey_;
  // ...AND SO DO THE REVERB AND THE NOISE FLAG, for the same reason: the OUTPUT column is auditioning what the
  // IMPORT will sound like, and the import now carries both. The user: *"can you make the reverb apply to the
  // output preview sounds?"* and *"we also need to make the noise play when the preview plays if their noise
  // checkboxes are enabled"*. The input column stays dry and unflagged — the source is not processed, which is
  // the same rule the transpose follows.
  int previewReverb = -1;
  bool previewNoise = false;
  if (output) {
    const auto box = transpose_.find(snesId);
    if (box != transpose_.end() && box->second != nullptr) {
      key = std::max(0, std::min(127, key + box->second->value()));
    }
    lastOutputProgram_ = program;
    lastOutputKey_ = key;
    if (reverbBox_ != nullptr) previewReverb = reverbBox_->currentData().toInt();
    const auto noise = noiseBoxes_.find(snesId);
    previewNoise = noise != noiseBoxes_.end() && noise->second != nullptr && noise->second->isChecked();
  }

  // NOTHING TO RENDER. With no bank at all there is no articulation to name, and `playAuditionFromBank`
  // would return without starting anything - so the press is reported on the button instead of counted as
  // a preview that reached the engine.
  if (bank == nullptr) {
    button->setToolTip(QString::fromStdString(akseq::loc::tr("keyboard.nobank")));
    setPreviewButton(button, false);
    return;
  }

  playback_->playAuditionFromBank(bank, image, program, key, 100, previewReverb, previewNoise);
  ++previewCount_;
  previewPeak_ = playback_->auditionPeak();
  // WHICH BANK AND WHICH ARTICULATION ACTUALLY SOUNDED. A peak says a slot was not silent; it cannot say
  // WHICH bank or WHICH record produced it, and the two columns of this modal are two different banks. So
  // the resolved articulation is remembered here, from the same derivation the Player's own
  // `resolveProgram` uses (`AkaoBank::articulationForProgram`), and the gated dump prints it: a reader can
  // then see that the input column played the FF4 bank's record for the row's sample and the output column
  // the target bank's record for the mapped program, rather than having to trust a peak.
  lastPreviewBank_ = bank.get();
  lastPreviewBorrowed_ = borrowed;
  lastPreviewArticulation_ = static_cast<int>(bank->articulationForProgram(program));
  lastPreviewArticulationCount_ = static_cast<int>(bank->articulationCount());
  lastPreviewProgram_ = program;
  lastPreviewKey_ = key;
  lastPreviewName_ =
      QString::fromStdString(bank->nameForArticulation(static_cast<std::size_t>(lastPreviewArticulation_)));
  // AND SAY IT EVERY TIME A BUTTON IS PRESSED, under the same trace switch the track rows use, so the one
  // question this path keeps raising can be answered from a user's own click instead of a headless harness.
  //
  // THE QUESTION IT ANSWERS, and it has been asked three times now: WHICH BANK DID THE PRESS ACTUALLY USE.
  // The INPUT column is supposed to audition the SOURCE driver's samples, and the FF5 modal once passed no
  // source bank at all -- so the column borrowed the FF7 bank and auditioned the row's raw id in it, which is
  // why slot 33 sounded FF7's trombone and slot 36 its horn. The wiring is fixed and the data behind it is
  // verified against the cartridge (scratch/ff5/tempo/probe_bank_vs_song.py: all 15 of "Hurry! Hurry!"'s
  // slots are byte-identical to what the song loaded), so the remaining question is what a CLICK resolves,
  // and this prints that rather than leaving it to inference. `AKSEQ_MAP_PREVIEW_DEMO` was the harness for
  // it, but it only runs from `setPlayback` and never fired under the headless checks.
  if (qEnvironmentVariableIsSet("AKSEQ_NAMES_TRACE")) {
    std::fprintf(stderr,
                 "map preview: %s row %d -> bank=%s borrowed=%d program=%d articulation=%d of %d "
                 "name='%s' peak=%d\n",
                 output ? "output" : "input", snesId,
                 output ? "target" : "ff4(source=the import's own bank)", borrowed ? 1 : 0, program,
                 lastPreviewArticulation_, lastPreviewArticulationCount_,
                 lastPreviewName_.toStdString().c_str(), previewPeak_);
  }
  // THE BUTTON SAYS SO WHEN THE SLOT CAME OUT SILENT. `peak == 0` is the measured form of "this bank has no
  // sample for what this row asked it for" - the articulation index resolved, and the render produced no
  // audio - and a silent preview button is otherwise indistinguishable from a dead one. The sentence is an
  // EXISTING catalog key (`instrument.noassign`, already used for this exact state elsewhere) rather than a
  // new one, because the locale catalogs are not this task's to extend; on any other outcome the button
  // keeps the hint it was constructed with.
  if (previewPeak_ <= 0) {
    button->setToolTip(QString::fromStdString(akseq::loc::tr("instrument.noassign")));
  } else {
    button->setToolTip(QString::fromStdString(akseq::loc::tr(
        output ? "map.preview.output.hint" : "map.preview.hint")));
  }
  playingButton_ = button;
  setPreviewButton(button, true);
}

// THE GATED CHECK. Inert unless AKSEQ_MAP_PREVIEW_DEMO is set. It presses the first row's two buttons in
// turn and prints what came back, because "the button makes a sound" is otherwise an unfalsifiable claim:
//   pressed     - the press reached the engine (`previewCount_`, which is incremented only when it did)
//   peak        - the slot was not silent (`previewPeak_`)
//   bank        - WHICH bank answered, which a peak cannot say
//   arts/art    - WHICH record of that bank the previewed program resolves to
//   program/key - the two operands that chose it, so a reader can reproduce the render by hand
//
// WHICH DEFECT THIS CHECK EXISTS FOR, CORRECTED. It used to be run from the CONSTRUCTOR, before the shell
// calls `setPlayback`, so it drove `startPreview` with `playback_ == nullptr` and printed `pressed=1
// peak=0`. That was read as "the press reaches the engine and the slot is silent", which is a real defect
// elsewhere - but it was not what that output meant: NOTHING was rendering, and there was no engine to
// render through. The demo is deferred to the event loop now (see the constructor), so it drives the
// wiring a user's click drives. A deliberately broken build - a null `targetBank_`, or a program this
// bank cannot resolve to a slot with a sample - still prints `peak=0`, which is the difference the check
// is for.
void InstrumentMappingDialog::runPreviewDemo() {
  if (inputPlay_.empty() && combos_.empty()) {
    std::fprintf(stderr, "map preview: no rows\n");
    return;
  }
  const auto press = [&](int id, bool output) {
    const auto& table = output ? outputPlay_ : inputPlay_;
    const auto it = table.find(id);
    if (it == table.end() || it->second == nullptr) {
      std::fprintf(stderr, "map preview: %s button missing for row %d\n", output ? "output" : "input", id);
      return;
    }
    const int before = previewCount_;
    const int peakBefore = previewPeak_;
    startPreview(id, output, it->second);
    // WHICH BANK AND WHICH ARTICULATION THE SLOT ACTUALLY RENDERED, read back from what `startPreview`
    // resolved rather than recomputed here - a second derivation is a second chance to disagree with the
    // audio, which is the defect this project keeps finding. `bank` names the SOURCE the preview used
    // (input: the FF4 import bank, output: the target driver's), `art` is the record within it.
    // WHICH BANK REALLY ANSWERED. `ff4` and `target` name the bank the COLUMN asked for; when its own was
    // absent the preview borrows the other one (see `startPreview`), and saying `ff4` for a slot the target
    // bank rendered would be exactly the mislabelling this dump exists to prevent.
    const char* bankName = lastPreviewBorrowed_ ? (output ? "source(borrowed)" : "target(borrowed)")
                                                : (output ? (targetIsSource_ ? "target(=source)" : "target")
                                                          : "source");
    // THE ROW IS PRINTED BESIDE THE SOUND so the two can be checked against each other: an audition that
    // plays sample 7 while the row says "sample 4" is the cross-wire this project has been burned by, and
    // a bare peak cannot show it.
    const auto labelIt = rowLabels_.find(id);
    std::fprintf(stderr,
                 "map preview %-6s row %d %s: pressed=%d peak=%d (before: pressed=%d peak=%d) bank=%s"
                 " arts=%d program=%d key=%d art=%d name='%s'\n",
                 output ? "output" : "input", id,
                 labelIt != rowLabels_.end() ? labelIt->second.toUtf8().constData() : "?",
                 previewCount_ - before, previewPeak_, before, peakBefore,
                 lastPreviewBank_ != nullptr ? bankName : "NULL", lastPreviewArticulationCount_,
                 lastPreviewProgram_, lastPreviewKey_, lastPreviewArticulation_,
                 lastPreviewName_.toUtf8().constData());
  };

  // EVERY INPUT ROW, NOT JUST THE FIRST. The user: *"the preview player for the input sounds are only playing
  // the 12.5% pulse and nothing else"* — a defect a first-row-only demo CANNOT see, because the first row was
  // the one row that happened to be right. Walking the whole column and printing the articulation each button
  // rendered is what turns "it plays something" into "it plays THIS row's voice": before this change every line
  // below read `name='pulse12'`, whatever the row said.
  for (const auto& [rowId, button] : inputPlay_) {
    if (button == nullptr) continue;
    press(rowId, false);
    stopPreview();
  }
  // THE OUTPUT COLUMN, EVERY ROW, ON THE THREE READS THE USER'S REPORT EXPOSED. *"The play button for the
  // output samples doesn't play what's listed in the dropdown"* is precisely a disagreement between the TEXT a
  // user reads, the DATA KEY the widget carries and the PROGRAM the preview renders - so all three are read
  // independently here and compared, instead of the old single-row "it made a sound" press. A check that only
  // pressed the first row's button passed while that button played the row's SOURCE program.
  std::map<int, int> textPrograms;
  int outputRowsChecked = 0;
  int outputRowsFailed = 0;
  for (const auto& [rowId, button] : outputPlay_) {
    if (button == nullptr || combos_.count(rowId) == 0) continue;
    ++outputRowsChecked;
    const std::optional<int> dataProgram = chosenProgramFor(rowId);
    // THE TEXT PROMISES a program as its leading "<number>: " prefix; the placeholder carries none.
    int textProgram = -1;
    {
      const QString text = combos_[rowId]->currentText();
      const int colon = text.indexOf(QLatin1Char(':'));
      bool ok = false;
      if (colon > 0) textProgram = text.left(colon).trimmed().toInt(&ok);
      if (!ok) textProgram = -1;
    }
    textPrograms[rowId] = textProgram;
    const bool dataMatchesText = textProgram >= 0
                                     ? (dataProgram.has_value() && *dataProgram == textProgram)
                                     : (!dataProgram.has_value() || *dataProgram < 0);
    press(rowId, true);  // prints the per-row "map preview output ..." line
    const int renderedProgram = lastPreviewProgram_;
    stopPreview();
    const bool audioMatchesText = textProgram < 0 || renderedProgram == textProgram;
    if (dataMatchesText && audioMatchesText) continue;
    ++outputRowsFailed;
    std::fprintf(stderr,
                 "map preview check: FAIL output row %d %s: text says program %d, data key says %s, the button "
                 "rendered program %d\n",
                 rowId, rowLabels_.count(rowId) != 0 ? rowLabels_.at(rowId).toUtf8().constData() : "?",
                 textProgram,
                 dataProgram.has_value() ? std::to_string(*dataProgram).c_str() : "INVALID",
                 renderedProgram);
  }
  std::fprintf(stderr,
               "map preview check: output dropdown text vs data key vs rendered program on %d row(s): %d "
               "mismatch(es) -> %s\n",
               outputRowsChecked, outputRowsFailed, outputRowsFailed == 0 ? "PASS" : "FAIL");

  // ...AND THE READBACK, through the accept buttons' own pass. The mapping the import will consume must carry
  // the program the dropdown lists; the data-role defect stored every row's SOURCE id instead, which made the
  // whole modal a no-op even before the audition was considered.
  const std::map<int, int> readback = mappingForCheck();
  int readbackChecked = 0;
  int readbackFailed = 0;
  for (const auto& [rowId, textProgram] : textPrograms) {
    const int wanted = textProgram >= 0 ? textProgram : rowId;  // a placeholder keeps the driver default
    const auto it = readback.find(rowId);
    const int got = it != readback.end() ? it->second : -999;
    ++readbackChecked;
    if (got == wanted) continue;
    ++readbackFailed;
    std::fprintf(stderr,
                 "map preview check: FAIL readback row %d: the mapping stores program %d, the dropdown lists "
                 "%d\n",
                 rowId, got, wanted);
  }
  std::fprintf(stderr,
               "map preview check: accept-button readback carries the dropdown's choice on %d row(s): %d "
               "mismatch(es) -> %s\n",
               readbackChecked, readbackFailed, readbackFailed == 0 ? "PASS" : "FAIL");

  // The first output row, for the two flag A/Bs below.
  const int outputRow = !outputPlay_.empty() ? outputPlay_.begin()->first
                                             : (!combos_.empty() ? combos_.begin()->first : -1);

  // ===================== THE OUTPUT COLUMN'S TWO FLAGS, MEASURED =====================
  //
  // The user asked for both on the OUTPUT audition — *"can you make the reverb apply to the output preview
  // sounds?"* and *"we also need to make the noise play when the preview plays if their noise checkboxes are
  // enabled"* — and both are claims about AUDIO, so each is A/B'd here through the real buttons rather than
  // asserted: the same row, pressed twice, with the flag on and off, printing what each rendered.
  const auto pressPeak = [&](int id, bool output, int holdMillis = 0) {
    const auto& table = output ? outputPlay_ : inputPlay_;
    const auto it = table.find(id);
    if (it == table.end() || it->second == nullptr) return -1;
    stopPreview();
    const int before = previewPeak_;
    startPreview(id, output, it->second);
    // THE USER LISTENS BEFORE STOPPING, and this demo did not: it pressed and stopped microseconds later, which
    // is the one difference between its measurement and the report that a stop hard-kills the reverb. Holding
    // here lets the device advance the audition's cursor exactly as a real stop would find it, so a handover
    // that only works at cursor 0 is caught. Blocking the UI thread is acceptable in a gated check.
    if (holdMillis > 0) {
      std::this_thread::sleep_for(std::chrono::milliseconds(holdMillis));
      // ...AND LET THE CURSOR MOVE. A headless run has no device thread to advance it, so without this every stop
      // lands at frame 0 and the key-off is never tested where a real stop finds it. Inert unless the gated check
      // is on (that is `debugAdvanceAudition`'s own guard).
      if (playback_ != nullptr) playback_->debugAdvanceAudition(44100 * holdMillis / 1000);
    }
    stopPreview();
    return previewPeak_ == before && previewCount_ == 0 ? -2 : previewPeak_;
  };

  // THE NOISE FLAG: a noise row's output, its checkbox on and then off.
  int noiseRowForCheck = -1;
  for (const auto& [rowId, box] : noiseBoxes_) {
    if (box != nullptr) {
      noiseRowForCheck = rowId;
      break;
    }
  }
  if (noiseRowForCheck >= 0) {
    QCheckBox* box = noiseBoxes_[noiseRowForCheck];
    const bool wasChecked = box->isChecked();
    box->setChecked(true);
    const int withNoise = pressPeak(noiseRowForCheck, true);
    box->setChecked(false);
    const int withoutNoise = pressPeak(noiseRowForCheck, true);
    box->setChecked(wasChecked);  // leave the dialog as the user will see it
    std::fprintf(stderr,
                 "map preview flag check: noise row %d output peak with the box CHECKED=%d, UNCHECKED=%d -> %s\n",
                 noiseRowForCheck, withNoise, withoutNoise,
                 (withNoise != withoutNoise) ? "the checkbox changes the audio" : "NO EFFECT");
  }

  // THE REVERB: the first row's output, through preset 2 and then through None.
  if (reverbBox_ != nullptr) {
    const int wasIndex = reverbBox_->currentIndex();
    const int presetTwo = reverbBox_->findData(2);
    const int noneIndex = reverbBox_->findData(0);
    reverbBox_->setCurrentIndex(presetTwo >= 0 ? presetTwo : 0);
    // HELD FOR A SECOND, like a user listening before they stop: see `pressPeak`'s comment.
    const int withReverb = pressPeak(outputRow, true, 1000);
    const long long tailWithReverb = playback_ != nullptr ? playback_->auditionTailEnergy() : 0;
    const int ringOuts = playback_ != nullptr ? playback_->auditionRingOuts() : 0;
    reverbBox_->setCurrentIndex(noneIndex >= 0 ? noneIndex : 0);
    const int withoutReverb = pressPeak(outputRow, true);
    const long long tailDry = playback_ != nullptr ? playback_->auditionTailEnergy() : 0;
    reverbBox_->setCurrentIndex(wasIndex);
    std::fprintf(stderr,
                 "map preview flag check: output row %d peak with reverb(2)=%d, with none=%d -> %s; and after "
                 "the STOP the audio still to play is %lld through the reverb (ring-outs=%d) vs %lld dry -> %s\n",
                 outputRow, withReverb, withoutReverb,
                 (withReverb != withoutReverb) ? "the preset changes the audio" : "NO EFFECT", tailWithReverb,
                 ringOuts, tailDry,
                 (tailWithReverb > tailDry) ? "the reverb rings out on stop" : "THE TAIL DID NOT RING");
  }
}

void InstrumentMappingDialog::stopPreview() {
  if (playback_ != nullptr) playback_->stopAudition();
  if (playingButton_ != nullptr) setPreviewButton(playingButton_, false);
  playingButton_ = nullptr;
}

void InstrumentMappingDialog::setPreviewButton(QToolButton* button, bool playing) {
  // The painted class is local to this file, so the cast is where the type is complete - the header only
  // promises a QToolButton*.
  if (auto* square = dynamic_cast<SquarePlayButton*>(button); square != nullptr) {
    square->setPlaying(playing);
  } else if (button != nullptr) {
    button->setText(playing ? QStringLiteral("\u25a0") : QStringLiteral("\u25b6"));
  }
}

// THE TRANSPOSE THE USER SET FOR A ROW, read back from the widget rather than inferred from the result, so a
// caller - or a check - can ask what the dialog is ABOUT to return without accepting it.
int InstrumentMappingDialog::transposeFor(int snesId) const {
  const auto it = transpose_.find(snesId);
  if (it == transpose_.end() || it->second == nullptr) return 0;
  return it->second->value();
}

QString InstrumentMappingDialog::tooltipFor(int snesId) const {
  const auto it = combos_.find(snesId);
  if (it == combos_.end() || it->second == nullptr) return QString();
  return it->second->toolTip();
}

// THE PROGRAM THE USER SELECTED, read through the role the item model stores it under. ONE implementation for
// the accept buttons' readback (`collectResult`), the OUTPUT preview (`startPreview`) and the gated demo's
// three-way comparison, so the three cannot disagree about which program a row carries.
std::optional<int> InstrumentMappingDialog::chosenProgramFor(int snesId) const {
  const auto it = combos_.find(snesId);
  if (it == combos_.end() || it->second == nullptr) return std::nullopt;
  // DATA-KEYED, not row-keyed: the filter proxy reshuffles the visible rows, so an INDEX cannot name a
  // program. `currentData()` reads Qt::UserRole, so the item model MUST store the program under that same
  // role - it stored it under QStandardItem's default (Qt::UserRole + 1) between the filter rebuild and this
  // fix, which is the reported "the play button for the output samples doesn't play what's listed".
  const QVariant chosen = it->second->currentData();
  if (!chosen.isValid()) return std::nullopt;
  return chosen.toInt();  // -1 is the "no suggestion" placeholder
}

}  // namespace akseq::ui

// ---------------------------------------------------------------------------------------------
// RESTORED AFTER AN ACCIDENT: this file was reverted from git with `git checkout` while it held
// uncommitted work, which removed these three definitions (the header still declares them and
// shell.cpp still calls them, so the app would not link). They are reconstructed from the header's
// contract and from the call sites in shell.cpp; the ORIGINAL bodies should be re-applied by their
// author. The export path below is the one this file used (an image-less model is laid out first,
// then exportSong writes the container and runs the bank rewrite).
// ---------------------------------------------------------------------------------------------
#include <QDir>
#include <QFileDialog>
#include <akseq/codec/akao/akao_encode.h>
#include <QFileInfo>

namespace akseq::ui {


namespace {
QString& psfSavePathOverride() {
  static QString path;
  return path;
}
// THE SPC WRITER'S DRIVER-BASE PICKER, answered by a check run exactly like the save picker above it.
QString& spcDriverBaseOverride() {
  static QString path;
  return path;
}
// WHICH PICKERS WERE ANSWERED, IN THE ORDER THEY WERE ANSWERED. Appended where the override is CONSUMED,
// so it records the interactive route's real order - never an order a test asserts from outside it.
std::vector<std::string>& exportPickerOrder() {
  static std::vector<std::string> order;
  return order;
}
}  // namespace

void setSavePathOverrideForCheck(QString path) { psfSavePathOverride() = std::move(path); }

void setDriverBaseOverrideForCheck(QString path) { spcDriverBaseOverride() = std::move(path); }

std::vector<std::string> exportPickerOrderForCheck() { return exportPickerOrder(); }

void clearExportPickerOrderForCheck() { exportPickerOrder().clear(); }

QString choosePsfSavePath(QWidget* parent, const QString& sourcePath, const QString& suggestedName) {
  if (!psfSavePathOverride().isEmpty()) {
    exportPickerOrder().push_back("save");
    return psfSavePathOverride();
  }
  const QFileInfo info(sourcePath);
  const QString suggested = info.absolutePath() + QLatin1Char('/') + suggestedName;
  // AUDIT UI-09: use the same catalogued title/filter and the same instance dialog helper as every other
  // exporter. The literal `Export PSF` / `PSF files (...)` was the one dialog that stayed English in
  // Japanese and could not preselect a name. The reconstruction comment that justified the literal is now
  // obsolete: the catalog keys exist (io.title.exportPsf, io.filter.psf) and are already used by exportPsf.
  QString chosen;
  // The wildcard list carries the PSF2 extensions too: the ffx writer saves a complete
  // .minipsf2 through this same picker (docs/122 §122.2.8); the default suffix stays
  // "minipsf" because a suggested name that already ends in .minipsf2 is kept as typed.
  const QString filter = fileFilter(locText("io.filter.psf"),
                                    QStringLiteral("*.minipsf *.psf *.minipsf2 *.psf2"));
  if (!chooseSaveFile(parent, locText("io.title.exportPsf"), filter, QStringLiteral("minipsf"), suggested,
                      chosen)) {
    return {};
  }
  return chosen;
}

// THE SPC EXPORT'S OWN PICKER (docs/87). The FF4/FF5/FF6 writers return a complete `.spc` snapshot, not a
// PSF container, so the PSF picker would misname the file (and a `.psf` extension on snapshot bytes is a
// file every player would misread). Same instance-dialog helper and same check override as the PSF picker,
// so `--export-psf-dialog` drives this path too.
QString chooseSpcSavePath(QWidget* parent, const QString& suggestedName) {
  if (!psfSavePathOverride().isEmpty()) {
    exportPickerOrder().push_back("save");
    return psfSavePathOverride();
  }
  QString chosen;
  const QString filter = fileFilter(locText("io.filter.spc"), QStringLiteral("*.spc"));
  if (!chooseSaveFile(parent, locText("io.title.exportSpc"), filter, QStringLiteral("spc"), suggestedName,
                      chosen)) {
    return {};
  }
  return chosen;
}

// THE DRIVER BASE THE SPC WRITERS FOLLOW (docs/87 §1), asked for BEFORE the save picker.
//
// This is the dialog the user saw AFTER the save dialog - "it doesn't save a file it then reopens another
// file dialogue box and then tries to open a file" - and it is an OPEN picker, so the order matters: base
// first, then where to write. The title is the catalogue's `io.title.driverBase` (the same sentence the
// writer's own fallback used) and the filter is the SPC snapshot one, because a driver base IS a `.spc`.
QString chooseSpcDriverBasePath(QWidget* parent, const QString& startDir) {
  if (!spcDriverBaseOverride().isEmpty()) {
    exportPickerOrder().push_back("base");
    return spcDriverBaseOverride();
  }
  QString chosen;
  const QString filter = fileFilter(locText("io.filter.spc"), QStringLiteral("*.spc"));
  if (!chooseOpenFile(parent, locText("io.title.driverBase"), filter, chosen, startDir)) {
    return {};
  }
  return chosen;
}

bool exportPsfToPath(const QString& sourcePath, const akseq::codec::akao::Sequence& edited,
                     const std::vector<std::uint8_t>& flattened,
                     const std::vector<akseq::edit::Shift>& shifts, const QString& outPath,
                     QString* error,
                     const std::function<bool(std::vector<std::uint8_t>&, std::string*)>& rewriteImage,
                     const akseq::edit::ExportTagOverrides& tagOverrides) {
  const auto setError = [error](const std::string& why) {
    if (error != nullptr) *error = QString::fromStdString(why);
  };
  if (sourcePath.isEmpty()) {
    setError("No source song to build the PSF container from");
    return false;
  }
  const QFileInfo srcInfo(sourcePath);
  const QString absSourcePath =
      (srcInfo.isRelative() && srcInfo.exists()) ? srcInfo.absoluteFilePath() : sourcePath;

  // AN IMPORTED NES SONG IS A MODEL WITH NO BYTE IMAGE: give it one, or exportSong refuses it before it
  // writes a byte. Sequences that already carry an image are passed through untouched.
  akseq::codec::akao::Sequence laidOut;
  const akseq::codec::akao::Sequence* toExport = &edited;
  if (edited.length == 0) {
    laidOut = edited;
    akseq::codec::akao::layoutImageLessSequence(laidOut);
    toExport = &laidOut;
  }

  const akseq::base::Result<akseq::edit::ExportReport> report = akseq::edit::exportSong(
      akseq::ui::songPath(absSourcePath), *toExport,
      std::span<const std::uint8_t>(flattened), akseq::ui::songPath(outPath),
      std::span<const akseq::edit::Shift>(shifts), rewriteImage, tagOverrides);
  if (!report.ok()) {
    setError(report.error.detail.empty() ? std::string("PSF export failed") : report.error.detail);
    return false;
  }
  // THE LAYOUT'S NOTES ARE SHOWN, NOT SWALLOWED. Until now an image-less export could write a track
  // with no timing bytes at all (its model ticks were not expressible in AKAO's delta table) and still
  // report success - the notes lived in `Sequence::diagnostics` and nobody read them. That is how the
  // FF3 volume decay stayed broken while every test was green.
  //
  // A note beginning "WARNING: " is a REAL problem with the file just written (wrong timing, not
  // provenance), and it is raised through the same error channel the user already sees. The rest are
  // informational and stay on stderr so the log has them without interrupting an export that worked.
  std::string timingWarning;
  for (const std::string& note : report.value.layoutNotes) {
    if (note.rfind("WARNING: ", 0) == 0) {
      if (timingWarning.empty()) timingWarning = note;
      std::fprintf(stderr, "psf export: %s\n", note.c_str());
    } else {
      std::fprintf(stderr, "psf export: layout note: %s\n", note.c_str());
    }
  }
  std::fflush(stderr);
  if (!timingWarning.empty()) {
    setError(timingWarning);
  }
  return true;
}

}  // namespace akseq::ui

// ---------------------------------------------------------------------------------------------
// More of the same accident: these five bodies were in this file's reverted content. They are
// BASE-CLASS PASS-THROUGHS on purpose - restoring the build without inventing UI behaviour. The
// drag-to-move, centring and preview-stop niceties the originals carried have to be re-applied by
// their author; nothing else in the app depends on them linking.
// ---------------------------------------------------------------------------------------------
#include <QMouseEvent>
#include <QShowEvent>

namespace akseq::ui {


InstrumentMappingDialog::~InstrumentMappingDialog() {
  // THE ENGINE MUST NOT OUTLIVE THE MODAL. A dialog closed with a button still sounding would leave the
  // sample playing with nothing on screen to stop it - the same reason the shell stops audio on close.
  stopSongPreview();
  stopPreview();
}

// ONE PLACE THAT CANNOT BE SKIPPED. Accept, Cancel and Escape all arrive here, so a mapping the user
// REJECTED can never be left standing in `result_` for the shell to act on - that was the "Cancel still
// imports the song" report, and it is why this is an override rather than a guard at four call sites.
void InstrumentMappingDialog::done(int result) {
  // Accept, Cancel and Escape all arrive here, so this is the one place that can guarantee a preview does
  // not outlive the dialog by ANY route.
  stopPreview();
  if (result != QDialog::Accepted) {
    result_ = InstrumentMappingResult{};
  }
  QDialog::done(result);
}

// CENTRED OVER THE WINDOW, which is where a modal belongs. Shown without this it lands at the window
// manager's default offset - the corner of the screen, over the rail - which reads as a stray panel.
void InstrumentMappingDialog::showEvent(QShowEvent* event) {
  QDialog::showEvent(event);
  if (QWidget* owner = parentWidget(); owner != nullptr) {
    move(owner->window()->geometry().center() - rect().center());
  }
}
void InstrumentMappingDialog::mousePressEvent(QMouseEvent* event) {
  if (event->button() == Qt::LeftButton && event->position().y() < 36 &&
      windowHandle() != nullptr) {
    windowHandle()->startSystemMove();
    event->accept();
    return;
  }
  QDialog::mousePressEvent(event);
}
// A DRAG ON THE HEADER STRIP MOVES THE WINDOW. Bounded to the top 36px so a press that lands on a CARD
// cannot be swallowed by the window manager - the defect that made the three choices unclickable.
void OpenChoiceDialog::mousePressEvent(QMouseEvent* event) {
  if (event->button() == Qt::LeftButton && event->position().y() < 36 &&
      windowHandle() != nullptr) {
    windowHandle()->startSystemMove();
    event->accept();
    return;
  }
  QDialog::mousePressEvent(event);
}

// ---------------------------------------------------------------------------
// DriverStatusDialog — implementation
// ---------------------------------------------------------------------------

DriverStatusDialog::DriverStatusDialog(const Theme& theme, QWidget* parent)
    : QDialog(parent) {
  setWindowTitle(QString::fromStdString(akseq::loc::tr("open.driver_status.title")));
  setWindowFlags(Qt::Dialog | Qt::FramelessWindowHint);
  setModal(true);
  setFixedSize(620, 560);
  setStyleSheet(theme.dialogStyleSheet());

  auto* col = new QVBoxLayout(this);
  col->setContentsMargins(18, 16, 18, 18);
  col->setSpacing(12);

  auto* topRow = new QHBoxLayout();
  topRow->setContentsMargins(0, 0, 0, 0);

  auto* title = new QLabel(QString::fromStdString(akseq::loc::tr("open.driver_status.title")), this);
  title->setObjectName(QStringLiteral("dialogHeaderTitle"));
  topRow->addWidget(title);
  topRow->addStretch(1);

  auto* closeBtn = makeModalCloseButton(this);
  topRow->addWidget(closeBtn);
  col->addLayout(topRow);

  // The one sentence in this report-shaped modal that is chrome rather than report data: it names what
  // the cards below it are. The per-game status lines stay English on purpose (they are developer status
  // text, the same policy docs/21 §14 records for diagnostic report bodies).
  auto* note = new QLabel(locText("open.driver_status.heading"), this);
  note->setObjectName(QStringLiteral("dialogNote"));
  col->addWidget(note);

  auto* scrollArea = new QScrollArea(this);
  scrollArea->setFrameShape(QFrame::NoFrame);
  scrollArea->setWidgetResizable(true);
  scrollArea->setStyleSheet(QStringLiteral("QScrollArea { background: transparent; border: none; }"));

  auto* container = new QWidget();
  container->setStyleSheet(QStringLiteral("background: transparent;"));
  auto* containerLayout = new QVBoxLayout(container);
  containerLayout->setContentsMargins(0, 0, 6, 0);
  containerLayout->setSpacing(10);

  // THE DOCUMENT FIRST. `docs/driver-status.md` (or the copy beside the exe) is the editable source; the
  // compiled fallback is only for a build that has no document at all. See the helpers above the dialog.
  std::vector<DriverStatusGroup> groups = loadDriverStatusDoc();
  const bool fromDocument = !groups.empty();
  if (!fromDocument) groups = fallbackDriverStatusGroups();

  const bool japanese = akseq::loc::locale() == akseq::loc::Locale::Japanese;
  for (const auto& grp : groups) {
    auto* card = new QFrame(container);
    card->setObjectName(QStringLiteral("dialogCard"));
    auto* cardLayout = new QVBoxLayout(card);
    cardLayout->setContentsMargins(14, 12, 14, 12);
    cardLayout->setSpacing(8);

    auto* grpTitle = new QLabel(QString::fromStdString(grp.name), card);
    grpTitle->setStyleSheet(QStringLiteral("font-weight: bold; font-size: 13px; color: %1;")
                                .arg(theme.accent.name()));
    cardLayout->addWidget(grpTitle);

    for (const auto& item : grp.rows) {
      auto* itemCol = new QVBoxLayout();
      itemCol->setContentsMargins(0, 0, 0, 0);
      itemCol->setSpacing(2);

      const std::string& game = japanese && !item.gameJa.empty() ? item.gameJa : item.gameEn;
      const std::string& status = japanese && !item.statusJa.empty() ? item.statusJa : item.statusEn;

      auto* gameLabel = new QLabel(QString::fromStdString(game), card);
      QFont gf = gameLabel->font();
      gf.setBold(true);
      gf.setPixelSize(11);
      gameLabel->setFont(gf);
      gameLabel->setStyleSheet(QStringLiteral("color: %1;").arg(theme.textPrimary.name()));
      itemCol->addWidget(gameLabel);

      auto* statusLabel = new QLabel(QString::fromStdString(status), card);
      QFont sf = statusLabel->font();
      sf.setPixelSize(10);
      statusLabel->setFont(sf);
      statusLabel->setWordWrap(true);
      statusLabel->setStyleSheet(QStringLiteral("color: %1;").arg(theme.textDim.name()));
      itemCol->addWidget(statusLabel);

      cardLayout->addLayout(itemCol);
    }
    containerLayout->addWidget(card);
  }

  containerLayout->addStretch(1);
  scrollArea->setWidget(container);
  col->addWidget(scrollArea, 1);

  // WHERE THE LIST COMES FROM, so the owner can find the file instead of guessing that the text is compiled
  // in. Shown whether or not the document was found: in the fallback case it is still where the list belongs.
  auto* sourceHint = new QLabel(locText("open.driver_status.editable"), this);
  sourceHint->setObjectName(QStringLiteral("dialogNote"));
  sourceHint->setWordWrap(true);
  col->addWidget(sourceHint);
}

void DriverStatusDialog::mousePressEvent(QMouseEvent* event) {
  if (event->button() == Qt::LeftButton && event->position().y() < 36 &&
      windowHandle() != nullptr) {
    windowHandle()->startSystemMove();
    event->accept();
    return;
  }
  QDialog::mousePressEvent(event);
}

UnsavedChangesDialog::UnsavedChangesDialog(const Theme& theme, QWidget* parent)
    : QDialog(parent) {
  setWindowTitle(QString::fromStdString(akseq::loc::tr("songlist.unsaved.title")));
  setWindowFlags(Qt::Dialog | Qt::FramelessWindowHint);
  setMinimumWidth(380);
  setStyleSheet(theme.dialogStyleSheet());

  auto* col = new QVBoxLayout(this);
  col->setContentsMargins(18, 16, 18, 18);
  col->setSpacing(14);

  auto* topRow = new QHBoxLayout();
  topRow->setContentsMargins(0, 0, 0, 0);

  auto* title = new QLabel(QString::fromStdString(akseq::loc::tr("songlist.unsaved.title")), this);
  title->setObjectName(QStringLiteral("dialogHeaderTitle"));
  topRow->addWidget(title);
  topRow->addStretch(1);

  auto* closeBtn = makeModalCloseButton(this);
  closeBtn->setToolTip(QString::fromStdString(akseq::loc::tr("dialog.cancel")));
  topRow->addWidget(closeBtn);

  col->addLayout(topRow);

  auto* prompt = new QLabel(QString::fromStdString(akseq::loc::tr("songlist.unsaved.prompt")), this);
  prompt->setWordWrap(true);
  col->addWidget(prompt);

  auto* btnRow = new QHBoxLayout();
  btnRow->setContentsMargins(0, 8, 0, 0);
  btnRow->setSpacing(8);
  btnRow->addStretch(1);

  auto* cancelBtn = new QPushButton(QString::fromStdString(akseq::loc::tr("songlist.unsaved.cancel")), this);
  cancelBtn->setCursor(Qt::PointingHandCursor);
  connect(cancelBtn, &QPushButton::clicked, this, &QDialog::reject);
  btnRow->addWidget(cancelBtn);

  auto* continueBtn = new QPushButton(QString::fromStdString(akseq::loc::tr("songlist.unsaved.continue")), this);
  continueBtn->setObjectName(QStringLiteral("primaryButton"));
  continueBtn->setCursor(Qt::PointingHandCursor);
  connect(continueBtn, &QPushButton::clicked, this, &QDialog::accept);
  btnRow->addWidget(continueBtn);

  col->addLayout(btnRow);
}

void UnsavedChangesDialog::mousePressEvent(QMouseEvent* event) {
  if (event->button() == Qt::LeftButton && event->position().y() < 36 &&
      windowHandle() != nullptr) {
    windowHandle()->startSystemMove();
    event->accept();
    return;
  }
  QDialog::mousePressEvent(event);
}

}  // namespace akseq::ui

// ---------------------------------------------------------------------------------------------
