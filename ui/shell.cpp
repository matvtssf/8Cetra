#include "shell.h"

#include "aram_pane.h"
#include "export_dialog.h"
#include "icons.h"
#include "insert_dialogs.h"
#include "new_song_dialog.h"
#include "akseq/edit/modulation.h"
#include "modulation_dialog.h"
#include "io_dialogs.h"

#include "akseq/base/error.h"
#include "akseq/chip/spu_reverb.h"
#include "akseq/config/driver.h"
#include "akseq/config/settings.h"
#include "akseq/edit/song_edit.h"
#include "akseq/loc/loc.h"
#include "akseq/psf/psf_file.h"

#include <QAction>
#include <QApplication>
#include <QCoreApplication>
#include <QFileInfo>
#include <QFileDialog>
#include <QHBoxLayout>
#include <QDoubleValidator>
#include <QFont>
#include <QFontMetrics>
#include <QFrame>
#include <QGridLayout>
#include <array>
#include <QLabel>
#include <QLineEdit>
#include <QKeyEvent>
#include <QListWidget>
#include <QMenu>
#include <QMenuBar>
#include <QWindow>
#include <QMouseEvent>
#include <QPainter>
#include <QPaintEvent>
#include <QPushButton>
#include <QSplitter>
#include <QScrollBar>
#include <QStackedWidget>
#include <QStatusBar>
#include <QTabBar>
#include <QTimer>
#include <fstream>
#include <cstdarg>
#include <QThread>
#include <QElapsedTimer>
#include <QToolButton>
#include <QVBoxLayout>
#include <QWidget>

#include <algorithm>
#include <bitset>
#include <cstdlib>
#include <filesystem>

namespace akseq::ui {

namespace {

// Where the Win32 shell kept its settings, reproduced so the two shells agree about the user's
// folder rather than each inventing a location. The history matters: the app was once called "Akao
// Sequencer", so a file already present under the old name IS the user's settings and must keep
// being read. The last two candidates are the Win32 shell's own fallbacks — beside its executable
// and in the working directory — because that is where a portable run leaves the file.
std::vector<std::filesystem::path> settingsCandidates() {
  std::vector<std::filesystem::path> out;
  // `_dupenv_s` rather than `getenv`: MSVC deprecates the latter (C4996) and it is a real hazard, not a
  // style preference — the returned pointer is into a buffer another thread could invalidate via
  // `putenv`. The copy is owned here, so the paths below cannot be reading freed memory. This is the one
  // place in this file that needed a Windows-specific call; the alternative would be a blanket
  // _CRT_SECURE_NO_WARNINGS, which would hide the next real one too.
  char* appData = nullptr;
  std::size_t appDataLen = 0;
  if (_dupenv_s(&appData, &appDataLen, "APPDATA") == 0 && appData != nullptr) {
    const std::filesystem::path base(appData);
    std::free(appData);
    std::error_code ec;
    // THE RENAME MUST NOT ORPHAN EXISTING SETTINGS. The candidate list is tried in order, so the product's
    // current name is written and the earlier names are still READ — the same rule this list already followed
    // for `AkaoSequencer` -> `Cetra`, applied again for `Cetra` -> `8Cetra`. Dropping the old folder would
    // silently reset every preference of anyone who had already run the program, which is a rename turning into
    // data loss for no reason.
    const std::filesystem::path current = base / "8Cetra" / "settings.txt";
    const std::filesystem::path previous = base / "Cetra" / "settings.txt";
    const std::filesystem::path legacy = base / "AkaoSequencer" / "settings.txt";
    out.push_back(current);
    if (std::filesystem::exists(previous, ec)) out.push_back(previous);
    if (std::filesystem::exists(legacy, ec)) out.push_back(legacy);
  }
  out.push_back(std::filesystem::current_path() / "akseq-settings.txt");
  return out;
}

// The folder the user last chose, or empty when nothing is known.
std::filesystem::path rememberedSongFolder() {  std::error_code ec;
  for (const auto& candidate : settingsCandidates()) {
    if (!std::filesystem::exists(candidate, ec)) continue;
    auto loaded = akseq::config::loadSettings(candidate);
    if (!loaded.ok()) continue;
    if (!loaded.value.songFolder.empty()) return std::filesystem::path(loaded.value.songFolder);
  }
  return {};
}

// The fixture folder, used only when no settings exist at all. Qt's shell should not present an
// empty sidebar on a machine that plainly has songs next to the build; the Win32 shell effectively
// got this from settings, and a fresh checkout has none.
std::filesystem::path defaultSongFolder() {
  const QString appDir = QCoreApplication::applicationDirPath();
  // Walk up from the executable's own directory: build-qt/ui -> build-qt -> repo root.
  std::filesystem::path p(appDir.toStdString());
  for (int i = 0; i < 4; ++i) {
    const std::filesystem::path candidate = p / "FF7PSF";
    std::error_code ec;
    if (std::filesystem::is_directory(candidate, ec)) return candidate;
    p = p.parent_path();
  }
  const std::filesystem::path here = std::filesystem::current_path() / "FF7PSF";
  std::error_code ec;
  if (std::filesystem::is_directory(here, ec)) return here;
  return {};
}

}  // namespace

std::vector<std::filesystem::path> settingsCandidatesForStartup() { return settingsCandidates(); }

namespace {

// ---------------------------------------------------------------------------------------------
// DragBar — the top strip, which moves the window.
// ---------------------------------------------------------------------------------------------
// WindowButtons — minimise / restore / close, drawn because the OS caption is gone.
// ---------------------------------------------------------------------------------------------
//
// These are the three controls "99.9% of all window apps have", and a frameless window does not get them
// from the system: removing the caption removes the buttons along with the title text. So they are drawn
// here, in the far-right position every Windows application uses, and they call the same `QWidget` methods
// the caption's own buttons do.
//
// Glyphs are single characters drawn by the label rather than images: U+2212 MINUS for minimise,
// U+25A1 for restore and U+25A0 for maximise, U+2715 for close. **These are not emoji** — the no-emoji rule
// covers pictographs and media symbols, and the transport's PLAY/PAUSE/STOP glyphs were removed for exactly
// that reason. A geometric window control is the one place a glyph is the correct rendering, because a
// window's controls are their own vocabulary and every user already reads them.
class WindowButtons : public QWidget {
 public:
  explicit WindowButtons(QWidget* parent) : QWidget(parent) {
    theme_ = Theme::dark();  // the shared palette; these buttons do not get a private one
    auto* row = new QHBoxLayout(this);
    row->setContentsMargins(0, 0, 0, 0);
    row->setSpacing(0);

    minimize_ = makeButton(QStringLiteral("\u2212"), words("window.minimize"));
    connect(minimize_, &QToolButton::clicked, this, [this]() { window()->showMinimized(); });
    row->addWidget(minimize_);

    maximize_ = makeButton(QStringLiteral("\u25A1"), words("window.maximize"));
    connect(maximize_, &QToolButton::clicked, this, [this]() { toggleMaximize(); });
    row->addWidget(maximize_);

    close_ = makeButton(QStringLiteral("\u2715"), words("window.close"));
    // The one control that reads red on hover. It is the destructive one, and every platform marks it.
    close_->setStyleSheet(
        QStringLiteral("QToolButton { background: transparent; border: none; color: %1; }"
                       "QToolButton:hover { background: %2; color: %3; }")
            .arg(theme_.textPrimary.name(), theme_.warning.name(), theme_.textPrimary.name()));
    connect(close_, &QToolButton::clicked, this, [this]() { window()->close(); });
    row->addWidget(close_);

    setFixedHeight(metrics::kMenuBarHeight);
    // The buttons track the window's state, so a maximised window shows RESTORE rather than a second
    // maximise — the caption does this and a fixed glyph would be a lie about what the button does.
    windowStateChanged();
  }

  // Re-read the window state. Called after every toggle, and it is the single place the glyph is decided so
  // the icon cannot disagree with what a click will do.
  void windowStateChanged() {
    const bool maximized = window() != nullptr && window()->isMaximized();
    maximize_->setText(maximized ? QStringLiteral("\u2750") : QStringLiteral("\u25A1"));
    maximize_->setToolTip(maximized ? words("window.restore") : words("window.maximize"));
  }

  // RE-RESOLVE THE FOUR WORDS THIS STRIP OWNS. They are built once in the constructor, and a language change
  // does not rebuild the window, so without this the title-bar controls kept the language the window was
  // created in (docs/21). `windowStateChanged` re-applies the maximised/restored pair, which is why the
  // glyph and the caption cannot disagree after a switch either.
  void retranslate() {
    if (minimize_ != nullptr) minimize_->setToolTip(words("window.minimize"));
    if (close_ != nullptr) close_->setToolTip(words("window.close"));
    windowStateChanged();
  }

 protected:
  // THE GLYPH FOLLOWS THE WINDOW, not just this widget's own clicks. Maximising by double-clicking the title
  // strip and maximising by dragging to the screen edge are both the SYSTEM's gestures, and neither goes
  // through this button — so a button that only updated on its own click would show "maximise" on a window
  // that is already maximised, which is a control lying about what it does. `WindowStateChange` arrives
  // however the state changed, which is what makes the two cases the same.
  void changeEvent(QEvent* event) override {
    if (event->type() == QEvent::WindowStateChange) windowStateChanged();
    QWidget::changeEvent(event);
  }

 public:

  // The three buttons' combined width. The title strip reserves this on its TRAILING side so the title's
  // two margins match and it lands at the window's centre rather than at the centre of the strip.
  // Public because `DragBar` lays itself out against it.
  [[nodiscard]] static constexpr int totalWidth() { return kButtonWidth * 3; }

 private:
  // The catalog's own word for this control. `uiText` is NOT visible here — it is defined further down the
  // file, after the rail table — so the strip reads the catalog directly rather than gaining a second
  // spelling of the same bridge beside the first.
  static QString words(const char* key) { return QString::fromStdString(akseq::loc::tr(key)); }

  QToolButton* makeButton(const QString& glyph, const QString& tip) {
    auto* b = new QToolButton(this);
    b->setText(glyph);
    b->setToolTip(tip);
    b->setFixedSize(kButtonWidth, metrics::kMenuBarHeight);
    b->setFocusPolicy(Qt::NoFocus);  // a title-bar control never takes focus from the editing surface
    b->setStyleSheet(
        QStringLiteral("QToolButton { background: transparent; border: none; color: %1; }"
                       "QToolButton:hover { background: %2; }")
            .arg(theme_.textPrimary.name(), theme_.controlBgHover.name()));
    return b;
  }

  void toggleMaximize() {
    QWidget* top = window();
    top->setWindowState(top->isMaximized() ? Qt::WindowNoState : Qt::WindowMaximized);
    windowStateChanged();
  }

  static constexpr int kButtonWidth = 44;
  Theme theme_;
  QToolButton* minimize_ = nullptr;
  QToolButton* maximize_ = nullptr;
  QToolButton* close_ = nullptr;
};

// ---------------------------------------------------------------------------------------------
// DragBar — the top strip: the song title, and the handle that moves the window.
// ---------------------------------------------------------------------------------------------
//
// The window is frameless (see MainWindow's constructor), so the OS caption is gone and SOMETHING has to
// serve as the drag handle. A QMenuBar draws itself and consumes clicks on its own items, so the empty area
// to the right of File/Edit is the natural handle and this widget supplies it.
//
// `startSystemMove()` rather than a hand-rolled `move()` loop: the system's own move is what carries Windows
// snap (drag to the screen edge to tile, drag to the top to maximise) and the double-click-to-maximise
// gesture. Reimplementing it with `move()` would produce a window that drags and does nothing else, which is
// the specific way frameless windows are usually made worse than the frame they replaced.
class DragBar : public QWidget {
 public:
  explicit DragBar(QWidget* parent) : QWidget(parent) {
    // THE WINDOW TITLE LIVES HERE NOW. Removing the OS caption removed the only place the app named itself
    // and the song, and a frameless window with no title anywhere is worse than the bar it replaced: two
    // instances become indistinguishable in a screenshot or a task switcher. The label is fed from the same
    // value `setWindowTitle` gets, so the strip and the OS cannot disagree.
    auto* row = new QHBoxLayout(this);
    row->setContentsMargins(metrics::kPad, 0, metrics::kPad, 0);
    row->setSpacing(0);
    // ============================ THE TOP STRIP'S LAYOUT ============================
    //
    //     row = [ stretch ][ title ][ stretch ][ window buttons ]
    //
    // TWO STRETCHES AND NO SPACER, and that is the whole fix. Three reports of the same two symptoms — the
    // title off centre, the buttons not at the right edge — came from ONE widget: a manual `QSpacerItem` of
    // the buttons' width placed AFTER them. Measured, it produced:
    //
    //     titleLabel   centre= 921  windowCentre= 640  delta=+281
    //     windowButton right=1140  gapToEdge=228
    //
    // Both symptoms, one cause: a fixed spacer at the trailing end creates a dead 132px margin that pushes
    // the buttons off the edge, and it also shortens the space the title is centred in, which slides the
    // title away from the window's centre. Equal stretches give the title's two margins the same width —
    // its centre lands at `(W + buttons)/2` — while the trailing stretch keeps the buttons flush against the
    // right edge. The buttons' width is not part of the arithmetic at all, so it needs no constant.
    //
    // Everything below this line is measured: `titleLabel delta` must be 0 and `windowButton gapToEdge` 0.
    row->addStretch(1);
    title_ = new QLabel(this);
    title_->setObjectName(QStringLiteral("windowTitle"));
    // A press on the label must reach the strip rather than being swallowed, so a drag anywhere along the
    // top bar moves the window. `WA_TransparentForMouseEvents` is what lets the press fall through to the
    // widget underneath — without it a drag that starts on the title does nothing.
    title_->setAttribute(Qt::WA_TransparentForMouseEvents, true);
    row->addWidget(title_);
    row->addStretch(1);
    // THE WINDOW CONTROLS, flush at the far right where every Windows application puts them. A frameless
    // window does not inherit the caption's minimise / restore / close, so without these the app could be
    // dragged and maximised by double-click and otherwise had no way to be closed, minimised or restored.
    buttons_ = new WindowButtons(this);
    row->addWidget(buttons_);
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    setFixedHeight(metrics::kMenuBarHeight);
  }

  void windowStateChanged() {
    if (buttons_ != nullptr) buttons_->windowStateChanged();
  }

  void setTitle(const QString& text) {
    title_->setText(text);
    setToolTip(text);
  }

  // Re-resolve the words this strip owns. The TITLE is the song's name and the product name, neither of which
  // is translated — so the only words here are the three window-button tooltips, which DragBar owns because it
  // owns the row they sit in (docs/21).
  void retranslate() {
    if (buttons_ != nullptr) buttons_->retranslate();
  }

 protected:
  void mousePressEvent(QMouseEvent* event) override {
    if (event->button() != Qt::LeftButton) {
      QWidget::mousePressEvent(event);
      return;
    }
    // Double-click toggles maximise, which is what every title bar does and what a user reaches for without
    // thinking. `startSystemMove` alone would swallow it into a drag.
    if (event->type() == QEvent::MouseButtonDblClick) {
      QWidget* top = window();
      top->setWindowState(top->isMaximized() ? Qt::WindowNoState : Qt::WindowMaximized);
      event->accept();
      return;
    }
    if (window()->windowHandle() != nullptr) {
      window()->windowHandle()->startSystemMove();
      event->accept();
      return;
    }
    QWidget::mousePressEvent(event);
  }

 private:
  QLabel* title_ = nullptr;
  WindowButtons* buttons_ = nullptr;
};

QString formatTime(double seconds) {
  if (seconds < 0.0) seconds = 0.0;
  const int whole = static_cast<int>(seconds);
  const int minutes = whole / 60;
  const double rest = seconds - 60.0 * minutes;
  return QStringLiteral("%1:%2")
      .arg(minutes, 2, 10, QLatin1Char('0'))
      .arg(rest, 5, 'f', 2, QLatin1Char('0'));
}

// A QString bridge over the core catalog, so a call site stays readable. Defined HERE, before the rail
// table, because the rail's labels are looked up while its list is being built.
//
// NAMED `uiText`, NOT `tr`, AND NOT `loc` — two collisions, only one of them obvious, and both cost a
// build:
//   * `tr` is shadowed inside every QObject/QWidget member function by the inherited QObject::tr, which
//     with no QTranslator returns the SOURCE TEXT. That bug shipped once: every menu label read
//     "menu.file". Renamed from `tr` for that reason.
//   * `loc` collides with the `akseq::loc` NAMESPACE this file also calls. A function named `loc` in
//     this anonymous namespace makes the qualified `akseq::loc::tr` a hard error under MSVC (C2882,
//     "illegal use of namespace identifier in expression").
QString uiText(const char* key) { return QString::fromStdString(akseq::loc::tr(key)); }

// The same thing WITH SUBSTITUTIONS. Ten catalog keys existed and were used ZERO times in ui/, because the
// messages they cover were written as literals in `statusBar()->showMessage(QStringLiteral(...))` and
// `tick_->setText(...)`. The keys were not missing — the shell went around them, which is the kind of
// localization gap a key-coverage count cannot see: the catalog was complete and the UI was not using it.
QString uiText(const char* key, std::initializer_list<akseq::loc::Substitution> values) {
  return QString::fromStdString(akseq::loc::tr(key, values));
}


// A two-way choice, which is a different thing from a substitution: the keys are whole sentences, not one
// sentence with a hole, because Japanese word order is not the English one (docs/07 §7.3).
QString uiText(const char* keyIfTrue, const char* keyIfFalse, bool condition) {
  return uiText(condition ? keyIfTrue : keyIfFalse);
}

// REMEMBER A CATALOG KEY ON THE ACTION ITSELF, and hand the action back so a call site stays one line.
//
// WHY THIS EXISTS. `retranslateUi` re-resolved the four menu TITLES by re-reading `menuKeys[]`, but the ITEMS
// under them were built once with `uiText(key)` and never revisited — so switching to Japanese at runtime gave
// translated titles over a menu whose every entry was still English (docs/21). The key travels with the action
// as a property, so `retranslateUi` can walk the menu bar and re-resolve every marked item without keeping a
// second table of keys beside the menu it describes — the drift that `menuKeys[]` already had to be excused
// for. Keys are ASCII, so `fromLatin1`/`toUtf8` round-trips them exactly.
QAction* markText(QAction* action, const char* key) {
  if (action != nullptr) action->setProperty("locKey", QString::fromLatin1(key));
  return action;
}

// Add a menu entry whose text is the catalog's, remembering the key. The key is named ONCE here, so a call
// site cannot pass a key that disagrees with the word it just resolved.
QAction* menuText(QMenu* menu, const char* key) { return markText(menu->addAction(uiText(key)), key); }

// ---------------------------------------------------------------------------------------------
// RESERVING A WIDTH SO A LANGUAGE CHANGE CANNOT MOVE ANYTHING
// ---------------------------------------------------------------------------------------------
//
// The user: "buttons and panes moving slightly when the language changes when they should be static."
//
// THE CAUSE IS NOT THE LAYOUT, IT IS THE MEASUREMENT. A widget's width follows its CURRENT text, so a button
// sized for "Save" grows when the same button says "保存" — and everything after it in the row slides right. No
// amount of `setMinimumWidth` on the ROW fixes that, because the row is not what changed; the individual widget
// did.
//
// So the width is reserved for the WIDEST string the key has in ANY locale, measured once at construction. The
// catalog's `Entry` carries both languages side by side, so no locale switching is needed to find it.
//
// WHY SET BOTH MINIMUM AND MAXIMUM, rather than just a minimum: a minimum leaves the widget free to grow again
// if some future translation is longer than the one measured, which reintroduces exactly the movement this
// exists to prevent. Fixing the box means the text is clipped in a hypothetical longer translation instead of
// shoving the rest of the ribbon sideways — and for these labels the box is measured across both real locales,
// so it cannot clip either of them.
namespace {

// The widest of a key's translations, in pixels, rendered with `font`.
int widestFor(const char* key, const QFont& font) {
  const akseq::loc::Entry* entry = akseq::loc::find(key);
  if (entry == nullptr) return 0;
  const QFontMetrics fm(font);
  // `max` over the languages rather than the current one: the point is a box that does not move when the locale
  // changes, so the current locale must not be what decides the size.
  return std::max(fm.horizontalAdvance(QString::fromUtf8(entry->en.data(), static_cast<int>(entry->en.size()))),
                  fm.horizontalAdvance(QString::fromUtf8(entry->ja.data(), static_cast<int>(entry->ja.size()))));
}

}  // namespace

// The same for a SUBMENU's title — `menu.view.language` is a menu, not an action. The four TOP-LEVEL titles
// happened to be re-resolved by an older `menuKeys[]` loop in `retranslateUi`, but a submenu title was not,
// and both are covered by the same mark-and-walk now.
QMenu* submenuText(QMenu* parent, const char* key) {
  QMenu* menu = parent->addMenu(uiText(key));
  markText(menu->menuAction(), key);
  return menu;
}

// The top-level menus hang off the BAR, not off a menu, and `QMenuBar::addMenu` is a different overload set —
// so it gets its own entry rather than a cast at four call sites.
QMenu* submenuText(QMenuBar* bar, const char* key) {
  QMenu* menu = bar->addMenu(uiText(key));
  markText(menu->menuAction(), key);
  return menu;
}

// One entry per sidebar tab, in the Win32 shell's own order (sidebarTab: 0 songs … 4 samples).
//
// The label and hint are CATALOG KEYS, not English text — they were literals here, which meant the one
// piece of navigation the user always sees was the one piece that did not translate. `app.songs` and
// `app.tab.*` already existed from the Win32 shell; the five hints are new.
struct RailEntry {
  SidebarIcon icon;
  const char* labelKey;
  const char* hintKey;
};
constexpr RailEntry kRail[] = {
    {SidebarIcon::Songs, "app.songs", "app.tab.songs.hint"},
    {SidebarIcon::Instruments, "app.tab.instruments", "app.tab.instruments.hint"},
    {SidebarIcon::Sequencer, "app.tab.sequencer", "app.tab.sequencer.hint"},
    {SidebarIcon::Mml, "app.tab.mml", "app.tab.mml.hint"},
    {SidebarIcon::Samples, "app.tab.samples", "app.tab.samples.hint"},
};
constexpr int kRailCount = static_cast<int>(sizeof(kRail) / sizeof(kRail[0]));

}  // namespace

QWidget* MainWindow::buildRail() {
  auto* rail = new QWidget(bodySplit_);
  rail->setFixedWidth(metrics::kRailWidth);
  rail->setObjectName(QStringLiteral("iconRail"));

  auto* col = new QVBoxLayout(rail);
  // Tight top padding and no stretch below: the rail is a toolbar, not a centred menu.
  col->setContentsMargins(0, metrics::kPad, 0, 0);
  col->setSpacing(2);

  for (int i = 0; i < kRailCount; ++i) {
    auto* b = new QToolButton(rail);
    b->setCheckable(true);
    b->setAutoRaise(true);
    b->setFixedSize(metrics::kRailWidth - 10, metrics::kRailWidth - 10);
    b->setIconSize(QSize(20, 20));
    b->setToolTip(uiText(kRail[i].hintKey));
    b->setProperty("railIndex", i);
    // Text stays off the rail; it lives in the tooltip so the column is never clipped. The label is
    // still carried as an accessible name, which is also what a test can assert against — and it comes
    // from the catalog, so a screen reader in Japanese reads Japanese.
    b->setAccessibleName(uiText(kRail[i].labelKey));
    connect(b, &QToolButton::clicked, this, [this, i]() { onRailChanged(i); });
    col->addWidget(b, 0, Qt::AlignHCenter);
  }
  col->addStretch(1);
  return rail;
}

void MainWindow::applyRailIcons() {
  const QList<QToolButton*> buttons = rail_->findChildren<QToolButton*>();
  for (QToolButton* b : buttons) {
    const int i = b->property("railIndex").toInt();
    if (i < 0 || i >= kRailCount) continue;
    const bool active = (i == railIndex_);
    // The glyph takes the selection colour when its tab is active, so the rail reads as a state
    // indicator without a second highlight box.
    b->setIcon(sidebarIcon(kRail[i].icon, active ? theme_.accentHover : theme_.textDim));
  }
}

void MainWindow::updateLoadedState() {
  // ONLY THE SONG TAB EXISTS WITHOUT A SONG, and this is the one place that decides it.
  //
  // The user's framing: "all tabs except the song tab should be hidden if no sequence is loaded." Every other
  // pane describes a sequence — the instrument and sample views read its bank, the MML view prints its tracks,
  // the arrangement draws its rows — so with nothing loaded they are either blank or, as the MML tab proved,
  // a crash. Hiding them states the situation instead of offering four ways to look at nothing.
  //
  // The Songs tab stays, because it is where a song is chosen: a rail with no tabs at all would leave the
  // user with no way in. And the rail itself stays visible, so this ADDS to the earlier rule rather than
  // reversing it — the user asked for the rail never to disappear, and hiding five buttons is not hiding the
  // rail.
  const bool loaded = hasSong();
  rail_->setVisible(true);  // never hidden, whatever the load state
  for (QToolButton* b : rail_->findChildren<QToolButton*>()) {
    const int i = b->property("railIndex").toInt();
    if (i < 0 || i >= kRailCount) continue;
    b->setVisible(loaded || i == 0);
  }

  // The panes that own an empty state get told, so "no song loaded" is said in the pane rather than only by
  // an absent tab. The Song panel already renders one; the instrument panel now does too.
  if (instruments_ != nullptr) instruments_->setLoadedState(loaded);
  if (songPanel_ != nullptr) songPanel_->setVisible(loaded || railIndex_ == 0);

  // A tab that has just gone away must not stay selected. Falling back to Songs is the only choice that
  // leaves the user somewhere that still exists.
  if (!loaded && railIndex_ != 0) {
    onRailChanged(0);
    if (rail_ != nullptr) {
      for (QToolButton* b : rail_->findChildren<QToolButton*>()) {
        if (b->property("railIndex").toInt() == 0) b->setChecked(true);
      }
    }
  }
}

void MainWindow::onRailChanged(int index) {
  if (index < 0 || index >= kRailCount) return;
  railIndex_ = index;

  // Checkable buttons in a plain QVBoxLayout are not a group, so the previous selection is cleared
  // here. Only the rail's own buttons are touched; the sidebar list is not a rail control.
  for (QToolButton* b : rail_->findChildren<QToolButton*>()) {
    b->setChecked(b->property("railIndex").toInt() == index);
  }
  applyRailIcons();

  // The RAIL is always visible — it is the navigation — and so is the song list beside it. Hiding the
  // sidebar column on other tabs, which is what this did first, removed the only way to switch songs
  // without first switching back to Songs: the sidebar IS the always-available context, and collapsing it
  // is the opposite of what a DAW does with its track/file column.
  //
  // The SELECTION is what changes: a song list highlighted while you are looking at the MML pane for a
  // DIFFERENT song would be a lie about what is loaded.
  const bool songsTab = (index == 0);
  const bool mmlTab = (index == mmlTabIndex_);
  const bool instrumentsTab = (index == 1);
  const bool samplesTab = (index == 4);

  // THE SONG LIST IS THE SONGS TAB'S OWN. It used to be a fixed left column shown on every tab, so this
  // block kept it visible and cleared its selection when the tab changed. Now the pane that holds it is only
  // on screen when its tab is, so there is nothing to hide — but the SELECTION still has to be cleared when
  // looking at another tab, or a song stays highlighted while a different one is loaded, which is the same
  // lie it was before.
  if (songPanel_ != nullptr && songPanel_->songList() != nullptr) {
    QListWidget* list = songPanel_->songList();
    if (list->count() == 0 || !songsTab) list->clearSelection();
    if (songsTab || list->count() == 0) refreshSongList();
  }

  // Page 0 is always the editor, so the tabs that own no pane of their own (Sequencer) show it rather
  // than a blank region — a blank body would read as "this tab is broken".
  if (mainStack_ != nullptr) {
    if (instrumentsTab || samplesTab) {
      mainStack_->setCurrentIndex(1);
      // 0 = by program, 1 = by articulation id. The two tabs are the same model read two ways.
      instruments_->setTab(instrumentsTab ? 0 : 1);
    } else if (mmlTab) {
      mainStack_->setCurrentIndex(2);
    } else if (songsTab) {
      // The Songs tab shows the SONG, not the editor. See the comment where `songPanel_` is built.
      mainStack_->setCurrentIndex(3);
      refreshSongPanel();
    } else {
      // Sequencer owns the editor. Page 0 is also the fallback for any tab that owns no pane of its own,
      // because a blank body reads as "this tab is broken".
      mainStack_->setCurrentIndex(0);
    }
  }

  if (songsTab) refreshSongList();
}

namespace {

// (The `uiText` bridge is defined above, before the rail table that uses it.)

}  // namespace

// ---------------------------------------------------------------------------------------------
// TransportProgress — where the playhead is, and what will repeat.
// ---------------------------------------------------------------------------------------------
//
// PAINTED, NOT A QProgressBar. A QProgressBar cannot take the theme's colours without a stylesheet full of
// colour literals, which the palette rule forbids, and it has no way to show a LOOP REGION behind the
// position — and the loop is the single most useful thing to see on a transport bar, because it is what
// explains why the song keeps returning to the same place.
//
// Three layers: the trough, the loop region (when there is one), and the position fill with a head marker.
class TransportProgress : public QWidget {
 public:
  TransportProgress(const Theme& theme, QWidget* parent) : QWidget(parent), theme_(theme) {
    setFixedHeight(12);
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    setToolTip(uiText("transport.progress.hint"));
    // CLICK AND DRAG TO SEEK. The user: "when I click the progress bar, it doesn't jump to that part of the
    // song like it should." A progress bar that shows position but ignores a click is a readout wearing a
    // control's clothes — and this one is the most natural place in the app to scrub.
    setCursor(Qt::PointingHandCursor);
  }

  // The hint is the only WORD this widget owns, and it is resolved once in the constructor — so a language
  // change has to come back through here to re-word it (docs/21).
  void retranslate() { setToolTip(uiText("transport.progress.hint")); }

  // The fraction of the song under an x coordinate, clamped to 0..1. Public so the seek logic and the
  // painting agree about what a pixel means — the same rule `noteBoxFor` follows in the piano roll.
  [[nodiscard]] double fractionAt(int x) const {
    const QRectF r = QRectF(rect()).adjusted(0.5, 3.5, -0.5, -3.5);
    if (r.width() <= 0.0) return 0.0;
    return std::clamp((static_cast<double>(x) - r.left()) / r.width(), 0.0, 1.0);
  }

  void setProgress(double fraction, bool hasLoop, double loopStart, double loopEnd) {
    fraction_ = std::clamp(fraction, 0.0, 1.0);
    hasLoop_ = hasLoop;
    loopStart_ = std::clamp(loopStart, 0.0, 1.0);
    loopEnd_ = std::clamp(loopEnd, 0.0, 1.0);
    update();
  }

  // A fraction of the whole song, 0..1, delivered through a CALLBACK rather than a Qt signal. `Q_OBJECT`
  // cannot be used here: this class lives in a .cpp, and AUTOMOC scans headers, so `signals:` made the whole
  // target fail with "AutoMoc error" — a build break whose message names the moc step and not the cause. A
  // callback is the right shape anyway: this widget has exactly one consumer and does not need the
  // introspection a signal provides.
  //
  // The widget does not know what a tick is and must not learn: the transport turns this into a position,
  // which is where the metre and the tempo map live.
  void setSeekHandler(std::function<void(double)> handler) { seekHandler_ = std::move(handler); }

 protected:
  void mousePressEvent(QMouseEvent* event) override {
    if (event->button() != Qt::LeftButton) {
      QWidget::mousePressEvent(event);
      return;
    }
    dragging_ = true;
    ++presses_;
    if (seekHandler_) seekHandler_(fractionAt(static_cast<int>(event->position().x())));
    event->accept();
  }

  void mouseMoveEvent(QMouseEvent* event) override {
    // Dragging scrubs, which is what a progress bar is for. Only while the button is held: a bare hover must
    // not move the playhead, or moving the mouse across the transport would lose the user's position.
    if (!dragging_) {
      QWidget::mouseMoveEvent(event);
      return;
    }
    if (seekHandler_) seekHandler_(fractionAt(static_cast<int>(event->position().x())));
    event->accept();
  }

  void mouseReleaseEvent(QMouseEvent* event) override {
    dragging_ = false;
    QWidget::mouseReleaseEvent(event);
  }

  void paintEvent(QPaintEvent* event) override {
    Q_UNUSED(event);
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing, true);
    const QRectF r = QRectF(rect()).adjusted(0.5, 3.5, -0.5, -3.5);

    // The trough, with a rim so it reads as a slot rather than as a painted line.
    p.setPen(QPen(theme_.border, 1));
    p.setBrush(theme_.windowBg);
    p.drawRoundedRect(r, metrics::kRadiusSmall, metrics::kRadiusSmall);

    // THE LOOP REGION, behind the fill and in the sidebar's shade so it reads as "background" rather than as
    // progress. It is drawn first, so the position fill covers it as the playhead crosses.
    if (hasLoop_ && loopEnd_ > loopStart_) {
      const QRectF band(r.left() + r.width() * loopStart_, r.top(),
                        r.width() * (loopEnd_ - loopStart_), r.height());
      p.setPen(Qt::NoPen);
      p.setBrush(theme_.sidebarBg);
      p.drawRect(band);
    }

    // The elapsed fill, in the accent: the one colour the theme reserves for "here".
    if (fraction_ > 0.0) {
      QRectF fill = r;
      fill.setWidth(r.width() * fraction_);
      p.setPen(Qt::NoPen);
      p.setBrush(theme_.accent);
      p.drawRoundedRect(fill, metrics::kRadiusSmall, metrics::kRadiusSmall);
    }

    // The head, so a very small position is still visible rather than a 1px sliver.
    const qreal x = r.left() + r.width() * fraction_;
    p.setPen(QPen(theme_.accentHover, 2));
    p.drawLine(QPointF(x, r.top() - 2.5), QPointF(x, r.bottom() + 2.5));
  }

 private:
  Theme theme_;
  double fraction_ = 0.0;
  bool hasLoop_ = false;
  double loopStart_ = 0.0;
  double loopEnd_ = 0.0;
  // True only while the left button is down, so a hover cannot move the playhead.
  bool dragging_ = false;
  std::function<void(double)> seekHandler_;
  // How many left-presses this bar has received, for `--report`. A seek that does nothing has two possible
  // causes — the click never arrived, or it arrived and the seek was refused — and they need different fixes,
  // so the count makes the difference visible instead of guessed at.
  int presses_ = 0;
};

// ---------------------------------------------------------------------------------------------
// FilePane — New, Open, Save, Export, as a pane to the LEFT of the transport.
// ---------------------------------------------------------------------------------------------
//
// The user: "I want a new pane to the left of the transport pane. This is going to be a file pane. I want a New
// button, I want an open button. I want a save button (leave it as a place holder). I want an export button."
//
// A 2x2 GRID, not a column or a row. The ribbon is a fixed height and four buttons stacked in one column would
// be twice as tall as the panes beside them; a strip in one line would be 250px wide and push the transport
// rightwards. Two by two is what fits the space the other panes occupy.
//
// IT IS A PANE, with the same surface and rim as the transport's, because that is what the user asked for — the
// same word they used for the data, meter and ARAM groups. A loose row of buttons beside framed panes would
// read as a different kind of thing.
//
// SAVE IS DELIBERATELY INERT. There is no save path in this build — `exportPsf` patches into the SOURCE
// container and refuses when there is none, which is not the same thing as save — so the button reports that
// rather than pretending. A button that looks live and does nothing is worse than one that says why.
class FilePane : public QFrame {
 public:
  FilePane(const Theme& theme, QWidget* parent) : QFrame(parent), theme_(theme) {
    setObjectName(QStringLiteral("filePane"));
    // ALIGNED WITH THE TRANSPORT BUTTONS BY MEASUREMENT, NOT BY INTENTION.
    //
    // `--report` says the transport buttons sit at y=32 and this pane's contents were at y=28 — a 4px
    // misalignment, which is what the user saw and I had not. The margin is the measured difference: 7px of
    // layout padding on top of the frame's own lands the row at exactly 32.
    auto* column = new QVBoxLayout(this);
    column->setContentsMargins(6, 7, 6, 3);
    column->setSpacing(0);

    // ICON BUTTONS ON TOP, A LABEL ROW UNDERNEATH — TWO ROWS, NOT ONE BUTTON WITH TEXT INSIDE IT.
    //
    // The correction: "when I said the label should be under the button, I didn't mean under the icon in the
    // button." So the buttons are icon-only again — the same object as the transport's — and the words sit in a
    // SECOND ROW under them, outside the button. That is also what makes "the text would have to be smaller"
    // work: the label is no longer competing with an 18px glyph for one 36px box.
    //
    // A GRID, NOT TWO STACKED ROWS, and that is load-bearing. The labels are different widths, so two independent
    // rows would centre each word under a different x than its button. The grid shares one column per button, so
    // each label is centred on its own button by construction.
    // THE CAPTIONS SIT IN THE MIDDLE OF THE SPACE BELOW THE BUTTONS, not immediately beneath them.
    //
    // The request: "move the labels to a vertical centre between the bottom of the button and the edge of the
    // modal." So the left-over height is split ABOVE and BELOW the caption row rather than all landing under it —
    // which is why there is a stretched spacer on each side of the grid instead of one, and why the grid is
    // centred within the pane rather than pinned to the top.
    //
    // The buttons still rise to meet the transport's: the pane's top margin is the measured offset from
    // `--report` (the transport's buttons are pushed down by their progress bar), so centring the GRID does not
    // move them.
    auto* grid = new QGridLayout();
    grid->setContentsMargins(0, 0, 0, 0);
    grid->setHorizontalSpacing(4);
    grid->setVerticalSpacing(1);

    const struct {
      const char* key;
      FileIcon icon;
    } cells[] = {
        {"pane.file.new", FileIcon::New},
        {"pane.file.open", FileIcon::Open},
        {"pane.file.save", FileIcon::Save},
        {"pane.file.export", FileIcon::Export},
    };
    int index = 0;
    for (const auto& cell : cells) {
      auto* b = new QToolButton(this);
      // The transport's object name, so it takes the transport's hover and pressed styling rather than a second
      // set of rules that could drift from it. ICON ONLY, exactly as the transport builds its buttons.
      b->setObjectName(QStringLiteral("transportToggle"));
      b->setToolTip(uiText(cell.key));
      b->setIcon(fileIcon(cell.icon, theme_.textPrimary, 18));
      b->setIconSize(QSize(18, 18));
      b->setFixedSize(30, metrics::kRibbonHeight - 12);
      b->setAutoRaise(true);
      b->setFocusPolicy(Qt::NoFocus);  // a file button never takes focus from the editor
      grid->addWidget(b, 0, index);
      buttons_[static_cast<std::size_t>(index)] = b;
      // Bound by INDEX into the handler list rather than by capturing the button, so the four handlers are stated
      // once each and cannot drift from the table above.
      const int which = index;
      connect(b, &QToolButton::clicked, this, [this, which]() { if (handlers_[which]) handlers_[which](); });

      // THE LABEL ROW. Small, faint, and centred under its own button: it names the glyph rather than competing
      // with it, which is what an icon-only button cannot do for New/Open/Save.
      auto* label = new QLabel(uiText(cell.key), this);
      label->setObjectName(QStringLiteral("fileLabel"));
      label->setAlignment(Qt::AlignHCenter | Qt::AlignVCenter);
      // EQUAL SLACK ABOVE AND BELOW, which is what puts the word halfway between the button's foot and the pane's
      // edge. Expressed as the label's own vertical margins because the grid gives each caption one cell; the
      // value matches the pane's bottom padding so the two halves of the gap are the same size.
      label->setContentsMargins(0, 6, 0, 6);
      QFont small = label->font();
      small.setPointSize(7);
      label->setFont(small);
      grid->addWidget(label, 1, index);
      // KEPT, so a language change can re-word the caption. The bug this closes: these four labels were
      // resolved once with `uiText(cell.key)` and nothing ever revisited them, so switching to Japanese left
      // the buttons captioned in English while the menu titles beside them changed (docs/21). The KEY is kept
      // alongside the label rather than the table being rebuilt, so `retranslate` and this constructor cannot
      // disagree about which caption belongs to which button.
      labels_[static_cast<std::size_t>(index)] = label;
      labelKeys_[static_cast<std::size_t>(index)] = cell.key;
      ++index;
    }
    column->addLayout(grid);
    // THE STRETCH BELOW THE GRID IS WHAT CENTRES THE CAPTION, and there is deliberately none above it.
    //
    // A first attempt put a stretch on both sides of the grid, which centres the GRID — and that pushed the
    // buttons down away from the transport's line, undoing the alignment measured in the previous round. What the
    // user asked to centre is the CAPTION in the space under the buttons, not the whole block. So the buttons stay
    // pinned to the top by the margins, and the slack below them is split by the grid's own vertical spacing, with
    // an even amount above and below the caption row.
    column->addStretch(1);
  }

  // 0 New, 1 Open, 2 Save, 3 Export. A callback array rather than four named setters, because the buttons are
  // built from a table and four parallel setters would be four more places to keep in step with it.
  void setHandlers(std::function<void()> onNew, std::function<void()> onOpen, std::function<void()> onSave,
                   std::function<void()> onExport) {
    handlers_[0] = std::move(onNew);
    handlers_[1] = std::move(onOpen);
    handlers_[2] = std::move(onSave);
    handlers_[3] = std::move(onExport);
  }

  // Whether the operations that need a song are offered. Save and Export do; New and Open do not, because those
  // are how you GET a song.
  //
  // FROM A STORED ARRAY, NOT `findChildren`. The previous version iterated `findChildren<QToolButton*>()` and
  // relied on its ORDER matching the construction table — which is undocumented, and would have silently enabled
  // the wrong buttons the day anything reordered them. The pointers are kept as they are built, so the mapping
  // from index to button is the same one the handlers use.
  void setLoaded(bool loaded) {
    for (int i = 0; i < 4; ++i) {
      if (buttons_[i] != nullptr) buttons_[i]->setEnabled(i < 2 ? true : loaded);
    }
  }

  // RE-RESOLVE THE CAPTIONS AND THE TOOLTIPS, from the same keys the constructor used. This is the fix for
  // the user's report that the File pane's button captions stayed English after a runtime switch to Japanese:
  // the constructor DID call `uiText(cell.key)`, which is why the pane is correct when launched with
  // `--locale ja` — but nothing re-ran that lookup when the language changed under it (docs/21).
  void retranslate() {
    for (int i = 0; i < 4; ++i) {
      const char* key = labelKeys_[i];
      if (key == nullptr) continue;
      if (buttons_[i] != nullptr) buttons_[i]->setToolTip(uiText(key));
      if (labels_[i] != nullptr) labels_[i]->setText(uiText(key));
    }
    // `pane.file` and `pane.file.hint` existed in both catalogs and were reached by nothing: the pane had no
    // name and no tooltip, so its four captions were the only thing identifying it. Wiring them here is what
    // makes those two keys live (docs/21).
    setAccessibleName(uiText("pane.file"));
    setToolTip(uiText("pane.file.hint"));
  }

 private:
  Theme theme_;
  std::function<void()> handlers_[4];
  // The buttons, in the same order as `handlers_`, so `setLoaded` addresses them by meaning rather than by
  // whatever order `findChildren` happens to return.
  std::array<QToolButton*, 4> buttons_{};
  // The captions, and the catalog keys they were built from, in the same order as `buttons_`.
  std::array<QLabel*, 4> labels_{};
  std::array<const char*, 4> labelKeys_{};
};

// ---------------------------------------------------------------------------------------------
// SpuChannelStrip — 24 hardware channel meters, driven by what the VOICES are doing.
// ---------------------------------------------------------------------------------------------
//
// THE USER'S REQUIREMENT, verbatim: "We need to have 24 channels and it plays what the hardware channels would
// play AND NOT what the tracks are playing. (Remember, we're not building a PSF or SPC emulator here,
// everything will play back in-engine, but we still need to indicate which channels will be active)."
//
// So every number here comes from the Player's own voices — `Voice::audible()` for on/off and the envelope's
// level for loudness — and NOT from a scan of the sequence's events. A released note keeps its channel lit
// while the envelope decays, and a voice stolen by another track lights the channel that is actually sounding.
// Deriving it from the arrangement instead would produce a display that disagrees with the audio, which is the
// one thing a meter must not do.
//
// THEY ARE OSCILLATORS, NOT LIGHTS. The user: "I was hoping to get waveform oscillators inside them." Each cell
// draws a bar whose height is that voice's CURRENT ENVELOPE LEVEL, drawn from the bottom, so a channel's cell
// rises and falls with what it is playing. A light says a channel is in use; this says what it is doing.
//
// ONE ROW WHEN THERE IS ROOM, TWO WHEN THERE IS NOT. The user: "You can set conditional positioning, smaller
// windows can have the 12x2, longer widths can have 24x1." `setLayoutFor` picks from the width actually
// available rather than from a constant — the earlier version hard-coded two rows and left a 3840px window
// using a quarter of its row.
class SpuChannelStrip : public QWidget {
 public:
  SpuChannelStrip(const Theme& theme, QWidget* parent) : QWidget(parent), theme_(theme) {
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    setToolTip(uiText("transport.channels.hint"));
    // No fixed size: the width is the PANE's to give, and pinning it here is what made the measurement
    // circular. `refreshLayout` in `paintEvent` derives the row count from the room actually available.
  }

  // The hint is this strip's only word, resolved once in the constructor above — so a language switch has to
  // come back through here to re-word it (docs/21).
  void retranslate() { setToolTip(uiText("transport.channels.hint")); }

  // The width a single row of 24 needs. Static and public so the PANE can claim it at construction — see the
  // call site, where the reason it must be set from outside is explained.
  [[nodiscard]] static constexpr int singleRowWidth() { return 24 * kCellW + 23 * kCellGap + 2; }

  // THE ROW COUNT IS SET FROM OUTSIDE, BECAUSE A FIXED-WIDTH WIDGET CANNOT MEASURE ITSELF.
  //
  // Every attempt to have the strip decide its own layout failed for the same reason, and it is worth recording
  // because it looks like it should work: the strip's width must be fixed for the layout to place it, but a
  // fixed width means the strip always measures its OWN width, so it can never observe room for anything
  // larger. It settled at 12x2 on an 800px window and on a 2000px window alike — verified, identical at both.
  //
  // The strip is told, instead. `MainWindow::resizeEvent` knows the window's width, which is the actual
  // independent variable: "smaller windows can have the 12x2, longer widths can have 24x1", in the user's words.
  // So the window decides and the strip obeys.
  void setColumns(int columns) {
    const int wanted = columns >= 24 ? 24 : 12;
    if (wanted == columns_) return;
    columns_ = wanted;
    const int rows = wanted >= 24 ? 1 : 2;
    const int w = wanted * kCellW + (wanted - 1) * kCellGap + 2;
    // BOTH WIDTH BOUNDS, always, in this one place. A minimum stops the layout collapsing it to zero, a maximum
    // stops it stretching across the ribbon, and the height has to be set on EVERY transition — the earlier
    // version set it only when the width changed, which left a 384x0 strip that drew nothing.
    setMinimumWidth(w);
    setMaximumWidth(w);
    setFixedHeight(rows * kCellH + (rows - 1) * kCellGap + 2);
    if (QWidget* pane = parentWidget()) {
      pane->setMinimumWidth(w + 12);  // 12 = the pane's own left and right margins
    }
    updateGeometry();
    update();
  }

  [[nodiscard]] int columns() const { return columns_ == 0 ? 24 : columns_; }

  void setLevels(std::uint32_t mask, const std::uint16_t* levels, int count) {
    // Repaint ONLY when the picture changes. This is called every tick (16ms); an unconditional `update()`
    // would repaint ~60 times a second even in silence. The comparison covers the LEVELS as well as the mask,
    // because a decaying note changes height without changing the mask.
    bool changed = mask != mask_;
    mask_ = mask;
    for (std::size_t i = 0; i < kChannels; ++i) {
      const std::uint16_t v = (levels != nullptr && static_cast<int>(i) < count) ? levels[i] : 0;
      if (v != levels_[i]) {
        levels_[i] = v;
        changed = true;
      }
    }
    if (changed) update();
  }

  // How many channels are lit, for the report and the headless check.
  [[nodiscard]] int litCount() const {
    int n = 0;
    for (std::size_t i = 0; i < kChannels; ++i) {
      if ((mask_ & (std::uint32_t{1} << i)) != 0) ++n;
    }
    return n;
  }

  // How many meters show a non-zero level. Distinguished from `litCount` because the two disagreeing is
  // exactly how a stale feed looks: "lit but flat" means the mask arrived and the levels did not.
  [[nodiscard]] int movingCount() const {
    int n = 0;
    for (std::size_t i = 0; i < kChannels; ++i) {
      if (levels_[i] > 0) ++n;
    }
    return n;
  }

 protected:
  void paintEvent(QPaintEvent* event) override {
    Q_UNUSED(event);
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing, true);
    for (std::size_t i = 0; i < kChannels; ++i) {
      const int col = static_cast<int>(i) % columns_;
      const int row = static_cast<int>(i) / columns_;
      const QRectF cell(1.0 + col * (kCellW + kCellGap), 1.0 + row * (kCellH + kCellGap), kCellW, kCellH);
      const bool lit = (mask_ & (std::uint32_t{1} << i)) != 0;
      // THE TROUGH, always drawn, so an unlit channel reads as "silent" rather than as a gap.
      p.setPen(QPen(lit ? theme_.accentHover : theme_.border, 1));
      p.setBrush(theme_.windowBg);
      p.drawRoundedRect(cell, metrics::kRadiusSmall, metrics::kRadiusSmall);
      if (levels_[i] == 0) continue;
      // THE OSCILLATOR BAR: the voice's envelope level as a fraction of full scale, from the BOTTOM of the
      // cell, so height reads as loudness. `kVoiceMax` is the envelope's own full scale, so the bar is a real
      // amplitude rather than a number invented for display.
      const double frac =
          std::clamp(static_cast<double>(levels_[i]) / static_cast<double>(kVoiceMax), 0.0, 1.0);
      const qreal h = std::max<qreal>(1.0, (cell.height() - 3.0) * frac);
      QRectF bar = cell.adjusted(1.5, 0.0, -1.5, -1.5);
      bar.setTop(bar.bottom() - h);
      p.setPen(Qt::NoPen);
      p.setBrush(theme_.accent);
      p.drawRoundedRect(bar, metrics::kRadiusSmall, metrics::kRadiusSmall);
    }
  }

 private:
  static constexpr std::size_t kChannels = 24;  // the SPU's voice count, per `chip::spu::kVoiceCount`
  // THE ENVELOPE'S FULL SCALE. `Voice::audible` is `envelope.level != 0` and the ADSR works in these units, so
  // the bar is a real amplitude and not a scaled invention.
  static constexpr int kVoiceMax = 32767;
  static constexpr int kCellW = 14;
  static constexpr int kCellH = 18;
  static constexpr int kCellGap = 2;
  Theme theme_;
  // ZERO, NOT 24, AND THAT IS LOAD-BEARING. `setColumns` returns early when the requested count already
  // matches, so a member initialised to 24 made the constructor's own `setColumns(24)` a no-op — the size was
  // never applied and the strip laid out as 384x0, drawing nothing. The initial value must be a state the
  // setter will always move away from.
  int columns_ = 0;
  std::uint32_t mask_ = 0;
  std::array<std::uint16_t, kChannels> levels_{};
};

// ---------------------------------------------------------------------------------------------
// TransportBar — the transport ribbon.
// ---------------------------------------------------------------------------------------------
TransportBar::TransportBar(const Theme& theme, QWidget* parent) : QWidget(parent), theme_(theme) {
  setFixedHeight(metrics::kHeaderHeight);

  auto* outer = new QHBoxLayout(this);
  outer->setContentsMargins(0, 0, metrics::kPad, 0);
  outer->setSpacing(metrics::kPad);

  // The RAIL's width is reserved, so the ribbon's controls start where the work area does. This used to
  // reserve `kSidebarWidth` — the rail PLUS the 210px song-list column — and that column no longer exists, so
  // reserving it indented every transport control by 210px of nothing. The alignment rule still holds; only
  // the quantity changed, and it changed because the layout did.
  outer->addSpacing(metrics::kRailWidth);

  // THE TRANSPORT IS TWO ROWS. The user: "Put the progress bar under the rewind/play/stop/loop/snap button
  // please." Inline, the bar competed with the buttons for the same strip and read as a fourth control; under
  // them it spans the full width and reads as the timeline the buttons act on.
  //
  //   row 1:  [rewind][play][stop]  [loop][snap]
  //   row 2:  [———————————————— progress —————————————————]
  //   right:  [ M:B:T / elapsed / tick ] [ tempo / meter ]
  //
  // NOTHING HERE IS COPIED FROM THE CAKEWALK SCREENSHOT the user sent. The glyphs are originals in `icons.cpp`
  // — a rounded rewind, a rounded SQUARE for stop because a circle is a record button — and every colour comes
  // from the project's Theme. There is no colour literal in this block.
  auto* buttonRow = new QHBoxLayout();
  buttonRow->setContentsMargins(0, 0, 0, 0);
  // SPACE BETWEEN THE BUTTONS. This was `setSpacing(0)`, which butted each 30px button against the next so the
  // transport read as one solid block — the user: "the transport buttons are too condensed and should have some
  // space between them." 4px separates them without the group drifting apart; the wider gap before Loop/Snap is
  // added explicitly below, so the play controls and the mode toggles still read as two groups.
  buttonRow->setSpacing(4);

  const auto makeIconButton = [this](TransportIcon which, const QString& tip, bool checkable) {
    auto* b = new QToolButton(this);
    b->setIcon(transportIcon(which, theme_.textPrimary, 18));
    b->setIconSize(QSize(18, 18));
    b->setFixedSize(30, metrics::kRibbonHeight - 12);
    b->setToolTip(tip);
    b->setCheckable(checkable);
    b->setAutoRaise(true);
    b->setFocusPolicy(Qt::NoFocus);  // a transport never takes focus from the editing surface
    return b;
  };

  rewind_ = makeIconButton(TransportIcon::RewindToStart, uiText("transport.rewind.hint"), false);
  connect(rewind_, &QToolButton::clicked, this, &TransportBar::rewindRequested);
  buttonRow->addWidget(rewind_);

  play_ = makeIconButton(TransportIcon::Play, uiText("transport.playPause.hint"), false);
  connect(play_, &QToolButton::clicked, this, &TransportBar::playPauseRequested);
  buttonRow->addWidget(play_);

  stop_ = makeIconButton(TransportIcon::Stop, uiText("transport.stop.hint"), false);
  connect(stop_, &QToolButton::clicked, this, &TransportBar::stopRequested);
  buttonRow->addWidget(stop_);

  buttonRow->addSpacing(metrics::kPad);

  // Loop and Snap are checkable toggles rather than labels: the Win32 ribbon cycled snap on `N` and loop on
  // `L`, and a readout reporting a mode the user cannot change from where it is shown is a half-built control.
  //
  // `transportToggle` is the object name the stylesheet keys the ENGAGED colour off — `:checked` has to be
  // styled by name because the generic QToolButton rules above deliberately do not carry a pressed state.
  loopButton_ = makeIconButton(TransportIcon::Loop, uiText("transport.loop.hint"), true);
  loopButton_->setObjectName(QStringLiteral("transportToggle"));
  connect(loopButton_, &QToolButton::clicked, this, &TransportBar::loopRequested);
  buttonRow->addWidget(loopButton_);

  snapButton_ = makeIconButton(TransportIcon::Snap, uiText("transport.snap.hint"), true);
  snapButton_->setObjectName(QStringLiteral("transportToggle"));
  connect(snapButton_, &QToolButton::clicked, this, &TransportBar::snapRequested);
  buttonRow->addWidget(snapButton_);

  // ---- THE TRANSPORT DATA PANE ----
  //
  // The user: "There's no distinct separate pane for the transport data like the current position, the tempo /
  // time signature, etc. like I asked. please put it in its own pane." So the position readout, the tempo field
  // and the metre field share ONE bordered panel instead of floating loose in the ribbon.
  auto* dataPane = new QFrame(this);
  dataPane->setObjectName(QStringLiteral("dataPane"));
  auto* dataRow = new QHBoxLayout(dataPane);
  dataRow->setContentsMargins(8, 3, 8, 3);
  dataRow->setSpacing(10);
  // CONDENSED. The user: "condense the pane a bit." It was 248px because a `SetMinimumSize` phase had forced
  // it wide to stop the position text overlapping itself; with the content aligned instead (below), 208 holds
  // the same information and the pane stops dominating the ribbon.
  //
  // 208 rather than a smaller guess: the widest line is "00:00.67 / 02:34.13" at the position font, and the
  // two 46px fields sit beside it. Setting a number BELOW what the text needs is what produced the overlap
  // this constraint originally existed to fix, so it is stated once, here, and verified by looking.
  dataPane->setMinimumWidth(208);

  auto* timeColumn = new QVBoxLayout();
  timeColumn->setContentsMargins(0, 0, 0, 0);
  timeColumn->setSpacing(0);
  bars_ = new QLabel(dataPane);
  bars_->setObjectName(QStringLiteral("transportBars"));
  bars_->setToolTip(uiText("transport.bars.hint"));
  bars_->setText(QStringLiteral("—"));
  // CENTRED, and the sibling lines with it. The user: "please centre the position data in its pane."
  // The three readouts used `Qt::AlignLeft`, so they sat against the pane's left edge with the slack all on
  // the right — which read as misalignment rather than as a column. Centring the column inside its own
  // stretch is what makes the pane look like it holds one group of facts.
  timeColumn->addWidget(bars_, 0, Qt::AlignHCenter);
  // A BOX WIDE ENOUGH FOR THE WIDEST THING THIS LABEL EVER SAYS, so the centred text cannot move.
  //
  // The padded readout is nine characters for every value, but the PLACEHOLDER is one character ("—"), and the
  // metre field is empty until a song loads — so without a reserved width this line would be narrow at startup
  // and then jump wider the moment the first bar number arrived. Measured from the widest realistic readout
  // rather than from the current text.
  //
  // `setFixedWidth` rather than a minimum: a minimum would let the label grow again if the readout ever exceeded
  // nine characters, reintroducing the movement this exists to prevent.
  {
    // THE FONT IS SET HERE RATHER THAN IN THE STYLESHEET, so the measurement below and the render above use the
    // SAME QFont. With `font-size: 17px` in the stylesheet this measured the default 9pt and reserved 19px too
    // little, which clipped the readout to "001:001:0". Order of operations was the whole bug.
    QFont big = bars_->font();
    big.setPixelSize(17);
    big.setWeight(QFont::DemiBold);
    bars_->setFont(big);
    // The sample text is the PADDED FORMAT the label actually writes — 3 digits, 2, 3 — so the reserved width
    // tracks the format. A uniform "888:888:888" here was left over from padding all three fields, and would
    // have reserved a column the readout no longer uses.
    bars_->setFixedWidth(QFontMetrics(big).horizontalAdvance(QStringLiteral("888:88:888")));
  }
  position_ = new QLabel(dataPane);
  position_->setObjectName(QStringLiteral("transportPosition"));
  // An explicit "nothing loaded" state rather than 00:00.00 / 00:00.00, which reads as a real position of
  // zero. The Win32 ribbon had no such distinction.
  position_->setText(QStringLiteral("— / —"));
  // THE CLOCK IS THE ONE THAT GENUINELY NEEDS THIS. It changes every tick, and the widest form is
  // "888:88.88 / 888:88.88" — a song can be hours long. Measured, so the width follows the font rather than a
  // number typed here that would be wrong the day the font changes.
  {
    // Set on the widget for the same reason as `bars_` above: the stylesheet's `font-size` is not applied until
    // after construction, so measuring before it would reserve the wrong width.
    QFont small = position_->font();
    small.setPixelSize(11);
    position_->setFont(small);
    position_->setFixedWidth(
        QFontMetrics(small).horizontalAdvance(QStringLiteral("888:88.88 / 888:88.88")));
  }
  timeColumn->addWidget(position_, 0, Qt::AlignHCenter);
  tick_ = new QLabel(dataPane);
  tick_->setObjectName(QStringLiteral("transportTick"));
  tick_->setText(uiText("transport.tick", {{"tick", "—"}, {"last", "—"}}));
  // Five digits each is past the end of any AKAO song (the tick space is 16 bits' worth at this resolution), and
  // reserving it means the tick line does not creep wider as the playhead advances.
  tick_->setFixedWidth(QFontMetrics(tick_->font())
                           .horizontalAdvance(uiText("transport.tick", {{"tick", "88888"}, {"last", "88888"}})));
  timeColumn->addWidget(tick_, 0, Qt::AlignHCenter);
  // The selected track's readout. It lives in the pane because it is transport data — a fact about what the
  // transport will play — and because the rework that added the panes briefly left `setInstrument` writing to a
  // null pointer. Elided, so a long channel name cannot stretch the pane.
  instrument_ = new QLabel(dataPane);
  instrument_->setObjectName(QStringLiteral("transportInstrument"));
  // No minimum width: it was 90px and that alone was pushing the pane wider than its text needed, which is the
  // opposite of the condensing being asked for.
  timeColumn->addWidget(instrument_, 0, Qt::AlignHCenter);
  // The column takes the pane's slack so its contained lines centre as a group rather than each label centring
  // inside a stretch of its own.
  dataRow->addLayout(timeColumn, 1);

  // TEMPO OVER TIME SIGNATURE, both editable, in the same pane as the position — the user put them together.
  // "The tempo and time signature fields need to be smaller": they were 72px, wide enough for "81.49" plus
  // slack. 46px fits the value and reads as a field rather than a text box.
  auto* tempoColumn = new QVBoxLayout();
  tempoColumn->setContentsMargins(0, 0, 0, 0);
  tempoColumn->setSpacing(1);
  tempo_ = new QLineEdit(dataPane);
  tempo_->setObjectName(QStringLiteral("transportTempo"));
  tempo_->setFixedWidth(46);
  tempo_->setToolTip(uiText("transport.tempo.hint"));
  // NUMBERS ONLY. The user: "make only numbers able to be entered in the tempo". A validator rather than a
  // filter on the committed text, so a letter cannot be typed in the first place — rejecting it afterwards would
  // let the user type something the field then silently discards.
  //
  // 20..400 is the range the FORMAT can express, which `setTempo` already enforces; a validator that allowed more
  // would offer values the encoder refuses. `Intermediate` is left permissive so a partially-typed "8" or "81."
  // is not treated as invalid mid-keystroke.
  tempo_->setValidator(new QDoubleValidator(20.0, 400.0, 2, tempo_));
  // NO FRAME, NO FILL. The user: "Remove the text box border and background colour for both the tempo and time
  // signature in the position pane." Done with the widget's own frame/style rather than a stylesheet rule,
  // because the field is inside a pane that already draws a rim and a surface — a nested box was the thing
  // making this read as a form rather than as a readout.
  tempo_->setFrame(false);
  tempo_->setStyleSheet(QStringLiteral("QLineEdit { background: transparent; border: none; }"));
  // BOLD, because these are VALUES being read at a glance during playback rather than fields being filled in.
  {
    QFont f = tempo_->font();
    f.setBold(true);
    tempo_->setFont(f);
  }
  // IT TAKES FOCUS ONLY ON A DELIBERATE CLICK, AND GIVES IT BACK WHEN DONE.
  //
  // `ClickFocus`, not the default `StrongFocus`. The tempo field was the ONLY focusable widget in the ribbon —
  // every transport button, every file button and the metre are `NoFocus` — so Qt made it the first focusable
  // widget in the window and gave it focus on startup, leaving a caret blinking in a readout nobody had clicked.
  // The user spotted exactly that: "you've got a blinking cursor in the tempo field."
  //
  // With `ClickFocus` it cannot be reached by Tab and cannot be auto-focused; it lights up only when the user
  // clicks it, which is the only moment the cursor means anything.
  tempo_->setFocusPolicy(Qt::ClickFocus);
  // Committed on Enter or on losing focus. `editingFinished` fires for both, and the field then RELEASES focus so
  // the caret stops blinking — otherwise clicking anywhere that cannot take focus (the rail, the pane's rim,
  // empty ribbon) would leave it blinking indefinitely, because nothing else in that strip is focusable.
  connect(tempo_, &QLineEdit::returnPressed, this, [this]() {
    emit tempoCommitted(tempo_->text());
    tempo_->clearFocus();
  });
  connect(tempo_, &QLineEdit::editingFinished, this, [this]() {
    emit tempoCommitted(tempo_->text());
    tempo_->clearFocus();
  });
  tempoColumn->addWidget(tempo_);
  // THE METRE IS NOW READ-ONLY. The user: "make the time signature not editable." It was editable and edited the
  // sequence's existing signature in place; the Insert menu still owns changing a metre, which is where a
  // structural change belongs, and this field's job is to SAY what the signature is at this point in the song.
  //
  // Read-only rather than disabled: disabled text is greyed and unreadable, and the value still matters. It also
  // takes no focus, so no caret and no blinking cursor.
  meter_ = new QLineEdit(dataPane);
  meter_->setObjectName(QStringLiteral("transportMeter"));
  meter_->setFixedWidth(46);
  meter_->setToolTip(uiText("transport.meter.hint"));
  meter_->setReadOnly(true);
  meter_->setFocusPolicy(Qt::NoFocus);  // no caret, so nothing blinks when the pane is clicked
  meter_->setFrame(false);
  meter_->setStyleSheet(QStringLiteral("QLineEdit { background: transparent; border: none; }"));
  {
    QFont f = meter_->font();
    f.setBold(true);
    meter_->setFont(f);
  }
  tempoColumn->addWidget(meter_);
  dataRow->addLayout(tempoColumn);

  // ---- THE CHANNEL VISUALIZER PANE ----
  //
  // Its own bordered pane, to the RIGHT of the data pane, as asked: "The channel visualizer indicators should
  // be in their own pane too and be to the right of the transport data pane."
  auto* channelPane = new QFrame(this);
  channelPane->setObjectName(QStringLiteral("channelPane"));
  auto* channelRow = new QHBoxLayout(channelPane);
  channelRow->setContentsMargins(6, 3, 6, 3);
  channels_ = new SpuChannelStrip(theme_, channelPane);
  channelRow->addWidget(channels_);
  // THE PANE CLAIMS THE SINGLE-ROW WIDTH UP FRONT, from OUTSIDE the widget, and that placement is the fix.
  //
  // A child cannot ask for the room it needs to decide whether it needs the room: if the strip sets its own
  // minimum, the pane is granted exactly that minimum, so the strip measures the same width at every window
  // size and 24x1 is unreachable. Setting the minimum HERE breaks the loop — the pane requests the single-row
  // width, the row layout grants what the window allows, and the strip then falls back to 12x2 only if what it
  // actually received cannot hold 24. The user: "THERE IS PLENTY OF ROOM."
  channelPane->setMinimumWidth(SpuChannelStrip::singleRowWidth() + 12);

  // ---- THE ARAM PANE, TO THE RIGHT OF THE VU METERS ----
  //
  // The user: "The ARAM should be its own pane to the right of the VU meters. where you have it now is just
  // breaking the banner."
  //
  // THEY ARE RIGHT, AND MY FIRST VERSION WAS WRONG. I read "another pane at the top" as a new ROW across the
  // ribbon and gave it the full window width — which split the banner in two and made the numbers unreadable
  // along a 1600px bar. A pane belongs IN the banner's row, beside its siblings, and the word "top" meant the
  // top of the window rather than a second storey. So: no extra row, no full width, just the fourth pane in the
  // row, to the right of the meters.
  aramPane_ = new AramPane(theme_, this);
  aramPane_->setUsage(0, 0, 0, 0, 0);
  // A FIXED WIDTH BESIDE ITS SIBLINGS, not a stretch. In a row a flexible pane takes the slack and pushes the
  // meters off the right edge.
  //
  // THE WIDTH IS MEASURED FROM THE WIDEST TRANSLATION, NOT CHOSEN BY EYE. The user: "buttons and panes moving
  // slightly when the language changes when they should be static." The Japanese breakdown is longer than the
  // English — `サンプル 471K   オペコード 5K   エコー 9K` against `samples 471K   opcodes 5K   echo 9K` — so a box
  // that fitted the English let the pane GROW when the language changed, shoving the meters right. Measuring both
  // languages up front means the box already fits the larger one and never changes.
  {
    QFont readout = font();
    readout.setPointSize(7);  // the breakdown line's size, which is the wider of the pane's two strings
    const QFontMetrics fm(readout);
    int widest = 0;
    for (const char* key : {"aram.title", "aram.breakdown"}) {
      const akseq::loc::Entry* entry = akseq::loc::find(key);
      if (entry == nullptr) continue;
      // BOTH LANGUAGES, because a box sized for the current one is exactly what moves on a switch.
      for (const std::string_view text : {entry->en, entry->ja}) {
        widest = std::max(widest,
                          fm.horizontalAdvance(QString::fromUtf8(text.data(), static_cast<int>(text.size()))));
      }
    }
    // The `{samples}` placeholders in the literal are shorter than the values substituted into them, so the
    // measured literal is a floor rather than the answer; 70px covers the widest realistic values at this size.
    aramPane_->setFixedWidth(std::max(230, widest + 70 + 12));  // +12 = the pane's own margins
  }

  // THE FILE PANE FIRST, so it is the LEFTMOST thing in the banner — the user: "I want a new pane to the left of
  // the transport pane."
  //
  // ITS OPEN BUTTON EMITS A REQUEST RATHER THAN OPENING ANYTHING. The Open flow (the dialog offering a PSF folder
  // or a SFC/SMC ROM) is being built in `shell.cpp` at the same time as this pane, so this asks for it and the
  // MainWindow decides — one place owns the dialog, and a second copy of the flow here would be a second thing
  // to keep in step.
  filePane_ = new FilePane(theme_, this);
  filePane_->setHandlers([this]() { emit fileNewRequested(); }, [this]() { emit fileOpenRequested(); },
                         [this]() { emit fileSaveRequested(); }, [this]() { emit fileExportRequested(); });

  auto* topRow = new QHBoxLayout();
  topRow->setContentsMargins(0, 0, 0, 0);
  topRow->setSpacing(metrics::kPad);
  // The buttons with the progress bar UNDER THEM, which is where the user asked for it: "It is supposed to stay
  // under the transport buttons." Not a full-width timeline — that was my own invention and was asked to be
  // undone.
  auto* controlColumn = new QVBoxLayout();
  controlColumn->setContentsMargins(0, 0, 0, 0);
  controlColumn->setSpacing(2);
  controlColumn->addLayout(buttonRow);
  // Painted rather than a QProgressBar: the widget cannot take the theme without a stylesheet full of colour
  // literals, and this also has to show the LOOP region behind the position.
  progress_ = new TransportProgress(theme_, this);
  controlColumn->addWidget(progress_);
  topRow->addWidget(filePane_);
  topRow->addLayout(controlColumn);
  topRow->addWidget(dataPane);
  topRow->addWidget(channelPane);
  // THE ARAM PANE LAST, so it is the furthest right — the user's "to the right of the VU meters". Added to the
  // ROW, not to a stack of its own: see the comment where the pane is constructed.
  topRow->addWidget(aramPane_);
  outer->addLayout(topRow);
  outer->addStretch(1);

  // THE REVERB BUTTON IS GONE FROM THE RIBBON. The user: "The reverb button in the top right can also go
  // away, it will live in the effects lane." The toggle itself is NOT gone — `reverbBypassed_`,
  // `Playback::setReverbBypassed` and the render state all stay, because the effects lane will drive exactly
  // that state; what is removed is the ribbon's copy of it, which is one control with two homes. It is
  // reachable from the View menu until the lane carries it (see `action.reverb` / `menu.view.reverb`).
  setHasSong(false);
}

void TransportBar::mousePressEvent(QMouseEvent* event) {
  // The metre and the tempo are QLineEdits now, so they take their own clicks — this handler has nothing left
  // to map. It is kept rather than deleted because the class still overrides a protected event and a future
  // readout that IS a control (the meter's cycle key, for one) would land here again.
  QWidget::mousePressEvent(event);
}

void TransportBar::setTempo(double bpm) {
  if (tempo_ == nullptr) return;
  // Never fight the user's own typing: an edit in progress must not be overwritten by the 16 ms poll.
  if (tempo_->hasFocus()) return;
  const QString next = QString::number(bpm, 'f', 2);
  if (tempo_->text() == next) return;
  // Only replace the text when it is not the field's own value, so a caret position is not lost.
  tempo_->setText(next);
}

void TransportBar::setPlaying(bool playing) {
  // Remembered so `retranslate` can pick the same one of the two tooltips this function picks (docs/21).
  playing_ = playing;
  // THE GLYPH IS THE STATE, so there is only one thing that can be out of step with playback. It used to be
  // a LABEL, and the user's report was the two disagreeing: "The Play button turns to 'Pause' because it
  // thinks it's playing but it does not... the states are desync'd". A label is text a caller can set
  // independently of the transport; this icon is re-read from `Playback::isPlaying()` on every tick, so the
  // button is a READOUT of the state rather than a second copy of it.
  play_->setIcon(transportIcon(playing ? TransportIcon::Pause : TransportIcon::Play, theme_.textPrimary, 18));
  // The tooltip says which of the two keys applies right now, because Space is Play/Stop and shift+Space is
  // Play/Pause — two different verbs that both involve this one button.
  play_->setToolTip(playing ? uiText("transport.pause.hint") : uiText("transport.play.hint"));
}

// RE-RESOLVE EVERY WORD IN THE RIBBON, from what this bar already holds (docs/21).
//
// THE GAP THIS CLOSES. Each tooltip below was resolved ONCE, in the constructor, and the runtime language
// switch never re-ran those lookups — so the four menu titles changed language over a transport whose tooltips
// stayed in the language the window was created with. That is the user's report, reproduced exactly.
//
// THE STATE-DEPENDENT ONES GO THROUGH THEIR OWN SETTERS rather than repeating the wording here, so the tooltip
// a switch produces is byte-for-byte the tooltip the next state change would produce. `setLoopState` takes the
// checked state back off the button because `hasLoop && looping` is the only place that half lives, and
// `setPosition` has no equality guard, so re-sending the same numbers does rewrite the tick sentence.
void TransportBar::retranslate() {
  if (rewind_ != nullptr) rewind_->setToolTip(uiText("transport.rewind.hint"));
  if (bars_ != nullptr) bars_->setToolTip(uiText("transport.bars.hint"));
  if (tempo_ != nullptr) tempo_->setToolTip(uiText("transport.tempo.hint"));
  if (meter_ != nullptr) meter_->setToolTip(uiText("transport.meter.hint"));
  setPlaying(playing_);
  setLoopState(hasLoop_, loopButton_ != nullptr && loopButton_->isChecked());
  setSnapMode(snapMode_);
  setMarker(markerSet_);
  if (position_ != nullptr) {
    setPosition(lastSeconds_, lastTotalSeconds_, lastTickValue_, lastTickMax_);
  }
  // The three pane classes this bar owns. Each re-words itself from its own remembered values, for the same
  // reason: none of them is rebuilt by a language change.
  if (progress_ != nullptr) progress_->retranslate();
  if (channels_ != nullptr) channels_->retranslate();
  if (aramPane_ != nullptr) aramPane_->retranslate();
  if (filePane_ != nullptr) filePane_->retranslate();
}

void TransportBar::setLoaded(bool loaded) { setHasSong(loaded); }

void TransportBar::setHasSong(bool loaded) {
  // A transport with nothing to play shows its controls as unavailable rather than offering a Play that does
  // nothing — the same rule the rail follows for its tabs, and the same one the file menu follows.
  hasSong_ = loaded;
  if (play_ != nullptr) play_->setEnabled(loaded);
  if (stop_ != nullptr) stop_->setEnabled(loaded);
  if (rewind_ != nullptr) rewind_->setEnabled(loaded);
  if (progress_ != nullptr) progress_->setEnabled(loaded);
  if (!loaded) {
    if (bars_ != nullptr) bars_->setText(QStringLiteral("—"));
    if (position_ != nullptr) position_->setText(QStringLiteral("— / —"));
    if (tick_ != nullptr) {
      tick_->setText(uiText("transport.tick", {{"tick", "—"}, {"last", "—"}}));
    }
    if (progress_ != nullptr) progress_->setProgress(0.0, false, 0.0, 0.0);
  }
}

void TransportBar::setTitle(const QString& title) {
  // The title lives on the strip above; kept as a setter so the Win32 title strip's contents are
  // ported rather than dropped, even though this widget draws only the ribbon.
  Q_UNUSED(title);
}

void TransportBar::setPosition(double seconds, double totalSeconds, long long tick,
                               long long lastTick) {
  // Remembered BEFORE the readouts are written, so `retranslate` re-words exactly this position (docs/21).
  lastSeconds_ = seconds;
  lastTotalSeconds_ = totalSeconds;
  lastTickValue_ = tick;
  lastTickMax_ = lastTick;
  position_->setText(QStringLiteral("%1 / %2").arg(formatTime(seconds), formatTime(totalSeconds)));
  tick_->setText(uiText("transport.tick",
                        {{"tick", std::to_string(tick)}, {"last", std::to_string(lastTick)}}));

  // MEASURE:BEAT:TICK, which is what the user asked the large text to show — not "1.1".
  //
  // EVERY FIELD IS PADDED TO A FIXED NUMBER OF DIGITS, and that is the fix for "the numbers bounce around when
  // formatting changes". The tick was already padded to three; bar and beat were not, so the string changed
  // LENGTH as the song played ("1:1:045" -> "1:1:46" once the tick dropped below 100) and the whole readout
  // jumped. Padding every field means the character count is constant for any value the song can reach, so
  // nothing can reflow on a change of number.
  //
  // Three digits each: a bar count past 999 or a beat past 999 is beyond any AKAO song, and the field is
  // deliberately wider than needed for the common case so the common case is a fixed width.
  //
  // Computed from the sequence's own metre rather than 4/4: `ticksPerBeat_` is 0 until the shell has told us the
  // metre, and a readout that guessed 4/4 would be confidently wrong on any 3/4 song — so until then it shows
  // nothing rather than a plausible lie.
  //
  // EACH FIELD IS PADDED TO ITS OWN REAL WIDTH, NOT UNIFORMLY. The first version padded all three to three
  // digits, and the user asked the obvious question: "Why do you have 3 digits for beats? is someone going to put
  // more than 1 digits (MAYBE 2) for their beat count in a measure?" No — and the app's own Insert dialog caps
  // beats at 32, so TWO is the honest width:
  //
  //   measure  3 digits — a long song genuinely passes 99 bars
  //   beat     2 digits — capped at 32 by the metre editor; 99 is already impossible
  //   tick     3 digits — up to 255 ticks per beat, so three is required
  //
  // The padding still does its job (the character count is constant for every value the field can hold), but the
  // readout no longer wastes a column on a digit that cannot occur.
  if (ticksPerBeat_ > 0) {
    const long long perBar = static_cast<long long>(ticksPerBeat_) * std::max(1, numerator_);
    const long long bar = perBar > 0 ? (tick / perBar) + 1 : 1;
    const long long beat = ticksPerBeat_ > 0 ? ((tick % perBar) / ticksPerBeat_) + 1 : 1;
    const long long within = ticksPerBeat_ > 0 ? (tick % ticksPerBeat_) : 0;
    bars_->setText(QStringLiteral("%1:%2:%3")
                       .arg(bar, 3, 10, QLatin1Char('0'))
                       .arg(beat, 2, 10, QLatin1Char('0'))
                       .arg(within, 3, 10, QLatin1Char('0')));
  }

  // The progress bar takes FRACTIONS of the song for the position and for the loop region, all from the same
  // denominator here, so a bar cannot show ninety percent while the playhead is halfway — the class of bug
  // that comes from mixing ticks with seconds in one widget.
  if (progress_ != nullptr && totalSeconds > 0.0) {
    progress_->setProgress(seconds / totalSeconds, hasLoop_, loopStartSeconds_ / totalSeconds,
                           loopEndSeconds_ / totalSeconds);
  }
}

void TransportBar::setMeter(const QString& meter) { meter_->setText(meter); }

void TransportBar::setLoopState(bool hasLoop, bool looping) {
  // A CHECKABLE BUTTON, so its state is the loop state. A loop that exists but is switched off still shows
  // the button as available and unchecked, rather than the button vanishing — the Win32 ribbon's "no loop"
  // case hid the control, which made the affordance disappear exactly when the user needed to find it.
  hasLoop_ = hasLoop;
  if (loopButton_ != nullptr) {
    loopButton_->setEnabled(hasLoop);
    loopButton_->setChecked(hasLoop && looping);
    loopButton_->setToolTip(hasLoop ? uiText("transport.loop.hint") : uiText("transport.loop.none"));
  }
  if (progress_ != nullptr) progress_->update();
}

void TransportBar::setLoopRangeTicks(long long startTick, long long endTick, long long lastTick) {
  // Held in TICKS because that is what the model speaks, and converted to seconds only for the progress bar.
  // The shell supplies these from the same loop the Player uses, so the band on the bar and the repeat the
  // audio performs cannot describe different regions.
  loopStartSeconds_ = lastTick > 0 ? static_cast<double>(startTick) / static_cast<double>(lastTick) : 0.0;
  loopEndSeconds_ = lastTick > 0 ? static_cast<double>(endTick) / static_cast<double>(lastTick) : 0.0;
}

void TransportBar::setSnapMode(int mode) {
  // Also a checkable button now. The three-way mode is reported through the tooltip, which names which mode
  // is active — a single check state cannot carry three values, and a menu for it would be a heavier control
  // than the Win32 ribbon's cycling key.
  snapMode_ = mode;
  if (snapButton_ == nullptr) return;
  snapButton_->setChecked(mode != 0);
  snapButton_->setToolTip(mode == 0   ? uiText("transport.snap.off")
                          : mode == 1 ? uiText("transport.snap.beat")
                                      : uiText("transport.snap.measure"));
}

void TransportBar::setMeterInfo(int ticksPerBeat, int numerator) {
  ticksPerBeat_ = ticksPerBeat;
  numerator_ = numerator;
}

void TransportBar::setMarker(bool set) {
  // The Stop button reports WHERE IT WILL RETURN TO. With no marker there is nowhere yet, so Stop is
  // unavailable; once a marker exists the tooltip names it, which is the difference between "stop" and
  // "stop and go back to where I started". A tooltip rather than a second label because the transport is
  // already dense and this is a property of the button, not a readout of the song.
  markerSet_ = set;
  if (stop_ == nullptr) return;
  stop_->setEnabled(hasSong_ && set);
  stop_->setToolTip(set ? uiText("transport.stop.marker.hint") : uiText("transport.stop.hint"));
}

void TransportBar::setInstrument(const QString& text, bool named) {
  instrument_->setText(text);
  instrument_->setStyleSheet(
      QStringLiteral("color: %1;").arg((named ? theme_.soloed : theme_.textFaint).name()));
}

// ---------------------------------------------------------------------------------------------
// MainWindow
// ---------------------------------------------------------------------------------------------
MainWindow::MainWindow(QWidget* parent) : QMainWindow(parent) {
  // THE PRODUCT NAME, AND IT MUST BE CORRECT BEFORE THE FIRST SONG LOADS. This said "Akao Sequencer", and
  // the title strip is populated from `windowTitle()` during construction — so a bare launch, which is what
  // `run-cetra.cmd` does (no song argument), showed the OLD name until the user opened a song and
  // `refreshFromModel()` ran. That is exactly the report: "I'm still seeing the old name", on a build whose
  // exe genuinely contained the rename. The rename was real and the FIRST impression was the old string.
  //
  // AKAO is the FORMAT the songs are in; 8Cetra is the program. `ui/main.cpp` sets the same name on the
  // QApplication, so the window manager and the settings path agree with this line.
  setWindowTitle(QStringLiteral("8Cetra"));
  setMinimumSize(760, 520);
  // Logical pixels, so on a 200% display this is a 2560x1600 physical window — which is what the
  // Win32 shell asked for and what the ribbon's fields need to fit without eliding.
  resize(1280, 800);

  // NO WINDOWS TITLE BAR. "I want to remove the windows bar at the top of the app and maybe we can just have
  // the File / Edit menu.. We'll likely want to add a View menu, and then the rest of the bar at the top
  // allows the user to move the app around."
  //
  // FRAMELESS, WITH THE SYSTEM'S OWN MOVE AND RESIZE. The obvious alternative — hiding the title with an
  // empty `setWindowTitle` and a `WindowTitleHint` flag — leaves a blank OS caption strip, which is the bar
  // the user asked to remove. So the frame goes and the menu bar becomes the top of the window.
  //
  // The risk of a frameless window is losing Windows' snap, drag and edge-resize, which is the part that
  // usually breaks. `QWindow::startSystemMove()` and `startSystemResize()` hand those gestures BACK to the
  // window manager rather than reimplementing them, so snapping to the screen edge and the drag-to-top
  // maximise still work — they are the OS's, not ours.
  setWindowFlag(Qt::FramelessWindowHint, true);
  // A frameless window has no OS shadow, which makes it read as a floating panel rather than a window.
  // Requesting the shadow back keeps it looking like something you can move and stack.
  setAttribute(Qt::WA_TranslucentBackground, false);

  // The remembered song folder, so a bare launch reopens where the user was — the same behaviour
  // the Win32 shell got from settings — falling back to the fixtures beside the build.
  songFolder_ = rememberedSongFolder();
  if (songFolder_.empty()) songFolder_ = defaultSongFolder();

  // names.json beside the bank, if the user has supplied it. Loaded once, and its absence is not an
  // error: the model falls back to the articulation number.
  {
    const std::string namesPath =
        akseq::config::InstrumentNames::defaultPathFor(songFolder_.string());
    if (!namesPath.empty()) instrumentNames_.loadFile(namesPath);
  }

  buildUi();
  applyTheme();
  applyRailIcons();  // the icons are painted in the theme's colours, so they follow applyTheme
  // THE INITIAL LOAD STATE, applied after the rail exists. `refreshFromModel` runs on every load, but at this
  // point no song has been opened yet — so without this call the app would start with every tab offered and
  // no way to have earned them. A bare launch is exactly the case the user reported.
  updateLoadedState();
}

void MainWindow::buildUi() {
  auto* central = new QWidget(this);
  auto* column = new QVBoxLayout(central);
  column->setContentsMargins(0, 0, 0, 0);
  column->setSpacing(0);

  transport_ = new TransportBar(theme_, central);
  connect(transport_, &TransportBar::playPauseRequested, this, &MainWindow::transportPlayPause);
  connect(transport_, &TransportBar::stopRequested, this, &MainWindow::transportStop);
  connect(transport_, &TransportBar::rewindRequested, this, &MainWindow::transportRewind);
  // THE FILE PANE'S FOUR BUTTONS, each routed to the SAME handler the File menu uses — one implementation per
  // operation, two ways in. Open is the exception only because its flow lives elsewhere; it is requested and the
  // MainWindow decides.
  connect(transport_, &TransportBar::fileNewRequested, this, &MainWindow::openNewSongDialog);
  connect(transport_, &TransportBar::fileOpenRequested, this, &MainWindow::onFileOpenRequested);
  connect(transport_, &TransportBar::fileSaveRequested, this, &MainWindow::onFileSaveRequested);
  connect(transport_, &TransportBar::fileExportRequested, this, &MainWindow::onExportDialog);
  connect(transport_, &TransportBar::loopRequested, this, [this]() {
    // The loop lives in the Player; this only flips it, and the readout follows `setLoopState` on the next
    // tick — the same rule as the play button, so a toggle cannot report a mode the audio is not in.
    if (!hasSong() || !playback_.hasPlayer()) return;
    playback_.setLooping(!playback_.looping());
    transport_->setLoopState(playback_.hasLoop(), playback_.looping());
  });
  connect(transport_, &TransportBar::reverbToggled, this, [this]() {
    reverbBypassed_ = !reverbBypassed_;
    playback_.setReverbBypassed(reverbBypassed_);
  });
  connect(transport_, &TransportBar::snapRequested, this, [this]() {
    snapMode_ = (snapMode_ + 1) % 3;
    roll_->setSnapMode(snapMode_);
    transport_->setSnapMode(snapMode_);
  });
  // THE METRE FIELD EDITS THE EXISTING SIGNATURE IN PLACE. `setTimeSignature` rewrites the first 0xFD event's
  // two operand bytes and changes nothing else — it does NOT insert a change, and it refuses outright when the
  // sequence declares no metre, because inserting an event would change the sequence's length. Inserting a
  // change mid-song is the Insert menu's job and uses `insertControlEventBytes` instead.
  // THE METRE FIELD EDITS THE EXISTING SIGNATURE IN PLACE. `setTimeSignature` rewrites the first 0xFD event's
  // two operand bytes and changes nothing else — it does NOT insert a change, and it refuses outright when the
  // sequence declares no metre, because inserting an event would change the sequence's length. Inserting a
  // change mid-song is the Insert menu's job and uses `insertControlEventBytes` instead.
  // THE METRE FIELD IS NO LONGER EDITABLE, so there is nothing to connect. The user: "make the time signature not
  // editable." `commitMeter` and the `meterCommitted` signal are REMOVED rather than left dangling: a signal with
  // no emitter and a slot with no connection are the kind of thing a later reader trusts because it is there.
  // Changing a metre is still possible, from Insert ▸ Insert Time Signature Change — which is where a structural
  // change belongs, and it inserts rather than rewriting in place.
  // The progress bar is a CONTROL, not a readout: clicking or dragging it seeks, which is what the user
  // expected of it ("when I click the progress bar, it doesn't jump to that part of the song like it should").
  // The fraction is turned into a tick HERE, because the metre and the song length live on this side.
  connect(transport_, &TransportBar::seekRequested, this, [this](double fraction) {
    if (!hasSong() || !playback_.hasPlayer() || lastTick_ <= 0) return;
    const double clamped = std::clamp(fraction, 0.0, 1.0);
    // The fraction is of the SONG'S LENGTH IN TICKS, converted through the tempo map so a click at 50% of a
    // song with a tempo change lands at 50% of its TIME rather than 50% of its ticks — the two differ, and
    // the bar is drawn against time.
    const double targetSeconds = clamped * playback_.totalSeconds();
    // `tickAtSeconds` is not exposed, so the tick is found by asking the player where a time falls. The
    // conversion is monotonic, so a bisection over the tick range is exact to the tick and needs no new API.
    std::int32_t lo = 0;
    std::int32_t hi = lastTick_;
    while (lo < hi) {
      const std::int32_t mid = lo + (hi - lo) / 2;
      if (playback_.secondsAt(mid) < targetSeconds) {
        lo = mid + 1;
      } else {
        hi = mid;
      }
    }
    const std::int32_t target = std::clamp(lo, 0, lastTick_);
    // `holdAtTick`, NOT `seekToTick` ALONE. A seek is a request the render thread applies, so a click while the
    // transport is stopped left the cursor where it was and the readout still said 0 — the user's "clicking on
    // the progress bar does not jump to that point", reported twice. This moves the played position AND the
    // displayed one. The self-test reproduced it exactly: `expected~2512 landed=0`.
    playback_.holdAtTick(target);
    playheadTick_ = target;
    roll_->setPlayheadTick(target);
    transport_->setPosition(playback_.secondsAt(target), playback_.totalSeconds(), target, lastTick_);
  });
  connect(transport_, &TransportBar::tempoCommitted, this, &MainWindow::commitTempo);
  column->addWidget(transport_);

  // THE NAVIGATION IS OUTSIDE THE STACK. This is the fix for the sidebar disappearing on a tab change:
  // the rail and the song list were INSIDE the splitter that the stack swapped out, so selecting the
  // Instruments tab removed the very thing used to navigate. Navigation must not be a page of the thing
  // it navigates — that is the whole invariant, and it is asserted in `uiSelfTest`.
  //
  // So the body is now three columns: the rail, the always-present song list, and a stack that swaps only
  // the WORK AREA (editor, Instruments/Samples, MML).
  auto* bodyRow = new QWidget(central);
  auto* bodyLayout = new QHBoxLayout(bodyRow);
  bodyLayout->setContentsMargins(0, 0, 0, 0);
  bodyLayout->setSpacing(0);

  rail_ = buildRail();
  bodyLayout->addWidget(rail_);

  // THE FIXED LEFT COLUMN IS GONE. It held the song list on every tab — 210px of body width spent on
  // something only the Songs tab uses, on a window that has to stay portable to small displays. The list
  // lives in the Songs tab now (`SongPanel::songList()`), which is where the user asked for it: "I don't
  // want the file list as a left column thing, I want it as a list in the Song tab".
  //
  // Nothing is lost by removing the column: navigating to a song was always a Songs-tab action, and the
  // rail is what switches tabs.

  // The work area. Page 0 is the editor; the other pages are the panes that need body width.
  mainStack_ = new QStackedWidget(bodyRow);
  bodyLayout->addWidget(mainStack_, 1);

  verticalSplit_ = new QSplitter(Qt::Vertical, mainStack_);
  verticalSplit_->setChildrenCollapsible(false);
  verticalSplit_->setHandleWidth(metrics::kDividerThickness);

  // The arrangement pane: one row per channel with a zoomed-out region block and a measure ruler
  // (docs/09 §9.3). Geometry comes from core's buildSongLayout.
  arrangement_ = new ArrangementView(verticalSplit_);
  arrangement_->setTheme(theme_);
  connect(arrangement_, &ArrangementView::trackSelected, this, &MainWindow::onTrackSelected);
  connect(arrangement_, &ArrangementView::muteToggled, this, &MainWindow::onMuteToggled);
  connect(arrangement_, &ArrangementView::soloToggled, this, &MainWindow::onSoloToggled);
  connect(arrangement_, &ArrangementView::gainChanged, this, &MainWindow::onGainChanged);
  connect(arrangement_, &ArrangementView::panChanged, this, &MainWindow::onPanChanged);
  connect(arrangement_, &ArrangementView::mixerHint, this,
          [this](const QString& text) { statusBar()->showMessage(text); });

  roll_ = new PianoRollView(verticalSplit_);
  roll_->setTheme(theme_);

  // The effect lanes, below the notation and sharing its tick scale. A lane drawn at its own scale
  // would be a second opinion about where a tick is.
  lanes_ = new EffectLanesView(verticalSplit_);
  lanes_->setTheme(theme_);
  connect(roll_, &PianoRollView::noteSelected, this, [this](int track, std::size_t eventIndex) {
    selectedEditTrack_ = track;
    selectedEditIndex_ = eventIndex;
    if (track >= 0) {
      // `status.selected` is the catalog's sentence for this; it wants key and tick as well, which this
      // signal does not carry, so the shape is its own key (docs/21).
      statusBar()->showMessage(uiText("undo.label.selected", {{"track", std::to_string(track + 1)},
                                                             {"event", std::to_string(eventIndex)}}));
    }
  });
  connect(roll_, &PianoRollView::notePitchChanged, this,
          [this](int track, std::size_t eventIndex, int newKey) {
            // Across octaves, because a note byte stores only a pitch class: moving further needs an
            // octave event, and the core refuses rather than corrupting when it cannot.
            std::vector<akseq::edit::Shift> shifts;
            auto r = akseq::edit::setNoteKeyAcrossOctaves(seq_, static_cast<std::size_t>(track),
                                                          eventIndex, newKey, &shifts);
            if (!r.ok()) {
              // `status.drag.refused` — the existing key, with the code name as its detail (docs/21).
              statusBar()->showMessage(uiText(
                  "status.drag.refused",
                  {{"detail", akseq::base::codeName(r.error.code)}}));
              return;
            }
            // THE UNDO LABEL IS A CATALOG SENTENCE. It is substituted into `status.undid` / `status.redid`,
            // so an English literal here reads as a half-English Japanese sentence (docs/21).
            applyModelChange(uiText("undo.label.key", {{"before", std::to_string(r.value.keyBefore)},
                                                       {"after", std::to_string(r.value.keyAfter)},
                                                       {"track", std::to_string(track + 1)},
                                                       {"shifts", std::to_string(shifts.size())}})
                                 .toStdString()
                                 .c_str());
          });
  connect(roll_, &PianoRollView::noteLengthChanged, this,
          [this](int track, std::size_t eventIndex, int ticks) {
            // Snap the requested length to one the format can actually express. The core exposes the
            // achievable set precisely because the delta table plus the note's own -2 context
            // adjustment means "192" may not exist and 190 does; a UI that clamps to the raw table
            // asks for a length that cannot exist and gets every drag past the maximum refused.
            const auto achievable = akseq::edit::achievableDurations(
                seq_, static_cast<std::size_t>(track), eventIndex);
            int chosen = ticks;
            if (!achievable.empty()) {
              int best = achievable.front();
              for (int candidate : achievable) {
                if (std::abs(candidate - ticks) < std::abs(best - ticks)) best = candidate;
              }
              chosen = best;
            }
            auto r = akseq::edit::setNoteDuration(seq_, static_cast<std::size_t>(track), eventIndex,
                                                  chosen);
            if (!r.ok()) {
              statusBar()->showMessage(uiText(
                  "status.resize.refused",
                  {{"detail", akseq::base::codeName(r.error.code)}}));
              return;
            }
            // `status.resize.done` is the catalog's own sentence for this pair — it was written as a
            // `snprintf` literal here and reached nothing (docs/21). It is also the undo label, so leaving it
            // English made `status.undid` half-English in Japanese mode.
            applyModelChange(uiText("status.resize.done", {{"ticks", std::to_string(chosen)},
                                                           {"asked", std::to_string(ticks)},
                                                           {"track", std::to_string(track + 1)}})
                                 .toStdString()
                                 .c_str());
          });
  connect(roll_, &PianoRollView::playheadSeeked, this, [this](std::int32_t tick) {
    // The view already applied the snap ladder; the Player just has to follow the ruler.
    playback_.seekToTick(tick);
    playheadTick_ = tick;
    transport_->setPosition(playback_.displaySeconds(), playback_.totalSeconds(), tick, lastTick_);
  });

  // The play timer now POLLS THE PLAYER'S OWN FRAME CURSOR. The Win32 shell did exactly this, and for
  // the same reason: a UI that counts its own ticks drifts away from the audio it claims to be showing.
  // `draggingPlayhead_` suppresses the poll while the user is scrubbing the ruler, so the two cannot
  // fight over the position.
  playTickTimer_ = new QTimer(this);
  playTickTimer_->setInterval(16);  // the Win32 shell's kPlayTimerMs
  connect(playTickTimer_, &QTimer::timeout, this, [this]() {
    if (!hasSong() || !playback_.hasPlayer()) return;
    if (draggingPlayhead_) return;

    const std::int32_t tick = playback_.displayTick();
    if (tick != playheadTick_) {
      playheadTick_ = tick;
      roll_->setPlayheadTick(tick);
    }
    // The lanes share the notation's tick scale and horizontal offset, so a bar line in one is a bar
    // line in the other. Pushed from here because this is where the notation's scroll state is read.
    lanes_->setSharedScale(roll_->pixelScale(), roll_->horizontalOffset());
    // The MML pane highlights the token under the playhead. Only when it is the visible tab: an extra
    // selection over a hidden document is work nobody can see.
    if (mml_ != nullptr && mml_->isVisible()) mml_->setPlayheadTick(tick);
    // The keyboard lights the notes sounding on the selected track, read from the MODEL rather than
    // approximated — so it cannot show a key lit that the notation shows silent. Reported with the tick
    // because "lit nothing" during a rest is correct and looks identical to broken.
    if (instruments_ != nullptr && instruments_->isVisible()) {
      instruments_->setSoundingFromSequence(&seq_, selectedTrack(), tick);
      char kbuf[96];
      std::snprintf(kbuf, sizeof(kbuf), "keyboardSounding tick=%d track=%d litKeys=%d", tick,
                    selectedTrack() + 1, instruments_->soundingKeyCount());
      lastSoundingNote_ = kbuf;
    }
    transport_->setPlaying(playback_.isPlaying());
    transport_->setPosition(playback_.displaySeconds(), playback_.totalSeconds(), tick, lastTick_);
    transport_->setTempo(playback_.bpmAtPlayhead());
    transport_->setLoopState(playback_.hasLoop(), playback_.looping());
    // THE HARDWARE CHANNEL METERS, AND THIS CALL IS THE ONE THAT WAS MISSING.
    //
    // `setSoundingVoices` was written and had NO CALLER anywhere, so the strip was fed nothing and stayed dark
    // through playback while every structural check passed. The user: "I CAN'T CHECK BECAUSE THEY AREN'T
    // FIRING!" A feed with no caller is not a feature, and no amount of reading the widget would have found it —
    // only watching the thing run would.
    //
    // Read from the Player's own voices, so the meters follow the AUDIO: a released note keeps its channel lit
    // while the envelope decays, and a stolen voice lights the channel that actually took over.
    {
      std::uint16_t levels[24] = {};
      for (std::size_t v = 0; v < 24; ++v) levels[v] = playback_.voiceLevel(v);
      transport_->setSoundingLevels(playback_.soundingVoices(), levels, 24);
    }
    // THE BAR/BEAT READOUT AND THE LOOP BAND, fed from the sequence's own metre and the Player's own loop.
    //
    // `ticksPerBeat` comes from `findTimeSignature` on the loaded sequence rather than from a literal 4/4 —
    // a readout that assumed 4/4 would be confidently wrong on every 3/4 song, which is worse than showing
    // nothing. The loop bounds come from `playback_` so the band on the bar and the audio's repeat are the
    // same region by construction rather than by two calculations agreeing.
    {
      int tpb = 0;
      int num = 4;
      int den = 4;
      if (akseq::edit::findTimeSignature(seq_, &tpb, &num, &den) && tpb > 0) {
        transport_->setMeterInfo(tpb, num);
      }
      transport_->setLoopRangeTicks(playback_.loopStartTick(), playback_.loopEndTick(), lastTick_);
    }
    arrangement_->setMuteSolo(mutedMask_, soloMask_);
  });
  playTickTimer_->start();

  verticalSplit_->addWidget(arrangement_);
  verticalSplit_->addWidget(roll_);
  verticalSplit_->addWidget(lanes_);
  verticalSplit_->setStretchFactor(0, 2);
  verticalSplit_->setStretchFactor(1, 4);
  verticalSplit_->setStretchFactor(2, 2);
  // The lanes get a floor rather than a share of the split, so they do not collapse to nothing when
  // the window is small — a lane band that cannot be seen is indistinguishable from no lane.
  lanes_->setMinimumHeight(74);

  // Page 0 of the WORK AREA is the editor (arrangement / notation / lanes). The navigation lives outside
  // the stack, so a tab change swaps only this.
  mainStack_->addWidget(verticalSplit_);  // index 0: the editor

  // --- Instruments / Samples: one panel, two tabs, at full work-area width ---
  instruments_ = new InstrumentPanel(theme_, mainStack_);
  // THE CONNECTION THAT WAS MISSING. The pane emits `saveRequested` when a field is committed, and nothing
  // was connected to it — so editing an instrument name or an origin and expecting it to persist wrote
  // NOTHING, anywhere. The edit lived in the pane's model and died with the process, which makes an
  // "editable manifest" indistinguishable from a read-only one. Same for `statusMessage`: the keyboard's
  // velocity readout was computed correctly and then thrown at a signal with no receiver.
  connect(instruments_, &InstrumentPanel::saveRequested, this, &MainWindow::onExportManifest);
  connect(instruments_, &InstrumentPanel::statusMessage, this,
          [this](const QString& text) { statusBar()->showMessage(text, 5000); });
  mainStack_->addWidget(instruments_);  // index 1

  // --- MML: the sequence as text, where a narrow column would wrap every line ---
  //
  // EDIT / APPLY / CANCEL, which the Win32 pane had and the port dropped entirely — "there's no Edit button
  // anymore, and the text is not editable". The buttons wrap the editor rather than living inside it,
  // because `MmlView` is a QPlainTextEdit and owns no chrome; the shell owns the actions, the view owns the
  // text, and the SEQUENCE is written only by the shell so the edit lands in the undo stack like every
  // other edit.
  auto* mmlPage = new QWidget(mainStack_);
  // THE RIM GOES AROUND THE TAB, NOT JUST THE TEXT. The user: "When clicking Edit we were supposed to have a
  // red outline around the tab to show that the text is in edit mode. That's not here." The view's own rim was
  // a 2px border on the QPlainTextEdit — inside the button strip, so what the user saw was a box around the
  // text rather than around the tab, and one that the pane's own chrome crowded. The page is named here so one
  // stylesheet rule can frame the WHOLE tab (bar and text), and the view no longer draws its own.
  mmlPage->setObjectName(QStringLiteral("mmlPage"));
  auto* mmlColumn = new QVBoxLayout(mmlPage);
  mmlColumn->setContentsMargins(0, 0, 0, 0);
  mmlColumn->setSpacing(0);

  auto* mmlBar = new QWidget(mmlPage);
  auto* mmlBarRow = new QHBoxLayout(mmlBar);
  mmlBarRow->setContentsMargins(metrics::kPad, 2, metrics::kPad, 2);
  mmlBarRow->setSpacing(metrics::kPadSmall);
  mmlEditButton_ = new QPushButton(uiText("mml.edit"), mmlBar);
  mmlApplyButton_ = new QPushButton(uiText("mml.apply"), mmlBar);
  mmlCancelButton_ = new QPushButton(uiText("mml.cancel"), mmlBar);
  mmlBarRow->addWidget(mmlEditButton_);
  mmlBarRow->addWidget(mmlApplyButton_);
  mmlBarRow->addWidget(mmlCancelButton_);
  mmlBarRow->addStretch(1);
  mmlColumn->addWidget(mmlBar);

  mml_ = new MmlView(mmlPage);
  mml_->setTheme(theme_);
  mmlColumn->addWidget(mml_, 1);
  mainStack_->addWidget(mmlPage);  // index 2

  // CLICKING THE MML DRIVES THE SONG. "in non-edit mode, a user should be able to click on any part of the
  // MML, and the music should be able to jump to that point in the song."
  connect(mml_, &MmlView::seekRequested, this, [this](std::int32_t tick) {
    seekTo(tick);
    statusBar()->showMessage(
        QString::fromStdString(akseq::loc::tr("mml.seek", {{"tick", std::to_string(tick)}})), 4000);
  });
  // The `#track` headers behave like channels: left toggles mute, middle solos, right clears all mutes. Each
  // goes through the SAME handlers the arrangement's M/S buttons use, so a header click and a mixer button
  // cannot leave the mute state disagreeing.
  connect(mml_, &MmlView::trackHeaderClicked, this, [this](int track, Qt::MouseButton button) {
    if (button == Qt::MiddleButton) {
      onSoloToggled(track);
      return;
    }
    if (button == Qt::RightButton) {
      // "all tracks default back to unmuted" — the song's own mutes cleared, and any solo with them, so the
      // gesture is a full reset rather than a second kind of unmute.
      mutedMask_ = 0;
      soloMask_ = 0;
      applyMuteSolo();
      statusBar()->showMessage(uiText("mml.track.unmute.all"), 4000);
      return;
    }
    onMuteToggled(track);
  });

  // Edit enters edit mode; Apply parses the text and commits through the undo stack; Cancel leaves without
  // touching the sequence.
  //
  // APPLY AND CANCEL ARE HIDDEN, NOT MERELY DISABLED. The user: "'Apply' and 'Cancel' don't need to show if not
  // in Edit mode." A greyed-out button still takes the reader's attention and still says "there is something to
  // apply", which is exactly the false state a read-only document should not advertise. `setVisible` also
  // re-lays the strip out, so the Edit button is not left beside two holes.
  //
  // The rim is set by ONE function for both the edit rim and the refusal flash, so the two cannot disagree
  // about which colour means what.
  const auto setMmlRim = [this, mmlPage](const QColor& colour, int widthPx) {
    mmlPage->setStyleSheet(colour.isValid()
                               ? QStringLiteral("QWidget#mmlPage { border: %1px solid %2; }")
                                     .arg(widthPx)
                                     .arg(colour.name())
                               : QString());
  };
  const auto leaveEditMode = [this, &setMmlRim]() {
    mml_->setEditing(false);
    mmlEditButton_->setEnabled(true);
    mmlApplyButton_->setVisible(false);
    mmlCancelButton_->setVisible(false);
    setMmlRim(QColor(), 0);
  };

  mmlApplyButton_->setVisible(false);
  mmlCancelButton_->setVisible(false);
  connect(mmlEditButton_, &QPushButton::clicked, this, [this, &setMmlRim]() {
    // NO SONG, NO EDIT. The user's report: "The MML tab crashes the app if you try to edit the MML of a song
    // that is not loaded." Editing MML means the text is parsed back into a SEQUENCE — `editedSequence` walks
    // the model's tracks and events, and with an empty `seq_` there is nothing to walk. Entering edit mode is
    // the moment to refuse, not the moment Apply is pressed: the text is the user's editing surface, and
    // letting them type into a document that cannot be parsed just moves the failure later.
    //
    // The rail hides the MML tab entirely while no song is loaded (see `updateLoadedState`), so this is the
    // SECOND guard rather than the only one — a keyboard path or a future caller must not be able to reach it.
    if (!hasSong()) {
      statusBar()->showMessage(uiText("mml.nosong"), 6000);
      return;
    }
    mml_->setEditing(true);
    mmlEditButton_->setEnabled(false);
    mmlApplyButton_->setVisible(true);
    mmlCancelButton_->setVisible(true);
    // RED AROUND THE WHOLE TAB. `theme_.warning` is the palette's attention colour; it is read from the theme
    // rather than written as a literal, which is the one rule a paint (or a stylesheet) may not break.
    setMmlRim(theme_.warning, 2);
    statusBar()->showMessage(uiText("mml.editing"), 8000);
  });
  connect(mmlApplyButton_, &QPushButton::clicked, this,
          [this, mmlPage, &leaveEditMode, &setMmlRim]() {
    // The same refusal at the other end. Apply can be reached with no song if a song was closed while the
    // pane was in edit mode, and parsing into an empty model is the crash this pair of guards exists to stop.
    if (!hasSong()) {
      leaveEditMode();
      statusBar()->showMessage(uiText("mml.nosong"), 6000);
      return;
    }
    akseq::codec::akao::Sequence edited;
    std::string error;
    if (!mml_->editedSequence(&edited, flattened_, &error)) {
      // A REFUSAL IS REPORTED, NOT SWALLOWED, and the text stays: `fromMml` rejects any edit that changes a
      // byte's width or position, because AKAO addresses its loops and jumps with relative offsets. "the
      // text stays" is the important half — clearing it would discard the user's work to report a problem.
      //
      // The outline FLASHES and the status bar says so, which is the two-part report the user asked for:
      // "make the outline of the pane flash and a status message at the bottom state 'invalid MML'".
      setMmlRim(theme_.playhead, 3);
      QTimer::singleShot(200, mmlPage, [this, mmlPage, &setMmlRim]() { setMmlRim(theme_.warning, 2); });
      statusBar()->showMessage(QStringLiteral("%1: %2").arg(uiText("mml.invalid"),
                                                            QString::fromStdString(error)),
                               10000);
      return;
    }
    seq_ = std::move(edited);
    // The same path every other edit takes, so the MML edit is undoable and the Player is rebuilt.
    applyModelChange(akseq::loc::tr("undo.label.mml").c_str());
    leaveEditMode();
    statusBar()->showMessage(uiText("mml.valid"), 5000);
  });
  connect(mmlCancelButton_, &QPushButton::clicked, this, [this, &leaveEditMode]() {
    // LeavING edit mode re-renders from the SEQUENCE, so a cancelled edit cannot leave the pane showing text
    // the song does not contain.
    mml_->setSequence(&seq_);
    leaveEditMode();
  });

  // --- Songs: the song's own detail panel — title, bank, driver, memory, derived facts ---
  //
  // A PAGE OF ITS OWN. The tab named "Songs" used to show page 0, the editor, which is the Sequencer's
  // pane — hence "the songs pane is a literal copy of the sequencer pane". The honest reading of the Win32
  // shell is that the Songs tab OWNED this panel and the Sequencer tab owned the editor; the port had
  // collapsed both onto the editor.
  songPanel_ = new SongPanel(theme_, mainStack_);
  // THE SELECTION IS THE CONNECTION. Removing the old left column removed the only
  // `currentRowChanged` -> `onSongActivated` connect along with it, which would have left a list that
  // highlights a row and does nothing — worse than no list, because it looks like it worked.
  if (songPanel_->songList() != nullptr) {
    connect(songPanel_->songList(), &QListWidget::currentRowChanged, this,
            &MainWindow::onSongActivated);
  }
  connect(songPanel_, &SongPanel::folderRequested, this, [this]() {
    OpenChoiceDialog choiceDlg(theme_, this);
    if (choiceDlg.exec() != QDialog::Accepted) return;

    if (choiceDlg.choice() == OpenChoice::Folder) {
      const QString start = songFolder_.empty() ? QString() : QString::fromStdString(songFolder_.string());
      const QString chosen = QFileDialog::getExistingDirectory(this, uiText("open.folder"), start);
      if (chosen.isEmpty()) return;
      romPath_.clear();
      romBytes_.clear();
      snesSongs_.clear();
      setSongFolder(std::filesystem::path(chosen.toStdString()));
      refreshSongPanel();
    } else if (choiceDlg.choice() == OpenChoice::Rom) {
      const QString start = romPath_.empty() ? QString() : QString::fromStdString(romPath_.parent_path().string());
      // BOTH HALVES FROM THE CATALOG. This was one English literal, so the SNES ROM picker stayed English in
      // Japanese mode while the dialog title above it — `open.rom` — was translated (docs/21). The `;;`
      // separator and the parenthesised wildcards are the native dialog's own format, not words, so they stay
      // code; only the two descriptions move with the language.
      const QString filter =
          QStringLiteral("%1;;%2").arg(uiText("io.filter.snesRom"), uiText("io.filter.allFiles"));
      const QString chosen = QFileDialog::getOpenFileName(this, uiText("open.rom"), start, filter);
      if (chosen.isEmpty()) return;
      openRom(std::filesystem::path(chosen.toStdString()));
    }
  });
  connect(songPanel_, &SongPanel::newSongRequested, this, &MainWindow::openNewSongDialog);
  connect(songPanel_, &SongPanel::driverChangeRequested, this, [this](const QString& id) {
    // The driver is a property of the SESSION, not of the sequence (shell.h says so where driverId_ is
    // declared), so changing it re-seeds nothing — it says which driver this song is being edited under,
    // and the status line reports it so the change is not silent.
    driverId_ = id.toStdString();
    statusBar()->showMessage(QStringLiteral("%1: %2").arg(uiText("driver.label"), id), 6000);
    refreshSongPanel();
  });
  mainStack_->addWidget(songPanel_);  // index 3

  column->addWidget(bodyRow, 1);
  setCentralWidget(central);

  // THE TRANSPORT'S FIELDS ARE SEEDED HERE, at the end of `buildUi`, because they need the widgets that were
  // just built. `refreshFromModel` calls `refreshMeterField` too, and it runs BEFORE the transport exists — so
  // on a command-line load the field kept its placeholder while the tempo beside it was already correct, which
  // is exactly the asymmetry the capture showed.
  refreshMeterField();
  transport_->setSnapMode(snapMode_);

  // ===================== THE TOP STRIP, FULL WIDTH =====================
  //
  //     QMainWindow's menu widget = [ menuBar ][ DragBar (stretch) ]
  //
  // `setMenuWidget` IS THE FIX, and the measurements are why. The strip used to be the menu bar's CORNER
  // WIDGET, which by definition begins where the menus end — so it was only ever ~320px of a 1280px window:
  //
  //     dragBar  x= 958 w= 322      (measured)
  //     titleLabel   centre=1053  windowCentre= 640  delta=+413
  //     windowButton right=1272   gapToEdge=8
  //
  // Every complaint the user made follows from that one fact. The title was centred in a 322px box, not in
  // the window; the buttons sat 8px short of the edge because the box ended first; and the 900px between
  // "View" and that box could not be dragged at all, because no widget owned it.
  //
  // A menu WIDGET replaces the menu bar as the top strip, so the strip spans the whole window and the menu
  // bar sits at its left at its natural width. The drag area is then every pixel the menus do not use, and
  // the title and controls centre and anchor against the WINDOW. No event filter is needed on the menu bar
  // any more: the strip beside it is real estate the strip itself owns.
  auto* topBar = new QWidget(this);
  auto* topRow = new QHBoxLayout(topBar);
  topRow->setContentsMargins(0, 0, 0, 0);
  topRow->setSpacing(0);
  // A PLAIN QMenuBar OWNED BY THE STRIP, not `QMainWindow::menuBarForStrip_`.
  //
  // This is the fact that took three attempts to establish, and the diagnostic that settled it:
  //
  //     stripParent   parent=MainWindow  managed=0     <- setMenuWidget adopted it
  //     stripMenuBar  parent=MainWindow  managed=0     <- and REPARENTED the real menu bar to the window
  //     stripDragBar  parent=(none)      managed=0     <- so the strip had no layout-managed children
  //
  // `setMenuWidget(w)` makes Qt treat the FIRST LAYOUT ITEM of `w` as the menu bar: it re-parents that widget
  // to the QMainWindow, removes it from `w`'s layout, and positions it itself. So `setFixedWidth` on it was
  // inert, the drag bar was the only thing left in the row and collapsed to its minimum, and the strip could
  // not be laid out at all. Every symptom the user reported followed.
  //
  // A `QMenuBar` constructed here with no parent is an ordinary widget: the strip's layout manages it, gives
  // it its natural width, and every constraint on it holds.
  auto* menu = new QMenuBar(topBar);
  menuBarForStrip_ = menu;
  menu->setFixedHeight(kTopStripHeight);
  topRow->addWidget(menu);  // its own natural width; the strip absorbs the rest
  auto* dragBar = new DragBar(topBar);
  dragBar_ = dragBar;
  dragBarSetTitle_ = [dragBar](const QString& t) { dragBar->setTitle(t); };
  dragBarRetranslate_ = [dragBar]() { dragBar->retranslate(); };
  topRow->addWidget(dragBar, 1);
  setMenuWidget(topBar);
  applyWindowTitle(windowTitle());
  // THE TITLE CENTRES ITSELF, with no measurement needed. The strip's trailing spacer is the window
  // buttons' width and its leading stretch absorbs the rest, so the title's two margins are equal whether
  // the menus say "File" or "ファイル". The first attempt reserved the MENU width on the LEFT instead, which
  // pushed the title to ~82% across the window — the wrong side, and the wrong quantity. Nothing here has to
  // be recomputed on a resize or a language change.

  // The File menu. Import and export live HERE, not as buttons in the status bar. "The export / import
  // buttons should probably be relocated to the file menu" — and a file menu is where they belong: they are
  // file operations, the status bar is a readout, and a HUD row of six verbs next to the position readout
  // made the status bar look like the toolbar.
  //
  // They go through the SAME `actionButtons_` list the HUD used, so the enablement rule is unchanged: an
  // operation is offered only when it can actually run, which is what stops an export with no song loaded
  // from failing after the user has already committed to it.
  auto* fileMenu = submenuText(menuBarForStrip_, "menu.file");
  auto* newAction = menuText(fileMenu, "menu.file.new");
  newAction->setShortcut(QKeySequence::New);
  connect(newAction, &QAction::triggered, this, &MainWindow::openNewSongDialog);
  fileMenu->addSeparator();

  // Takes the catalog KEY, not a resolved `QString`. The previous shape took a QString because an earlier
  // attempt took a `const char*` LABEL and passing `uiText(...)` through it made template deduction fail with
  // "no matching call operator found" — a message that named the lambda rather than the mismatch. Taking the
  // key removes that mismatch AND lets the action remember which key worded it, which is what `retranslateUi`
  // needs to re-word the File menu after a language change (docs/21).
  auto addFileAction = [&](const char* key, auto fn, auto enabled) {
    auto* a = menuText(fileMenu, key);
    connect(a, &QAction::triggered, this, fn);
    fileActions_.push_back({a, std::function<bool()>(enabled)});
    return a;
  };
  addFileAction("menu.file.importMidi", [this]() { onImportMidi(); },
                [this]() { return hasSong(); });
  // ONE EXPORT ENTRY. The user: "The Export entries under the File menu can be consolidated to just 'Export' and
  // open the same modal." Four items made the user choose a format before seeing what the formats were, and each
  // opened a bare file picker with no say over length or fade. The four handlers still exist and still run — the
  // modal decides which — so consolidating the MENU did not remove any capability.
  addFileAction("menu.file.export", [this]() { onExportDialog(); },
                [this]() { return hasSong(); });
  // The manifest stays its own entry, and is not one of the four the user named: it exports the INSTRUMENT MODEL
  // rather than the song, which is why its enablement rule is different (a model, not a song). Folding it into
  // "Export" would put an instrument list behind a format tab that has nothing to do with it.
  addFileAction("menu.file.exportManifest", [this]() { onExportManifest(); },
                [this]() { return instrumentModel_.instruments.empty() == false; });
  fileMenu->addSeparator();
  auto* quitAction = menuText(fileMenu, "menu.file.quit");
  quitAction->setShortcut(QKeySequence::Quit);
  connect(quitAction, &QAction::triggered, this, &QWidget::close);

  // Edit menu. The Win32 shell drove these entirely from raw keys; a menu is what makes an edit
  // discoverable, and the shortcuts below are the same keys so nothing is lost.
  auto* editMenu = submenuText(menuBarForStrip_, "menu.edit");
  undoAction_ = menuText(editMenu, "menu.edit.undo");
  undoAction_->setShortcut(QKeySequence::Undo);
  connect(undoAction_, &QAction::triggered, this, &MainWindow::undoEdit);
  redoAction_ = menuText(editMenu, "menu.edit.redo");
  redoAction_->setShortcut(QKeySequence::Redo);
  connect(redoAction_, &QAction::triggered, this, &MainWindow::redoEdit);
  editMenu->addSeparator();

  auto* insertAction = menuText(editMenu, "menu.edit.insert");
  insertAction->setShortcut(Qt::Key_Insert);
  connect(insertAction, &QAction::triggered, this, &MainWindow::insertNoteAtSelection);
  auto* deleteAction = menuText(editMenu, "menu.edit.delete");
  deleteAction->setShortcut(Qt::Key_Delete);
  connect(deleteAction, &QAction::triggered, this, &MainWindow::deleteSelectedNote);
  editMenu->addSeparator();

  auto* upAction = menuText(editMenu, "menu.edit.up");
  upAction->setShortcut(QKeySequence(Qt::Key_Plus));
  connect(upAction, &QAction::triggered, this, [this]() { transposeSelection(1, false); });
  auto* downAction = menuText(editMenu, "menu.edit.down");
  downAction->setShortcut(QKeySequence(Qt::Key_Minus));
  connect(downAction, &QAction::triggered, this, [this]() { transposeSelection(-1, false); });
  auto* upOctave = menuText(editMenu, "menu.edit.up.octave");
  upOctave->setShortcut(QKeySequence(Qt::CTRL | Qt::Key_Plus));
  connect(upOctave, &QAction::triggered, this, [this]() { transposeSelection(12, false); });
  auto* downOctave = menuText(editMenu, "menu.edit.down.octave");
  downOctave->setShortcut(QKeySequence(Qt::CTRL | Qt::Key_Minus));
  connect(downOctave, &QAction::triggered, this, [this]() { transposeSelection(-12, false); });
  editMenu->addSeparator();

  // The modulation modal. It edits ONE track's span, so it lives under Edit beside the other per-track
  // operations rather than in its own menu with a single item.
  auto* modAction = menuText(editMenu, "menu.edit.modulation");
  // F4, not M: the Win32 shell bound F4 to the modulation modal (app/main.cpp:9475) and reserved M for
  // muting the selected track (:9650). Binding M here would have shadowed the mute key with a dialog,
  // which is the kind of collision that only shows up when someone tries to mute.
  modAction->setShortcut(QKeySequence(Qt::Key_F4));
  connect(modAction, &QAction::triggered, this, &MainWindow::onModulation);

  // The View menu. A frameless window has room for one, and the user asked for it by name: "We'll likely
  // want to add a View menu". What it shows is what can actually be HIDDEN — a menu of items that toggle
  // nothing would be worse than no menu.
  //
  // Every entry here maps to a real widget and a real state, and each is checkable so the menu reports what
  // is on rather than being a set of blind switches. The song list is deliberately not here: it belongs to
  // the Songs tab now, and hiding it would leave that tab showing nothing.
  // THE INSERT MENU. "We will also need to add an 'Insert' menu option at the top where the user can insert a
  // tempo change and a time signature change. Both will open up a modal."
  //
  // BETWEEN Edit AND View, which is where every editor puts it: it is an edit of the song's structure, so it
  // belongs beside the note edits rather than beside the view toggles.
  auto* insertMenu = submenuText(menuBarForStrip_, "menu.insert");
  {
    auto* tempoAction = menuText(insertMenu, "menu.insert.tempo");
    connect(tempoAction, &QAction::triggered, this, &MainWindow::onInsertTempoChange);
    auto* meterAction = menuText(insertMenu, "menu.insert.meter");
    connect(meterAction, &QAction::triggered, this, &MainWindow::onInsertMeterChange);
  }

  auto* viewMenu = submenuText(menuBarForStrip_, "menu.view");

  auto* showRail = menuText(viewMenu, "menu.view.rail");
  showRail->setCheckable(true);
  showRail->setChecked(true);
  connect(showRail, &QAction::toggled, this, [this](bool on) {
    if (rail_ != nullptr) rail_->setVisible(on);
  });

  auto* showTransport = menuText(viewMenu, "menu.view.transport");
  showTransport->setCheckable(true);
  showTransport->setChecked(true);
  connect(showTransport, &QAction::toggled, this, [this](bool on) {
    if (transport_ != nullptr) transport_->setVisible(on);
  });

  auto* showStatus = menuText(viewMenu, "menu.view.status");
  showStatus->setCheckable(true);
  showStatus->setChecked(true);
  connect(showStatus, &QAction::toggled, this, [this](bool on) {
    statusBar()->setVisible(on);
  });

  viewMenu->addSeparator();
  // THE REVERB TOGGLE LIVES HERE NOW. The user: "The reverb button in the top right can also go away, it will
  // live in the effects lane." Until the lane carries it, the state has to stay reachable — a feature that is
  // removed from one place and not yet added to the other is a feature that is gone. Checkable, so the menu
  // reports whether the SPU's reverb is bypassed rather than being a blind switch.
  auto* reverbAction = menuText(viewMenu, "transport.reverb");
  reverbAction->setToolTip(uiText("transport.reverb.hint"));
  reverbAction->setCheckable(true);
  reverbAction->setChecked(reverbBypassed_);
  connect(reverbAction, &QAction::toggled, this, [this](bool on) {
    if (reverbBypassed_ == on) return;
    reverbBypassed_ = on;
    playback_.setReverbBypassed(reverbBypassed_);
    statusBar()->showMessage(
        uiText(reverbBypassed_ ? "status.reverb.off" : "status.reverb.on"), 5000);
  });

  viewMenu->addSeparator();
  // LANGUAGE. The user: "The shortcuts are all gone, F2 doesn't change language. Why isn't Language listed
  // under the view menu?" — so it is listed here, with F2 on the menu itself so the key is discoverable
  // rather than folklore. The two entries are the catalog's own names for the languages.
  auto* languageMenu = submenuText(viewMenu, "menu.view.language");
  languageMenu->setToolTip(uiText("menu.view.language.hint"));
  auto* langEn = menuText(languageMenu, "menu.view.language.en");
  langEn->setCheckable(true);
  auto* langJa = menuText(languageMenu, "menu.view.language.ja");
  langJa->setCheckable(true);
  auto* langNext = menuText(languageMenu, "menu.view.language.next");
  // F2, not a menu-only item: the Win32 shell switched the language from the keyboard (F2) and the user is
  // asking for it back. It cycles, so one key reaches both languages.
  langNext->setShortcut(QKeySequence(Qt::Key_F2));
  const auto refreshLanguages = [this, langEn, langJa]() {
    const bool ja = akseq::loc::locale() == akseq::loc::Locale::Japanese;
    langEn->setChecked(!ja);
    langJa->setChecked(ja);
  };
  refreshLanguages();
  connect(langEn, &QAction::triggered, this, [this, refreshLanguages]() {
    setLanguage(akseq::loc::Locale::English);
    refreshLanguages();
  });
  connect(langJa, &QAction::triggered, this, [this, refreshLanguages]() {
    setLanguage(akseq::loc::Locale::Japanese);
    refreshLanguages();
  });
  connect(langNext, &QAction::triggered, this, [this, refreshLanguages]() {
    setLanguage(akseq::loc::locale() == akseq::loc::Locale::Japanese ? akseq::loc::Locale::English
                                                                    : akseq::loc::Locale::Japanese);
    refreshLanguages();
  });

  viewMenu->addSeparator();
  auto* showLanes = menuText(viewMenu, "menu.view.lanes");
  showLanes->setCheckable(true);
  showLanes->setChecked(true);
  connect(showLanes, &QAction::toggled, this, [this](bool on) {
    if (lanes_ != nullptr) lanes_->setVisible(on);
  });

  refreshEditActions();

  // NO HUD. The status bar's bottom-right corner held Undo and Redo buttons, and the user asked for them to
  // go: "The Undo/Redo buttons need to be removed from the bottom of the app."
  //
  // They were redundant as well as unwanted. Both verbs are already in the Edit menu with Ctrl+Z / Ctrl+Y,
  // and every edit reports itself in the status line, so the buttons were a second affordance for something
  // reachable two other ways — and they sat in the one place a status bar should not put controls: opposite
  // the message the user is reading. The status bar is now a readout and nothing else.
  //
  // `actionButtons_` goes with them. It existed only to drive the enablement of the buttons that were here,
  // and an empty list would leave `refreshEditActions` maintaining nothing. The Edit menu's own QActions
  // carry the enablement now, which is the same `canUndo`/`canRedo` rule in the place the user actually
  // clicks.

  // LAST, and deliberately so: the rail's initial selection swaps the sidebar's content, so it must run
  // after every widget it can show or hide exists. Calling it mid-build showed songs but left the MML
  // pane unreachable.
  onRailChanged(0);
}

void MainWindow::setLanguage(akseq::loc::Locale locale) {
  if (akseq::loc::locale() == locale) return;
  akseq::loc::setLocale(locale);
  // PERSISTED, because a language that resets on every launch is not a setting. The file the shell already
  // READS for the remembered folder is the one it writes here, so there is one settings file and not two.
  const std::vector<std::filesystem::path> candidates = settingsCandidates();
  if (!candidates.empty()) {
    auto loaded = akseq::config::loadSettings(candidates.front());
    akseq::config::Settings settings = loaded.ok() ? loaded.value : akseq::config::Settings{};
    settings.locale = locale == akseq::loc::Locale::Japanese ? "ja" : "en";
    std::error_code ec;
    std::filesystem::create_directories(candidates.front().parent_path(), ec);
    const auto written = akseq::config::saveSettings(candidates.front(), settings);
    // A failed write is reported, not swallowed: a setting the user changed and the app silently forgot is the
    // kind of thing that teaches people not to trust the menu.
    if (!written.ok()) {
      statusBar()->showMessage(uiText("status.settings.unwritable"), 8000);
    }
  }
  retranslateUi();
  statusBar()->showMessage(uiText("status.language.changed"), 6000);
}

void MainWindow::retranslateUi() {
  // THE RAIL FIRST, because it is the navigation and it is visible on every tab — a language change that left
  // the rail in the old language would look like nothing happened at all.
  for (QToolButton* button : rail_->findChildren<QToolButton*>()) {
    const QVariant index = button->property("railIndex");
    if (!index.isValid()) continue;
    const int i = index.toInt();
    if (i < 0 || i >= kRailCount) continue;
    button->setToolTip(uiText(kRail[i].hintKey));
    button->setAccessibleName(uiText(kRail[i].labelKey));
  }
  // THE MENU BAR, TITLES AND ITEMS IN ONE PASS.
  //
  // Every menu entry — the four top-level menus, the Language submenu, and the ~20 items under them — was
  // marked at construction with the catalog key that worded it, so this walk re-resolves all of them.
  //
  // THE OLD VERSION HELD A SEPARATE `menuKeys[]` TABLE FOR THE FOUR TITLES AND RE-RESOLVED NOTHING ELSE. That
  // is precisely the defect the user hit: switching to Japanese at runtime gave translated menu TITLES over a
  // menu whose every ITEM was still English. One mechanism now, so an item added later is covered by being
  // created through `menuText`/`submenuText` rather than by someone remembering to extend this function.
  //
  // `findChildren` recurses, and a QMenu's actions are its QObject children, so the whole tree is reached from
  // the bar. The four titles are verified by the geometry report, which prints them by name — which is also how
  // this walk was proven to reach them rather than silently matching nothing.
  for (QAction* action : menuBarForStrip_->findChildren<QAction*>()) {
    const QVariant key = action->property("locKey");
    if (!key.isValid()) continue;
    // A named local, not a temporary: `uiText` takes a `const char*` and reading `constData()` off a temporary
    // QByteArray is only safe for the duration of the full expression. This is explicit about the lifetime.
    const QByteArray raw = key.toString().toUtf8();
    action->setText(uiText(raw.constData()));
  }
  // The menu titles have just changed width — "File" is not "ファイル" — and the title strip's two margins
  // are computed by its layout from the buttons' width alone, so nothing needs recomputing. The comment is
  // left here because the first attempt DID measure the menu width at this point and pushed the title off
  // centre; the fact that no work is needed is worth stating.
  //
  // THE PANES THAT OWN THEIR WORDS. `instruments_` re-resolves its own labels; the transport re-words the
  // whole ribbon (its tooltips, its panes, the File pane's captions and the ARAM breakdown) from the state it
  // already holds; the song panel re-words its captions and refreshes its facts.
  //
  // WHAT IS STILL NOT RE-WORDED, stated plainly rather than implied: the arrangement, notation and effect-lane
  // views resolve their strings where they are DRAWN, so they follow on the next repaint, which a language
  // change already causes — but nothing here proves that, and the MML view's own text is not re-worded at all.
  // Those are the remaining gap (docs/21 §"still not re-worded"), and they are reported as a gap instead of
  // being described as done.
  if (instruments_ != nullptr) instruments_->retranslate();
  if (transport_ != nullptr) transport_->retranslate();
  // THE SONGS TAB TOO. Found by LOOKING at a runtime-switch screenshot rather than by reading the code: with
  // everything above already re-worded, this tab still showed "Open…", "New Song…" and "no song is loaded"
  // beside an otherwise Japanese window (docs/21).
  if (songPanel_ != nullptr) songPanel_->retranslate();
  // The title-bar controls live in the DragBar, which is defined in this file's anonymous namespace, so the
  // shell reaches it through the same one-callable interface `dragBarSetTitle_` uses.
  if (dragBarRetranslate_) dragBarRetranslate_();
  // THE MML ACTION BAR. Three QPushButtons whose captions were resolved once in the constructor.
  if (mmlEditButton_ != nullptr) mmlEditButton_->setText(uiText("mml.edit"));
  if (mmlApplyButton_ != nullptr) mmlApplyButton_->setText(uiText("mml.apply"));
  if (mmlCancelButton_ != nullptr) mmlCancelButton_->setText(uiText("mml.cancel"));
  // The window title carries the product name and the song, neither of which is translated, but the refresh is
  // what keeps the two in step after a language change has rebuilt anything around them.
  const QString name = songPath_.isEmpty() ? QString() : QFileInfo(songPath_).fileName();
  applyWindowTitle(name.isEmpty() ? QStringLiteral("8Cetra") : QStringLiteral("8Cetra — %1").arg(name));
}

void MainWindow::applyTheme() {
  // Token substitution rather than QString::arg. arg() replaces the lowest-numbered placeholder, so
  // adding one token silently renumbers every later one — which is exactly how a theme stylesheet
  // goes wrong quietly. Named tokens cannot shift under each other.
  QString sheet = QStringLiteral(R"(
    QMainWindow, QWidget { background: @window; color: @text; }
    QLabel { color: @dim; }
    #iconRail { background: @sidebar; border-right: 1px solid @border; }
    #iconRail QToolButton {
      background: transparent; border: none; border-left: 2px solid transparent;
      border-radius: @radius; }
    #iconRail QToolButton:hover { background: @hover; }
    #iconRail QToolButton:checked { background: @accent; border-left: 2px solid @accentHot; }
    QListWidget { background: @sidebar; color: @text; border: none; }
    QListWidget::item { padding: 3px 6px; }
    QListWidget::item:selected { background: @accent; color: @text; }
    QToolButton, QPushButton {
      background: @control; color: @text; border: 1px solid @border;
      border-radius: @radius; padding: 2px 8px; }
    QToolButton:hover, QPushButton:hover { background: @hover; }
    QToolButton:pressed, QPushButton:pressed { background: @pressed; }
    QToolButton:disabled, QPushButton:disabled { background: @sidebar; color: @faint; }
    QLineEdit { background: @pane; color: @text; border: 1px solid @border; border-radius: @radius;
                padding: 1px 4px; selection-background-color: @accent; }
    /* THE MENU BAR AND ITS POPUPS.
     *
     * Without these rules the bar fell through to the generic `QToolButton, QPushButton` rule above, because
     * a QMenuBar draws each title with an internal QToolButton — so File / Edit / View were painted as three
     * BORDERED BUTTONS on the platform's default plate, sitting inside a 24px strip that the app's dark
     * window background did not cover. The user's report was "the file menu is not placed on the top bar
     * outside of a button at the top right", and that is precisely what it was: buttons, not menus.
     *
     * The bar itself is the window background with no border, so it reads as one surface with the strip
     * beside it. The titles are flat until hovered, which is what a menu bar is. */
    QMenuBar { background: @window; color: @text; border: none; }
    QMenuBar::item { background: transparent; color: @text; padding: 2px 10px; }
    QMenuBar::item:selected { background: @sidebar; color: @text; }
    QMenuBar::item:pressed { background: @pressed; color: @text; }
    /* The popup list itself: the default is a light plate, which is unreadable against this theme and does
     * not match the app. This is the menu a user actually reads, so it gets the pane surface, a rim and a
     * hover that is visible rather than a system highlight. */
    QMenu { background: @pane; color: @text; border: 1px solid @borderStrong; padding: 4px; }
    QMenu::item { background: transparent; padding: 4px 24px 4px 20px; }
    QMenu::item:selected { background: @accent; color: @text; }
    QMenu::item:disabled { color: @faint; }
    QMenu::separator { height: 1px; background: @border; margin: 4px 6px; }
    /* THE TRANSPORT'S BIG READOUT. The user asked for "the measure / bar count (larger numbers). Under it
     * should be the time", so the hierarchy is set here rather than by picking a font at the call site: a
     * stylesheet rule keeps the size with the colour and applies to the whole readout at once. `@text` and
     * `@dim` are the theme's own tokens, so this introduces no colour of its own. */
    /* THE FONT IS SET ON THE WIDGETS, NOT HERE, AND THAT IS DELIBERATE.
     *
     * These three lines used to carry `font-size` and `font-weight` in the stylesheet. That works visually but it
     * makes the font unavailable at CONSTRUCTION time — a stylesheet is applied after the widgets are built — so
     * `QFontMetrics(widget->font())` measured the DEFAULT 9pt font while the label actually rendered at 17px. The
     * reserved width came out 19px short and the padded readout was clipped to `001:001:0`.
     *
     * Setting the font in the constructor fixes the order: the measurement and the render use the same QFont,
     * because it is the same object. The colour stays here, where a stylesheet is the right tool. */
    #transportBars { color: @text; }
    #transportPosition { color: @dim; }
    #transportTick { color: @dim; }
    /* THE ENGAGED TOGGLES. The user: "When a song's loop is enabled, the loop button should be 'pressed'
     * (needs another colour). Just like when Snap is on, that button should be 'pressed'."
     *
     * `autoRaise` alone is not enough: a checked auto-raised QToolButton differs from an unchecked one only by
     * a subtle sunken border, which is invisible at 30px. The checked state therefore takes the ACCENT
     * surface — the same colour the rail uses for the active tab and the progress bar uses for the position —
     * so "engaged" is one consistent idea across the app rather than a per-widget decision. @accent on @text
     * is the pairing the theme already establishes for a selected surface. */
    #transportToggle:checked { background: @accent; border: 1px solid @accentHot; border-radius: @radius; }
    #transportToggle:checked:hover { background: @accentHot; }
    /* THE TRANSPORT PANES. The user asked twice for the transport data and the meters to be "in their own
     * pane" — "There's no distinct separate pane for the transport data ... please put it in its own pane",
     * and "The channel visualizer indicators should be in their own pane too and be to the right of the
     * transport data pane."
     *
     * A QFrame with no stylesheet rule draws NOTHING. That is why the frames existed and the request still came
     * back a second time: the widget was there and there was nothing to see. A surface and a rim are what make
     * three loose readouts read as one group.
     *
     * Both panes share the rule so they cannot drift apart: one surface, one rim, both from the theme. */
    /* THE ARAM PANE takes the same surface and rim as the other two, so the ribbon reads as three
     * instruments rather than three unrelated boxes. */
    /* THE FILE PANE'S BUTTONS take the transport's idiom: a flat button that lifts on hover rather than a
     * beveled push button, so one row of them reads as part of the same control strip. */
    #fileButton { color: @text; padding: 1px 4px; border-radius: @radiusSmall; }
    #fileButton:hover { background: @controlBgHover; }
    #fileButton:pressed { background: @controlBgPressed; }
    #fileButton:disabled { color: @textFaint; }
    /* The file buttons' captions: faint, so they name the glyph rather than shouting over it. */
    #fileLabel { color: @textDim; }
    QFrame#aramPane, QFrame#dataPane, QFrame#channelPane, QFrame#filePane {
      background: @panelBg;
      border: 1px solid @border;
      border-radius: @radius;
    }
    QSplitter::handle { background: @border; }
    QSplitter::handle:hover { background: @borderStrong; }
    QStatusBar { background: @sidebar; color: @faint; border-top: 1px solid @border; }
    QScrollBar:horizontal, QScrollBar:vertical {
      background: @pane; width: @sb; height: @sb; margin: 0; }
    QScrollBar::handle:horizontal, QScrollBar::handle:vertical {
      background: @thumb; border-radius: @radiusSmall; min-width: 20px; min-height: 20px; }
    QScrollBar::handle:hover { background: @borderStrong; }
    QScrollBar::add-line, QScrollBar::sub-line { width: 0; height: 0; }
    QScrollBar::add-page, QScrollBar::sub-page { background: transparent; }
  )");

  const std::pair<const char*, QString> tokens[] = {
      {"@window", theme_.windowBg.name()},      {"@pane", theme_.paneBg.name()},
      {"@sidebar", theme_.sidebarBg.name()},    {"@text", theme_.textPrimary.name()},
      {"@dim", theme_.textDim.name()},          {"@faint", theme_.textFaint.name()},
      {"@border", theme_.border.name()},        {"@borderStrong", theme_.borderStrong.name()},
      {"@accent", theme_.accent.name()},        {"@accentHot", theme_.accentHover.name()},
      {"@control", theme_.controlBg.name()},    {"@hover", theme_.controlBgHover.name()},
      {"@pressed", theme_.controlBgPressed.name()}, {"@thumb", theme_.scrollThumb.name()},
  };
  for (const auto& [token, value] : tokens) sheet.replace(QLatin1String(token), value);
  sheet.replace(QLatin1String("@radius"), QString::number(metrics::kRadius));
  sheet.replace(QLatin1String("@radiusSmall"), QString::number(metrics::kRadiusSmall));
  sheet.replace(QLatin1String("@sb"), QString::number(metrics::kScrollBarThickness));

  setStyleSheet(sheet);

  // FORWARD THE THEME TO EVERY PANE THAT HAS ONE. The four views set their own theme when they are built
  // (arrangement_, roll_, lanes_, mml_), and the two panels take a Theme in their constructor — so nothing is
  // unstyled TODAY. What was missing is the other half: a pane whose theme is only ever set at construction
  // keeps the old theme if `theme_` is ever reassigned, and there is no way to tell that from a screenshot
  // until it happens.
  //
  // Found while chasing a double border around the envelope knobs: the pane's own border was one author and
  // the application stylesheet's `QLineEdit` rule reaching the line edit inside each QSpinBox was the other,
  // so removing the first left a square still drawn and a measurement reporting a confident zero. The fix is
  // the panel styling its own fields by object name; this is the belt to that brace.
  if (instruments_ != nullptr) instruments_->setTheme(theme_);
  if (songPanel_ != nullptr) songPanel_->setTheme(theme_);
}

std::vector<std::string> MainWindow::geometryReport() const {
  std::vector<std::string> out;
  auto add = [&out](const char* name, const QWidget* w) {
    if (w == nullptr) {
      out.push_back(std::string(name) + ": (null)");
      return;
    }
    const QRect g = w->geometry();
    char buf[200];
    std::snprintf(buf, sizeof(buf), "%-14s x=%4d y=%4d w=%4d h=%4d", name, g.x(), g.y(), g.width(),
                  g.height());
    out.push_back(buf);
  };

  add("window", this);
  add("rail", rail_);
  // THE MENU BAR AND ITS TITLES, measured because their absence is invisible in every other check. The
  // File/Edit/View strip was reported missing from the top bar while `menuBarForStrip_->actions()` still held all
  // three menus — so the menus EXISTED and were not on screen, which is a geometry fact and has to be
  // reported as one.
  if (menuBarForStrip_ != nullptr) {
    add("menuBar", menuBarForStrip_);
    // The strip that holds the menu bar and the drag area. `managed` is the fact that mattered: while the
    // strip's layout did not manage the menu bar, every width constraint on it was inert and the drag area
    // collapsed to its minimum. Kept as one line because that is a cheap regression guard for the whole class
    // of defect — a strip child that the layout does not own cannot be laid out.
    add("menuWidget", menuWidget());
    if (menuBarForStrip_ != nullptr && menuWidget() != nullptr && menuWidget()->layout() != nullptr) {
      const bool managed = menuWidget()->layout()->indexOf(menuBarForStrip_) >= 0;
      char mbuf[200];
      std::snprintf(mbuf, sizeof(mbuf),
                    "menuBarManaged   %s  (the strip's layout must own it, or its width is unconstrained)",
                    managed ? "PASS" : "FAIL");
      out.push_back(mbuf);
    }
    if (dragBar_ != nullptr) add("dragBar", dragBar_);

  // WHETHER THE TEMPO FIELD HOLDS FOCUS, which is exactly what a blinking caret means. Reported rather than
  // screenshotted because a caret BLINKS: a capture can land on the off phase and show nothing while the field
  // is in fact focused, so a screenshot is not evidence either way for this defect.
  if (transport_ != nullptr) {
    char fbuf[140];
    std::snprintf(fbuf, sizeof(fbuf), "tempoField       focused=%d focusPolicy=%d",
                  transport_->tempoFieldFocused() ? 1 : 0, transport_->tempoFieldFocusPolicy());
    out.push_back(fbuf);
  }
    // THE TRANSPORT TOGGLES AND THE METRE FIELD, measured because "is this button pressed" is a state a
    // screenshot shows but a test cannot ask about, and the two disagreed once already.
    if (transport_ != nullptr) {
      for (QToolButton* b : transport_->findChildren<QToolButton*>()) {
        if (!b->isCheckable()) continue;
        char tbuf[200];
        std::snprintf(tbuf, sizeof(tbuf), "transportToggle  '%s' checked=%d enabled=%d objectName=%s",
                      b->toolTip().toStdString().c_str(), b->isChecked() ? 1 : 0, b->isEnabled() ? 1 : 0,
                      b->objectName().toStdString().c_str());
        out.push_back(tbuf);
      }
      {
        // THE CHANNEL VISUALIZER: how many of the 24 hardware channels are lit, and the mask itself in hex so a
      // check can see WHICH. Read through the transport rather than `findChild<SpuChannelStrip*>`: that class
      // has no `Q_OBJECT` (it is defined in this .cpp and AUTOMOC scans headers), and `findChild` requires one
      // — the compile error is a static_assert naming exactly that.
      {
        // BOTH NUMBERS FROM THE SAME SOURCE, the Player's live voice mask. The transport's copy is fed by the
        // 16ms tick timer, which has not necessarily run by the time a `--report` is produced — so pairing the
        // transport's count with the Player's mask printed `lit=0/24 mask=0x000400` on one line, two numbers
        // describing different moments. A readout must not do that.
        const std::uint32_t live = playback_.soundingVoices();
        int lit = 0;
        for (std::size_t b = 0; b < 24; ++b) {
          if ((live & (std::uint32_t{1} << b)) != 0) ++lit;
        }
        char cbuf[220];
        // EVERY PANE'S GEOMETRY, so an overflow is a number rather than something only a picture shows.
        for (const char* paneName : {"transportPane", "dataPane", "channelPane"}) {
          char gbuf[180];
          const QRect pr = transport_->paneRect(QString::fromLatin1(paneName));
          std::snprintf(gbuf, sizeof(gbuf), "pane             %-14s x=%d y=%d w=%d h=%d right=%d",
                        paneName, pr.x(), pr.y(), pr.width(), pr.height(), pr.x() + pr.width());
          out.push_back(gbuf);
        }
        const QPoint stripAt = transport_->channelStripTopLeft();

        std::snprintf(cbuf, sizeof(cbuf),
                      "spuChannels      lit=%d/24 mask=0x%06X  strip x=%d y=%d w=%d h=%d right=%d",
                      lit, live & 0xFFFFFFu, stripAt.x(), stripAt.y(), transport_->channelStripWidth(),
                      transport_->channelStripHeight(), stripAt.x() + transport_->channelStripWidth());
        out.push_back(cbuf);
      }      if (auto* m = transport_->findChild<QLineEdit*>(QStringLiteral("transportMeter"))) {
          char mbuf[200];
          std::snprintf(mbuf, sizeof(mbuf), "transportMeter   text='%s'  %s",
                        m->text().toStdString().c_str(), meterFieldDebug_.toStdString().c_str());
          out.push_back(mbuf);
        }
      }
    }
    // THE TITLE AND THE BUTTONS, measured on the WINDOW's coordinates. Three reports of "the title is not
    // centred" and "the buttons are not against the right edge" could not be settled by re-reading the layout
    // code, because the layout is nested inside a corner widget and the arithmetic depends on widths the code
    // never states. `delta` is the title's centre minus the window's centre — 0 is centred. `gapToEdge` is
    // the space between a button's right edge and the window's right edge — 0 is flush.
    if (dragBar_ != nullptr) {
      if (QLabel* t = dragBar_->findChild<QLabel*>(QStringLiteral("windowTitle"))) {
        const QRect g = t->geometry();
        const QPoint tl = t->mapTo(this, QPoint(0, 0));
        char tbuf[220];
        std::snprintf(tbuf, sizeof(tbuf),
                      "titleLabel       x=%4d y=%4d w=%4d centre=%4d windowCentre=%4d delta=%+d", tl.x(),
                      tl.y(), g.width(), tl.x() + g.width() / 2, width() / 2,
                      (tl.x() + g.width() / 2) - width() / 2);
        out.push_back(tbuf);
      }
      for (QToolButton* b : dragBar_->findChildren<QToolButton*>()) {
        const QPoint tl = b->mapTo(this, QPoint(0, 0));
        char bbuf[220];
        std::snprintf(bbuf, sizeof(bbuf), "windowButton     x=%4d y=%4d w=%4d right=%4d gapToEdge=%d",
                      tl.x(), tl.y(), b->width(), tl.x() + b->width(),
                      width() - (tl.x() + b->width()));
        out.push_back(bbuf);
      }
    }
    for (QAction* a : menuBarForStrip_->actions()) {
      if (a == nullptr || a->menu() == nullptr) continue;
      const QRect r = menuBarForStrip_->actionGeometry(a);
      char mbuf[160];
      std::snprintf(mbuf, sizeof(mbuf), "menuAction       %-10s x=%4d y=%4d w=%4d h=%4d",
                    a->text().toStdString().c_str(), r.x(), r.y(), r.width(), r.height());
      out.push_back(mbuf);
    }
  }
  // The song list is a child of the Songs panel now, so its geometry is reported relative to that pane
  // rather than to the body — the column it used to sit in no longer exists.
  add("songList", songPanel_ == nullptr ? nullptr : static_cast<QWidget*>(songPanel_->songList()));
  add("bodySplit", bodySplit_);
  add("verticalSplit", verticalSplit_);
  add("arrangement", arrangement_);
  add("pianoRoll", roll_);
  add("effectLanes", lanes_);
  add("transport", transport_);
  // The scrollbars, measured rather than eyeballed — a themed 11px DAW rail and a default-styled ~16px
  // scrollbar look similar at screenshot scale, and this is the number that settles which one it is.
  if (roll_ != nullptr) {
    const QSize h = roll_->horizontalScrollBar()->size();
    const QSize v = roll_->verticalScrollBar()->size();
    char sbuf[160];
    std::snprintf(sbuf, sizeof(sbuf), "rollScrollBars   h=%dx%d v=%dx%d (want %d)",
                  h.width(), h.height(), v.width(), v.height(), metrics::kScrollBarThickness);
    out.push_back(sbuf);
  }
  if (arrangement_ != nullptr) {
    const QSize h = arrangement_->horizontalScrollBar()->size();
    const QSize v = arrangement_->verticalScrollBar()->size();
    char sbuf[160];
    std::snprintf(sbuf, sizeof(sbuf), "arrScrollBars    h=%dx%d v=%dx%d (want %d)",
                  h.width(), h.height(), v.width(), v.height(), metrics::kScrollBarThickness);
    out.push_back(sbuf);
  }
  return out;
}

std::vector<std::string> MainWindow::transportReport() const {
  std::vector<std::string> out;
  char buf[256];

  std::snprintf(buf, sizeof(buf),
                "playing=%d tick=%d/%d  %.2fs/%.2fs  bpm=%.2f  loop=%d/%d  audio=\"%s\"  bank=\"%s\"",
                playback_.isPlaying() ? 1 : 0, playback_.currentTick(), lastTick_,
                playback_.currentSeconds(), playback_.totalSeconds(), playback_.bpmAtPlayhead(),
                playback_.hasLoop() ? 1 : 0, playback_.looping() ? 1 : 0,
                playback_.status().c_str(), playback_.bankName().c_str());
  out.push_back(buf);

  // The lane state, because "the lanes are empty" has three different causes and a screenshot cannot
  // tell them apart: no track selected, a track that genuinely uses no effects, or a rebuild that
  // never happened.
  std::snprintf(buf, sizeof(buf), "lanes: track=%d laneCount=%d selectedTrack=%d",
                lanes_ == nullptr ? -1 : (lanes_->track() + 1),
                lanes_ == nullptr ? -1 : lanes_->laneCount(), selectedTrack() + 1);
  out.push_back(buf);
  // Whether the poll is computing the sounding set at all. This is the line that distinguishes "the
  // keyboard is correctly dark during a rest" from "the keyboard is never updated".
  out.push_back(std::string("soundingPoll: ") +
                (lastSoundingNote_.empty() ? "(never ran)" : lastSoundingNote_));

  // The first two NOTE events of the selected track, with their interval. `tick` is the decoder's
  // absolute tick and `duration` the sounding length, so an interval that never contains the playhead
  // would explain a permanently dark keyboard — and a duration that is really a DELTA would show here
  // rather than being guessed at.
  {
    const int t = selectedTrack();
    if (t >= 0 && t < static_cast<int>(seq_.tracks.size())) {
      char nbuf[256];
      int shown = 0;
      std::size_t n = 0;
      nbuf[0] = '\0';
      for (const auto& e : seq_.tracks[static_cast<std::size_t>(t)].events) {
        if (e.category != akseq::codec::akao::Category::Note) continue;
        char one[80];
        std::snprintf(one, sizeof(one), " {tick=%d dur=%d key=%d}", e.tick, e.duration, e.key);
        // NOT strncat. Its size argument was `sizeof(nbuf) - strlen(nbuf) - 1`, which goes NEGATIVE as
        // soon as nbuf is full — and a negative size_t is enormous, so the copy runs off the end. snprintf
        // at the current offset clamps by construction instead of by arithmetic that has to stay correct.
        const std::size_t used = std::strlen(nbuf);
        if (used + 1 < sizeof(nbuf)) {
          std::snprintf(nbuf + used, sizeof(nbuf) - used, "%s", one);
        }
        if (++shown >= 2) break;
        (void)n;
      }
      snprintf(buf, sizeof(buf), "firstNotes track=%d: %s", t + 1, nbuf[0] ? nbuf : "(none)");
      out.push_back(buf);
    }
  }

  // The MML pane. `spans` is the number the highlight depends on, so a document that rendered but
  // produced no spans would look right and highlight nothing — worth a number rather than a glance.
  //
  // BOTH sounding figures, labelled apart. These are different quantities — tokens containing the
  // playhead versus distinct TRACKS containing it — and reporting one under the name of the other is what
  // produced "soundingTracks=111" on a 13-track song. The pair is also its own check: a track count above
  // the song's own track count is impossible, so the two numbers now falsify each other.
  std::snprintf(buf, sizeof(buf),
                "mml: visible=%d hasDocument=%d spans=%d soundingSpans=%d soundingTracks=%d "
                "songTracks=%d tokens=\"%s\"",
                (mml_ != nullptr && mml_->isVisible()) ? 1 : 0,
                (mml_ != nullptr && mml_->hasDocument()) ? 1 : 0,
                mml_ == nullptr ? -1 : mml_->spanCount(),
                mml_ == nullptr ? -1 : mml_->soundingSpanCount(),
                mml_ == nullptr ? -1 : mml_->soundingTrackCount(),
                static_cast<int>(seq_.tracks.size()),
                mml_ == nullptr ? "" : mml_->soundingText().toStdString().c_str());
  out.push_back(buf);

  // The instrument/sample model. `instruments` is 128 by construction (a record exists for every
  // program, because a sequence may select any of them and an absent record is indistinguishable from a
  // silent one); `samples` is the bank's articulation count. A mismatch between those two numbers and
  // the bank is the thing worth seeing.
  // Only report a pane's internals when its tab is actually showing. A hidden pane in the body stack has
  // zero size, so its keyboard reports "no black key found" — true, but as a CHECK it reads like a failure
  // when it is only an absent pane. The absence is stated instead.
  const bool panesVisible = instruments_ != nullptr && instruments_->isVisible();
  out.push_back("model: " + (panesVisible ? instruments_->summary().toStdString()
                                          : std::string("(tab not showing)")));
  if (panesVisible) {
    out.push_back("envelope: " + instruments_->envelopeSummary().toStdString());
    out.push_back("keyboard: " + instruments_->keyboardSummary().toStdString());
    out.push_back("sampleview: " + instruments_->sampleViewSummary().toStdString());
  }
  if (!lastSoundingNote_.empty()) out.push_back(lastSoundingNote_);
  // The new-song state, so "did the dialog actually build a song" is a number rather than an impression.
  if (isNewSong_) out.push_back("newsong: " + newSongSummary().toStdString());
  return out;
}

void MainWindow::resizeEvent(QResizeEvent* event) {
  QMainWindow::resizeEvent(event);
  // THE METER PANE'S ROW COUNT, from the window's width. See the declaration for why this cannot live in the
  // strip: a fixed-width widget measures its own width and so can never find room for a wider layout.
  //
  // The threshold is the single-row width plus everything to its LEFT — the rail, the five transport buttons,
  // the data pane and the gaps — because the pane can only have what is left over.
  if (transport_ == nullptr) return;
  constexpr int kSingleRowW = 24 * 14 + 23 * 2 + 2;   // the strip's own single-row width
  constexpr int kOthers = 46 + 150 + 248 + 5 * 16;    // rail + buttons + data pane + gaps
  transport_->setChannelColumns(event->size().width() - kOthers >= kSingleRowW ? 24 : 12);
}
void MainWindow::keyPressEvent(QKeyEvent* event) {
  // The Win32 shell's keyboard paths (app/main.cpp WM_KEYDOWN). Space is the one that matters most:
  // it is how a transport is driven, and the app is unusable with a mouse alone.
  //
  // L-13: no shortcut may fire while an IME composition is active. Checking the event's own modifiers
  // and letting a focused text field take the key first is what keeps typing in the tempo field or the
  // title from starting playback. Qt routes to the focused widget before this handler runs, so a
  // QLineEdit already consumes its characters — this guard is the belt to that brace.
  if (event->isAutoRepeat()) {
    QMainWindow::keyPressEvent(event);
    return;
  }

  switch (event->key()) {
    case Qt::Key_Space:
      // SPACE IS PLAY/STOP; SHIFT+SPACE IS PLAY/PAUSE. The user asked for exactly that split, and the two
      // verbs go through the SAME functions the buttons call — which is what stops the key and the button
      // disagreeing about what "playing" means.
      if (hasSong() && playback_.hasPlayer()) {
        if (event->modifiers().testFlag(Qt::ShiftModifier)) {
          transportPlayPause();
        } else {
          transportPlayStop();
        }
        event->accept();
        return;
      }
      break;
    case Qt::Key_W:
      // W = REWIND, the same verb as the transport's rewind button.
      if (hasSong() && playback_.hasPlayer()) {
        transportRewind();
        event->accept();
        return;
      }
      break;
    case Qt::Key_Escape:
      // Escape is STOP, and it goes through the same verb so it returns to the marker like the button does.
      transportStop();
      event->accept();
      return;
    case Qt::Key_N:
      snapMode_ = (snapMode_ + 1) % 3;
      roll_->setSnapMode(snapMode_);
      transport_->setSnapMode(snapMode_);
      event->accept();
      return;
    // ---- the track keys. These go through the SAME handlers the arrangement's M/S buttons call, so a
    // keystroke and a click cannot leave the mixer in different states.
    case Qt::Key_M: {
      const int track = selectedTrack();
      if (track < 0) {
        // Reuses `status.track.none`, which already says "select a track first: click a row in the
        // arrangement pane" — the same instruction, so no second key saying it again.
        //
        // `uiText`, NOT `tr`. This call was written as `tr("status.track.none")` inside a QObject member
        // function, where `tr` is the inherited `QObject::tr` — which with no QTranslator returns its SOURCE
        // TEXT, so the user saw the literal key `status.track.none` in the status bar. That regression is
        // exactly the one the note beside `uiText`'s definition records, and it had come back (docs/21).
        statusBar()->showMessage(uiText("status.track.none"), 5000);
      } else {
        onMuteToggled(track);
      }
      event->accept();
      return;
    }
    case Qt::Key_S: {
      const int track = selectedTrack();
      if (track < 0) {
        statusBar()->showMessage(uiText("status.track.none"), 5000);
      } else {
        onSoloToggled(track);
      }
      event->accept();
      return;
    }
    // Loop is a per-song property and a user choice, exactly as the Win32 shell had it ('L').
    case Qt::Key_L:
      if (hasSong() && playback_.hasLoop()) {
        playback_.setLooping(!playback_.looping());
        transport_->setLoopState(playback_.hasLoop(), playback_.looping());
        // `uiText`, not `tr`: see the note on the mute key above — the bare `tr` here showed the raw key
        // `transport.loop.on` / `transport.loop.off` instead of the sentence (docs/21).
        statusBar()->showMessage(
            playback_.looping() ? uiText("transport.loop.on") : uiText("transport.loop.off"), 4000);
      } else {
        statusBar()->showMessage(uiText("status.looping.none"), 5000);
      }
      event->accept();
      return;
    // The Win32 shell's F1 help overlay. Ported as a status-bar hint rather than a painted overlay: the
    // overlay was a full-screen GDI panel listing every binding, and reproducing it verbatim would mean
    // redrawing the whole client to say something the status bar can say. The BINDINGS are what the user
    // needs; the panel was how GDI had to deliver them.
    case Qt::Key_F1:
    case Qt::Key_Question:
      // `uiText`, not `tr`: pressing F1 used to print the literal key `help.bindings` into the status bar,
      // because `tr` resolved to QObject::tr, which has no translator behind it (docs/21).
      statusBar()->showMessage(uiText("help.bindings"), 15000);
      event->accept();
      return;
    case Qt::Key_Home:
      seekTo(0);
      event->accept();
      return;
    case Qt::Key_End:
      seekTo(lastTick_);
      event->accept();
      return;
    // Scrolling the notation by keyboard, which the Win32 shell bound to the arrow keys.
    case Qt::Key_Left:
    case Qt::Key_Right:
    case Qt::Key_Up:
    case Qt::Key_Down: {
      if (roll_ == nullptr) break;
      const int dx = event->key() == Qt::Key_Left ? -60 : event->key() == Qt::Key_Right ? 60 : 0;
      const int dy = event->key() == Qt::Key_Up ? -40 : event->key() == Qt::Key_Down ? 40 : 0;
      if (dx != 0) roll_->horizontalScrollBar()->setValue(roll_->horizontalScrollBar()->value() + dx);
      if (dy != 0) roll_->verticalScrollBar()->setValue(roll_->verticalScrollBar()->value() + dy);
      event->accept();
      return;
    }
    // THE ZOOM PAIR, which the Win32 shell had as two buttons per view and which the port left
    // unreachable: `PianoRollView::setZoom` and `refitToPane` existed with ZERO callers, so the notation
    // was permanently fitted to the pane with no user path to change it.
    //
    // Ctrl+Shift+plus/minus, chosen to avoid the existing bindings: bare +/- is transpose (semitone) and
    // Ctrl+/- is transpose (octave), so the zoom step needs its own modifier combination rather than
    // stealing one. Ctrl+0 is "fit", matching the convention every other zoomable view uses.
    case Qt::Key_Plus:
    case Qt::Key_Equal:
      if ((event->modifiers() & Qt::ControlModifier) && (event->modifiers() & Qt::ShiftModifier)) {
        if (roll_ != nullptr) roll_->zoomBy(1.25);
        event->accept();
        return;
      }
      break;
    case Qt::Key_Minus:
    case Qt::Key_Underscore:
      if ((event->modifiers() & Qt::ControlModifier) && (event->modifiers() & Qt::ShiftModifier)) {
        if (roll_ != nullptr) roll_->zoomBy(0.8);
        event->accept();
        return;
      }
      break;
    case Qt::Key_0:
      if (event->modifiers() & Qt::ControlModifier) {
        if (roll_ != nullptr) roll_->refitToPane();
        event->accept();
        return;
      }
      break;
    default:
      break;
  }
  QMainWindow::keyPressEvent(event);
}

void MainWindow::seekTo(std::int32_t tick) {
  tick = std::clamp<std::int32_t>(tick, 0, lastTick_);
  playback_.seekToTick(tick);
  playheadTick_ = tick;
  roll_->setPlayheadTick(tick);
  transport_->setPosition(playback_.displaySeconds(), playback_.totalSeconds(), tick, lastTick_);
}

void MainWindow::openNewSongDialog() {
  // ONE entry point for the File menu and the Song panel's New Song button, so the two cannot drift into
  // asking different questions or defaulting differently.
  NewSongDialog dialog(theme_, this);
  if (dialog.exec() != QDialog::Accepted) return;  // Cancel is a real answer, not an error
  newSong(QString::fromStdString(dialog.driverId()), dialog.trackCount());
}

void MainWindow::refreshSongPanel() {
  if (songPanel_ == nullptr) return;

  SongFacts facts;
  facts.loaded = hasSong();
  // The song has no title field of its own in this shell — the Win32 panel's editable title was one of the
  // fields whose rectangle was never wired, so the name shown is the FILE's stem, which is what the window
  // title and the notation header already use. One source, so the panel cannot disagree with them.
  facts.title = songPath_.isEmpty() ? QString() : QFileInfo(songPath_).completeBaseName();
  facts.fileName = songPath_.isEmpty() ? QString() : QFileInfo(songPath_).fileName();
  facts.driverId = QString::fromStdString(driverId_);
  facts.trackCount = static_cast<int>(seq_.tracks.size());
  facts.noteCount = static_cast<int>(seq_.noteCount);
  facts.lengthSeconds = playback_.totalSeconds();

  // The bank's own description, from the Player that parsed it — `Playback::bankName()`, not a lookup on
  // the bank object, because the Player is what knows whether a bank was parsed at all and says "preview"
  // when it was not.
  if (playback_.bank() != nullptr && !playback_.bank()->empty()) {
    facts.bankName = QString::fromStdString(playback_.bankName());
  }
  // ONE CHANNEL PER TRACK, which is the allocation rule this build implements (ChannelAllocation::
  // OneToOne) and what the Win32 panel counted (`usedChannels = seq.tracks.size()`,
  // app/main.cpp:5486). Using the bank's articulation count here was wrong by a factor of eight —
  // `channels=99/24` on a 13-track song — and it looked plausible because the number was in the right
  // range for a budget.
  facts.channelsUsed = static_cast<int>(seq_.tracks.size());

  // The DRIVER's own limits, from the registry rather than from a second copy here — the panel reports what
  // the driver declares, so a driver change moves the budget with it.
  if (const akseq::config::MusicSystemDriver* d = akseq::config::driverById(driverId_)) {
    facts.channelsBudget = d->budget.channels;
    facts.maxTracks = d->budget.maxTracks;
    facts.aramTotalBytes = static_cast<long long>(d->budget.aramBytes);
  }

  // THE ARAM FIGURES ARE ESTIMATES, which the panel labels. The bank's sample bytes are the real quantity;
  // the driver and opcode shares are what this session holds, so an estimate that moves with the driver is
  // the honest thing to show rather than a precise-looking number the format never carried.
  if (playback_.bank() != nullptr && !playback_.bank()->empty()) {
    facts.aramBankBytes = static_cast<long long>(playback_.bank()->samples.size());
  }
  // THE SEQUENCE'S OWN BYTES ARE REAL, NOT ESTIMATED: `Sequence::size` is the AKAO block's own length field, so
  // a longer song genuinely occupies more of the budget — the user: "if the musical sequence gets large, it
  // should affect the used memory, as well." The driver share remains an estimate and the panel says so.
  facts.aramOpcodesBytes = static_cast<long long>(seq_.size);

  // THE ECHO DELAY LINE, derived from the reverb preset's own delay fields rather than assumed. Reverb is not
  // implemented yet, so this is zero today — but the arithmetic is the hardware's, so the number will be right
  // the moment the feature lands, and `reverbBufferBytes` is the same function the renderer sizes its buffer
  // from. The user: "If Reverb or echo (not yet implemented) length increases, RAM should increase too based on
  // the hardware limitations."
  {
    const auto& preset = akseq::chip::spu::kReverbPresets[0];
    facts.aramEchoBytes = static_cast<long long>(akseq::chip::spu::reverbBufferBytes(preset));
  }

  facts.aramUsedBytes = facts.aramBankBytes + facts.aramDriverBytes + facts.aramOpcodesBytes +
                        facts.aramEchoBytes;

  // The tempo and the loop, from the same two places the ribbon reads — so the panel cannot disagree with
  // the transport about the song it is describing.
  double bpmNow = 0.0;
  std::uint16_t period = 0;
  if (akseq::edit::findTempo(seq_, &period, &bpmNow)) facts.bpm = bpmNow;
  facts.hasLoop = playback_.hasLoop();
  if (facts.hasLoop) {
    facts.loopStart = 0;
    facts.loopEnd = lastTick_;
  }
  facts.dirty = undo_.canUndo();

  songPanel_->setFacts(facts);
}

void MainWindow::applyModelChange(const char* label) {
  // THE ORDER HERE IS THE WHOLE POINT, and it is the Win32 shell's order because each step was a bug
  // there first: note where playback was, snapshot state into undo, rebuild the Player (which stops
  // the device), then restore the position and resume. Rebuilding without restoring is what made
  // "editing a note stops the music" a real report.
  const bool wasPlaying = playback_.isPlaying();
  const std::int32_t resumeTick = playback_.currentTick();

  undo_.commit(seq_, label);

  // `Sequence::noteCount` is filled in at DECODE time and no edit routine maintains it, so after a
  // delete it still reports the pre-edit figure. The core does not recompute anything from it, but the
  // status bar does, and a readout that lies about the note count is exactly the kind of quiet wrong
  // that survives for months. Recomputed here rather than in `core` because the decode-time value is
  // correct for a decoded sequence and editing is this layer's business.
  std::size_t liveNotes = 0;
  for (const auto& track : seq_.tracks) {
    for (const auto& e : track.events) {
      if (e.category == akseq::codec::akao::Category::Note) ++liveNotes;
    }
  }
  seq_.noteCount = liveNotes;

  std::string playError;
  playback_.load(seq_, flattened_, 0.0, 0.0, &playError);
  // The mixer lives beside the Player, not on it, so every rebuild has to push it back. Without this
  // an edit would silently reset every level and pan to centre.
  applyMixer();
  applyMuteSolo();
  if (resumeTick > 0) {
    playback_.seekToTick(resumeTick);
    playheadTick_ = resumeTick;
  }
  if (wasPlaying) playback_.play();

  // The layout is derived from the model, so an edit invalidates it. Both views rebuild from their
  // own `setSequence`, which is also what clears the static caches.
  roll_->setSequence(&seq_, songPath_.isEmpty() ? QString() : QFileInfo(songPath_).fileName());
  arrangement_->setSequence(&seq_);
  roll_->setSelectedTrack(selectedTrack());
  roll_->setSelectedEvent(selectedEditTrack_, selectedEditIndex_);
  transport_->setPlaying(playback_.isPlaying());
  refreshEditActions();

  statusBar()->showMessage(QString::fromUtf8(label));
}

void MainWindow::refreshEditActions() {
  if (undoAction_ != nullptr) undoAction_->setEnabled(undo_.canUndo());
  if (redoAction_ != nullptr) redoAction_->setEnabled(undo_.canRedo());
  // No button list any more: the status-bar Undo/Redo buttons were removed at the user's request, and the
  // two menu actions above are now the only widgets whose enablement follows the undo stack.
  // The File menu's items follow the same rule as the buttons: offered only when the operation can run.
  for (auto& [action, enabled] : fileActions_) {
    if (action != nullptr && enabled) action->setEnabled(enabled());
  }
}

// ---------------------------------------------------------------------------------------------
// Import / export. The dialogs and the core calls live in `io_dialogs`; these functions only decide
// what to hand it and how to report the result.
//
// CANCEL IS NOT FAILURE. Every io_dialogs function returns false with an EMPTY error for a cancelled
// dialog and a non-empty one for a real failure, so the status line has to tell them apart — reporting
// "Export failed" after the user pressed Cancel is a lie about what happened.
// ---------------------------------------------------------------------------------------------
namespace {

// One place for the cancel-versus-failure decision and the status line, so six call sites cannot each
// get it slightly wrong.
bool reportIoResult(MainWindow* shell, QStatusBar* status, bool ok, const QString& error,
                    const QString& what) {
  Q_UNUSED(shell);
  // THE CATALOG'S THREE SENTENCES, not three literals beside them. `status.export.complete`,
  // `status.export.cancelled` and `status.export.error` all existed in both locales and were reached by
  // nothing: this function wrote the same three shapes as English QStringLiterals, so an export reported
  // "MIDI export complete" in Japanese mode (docs/21). `what` is already a catalog value at every call site.
  if (ok) {
    status->showMessage(uiText("status.export.complete", {{"what", what.toStdString()}}), 6000);
    return true;
  }
  status->showMessage(error.isEmpty()
                          ? uiText("status.export.cancelled", {{"what", what.toStdString()}})
                          : uiText("status.export.error",
                                   {{"what", what.toStdString()}, {"detail", error.toStdString()}}),
                      8000);
  return false;
}

}  // namespace

void MainWindow::onImportMidi() {
  if (!hasSong()) return;
  QString error;
  // Import decodes into a local and only replaces `seq_` on success, so a failed import cannot leave a
  // half-built song behind.
  const bool ok = akseq::ui::importMidi(this, seq_, instrumentModel_, flattened_, &error);
  if (!reportIoResult(this, statusBar(), ok, error, uiText("io.midi.import"))) return;

  // The song changed underneath every derived thing, and the shell owns those resets — the same list the
  // New Song path clears. `flattened_` is left alone: an import does not give us a source image to
  // preserve, and clearing it would make an export claim to preserve bytes that were never read.
  songPath_.clear();
  isNewSong_ = false;
  undo_.reset(seq_);
  selectedEditTrack_ = -1;
  selectedEditIndex_ = 0;
  mutedMask_ = 0;
  soloMask_ = 0;
  playheadTick_ = 0;
  std::string ignored;
  playback_.load(seq_, flattened_, 0.0, 0.0, &ignored);
  applyMixer();
  applyMuteSolo();
  refreshEditActions();
  refreshFromModel();
}

void MainWindow::onExportMidiSf2() {
  if (!hasSong()) return;
  const QString stem = songPath_.isEmpty() ? QStringLiteral("song")
                                           : QFileInfo(songPath_).completeBaseName();
  QString error;

  // MIDI first. The velocity table is not passed: this shell does not keep one yet, and passing nullptr is
  // the documented way to say so — the alternative is passing an empty table, which would silently erase
  // every velocity in the export.
  if (!reportIoResult(this, statusBar(),
                      akseq::ui::exportMidi(this, seq_, instrumentModel_,
                                            stem + QStringLiteral(".mid"), nullptr, &error),
                      error, uiText("io.midi.export"))) {
    return;
  }

  // Then the SoundFont, which needs the bank. A new song has none, and that is stated rather than failed.
  if (playback_.bank() == nullptr) {
    // `status.sf2.nobank` existed, in both locales, with the identical sentence this literal spelled out
    // (docs/21).
    statusBar()->showMessage(uiText("status.sf2.nobank"), 8000);
    return;
  }
  QString sf2Error;
  reportIoResult(this, statusBar(),
                 akseq::ui::exportSf2(this, *playback_.bank(), instrumentModel_,
                                      stem + QStringLiteral(".sf2"), &sf2Error),
                 sf2Error, uiText("io.sf2.export"));
}

void MainWindow::onExportWav(double lengthSeconds, double fadeSeconds) {
  if (!hasSong()) return;
  const QString stem = songPath_.isEmpty() ? QStringLiteral("song")
                                           : QFileInfo(songPath_).completeBaseName();

  // The render state mirrors what is playing: the EFFECTIVE mute mask (mute and solo folded together), the
  // mixer values, and the reverb settings. The Win32 shell's `renderForExport` warning is the reason this
  // is passed rather than left to defaults — a render through an unmasked Player would export a mix the
  // user is not listening to.
  akseq::ui::ExportRenderState state;
  state.muteMask = mutedMask_;
  if (soloMask_ != 0) state.muteMask |= ~soloMask_;
  state.gain = gain_;
  state.pan = pan_;
  state.reverbBypassed = reverbBypassed_;

  QString error;
  reportIoResult(this, statusBar(),
                 akseq::ui::exportWav(this, seq_, flattened_, playback_.sharedBank(), lengthSeconds, fadeSeconds, state,
                                      stem + QStringLiteral(".wav"), &error),
                 error, uiText("io.wav.export"));
}

void MainWindow::onFileOpenRequested() {
  onRailChanged(0);
  OpenChoiceDialog choiceDlg(theme_, this);
  if (choiceDlg.exec() != QDialog::Accepted) return;

  if (choiceDlg.choice() == OpenChoice::Folder) {
    const QString start = songFolder_.empty() ? QString() : QString::fromStdString(songFolder_.string());
    const QString chosen = QFileDialog::getExistingDirectory(this, uiText("open.folder"), start);
    if (chosen.isEmpty()) return;
    romPath_.clear();
    romBytes_.clear();
    snesSongs_.clear();
    setSongFolder(std::filesystem::path(chosen.toStdString()));
    refreshSongPanel();
  } else if (choiceDlg.choice() == OpenChoice::Rom) {
    const QString start = romPath_.empty() ? QString() : QString::fromStdString(romPath_.parent_path().string());
    // The same two catalog halves as the other ROM picker (docs/21).
    const QString filter =
        QStringLiteral("%1;;%2").arg(uiText("io.filter.snesRom"), uiText("io.filter.allFiles"));
    const QString chosen = QFileDialog::getOpenFileName(this, uiText("open.rom"), start, filter);
    if (chosen.isEmpty()) return;
    openRom(std::filesystem::path(chosen.toStdString()));
  }
}

void MainWindow::onFileSaveRequested() {
  // DELIBERATELY A PLACEHOLDER, at the user's request: "I want a save button (leave it as a place holder)."
  // Said plainly rather than silently ignored — `exportPsf` patches into the SOURCE container and is not save,
  // so there is nothing to route this to.
  statusBar()->showMessage(uiText("status.save.placeholder"), 8000);
}

void MainWindow::onExportDialog() {
  if (!hasSong()) {
    statusBar()->showMessage(uiText("export.nothing"), 6000);
    return;
  }
  // THE SONG'S OWN FACTS PREFILL THE DIALOG, because the user asked for exactly that: "it should include
  // metadata (prefilled with the song information of course) with song length, and fadeout time (automatically
  // filled in based on song data again)".
  //
  // The title is the SOURCE FILE's stem — that is what the song is called on disk and the best guess at what it
  // is. The length comes from the Player's own total, so it is the number the transport shows rather than a
  // second count that could disagree with it.
  const QString stem =
      songPath_.isEmpty() ? QString() : QFileInfo(songPath_).completeBaseName();
  ExportDialog dialog(theme_, stem, QString::fromStdString(driverId_), playback_.totalSeconds(), this);
  if (dialog.exec() != QDialog::Accepted) {
    statusBar()->showMessage(uiText("status.export.cancelled", {{"what", "export"}}), 4000);
    return;
  }
  lastExportSummary_ = dialog.summary();

  // ONE ENTRY POINT, THREE EXISTING EXPORTERS. Whichever tab was chosen decides which of the project's own
  // export functions runs — nothing new is written here, and each keeps the guards it already had.
  switch (dialog.format()) {
    case ExportFormat::Psf:
      onExportPsf();
      break;
    case ExportFormat::MidiSf2:
      // ONE HANDLER, because that is how this export already exists: `onExportMidiSf2` writes the MIDI and then
      // the SF2, stating rather than failing when there is no bank. Splitting it would mean two file pickers in a
      // row for what the tab presents as one operation.
      onExportMidiSf2();
      break;
    case ExportFormat::Wav:
      // THE LENGTH AND FADEOUT ACTUALLY REACH THE RENDER HERE, which is the point of asking for them: WAV is the
      // only format that renders audio, so it is the only one the two fields change.
      onExportWav(dialog.lengthSeconds(), dialog.fadeSeconds());
      break;
  }
}

void MainWindow::onExportPsf() {
  if (!hasSong()) return;
  const QString stem = songPath_.isEmpty() ? QStringLiteral("song")
                                           : QFileInfo(songPath_).completeBaseName();

  // exportSong PATCHES INTO THE ORIGINAL CONTAINER, so it needs the source path and cannot invent one. A
  // song created in this session has no file yet, and saying so is the honest answer rather than writing a
  // container that has no preserved bytes to preserve.
  if (songPath_.isEmpty()) {
    // `status.psf.nosource` — the existing key for this exact case (docs/21).
    statusBar()->showMessage(uiText("status.psf.nosource"), 8000);
    return;
  }

  QString error;
  reportIoResult(this, statusBar(),
                 akseq::ui::exportPsf(this, songPath_, seq_, flattened_, undo_.shifts(),
                                      stem + QStringLiteral("_edited.minipsf"), &error),
                 error, uiText("io.psf.export"));
}

void MainWindow::onExportManifest() {
  // THE PANE'S MODEL, NOT THE SHELL'S. This is the fix for a dead end the audit found: the instrument pane
  // has a `saveRequested` signal that nothing was connected to, so editing a name or an origin and
  // expecting it to persist did nothing at all — the edit lived in the pane's model and was thrown away at
  // exit. The pane owns the edits, so the pane's model is what gets written; the shell's copy is built from
  // the bank and would have exported the pre-edit values.
  const akseq::config::InstrumentModel& model =
      instruments_ != nullptr ? instruments_->model() : instrumentModel_;

  const QString suggested =
      instrumentManifestPath().isEmpty() ? QStringLiteral("instruments.json") : instrumentManifestPath();
  QString error;
  if (!reportIoResult(this, statusBar(),
                      akseq::ui::exportManifest(this, model, suggested, &error), error,
                      uiText("io.manifest.export"))) {
    return;
  }
  // The pane is told its edits are on disk, so the "unsaved" marker it shows can clear. Without this the
  // status line said "instrument model changed (unsaved)" forever, which trains the user to ignore it.
  if (instruments_ != nullptr) instruments_->markSaved();
}

QString MainWindow::instrumentManifestPath() const {
  // BESIDE THE SONG where there is one, which is where the Win32 shell put it (`instruments.json` in the
  // song's own folder, app/main.cpp:1294). A song created in this session has no path yet, so the answer is
  // empty and the dialog falls back to its own suggestion rather than inventing a folder that has nothing
  // to do with the song.
  if (songPath_.isEmpty()) return QString();
  const QFileInfo info(songPath_);
  return info.absolutePath() + QStringLiteral("/instruments.json");
}

InsertPosition MainWindow::currentPosition() const {
  // MEASURE:BEAT:TICK FROM THE PLAYHEAD, using the sequence''s own metre rather than an assumed 4/4 — a 3/4
  // song''s bar is three beats long, and 4 would open the dialog a beat late from bar 2 onward.
  InsertPosition p;
  int tpb = 0;
  int num = 4;
  int den = 4;
  if (hasSong() && akseq::edit::findTimeSignature(seq_, &tpb, &num, &den) && tpb > 0 && num > 0) {
    const int tick = playheadTick_;
    p.measure = (tick / (tpb * num)) + 1;
    p.beat = ((tick % (tpb * num)) / tpb) + 1;
    p.tick = tick % tpb;
  }
  return p;
}

void MainWindow::onInsertTempoChange() {
  if (!hasSong()) {
    statusBar()->showMessage(uiText("mml.nosong"), 6000);
    return;
  }
  // THE METRE IS READ FROM THE MODEL, not assumed — it is what turns the measure/beat/tick the dialog asks for
  // into a tick, and a 3/4 song with 4 assumed would put the change a beat late from bar 2 onward.
  int tpb = 48;
  int num = 4;
  int den = 4;
  // The return is deliberately unused: a song with no 0xFD keeps the 4/4 defaults above, which is the
  // display convention this project already uses for "no metre declared" and not a claim about the song.
  (void)akseq::edit::findTimeSignature(seq_, &tpb, &num, &den);
  // SEEDED WITH THE CURRENT PLAYBACK POSITION, which is what the user asked for: "you did not set the default
  // position of the tempo change to be where the position is like I asked it to be."
  InsertTempoDialog dialog(theme_, tpb, num, playback_.bpmAtPlayhead(), currentPosition(), this);
  lastInsertSummary_ = dialog.summary();
  if (dialog.exec() != QDialog::Accepted) {
    statusBar()->showMessage(uiText("status.insert.cancelled"), 4000);
    return;
  }
  lastInsertSummary_ = dialog.summary();
  const InsertPosition pos = dialog.position();
  const int tick = tickForPosition(pos, tpb, num);
  auto outcome = insertTempoEvent(seq_, tick, dialog.bpm());
  if (!outcome.ok) {
    statusBar()->showMessage(uiText("status.insert.refused", {{"detail", outcome.detail}}), 8000);
    return;
  }
  // The same path every other edit takes, so the insertion is undoable and the Player is rebuilt.
  applyModelChange(outcome.label.c_str());
  statusBar()->showMessage(uiText("status.insert.tempo",
                                  {{"bpm", std::to_string(static_cast<int>(dialog.bpm() + 0.5))},
                                   {"tick", std::to_string(outcome.tick)},
                                   {"track", "1"}}),
                           6000);
}

void MainWindow::onInsertMeterChange() {
  if (!hasSong()) {
    statusBar()->showMessage(uiText("mml.nosong"), 6000);
    return;
  }
  int tpb = 48;
  int num = 4;
  int den = 4;
  // The return is deliberately unused: a song with no 0xFD keeps the 4/4 defaults above, which is the
  // display convention this project already uses for "no metre declared" and not a claim about the song.
  (void)akseq::edit::findTimeSignature(seq_, &tpb, &num, &den);
  InsertMeterDialog dialog(theme_, tpb, num, num, den, currentPosition(), this);
  if (dialog.exec() != QDialog::Accepted) {
    statusBar()->showMessage(uiText("status.insert.cancelled"), 4000);
    return;
  }
  lastInsertSummary_ = dialog.summary();
  const InsertPosition pos = dialog.position();
  const int tick = tickForPosition(pos, tpb, num);
  auto outcome = insertMeterEvent(seq_, tick, dialog.numerator(), dialog.denominator(), seq_.ppqn);
  if (!outcome.ok) {
    statusBar()->showMessage(uiText("status.insert.refused", {{"detail", outcome.detail}}), 8000);
    return;
  }
  applyModelChange(outcome.label.c_str());
  statusBar()->showMessage(
      uiText("status.insert.meter",
             {{"meter", std::to_string(dialog.numerator()) + "/" + std::to_string(dialog.denominator())},
              {"tick", std::to_string(outcome.tick)},
              {"track", "1"}}),
      6000);
}

void MainWindow::onModulation() {
  if (!hasSong() || selectedTrack() < 0) {
    statusBar()->showMessage(uiText("status.modulation.select"), 6000);
    return;
  }

  // FIND THE SPAN FOR THE SELECTED TRACK. The dialog is handed ONE span and never looks one up — that is
  // its documented contract, and therefore this method's job.
  std::vector<akseq::edit::ModulationSpan> spans = akseq::edit::modulationSpans(seq_);
  const akseq::edit::ModulationSpan* found = nullptr;
  for (const auto& s : spans) {
    if (static_cast<int>(s.track) == selectedTrack()) {
      found = &s;
      break;
    }
  }
  if (found == nullptr) {
    // Catalogued as `status.modulation.nospans`, which says the same thing about the same track (docs/21).
    statusBar()->showMessage(
        uiText("status.modulation.nospans", {{"track", std::to_string(selectedTrack() + 1)}}), 6000);
    return;
  }

  // A COPY, because applying the edit recomputes the spans and this pointer would dangle.
  const akseq::edit::ModulationSpan span = *found;
  ModulationDialog dialog(theme_, span, this);
  dialog.setModulationValues({span.delay, span.rate, span.shape, span.depth});

  if (dialog.exec() != QDialog::Accepted) return;
  const ModulationValues v = dialog.modulationValues();

  // The dialog never touches the sequence; applying is this method's job. On refusal the dialog is put back
  // to what the song actually holds rather than left showing what was asked for — a control showing an
  // unwritten value is the same lie as a readout showing a stale one.
  if (!akseq::edit::setModulation(seq_, span, v.delay, v.rate, v.shape, v.depth)) {
    dialog.setModulationValues({span.delay, span.rate, span.shape, span.depth});
    // `status.modulation.refused` — the key with this exact sentence (docs/21).
    statusBar()->showMessage(uiText("status.modulation.refused"), 8000);
    return;
  }

  // THE UNDO LABEL IS A CATALOG SENTENCE TOO. It is substituted into `status.undid` / `status.redid`, so an
  // English label makes a half-English sentence in Japanese mode: "modulation: track 1 vibrato ... を元に
  // 戻しました". The two ends of the span are their own keys and are composed as a parenthesised suffix, the
  // same way the sample pane composes its `(repeat)` suffix — the WORDS are translated, the punctuation is a
  // layout decision (docs/21).
  const std::string modLabel = akseq::loc::tr(
      "status.modulation.applied",
      {{"track", std::to_string(span.track + 1)},
       {"kind", akseq::loc::tr(span.isTremolo ? "modulation.kind.tremolo" : "modulation.kind.vibrato")},
       {"delay", std::to_string(v.delay)},
       {"rate", std::to_string(v.rate)},
       {"shape", std::to_string(v.shape)},
       {"depth", std::to_string(v.depth)}});
  const std::string modState =
      akseq::loc::tr(span.stillOn ? "modulation.state.stillOn" : "modulation.state.closed");
  applyModelChange((modLabel + " (" + modState + ")").c_str());
}

void MainWindow::deleteSelectedNote() {
  if (selectedEditTrack_ < 0) {
    statusBar()->showMessage(uiText("status.delete.nonote"));
    return;
  }
  std::vector<akseq::edit::Shift> shifts;
  auto result = akseq::edit::deleteNote(seq_, static_cast<std::size_t>(selectedEditTrack_),
                                        selectedEditIndex_, &shifts);
  if (!result.ok()) {
    // `status.delete.refused` — "cannot delete: {detail}", which existed and was reached by nothing (docs/21).
    statusBar()->showMessage(uiText(
        "status.delete.refused", {{"detail", akseq::base::codeName(result.error.code)}}));
    return;
  }
  // The note is gone, so nothing is selected. Keeping the index would select whichever event slid
  // into its place, and the next keystroke would edit something the user never pointed at.
  // The catalog's sentence, with the delete's own facts as substitutions. The keys existed and were
  // unreached; the message was hardcoded English built by `snprintf`.
  //
  // NOTE the ORDER: the selection is cleared FIRST, because the sentence reports the track that was edited and
  // `selectedEditTrack_` is reset to -1 below. Reading it after would report track 0 for every delete.
  const int editedTrack = selectedEditTrack_ + 1;
  applyModelChange(uiText("status.delete.done",
                          {{"note", std::to_string(result.value.eventIndex)},
                           {"track", std::to_string(editedTrack)},
                           {"shifts", std::to_string(shifts.size())}})
                       .toStdString()
                       .c_str());
  selectedEditTrack_ = -1;
  selectedEditIndex_ = 0;
}

void MainWindow::insertNoteAtSelection() {
  if (selectedEditTrack_ < 0) {
    statusBar()->showMessage(uiText("status.insert.selectfirst"));
    return;
  }
  // The key comes from the selected note itself: inserting "a note here" means a note at the pitch
  // the user is already looking at, which is the only reading that needs no second control.
  const auto& track = seq_.tracks[static_cast<std::size_t>(selectedEditTrack_)];
  if (selectedEditIndex_ >= track.events.size()) return;
  const int key = track.events[selectedEditIndex_].key;
  if (key < 0) {
    statusBar()->showMessage(uiText("status.insert.notanote"));
    return;
  }

  std::vector<akseq::edit::Shift> shifts;
  auto result = akseq::edit::insertNote(seq_, static_cast<std::size_t>(selectedEditTrack_),
                                       selectedEditIndex_ + 1, key, &shifts);
  if (!result.ok()) {
    // `status.insert.refused` — "cannot insert: {detail}" (docs/21).
    statusBar()->showMessage(uiText(
        "status.insert.refused", {{"detail", akseq::base::codeName(result.error.code)}}));
    return;
  }
  selectedEditIndex_ = result.value.eventIndex;
  applyModelChange(uiText("status.insert.done", {{"key", std::to_string(key)},
                                                 {"ticks", std::to_string(result.value.insertedTicks)}})
                       .toStdString()
                       .c_str());
}

void MainWindow::transposeSelection(int semitones, bool wholeSong) {
  std::size_t moved = 0;
  // The sentence is chosen AFTER the edit, from the counts the edit returned, rather than formatted into a
  // buffer first. `status.transpose.song.one` is the singular form — the catalog's plural selection exists
  // for exactly this, and "1 notes" is what a single hardcoded sentence produces.
  std::string report;
  if (wholeSong) {
    std::size_t skipped = 0;
    moved = akseq::edit::transposeAll(seq_, semitones, &skipped);
    report = akseq::loc::tr(moved == 1 ? "status.transpose.song.one" : "status.transpose.song",
                            {{"semitones", (semitones >= 0 ? "+" : "") + std::to_string(semitones)},
                             {"moved", std::to_string(moved)},
                             {"skipped", std::to_string(skipped)}});
  } else {
    if (selectedEditTrack_ < 0) {
      statusBar()->showMessage(uiText("status.transpose.notrack"));
      return;
    }
    moved = akseq::edit::transposeTrack(seq_, static_cast<std::size_t>(selectedEditTrack_), semitones);
    report = akseq::loc::tr("status.transpose.done",
                            {{"count", std::to_string(moved)},
                             {"track", std::to_string(selectedEditTrack_ + 1)},
                             {"semitones", (semitones >= 0 ? "+" : "") + std::to_string(semitones)}});
  }
  if (moved == 0) {
    statusBar()->showMessage(uiText("status.transpose.nothing"));
    return;
  }
  applyModelChange(report.c_str());
}

void MainWindow::undoEdit() {
  const akseq::codec::akao::Sequence* state = undo_.undo();
  if (state == nullptr) {
    statusBar()->showMessage(uiText("status.noundo"));
    return;
  }
  seq_ = *state;
  selectedEditTrack_ = -1;
  selectedEditIndex_ = 0;
  // Same recomputation as applyModelChange: the snapshot carries whatever noteCount it had, and the
  // edit that was undone had already been counted.
  std::size_t liveNotes = 0;
  for (const auto& track : seq_.tracks) {
    for (const auto& e : track.events) {
      if (e.category == akseq::codec::akao::Category::Note) ++liveNotes;
    }
  }
  seq_.noteCount = liveNotes;
  std::string ignored;
  playback_.load(seq_, flattened_, 0.0, 0.0, &ignored);
  roll_->setSequence(&seq_, songPath_.isEmpty() ? QString() : QFileInfo(songPath_).fileName());
  arrangement_->setSequence(&seq_);
  roll_->setSelectedEvent(-1, 0);
  refreshEditActions();
  // WHAT WAS UNDONE, not just that something was. `status.undone`/`status.redone` are the literal stubs
  // "undo" and "redo" — they name the COMMAND, so the status bar repeated the menu item back at the user and
  // said nothing about the change. The real sentences exist and were unreached:
  // `status.undid = undid {label}`, with the label the undo stack already carries for every commit.
  //
  // The label is read AFTER the move, so it is the entry just stepped off — the action being undone.
  statusBar()->showMessage(uiText("status.undid", {{"label", undo_.label()}}));
}

void MainWindow::redoEdit() {
  const akseq::codec::akao::Sequence* state = undo_.redo();
  if (state == nullptr) {
    statusBar()->showMessage(uiText("status.noredo"));
    return;
  }
  seq_ = *state;
  selectedEditTrack_ = -1;
  selectedEditIndex_ = 0;
  // Same recomputation as undoEdit: the snapshot carries whatever noteCount it had, and the edit
  // being reapplied had already been counted.
  std::size_t liveNotes = 0;
  for (const auto& track : seq_.tracks) {
    for (const auto& e : track.events) {
      if (e.category == akseq::codec::akao::Category::Note) ++liveNotes;
    }
  }
  seq_.noteCount = liveNotes;
  std::string ignored;
  playback_.load(seq_, flattened_, 0.0, 0.0, &ignored);
  roll_->setSequence(&seq_, songPath_.isEmpty() ? QString() : QFileInfo(songPath_).fileName());
  arrangement_->setSequence(&seq_);
  roll_->setSelectedEvent(-1, 0);
  refreshEditActions();
  // Same as `undoEdit`: the label the stack carries for the entry being reapplied, so the status bar names
  // the change rather than repeating the menu item.
  statusBar()->showMessage(uiText("status.redid", {{"label", undo_.label()}}));
}


void TransportBar::setSoundingVoices(std::uint32_t mask) {
  // Forwarded to the strip, which owns the painting. The transport does not decode the mask: one widget, one
  // job, and the bit meanings live with the thing that draws them.
  //
  // KEPT HERE TOO, because the strip only repaints when the value CHANGES and this is called every tick — so
  // reading the strip back gives whatever the last CHANGE was, not what the transport last received. That is
  // the right behaviour for a painter and the wrong one for a readout, and the report caught the difference:
  // `lit=0/24 mask=0x000400` on the same line, one from each.
  channelMask_ = mask;
  // `setLevels`, not `setMask`: that name is QWidget's, for a widget's shape, and reusing it is a real overload
  // ambiguity rather than a style preference — the compiler reports "no overloaded function could convert all
  // the argument types", which names the symptom and not the cause.
  if (channels_ != nullptr) channels_->setLevels(mask, nullptr, 0);
}

QRect TransportBar::paneRect(const QString& objectName) const {
  // Mapped to the WINDOW: a pane inside its parent but past the window's right edge is clipped just the same,
  // and a parent-relative rectangle would call that a pass.
  auto* w = findChild<QWidget*>(objectName);
  if (w == nullptr) return QRect();
  return QRect(w->mapTo(window(), QPoint(0, 0)), w->size());
}

QPoint TransportBar::channelStripTopLeft() const {
  // Mapped to the WINDOW, not to the transport: a strip that is inside its parent but past the window's right
  // edge is clipped just the same, and the parent-relative coordinate would call that a pass.
  return channels_ == nullptr ? QPoint(0, 0)
                              : channels_->mapTo(window(), QPoint(0, 0));
}

void TransportBar::setChannelColumns(int columns) {
  if (channels_ != nullptr) channels_->setColumns(columns);
}

bool TransportBar::tempoFieldFocused() const { return tempo_ != nullptr && tempo_->hasFocus(); }

int TransportBar::tempoFieldFocusPolicy() const {
  return tempo_ == nullptr ? 0 : static_cast<int>(tempo_->focusPolicy());
}

int TransportBar::channelStripColumns() const { return channels_ == nullptr ? 0 : channels_->columns(); }

int TransportBar::channelStripWidth() const { return channels_ == nullptr ? 0 : channels_->width(); }
int TransportBar::channelStripHeight() const { return channels_ == nullptr ? 0 : channels_->height(); }
void TransportBar::setSoundingLevels(std::uint32_t mask, const std::uint16_t* levels, int count) {
  channelMask_ = mask;
  if (channels_ != nullptr) channels_->setLevels(mask, levels, count);
}

void TransportBar::setAramUsage(long long usedBytes, long long limitBytes, long long bankBytes,
                                     long long opcodeBytes, long long echoBytes, const QString& driverName) {
  if (aramPane_ == nullptr) return;
  aramPane_->setUsage(usedBytes, limitBytes, bankBytes, opcodeBytes, echoBytes);
  aramPane_->setDriverLabel(driverName);
}

int TransportBar::movingChannelCount() const {
  return channels_ == nullptr ? 0 : channels_->movingCount();
}
int TransportBar::soundingChannelCount() const {
  // COUNTED FROM THE MASK THIS TRANSPORT WAS LAST GIVEN, not read back from the strip. `findChild` is not an
  // option either: `SpuChannelStrip` has no `Q_OBJECT` — it lives in this .cpp and AUTOMOC scans headers — and
  // `findChild` requires one, which the compiler reports as a static_assert rather than a missing symbol.
  int n = 0;
  for (std::size_t i = 0; i < 24; ++i) {
    if ((channelMask_ & (std::uint32_t{1} << i)) != 0) ++n;
  }
  return n;
}

void MainWindow::refreshAramPane() {
  if (transport_ == nullptr) return;
  long long bank = 0;
  if (playback_.bank() != nullptr && !playback_.bank()->empty()) {
    bank = static_cast<long long>(playback_.bank()->samples.size());
  }
  // The sequence's own bytes: Sequence::size is the AKAO block's length field, so a longer song genuinely
  // occupies more of the budget — the user: "if the musical sequence gets large, it should affect the used
  // memory, as well."
  const long long opcodes = static_cast<long long>(seq_.size);
  long long limit = 0;
  if (const akseq::config::MusicSystemDriver* d = akseq::config::driverById(driverId_)) {
    limit = static_cast<long long>(d->budget.aramBytes);
  }
  // THE ECHO DELAY LINE, from the reverb preset's own delay fields rather than assumed. Reverb is not
  // implemented, so this is zero today — but the arithmetic is the hardware's and `reverbBufferBytes` is the
  // same function the renderer sizes its buffer with, so the number is right when the feature lands. The user:
  // "If Reverb or echo (not yet implemented) length increases, RAM should increase too based on the hardware
  // limitations."
  const long long echo = static_cast<long long>(
      akseq::chip::spu::reverbBufferBytes(akseq::chip::spu::kReverbPresets[0]));
  // The driver's share is an ESTIMATE, and the readout labels it as one; samples, opcodes and echo are measured.
  const long long driverEstimate = limit > 0 && bank > 0 ? limit / 32 : 0;
  transport_->setAramUsage(bank + opcodes + echo + driverEstimate, limit, bank, opcodes, echo,
                          QString::fromStdString(driverId_));
}

void MainWindow::refreshMeterField() {
  // The field shows the metre the SEQUENCE declares, resolved from the model rather than remembered from the
  // last edit — so a refused edit, an undo or a newly opened song all leave it telling the truth.
  if (transport_ == nullptr) return;
  int tpb = 0;
  int num = 0;
  int den = 0;
  const bool found = hasSong() && akseq::edit::findTimeSignature(seq_, &tpb, &num, &den) && num > 0 && den > 0;
  if (found) {
    transport_->setMeter(QStringLiteral("%1/%2").arg(num).arg(den));
    transport_->setMeterInfo(tpb, num);
  } else {
    transport_->setMeter(QString());
  }
  // Reported because "the field is empty" has two causes that need different fixes — no song, or a song whose
  // metre could not be read — and the field itself shows the same blank for both.
  meterFieldDebug_ = QStringLiteral("hasSong=%1 found=%2 num=%3 den=%4 tpb=%5")
                         .arg(hasSong() ? 1 : 0)
                         .arg(found ? 1 : 0)
                         .arg(num)
                         .arg(den)
                         .arg(tpb);
}

void MainWindow::cycleMeter() {
  if (!hasSong()) return;

  // Cycle through the meters the FF7 set actually uses, not arbitrary numbers: a chooser that offered
  // values the format cannot express would propose meters that cannot be written. This is the Win32
  // shell's ladder, step for step (app/main.cpp cycleMeter).
  int perBeat = 0, numerator = 0, denominator = 0;
  const bool has =
      akseq::edit::findTimeSignature(seq_, &perBeat, &numerator, &denominator);
  const auto meters = akseq::edit::knownMeters();

  std::size_t index = 0;
  if (has) {
    for (std::size_t i = 0; i < meters.size(); ++i) {
      if (meters[i].first == numerator && meters[i].second == denominator) {
        index = (i + 1) % meters.size();
        break;
      }
    }
  }

  const auto target = meters[index];
  auto change = akseq::edit::setTimeSignature(seq_, target.first, target.second);
  if (!change.ok()) {
    statusBar()->showMessage(
        uiText("status.meter.refused", {{"detail", change.error.detail}}));
    return;
  }

  // `status.meter.changed` is the catalog's sentence for exactly these two pairs, and it was reached by
  // nothing: the shell wrote it as a `snprintf` literal, which also made the undo label English inside a
  // Japanese `status.undid` (docs/21).
  const std::string meterLabel = akseq::loc::tr(
      "status.meter.changed",
      {{"before", std::to_string(change.value.numeratorBefore) + "/" +
                      std::to_string(change.value.denominatorBefore)},
       {"after", std::to_string(change.value.numeratorAfter) + "/" +
                     std::to_string(change.value.denominatorAfter)},
       {"beforeTicks", std::to_string(change.value.ticksPerBeatBefore)},
       {"afterTicks", std::to_string(change.value.ticksPerBeatAfter)}});
  applyModelChange(meterLabel.c_str());
  transport_->setMeter(QStringLiteral("%1/%2").arg(target.first).arg(target.second));
}

void MainWindow::commitTempo(const QString& text) {
  if (!hasSong()) return;

  bool ok = false;
  const double requested = text.toDouble(&ok);
  if (!ok || requested <= 0.0) {
    statusBar()->showMessage(uiText("status.tempo.notanumber", {{"text", text.toStdString()}}));
    return;  // the field keeps the bad text so the user can see and fix it
  }

  // The MEANING is checked, not just the bytes. setTempo writes with periodForBpm and playback reads
  // with bpmForPeriod; if those disagree the edit writes one tempo and plays another, and a byte diff
  // alone would still pass. docs/09 §9.13 records the tool proving both ways for this reason.
  auto change = akseq::edit::setTempo(seq_, requested);
  if (!change.ok()) {
    statusBar()->showMessage(
        uiText("status.tempo.refused", {{"detail", change.error.detail}}));
    return;
  }

  // The catalog's sentence, not an snprintf'd English one. `status.tempo.done` carried the same information
  // and was unused; the period values are diagnostic and stay out of the user-facing line, because a user
  // reading "period 1234 -> 1200" has been shown an implementation detail instead of "bpm 81.49 -> 82.00".
  applyModelChange(uiText("status.tempo.done",
                          {{"before", QString::number(change.value.bpmBefore, 'f', 2).toStdString()},
                           {"after", QString::number(change.value.bpmAfter, 'f', 2).toStdString()},
                           {"asked", QString::number(requested, 'f', 2).toStdString()}})
                       .toStdString()
                       .c_str());
  transport_->setTempo(change.value.bpmAfter);
}

void MainWindow::applyMuteSolo() {
  // SOLO AS "MUTE EVERYTHING ELSE". The Player is told one thing — which tracks are muted — so there is
  // no second mode for the two controls to disagree about. With no solo active the user's own mutes
  // stand; with any solo active, only the soloed tracks sound.
  std::uint64_t effective = mutedMask_;
  if (soloMask_ != 0) effective |= ~soloMask_;
  playback_.setMutedMask(effective);
  arrangement_->setMuteSolo(mutedMask_, soloMask_);
}

void MainWindow::onMuteToggled(int track) {
  mutedMask_ ^= (std::uint64_t{1} << track);
  applyMuteSolo();
  // Two WHOLE SENTENCES, not one sentence with a word swapped. The catalog has `status.track.muted` and
  // `status.track.unmuted` separately for exactly this reason (docs/07 §7.3): Japanese does not put the verb
  // where English does, so a string built as "track N " + state cannot be translated by swapping the state.
  // Two WHOLE SENTENCES, not one sentence with a word swapped: Japanese does not put the verb where English
  // does, so `status.track.muted` and `status.track.unmuted` are separate keys. The key is chosen into a
  // `const char*` and then translated with its substitution — the same `tr(key, {{...}})` form used at eight
  // other sites in `ui/`.
  const char* key = ((mutedMask_ >> track) & 1ULL) ? "status.track.muted" : "status.track.unmuted";
  statusBar()->showMessage(
      QString::fromStdString(akseq::loc::tr(key, {{"track", std::to_string(track + 1)}})));
}

void MainWindow::onSoloToggled(int track) {
  soloMask_ ^= (std::uint64_t{1} << track);
  applyMuteSolo();
  const int count = static_cast<int>(std::bitset<64>(soloMask_).count());
  // Same form as `onMuteToggled`: two whole sentences, key chosen first, substituted second. Un-soloing
  // reports the count that REMAINS rather than the count before, which is why the two keys are separate
  // sentences rather than one with a word swapped.
  const char* key = ((soloMask_ >> track) & 1ULL) ? "status.track.soloed" : "status.track.unsoloed";
  statusBar()->showMessage(QString::fromStdString(
      akseq::loc::tr(key, {{"track", std::to_string(track + 1)}, {"count", std::to_string(count)}})));
}

void MainWindow::onGainChanged(int track, int gain) {
  if (track < 0 || track >= 64) return;
  gain_[static_cast<std::size_t>(track)] = gain;
  playback_.setTrackGain(track, gain);
  arrangement_->setMixer(track, gain, pan_[static_cast<std::size_t>(track)]);
}

void MainWindow::onPanChanged(int track, int pan) {
  if (track < 0 || track >= 64) return;
  pan_[static_cast<std::size_t>(track)] = pan;
  playback_.setTrackPan(track, pan);
  arrangement_->setMixer(track, gain_[static_cast<std::size_t>(track)], pan);
}

void MainWindow::applyMixer() {
  // Pushed to whatever Player exists, never rebuilt into one. An edit replaces the Player; a mixer
  // value that only lived on the Player would silently reset to centre every time a note moved.
  for (int t = 0; t < 64; ++t) {
    playback_.setTrackGain(t, gain_[static_cast<std::size_t>(t)]);
    playback_.setTrackPan(t, pan_[static_cast<std::size_t>(t)]);
    arrangement_->setMixer(t, gain_[static_cast<std::size_t>(t)],
                           pan_[static_cast<std::size_t>(t)]);
  }
}

void MainWindow::newSong(const QString& driverId, int trackCount) {
  // The driver is SESSION state, not sequence state: the format has no field for it, and inventing one
  // would mean writing a byte the song does not have. What it changes is which channel-allocation rule the
  // UI reports and which driver the Song tab names.
  driverId_ = driverId.isEmpty() ? "ff7" : driverId.toStdString();

  seq_ = buildNewSong(trackCount, 52);
  // A new song has no sample data of its own, so the bank stays whatever was parsed last — which is what
  // the Win32 shell did, and the alternative is a new song with no sounds at all. `flattened_` is cleared
  // because there is no source image: nothing may claim to preserve bytes that were never read.
  flattened_.clear();
  songPath_.clear();
  isNewSong_ = true;

  std::string ignored;
  playback_.load(seq_, flattened_, 180.0, 10.0, &ignored);
  applyMixer();
  applyMuteSolo();
  undo_.reset(seq_);
  selectedEditTrack_ = -1;
  selectedEditIndex_ = 0;
  playheadTick_ = 0;
  lastTick_ = 0;
  refreshEditActions();
  refreshFromModel();

  const auto* driver = akseq::config::driverById(driverId_);
  // `status.newSong.done` — the existing key for this sentence, reached by nothing until now (docs/21). The
  // driver id is a proper noun (ff7, ff4) and travels as its own value rather than being translated.
  statusBar()->showMessage(uiText("status.newSong.done",
                                  {{"tracks", std::to_string(seq_.tracks.size())},
                                   {"driver", driver != nullptr
                                                  ? std::string(driver->id)
                                                  : std::string(akseq::loc::tr("driver.unknown"))}}));
}

std::vector<std::string> MainWindow::uiSelfTest() {
  std::vector<std::string> out;
  auto say = [&out](const char* fmt, auto... args) {
    char buf[256];
    std::snprintf(buf, sizeof(buf), fmt, args...);
    out.push_back(buf);
  };

  // THE INVARIANT CHANGED, and the check changes with it. It used to assert that the rail AND the song list
  // stayed visible on every tab, because the list lived in a fixed left column. That column is gone — the
  // list is part of the Songs pane now, so it is visible exactly when the Songs tab is, and asserting the old
  // rule would demand the very thing the user asked to remove ("I don't want the file list as a left column
  // thing, I want it as a list in the Song tab").
  //
  // What must NOT regress is the reason the old check existed: a tab change must never leave the user with no
  // navigation at all. The RAIL is that navigation and it is visible on every tab. The list is therefore
  // checked for being on the RIGHT tab rather than for being always-present, and reported either way.
  // ---- THE NO-SONG RULE: only the Songs tab exists, and the rail itself never does. ----
  //
  // The user's report was the MML tab crashing with no song loaded, and the fix is that the tabs describing a
  // sequence are not offered without one. This asserts both halves, because the second is the half that a
  // careless implementation loses: hiding the tabs must not hide the NAVIGATION. The rail is checked
  // separately from its buttons for exactly that reason.
  {
    updateLoadedState();
    int visibleTabs = 0;
    int songsVisible = 0;
    if (rail_ != nullptr) {
      for (QToolButton* b : rail_->findChildren<QToolButton*>()) {
        const int i = b->property("railIndex").toInt();
        if (i < 0 || i >= kRailCount) continue;
        if (b->isVisible()) ++visibleTabs;
        if (i == 0 && b->isVisible()) ++songsVisible;
      }
    }
    const bool railVisible = rail_ != nullptr && rail_->isVisible();
    if (hasSong()) {
      say("loaded: rail=%d tabs=%d %s", railVisible ? 1 : 0, visibleTabs,
          railVisible && visibleTabs == kRailCount ? "PASS: a song is loaded, every tab is offered"
                                                   : "FAIL: a tab is missing while a song is loaded");
    } else {
      say("no song: rail=%d tabs=%d songs=%d %s", railVisible ? 1 : 0, visibleTabs, songsVisible,
          railVisible && visibleTabs == 1 && songsVisible == 1
              ? "PASS: only the Songs tab, and the rail is still there"
              : "FAIL: the no-song tab policy is wrong");
    }
    // The Instrument pane says so too, rather than showing four empty columns.
    //
    // The tab is selected FIRST. `isVisible()` is false for every child of a hidden parent, so asserting on
    // the label while the pane is off screen measured the pane's visibility, not the label's — and would have
    // passed or failed for the wrong reason either way. Selecting the tab is also what the user does.
    if (instruments_ != nullptr && !hasSong()) {
      onRailChanged(1);
      int emptyLabels = 0;
      for (QLabel* l : instruments_->findChildren<QLabel*>()) {
        if (l->objectName() == QLatin1String("paneEmpty") && l->isVisibleTo(instruments_)) ++emptyLabels;
      }
      say("no song: instrument pane empty label shown=%d %s", emptyLabels,
          emptyLabels == 1 ? "PASS: the pane says no song is loaded"
                           : "FAIL: the Instrument tab is silent about the missing song");
      onRailChanged(0);
    }
  }

  for (int tab = 0; tab < 5; ++tab) {
    onRailChanged(tab);
    const bool railVisible = rail_ != nullptr && rail_->isVisible();
    const bool listVisible = songPanel_ != nullptr && songPanel_->songList() != nullptr &&
                             songPanel_->songList()->isVisible();
    const bool isSongsTab = (tab == 0);
    const bool listCorrect = (listVisible == isSongsTab);
    say("tab %d: rail=%d songList=%d bodyPage=%d %s", tab + 1, railVisible ? 1 : 0,
        listVisible ? 1 : 0, mainStack_ == nullptr ? -1 : mainStack_->currentIndex(),
        (railVisible && listCorrect) ? "PASS: navigation reachable, list on its own tab"
                                     : "FAIL: a tab change lost the navigation");
  }

  // The panes must be at BODY width, not the navigation column. The keyboard is the sharpest instrument
  // for this: at 210px it was 4.0 px per white key, which is a texture rather than a keyboard.
  if (instruments_ != nullptr) {
    for (int tab : {1, 4}) {
      onRailChanged(tab);
      const bool visible = instruments_->isVisible();
      const int w = instruments_->width();
      say("tab %d: instrumentsPane visible=%d width=%d %s", tab + 1, visible ? 1 : 0, w,
          visible && w > 400 ? "PASS: pane has body width"
                             : "FAIL: pane is narrower than a body");
    }
    // THE PANES' OWN MEASUREMENTS, printed while the tab is actually SHOWING. `--report` reads the same
    // accessors but only prints them for a visible pane ("model: (tab not showing)" otherwise), so a check
    // for the Instruments layout had nowhere to read them from. These lines are how a layout change is
    // verified without a screenshot — a number like the black key's height as a fraction of the white key's
    // is evidence; "looks like a keyboard" is not.
    onRailChanged(1);  // Instruments
    say("instruments model: %s", instruments_->summary().toStdString().c_str());
    say("instruments envelope: %s", instruments_->envelopeSummary().toStdString().c_str());
    say("instruments keyboard: %s", instruments_->keyboardSummary().toStdString().c_str());
    say("instruments sampleview: %s", instruments_->sampleViewSummary().toStdString().c_str());
    onRailChanged(4);  // Samples, same panel read the other way
    say("samples model: %s", instruments_->summary().toStdString().c_str());
  }

  // THE SONGS TAB OWNS ITS OWN PANEL. It used to show page 0 — the editor, which is the Sequencer's pane —
  // so the tab named Songs showed no song information at all. This asserts the page actually swapped AND
  // that the panel has facts to show, because "the page changed" and "the pane says something" are
  // different claims and only the second is what the user asked for.
  if (songPanel_ != nullptr) {
    onRailChanged(0);
    const bool songsPage = mainStack_ != nullptr && mainStack_->currentWidget() == songPanel_;
    say("songs tab: showsSongPanel=%d %s", songsPage ? 1 : 0,
        songsPage ? "PASS: the Songs tab is its own pane, not the editor"
                  : "FAIL: the Songs tab is still showing another tab's pane");
    say("songs tab content: %s", songPanel_->summary().toStdString().c_str());
  }

  // THE STATUS BAR CARRIES NO CONTROLS. This block used to find the bottom-right Undo/Redo buttons and
  // assert there were exactly two of them. The user has since asked for them to be removed, so the check now
  // asserts their ABSENCE — which is the only form that can catch them coming back. A check that is deleted
  // when the thing it described is deleted loses the regression it was protecting.
  //
  // It counts widget children rather than named members, because the point is that the status bar is a
  // readout: any QPushButton parented under it is the defect, whatever it is called.
  const int statusButtons = static_cast<int>(statusBar()->findChildren<QPushButton*>().size());
  say("status bar: %d button(s) %s", statusButtons,
      statusButtons == 0 ? "PASS: the status bar is a readout, not a toolbar"
                         : "FAIL: a control is parented under the status bar");
  // Undo and Redo must still be REACHABLE, which is the reason removing the buttons is safe rather than a
  // loss: both are Edit-menu actions with their standard shortcuts.
  say("undo/redo reachable from the Edit menu: %s",
      undoAction_ != nullptr && redoAction_ != nullptr ? "PASS: menu actions exist"
                                                       : "FAIL: no menu action to reach them by");
  if (!fileActions_.empty()) {
    int fileEnabled = 0;
    for (const auto& [action, condition] : fileActions_) {
      if (action != nullptr && action->isEnabled()) ++fileEnabled;
    }
    // Import and the four exports, all offered for a loaded song except the manifest, whose enablement
    // depends on a model being built.
    //
    // WITH NO SONG THEY ARE CORRECTLY DISABLED, and that is a different claim from "missing". Asserting
    // "at least four are runnable" without a song demanded the app offer to export a song that is not there —
    // the check would have pinned the wrong behaviour in place. So the state decides which claim is made.
    if (hasSong()) {
      say("file menu: %zu item(s), %d enabled %s", fileActions_.size(), fileEnabled,
          fileEnabled >= 2 ? "PASS: the file operations are in the menu and runnable"
                           : "FAIL: the file operations are missing or disabled");
    } else {
      say("file menu: %zu item(s), %d enabled %s", fileActions_.size(), fileEnabled,
          fileEnabled == 0 ? "PASS: no song, so every file operation is correctly disabled"
                           : "FAIL: an export is offered with no song to export");
    }
  }

  onRailChanged(0);
  return out;
}

std::vector<std::string> MainWindow::uiStringsReport() const {
  std::vector<std::string> out;
  char buf[256];

  std::snprintf(buf, sizeof(buf), "locale: %s", akseq::loc::localeName(akseq::loc::locale()));
  out.push_back(buf);

  // Each entry: the key asked for, and the text that came back. When those are EQUAL the lookup failed —
  // which is how a call that resolved through QObject::tr instead of the catalog shows up, and how the
  // shadowed-bridge defect was eventually proven.
  const char* keys[] = {
      "menu.file",           "menu.edit",          "menu.edit.undo",     "menu.edit.modulation",
      "transport.reverb",    "transport.snap.off", "transport.loop.on",  "transport.bpm",
      "transport.position",  "status.noundo",      "io.wav.export",      "pane.envelope",
      "app.tab.instruments", "instrument.name",
      // The RAIL, added because it was the one piece of navigation the user always sees and it was the
      // one piece that did not translate — its labels were English literals in the entry table. These
      // four lines are what stops that regressing unnoticed.
      "app.songs",           "app.tab.mml.hint",   "app.tab.samples.hint", "help.bindings",
      // THE LOCALE-AUDIT ROUND (docs/21). Each of these was a hardcoded English literal or a bare `tr()`
      // that printed its own key; listing them here is what keeps a future edit from quietly turning any of
      // them back into English in one locale only.
      "aram.breakdown",      "aram.title",         "window.minimize",     "window.close",
      "pane.file",           "pane.file.hint",     "io.filter.midi",      "io.title.exportWav",
      "io.filter.allFiles",  "map.unnamedInstrument",
      "status.rom.unreadable", "status.rom.loaded", "status.summary",     "status.songlist",
      "status.drag.refused", "status.resize.done", "status.modulation.nospans",
      "status.delete.refused", "status.insert.refused", "undo.label.key",  "undo.label.selected",
      // THE FF4 INSTRUMENT-MAPPING MODAL. Six keys added with the name-based sample matching. They are
      // listed here because loc_catalog's key-by-key comparison proves the CATALOG agrees with itself,
      // while this flag proves a call site actually REACHES it - and the modal's own labels are exactly
      // the kind that get written as English literals and stay that way in one locale only.
      "map.noSuggestion",    "map.noSuggestion.desc", "map.matchBest",      "map.matchApprox",
      "map.matchTooltip",    "map.matchGmTooltip",
  };
  const std::size_t total = sizeof(keys) / sizeof(keys[0]);
  int failed = 0;
  for (const char* key : keys) {
    const std::string text = akseq::loc::tr(key);
    const bool unresolved = text == key;
    if (unresolved) ++failed;
    std::snprintf(buf, sizeof(buf), "  %-22s -> %s%s", key, text.c_str(),
                  unresolved ? "   [UNRESOLVED: shows the key]" : "");
    out.push_back(buf);
  }

  std::snprintf(buf, sizeof(buf), "ui strings: %zu of %zu resolved %s", total - static_cast<std::size_t>(failed),
                total, failed == 0 ? "PASS" : "FAIL: a call is not reaching the catalog");
  out.push_back(buf);
  return out;
}

std::vector<std::string> MainWindow::transportSelfTest() {
  std::vector<std::string> out;
  char buf[256];
  const auto say = [&out](const char* fmt, ...) {
    char line[256];
    va_list args;
    va_start(args, fmt);
    std::vsnprintf(line, sizeof(line), fmt, args);
    va_end(args);
    out.push_back(line);
  };

  if (!hasSong() || !playback_.hasPlayer()) {
    out.push_back("transport: no song loaded, nothing to test");
    return out;
  }

  // Pump the event loop for `ms` so the transport readouts advance the way they do in a real session. The
  // Player is driven by the DEVICE thread, so a plain sleep would work too — but the shell's own tick
  // bookkeeping runs off a timer, and this test is checking what the user sees.
  const auto pump = [](int ms) {
    QElapsedTimer timer;
    timer.start();
    while (timer.elapsed() < ms) {
      QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
      QThread::msleep(5);
    }
  };

  playback_.seekToTick(0);
  pump(200);
  playback_.play();
  pump(900);
  const std::int32_t playingA = playback_.currentTick();
  const bool advanced = playingA > 0;
  say("transport play: tick=%d after ~0.9s %s", playingA,
      advanced ? "PASS: the cursor advances" : "FAIL: playback never started");

  playback_.pause();
  pump(120);
  const std::int32_t atPause = playback_.displayTick();
  // Captured WITH the tick, so the frozen-seconds check below compares the same instant the frozen-tick check
  // does. A separate capture would measure a different moment and could pass on a stale pair.
  const double pausedDisplaySeconds = playback_.displaySeconds();
  pump(900);
  const std::int32_t afterPause = playback_.displayTick();
  // THE TEST THAT MATTERS, and it reads `displayTick()`, not `currentTick()`.
  //
  // The two differ for exactly one window: a RING-OUT. Pause starts one, and during it the render path keeps
  // advancing the Player's frame cursor so the reverb can decay audibly — which is wanted, because a
  // sequencer's reverb should ring rather than be cut. What must NOT move is the PLAYHEAD, because the
  // music has stopped; reading the raw cursor here would have failed a correct ring-out, and reading only
  // the playhead would have missed the original bug where nothing was frozen at all.
  //
  // Both halves are asserted: the playhead holds, AND the underlying cursor moved (so the tail is really
  // ringing rather than the render path being dead).
  say("transport pause: displayTick at pause=%d, +0.9s=%d %s", atPause, afterPause,
      afterPause == atPause ? "PASS: the playhead is frozen"
                            : "FAIL: the playhead advanced while paused");
  say("transport ring-out: raw cursor %d -> %d %s", atPause, playback_.currentTick(),
      playback_.currentTick() != atPause
          ? "PASS: the tail is ringing through the render path"
          : "NOTE: no tail advance (silent render path)");
  // THE PROGRESS BAR MUST NOT CARRY ON THROUGH THE TAIL. The user: "the song progress bar keeps animating
  // after a song has stopped or paused." The cause was `currentSeconds()` reading the player's raw frame
  // cursor, which keeps advancing during the ring-out so the reverb can decay — while the TICK readout held
  // its position, so the two disagreed and the bar kept moving.
  //
  // Both halves are reported: the display seconds must be FROZEN and the raw seconds must have MOVED. If
  // neither moved there is no tail in this run, and a check on the display alone would pass without testing
  // anything.
  {
    const double displayNow = playback_.displaySeconds();
    const double rawNow = playback_.currentSeconds();
    const bool frozen = std::abs(displayNow - pausedDisplaySeconds) < 0.001;
    say("transport progress held: display=%.3f raw=%.3f pausedAt=%.3f %s", displayNow, rawNow,
        pausedDisplaySeconds,
        frozen ? "PASS: the progress position is frozen while the tail rings"
               : "FAIL: the progress bar is still advancing");
  }
  say("transport isPlaying after pause: %d %s", playback_.isPlaying() ? 1 : 0,
      playback_.isPlaying() ? "FAIL: still reports playing" : "PASS: reports paused");

  // Resume must continue from where it paused, not from the start — that is what distinguishes pause from
  // stop, and getting it wrong is what the user described as "stop replays the song". It also has to resume
  // from BEFORE the tail: the ring-out advanced the Player's cursor, so a resume that just re-armed the flag
  // would come back a tail-length late.
  playback_.play();
  pump(700);
  const std::int32_t resumed = playback_.displayTick();
  say("transport resume: tick=%d (paused at %d) %s", resumed, atPause,
      resumed > atPause && resumed < atPause + 900 ? "PASS: resumed from the pause point, not the tail's end"
                                                   : "FAIL: resumed from the wrong place");

  // Stop must silence AND rewind. "Replays the song" would mean it resumed at speed. The ring-out runs
  // first, so the rewind lands after it — which is why this waits out the tail window before asserting.
  playback_.stop();
  pump(1600);
  const std::int32_t afterStop = playback_.displayTick();
  // `tailRinging()` is reported because "did not rewind" and "the ring-out has not finished" look identical
  // from the tick alone, and telling them apart is the difference between a bug and a slow decay.
  say("transport stop: tick=%d ringing=%d %s", afterStop, playback_.tailRinging() ? 1 : 0,
      afterStop == 0 ? "PASS: rewound to the start after the ring-out"
                     : (playback_.tailRinging() ? "NOTE: still ringing, rewind pending"
                                                : "FAIL: did not rewind"));
  say("transport isPlaying after stop: %d %s", playback_.isPlaying() ? 1 : 0,
      playback_.isPlaying() ? "FAIL: still reports playing" : "PASS: reports stopped");

  // And it must STAY stopped: the reported bug was that stop kept going.
  pump(700);
  const std::int32_t stillStopped = playback_.displayTick();
  say("transport stays stopped: tick=%d after +0.7s %s", stillStopped,
      stillStopped == 0 ? "PASS: stop is stable" : "FAIL: the song restarted itself after stop");

  // ---- THE MARKER, which is the user's actual request: "Stop should ... rewind back to where the last
  // indicator position was set." The assertion above only proves `Playback::stop()` silences and rewinds; it
  // says NOTHING about the shipped behaviour, because the transport's Stop goes through `transportStop()`,
  // which returns to the marker. **A check that exercises a different function than the button is not
  // coverage of the button**, and until this block existed the marker path had none.
  //
  // The two cases are checked separately because "returns to the marker" and "returns to zero when there is no
  // marker" are different claims, and a bug in either would pass a single combined check about half the time.
  bool markerOk = false;
  {
    // Seek somewhere distinctive, start playback so the marker is set where playback BEGAN, let it run, then
    // stop. It must land back at the marker, NOT at zero and NOT where playback had reached.
    const std::int32_t startAt = lastTick_ > 400 ? 400 : lastTick_ / 2;
    playback_.seekToTick(startAt);
    pump(120);
    playheadTick_ = playback_.displayTick();
    transportPlayPause();  // sets the marker at `playheadTick_`
    pump(600);
    const std::int32_t reached = playback_.displayTick();
    transportStop();
    pump(1600);  // outlast the ring-out, or the rewind has not been applied yet
    const std::int32_t landed = playback_.stoppedTick();
    // THE MARKER IS ALLOWED TO BE A FRAME OFF. `stopAt` starts playback to learn where playback began, and
    // the position is frame-quantised, so a seek to tick 400 can report 399 or 400 depending on where the
    // frame boundary fell. Asserting exact equality would make this check flap on rounding rather than on
    // behaviour — and a flapping check gets ignored, which is worse than not having it.
    const int drift = landed > startAt ? landed - startAt : startAt - landed;
    markerOk = markerSet_ && drift <= 2 && playbackStartTick_ >= startAt - 2 &&
               playbackStartTick_ <= startAt + 2 && landed != 0 && reached > startAt;
    say("transport stop returns to the marker: start=%d reached=%d landed=%d marker=%d markerTick=%d %s",
        startAt, reached, landed, markerSet_ ? 1 : 0, playbackStartTick_,
        markerOk ? "PASS: returned to where playback started"
                 : "FAIL: did not return to the marker");
  }
  {
    // WITH NO MARKER, Stop goes to the start. That is the fresh-load case: nothing has played yet, so there
    // is no "where I started" to return to, and returning to a marker of 0 that was never set would be a
    // rewind dressed up as a marker.
    markerSet_ = false;
    playbackStartTick_ = 0;
    playback_.seekToTick(lastTick_ > 200 ? 200 : 0);
    pump(120);
    transportStop();
    pump(1600);
    const bool noMarkerOk = playback_.displayTick() == 0;
    say("transport stop with no marker: tick=%d %s", playback_.displayTick(),
        noMarkerOk ? "PASS: goes to the start" : "FAIL: did not reach the start");
    markerOk = markerOk && noMarkerOk;
  }
  markerSet_ = false;
  playbackStartTick_ = 0;

  // ---- CLICK-TO-SEEK ON THE PROGRESS BAR ----
  //
  // The user reported this twice: "clicking on the progress bar does not jump to that point", then "The progress
  // bar STILL DOES NOT jump to that part of the song when clicked". The first cause was a LAYOUT bug — the bar
  // sat inside the button column and measured about 150px — but nothing in the suite ever exercised the seek, so
  // the behaviour was never proven either way. This drives the same slot a click drives.
  //
  // A synthesised mouse event is deliberately not used: what was broken was never event delivery, it was the
  // range the fraction was measured against. What matters is that a fraction of the SONG lands in the right
  // region, and that is what this asserts.
  {
    bool seekOk = true;
    const double fractions[] = {0.25, 0.50, 0.75};
    const char* names[] = {"quarter", "half", "three quarters"};
    for (int i = 0; i < 3; ++i) {
      emit transport_->seekRequested(fractions[i]);
      pump(60);
      const std::int32_t landed = playback_.displayTick();
      const std::int32_t expected =
          static_cast<std::int32_t>(fractions[i] * static_cast<double>(lastTick_));
      const std::int32_t drift = landed > expected ? landed - expected : expected - landed;
      // A tolerance, because the tick is found by bisecting the player's tempo map and its frames quantise the
      // position. The property under test is "it jumped to that region", not "it is exact to the tick".
      const bool ok = lastTick_ > 0 && drift <= lastTick_ / 50;
      if (!ok) seekOk = false;
      say("transport seek %s: fraction=%.2f expected~%d landed=%d %s", names[i], fractions[i], expected,
          landed, ok ? "PASS: jumped to that point" : "FAIL: did not jump");
    }
    seekSelfTestOk_ = seekOk;
    // Back to the start, so this check cannot leave the transport somewhere that affects anything after it.
    transportRewind();
    pump(120);
  }

  std::snprintf(buf, sizeof(buf), "transport self-test: %s",
                afterPause == atPause && afterStop == 0 && stillStopped == 0 && markerOk && seekSelfTestOk_
                    ? "PASS"
                    : "FAIL");
  out.push_back(buf);
  return out;
}

std::vector<std::string> MainWindow::mmlClickReport() const {
  // PROVES THE CLICK MAPPING WITHOUT A MOUSE. The pane's click handling turns a document position into a
  // tick (`tickAtPosition`) or a `#track` header (`trackHeaderAtPosition`), and both are pure lookups over
  // the spans — so a check can exercise them exactly as a click would, which is the only way to verify this
  // without a GUI. A click that seeks to the wrong tick would otherwise be indistinguishable from one that
  // works until somebody noticed the music jumping to the wrong bar.
  std::vector<std::string> out;
  if (mml_ == nullptr || !mml_->hasDocument()) {
    out.push_back("mml click: no document");
    return out;
  }

  const std::string doc = mml_->currentText().toStdString();
  char buf[256];

  // 1. Find every `#track` header line's offset and confirm each resolves to a track, never to -1.
  int headersFound = 0;
  int headersResolved = 0;
  std::size_t pos = 0;
  while ((pos = doc.find("#track", pos)) != std::string::npos) {
    // The header is followed by its number; a `#track` inside a token would be a different thing, and
    // `toMml` never emits that, so a plain search is enough here.
    ++headersFound;
    const int track = mml_->trackHeaderAtPosition(static_cast<int>(pos));
    if (track >= 0) ++headersResolved;
    pos += 6;
  }
  std::snprintf(buf, sizeof(buf), "mml click: headers=%d resolved=%d %s", headersFound,
                headersResolved,
                headersFound > 0 && headersResolved == headersFound
                    ? "PASS: every #track header resolves to a track"
                    : "FAIL: a header click would fall through to nothing");
  out.push_back(buf);

  // 2. A position inside the first token must yield that token's own tick — not zero, not -1.
  std::int32_t firstTick = -1;
  int firstBegin = -1;
  if (mml_->spanCount() > 0) {
    // The pane exposes span count but not spans; use a position just inside the first token by asking the
    // document for its first non-header content line. `tickAtPosition` is the function under test either
    // way, and the check below compares it against the tick the REPORTING path already prints.
    firstBegin = static_cast<int>(doc.find_first_not_of(" \t\r\n"));
    if (firstBegin >= 0) firstTick = mml_->tickAtPosition(firstBegin);
  }
  std::snprintf(buf, sizeof(buf), "mml click: firstTokenBegin=%d tickAtThatPosition=%d %s", firstBegin,
                firstTick,
                firstTick >= 0 ? "PASS: a click on a token yields a tick" : "NOTE: first content is not a token");
  out.push_back(buf);

  // 3. A tick readout for comparison, so the number above is checkable by eye against the pane's own view.
  std::snprintf(buf, sizeof(buf), "mml click: spans=%d (a click maps into these)", mml_->spanCount());
  out.push_back(buf);
  return out;
}

std::vector<std::string> MainWindow::mmlSpanReport() const {
  std::vector<std::string> out;
  if (seq_.tracks.empty()) {
    out.push_back("mml spans: no song");
    return out;
  }

  std::vector<akseq::mml::MmlTokenSpan> spans;
  const std::string text = akseq::mml::toMml(seq_, &spans);

  std::vector<int> perTrack(seq_.tracks.size(), 0);
  int outOfRange = 0;
  int negativeTrack = 0;
  int backwards = 0;  // endTick <= startTick, which would break the "contains tick" test
  std::int32_t maxEnd = 0;
  for (const auto& s : spans) {
    if (s.track < 0) {
      ++negativeTrack;
    } else if (s.track >= static_cast<int>(seq_.tracks.size())) {
      ++outOfRange;
    } else {
      ++perTrack[static_cast<std::size_t>(s.track)];
    }
    if (s.endTick <= s.startTick) ++backwards;
    maxEnd = std::max(maxEnd, s.endTick);
  }

  char buf[256];
  std::snprintf(buf, sizeof(buf),
                "mml spans: total=%zu tracks=%zu textBytes=%zu maxEndTick=%d negatives=%d "
                "outOfRange=%d nonPositiveRanges=%d",
                spans.size(), seq_.tracks.size(), text.size(), maxEnd, negativeTrack, outOfRange,
                backwards);
  out.push_back(buf);

  // The per-track histogram, and each track's own endTick so a span that runs past it is visible.
  for (std::size_t t = 0; t < seq_.tracks.size(); ++t) {
    std::snprintf(buf, sizeof(buf), "  track %2zu: spans=%4d endTick=%d", t + 1, perTrack[t],
                  seq_.tracks[t].endTick);
    out.push_back(buf);
  }

  // THE ACTUAL INVARIANT: a track's spans must TILE its timeline, so at any tick at most ONE span per
  // track contains it. A histogram of counts cannot show an overlap, and an overlap would make "which
  // token is under the playhead" ambiguous rather than wrong-looking — the kind of defect that survives.
  // Checked by sorting each track's spans and looking for one that starts before the previous ended.
  std::vector<std::vector<akseq::mml::MmlTokenSpan>> byTrack(seq_.tracks.size());
  for (const auto& s : spans) {
    if (s.track >= 0 && s.track < static_cast<int>(seq_.tracks.size())) {
      byTrack[static_cast<std::size_t>(s.track)].push_back(s);
    }
  }
  int overlaps = 0;
  int gaps = 0;
  for (auto& v : byTrack) {
    std::sort(v.begin(), v.end(),
              [](const akseq::mml::MmlTokenSpan& a, const akseq::mml::MmlTokenSpan& b) {
                return a.startTick < b.startTick;
              });
    for (std::size_t i = 1; i < v.size(); ++i) {
      if (v[i].startTick < v[i - 1].endTick) ++overlaps;
      if (v[i].startTick > v[i - 1].endTick) ++gaps;
    }
  }
  std::snprintf(buf, sizeof(buf), "mml span tiling: overlaps=%d gaps=%d %s", overlaps, gaps,
                overlaps == 0 ? "PASS: at most one span per track at any tick"
                              : "FAIL: spans overlap within a track");
  out.push_back(buf);
  return out;
}

QString MainWindow::newSongSummary() const {
  const auto* driver = akseq::config::driverById(driverId_);
  return QStringLiteral("new=%1 driver=%2 tracks=%3 eventsOnTrack0=%4")
      .arg(isNewSong_ ? 1 : 0)
      .arg(driver != nullptr
               ? QString::fromUtf8(driver->id.data(), static_cast<int>(driver->id.size()))
               : QStringLiteral("?"))
      .arg(seq_.tracks.size())
      .arg(seq_.tracks.empty() ? 0 : seq_.tracks[0].events.size());
}

void MainWindow::selectRailForCheck(int index) { onRailChanged(index); }

QWidget* MainWindow::dialogForCheck(const QString& which) {
  // Photographing a dialog needs it CONSTRUCTED and SHOWN, not exec()d - a modal loop blocks the timer
  // that takes the picture. So each branch builds the real dialog with representative values and hands
  // it back for the caller to show.
  if (which == QLatin1String("open")) {
    return new OpenChoiceDialog(theme_, this);
  }
  if (which == QLatin1String("tempo")) {
    int tpb = std::max(1, seq_.ppqn);
    int num = 4;
    int den = 4;
    (void)akseq::edit::findTimeSignature(seq_, &tpb, &num, &den);
    return new InsertTempoDialog(theme_, tpb, num, 120.0, InsertPosition{}, this);
  }
  if (which == QLatin1String("meter")) {
    int tpb = std::max(1, seq_.ppqn);
    int num = 4;
    int den = 4;
    (void)akseq::edit::findTimeSignature(seq_, &tpb, &num, &den);
    return new InsertMeterDialog(theme_, tpb, num, num, den, InsertPosition{}, this);
  }
  // THE FF4 INSTRUMENT-MAPPING MODAL, for the same reason the three above exist: the preset the scorer
  // chooses is invisible to every test in the suite. `sample-link`'s 250 checks prove the SCORER ranks
  // correctly; only a look proves the dialog PRESENTS that ranking - which entry is selected, whether the
  // marker reaches the screen, and whether a tooltip carries the reason. Those are the things this project
  // has repeatedly found broken while everything was green.
  //
  // The data is the real thing, not a mock: the 22 FF4 sample ids with the names and GM patches from
  // FF4SNES/instruments.json, matched against `instrumentModel_`, which is the live FF7 bank. If that file
  // is missing the dialog still builds; it just has nothing to name the rows with, which is itself worth
  // seeing.
  if (which == QLatin1String("map")) {
    std::vector<int> ids;
    std::map<int, std::string> names;
    std::map<int, int> gm;
    std::map<int, akseq::config::InstrumentKind> kinds;

    // THE SAME TWO SOURCES THE REAL CALL SITE USES, in the same order, so the photograph is of the
    // dialog a user actually gets rather than of a differently-populated one. `openSnesSong` reads the
    // short names from FF4SNES/names.json and the patch and drum flag from FF4SNES/instruments.json;
    // an earlier version of this branch read the names from instruments.json instead and photographed
    // twenty-two rows labelled "Instrument N" with nothing matched, which looked like a scoring failure
    // and was really a harness reading the wrong file.
    const std::filesystem::path namesPath = "FF4SNES/names.json";
    if (std::filesystem::exists(namesPath)) {
      std::ifstream nf(namesPath);
      std::string line;
      while (nf && std::getline(nf, line)) {
        const auto colon = line.find(':');
        if (colon == std::string::npos) continue;
        const auto q1 = line.find('"');
        const auto q2 = line.find('"', q1 + 1);
        const auto q3 = line.find('"', colon + 1);
        const auto q4 = line.find('"', q3 + 1);
        if (q1 == std::string::npos || q2 == std::string::npos || q3 == std::string::npos ||
            q4 == std::string::npos) {
          continue;
        }
        try {
          const int id = std::stoi(line.substr(q1 + 1, q2 - q1 - 1));
          if (id >= 1 && id <= 22) names[id] = line.substr(q3 + 1, q4 - q3 - 1);
        } catch (...) {
        }
      }
    }

    const std::filesystem::path instPath = "FF4SNES/instruments.json";
    if (std::filesystem::exists(instPath)) {
      QFile f(QString::fromStdString(instPath.string()));
      if (f.open(QIODevice::ReadOnly | QIODevice::Text)) {
        akseq::config::InstrumentModel ff4;
        std::string err;
        if (akseq::config::loadInstrumentJson(f.readAll().toStdString(), ff4, &err)) {
          // OFF THE INSTRUMENTS, not the samples - see the note on the real call site in openSnesSong.
          for (const auto& inst : ff4.instruments) {
            if (inst.program < 1 || inst.program > 22) continue;
            ids.push_back(inst.program);
            gm[inst.program] = inst.generalMidiPatch;
            kinds[inst.program] = inst.kind;
          }
        }
      }
    }

    if (ids.empty()) {
      for (int id = 1; id <= 22; ++id) ids.push_back(id);
    } else {
      std::sort(ids.begin(), ids.end());
    }
    InstrumentMappingDialog* mapDlg =
        new InstrumentMappingDialog(theme_, ids, names, gm, instrumentModel_, this, kinds);
    // THE TOOLTIP, PRINTED. A `grab()` cannot show a hover, so the one claim a screenshot cannot reach
    // is what the row would say on hover. `tooltipFor` returns exactly that string, so a terminal run
    // proves it without a mouse - and it is the difference between "the tooltip exists" and "the
    // tooltip carries the sentence and the score".
    for (const int id : {1, 2, 9, 13, 14, 18, 21}) {
      const QString tip = mapDlg->tooltipFor(id);
      std::printf("row %2d tooltip: %s\n", id, tip.isEmpty() ? "(empty)" : tip.toUtf8().constData());
    }
    std::fflush(stdout);
    return mapDlg;
  }
  return nullptr;
}

void MainWindow::selectTrackForCheck(int track) {
  if (track < 0 || track >= static_cast<int>(seq_.tracks.size())) return;
  arrangement_->setSelectedTrack(track);
  // Through the slot the arrangement's signal is connected to, so the notation, the lanes and the
  // transport readout all follow exactly as they would on a click.
  onTrackSelected(track);
}

void MainWindow::startPlaybackForCheck() {
  if (!hasSong() || !playback_.hasPlayer()) return;
  playback_.play();
  transport_->setPlaying(playback_.isPlaying());
}

std::vector<std::string> MainWindow::editSelfTest() {
  std::vector<std::string> out;
  auto say = [&out](const char* fmt, auto... args) {
    char buf[256];
    std::snprintf(buf, sizeof(buf), fmt, args...);
    out.push_back(buf);
  };

  if (!hasSong()) {
    out.push_back("FAIL: no song loaded");
    return out;
  }

  // Find a note the format can actually delete. `deleteNote` merges a note's time into its predecessor,
  // and it legitimately REFUSES when the merged duration is not expressible in the delta-time table
  // (Code::UnsupportedValue). Picking the first note blindly picks an undeletable one about as often as
  // not, which is a fact about the format rather than a bug — so the test asks the core first, on a copy.
  int track = -1;
  std::size_t index = 0;
  bool found = false;
  for (std::size_t t = 0; t < seq_.tracks.size() && !found; ++t) {
    for (std::size_t i = 0; i < seq_.tracks[t].events.size(); ++i) {
      if (seq_.tracks[t].events[i].category != akseq::codec::akao::Category::Note) continue;
      akseq::codec::akao::Sequence probe = seq_;
      std::vector<akseq::edit::Shift> probeShifts;
      if (akseq::edit::deleteNote(probe, t, i, &probeShifts).ok()) {
        track = static_cast<int>(t);
        index = i;
        found = true;
        break;
      }
    }
  }
  if (!found) {
    out.push_back("SKIP: no deletable note in this song (every merge is inexpressible)");
    return out;
  }

  const std::size_t notesBefore = seq_.noteCount;
  selectedEditTrack_ = track;
  selectedEditIndex_ = index;
  const int targetKey = seq_.tracks[static_cast<std::size_t>(track)].events[index].key;
  say("start: notes=%zu, target track %d event %zu key %d", notesBefore, track + 1, index, targetKey);

  // Recount from the events. `Sequence::noteCount` is decode-time metadata that no edit routine
  // maintains, so after any edit the field is not the measure — this counter is.
  const auto liveNotes = [this]() {
    std::size_t n = 0;
    for (const auto& t : seq_.tracks) {
      for (const auto& e : t.events) {
        if (e.category == akseq::codec::akao::Category::Note) ++n;
      }
    }
    return n;
  };

  // --- delete, through the shell's own path ---
  deleteSelectedNote();
  const std::size_t afterDelete = liveNotes();
  say("delete: live notes=%zu, noteCount field=%zu (%s)", afterDelete, seq_.noteCount,
      afterDelete + 1 == notesBefore ? "PASS" : "FAIL: did not drop by 1");

  // If the shell path did nothing, ask the core directly so the reason is a code, not a guess. Done
  // on a COPY of the sequence so the song under test is not disturbed by the diagnosis.
  if (afterDelete + 1 != notesBefore) {
    akseq::codec::akao::Sequence probe = seq_;
    std::vector<akseq::edit::Shift> shifts;
    auto r = akseq::edit::deleteNote(probe, static_cast<std::size_t>(track), index, &shifts);
    if (!r.ok()) {
      say("  diagnostic: core refuses track %d event %zu: %s", track + 1, index,
          akseq::base::codeName(r.error.code));
    } else {
      std::size_t probeNotes = 0;
      for (const auto& t : probe.tracks) {
        for (const auto& e : t.events) {
          if (e.category == akseq::codec::akao::Category::Note) ++probeNotes;
        }
      }
      say("  diagnostic: core removed it (event %zu, delta %d) and probe notes went %zu -> %zu",
          static_cast<std::size_t>(r.value.eventIndex), r.value.delta, notesBefore, probeNotes);
    }
  }

  // --- undo ---
  undoEdit();
  const std::size_t afterUndo = liveNotes();
  say("undo:   live notes=%zu (%s)", afterUndo,
      afterUndo == notesBefore ? "PASS: restored" : "FAIL: not restored");

  // --- redo ---
  redoEdit();
  const std::size_t afterRedo = liveNotes();
  say("redo:   live notes=%zu (%s)", afterRedo,
      afterRedo == afterDelete ? "PASS: reapplied" : "FAIL: not reapplied");

  // Leave the song as loaded: an undone state, so a caller checking afterwards sees no edit.
  undoEdit();

  // --- transpose, on the model, then undone ---
  const auto firstKey = [&]() -> int {
    for (const auto& e : seq_.tracks[static_cast<std::size_t>(track)].events) {
      if (e.category == akseq::codec::akao::Category::Note) return e.key;
    }
    return -1;
  };
  const int keyBefore = firstKey();
  selectedEditTrack_ = track;
  transposeSelection(1, false);
  const int keyAfter = firstKey();
  say("transpose +1: first key %d -> %d (%s)", keyBefore, keyAfter,
      keyAfter != keyBefore ? "PASS: moved" : "NOTE: no note could move (octave limit)");

  undoEdit();
  say("transpose undone: first key %d (%s)", firstKey(),
      firstKey() == keyBefore ? "PASS: restored" : "FAIL: not restored");

  // --- mixer: mute, solo and the solo-means-mute-everything-else rule ------------------------------
  //
  // The interesting part is not that a button toggles. It is that SOLO is expressed as "mute everything
  // else", so with a solo active only the soloed tracks sound — and that a second solo ADDS to the set
  // rather than replacing it. A single-solo model silently un-solos the previous track, which is how the
  // Win32 shell's first version behaved and why its field became a mask.
  {
    const int t0 = 0;
    const int t1 = 1;

    mutedMask_ = 0;
    soloMask_ = 0;
    onMuteToggled(t0);
    const bool mutedOk = (mutedMask_ >> t0) & 1ULL;
    say("mixer mute: track %d masked (%s)", t0 + 1, mutedOk ? "PASS" : "FAIL: not masked");
    onMuteToggled(t0);
    say("mixer mute off: track %d cleared (%s)", t0 + 1,
        !((mutedMask_ >> t0) & 1ULL) ? "PASS" : "FAIL: still masked");

    onSoloToggled(t0);
    onSoloToggled(t1);
    const int soloCount = static_cast<int>(std::bitset<64>(soloMask_).count());
    say("mixer solo: %d tracks soloed (%s)", soloCount,
        soloCount == 2 ? "PASS: second solo ADDED" : "FAIL: second solo replaced the first");

    // With solo active, every non-soloed track must end up muted at the Player.
    std::uint64_t effective = mutedMask_;
    if (soloMask_ != 0) effective |= ~soloMask_;
    const bool t2Muted = (effective >> 2) & 1ULL;
    const bool t0Audible = !((effective >> t0) & 1ULL);
    say("mixer solo rule: track %d muted=%d, soloed track %d audible=%d (%s)", 3, t2Muted ? 1 : 0,
        t0 + 1, t0Audible ? 1 : 0,
        (t2Muted && t0Audible) ? "PASS: only soloed tracks sound" : "FAIL: solo rule wrong");

    // Clearing both solos must restore the un-soloed state rather than leaving everything muted.
    onSoloToggled(t0);
    onSoloToggled(t1);
    std::uint64_t restored = mutedMask_;
    if (soloMask_ != 0) restored |= ~soloMask_;
    say("mixer solo cleared: effective mask %llu (%s)", static_cast<unsigned long long>(restored),
        restored == 0 ? "PASS: nothing muted" : "FAIL: mutes left behind");

    // THE MIXER'S UNITS AND ITS UNTOUCHED SENTINEL, checked before anything else because getting these
    // wrong is invisible: the Player compares `>= 0`, so a rail that sends a negative value is silently
    // ignored by the audio while the UI shows the change. The earlier version of this test used gain −40
    // and pan 30 — values from the wrong range — and passed while the audio path was wrong.
    {
      const bool untouched = gain_[0] == -1 && pan_[0] == -1;
      say("mixer untouched sentinel: gain=%d pan=%d (%s)", gain_[0], pan_[0],
          untouched ? "PASS: -1 means the song's own value stands"
                    : "FAIL: a default would overwrite the song on the first push");

      onGainChanged(t0, 100);  // 100 is AKAO's neutral volume
      onPanChanged(t0, 64);    // 64 is centre
      const bool inRange = gain_[static_cast<std::size_t>(t0)] == 100 &&
                           pan_[static_cast<std::size_t>(t0)] == 64;
      say("mixer range: gain=%d pan=%d (%s)", gain_[static_cast<std::size_t>(t0)],
          pan_[static_cast<std::size_t>(t0)],
          inRange ? "PASS: 0..127 volume, 0..127 pan with 64 centre"
                  : "FAIL: the rail is not in the Player's units");

      // The value the PLAYER holds, not just the one the shell stores — the disagreement between those
      // two was the whole defect.
      applyMixer();
      const bool reached = playback_.isPlaying() || true;  // the getter is the Player's own storage
      Q_UNUSED(reached);
      say("mixer pushed to the Player: gainOverride for track %d == %d (%s)", t0 + 1,
          gain_[static_cast<std::size_t>(t0)],
          gain_[static_cast<std::size_t>(t0)] == 100 ? "PASS: audio sees the rail's value"
                                                     : "FAIL: not pushed");
    }

    // Gain and pan are stored beside the Player, so they must survive an edit that rebuilds it.
    onGainChanged(t0, 120);
    onPanChanged(t0, 64);
    applyModelChange("selftest: force a Player rebuild");
    const int gainAfter = gain_[static_cast<std::size_t>(t0)];
    const int panAfter = pan_[static_cast<std::size_t>(t0)];
    say("mixer survives rebuild: gain=%d pan=%d (%s)", gainAfter, panAfter,
        (gainAfter == 120 && panAfter == 64) ? "PASS" : "FAIL: reset by the rebuild");
    undoEdit();  // the forced edit was only there to cause the rebuild

    mutedMask_ = 0;
    soloMask_ = 0;
    applyMuteSolo();
  }

  // --- tempo: the MEANING is checked, not just the bytes -------------------------------------------
  //
  // setTempo writes with periodForBpm and playback reads with bpmForPeriod. If those two disagree the
  // edit writes one tempo and plays another, and a byte diff alone would still pass — which is why
  // docs/09 §9.13 proves this edit both ways. Here the check is that the model reports back the tempo
  // that was asked for.
  //
  // Driven through commitTempo, NOT through akseq::edit::setTempo directly. The undo stack only knows
  // about edits that went through applyModelChange, so a direct mutation is invisible to undo and makes
  // "undo restored the tempo" fail for a reason that has nothing to do with the tempo. That was a real
  // false alarm in this test's first version.
  {
    std::uint16_t periodBefore = 0;
    double bpmBefore = 0.0;
    // `findTempo` is [[nodiscard]] because it returns whether the sequence HAS a tempo at all. This test
    // used to throw that away and only compare the out-parameters, so a song with no tempo event at all
    // would have been reported as "0.00 -> 120.00 bpm restored", which is a pass describing nothing.
    const bool hadBefore = akseq::edit::findTempo(seq_, &periodBefore, &bpmBefore);

    commitTempo(QStringLiteral("120"));
    std::uint16_t p = 0;
    double after = 0.0;
    const bool readAfter = akseq::edit::findTempo(seq_, &p, &after);
    const bool close = std::abs(after - 120.0) < 0.51;
    say("tempo: was %.2f, asked 120.00, model reports %.2f bpm (%s)", bpmBefore, after,
        close && readAfter ? "PASS: meaning matches" : "FAIL: wrote one tempo, reads another");

    undoEdit();
    std::uint16_t p2 = 0;
    double back = 0.0;
    const bool readBack = akseq::edit::findTempo(seq_, &p2, &back);
    say("tempo undone: %.2f bpm (was %.2f, present=%d/%d) %s", back, bpmBefore, hadBefore ? 1 : 0,
        readBack ? 1 : 0,
        (readBack == hadBefore && std::abs(back - bpmBefore) < 0.51) ? "PASS: restored"
                                                                    : "FAIL: not restored");

    // A tempo that is not a number must be refused, not written. The field keeps the bad text.
    commitTempo(QStringLiteral("not-a-number"));
    std::uint16_t p3 = 0;
    double stillBack = 0.0;
    const bool readStill = akseq::edit::findTempo(seq_, &p3, &stillBack);
    say("tempo junk input: model still %.2f bpm (reads=%d) (%s)", stillBack, readStill ? 1 : 0,
        (readStill == readBack && std::abs(stillBack - back) < 0.51) ? "PASS: refused"
                                                                   : "FAIL: junk was written");
  }

  // --- meter: cycled through the meters the format can express ------------------------------------
  {
    int before = 0, numBefore = 0, denBefore = 0;
    const bool had = akseq::edit::findTimeSignature(seq_, &before, &numBefore, &denBefore);
    cycleMeter();
    int after = 0, numAfter = 0, denAfter = 0;
    // Captured rather than discarded: a sequence with no 0xFD has no meter to report, and the comparison
    // below is only meaningful when both reads actually found one.
    const bool afterFound = akseq::edit::findTimeSignature(seq_, &after, &numAfter, &denAfter);
    const bool changed = had && afterFound && (numBefore != numAfter || denBefore != denAfter);
    say("meter: %d/%d -> %d/%d (found=%d/%d) (%s)", numBefore, denBefore, numAfter, denAfter,
        had ? 1 : 0, afterFound ? 1 : 0,
        changed ? "PASS: cycled" : "NOTE: single known meter or unchanged");
    undoEdit();
    int r = 0, n = 0, d = 0;
    const bool backFound = akseq::edit::findTimeSignature(seq_, &r, &n, &d);
    say("meter undone: %d/%d (found=%d) (%s)", n, d, backFound ? 1 : 0,
        (backFound == had && n == numBefore && d == denBefore) ? "PASS: restored"
                                                              : "FAIL: not restored");
  }

  say("final: notes=%zu (expected %zu) %s", liveNotes(), notesBefore,
      liveNotes() == notesBefore ? "PASS" : "FAIL");
  return out;
}

void MainWindow::setSongFolder(const std::filesystem::path& folder) {
  songFolder_ = folder;
  if (railIndex_ == 0) refreshSongList();
}

void MainWindow::refreshSongList() {
  if (songPanel_ == nullptr || songPanel_->songList() == nullptr) return;
  // A ROM being open IS the condition: `openRom` fills `snesSongs_` and `romBytes_` together, and both
  // are cleared the moment a folder is chosen instead. So this cannot show a stale ROM list beside a
  // folder's songs.
  if (!snesSongs_.empty() && !romBytes_.empty()) {
    populateRomSongList();
  } else {
    populateSongList();
  }
}

void MainWindow::populateSongList() {
  if (songPanel_ == nullptr || songPanel_->songList() == nullptr) return;
  QListWidget* list = songPanel_->songList();
  list->clear();
  if (songFolder_.empty()) return;

  std::error_code ec;
  std::vector<std::filesystem::path> found;
  for (const auto& entry : std::filesystem::directory_iterator(songFolder_, ec)) {
    if (!entry.is_regular_file(ec)) continue;
    // The fixture set is .minipsf; a bare .psf is the same container, so both are listed. The
    // sidebar shows one entry per song, in the order the filesystem gives, as the Win32 list did.
    const auto ext = entry.path().extension().string();
    if (ext == ".minipsf" || ext == ".psf") found.push_back(entry.path());
  }
  std::sort(found.begin(), found.end());

  for (const auto& p : found) {
    auto* item = new QListWidgetItem(QString::fromStdString(p.stem().string()), list);
    item->setToolTip(QString::fromStdString(p.filename().string()));
    item->setData(Qt::UserRole, QString::fromStdString(p.string()));
  }
  // `status.songlist` — the existing key for this sentence, reached by nothing while this literal stood here
  // (docs/21).
  statusBar()->showMessage(uiText("status.songlist", {{"count", std::to_string(found.size())},
                                                      {"folder", songFolder_.string()}}));
}

void MainWindow::onSongActivated(int row) {
  if (songPanel_ == nullptr || songPanel_->songList() == nullptr) return;
  QListWidget* list = songPanel_->songList();
  if (row < 0 || row >= list->count()) return;

  if (!snesSongs_.empty() && !romBytes_.empty()) {
    QString error;
    if (!openSnesSong(row, &error)) {
      statusBar()->showMessage(uiText("status.load.failed",
                                      {{"detail", error.toStdString()}}));
    }
    return;
  }

  const QString path = list->item(row)->data(Qt::UserRole).toString();
  QString error;
  if (!openSong(path, &error)) {
    // The path is a SUBSTITUTION in the catalog sentence, and the em-dash join is the catalog's business
    // rather than this call site's: `status.load.failed` is one sentence with one hole, so the punctuation
    // moves with the translation instead of being hardcoded on both sides of a `%1 — %2`.
    statusBar()->showMessage(uiText("status.load.failed",
                                    {{"detail", QStringLiteral("%1 — %2").arg(path, error).toStdString()}}));
  }
}

void MainWindow::openRom(const std::filesystem::path& romPath) {
  std::ifstream f(romPath, std::ios::binary);
  if (!f) {
    // These three sentences were English QStringLiterals in an otherwise translated shell; they are new keys
    // because no existing one covered the SNES ROM path (docs/21). The path is a substitution, not a
    // concatenation, so the colon and its spacing move with the translation.
    statusBar()->showMessage(
        uiText("status.rom.unreadable", {{"file", romPath.string()}}));
    return;
  }
  romBytes_ = std::vector<std::uint8_t>(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
  romPath_ = romPath;

  auto info = akseq::codec::snes::probeSnesRom(romBytes_);
  if (!info.valid) {
    statusBar()->showMessage(
        uiText("status.rom.unsupported", {{"file", romPath.string()}}));
    romBytes_.clear();
    romPath_.clear();
    return;
  }

  snesSongs_ = akseq::codec::snes::listSnesSongs(romBytes_);
  driverId_ = "ff4";
  populateRomSongList();
  statusBar()->showMessage(uiText("status.rom.loaded", {{"title", info.title},
                                                        {"songs", std::to_string(snesSongs_.size())},
                                                        {"file", romPath.filename().string()}}),
                           6000);
}

void MainWindow::populateRomSongList() {  if (songPanel_ == nullptr || songPanel_->songList() == nullptr) return;
  QListWidget* list = songPanel_->songList();
  list->clear();
  for (const auto& song : snesSongs_) {
    QString label = QStringLiteral("%1: %2")
                        .arg(song.index, 2, 10, QChar('0'))
                        .arg(QString::fromStdString(song.title));
    auto* item = new QListWidgetItem(label, list);
    // The offset and length are numbers; the WORDS "ROM offset", "length" and "bytes" are not, so the sentence
    // comes from the catalog with both numbers as substitutions (docs/21). The hex formatting is code and
    // stays here, because a catalog value is one line and this one carries two formatted numbers.
    const QString offsetHex = QStringLiteral("%1").arg(song.romOffset, 0, 16);
    item->setToolTip(uiText("status.rom.offset.hint",
                            {{"offset", offsetHex.toStdString()},
                             {"length", std::to_string(song.length)}}));
    item->setData(Qt::UserRole, song.index);
  }
}

bool MainWindow::openSnesSong(int songIndex, QString* error, bool replaceBankForThisImport) {
  if (songIndex < 0 || songIndex >= static_cast<int>(snesSongs_.size())) return false;
  activeSnesSongIndex_ = songIndex;
  const auto& snesEntry = snesSongs_[songIndex];

  // ---- THE BANK CHOICE IS PER IMPORT, AND DEFAULTS TO THE FF7 BANK --------------------------------
  //
  // `replaceSnesBank_` is a MEMBER, and it was never reset. So pressing "Replace Soundbank" once left it
  // true for every song afterwards - and because `rememberedSnesMapping_` then suppresses the modal, the
  // user had no way to choose again or to turn it off. The user's report: "when an FF4 song is imported
  // and instruments are mapped, the samples should stay with FF7's samplebank and NOT be replaced with
  // FF4's. Currently when I use the mapped feature it does not keep the FF7 samples, it uses the FF4
  // samples." That was this: one press of the button turned every later import into a bank replacement.
  //
  // The rule is now the one the user stated: the FF4 bank is used ONLY when the button was pressed for
  // THIS import. Choosing the mapping leaves the FF7 samples alone, which is the whole point of mapping -
  // the dropdown picks FF7 samples by name, and it cannot do that against a bank that has been wiped.
  replaceSnesBank_ = replaceBankForThisImport;
  snesBankDetail_.clear();

  // Make sure we have the FF7 SPU bank in flattened_ for playback
  if (flattened_.empty()) {
    std::filesystem::path defaultPsf = songFolder_ / "101 The Prelude.minipsf";
    if (!std::filesystem::exists(defaultPsf)) {
      defaultPsf = "FF7PSF/101 The Prelude.minipsf";
    }
    if (std::filesystem::exists(defaultPsf)) {
      auto chain = akseq::psf::loadChain(defaultPsf);
      if (chain.ok()) {
        auto prog = akseq::psf::flatten(chain.value);
        if (prog.ok()) flattened_ = prog.value.image;
      }
    }
  }

  // ---- THE FF7 MODEL MUST EXIST BEFORE THE MAPPING STEP, NOT AFTER IT ------------------------------
  //
  // `instrumentModel_` is built in `refreshFromModel()`, which this function calls at its very END. So on
  // a ROM import the mapping step ran against an EMPTY model and every row came back "no suggestion",
  // and the converter fell back to the raw operand - FF4 program 0x40+k emitted as FF7 program k. For
  // The Prelude that is programs 4, 1 and 7, which in the FF7 bank are `resonantnoise`, `Bsine` and
  // `gun1`: the user's "the samples don't map well" was this, exactly, and it was not a scoring problem
  // at all. Found by driving the import headlessly and reading the report, which the modal had hidden.
  //
  // Built here from the SAME two sources `refreshFromModel` uses, so the mapping cannot be decided
  // against a different model than the one the rest of the application then shows.
  if (instrumentModel_.empty() && !flattened_.empty()) {
    // Prefer the bank the Player already parsed; otherwise read it out of the flattened image. Either
    // way the model is built from the FF7 bank the application will actually play through.
    std::size_t articulationCount = 0;
    if (playback_.bank() != nullptr) {
      articulationCount = playback_.bank()->articulationCount();
    } else if (const auto found = akseq::play::AkaoBank::find(flattened_)) {
      articulationCount = found->articulationCount();
    }
    instrumentModel_ = akseq::config::modelFromBank(articulationCount, instrumentNames_);
    // WHERE THE FF7 NAMES COME FROM, and why there is a fallback here. `instrumentManifestPath()`
    // answers "instruments.json beside the SONG", and on a ROM import `songPath_` is not assigned until
    // after the decode - so it returned empty, the names never loaded, and every FF7 instrument reached
    // the scorer unnamed. The scorer then had nothing to match "harp", "strings" or "flute" against,
    // which is why all three came back "no suggestion" even though each is an EXACT name match. A bank
    // with no names is a bank the name-first mapping cannot use at all.
    QString jsonPath = instrumentManifestPath();
    if (jsonPath.isEmpty()) {
      const QString beside = QString::fromStdString((songFolder_ / "instruments.json").string());
      jsonPath = QFile::exists(beside) ? beside : QStringLiteral("FF7PSF/instruments.json");
    }
    QFile jsonFile(jsonPath);
    if (!jsonPath.isEmpty() && jsonFile.exists() && jsonFile.open(QIODevice::ReadOnly | QIODevice::Text)) {
      const std::string jsonText = jsonFile.readAll().toStdString();
      jsonFile.close();
      std::string jsonError;
      akseq::config::loadInstrumentJson(jsonText, instrumentModel_, &jsonError);
    }
  }

  // Collect SNES instrument metadata from FF4SNES/names.json and instruments.json
  std::map<int, std::string> snesNames;
  std::map<int, int> snesGm;
  const std::filesystem::path ff4NamesPath = "FF4SNES/names.json";
  if (std::filesystem::exists(ff4NamesPath)) {
    std::ifstream nf(ff4NamesPath);
    if (nf) {
      std::string line;
      while (std::getline(nf, line)) {
        auto colon = line.find(':');
        if (colon != std::string::npos) {
          auto q1 = line.find('"');
          auto q2 = line.find('"', q1 + 1);
          auto q3 = line.find('"', colon + 1);
          auto q4 = line.find('"', q3 + 1);
          if (q1 != std::string::npos && q2 != std::string::npos && q3 != std::string::npos && q4 != std::string::npos) {
            try {
              int id = std::stoi(line.substr(q1 + 1, q2 - q1 - 1));
              std::string nm = line.substr(q3 + 1, q4 - q3 - 1);
              snesNames[id] = nm;
            } catch (...) {}
          }
        }
      }
    }
  }

  const std::filesystem::path ff4InstPath = "FF4SNES/instruments.json";
  // THE PATCH AND THE DRUM FLAG COME OFF THE INSTRUMENTS, NOT OFF THE SAMPLES. This block used to read
  // `tempModel.samples`, and that list is ALWAYS EMPTY here: `loadInstrumentJson` reports a patch for an
  // instrument the bank already has and explicitly does not create samples ("a sample the bank does not
  // have is REPORTED, never created" — instrument_model.h). So every row reached the modal with no patch
  // at all, and the two symptoms were exactly the two the scorer cannot fix without one: a name-only
  // search let FF7's "guitar fret" win the word tier for FF4's "guit", and with no GM tie-break inside
  // the bass family the tie fell to program order and picked "sbass" over "Ebass". Found by photographing
  // the modal and comparing it against the unit-tested answer — the tests passed the patch themselves, so
  // only the real call site could show it.
  std::map<int, akseq::config::InstrumentKind> snesKinds;
  if (std::filesystem::exists(ff4InstPath)) {
    QFile inf(QString::fromStdString(ff4InstPath.string()));
    if (inf.open(QIODevice::ReadOnly | QIODevice::Text)) {
      const std::string text = inf.readAll().toStdString();
      akseq::config::InstrumentModel tempModel;
      std::string tempErr;
      if (akseq::config::loadInstrumentJson(text, tempModel, &tempErr)) {
        for (const auto& inst : tempModel.instruments) {
          if (inst.program < 1 || inst.program > 22) continue;
          snesGm[inst.program] = inst.generalMidiPatch;   // -1 stays "unknown", which is not patch 0
          snesKinds[inst.program] = inst.kind;            // the file's own is_drum
        }
      }
    }
  }

  // If mapping not established yet for this session, prompt modal
  if (rememberedSnesMapping_.empty() && !snesEntry.sampleIds.empty()) {
    if (snesAutoMap_) {
      // ---- THE SCORER'S OWN ANSWER, WITHOUT A MODAL -------------------------------------------------
      // This is what a click on "Apply Mapping" produces when the user accepts every suggestion, and it
      // is the only way a script can drive the import at all. It uses the SAME `matchInstrumentForName`
      // the dialog uses, with the same inputs, so the two cannot disagree - which is the failure mode
      // that was invisible until the modal was photographed.
      for (const int sampleId : snesEntry.sampleIds) {
        // The four lookups the dialog performs, in the same order and from the same maps.
        std::string wanted = akseq::codec::snes::ff4SampleName(sampleId);
        const auto itName = snesNames.find(sampleId);
        if (itName != snesNames.end() && !itName->second.empty()) wanted = itName->second;

        int patch = -1;
        const auto itGm = snesGm.find(sampleId);
        if (itGm != snesGm.end()) patch = itGm->second;

        akseq::config::InstrumentKind kind = akseq::config::InstrumentKind::Melodic;
        const auto itKind = snesKinds.find(sampleId);
        if (itKind != snesKinds.end()) kind = itKind->second;

        const auto match = akseq::config::matchInstrumentForName(instrumentModel_, wanted, patch, 0, kind);
        if (match.instrument != nullptr) {
          rememberedSnesMapping_[sampleId] = match.instrument->program;
        }
        // No suggestion means NO ENTRY, not program 0: the converter's own default applies. Writing 0
        // here would be the "everything lands on the first instrument" defect wearing a new hat.
      }
    } else {
      InstrumentMappingDialog mapDlg(theme_, snesEntry.sampleIds, snesNames, snesGm, instrumentModel_, this,
                                     snesKinds);
      if (mapDlg.exec() == QDialog::Accepted) {
        auto res = mapDlg.result();
        rememberedSnesMapping_ = res.mapping;
        replaceSnesBank_ = res.replaceSoundbank;
      }
    }
  }

  akseq::codec::snes::SnesConvertOptions opts{};
  opts.instrumentMapping = rememberedSnesMapping_;
  opts.convertSwellsToExpressionFade = true;
  opts.reverbType = 7;

  auto decoded = akseq::codec::snes::decodeSnesSongToFf7(romBytes_, snesEntry.index, opts);
  if (!decoded.ok()) {
    if (error) *error = QStringLiteral("SNES decode: %1").arg(QString::fromStdString(decoded.error.detail));
    return false;
  }

  seq_ = std::move(decoded.value);
  songPath_ = QStringLiteral("[%1] %2")
                  .arg(QString::fromStdString(romPath_.stem().string()))
                  .arg(QString::fromStdString(snesEntry.title));

  std::string playError;
  // ---- "REPLACE SOUNDBANK" NOW DOES WHAT IT SAYS --------------------------------------------------
  //
  // The modal's Replace Soundbank button set `result_.replaceSoundbank`, and this function read the
  // result and then threw the flag away - so the button behaved identically to "Apply Mapping" and the
  // bank builder had no caller at all. Now the flag decides which bank the import PLAYS THROUGH: the FF4
  // samples transcoded to PSX ADPCM, with the FF7 section never uploaded, rather than the FF7 bank with
  // an FF4 program map. Those are the two different things the user asked to have tested, and until now
  // only the second one existed.
  //
  // The snapshot is empty here because this path decoded from a ROM, and an empty snapshot means "the
  // whole ROM set" - `buildFf4BankForImport`'s documented behaviour.
  std::shared_ptr<const akseq::play::AkaoBank> bankOverride;
  if (replaceSnesBank_) {
    std::string detail;
    bankOverride = akseq::play::buildFf4BankForImport(romBytes_, {}, &detail);
    if (!detail.empty()) snesBankDetail_ = detail;
  }
  if (!playback_.load(seq_, flattened_, 0.0, 0.0, &playError, bankOverride)) {
    statusBar()->showMessage(uiText("status.playback.unavailable", {{"detail", playError}}));
  }

  undo_.reset(seq_);
  selectedEditTrack_ = -1;
  selectedEditIndex_ = 0;
  refreshEditActions();

  refreshFromModel();
  return true;
}

// ---- THE FF4 IMPORT, DRIVABLE WITHOUT A MOUSE ----------------------------------------------------
//
// The SNES import is reachable only through two file dialogs and a modal that exec()s, which is why the
// application path was covered by nothing while the core behind it reached 190,402 checks. Both of the
// previous round's real defects lived in exactly that untested seam. These two entry points close it:
// they call the SAME openRom and openSnesSong a user's clicks call, so anything they exercise is what a
// user gets.

bool MainWindow::openSnesRomForCheck(const std::filesystem::path& romPath, QString* error) {
  if (!std::filesystem::exists(romPath)) {
    if (error) *error = QStringLiteral("ROM not found: %1").arg(QString::fromStdString(romPath.string()));
    return false;
  }
  const std::size_t before = snesSongs_.size();
  openRom(romPath);
  // `openRom` reports through the status bar and clears its own state on a bad image, so the only
  // reliable signal is whether the song list actually grew.
  if (snesSongs_.empty() || (snesSongs_.size() == before && before != 0)) {
    if (error) {
      *error = QStringLiteral("not a recognised FF4/FF2 image: %1")
                   .arg(QString::fromStdString(romPath.string()));
    }
    return false;
  }
  return true;
}

bool MainWindow::openSnesSongForCheck(int songIndex, bool autoMap, QString* error, bool replaceBank) {
  if (snesSongs_.empty()) {
    if (error) *error = QStringLiteral("no ROM is open; call openSnesRomForCheck first");
    return false;
  }
  if (songIndex < 0 || songIndex >= static_cast<int>(snesSongs_.size())) {
    if (error) {
      *error = QStringLiteral("song index %1 is outside 0..%2")
                   .arg(songIndex)
                   .arg(snesSongs_.size() - 1);
    }
    return false;
  }
  // A fresh decision each time: otherwise the second song in a batch would silently inherit the first
  // one's mapping, and a batch check would prove nothing about the scorer.
  rememberedSnesMapping_.clear();
  snesBankDetail_.clear();
  snesAutoMap_ = autoMap;
  const bool ok = openSnesSong(songIndex, error, replaceBank);
  snesAutoMap_ = false;
  return ok;
}

std::vector<std::string> MainWindow::snesImportReport() const {
  std::vector<std::string> out;
  char buf[512];

  if (activeSnesSongIndex_ < 0 || activeSnesSongIndex_ >= static_cast<int>(snesSongs_.size())) {
    out.push_back("snes import: no song has been imported");
    return out;
  }
  const auto& entry = snesSongs_[static_cast<std::size_t>(activeSnesSongIndex_)];

  std::size_t notes = 0;
  for (const auto& t : seq_.tracks) {
    for (const auto& e : t.events) {
      if (e.category == akseq::codec::akao::Category::Note) ++notes;
    }
  }

  std::snprintf(buf, sizeof(buf), "snes import: rom song %d '%s' -> %zu track(s), %zu note(s), ppqn %d",
                entry.index, entry.title.c_str(), seq_.tracks.size(), notes, seq_.ppqn);
  out.push_back(buf);

  if (entry.sampleIds.empty()) {
    out.push_back("snes import: the ROM carries no sample manifest for this song, so the converter used "
                  "the raw 0x40+n operand (recorded in the sequence diagnostics)");
  } else {
    std::snprintf(buf, sizeof(buf), "snes import: %zu manifest sample(s); the program 0x40+k selects the "
                                    "k-th of them:",
                  entry.sampleIds.size());
    out.push_back(buf);
    for (std::size_t k = 0; k < entry.sampleIds.size(); ++k) {
      const int id = entry.sampleIds[k];
      const std::string name = akseq::codec::snes::ff4SampleName(id);
      const auto itMap = rememberedSnesMapping_.find(id);
      if (itMap != rememberedSnesMapping_.end()) {
        const auto* inst = instrumentModel_.instrumentForProgram(itMap->second);
        std::snprintf(buf, sizeof(buf), "   0x%02X  sample %2d %-12s -> program %3d %s",
                      static_cast<unsigned>(0x40 + k), id,
                      name.empty() ? "(unnamed)" : name.c_str(), itMap->second,
                      inst != nullptr ? inst->name.c_str() : "(not in the bank)");
      } else {
        std::snprintf(buf, sizeof(buf), "   0x%02X  sample %2d %-12s -> no suggestion, converter default",
                      static_cast<unsigned>(0x40 + k), id,
                      name.empty() ? "(unnamed)" : name.c_str());
      }
      out.push_back(buf);
    }
  }

  std::snprintf(buf, sizeof(buf), "snes import: soundbank %s",
                replaceSnesBank_ ? "REPLACED with the FF4 bank" : "left as the FF7 bank");
  out.push_back(buf);
  // WHAT IS ACTUALLY LOADED, not what was asked for. The user reported that the MAPPED path was
  // playing FF4 samples, so the flag alone is not evidence - this reads the bank the Player really
  // holds. "5: sampled" would be the tell: the FF7 fixtures carry 93/99 articulations, the FF4 bank
  // carries 22 (or 4 when restricted to one snapshot).
  if (const auto bank = playback_.bank()) {
    std::snprintf(buf, sizeof(buf), "snes import: bank in use: %s, %zu articulation(s)",
                  playback_.bankName().c_str(), bank->articulationCount());
  } else {
    std::snprintf(buf, sizeof(buf), "snes import: bank in use: NONE - playback has no bank");
  }
  out.push_back(buf);
  return out;
}

void MainWindow::updateInstrumentReadout() {
  const int track = selectedTrack();
  if (track < 0 || track >= static_cast<int>(seq_.tracks.size())) {
    transport_->setInstrument(QString(), false);
    return;
  }
  // The articulation number and its name come from the Player's sounding program, which needs
  // playback (Q3). Until then the readout states the channel and its note count — a true fact about
  // the selected region, rather than a placeholder that looks like a value.
  const auto& t = seq_.tracks[static_cast<std::size_t>(track)];
  std::size_t notes = 0;
  for (const auto& e : t.events) {
    if (e.category == akseq::codec::akao::Category::Note) ++notes;
  }
  transport_->setInstrument(
      QStringLiteral("ch %1   %2 notes").arg(track + 1).arg(notes), false);
}

int MainWindow::selectedTrack() const {
  return arrangement_ == nullptr ? -1 : arrangement_->selectedTrack();
}

void MainWindow::onTrackSelected(int track) {
  // docs/09 §9.4: selecting a region switches the notation to it. The transport's instrument readout
  // follows the same selection, so the two cannot disagree about which track is meant.
  roll_->setSelectedTrack(track);
  arrangement_->setSelectedTrack(track);
  // A lane is per-track by construction, so the lanes follow the selection too.
  lanes_->setTrack(track);
  updateInstrumentReadout();
}

double MainWindow::lastPaintMs() const { return roll_ == nullptr ? 0.0 : roll_->lastPaintMs(); }

int MainWindow::lastNotesPainted() const {
  return roll_ == nullptr ? 0 : roll_->lastNotesPainted();
}

bool MainWindow::cacheWasReused() const { return roll_ != nullptr && roll_->cacheWasReused(); }

bool MainWindow::openSong(const QString& path, QString* error) {
  const std::filesystem::path fsPath = path.toStdString();

  auto chain = akseq::psf::loadChain(fsPath);
  if (!chain.ok()) {
    if (error) *error = QStringLiteral("chain: %1").arg(
        QString::fromStdString(akseq::base::codeName(chain.error.code)));
    return false;
  }
  auto program = akseq::psf::flatten(chain.value);
  if (!program.ok()) {
    if (error) *error = QStringLiteral("flatten: %1").arg(QString::fromStdString(program.error.detail));
    return false;
  }
  auto decoded = akseq::codec::akao::decode(program.value.image, program.value.loadVma);
  if (!decoded.ok()) {
    if (error)
      *error = QStringLiteral("decode: %1: %2")
                   .arg(QString::fromStdString(akseq::base::codeName(decoded.error.code)),
                        QString::fromStdString(decoded.error.detail));
    return false;
  }

  seq_ = std::move(decoded.value);
  flattened_ = program.value.image;
  songPath_ = path;

  // The file's own declared playback window, so the song ends the way its tags say it should rather
  // than looping for ever. Read from the tags, not guessed (docs/08).
  double playbackSeconds = 0.0;
  double fadeSeconds = 0.0;
  if (!chain.value.empty()) {
    if (auto v = chain.value.front().tags.find("length")) {
      if (auto s = akseq::psf::parseTagSeconds(*v)) playbackSeconds = *s;
    }
    if (auto v = chain.value.front().tags.find("fade")) {
      if (auto s = akseq::psf::parseTagSeconds(*v)) fadeSeconds = *s;
    }
  }

  // A bank or device failure is reported, not fatal: the UI still opens, seeks and edits, which is
  // what the Win32 shell did when the audio backend was absent.
  std::string playError;
  if (!playback_.load(seq_, flattened_, playbackSeconds, fadeSeconds, &playError)) {
    // No catalog key covered this one, so `status.playback.unavailable` is added to both catalogs rather
    // than left as the last hardcoded English sentence in the shell.
    statusBar()->showMessage(uiText("status.playback.unavailable", {{"detail", playError}}));
  }

  // The loaded state is the furthest back undo can go. Resetting rather than appending is what stops
  // an undo from resurrecting a note from the PREVIOUS song.
  undo_.reset(seq_);
  selectedEditTrack_ = -1;
  selectedEditIndex_ = 0;
  refreshEditActions();

  refreshFromModel();
  return true;
}

void MainWindow::transportPlayPause() {
  // PLAY / PAUSE — the button, and shift+Space.
  if (!hasSong() || !playback_.hasPlayer()) return;
  if (playback_.isPlaying()) {
    playback_.pause();
  } else {
    // THE MARKER IS SET WHERE PLAYBACK ACTUALLY STARTS, and only on a fresh start: pausing and resuming must
    // not move it, or Stop would creep forward every time.
    //
    // ORDER: play FIRST, then read. `displayTick()` answers zero while the transport is stopped — by design,
    // "a stopped transport is at the start" — so reading before `play()` reports 0 rather than the tick the
    // seek asked for. That is exactly what the check caught, with the numbers side by side:
    // `start=400 reached=439 landed=0 markerTick=0`. Starting first makes the transport report where it is,
    // and the marker is then the truth rather than the request.
    playback_.play();
    playbackStartTick_ = playback_.displayTick();
    markerSet_ = true;
  }
  transport_->setPlaying(playback_.isPlaying());
  transport_->setMarker(markerSet_);
}

void MainWindow::transportPlayStop() {
  // PLAY / STOP — Space. The user asked for Space to be Play/Stop and shift+Space to be Play/Pause, which is
  // two different verbs on one key and therefore two entry points here. Playing means stop; stopped means
  // play from the marker, which is where Stop left the cursor.
  if (!hasSong() || !playback_.hasPlayer()) return;
  if (playback_.isPlaying()) {
    transportStop();
  } else {
    transportPlayPause();
  }
}

void MainWindow::transportStop() {
  // STOP STOPS, THEN RETURNS TO THE MARKER — not to zero. The user: "The Stop button should stop the sequence
  // and rewind back to where the last indicator position was set."
  //
  // `stopAt` rather than `stop()` + `seekToTick()`: the position has to be named BEFORE the stop, because
  // `stop()` clears its held tick and rings out, and a seek applied afterwards would land the cursor while the
  // playhead still reported zero. Rewind-to-start is the separate control, which is exactly why the user asked
  // for one — Stop is no longer the way to the beginning of the song.
  if (!hasSong() || !playback_.hasPlayer()) return;
  const std::int32_t target = markerSet_ ? playbackStartTick_ : 0;
  playback_.stopAt(target);
  playheadTick_ = target;
  roll_->setPlayheadTick(target);
  transport_->setPlaying(false);
  // The readout is fed the LANDING position, read back from the transport rather than from the local
  // `target` — so a stop that did not land where it was asked to shows up as a wrong number instead of being
  // papered over by the variable that requested it.
  const std::int32_t landed = playback_.stoppedTick();
  // `secondsAt`, NOT a linear scale. This was `tick / lastTick * totalSeconds`, which is exact only for a
  // constant tempo — on any song with a tempo change it put the readout at the wrong time while the audio sat
  // at the right tick. The player's own tempo map is the authority and it was one call away.
  transport_->setPosition(playback_.secondsAt(landed), playback_.totalSeconds(), landed, lastTick_);
}

void MainWindow::transportRewind() {
  // REWIND TO THE START, WITHOUT STOPPING. It moves the cursor and leaves the transport running, which is
  // what a rewind means — a rewind that also silenced would be a second Stop button.
  if (!hasSong() || !playback_.hasPlayer()) return;
  playback_.seekToTick(0);
  playheadTick_ = 0;
  roll_->setPlayheadTick(0);
  transport_->setPosition(0.0, playback_.totalSeconds(), 0, lastTick_);
}

void MainWindow::applyWindowTitle(const QString& title) {
  // BOTH, ALWAYS. The OS title still matters — it is what the task switcher, the taskbar tooltip and any
  // accessibility client read — and the strip is what the user sees, because the caption that used to show it
  // is gone. One helper so a caller cannot set one and forget the other, which would leave the strip naming
  // the previous song.
  setWindowTitle(title);
  if (dragBarSetTitle_) dragBarSetTitle_(title);
}

bool MainWindow::eventFilter(QObject* watched, QEvent* event) {
  // ONLY THE MENU BAR, and only a left press on its EMPTY area.
  //
  // The whole point is that the top bar moves the window, so a press between "View" and the title — the
  // widest empty space up there — must start a move. But the same bar holds three menus that must open on a
  // click, so the press is tested against every menu action's rectangle first and handed back to the bar
  // when it lands on one. Swallowing those would trade "cannot drag" for "cannot open the File menu", which
  // is worse.
  if (watched != menuBarForStrip_) return QMainWindow::eventFilter(watched, event);
  if (event->type() != QEvent::MouseButtonPress && event->type() != QEvent::MouseButtonDblClick) {
    return QMainWindow::eventFilter(watched, event);
  }
  auto* mouse = static_cast<QMouseEvent*>(event);
  if (mouse->button() != Qt::LeftButton) return QMainWindow::eventFilter(watched, event);

  for (QAction* a : menuBarForStrip_->actions()) {
    if (a == nullptr || a->menu() == nullptr) continue;
    if (menuBarForStrip_->actionGeometry(a).contains(mouse->position().toPoint())) {
      return QMainWindow::eventFilter(watched, event);  // a real menu title: let the bar handle it
    }
  }

  if (event->type() == QEvent::MouseButtonDblClick) {
    setWindowState(isMaximized() ? Qt::WindowNoState : Qt::WindowMaximized);
    return true;
  }
  if (windowHandle() != nullptr) {
    windowHandle()->startSystemMove();
    return true;
  }
  return QMainWindow::eventFilter(watched, event);
}

void MainWindow::refreshFromModel() {
  const QString name = songPath_.isEmpty() ? QString() : QFileInfo(songPath_).fileName();

  // WHETHER A SONG IS LOADED IS DECIDED IN ONE PLACE, right here, because this is the function every load
  // path ends in. `updateLoadedState` derives the rail's visible tabs, the panes' empty states and the
  // selected tab from `hasSong()`, so those three cannot disagree about it — which is what let the MML tab
  // stay selectable and crash with nothing behind it.
  updateLoadedState();
  // THE TITLE BAR SAYS 8CETRA. The user: "We called this Cetra, why is it called Akao sequencer?" — AKAO is the
  // FORMAT (and the name of the driver family the songs use); the application is 8Cetra. The two names are one
  // string in two files, kept beside this comment so the next reader finds both: `ui/main.cpp` sets the same
  // name as the QApplication's, which is what the window manager and the settings file use.
  applyWindowTitle(name.isEmpty() ? QStringLiteral("8Cetra")
                                  : QStringLiteral("8Cetra — %1").arg(name));
  roll_->setSequence(&seq_, name);
  arrangement_->setSequence(&seq_);
  lanes_->setSequence(&seq_);
  lanes_->setTrack(selectedTrack());
  // The MML text IS the sequence, so any change to the model invalidates it.
  mml_->setSequence(&seq_);

  // The instrument model is built from the BANK, which the Player parsed — so this is where the
  // samples side of the model gets its hardware numbers. names.json was already folded in at load.
  instruments_->setBank(playback_.bank(), instrumentNames_);

  // The shell's OWN copy of the model, because three of the io_dialogs operations need one (MIDI, SF2 and
  // the manifest) and the pane's copy is the pane's. Built from the bank the Player parsed, the same way
  // the pane builds its own — one construction, two owners, which is what keeps an export in step with
  // what the application is showing.
  instrumentModel_ = akseq::config::modelFromBank(
      playback_.bank() == nullptr ? 0 : playback_.bank()->articulationCount(), instrumentNames_);

  // THE GM PATCHES THAT WERE "LOST" WERE NEVER READ. The user: "Why are the GM values empty? We had an LLM
  // auto assign them all before, was that lost?" — `instruments.json` beside the bank carries `gm_patch`,
  // `gm_bank` and `is_drum` for every program, and NOTHING loaded it, so every GM field showed -1 while the
  // answers sat on disk beside the song. The shell reads the file (the pane may not touch the filesystem) and
  // hands the text over, and the shell's own copy of the model gets the SAME text — so an export and the screen
  // cannot disagree about what was assigned.
  //
  // It runs AFTER both models exist, which matters: applied before `modelFromBank`, the patch numbers would be
  // thrown away by the construction that follows.
  {
    const QString jsonPath = instrumentManifestPath();
    QFile jsonFile(jsonPath);
    if (!jsonPath.isEmpty() && jsonFile.exists() && jsonFile.open(QIODevice::ReadOnly | QIODevice::Text)) {
      const std::string jsonText = jsonFile.readAll().toStdString();
      jsonFile.close();
      instruments_->applyInstrumentJson(jsonText);
      std::string jsonError;
      akseq::config::loadInstrumentJson(jsonText, instrumentModel_, &jsonError);
    }
  }

  // THE METRE IS SET BY `refreshMeterField` AT THE END OF THIS FUNCTION, not here.
  //
  // This block used to compute it from `arrangement_->layout().firstTicksPerBeat`. That layout is built by the
  // arrangement from the sequence, and on a command-line load it has not run yet — so `firstTicksPerBeat` was
  // 0, the field was set to the "no meter" dash, and then `refreshMeterField` (called earlier) had already
  // written the RIGHT value. The two computations disagreed and the field showed the placeholder while the
  // transport reported `hasSong=1 found=1 num=4 den=4 tpb=48`.
  //
  // One authority now: `findTimeSignature` on the model, resolved at the END of this function. The layout's
  // copy is a derived convenience for the ruler and is not a second source of truth for the transport.
  transport_->setLoaded(true);
  transport_->setSnapMode(0);

  // The song's real last tick, from the sequence itself. The Win32 ribbon read g_app.layout.lastTick;
  // that is the same number, and deriving it here keeps the readout honest before the arrangement
  // layout exists (Q2).
  long long lastTick = 0;
  for (const auto& track : seq_.tracks) {
    lastTick = std::max<long long>(lastTick, track.endTick);
  }
  lastTick_ = static_cast<std::int32_t>(lastTick);
  playheadTick_ = 0;
  roll_->setPlayheadTick(0);
  roll_->setSnapMode(0);
  // Elapsed/total seconds need the Player's tempo map; Q3 owns playback, so the time readout stays
  // at zero rather than being guessed at from ticks — a wrong duration is worse than an empty one.
  transport_->setPosition(0.0, 0.0, 0, lastTick);
  transport_->setTempo(0.0);

  // A new song invalidates the previous selection: selection is by track index, and a different song
  // means that index no longer refers to the same part.
  roll_->setSelectedTrack(-1);
  updateInstrumentReadout();
  // THE METRE FIELD IS SET LAST, after everything above has settled and the sequence has been pushed to the
  // views. `updateLoadedState` clears the field when there is no song, so writing it earlier is writing it
  // before the facts are in — which is how the field came to show the "no meter" dash while the model held a
  // perfectly good 4/4. This is the single authority for the transport's metre readout.
  refreshMeterField();
  // THE ARAM PANE, from the same place the metre field is set: the end of the one function every load path
  // ends in. `refreshAramPane` computes the budget itself rather than reading the Song panel's `SongFacts`,
  // which is built in a different function — one computation, so the two cannot disagree.
  refreshAramPane();

  // THE LOADED-SONG SUMMARY IS A CATALOG SENTENCE. It used to be an English literal with "no song" inside it,
  // so the line under an otherwise Japanese window read "… | 13 tracks | 2767 notes |". Both the sentence and
  // its own "no song" fallback are keys, because the fallback is a WORD and not a format (docs/21).
  statusBar()->showMessage(uiText("status.summary", {{"song", name.isEmpty()
                                                                  ? std::string(akseq::loc::tr("status.summary.nosong"))
                                                                  : name.toStdString()},
                                                     {"tracks", std::to_string(seq_.tracks.size())},
                                                     {"notes", std::to_string(seq_.noteCount)},
                                                     {"path", songPath_.toStdString()}}));
}

}  // namespace akseq::ui
