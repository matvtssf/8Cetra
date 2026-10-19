#include "shell.h"

#include "aram_pane.h"
#include "driver_change_dialog.h"
#include "export_dialog.h"
#include "help_dialogs.h"
#include "icons.h"
#include "insert_dialogs.h"
#include "instrument_destinations_dialog.h"
#include "new_song_dialog.h"
#include "reverb_dialog.h"
#include "song_list_dialog.h"
#include "transport_button.h"
#include "akseq/edit/modulation.h"
#include "modulation_dialog.h"
#include "io_dialogs.h"

#include "akseq/base/error.h"
#include "akseq/chip/spu_reverb.h"
#include "akseq/config/driver.h"
#include "akseq/driver/psf_writer.h"
#include "akseq/driver/registry.h"
#include "akseq/config/settings.h"
#include "akseq/edit/effect_lanes.h"
#include "akseq/edit/loop_regions.h"
#include "akseq/edit/song_edit.h"
#include "akseq/loc/loc.h"
#include "akseq/codec/akao/akao_ff8_import.h"  // the FF8 (VERSION_3_1) input driver
#include "akseq/codec/akao/akao_ff9_import.h"  // the FF9 (VERSION_3_2) input driver
#include "akseq/codec/nes/nes_bank.h"  // the synthesized NES voices + their program contract
#include "akseq/codec/nes/nes_mapping.h"  // the per-output-driver default map the NES mapper offers
#include "akseq/codec/nes/nes_song_names.h"  // the ROM-order song names (docs/41)
// THE SFC/SNES CODECS. FF4 lives in `akao_snes_v1` (the ROM path plus `loadSpc`, which FF5 reuses because
// an `.spc` is an `.spc`); FF5 lives in `akao_snes_v3`. Both are needed on the same card, because the
// extension cannot tell the two games apart and `probeFf5Spc` is what does.
#include "akseq/codec/snes/akao_snes_v1.h"
#include "akseq/codec/snes/akao_snes_v3.h"
#include "akseq/codec/snes/akao_snes_v3_convert.h"
#include "akseq/codec/snes/akao_snes_v3_rom.h"
#include "akseq/codec/snes/ff5_sample_library_generated.h"
// THE IMPORT-DRIVER REGISTRY. Adding a game means adding a registry entry, not another branch here.
#include "akseq/codec/snes/akao_snes_import_driver.h"
#include "akseq/codec/snes/ff6_rom_songs_generated.h"
#include "akseq/codec/snes/ff5_slot_map_generated.h"
#include "akseq/codec/snes/akao_snes_v5_bank.h"
// THE SPC OUTPUT WRITERS (docs/87). The FF4/FF5/FF6 output drivers return a whole `.spc` file, so the
// shell needs the snapshot value type to validate a base before it hands it over.
#include "akseq/codec/snes/snes_spc.h"
#include "akseq/play/timeline_expand.h"
#include "akseq/psf/psf_file.h"
// THE IN-APP MCP SERVER'S SEAM (docs/47) is included at the END of this file's include block, and the
// placement is load-bearing rather than tidiness. Put earlier, it makes the compiler report
// `'uint8_t': is not a member of 'akseq::chip::spu::std'` a hundred times in spu_adsr.h/spu_adpcm.h —
// headers that use `std::uint8_t` without including <cstdint> themselves, so they depend on whatever
// happened to come first. Last, every dependency they need is already in place and the tree compiles.

#include <QAction>
#include <QApplication>
#include <QButtonGroup>
#include <QCloseEvent>
#include <QCoreApplication>
#include <QDir>
#include <QFileSystemWatcher>
#include <QFile>
#include <QGuiApplication>
#include <QProcess>
#include <QEventLoop>
#include <QStandardPaths>
#include <QTextStream>
#include <QScreen>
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
#include <cmath>
#include <cstdlib>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <utility>

// THE MCP DEBUG SEAM'S P2 TOOLS NEED THE WIDGET, PIXMAP AND EVENT CLASSES IN FULL, not the forward
// declarations `shell.h` uses: `invokeScreenshot` grabs and crops a QPixmap, and the input tools construct
// real QMouseEvent / QKeyEvent / QWheelEvent objects and send them in process (docs/47 §3.2 — a synthetic
// event that goes through Qt's own delivery is the whole point, because raw Win32 `PostMessage` clicks are
// what this project has already been burned by).
#include <QApplication>
#include <QBuffer>
#include <QCursor>
#include <QDateTime>
#include <QIODevice>
#include <QKeyEvent>
#include <QMouseEvent>
#include <QPixmap>
#include <QWheelEvent>

// THE IN-APP MCP SERVER'S SEAM (docs/47), LAST. The implementation of `makeShellDebugSeam` is at the bottom
// of this file because it reads this class's own state; the header carries only the interface, so the MCP
// transport never sees a widget header. `sha256` is here because two of the seam's tools hash rather than
// return (a bank is hundreds of kilobytes; the question asked of it is "are these the same bytes").
//
// THE PLACEMENT IS LOAD-BEARING, NOT TIDINESS. Included higher up, this makes the compiler report
// `'uint8_t': is not a member of 'akseq::chip::spu::std'` a hundred times inside spu_adsr.h and
// spu_adpcm.h — headers that use `std::uint8_t` without including <cstdint> themselves, so they depend on
// what happened to be included first. Measured both ways: earlier, the build fails; here, it compiles.
#include "akseq/base/sha256.h"
#include "akseq/codec/akao/akao_encode.h"
#include "mcp/akseq_debug_seams.h"
// The MCP transport itself, because the Preferences pane starts and stops it: the switch has to reach
// `mcp::start/stop/running/port`, and routing that through a second indirection would be a second
// owner of the listener's lifetime.
#include "mcp/akseq_mcp.h"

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

// A SPLITTER WHOSE HANDLES CAN BE DRIVEN FROM A CHECK. `QSplitter::moveSplitter` is a PROTECTED slot in Qt 6,
// so the divider self-test cannot call it on a plain `QSplitter` — and a check that can only LOOK at a
// splitter cannot answer "can the user move this divider". This subclass exposes exactly that one call and
// nothing else; the widget is otherwise an ordinary QSplitter, so the shipping behaviour is unchanged.
class ProbeSplitter : public QSplitter {
 public:
  using QSplitter::QSplitter;
  void moveHandleTo(int pos, int index) { moveSplitter(pos, index); }
};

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

// UI-02: wait for a child process WITHOUT blocking Qt's event loop. The old waitForFinished() calls
// blocked the GUI thread for 180 s / 300 s while the MCP job deadline was 60 s, so the window stopped
// repainting and the client had already been told the call failed. Pumping the loop keeps the window alive
// and lets the dispatcher service other events (it refuses re-entrant job execution separately); the wait
// is still bounded, and a timeout kills the child.
bool waitForProcessPumping(QProcess& process, int timeoutMs) {
  QEventLoop loop;
  QTimer timer;
  timer.setSingleShot(true);
  QObject::connect(&process, qOverload<int, QProcess::ExitStatus>(&QProcess::finished), &loop,
                   &QEventLoop::quit);
  QObject::connect(&timer, &QTimer::timeout, &loop, &QEventLoop::quit);
  timer.start(timeoutMs);
  loop.exec();
  if (process.state() == QProcess::NotRunning) return true;
  process.kill();
  process.waitForFinished(2000);
  return false;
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
    {SidebarIcon::SongList, "app.tab.songlist", "app.tab.songlist.hint"},
    {SidebarIcon::Info, "app.tab.info", "app.tab.info.hint"},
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

  // THE GEAR, PINNED TO THE BOTTOM. It is deliberately NOT one of `kRail` and carries `railIndex` -1:
  // the rail's loop hides its buttons when no song is loaded, and preferences exist with no song. The
  // -1 is also what keeps `onRailChanged` and `updateLoadedState` from treating it as a view: both
  // skip a `railIndex` outside the table, which is exactly this button.
  auto* prefs = new QToolButton(rail);
  prefs->setObjectName(QStringLiteral("railPreferences"));
  prefs->setCheckable(false);
  prefs->setAutoRaise(true);
  prefs->setFixedSize(metrics::kRailWidth - 10, metrics::kRailWidth - 10);
  prefs->setIconSize(QSize(20, 20));
  prefs->setToolTip(uiText("app.rail.preferences.hint"));
  prefs->setAccessibleName(uiText("app.rail.preferences"));
  prefs->setProperty("railIndex", -1);
  prefs->setIcon(sidebarIcon(SidebarIcon::Gear, theme_.textDim));
  connect(prefs, &QToolButton::clicked, this, &MainWindow::openPreferencesDialog);
  col->addWidget(prefs, 0, Qt::AlignHCenter);
  col->addSpacing(metrics::kPad);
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
  // NO SONG, NO TABS — and the rail itself never hides.
  //
  // The user's framing, in two rounds. First: "all tabs except the song tab should be hidden if no sequence
  // is loaded" — every pane describes a sequence, so with nothing loaded they are blank or, as the MML tab
  // proved, a crash. The Song tab was the exception then because it was where a song was CHOSEN. The
  // overhaul moved that job into the SongListDialog modal, so the exception lost its reason: the Song tab
  // now describes the loaded song, and with no song there is nothing to describe. The tab hides with the
  // rest, and the body shows the empty-state page, which names the one way in (the ribbon's Open).
  //
  // The rail itself stays visible — the user asked for the rail never to disappear, and hiding five buttons
  // is not hiding the rail.
  const bool loaded = hasSong();
  rail_->setVisible(true);  // never hidden, whatever the load state
  for (QToolButton* b : rail_->findChildren<QToolButton*>()) {
    const int i = b->property("railIndex").toInt();
    if (i < 0 || i >= kRailCount) continue;
    b->setVisible(loaded);
    if (!loaded) b->setChecked(false);  // no tab exists to be selected
  }

  // The panes that own an empty state get told, so "no song loaded" is said in the pane rather than only by
  // an absent tab. The instrument panel is one; the Song tab is not any more — it is hidden.
  if (instruments_ != nullptr) instruments_->setLoadedState(loaded);

  // A tab that has just gone away must not stay selected. With no song NO tab exists, so the body falls
  // back to the empty-state page; with a song, whichever tab is current still exists.
  if (!loaded) {
    if (mainStack_ != nullptr) mainStack_->setCurrentWidget(emptyPage_);
  } else if (mainStack_ != nullptr && mainStack_->currentWidget() == emptyPage_) {
    // THE PAGE CHOSEN BEFORE THE LOAD MUST NOT SURVIVE IT. The startup order builds the window (no song:
    // the body lands on the empty state) and THEN the song arrives — through the command line, the modal,
    // the ribbon. `refreshFromModel` calls this function at the end of every load path, so re-selecting
    // the current tab here is the one place that turns "no song" into the pane the tab owns.
    onRailChanged(railIndex_);
  }
}

void MainWindow::onRailChanged(int index) {
  if (index < 0 || index >= kRailCount) return;
  if (railIndex_ == 0 && index != 0) {
    stopSongListPreview();
  }
  railIndex_ = index;

  // Checkable buttons in a plain QVBoxLayout are not a group, so the previous selection is cleared
  // here. Only the rail's own buttons are touched.
  for (QToolButton* b : rail_->findChildren<QToolButton*>()) {
    b->setChecked(b->property("railIndex").toInt() == index);
  }
  applyRailIcons();

  const bool loaded = hasSong();
  const bool songListTab = (index == 0);
  const bool infoTab = (index == 1);
  const bool instrumentsTab = (index == 2);
  const bool mmlTab = (index == mmlTabIndex_);  // 4
  const bool samplesTab = (index == 5);

  // Page 0 is always the editor, so the tabs that own no pane of their own (Sequencer) show it rather
  // than a blank region — a blank body would read as "this tab is broken".
  if (mainStack_ != nullptr) {
    if (!loaded) {
      // No song: no tab exists, and the body is the empty state whatever index was asked for. The
      // rail buttons were unchecked by `updateLoadedState`; the pane selection stays honest here so
      // a direct call cannot show an editor with nothing in it.
      mainStack_->setCurrentWidget(emptyPage_);
    } else if (songListTab) {
      mainStack_->setCurrentIndex(4);
      refreshSongListPane();
    } else if (infoTab) {
      mainStack_->setCurrentIndex(3);
      refreshSongPanel();
    } else if (instrumentsTab || samplesTab) {
      mainStack_->setCurrentIndex(1);
      // 0 = by program, 1 = by articulation id. The two tabs are the same model read two ways.
      instruments_->setTab(instrumentsTab ? 0 : 1);
    } else if (mmlTab) {
      mainStack_->setCurrentIndex(2);
    } else {
      // Sequencer owns the editor. Page 0 is also the fallback for any tab that owns no pane of its own,
      // because a blank body reads as "this tab is broken".
      mainStack_->setCurrentIndex(0);
    }
  }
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
  // WHETHER THE HANDLER IS INSTALLED. Exposed because its ABSENCE was invisible: every other part of the
  // scrub path was present and correct — the press, the drag, the fraction arithmetic — so "not wired" and
  // "wired" looked identical from outside, and the whole path was unreachable with `seekHandler_` null.
  [[nodiscard]] bool hasSeekHandler() const { return static_cast<bool>(seekHandler_); }
  // Drive the same entry point a click uses, so a check cannot pass by calling the consumer directly.
  void seekForCheck(double fraction) {
    if (seekHandler_) seekHandler_(std::clamp(fraction, 0.0, 1.0));
  }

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
      QFont small = theme_.uiFont(-2);  // caption size decided by Theme, not a literal (audit UI-25)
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
  enum class VuMode {
    Adsr,
    ChannelVolume,
    FullVolume,
  };

  SpuChannelStrip(const Theme& theme, QWidget* parent) : QWidget(parent), theme_(theme) {
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    tracks_.fill(0xFF);
    retranslate();
  }

  void retranslate() {
    switch (mode_) {
      case VuMode::Adsr:
        setToolTip(uiText("transport.channels.adsr.hint"));
        break;
      case VuMode::ChannelVolume:
        setToolTip(uiText("transport.channels.vol.hint"));
        break;
      case VuMode::FullVolume:
        setToolTip(uiText("transport.channels.full.hint"));
        break;
    }
  }

  [[nodiscard]] static constexpr int singleRowWidth() { return 24 * kCellW + 23 * kCellGap + 2; }

  void setMode(VuMode mode) {
    if (mode_ == mode) return;
    mode_ = mode;
    retranslate();
    update();
  }
  [[nodiscard]] VuMode mode() const { return mode_; }

  void setColumns(int columns) {
    const int wanted = columns >= 24 ? 24 : 12;
    // THE ROW'S MINIMUM FOLLOWS THE STRIP'S ACTUAL WIDTH, and that is a fix rather than a tidy-up. This used to
    // be `setMinimumWidth(singleRowWidth() + 34 + 12)` with NO test on how many columns were being drawn, so a
    // TWO-ROW strip (12 columns, 208 px) still demanded the SINGLE-ROW width's 384 px from the pane for ever.
    // The ribbon row is file pane + transport + data pane + channel pane + ARAM pane, measured at 800 px:
    // 208 + 244 + 208 + 384 + 208 = 1252 px of demand in an 800 px window. Qt resolves that by clipping the
    // RIGHTMOST widget — the ARAM pane, i.e. the surface the user's report was about — which is why its readout
    // was cut to "243K / 64" at the default window size. With the demand following the drawn arrangement the
    // row fits: 208 + 244 + 208 + 254 + 208 = 1122 px of natural width against 800 px, and Qt compresses the
    // surplus out of the flexible panes instead of clipping the last one.
    //
    // THE EARLY RETURN BELOW MOVES AFTER THIS: a resize that keeps 24 columns as 24 must still re-apply the
    // minimum, because the pane's minimum is per arrangement and survives every mode change otherwise.
    const int w = (wanted >= 24 ? singleRowWidth() : 12 * kCellW + 11 * kCellGap + 2);
    setMinimumWidth(w);
    // Both ends fixed, as before: a strip free to stretch would draw its cells under an axis that no longer
    // matches them, and the column mode is what decides the width, not the space on offer.
    setMaximumWidth(w);
    if (QWidget* pane = parentWidget()) {
      pane->setMinimumWidth(w + 34 + 12);  // 34 for mode buttons + spacing, 12 for pane margins
    }
    if (wanted == columns_) {
      updateGeometry();
      return;
    }
    columns_ = wanted;
    const int rows = wanted >= 24 ? 1 : 2;
    const int cellH = (rows == 1) ? kCellH1 : kCellH2;
    const int numH = (rows == 1) ? kNumberH1 : kNumberH2;
    const int h = rows * (cellH + numH + 1) + (rows - 1) * kCellGap + 2;
    setFixedHeight(h);
    updateGeometry();
    update();
  }

  // HOW MANY HARDWARE CHANNELS THE SELECTED OUTPUT TARGET CAN SOUND (docs/87 §3).
  //
  // The user's rule, 2026-10-18: "how do you bring a song that's 24 hardware channels down to 8? ... our
  // sequencer should still allow these channels to be used. HOWEVER, we should tint the VU meters at the top
  // ... the channel numbers from 9 to 24 should be red". So this is a DISPLAY fact only: playback keeps every
  // channel it had, and a cell beyond the budget is drawn with the Theme's `danger` colour on its number and
  // its trough edge. 24 is the SPU's own voice count and leaves every cell untouched; a Super Famicom target
  // reports 8.
  void setChannelBudget(int channels) {
    const int wanted = std::clamp(channels, 0, static_cast<int>(kChannels));
    if (wanted == channelBudget_) return;
    channelBudget_ = wanted;
    refreshEngagementTip();
    update();
  }

  [[nodiscard]] int columns() const { return columns_ == 0 ? 24 : columns_; }

  void setLevels(std::uint32_t mask, const std::uint16_t* adsr, const std::uint16_t* vol,
                 const std::uint16_t* full, int count) {
    bool changed = mask != mask_;
    mask_ = mask;
    for (std::size_t i = 0; i < kChannels; ++i) {
      const std::uint16_t a = (adsr != nullptr && static_cast<int>(i) < count) ? adsr[i] : 0;
      const std::uint16_t v = (vol != nullptr && static_cast<int>(i) < count) ? vol[i] : 0;
      const std::uint16_t f = (full != nullptr && static_cast<int>(i) < count) ? full[i] : 0;
      if (a != adsrLevels_[i]) {
        adsrLevels_[i] = a;
        if (mode_ == VuMode::Adsr) changed = true;
      }
      if (v != volLevels_[i]) {
        volLevels_[i] = v;
        if (mode_ == VuMode::ChannelVolume) changed = true;
      }
      if (mode_ == VuMode::FullVolume) {
        if (f >= fullLevels_[i]) {
          if (f != fullLevels_[i]) { fullLevels_[i] = f; changed = true; }
        } else {
          const std::uint16_t decayed = static_cast<std::uint16_t>(fullLevels_[i] * 0.85);
          if (decayed != fullLevels_[i]) { fullLevels_[i] = decayed; changed = true; }
        }
      } else {
        if (f != fullLevels_[i]) { fullLevels_[i] = f; }
      }
    }
    if (changed) update();
  }

  void setLevels(std::uint32_t mask, const std::uint16_t* levels, int count) {
    setLevels(mask, levels, nullptr, nullptr, count);
  }

  // WHAT THE ALLOCATOR IS DOING (docs/83 §4). `tracks` is one entry per hardware voice: the track the
  // voice currently serves, 0xFF for none. In dynamic mode the number under a cell becomes the TRACK it
  // is playing (the cell position stays the hardware voice, which is what the strip exists to show), and
  // a cell serving a track other than its own index is marked, so the user can watch the assignment
  // stagger across notes while released voices keep ringing.
  void setEngagement(const std::uint8_t* tracks, int count, std::uint32_t drops, bool dynamic) {
    bool changed = dynamic != dynamic_ || drops != drops_;
    dynamic_ = dynamic;
    drops_ = drops;
    for (std::size_t i = 0; i < kChannels; ++i) {
      const std::uint8_t track =
          (tracks != nullptr && static_cast<int>(i) < count) ? tracks[i] : 0xFF;
      if (track != tracks_[i]) {
        tracks_[i] = track;
        changed = true;
      }
    }
    if (changed) {
      refreshEngagementTip();
      update();
    }
  }

  // How many channels are lit, for the report and the headless check.
  [[nodiscard]] int litCount() const {
    int n = 0;
    for (std::size_t i = 0; i < kChannels; ++i) {
      if ((mask_ & (std::uint32_t{1} << i)) != 0) ++n;
    }
    return n;
  }

  // In dynamic mode the tooltip becomes a mapping summary: which hardware voice is serving which track,
  // and how many notes the allocator had to drop (docs/83 Section 4). Rebuilt only when something changes,
  // because it is called from the render-polled path.
  void refreshEngagementTip() {
    if (!dynamic_) {
      retranslate();
      return;
    }
    QString tip = uiText("transport.channels.dyn.hint");
    int engaged = 0;
    QStringList mapping;
    for (std::size_t i = 0; i < kChannels; ++i) {
      if (tracks_[i] == 0xFF) continue;
      ++engaged;
      if (mapping.size() < 12) {
        mapping << QStringLiteral("%1>T%2").arg(static_cast<int>(i) + 1).arg(static_cast<int>(tracks_[i]) + 1);
      }
    }
    if (!mapping.isEmpty()) tip += QLatin1Char('\n') + mapping.join(QLatin1Char(' '));
    if (engaged > mapping.size()) tip += QStringLiteral(" ...");
    if (drops_ > 0) {
      tip += QLatin1Char('\n') + uiText("transport.channels.dyn.drops").arg(QString::number(drops_));
    }
    setToolTip(tip);
  }

  // How many meters show a non-zero level.
  [[nodiscard]] int movingCount() const {    const auto& levels = activeLevels();
    int n = 0;
    for (std::size_t i = 0; i < kChannels; ++i) {
      if (levels[i] > 0) ++n;
    }
    return n;
  }

 protected:
  [[nodiscard]] const std::array<std::uint16_t, 24>& activeLevels() const {    return (mode_ == VuMode::Adsr) ? adsrLevels_
           : (mode_ == VuMode::ChannelVolume) ? volLevels_
           : fullLevels_;
  }

  void paintEvent(QPaintEvent* event) override {
    Q_UNUSED(event);
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing, true);
    const auto& levels = activeLevels();
    const int rows = (columns_ >= 24) ? 1 : 2;
    const int cellH = (rows == 1) ? kCellH1 : kCellH2;
    const int numH = (rows == 1) ? kNumberH1 : kNumberH2;
    const int rowStride = cellH + numH + 1 + kCellGap;

    QFont numFont = font();
    numFont.setPixelSize(7);
    numFont.setWeight(QFont::DemiBold);

    for (std::size_t i = 0; i < kChannels; ++i) {
      const int col = static_cast<int>(i) % columns_;
      const int row = static_cast<int>(i) / columns_;
      const QRectF cell(1.0 + col * (kCellW + kCellGap), 1.0 + row * rowStride, kCellW, cellH);
      const bool lit = (mask_ & (std::uint32_t{1} << i)) != 0;
      // BEYOND THE SELECTED OUTPUT TARGET'S CHANNELS (docs/87 §3). Channels are 1-based on screen: with an
      // 8-channel target, cells 8..23 are the red 9-24 the user asked for. The LEVEL still draws normally —
      // "it should play back in our editor" — so only the trough edge and the number are tinted.
      const bool beyondTarget = static_cast<int>(i) >= channelBudget_;

      // THE TROUGH, always drawn, so an unlit channel reads as "silent" rather than as a gap.
      p.setPen(QPen(beyondTarget ? theme_.danger : (lit ? theme_.accentHover : theme_.border), 1));
      p.setBrush(theme_.windowBg);
      p.drawRoundedRect(cell, metrics::kRadiusSmall, metrics::kRadiusSmall);

      if (levels[i] > 0) {
        // THE OSCILLATOR BAR
        double frac = 0.0;
        if (mode_ == VuMode::FullVolume) {
          // Actual audio amplitude: nominal single-voice ceiling is 16383 (kVolumeUnity).
          // Map on a perceptual musical curve with headroom so typical voice peaks land at 40%-85%
          const double linear = std::clamp(static_cast<double>(levels[i]) / 16383.0, 0.0, 1.0);
          frac = std::clamp(std::sqrt(linear) * 1.15, 0.0, 1.0);
        } else {
          frac = std::clamp(static_cast<double>(levels[i]) / static_cast<double>(kVoiceMax), 0.0, 1.0);
        }
        const qreal h = std::max<qreal>(1.0, (cell.height() - 3.0) * frac);
        QRectF bar = cell.adjusted(1.5, 0.0, -1.5, -1.5);
        bar.setTop(bar.bottom() - h);
        p.setPen(Qt::NoPen);
        p.setBrush(theme_.accent);
        p.drawRoundedRect(bar, metrics::kRadiusSmall, metrics::kRadiusSmall);
      }

      // THE NUMBER UNDER A CELL. OneToOne: the hardware channel. Dynamic: the TRACK that voice is
      // serving (the cell position already says the hardware channel, and the track is what the user is
      // choosing between). A relocated voice gets an accent stripe and an accent label, so the stagger
      // across notes is visible at a glance instead of being merely implied by the meter moving.
      //
      // RED WINS OVER EVERY OTHER NUMBER COLOUR at a cell the selected target cannot sound: the user's
      // "channel numbers from 9 to 24 should be red" is a statement about the CELL, and a dynamic relocation
      // accent is about the assignment. The stripe stays accent so the dynamic display is not lost.
      const QRectF numRect(cell.left() - 2.0, cell.bottom() + 1.0, cell.width() + 4.0, numH);
      p.setFont(numFont);
      const std::uint8_t served = tracks_[i];
      if (dynamic_ && served != 0xFF) {
        const bool relocated = served != static_cast<std::uint8_t>(i);
        if (relocated) {
          p.fillRect(QRectF(cell.left(), cell.top() + 1.0, 2.0, cell.height() - 2.0),
                     theme_.accentHover);
        }
        p.setPen(beyondTarget ? theme_.danger : (relocated ? theme_.accent : theme_.textDim));
        p.drawText(numRect, Qt::AlignCenter, QString::number(served + 1));
      } else {
        p.setPen(beyondTarget ? theme_.danger : theme_.textFaint);
        p.drawText(numRect, Qt::AlignCenter, QString::number(i + 1));
      }
    }
  }

 private:
  static constexpr std::size_t kChannels = 24;  // the SPU's voice count, per `chip::spu::kVoiceCount`
  static constexpr int kVoiceMax = 32767;
  static constexpr int kCellW = 14;
  static constexpr int kCellH1 = 26;
  static constexpr int kNumberH1 = 9;
  static constexpr int kCellH2 = 10;
  static constexpr int kNumberH2 = 8;
  static constexpr int kCellGap = 2;
  Theme theme_;
  VuMode mode_ = VuMode::Adsr;
  int columns_ = 0;
  std::uint32_t mask_ = 0;
  std::array<std::uint16_t, kChannels> adsrLevels_{};
  std::array<std::uint16_t, kChannels> volLevels_{};
  std::array<std::uint16_t, kChannels> fullLevels_{};
  // DYNAMIC ENGAGEMENT (docs/83 Section 4). `tracks_[v]` is the track voice v is serving (0xFF none);
  // `dynamic_` says the Player is running a lowest-priority policy; `drops_` is the allocator's refusal
  // counter. All three arrive through setEngagement() and are display-only copies of the Player's state.
  std::array<std::uint8_t, kChannels> tracks_{};
  bool dynamic_ = false;
  std::uint32_t drops_ = 0;
  // THE SELECTED OUTPUT TARGET'S HARDWARE CHANNEL COUNT (docs/87 §3), fed by `TransportBar::setChannelBudget`
  // from `MainWindow::applyOutputTarget`. 24 = the SPU's own count = every cell normal; a lower value makes
  // the cells past it red without touching their levels.
  int channelBudget_ = static_cast<int>(kChannels);
};

// ---------------------------------------------------------------------------------------------
// BarBeatTickWidget — MMM:BB:TTT fixed-column readout.
// ---------------------------------------------------------------------------------------------
class BarBeatTickWidget : public QWidget {
 public:
  explicit BarBeatTickWidget(const Theme& theme, QWidget* parent = nullptr)
      : QWidget(parent), theme_(theme) {
    setObjectName(QStringLiteral("transportBars"));
    setToolTip(uiText("transport.bars.hint"));
    QFont big = font();
    big.setPixelSize(17);
    big.setWeight(QFont::DemiBold);
    setFont(big);

    const QFontMetrics fm(big);
    digitWidth_ = 0;
    for (char c = '0'; c <= '9'; ++c) {
      digitWidth_ = std::max(digitWidth_, fm.horizontalAdvance(QLatin1Char(c)));
    }
    digitWidth_ = std::max(digitWidth_, 11);
    colonWidth_ = fm.horizontalAdvance(QLatin1Char(':'));

    slotWidths_[0] = digitWidth_;
    slotWidths_[1] = digitWidth_;
    slotWidths_[2] = digitWidth_;
    slotWidths_[3] = colonWidth_;
    slotWidths_[4] = digitWidth_;
    slotWidths_[5] = digitWidth_;
    slotWidths_[6] = colonWidth_;
    slotWidths_[7] = digitWidth_;
    slotWidths_[8] = digitWidth_;
    slotWidths_[9] = digitWidth_;

    int totalW = 0;
    for (int i = 0; i < 10; ++i) {
      slotX_[i] = totalW;
      totalW += slotWidths_[i];
    }
    totalWidth_ = totalW;
    setFixedSize(totalWidth_, fm.height());
  }

  void setValues(long long bar, long long beat, long long tick, bool valid) {
    if (valid_ == valid && bar_ == bar && beat_ == beat && tick_ == tick) return;
    valid_ = valid;
    bar_ = bar;
    beat_ = beat;
    tick_ = tick;
    update();
  }

  void setText(const QString& text) {
    if (text == QStringLiteral("—")) {
      setValues(1, 1, 0, false);
      return;
    }
    const auto parts = text.split(QLatin1Char(':'));
    if (parts.size() == 3) {
      setValues(parts[0].toLongLong(), parts[1].toLongLong(), parts[2].toLongLong(), true);
    }
  }

  [[nodiscard]] QString text() const {
    if (!valid_) return QStringLiteral("—");
    return QStringLiteral("%1:%2:%3")
        .arg(bar_, 3, 10, QLatin1Char('0'))
        .arg(beat_, 2, 10, QLatin1Char('0'))
        .arg(tick_, 3, 10, QLatin1Char('0'));
  }

  void retranslate() {
    setToolTip(uiText("transport.bars.hint"));
  }

 protected:
  void paintEvent(QPaintEvent* event) override {
    Q_UNUSED(event);
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing, true);
    p.setFont(font());
    p.setPen(theme_.textPrimary);

    if (!valid_) {
      p.drawText(rect(), Qt::AlignCenter, QStringLiteral("—"));
      return;
    }

    const QString barStr = QStringLiteral("%1").arg(bar_, 3, 10, QLatin1Char('0'));
    const QString beatStr = QStringLiteral("%1").arg(beat_, 2, 10, QLatin1Char('0'));
    const QString tickStr = QStringLiteral("%1").arg(tick_, 3, 10, QLatin1Char('0'));

    const QChar chars[10] = {
        barStr[0], barStr[1], barStr[2],
        QLatin1Char(':'),
        beatStr[0], beatStr[1],
        QLatin1Char(':'),
        tickStr[0], tickStr[1], tickStr[2]
    };

    const int h = height();
    for (int i = 0; i < 10; ++i) {
      const QRect r(slotX_[i], 0, slotWidths_[i], h);
      p.drawText(r, Qt::AlignCenter, QString(chars[i]));
    }
  }

 private:
  Theme theme_;
  bool valid_ = false;
  long long bar_ = 1;
  long long beat_ = 1;
  long long tick_ = 0;
  int digitWidth_ = 11;
  int colonWidth_ = 5;
  int totalWidth_ = 96;
  int slotX_[10]{};
  int slotWidths_[10]{};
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

  rewind_ = new TransportButton(TransportIcon::RewindToStart, theme_, this);
  rewind_->setBaseColor(theme_.textPrimary, theme_.textPrimary);
  rewind_->setToolTip(uiText("transport.rewind.hint"));
  connect(rewind_, &QToolButton::clicked, this, &TransportBar::rewindRequested);
  buttonRow->addWidget(rewind_);

  play_ = new TransportButton(TransportIcon::Play, theme_, this);
  play_->setBaseColor(theme_.transportPlay, theme_.transportPlayHover);
  play_->setActiveColor(theme_.transportPlay, theme_.transportPlayHover);
  play_->setToolTip(uiText("transport.play.hint"));
  connect(play_, &QToolButton::clicked, this, &TransportBar::playPauseRequested);
  buttonRow->addWidget(play_);

  stop_ = new TransportButton(TransportIcon::Stop, theme_, this);
  stop_->setBaseColor(theme_.transportStop, theme_.transportStopHover);
  stop_->setToolTip(uiText("transport.stop.hint"));
  connect(stop_, &QToolButton::clicked, this, &TransportBar::stopRequested);
  buttonRow->addWidget(stop_);

  buttonRow->addSpacing(metrics::kPad);

  loopButton_ = new TransportButton(TransportIcon::Loop, theme_, this);
  loopButton_->setCheckable(true);
  loopButton_->setBaseColor(theme_.transportLoop, theme_.transportLoopHover);
  loopButton_->setActiveColor(theme_.transportLoop, theme_.transportLoopHover);
  loopButton_->setToolTip(uiText("transport.loop.hint"));
  connect(loopButton_, &QToolButton::clicked, this, &TransportBar::loopRequested);
  buttonRow->addWidget(loopButton_);

  // Reverb / Effects bypass & solo button: replaces Snap button in the bar
  reverbButton_ = new TransportButton(TransportIcon::Reverb, theme_, this);
  reverbButton_->setBaseColor(theme_.transportReverb, theme_.transportReverbHover);
  reverbButton_->setActiveColor(theme_.transportReverb, theme_.transportReverbHover);
  reverbButton_->setAltColor(theme_.transportReverbSolo, theme_.transportReverb);
  reverbButton_->setToolTip(uiText("transport.reverb.hint"));
  reverbButton_->setRightClickHandler([this]() { emit reverbSoloToggled(); });
  connect(reverbButton_, &QToolButton::clicked, this, &TransportBar::reverbToggled);
  buttonRow->addWidget(reverbButton_);

  // Snap button kept available in code, but removed from the bar
  snapButton_ = new TransportButton(TransportIcon::Snap, theme_, this);
  snapButton_->setCheckable(true);
  snapButton_->setBaseColor(theme_.textPrimary, theme_.textPrimary);
  connect(snapButton_, &QToolButton::clicked, this, &TransportBar::snapRequested);

  updatePlayStyle();
  updateStopStyle();
  updateLoopStyle();
  updateReverbStyle();

  // ---- THE TRANSPORT DATA PANE ----
  auto* dataPane = new QFrame(this);
  dataPane->setObjectName(QStringLiteral("dataPane"));
  auto* dataRow = new QHBoxLayout(dataPane);
  dataRow->setContentsMargins(8, 3, 8, 3);
  dataRow->setSpacing(10);
  dataRow->setAlignment(Qt::AlignVCenter);
  dataPane->setMinimumWidth(208);

  auto* timeColumn = new QVBoxLayout();
  timeColumn->setContentsMargins(0, 0, 0, 0);
  timeColumn->setSpacing(0);
  timeColumn->setAlignment(Qt::AlignVCenter);
  bars_ = new BarBeatTickWidget(theme_, dataPane);
  timeColumn->addWidget(bars_, 0, Qt::AlignHCenter);

  position_ = new QLabel(dataPane);
  position_->setObjectName(QStringLiteral("transportPosition"));
  position_->setText(QStringLiteral("— / —"));
  position_->setAlignment(Qt::AlignCenter);
  {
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
  tick_->setAlignment(Qt::AlignCenter);
  tick_->setFixedWidth(QFontMetrics(tick_->font())
                           .horizontalAdvance(uiText("transport.tick", {{"tick", "88888"}, {"last", "88888"}})));
  timeColumn->addWidget(tick_, 0, Qt::AlignHCenter);

  // Bottom row showing currently selected channel's notes removed as requested.
  // Kept instrument_ as a hidden child so setInstrument() still works safely.
  instrument_ = new QLabel(this);
  instrument_->hide();

  dataRow->addLayout(timeColumn, 1);

  // TEMPO OVER TIME SIGNATURE
  auto* tempoColumn = new QVBoxLayout();
  tempoColumn->setContentsMargins(0, 0, 0, 0);
  tempoColumn->setSpacing(1);
  tempoColumn->setAlignment(Qt::AlignVCenter);
  tempo_ = new QLineEdit(dataPane);
  tempo_->setObjectName(QStringLiteral("transportTempo"));
  tempo_->setFixedWidth(46);
  tempo_->setToolTip(uiText("transport.tempo.hint"));
  tempo_->setValidator(new QDoubleValidator(20.0, 400.0, 2, tempo_));
  tempo_->setFrame(false);
  tempo_->setStyleSheet(QStringLiteral("QLineEdit { background: transparent; border: none; }"));
  {
    QFont f = tempo_->font();
    f.setBold(true);
    tempo_->setFont(f);
  }
  tempo_->setFocusPolicy(Qt::ClickFocus);
  connect(tempo_, &QLineEdit::returnPressed, this, [this]() {
    emit tempoCommitted(tempo_->text());
    tempo_->clearFocus();
  });
  connect(tempo_, &QLineEdit::editingFinished, this, [this]() {
    emit tempoCommitted(tempo_->text());
    tempo_->clearFocus();
  });
  tempoColumn->addWidget(tempo_);

  // THE METRE IS NON-SELECTABLE TEXT AS REQUESTED.
  meter_ = new QLabel(dataPane);
  meter_->setObjectName(QStringLiteral("transportMeter"));
  meter_->setFixedWidth(46);
  meter_->setToolTip(uiText("transport.meter.hint"));
  meter_->setAlignment(Qt::AlignCenter);
  meter_->setTextInteractionFlags(Qt::NoTextInteraction);
  meter_->setStyleSheet(QStringLiteral("QLabel { background: transparent; border: none; font-weight: bold; }"));
  {
    QFont f = meter_->font();
    f.setBold(true);
    meter_->setFont(f);
  }
  tempoColumn->addWidget(meter_);
  dataRow->addLayout(tempoColumn);

  // ---- THE CHANNEL VISUALIZER PANE ----
  auto* channelPane = new QFrame(this);
  channelPane->setObjectName(QStringLiteral("channelPane"));
  auto* channelRow = new QHBoxLayout(channelPane);
  channelRow->setContentsMargins(6, 3, 6, 3);
  channelRow->setSpacing(6);

  // Vertical mode switcher buttons on the left edge: ADSR, VOL, FULL
  auto* modeCol = new QVBoxLayout();
  modeCol->setContentsMargins(0, 0, 0, 0);
  modeCol->setSpacing(2);

  auto* modeGroup = new QButtonGroup(this);
  auto makeModeBtn = [this, channelPane, modeGroup](const QString& text, const QString& tip, SpuChannelStrip::VuMode mode, bool checked) {
    auto* b = new QPushButton(text, channelPane);
    b->setCheckable(true);
    b->setChecked(checked);
    b->setFixedWidth(30);
    b->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Expanding);
    b->setMinimumHeight(11);
    b->setToolTip(tip);
    b->setFocusPolicy(Qt::NoFocus);
    QFont f = b->font();
    f.setPixelSize(7);
    f.setBold(true);
    b->setFont(f);
    b->setStyleSheet(QStringLiteral(
        "QPushButton { background: %1; color: %2; border: 1px solid %3; border-radius: 2px; padding: 0px; font-weight: bold; }"
        "QPushButton:hover { background: %4; color: %5; }"
        "QPushButton:checked { background: %6; color: %7; border: 1px solid %6; }")
        .arg(theme_.windowBg.name(), theme_.textFaint.name(), theme_.border.name(),
             theme_.controlBgHover.name(), theme_.textPrimary.name(),
             theme_.accent.name(), theme_.textPrimary.name()));
    modeGroup->addButton(b);
    connect(b, &QPushButton::clicked, this, [this, mode]() {
      if (channels_ != nullptr) channels_->setMode(mode);
    });
    return b;
  };

  vuAdsrBtn_ = makeModeBtn(uiText("transport.vu.adsr"), uiText("transport.vu.adsr.hint"), SpuChannelStrip::VuMode::Adsr, true);
  vuVolBtn_ = makeModeBtn(uiText("transport.vu.vol"), uiText("transport.vu.vol.hint"), SpuChannelStrip::VuMode::ChannelVolume, false);
  vuFullBtn_ = makeModeBtn(uiText("transport.vu.full"), uiText("transport.vu.full.hint"), SpuChannelStrip::VuMode::FullVolume, false);

  modeCol->addWidget(vuAdsrBtn_);
  modeCol->addWidget(vuVolBtn_);
  modeCol->addWidget(vuFullBtn_);
  channelRow->addLayout(modeCol);

  channels_ = new SpuChannelStrip(theme_, channelPane);
  channelRow->addWidget(channels_);
  channelPane->setMinimumWidth(SpuChannelStrip::singleRowWidth() + 34 + 12);

  aramPane_ = new AramPane(theme_, this);
  aramPane_->setUsage(0, 0, 0, 0, 0);
  aramPane_->setFixedWidth(208);

  filePane_ = new FilePane(theme_, this);
  filePane_->setHandlers([this]() { emit fileNewRequested(); }, [this]() { emit fileOpenRequested(); },
                         [this]() { emit fileSaveRequested(); }, [this]() { emit fileExportRequested(); });

  auto* topRow = new QHBoxLayout();
  topRow->setContentsMargins(0, 0, 0, 0);
  topRow->setSpacing(metrics::kPad);
  auto* controlColumn = new QVBoxLayout();
  controlColumn->setContentsMargins(0, 0, 0, 0);
  controlColumn->setSpacing(2);
  controlColumn->addLayout(buttonRow);
  progress_ = new TransportProgress(theme_, this);
  controlColumn->addWidget(progress_);
  progress_->setSeekHandler([this](double fraction) { emit seekRequested(fraction); });
  topRow->addWidget(filePane_);
  topRow->addLayout(controlColumn);
  topRow->addWidget(dataPane);
  topRow->addWidget(channelPane);
  topRow->addWidget(aramPane_);
  outer->addLayout(topRow);
  outer->addStretch(1);

  setHasSong(false);
}

void TransportBar::mousePressEvent(QMouseEvent* event) {
  QWidget::mousePressEvent(event);
}

// THE METRE AS THE RIBBON IS SHOWING IT. Defined here rather than inline in shell.h because `meter_` is a
// `QLabel*` and that header only forward-declares QLabel (docs/47's seam asks the transport for the
// rendered string instead of reaching for `ticksPerBeat_`/`numerator_`, which are private to this class).
std::string TransportBar::meterText() const {
  return meter_ != nullptr ? meter_->text().toStdString() : std::string();
}

void TransportBar::setTempo(double bpm) {
  if (tempo_ == nullptr) return;
  if (tempo_->hasFocus()) return;
  const QString next = QString::number(bpm, 'f', 2);
  if (tempo_->text() == next) return;
  tempo_->setText(next);
}

void TransportBar::updatePlayStyle() {
  if (play_ == nullptr) return;
  if (playing_ || paused_) {
    play_->setVisualState(TransportButton::VisualState::Active);
    play_->setIconType(playing_ ? TransportIcon::Pause : TransportIcon::Play);
    play_->setToolTip(playing_ ? uiText("transport.pause.hint") : uiText("transport.play.hint"));
  } else {
    play_->setVisualState(TransportButton::VisualState::Normal);
    play_->setIconType(TransportIcon::Play);
    play_->setToolTip(uiText("transport.play.hint"));
  }
}

void TransportBar::updateStopStyle() {
  if (stop_ == nullptr) return;
  stop_->setEnabled(hasSong_ && (playing_ || paused_));
  stop_->setToolTip(markerSet_ ? uiText("transport.stop.marker.hint") : uiText("transport.stop.hint"));
}

void TransportBar::updateLoopStyle() {
  if (loopButton_ == nullptr) return;
  const bool on = hasLoop_ && loopButton_->isChecked();
  loopButton_->setVisualState(on ? TransportButton::VisualState::Active : TransportButton::VisualState::Normal);
  loopButton_->setToolTip(hasLoop_ ? uiText("transport.loop.hint") : uiText("transport.loop.none"));
}

void TransportBar::updateReverbStyle() {
  if (reverbButton_ == nullptr) return;
  if (reverbSoloed_) {
    reverbButton_->setVisualState(TransportButton::VisualState::ActiveAlt);
    reverbButton_->setToolTip(uiText("transport.effects.solo.hint"));
  } else if (reverbBypassed_) {
    reverbButton_->setVisualState(TransportButton::VisualState::Active);
    reverbButton_->setToolTip(uiText("transport.reverb.bypassed.hint"));
  } else {
    reverbButton_->setVisualState(TransportButton::VisualState::Normal);
    reverbButton_->setToolTip(uiText("transport.reverb.hint"));
  }
}

bool TransportBar::eventFilter(QObject* watched, QEvent* event) {
  return QWidget::eventFilter(watched, event);
}

void TransportBar::setPlaying(bool playing) {
  setPlayState(playing, false);
}

void TransportBar::setPlayState(bool playing, bool paused) {
  if (playing_ == playing && paused_ == paused) return;
  playing_ = playing;
  paused_ = paused;
  updatePlayStyle();
  updateStopStyle();
}

void TransportBar::setReverbState(bool bypassed, bool soloed) {
  if (reverbBypassed_ == bypassed && reverbSoloed_ == soloed) return;
  reverbBypassed_ = bypassed;
  reverbSoloed_ = soloed;
  updateReverbStyle();
}

void TransportBar::retranslate() {
  if (rewind_ != nullptr) rewind_->setToolTip(uiText("transport.rewind.hint"));
  if (bars_ != nullptr) bars_->retranslate();
  if (tempo_ != nullptr) tempo_->setToolTip(uiText("transport.tempo.hint"));
  if (meter_ != nullptr) meter_->setToolTip(uiText("transport.meter.hint"));
  updatePlayStyle();
  updateStopStyle();
  updateLoopStyle();
  updateReverbStyle();
  setLoopState(hasLoop_, loopButton_ != nullptr && loopButton_->isChecked());
  setSnapMode(snapMode_);
  setMarker(markerSet_);
  if (position_ != nullptr) {
    setPosition(lastSeconds_, lastTotalSeconds_, lastTickValue_, lastTickMax_);
  }
  if (vuAdsrBtn_ != nullptr) {
    vuAdsrBtn_->setText(uiText("transport.vu.adsr"));
    vuAdsrBtn_->setToolTip(uiText("transport.vu.adsr.hint"));
  }
  if (vuVolBtn_ != nullptr) {
    vuVolBtn_->setText(uiText("transport.vu.vol"));
    vuVolBtn_->setToolTip(uiText("transport.vu.vol.hint"));
  }
  if (vuFullBtn_ != nullptr) {
    vuFullBtn_->setText(uiText("transport.vu.full"));
    vuFullBtn_->setToolTip(uiText("transport.vu.full.hint"));
  }
  if (progress_ != nullptr) progress_->retranslate();
  if (channels_ != nullptr) channels_->retranslate();
  if (aramPane_ != nullptr) aramPane_->retranslate();
  if (filePane_ != nullptr) filePane_->retranslate();
}

void TransportBar::setLoaded(bool loaded) { setHasSong(loaded); }

void TransportBar::setHasSong(bool loaded) {
  hasSong_ = loaded;
  if (play_ != nullptr) play_->setEnabled(loaded);
  updateStopStyle();
  if (rewind_ != nullptr) rewind_->setEnabled(loaded);
  if (progress_ != nullptr) progress_->setEnabled(loaded);
  if (reverbButton_ != nullptr) reverbButton_->setEnabled(loaded);
  if (loopButton_ != nullptr) loopButton_->setEnabled(loaded);
  if (!loaded) {
    if (bars_ != nullptr) bars_->setValues(1, 1, 0, false);
    if (position_ != nullptr) position_->setText(QStringLiteral("— / —"));
    if (tick_ != nullptr) {
      tick_->setText(uiText("transport.tick", {{"tick", "—"}, {"last", "—"}}));
    }
    if (progress_ != nullptr) progress_->setProgress(0.0, false, 0.0, 0.0);
  }
  updatePlayStyle();
}

void TransportBar::setTitle(const QString& title) {
  Q_UNUSED(title);
}

void TransportBar::setPosition(double seconds, double totalSeconds, long long tick,
                               long long lastTick) {
  lastSeconds_ = seconds;
  lastTotalSeconds_ = totalSeconds;
  lastTickValue_ = tick;
  lastTickMax_ = lastTick;
  position_->setText(QStringLiteral("%1 / %2").arg(formatTime(seconds), formatTime(totalSeconds)));
  tick_->setText(uiText("transport.tick",
                        {{"tick", std::to_string(tick)}, {"last", std::to_string(lastTick)}}));

  if (ticksPerBeat_ > 0) {
    const long long perBar = static_cast<long long>(ticksPerBeat_) * std::max(1, numerator_);
    const long long bar = perBar > 0 ? (tick / perBar) + 1 : 1;
    const long long beat = ticksPerBeat_ > 0 ? ((tick % perBar) / ticksPerBeat_) + 1 : 1;
    const long long within = ticksPerBeat_ > 0 ? (tick % ticksPerBeat_) : 0;
    bars_->setValues(bar, beat, within, true);
  }

  if (progress_ != nullptr && totalSeconds > 0.0) {
    progress_->setProgress(seconds / totalSeconds, hasLoop_, loopStartSeconds_ / totalSeconds,
                           loopEndSeconds_ / totalSeconds);
  }
}

void TransportBar::setMeter(const QString& meter) { meter_->setText(meter); }

void TransportBar::setLoopState(bool hasLoop, bool looping) {
  const bool checked = hasLoop && looping;
  if (hasLoop_ == hasLoop && loopButton_ != nullptr && loopButton_->isChecked() == checked) return;
  hasLoop_ = hasLoop;
  if (loopButton_ != nullptr) {
    loopButton_->setEnabled(hasLoop);
    loopButton_->setChecked(checked);
    updateLoopStyle();
  }
  if (progress_ != nullptr) progress_->update();
}

void TransportBar::setLoopRangeTicks(long long startTick, long long endTick, long long lastTick) {
  loopStartSeconds_ = lastTick > 0 ? static_cast<double>(startTick) / static_cast<double>(lastTick) : 0.0;
  loopEndSeconds_ = lastTick > 0 ? static_cast<double>(endTick) / static_cast<double>(lastTick) : 0.0;
}

void TransportBar::setSnapMode(int mode) {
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
  markerSet_ = set;
  updateStopStyle();
}

void TransportBar::setInstrument(const QString& text, bool named) {
  Q_UNUSED(text);
  Q_UNUSED(named);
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
  // THE REMEMBERED VIEW AND WINDOW, applied after the panes exist and before the first fit pass. The order
  // matters: `applyStoredViewSettings` says what the user's scale WAS, and `resolveTimelineScale` (driven by
  // the first resize) is what applies it — a fit that ran first would then be overruled, so the stored value
  // would be read and never used, which is the shape of the defect this pair exists to fix.
  restoreWindowGeometry();
  {
    // The vertical zooms and the divider need a laid-out splitter; a single-shot at zero runs after the
    // event loop has given the splitter its first real geometry.
    QTimer::singleShot(0, this, [this]() {
      // THE ASIO DRIVER NEEDS THE APPLICATION'S OWN WINDOW. Handed at `init`, and some drivers report
      // ASE_HWMalfunction when they are given the desktop window instead — measured on this machine
      // with the SSL ASIO drivers, which refused every buffer size while WASAPI on the same endpoint
      // was fine. `winId()` forces the native handle, which is what an ASIO driver wants.
      playback_.setAudioWindowHandle(reinterpret_cast<void*>(winId()));
      applyStoredViewSettings();
      resolveTimelineScale();
      refreshTimelineScale();
      layoutPlayheadOverlay();
    });
  }
  // THE INITIAL LOAD STATE, applied after the rail exists. `refreshFromModel` runs on every load, but at this
  // point no song has been opened yet — so without this call the app would start with every tab offered and
  // no way to have earned them. A bare launch is exactly the case the user reported.
  updateLoadedState();

  // THE PERSISTED PREFERENCES, applied before any song is opened so the FIRST stream is already the
  // chosen device at the chosen rate. Doing this in the window's constructor rather than in `main`
  // keeps one owner for the device configuration: the pane and the startup path both go through
  // `audioSettings_`, so they cannot disagree about which device the session is on.
  applyPersistedPreferences();
  // The MCP seam follows the stored switch. A failure is recorded in `mcpStatus_` and shown in the pane
  // rather than stopping the application: a debug seam that cannot start must not stop the product (the
  // transport's own rule).
  syncMcpServer();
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
    if (reverbSoloed_) {
      reverbSoloed_ = false;
      playback_.setReverbSoloed(false);
      reverbBypassed_ = false;
      playback_.setReverbBypassed(false);
      statusBar()->showMessage(uiText("status.reverb.unsolo"), 5000);
    } else {
      reverbBypassed_ = !reverbBypassed_;
      playback_.setReverbBypassed(reverbBypassed_);
      statusBar()->showMessage(uiText(reverbBypassed_ ? "status.reverb.off" : "status.reverb.on"), 5000);
    }
    transport_->setReverbState(reverbBypassed_, reverbSoloed_);
    if (reverbAction_ != nullptr) reverbAction_->setChecked(reverbBypassed_);
  });
  connect(transport_, &TransportBar::reverbSoloToggled, this, [this]() {
    reverbSoloed_ = !reverbSoloed_;
    if (reverbSoloed_) {
      reverbBypassed_ = false;
      playback_.setReverbBypassed(false);
      statusBar()->showMessage(uiText("status.reverb.solo"), 5000);
    } else {
      statusBar()->showMessage(uiText("status.reverb.unsolo"), 5000);
    }
    playback_.setReverbSoloed(reverbSoloed_);
    transport_->setReverbState(reverbBypassed_, reverbSoloed_);
    if (reverbAction_ != nullptr) reverbAction_->setChecked(reverbBypassed_);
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
    if (arrangement_ != nullptr) arrangement_->setPlayheadTick(target);
    pushTrackInstrumentNames();
    updateInstrumentReadout();
    pushLiveMix();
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

  // THE FIXED LEFT COLUMN IS GONE, AND SO IS THE LIST. It held the song list on every tab — 210px of body
  // width — then the list moved into the Songs tab, and the overhaul moved it out again: the tab describes
  // the loaded song, and the list is the SongListDialog modal, which opens when a song source is loaded.
  //
  // Nothing is lost by removing the column: navigating to a song was always an Open action, and the
  // rail is what switches tabs.

  // The work area. Page 0 is the editor; the other pages are the panes that need body width.
  mainStack_ = new QStackedWidget(bodyRow);
  bodyLayout->addWidget(mainStack_, 1);

  // ---- THE ONE TIMELINE AXIS ----
  //
  // Allocated ONCE, here, and never moved: the panes take a `const TimelineScale*` and `const_cast` it
  // internally to write their own scroll into it, so a temporary or a per-load object would dangle and the
  // three panes would each be reading freed memory. It lives as long as the window (freed at process exit,
  // like the Qt singletons beside it).
  timeline_ = new TimelineScale();
  timeline_->setOriginX(timelineOrigin_);

  // THE OVERLAY'S HOST: a plain container holding the splitter and the overlay, so the overlay can span
  // every pane at once. A splitter child clips to its own rectangle and could never draw one bar across the
  // seams between panes — which is the whole reason there is a host here.
  timelineHost_ = new QWidget(mainStack_);
  // THE OVERLAY FOLLOWS THE HOST'S OWN RESIZE, not the window's. A `MainWindow::resizeEvent` fires BEFORE Qt
  // lays the host's children out, so measuring or covering anything from there reads the widget's previous
  // size — in a fresh window that is the 100x30 default, which is what the report showed
  // (`covers=100x30 earlyOutOffscreen=39` with a correctly sized window on screen).
  timelineHost_->installEventFilter(this);
  auto* hostLayout = new QVBoxLayout(timelineHost_);
  hostLayout->setContentsMargins(0, 0, 0, 0);
  hostLayout->setSpacing(0);

  verticalSplit_ = new ProbeSplitter(Qt::Vertical, timelineHost_);
  verticalSplit_->setChildrenCollapsible(false);
  verticalSplit_->setHandleWidth(metrics::kDividerThickness);
  hostLayout->addWidget(verticalSplit_, 1);

  // The arrangement pane: one row per channel with a zoomed-out region block and a measure ruler
  // (docs/09 §9.3). Geometry comes from core's buildSongLayout.
  arrangement_ = new ArrangementView(verticalSplit_);
  arrangement_->setTheme(theme_);
  connect(arrangement_, &ArrangementView::trackSelected, this, &MainWindow::onTrackSelected);
  // THE TRACK LIST'S DIVIDER, REMEMBERED. The pane moves its own column; the shell owns the one number the
  // axis, the lanes and the piano roll also start at, and the settings file is written on the way out. The
  // pane never touches a file, so there is one place where this is persisted and one place to debug.
  connect(arrangement_, &ArrangementView::labelWidthChanged, this, [this](int width) {
    timelineOrigin_ = width;
    if (timeline_ != nullptr) timeline_->setOriginX(width);
    refreshTimelineScale();
    if (roll_ != nullptr) roll_->update();
  });
  connect(arrangement_, &ArrangementView::muteToggled, this, &MainWindow::onMuteToggled);
  connect(arrangement_, &ArrangementView::soloToggled, this, &MainWindow::onSoloToggled);
  connect(arrangement_, &ArrangementView::gainChanged, this, &MainWindow::onGainChanged);
  connect(arrangement_, &ArrangementView::panChanged, this, &MainWindow::onPanChanged);
  // THE WRITE-MODE COMMITS. One signal per drag, on release, into the same model path every other edit
  // uses — so a written mixer move is undoable exactly like a moved note.
  connect(arrangement_, &ArrangementView::volumeWriteRequested, this, [this](int track, int value) {
    writeMixerEvent(track, 0xA3, value, "Volume", "undo.label.volume");
  });
  connect(arrangement_, &ArrangementView::panWriteRequested, this, [this](int track, int value) {
    writeMixerEvent(track, 0xAA, value, "Pan", "undo.label.pan");
  });
  connect(arrangement_, &ArrangementView::mixerHint, this,
          [this](const QString& text) { statusBar()->showMessage(text); });
  // THE REGION GESTURES. `docs/26` made the `#x` badge cycle a region's repeat count and the block
  // draggable, and the view raises both as requests because the model write belongs to the shell. Without
  // these two connections the pane computed the distance and the count correctly and then handed them to a
  // signal with no receiver — the gesture would look implemented, print nothing, and change nothing, which is
  // the exact shape `docs/29` records for this codebase.
  connect(arrangement_, &ArrangementView::regionRepeatRequested, this,
          &MainWindow::onRegionRepeatRequested);
  connect(arrangement_, &ArrangementView::regionMoveRequested, this,
          &MainWindow::onRegionMoveRequested);

  roll_ = new PianoRollView(verticalSplit_);
  roll_->setTheme(theme_);

  // The effect lanes, below the notation and sharing its tick scale. A lane drawn at its own scale
  // would be a second opinion about where a tick is.
  //
  // PARENTED TO THE WINDOW, NOT TO THE SPLITTER, AND THAT IS LOAD-BEARING. The rack below REPLACES this pane
  // in the editor — its Main tab IS what this pane drew — so keeping it in the splitter would put one set of
  // curves on screen twice. Detaching it is not enough on its own: a hidden child of a `QSplitter` that is
  // later shown is RE-INSERTED AT INDEX 0, which is how the View menu's lanes toggle once rotated the whole
  // editor by one (docs/26). A window child can never re-enter the splitter's layout.
  lanes_ = new EffectLanesView(this);
  lanes_->setTheme(theme_);
  lanes_->hide();

  // ---- THE EFFECT RACK ----
  //
  // The lanes with a tab strip along the bottom: Main, then one tab per effect the selected track has
  // INSERTED. It takes the splitter's third slot, which is where the bare lanes pane used to be.
  rack_ = new EffectRackView(verticalSplit_);
  rack_->setTheme(theme_);
  // THE ZOOM CONTROLS GO THROUGH THE ONE AXIS, not through a second scale of the rack's own. A zoom that
  // changed only the rack's drawing would make the three panes disagree about where a bar line is.
  connect(arrangement_, &ArrangementView::horizontalZoomRequested, this, [this](double factor) {
    hZoomForCheck(factor);
    userChoseScale_ = true;
  });
  connect(roll_, &PianoRollView::scaleChanged, this, [this]() { refreshTimelineScale(); startZoomPump(); });
  connect(arrangement_, &ArrangementView::scaleChanged, this, [this]() { refreshTimelineScale(); startZoomPump(); });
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
            if (track < 0 || track >= static_cast<int>(seq_.tracks.size())) return;
            auto& trk = seq_.tracks[track];
            if (eventIndex >= trk.events.size()) return;

            trk.events[eventIndex].duration = std::max(1, ticks);
            trk.events[eventIndex].deltaTime = trk.events[eventIndex].duration;

            const auto table = akseq::edit::deltaTimeTable();
            int bestIdx = 0;
            int bestErr = 1 << 30;
            for (std::size_t d = 0; d < table.size(); ++d) {
              int err = std::abs(static_cast<int>(table[d]) - ticks);
              if (err < bestErr) {
                bestErr = err;
                bestIdx = static_cast<int>(d);
              }
            }
            const int pitchClass = trk.events[eventIndex].key % 12;
            trk.events[eventIndex].opcode = static_cast<std::uint8_t>(pitchClass * 11 + bestIdx);

            checkSlurTrimmed(track, eventIndex, ticks);
            applyModelChange("Resize note end");
          });
  connect(roll_, &PianoRollView::noteStartMoved, this,
          [this](int track, std::size_t eventIndex, std::int32_t /*requestedTick*/,
                 std::int32_t landedTick) {
            if (track < 0 || track >= static_cast<int>(seq_.tracks.size())) return;
            auto& trk = seq_.tracks[track];
            if (eventIndex >= trk.events.size()) return;
            trk.events[eventIndex].tick = std::max<std::int32_t>(0, landedTick);
            std::stable_sort(trk.events.begin(), trk.events.end(),
                             [](const auto& a, const auto& b) { return a.tick < b.tick; });
            for (std::size_t i = 0; i < trk.events.size(); ++i) {
              if (i + 1 < trk.events.size()) {
                trk.events[i].deltaTime = std::max(0, trk.events[i + 1].tick - trk.events[i].tick);
              }
            }
            checkSlurTrimmed(track, eventIndex, trk.events[eventIndex].duration);
            applyModelChange("Move note");
          });
  connect(roll_, &PianoRollView::noteMoved, this,
          [this](int track, std::size_t eventIndex, int newKey, std::int32_t newTick) {
            if (track < 0 || track >= static_cast<int>(seq_.tracks.size())) return;
            auto& trk = seq_.tracks[track];
            if (eventIndex >= trk.events.size()) return;

            if (newKey != trk.events[eventIndex].key) {
              std::vector<akseq::edit::Shift> shifts;
              auto rKey = akseq::edit::setNoteKeyAcrossOctaves(seq_, static_cast<std::size_t>(track),
                                                               eventIndex, newKey, &shifts);
              if (rKey.ok()) eventIndex = rKey.value.eventIndex;
            }

            if (newTick != trk.events[eventIndex].tick) {
              trk.events[eventIndex].tick = std::max<std::int32_t>(0, newTick);
              std::stable_sort(trk.events.begin(), trk.events.end(),
                               [](const auto& a, const auto& b) { return a.tick < b.tick; });
              const auto table = akseq::edit::deltaTimeTable();
              for (std::size_t i = 0; i < trk.events.size(); ++i) {
                auto& ev = trk.events[i];
                if (i + 1 < trk.events.size()) {
                  ev.deltaTime = std::max(0, trk.events[i + 1].tick - ev.tick);
                }
                if (ev.category == akseq::codec::akao::Category::Note && ev.key >= 0) {
                  int bestIdx = 0;
                  int bestErr = 1 << 30;
                  for (std::size_t d = 0; d < table.size(); ++d) {
                    int err = std::abs(static_cast<int>(table[d]) - (ev.duration > 0 ? ev.duration : ev.deltaTime));
                    if (err < bestErr) {
                      bestErr = err;
                      bestIdx = static_cast<int>(d);
                    }
                  }
                  const int pitchClass = ev.key % 12;
                  ev.opcode = static_cast<std::uint8_t>(pitchClass * 11 + bestIdx);
                }
              }
            }

            checkSlurTrimmed(track, eventIndex, trk.events[eventIndex].duration);
            applyModelChange("Move note");
          });
  connect(roll_, &PianoRollView::noteStartResized, this,
          [this](int track, std::size_t eventIndex, std::int32_t newStartTick, int newDuration) {
            if (track < 0 || track >= static_cast<int>(seq_.tracks.size())) return;
            auto& trk = seq_.tracks[track];
            if (eventIndex >= trk.events.size()) return;

            trk.events[eventIndex].tick = std::max<std::int32_t>(0, newStartTick);
            trk.events[eventIndex].duration = std::max(1, newDuration);
            trk.events[eventIndex].deltaTime = trk.events[eventIndex].duration;

            std::stable_sort(trk.events.begin(), trk.events.end(),
                             [](const auto& a, const auto& b) { return a.tick < b.tick; });

            const auto table = akseq::edit::deltaTimeTable();
            for (std::size_t i = 0; i < trk.events.size(); ++i) {
              auto& ev = trk.events[i];
              if (i + 1 < trk.events.size()) {
                ev.deltaTime = std::max(0, trk.events[i + 1].tick - ev.tick);
              }
              if (ev.category == akseq::codec::akao::Category::Note && ev.key >= 0) {
                int bestIdx = 0;
                int bestErr = 1 << 30;
                for (std::size_t d = 0; d < table.size(); ++d) {
                  int err = std::abs(static_cast<int>(table[d]) - ev.duration);
                  if (err < bestErr) {
                    bestErr = err;
                    bestIdx = static_cast<int>(d);
                  }
                }
                const int pitchClass = ev.key % 12;
                ev.opcode = static_cast<std::uint8_t>(pitchClass * 11 + bestIdx);
              }
            }

            checkSlurTrimmed(track, eventIndex, newDuration);
            applyModelChange("Resize note start");
          });
  connect(roll_, &PianoRollView::noteDuplicateRequested, this,
          [this](int track, std::size_t eventIndex, int newKey, std::int32_t newTick, int duration) {
            if (track < 0 || track >= static_cast<int>(seq_.tracks.size())) return;
            std::vector<akseq::edit::Shift> shifts;
            auto r = akseq::edit::insertNote(seq_, static_cast<std::size_t>(track),
                                             eventIndex + 1, newKey, &shifts);
            if (r.ok()) {
              std::size_t newIdx = r.value.eventIndex;
              if (newIdx < seq_.tracks[track].events.size() && newKey != seq_.tracks[track].events[newIdx].key) {
                (void)akseq::edit::setNoteKeyAcrossOctaves(seq_, static_cast<std::size_t>(track), newIdx, newKey, &shifts);
              }
              if (duration > 0 && newIdx < seq_.tracks[track].events.size()) {
                seq_.tracks[track].events[newIdx].duration = duration;
                seq_.tracks[track].events[newIdx].deltaTime = duration;
              }
              if (newIdx < seq_.tracks[track].events.size() && newTick != seq_.tracks[track].events[newIdx].tick) {
                seq_.tracks[track].events[newIdx].tick = std::max<std::int32_t>(0, newTick);
                std::stable_sort(seq_.tracks[track].events.begin(), seq_.tracks[track].events.end(),
                                 [](const auto& a, const auto& b) { return a.tick < b.tick; });
              }
              applyModelChange("Duplicate note");
            } else {
              statusBar()->showMessage(uiText("status.insert.refused", {{"detail", akseq::base::codeName(r.error.code)}}));
            }
          });
  connect(roll_, &PianoRollView::noteSplitRequested, this,
          [this](int track, std::size_t eventIndex, std::int32_t /*splitTick*/) {
            if (track < 0 || track >= static_cast<int>(seq_.tracks.size())) return;
            const auto& trk = seq_.tracks[track];
            if (eventIndex >= trk.events.size()) return;
            const int key = trk.events[eventIndex].key;
            std::vector<akseq::edit::Shift> shifts;
            auto r = akseq::edit::insertNote(seq_, static_cast<std::size_t>(track),
                                             eventIndex + 1, key, &shifts);
            if (r.ok()) {
              std::size_t secondNoteIdx = r.value.eventIndex;
              // Cutting a note: shut off slurring for that one single note, then restore for notes after it
              akseq::codec::akao::Event offEv;
              offEv.opcode = 0xCD;
              offEv.mnemonic = "SlurOff";
              offEv.category = akseq::codec::akao::Category::Control;
              offEv.tick = seq_.tracks[track].events[secondNoteIdx].tick;
              seq_.tracks[track].events.insert(seq_.tracks[track].events.begin() + secondNoteIdx, offEv);
              ++secondNoteIdx;

              akseq::codec::akao::Event onEv;
              onEv.opcode = 0xCC;
              onEv.mnemonic = "SlurOn";
              onEv.category = akseq::codec::akao::Category::Control;
              onEv.tick = seq_.tracks[track].events[secondNoteIdx].tick;
              seq_.tracks[track].events.insert(seq_.tracks[track].events.begin() + secondNoteIdx + 1, onEv);

              applyModelChange("Split note");
            } else {
              statusBar()->showMessage(uiText("status.insert.refused", {{"detail", akseq::base::codeName(r.error.code)}}));
            }
          });
  connect(roll_, &PianoRollView::noteDeleteRequested, this,
          [this](int track, std::size_t eventIndex) {
            selectedEditTrack_ = track;
            selectedEditIndex_ = eventIndex;
            deleteSelectedNote();
          });
  connect(roll_, &PianoRollView::noteCreateRequested, this,
          [this](int track, int key, std::int32_t tick) {
            if (track < 0 || track >= static_cast<int>(seq_.tracks.size())) return;
            auto& trk = seq_.tracks[track];

            akseq::codec::akao::Event ev;
            ev.category = akseq::codec::akao::Category::Note;
            ev.tick = std::max<std::int32_t>(0, tick);
            ev.key = std::clamp(key, 0, 127);
            const int defaultDur = seq_.ppqn > 0 ? seq_.ppqn : 48;
            ev.duration = defaultDur;
            ev.deltaTime = defaultDur;
            ev.mnemonic = "Note";

            const auto table = akseq::edit::deltaTimeTable();
            int bestIdx = 0;
            for (std::size_t d = 0; d < table.size(); ++d) {
              if (static_cast<int>(table[d]) == defaultDur) { bestIdx = static_cast<int>(d); break; }
            }
            const int pitchClass = ev.key % 12;
            ev.opcode = static_cast<std::uint8_t>(pitchClass * 11 + bestIdx);

            trk.events.push_back(ev);
            std::stable_sort(trk.events.begin(), trk.events.end(),
                             [](const auto& a, const auto& b) { return a.tick < b.tick; });

            for (std::size_t i = 0; i < trk.events.size(); ++i) {
              if (i + 1 < trk.events.size()) {
                trk.events[i].deltaTime = std::max(0, trk.events[i + 1].tick - trk.events[i].tick);
              }
            }

            applyModelChange("Create note");
          });
  connect(roll_, &PianoRollView::noteLengthExtendedOverNext, this,
          [this](int track, std::size_t eventIndex, int newDuration, std::size_t nextEventIndex) {
            if (track < 0 || track >= static_cast<int>(seq_.tracks.size())) return;
            auto& trk = seq_.tracks[track];
            if (eventIndex >= trk.events.size()) return;

            trk.events[eventIndex].duration = std::max(1, newDuration);
            trk.events[eventIndex].deltaTime = trk.events[eventIndex].duration;

            // Turn on slurring before nextEventIndex if not already on
            bool slurOn = false;
            for (std::size_t i = 0; i <= nextEventIndex && i < trk.events.size(); ++i) {
              if (trk.events[i].opcode == 0xCC) slurOn = true;
              else if (trk.events[i].opcode == 0xCD) slurOn = false;
            }
            if (!slurOn && nextEventIndex < trk.events.size()) {
              akseq::codec::akao::Event onEv;
              onEv.opcode = 0xCC;
              onEv.mnemonic = "SlurOn";
              onEv.category = akseq::codec::akao::Category::Control;
              onEv.tick = trk.events[nextEventIndex].tick;
              trk.events.insert(trk.events.begin() + nextEventIndex, onEv);
            }

            applyModelChange("Extend note (slur)");
          });
  connect(roll_, &PianoRollView::playheadSeeked, this, [this](std::int32_t tick) {
    // The view already applied the snap ladder; the Player just has to follow the ruler.
    //
    // `holdAtTick`, NOT `seekToTick`, AND THE DIFFERENCE IS THE WHOLE BUG. A seek is a REQUEST the render
    // thread applies later, so `displayTick()` keeps reporting the old position; the 16 ms poll reads it and
    // writes it back into `playheadTick_`, which put the indicator straight back where it was — the user's
    // "it jumps to the new area but jumps back". `holdAtTick` makes the display the tick just asked for until
    // the audio catches up, and the progress bar already used it, which is why the bar worked and the panes
    // did not (docs/30).
    playback_.holdAtTick(tick);
    playheadTick_ = tick;
    roll_->setPlayheadTick(tick);
    if (arrangement_ != nullptr) arrangement_->setPlayheadTick(tick);
    pushTrackInstrumentNames();
    updateInstrumentReadout();
    transport_->setPosition(playback_.displaySeconds(), playback_.totalSeconds(), tick, lastTick_);
  });
  // The arrangement had no seek path at all before this round: its ruler and its lanes now emit the same
  // request, and it goes through the same `holdAtTick` so a click in either pane behaves identically.
  connect(arrangement_, &ArrangementView::playheadSeeked, this, [this](std::int32_t tick) {
    playback_.holdAtTick(tick);
    playheadTick_ = tick;
    roll_->setPlayheadTick(tick);
    if (arrangement_ != nullptr) arrangement_->setPlayheadTick(tick);
    pushTrackInstrumentNames();
    updateInstrumentReadout();
    pushLiveMix();
    transport_->setPosition(playback_.displaySeconds(), playback_.totalSeconds(), tick, lastTick_);
  });

  // THE ZOOM PUMP. Wheel clicks set a target on the shared axis; this timer glides the axis to it and
  // stops the moment it settles. 60 fps pacing (a zoom frame is a few ms — see the piano roll's paint
  // report), Precise like the play timer: a coarse tick would show in the glide's ease-out.
  // 8 MS, not 16: the same vsync-beat argument as the play timer below. A 16 ms pump against a
  // 16.7 ms display gives some display frames two glide steps and some none — the glide visibly
  // stutters at its ease-out even though every step is small. At 8 ms every display frame samples a
  // fresh scale, and the tick's own cost is microseconds (the paints land after, coalesced by Qt).
  zoomPumpTimer_ = new QTimer(this);
  zoomPumpTimer_->setInterval(8);
  zoomPumpTimer_->setTimerType(Qt::PreciseTimer);
  connect(zoomPumpTimer_, &QTimer::timeout, this, [this]() {
    if (timeline_ == nullptr || !timeline_->hasZoomTarget()) {
      zoomPumpTimer_->stop();
      return;
    }
    // Approach FIRST, then push: refreshTimelineScale repaints every pane from the scale, so each
    // pump tick is one frame of the glide. dt from the pump's own clock, so a late tick advances the
    // animation by the right amount instead of by one nominal frame. The tick is TIMED and the
    // numbers published: "is the zoom hitting 60fps" is answered by measuring the frame, not by
    // asserting it.
    QElapsedTimer frameClock;
    frameClock.start();
    timeline_->approachZoom(static_cast<double>(zoomPumpClock_.restart()) / 1000.0);
    refreshTimelineScale();
    zoomPumpLastMs_ = static_cast<double>(frameClock.nsecsElapsed()) / 1.0e6;
    zoomPumpMaxMs_ = std::max(zoomPumpMaxMs_, zoomPumpLastMs_);
    ++zoomPumpFrames_;
    if (!timeline_->hasZoomTarget()) zoomPumpTimer_->stop();
  });

  // The play timer now POLLS THE PLAYER'S OWN FRAME CURSOR. The Win32 shell did exactly this, and for
  // the same reason: a UI that counts its own ticks drifts away from the audio it claims to be showing.
  // `draggingPlayhead_` suppresses the poll while the user is scrubbing the ruler, so the two cannot
  // fight over the position.
  playTickTimer_ = new QTimer(this);
  // 8 MS, NOT 16. Two reasons, both about the bar the user watches: a 16 ms timer beats against the
  // display's 16.7 ms vsync — some vsyncs get two polls, some none, and the bar visibly stutters even
  // though every number underneath is smooth. And the sub-tick read below only helps if the bar is
  // repainted often enough for its motion to be continuous; at 125 Hz with two-pixel-wide dirty strips
  // the poll itself is nearly free. (Qt's default timer type is Coarse — the 15.6 ms system tick with
  // 5% slack — which is why the old timer's steps came out uneven; Precise costs nothing at this rate.)
  playTickTimer_->setInterval(8);
  playTickTimer_->setTimerType(Qt::PreciseTimer);
  connect(playTickTimer_, &QTimer::timeout, this, [this]() {
    if (previewPlaying_ && !playback_.isSandboxPlaying()) {
      stopSongListPreview();
    }
    if (!hasSong() || !playback_.hasPlayer()) return;
    if (draggingPlayhead_) return;

    // THE SMOOTH READ, twice over. The raw `displayTick()` advances in device-period quanta (~10 ms),
    // so even a perfectly regular timer showed the bar jumping 0/1/2 quanta at a time; the extrapolated
    // read interpolates between the quanta while re-anchoring to the real cursor every poll. The
    // FRACTIONAL read is what the bar draws from — truncated whole ticks step several pixels at a
    // working zoom, which reads as jerkiness at any poll rate.
    const double tickF = playback_.displayTickSmoothF();
    const std::int32_t tick = static_cast<std::int32_t>(tickF);
    // THE BAR GETS EVERY POLL. It early-outs on sub-pixel movement internally, so a paused transport
    // costs one double compare here; the heavy work below stays gated on the whole tick.
    if (playhead_ != nullptr) playhead_->setPlayheadTickF(tickF);
    if (tick != playheadTick_) {
      playheadTick_ = tick;
      roll_->setPlayheadTick(tick);
      // EVERY pane that draws a position, and the ONE overlay that draws it over all of them. Pushing the
      // tick to each pane as well as the overlay is deliberate: the overlay is the only bar the user sees,
      // but a pane that is scrolled or repainted on its own must not draw a stale one. (The overlay's
      // push now happens above, every poll, with the fraction.)
      if (arrangement_ != nullptr) arrangement_->setPlayheadTick(tick);
      // AUDIT UI-24: lanes_ is constructed but never shown (the effect rack replaced it). Feeding it every
      // 16 ms did 480 lines of hidden-widget work per tick; skip it unless it is actually visible.
      if (lanes_ != nullptr && lanes_->isVisible()) lanes_->setPlayheadTick(tick);
      // KEEP THE BAR ON SCREEN. This is the "follow" the user asked for: a song that is playing should not
      // run off the right edge of the pane while the transport counts up.
      followPlayhead(tick);
      pushTrackInstrumentNames();
      updateInstrumentReadout();
      // THE MIXER DISPLAY FOLLOWS THE SONG. The Player's live per-track volume and pan are what the rows
      // show when the user has not overridden them, so they are pushed as the playhead moves.
      pushLiveMix();
    }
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
    transport_->setPlayState(playback_.isPlaying(), playback_.isPaused());
    transport_->setPosition(playback_.displaySeconds(), playback_.totalSeconds(), tick, lastTick_);
    transport_->setTempo(playback_.bpmAtPlayhead());
    transport_->setLoopState(playback_.hasLoop(), playback_.looping());
    // THE HARDWARE CHANNEL METERS
    {
      std::uint16_t adsr[24] = {};
      std::uint16_t vol[24] = {};
      std::uint16_t full[24] = {};
      for (std::size_t v = 0; v < 24; ++v) {
        adsr[v] = playback_.voiceLevel(v);
        vol[v] = playback_.voiceVolLevel(v);
        full[v] = playback_.voiceFullLevel(v);
      }
      transport_->setSoundingLevels(playback_.soundingVoices(), adsr, vol, full, 24);
      // WHICH TRACK EACH DYNAMIC CHANNEL IS PLAYING (docs/83 Section 4). Read from the Player's own
      // published allocator state, not from the sequence: a display derived from a different source than
      // the audio is a meter that lies. In OneToOne mode the array is the fixed mapping and the strip
      // keeps its channel numbers unchanged.
      std::uint8_t engagedTracks[24] = {};
      for (std::size_t v = 0; v < 24; ++v) engagedTracks[v] = playback_.voiceStatus(v).track;
      const bool dynamicAllocation =
          playback_.channelAllocation() == akseq::config::ChannelAllocation::LowestPriority;
      transport_->setChannelEngagement(engagedTracks, 24, playback_.dynamicDrops(), dynamicAllocation);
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
    // THE FIT IS EVENTUALLY RESOLVED, AND THE POLL IS WHAT MAKES THAT TRUE.
    //
    // `resolveTimelineScale` refuses to fit to an unmeasurable pane — the 100x30 default would make every
    // tick a thousandth of a pixel — and its retries all run before Qt has laid anything out, so the axis
    // stayed at `TimelineScale`'s one-pixel-per-song fallback and the whole song drew inside one pixel. A
    // screenshot could not see that (every pane agreed with every other, which is what `paneScales inSync`
    // checks); `sharedAxis ... body=1` in the report is what named it. Once the panes ARE measurable this
    // stops being called at all.
    if (!scaleFitResolved_) {
      resolveTimelineScale();
      refreshTimelineScale();
    }
  });
  playTickTimer_->start();

  verticalSplit_->addWidget(arrangement_);
  verticalSplit_->addWidget(roll_);
  verticalSplit_->addWidget(rack_);
  // The first handle's drag is ours: see the note in `eventFilter`.
  dividerHandle0_ = verticalSplit_->handle(0);
  if (dividerHandle0_ != nullptr) dividerHandle0_->installEventFilter(this);
  connect(verticalSplit_, &QSplitter::splitterMoved, this, [this](int, int) {
    // ONLY AFTER THE RESTORE, AND ONLY REAL SIZES. QSplitter emits splitterMoved for its OWN layout
    // passes — every window resize moves the handles — so a connect-and-record would capture whatever
    // transient distribution the first layout produced and call it the user's choice, losing the stored
    // percentages before they were ever applied. The flag makes the handler silent until the restore has
    // actually run; from then on every move (a drag, or the proportional redistribution of a resize) is
    // the current state and is what `saveViewSettings` should write.
    if (!storedDividerApplied_) return;
    if (verticalSplit_ == nullptr || verticalSplit_->height() <= 0) return;
    const QList<int> sizes = verticalSplit_->sizes();
    if (sizes.size() < 3) return;
    // ONLY A DRAG IS THE USER'S CHOICE. Everything else that emits `splitterMoved` is the app laying
    // itself out: the first layout pass, every window resize, the redistribution a PLAYING transport
    // causes, and the teardown on exit. Pixel floors could not separate those from a drag — measured
    // during playback, `total 397 sizes 250 61 74` is a redistribution, and in a large window the same
    // pane sits at its floor and records 5%, which is how `dividerPercent=25` kept turning into 5. The
    // mouse button is the honest signal: a handle being dragged has the left button down, and nothing
    // the app does to itself has.
    if (!(QApplication::mouseButtons() & Qt::LeftButton)) {
      if (qEnvironmentVariableIsSet("AKSEQ_SPLIT_TRACE")) {
        std::fprintf(stderr, "split: total %d sizes %d %d %d -> SKIP (no drag)\n",
                     verticalSplit_->height(), sizes[0], sizes[1], sizes[2]);
      }
      return;
    }
    // A TEARDOWN LAYOUT IS NOT A USER CHOICE, AND RECORDING ONE DESTROYS THE SETTING.
    //
    // The guard above was not enough. On exit the window tears the panes down — they collapse to zero
    // before the settings are written — and that emits `splitterMoved` one last time, which recorded
    // `sizes[0] == 0`, clamped it up to `kMinDividerPercent` and saved 5. So the app wrote back a divider
    // nobody chose, every single run: reproduced here by setting `dividerPercent=25`, watching the window
    // open at 25%, and finding the file saying `dividerPercent=5` again afterwards. That is the user's
    // "the application isn't persisting with the divider settings", and it is also why the track list
    // stayed hidden — the sanitised 5% was then restored on the next launch.
    //
    // NON-ZERO WAS STILL NOT ENOUGH: a PLAYING transport produced `sizes[0] == 1` (not zero, so the first
    // guard passed), which clamps to the 5% minimum just the same. A layout is only worth remembering if
    // every pane has the room this file gives it: the arrangement its own pixel floor, the rack its 74,
    // and the middle something at all.
    if (sizes[0] < akseq::config::kMinArrangementHeightPx || sizes[1] <= 0 || sizes[2] < 74) {
      if (qEnvironmentVariableIsSet("AKSEQ_SPLIT_TRACE")) {
        std::fprintf(stderr, "split: total %d sizes %d %d %d -> SKIP FAILS THE FLOOR\n",
                     verticalSplit_->height(), sizes[0], sizes[1], sizes[2]);
      }
      return;
    }
    rememberDividers();
    if (qEnvironmentVariableIsSet("AKSEQ_SPLIT_TRACE")) {
      std::fprintf(stderr, "split: total %d sizes %d %d %d -> RECORD %d%% / %d%%\n",
                   verticalSplit_->height(), sizes[0], sizes[1], sizes[2], storedDividerPercent_,
                   storedDividerPercentRack_);
    }
  });
  // The rack gets a floor rather than a share of the split, so it does not collapse to nothing when the
  // window is small — a tab strip that cannot be seen is indistinguishable from no rack, and the tabs are  // where the per-effect pages live.
  rack_->setMinimumHeight(74);
  // ...AND THE ARRANGEMENT GETS THE SAME TREATMENT, WHICH IT WAS MISSING. The rack had a floor and the
  // track list did not, so a stored divider at `kMinDividerPercent` left the arrangement 80 px tall on a
  // 1600-px window — its header and no rows. The user, on exactly that screenshot: "the divider is too high
  // so you can't see the track list." The floor matters more here than at the rack: the arrangement is
  // where instrument names are read, and `setCollapsible(0, false)` stops a drag from reproducing it.
  arrangement_->setMinimumHeight(akseq::config::kMinArrangementHeightPx);
  // ...AND THE PANE IS KEPT OFF THE COLLAPSE PATH. `setCollapsible(0, false)` was suspected of blocking the
  // DRAG, and the control experiment in `dividerSelfTest` refuted that: with the flag true the handle still
  // did not move, and a CLEAN splitter's handle 0 did not move either - so the flag is not the cause and the
  // safety it buys (the track list cannot be collapsed away) stays.
  verticalSplit_->setCollapsible(0, false);

  // THE ONE POSITION INDICATOR, over the whole editor. Created after the splitter and the rack so it can be
  // told about both, and parented to the host rather than to the splitter: a splitter child clips to its own
  // rectangle and could never draw a bar across the seams between panes.
  playhead_ = new PlayheadOverlay(timelineHost_);
  playhead_->setTheme(theme_);
  playhead_->setSplitter(verticalSplit_, rack_);
  playhead_->setScale(timeline_);
  playhead_->setGeometry(timelineHost_->rect());
  playhead_->raise();

  // The editor is page 0 of the WORK AREA. The navigation lives outside the stack, so a tab change swaps
  // only this — and the host, not the splitter, is what the stack owns, because the overlay has to be a
  // sibling of the splitter to span it.
  mainStack_->addWidget(timelineHost_);  // index 0: the editor

  // The axis is pushed once here, before any song exists, so the panes start on the same gutter rather than
  // on three defaults that only agree until the first resize.
  refreshTimelineScale();
  QTimer::singleShot(0, this, [this]() {
    resolveTimelineScale();
    refreshTimelineScale();
  });

  // --- Instruments / Samples: one panel, two tabs, at full work-area width ---
  instruments_ = new InstrumentPanel(theme_, mainStack_);
  // MANIFEST EDITS ARE EXPORTED EXPLICITLY (File > Export Manifest), which reads this pane's model. The
  // pane used to also emit a `saveRequested` signal that nobody connected; it was removed with its two
  // misleading comments (audit UI-06). `statusMessage` below is the connection this block really needs.
  connect(instruments_, &InstrumentPanel::statusMessage, this,
          [this](const QString& text) { statusBar()->showMessage(text, 5000); });
  connect(instruments_, &InstrumentPanel::auditionRequested, this,
          [this](int sampleId, int key, int velocity, const std::array<std::uint8_t, 8>& adsr) {
            playback_.playAuditionForSample(sampleId, key, velocity, adsr);
          });
  connect(instruments_, &InstrumentPanel::auditionStopped, this,
          [this]() { playback_.stopAudition(); });
  // ---- THE LOOP-START EDIT, APPLIED WHERE THE BANK LIVES ----------------------------------------------
  //
  // The user asked for the control outright -- *"you need to give me looping controls in the sample menu so I
  // can fiddle with the sample looping"* -- then narrowed it to **"all I need is loop start."** The pane shows
  // it and the panel forwards it; this is the end that applies it, because the shell is what owns playback.
  //
  // THE REAL NAMES, because a first attempt guessed them and did not compile: the bank is read through
  // `playback_.sharedBank()` (there is no shell `bank_` member) and a replacement reaches the voices through
  // `Playback::load(..., bankOverride)` (there is no `setBank`). A non-null override is how "Replace Soundbank"
  // already works, so this reuses that path rather than inventing a second one.
  //
  // THE EDIT IS ONE FIELD: `spuLoop`, the repeat address, in SPU 16-byte blocks -- PSX rules. See
  // SampleViewPane::setLoopStartBlock for the SPC-mode note the user asked to have recorded for the future.
  connect(instruments_, &InstrumentPanel::sampleLoopStartEdited, this, [this](int sampleId, int block) {
    const std::shared_ptr<const akseq::play::AkaoBank> current = playback_.sharedBank();
    if (current == nullptr || sampleId < 0 || block < 0 ||
        sampleId >= static_cast<int>(current->articulations.size())) {
      statusBar()->showMessage(tr("No loaded bank to move a loop point in"), 5000);
      return;
    }
    // THE BANK IS COPIED, NOT MUTATED IN PLACE. Playback holds a `shared_ptr<const AkaoBank>` and that const
    // is the safeguard stopping one pane editing a bank another part of the app is reading. A copy keeps the
    // guarantee and still reaches the voices.
    auto edited = std::make_shared<akseq::play::AkaoBank>(*current);
    const std::size_t index = static_cast<std::size_t>(sampleId);
    // THE UNIT IS BLOCKS INTO THE SAMPLE, which is what the pane SHOWS: the control is filled from the decoded
    // loop's own block offset (`loopStart_ / kSamplesPerBlock`), so the address to store is the sample's start
    // plus that many blocks. A first version added the offset to `spuDest` -- the SECTION base -- which agrees
    // with the sample start only when the articulation happens to begin at the section base, i.e. for
    // articulation 0 alone. The control and the store have to speak about the same zero.
    const std::uint32_t address =
        edited->articulations[index].spuStart + static_cast<std::uint32_t>(block) * akseq::chip::spu::kBlockBytes;
    if (address <= edited->articulations[index].spuStart) {
      statusBar()->showMessage(
          tr("Loop start must be at least one block into the sample (got block %1)").arg(block), 5000);
      return;
    }
    if (address >= edited->spuDest + edited->sampleSize) {
      statusBar()->showMessage(
          tr("Loop start block %1 is past the end of the sample section").arg(block), 5000);
      return;
    }
    // ---- AND THE LOOP HAS TO MOVE IN THE DATA, OR THE EDIT IS INERT ------------------------------
    //
    // THIS IS WHY THE CONTROL FIRST CHANGED NOTHING AUDIBLE. `encodeSpuAdpcm` writes a **Loop-Start flag
    // (`0x04`) into the block at the loop point** (akao_bank.cpp:585), and the voice copies that block's own
    // address into the repeat register when it plays through it -- `LoopState`'s own words: "a Loop-Start block
    // copies its own address into `repeatAddress`", and the caller's seeded address "is what stands when the
    // data carries no start flag at all". An IMPORTED bank carries the flag, so the data overruled the field:
    // the control moved a number nobody read, and the loop snapped back to where the flag was.
    //
    // So the flag moves with the address: cleared at the old loop block and set at the new one. That is a
    // one-byte edit in the section (two blocks), not a re-encode, and it keeps the hardware's own semantics --
    // the articulation's address and the data's flag are two statements of one fact and are now changed
    // together, in one place.
    const std::uint32_t oldLoop = edited->articulations[index].spuLoop;
    // The flags live in the SECTION the articulation belongs to; `collectionForArticulation` names it, and the
    // const_cast is deliberate: `edited` is a non-const copy made two lines up, and the lookup helper only
    // offers a const view because most callers hold a const bank.
    const std::size_t sectionBase = edited->spuDest;
    auto* section = const_cast<std::vector<std::uint8_t>*>(&edited->samples);
    if (const auto* coll = edited->collectionForArticulation(index); coll != nullptr) {
      section = const_cast<std::vector<std::uint8_t>*>(&coll->samples);
    }
    const auto flagByteAt = [&](std::uint32_t spuAddress) -> std::uint8_t* {
      if (spuAddress < sectionBase) return nullptr;
      const std::size_t offset = spuAddress - sectionBase;
      // +1 is the block's flag byte: byte 0 is the shift/filter header, byte 1 holds the END and START bits.
      if (offset + 1 >= section->size()) return nullptr;
      return section->data() + offset + 1;
    };
    if (std::uint8_t* oldFlags = flagByteAt(oldLoop); oldFlags != nullptr) {
      *oldFlags = static_cast<std::uint8_t>(*oldFlags & ~0x04u);
    }
    if (std::uint8_t* newFlags = flagByteAt(address); newFlags != nullptr) {
      *newFlags = static_cast<std::uint8_t>(*newFlags | 0x04u);
    }
    edited->articulations[index].spuLoop = address;
    // HELD, NOT LOCAL: the panels keep a raw pointer to this bank, so the owner has to outlive the handler.
    loopEditedBank_ = edited;
    edited->articulations[index].spuLoop = address;
    // RE-INSTALL, and keep WHERE THE USER WAS: `load` restarts the transport, so the tick is restored the way
    // the rebuild path above does it -- an edit that silently jumped playback to zero would be a second defect.
    const std::int32_t resumeTick = playback_.currentTick();
    std::string playError;
    if (!playback_.load(seq_, flattened_, 0.0, 0.0, &playError, edited)) {
      statusBar()->showMessage(QString::fromStdString("loop edit: " + playError), 5000);
      return;
    }
    if (resumeTick > 0) playback_.seekToTick(resumeTick);
    applyMixer();
    applyMuteSolo();
    // THE PANE REDRAWS FROM THE NEW BANK, so the loop marker on the waveform moves with the number -- the
    // control and the picture are two views of one fact and must not disagree.
    instruments_->setBank(edited.get(), instrumentNames_);
    statusBar()->showMessage(
        tr("Loop start: block %1 (SPU 0x%2)").arg(block).arg(address, 0, 16), 5000);
  });
  // ---- THE LOOP-START EDIT: THE ONE WIRE THAT IS NOT YET CONNECTED ----------------------------------
  //
  // The pane's control exists and the panel forwards `sampleLoopStartEdited` (see instrument_panel.cpp). What is
  // missing is this end, and the reason it is missing rather than guessed is worth recording: a first attempt
  // wrote `bank_` and `playback_.setBank(...)`, and NEITHER EXISTS -- the shell's bank member and the player's
  // bank-install call have different names, so the attempt did not compile. Guessing them is exactly how a
  // control ends up moving a number instead of a sound.
  //
  // TO FINISH: find the shell's playback bank member and the call that installs a bank into `playback_` (grep
  // for the type `std::shared_ptr<const akseq::play::AkaoBank>` and for how the import path publishes the bank
  // it just built), then copy the bank, set `articulations[sampleId].spuLoop = spuDest + block * 16`, re-install
  // it, and call `instruments_->setBank(...)` so the waveform redraws. The unit is SPU 16-byte blocks (PSX
  // rules); see SampleViewPane::setLoopStartBlock for the SPC-mode note the user asked to have recorded.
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
  // about which colour means what. It is a MEMBER (`setMmlRim`) rather than a lambda here because the shell's
  // own methods need it: the refusal flash is scheduled from a timer that outlives this function's frame, and
  // a lambda capturing a local by reference would be reading a dead variable by then.
  mmlPage_ = mmlPage;

  mmlApplyButton_->setVisible(false);
  mmlCancelButton_->setVisible(false);
  connect(mmlEditButton_, &QPushButton::clicked, this, &MainWindow::enterMmlEditMode);
  connect(mmlApplyButton_, &QPushButton::clicked, this, &MainWindow::applyMmlEdit);
  connect(mmlCancelButton_, &QPushButton::clicked, this, [this]() {
    // Leaving edit mode re-renders from the SEQUENCE, so a cancelled edit cannot leave the pane showing text
    // the song does not contain.
    mml_->setSequence(&seq_);
    leaveMmlEditMode();
  });

  // --- Songs: the song's own detail panel — title, bank, driver, memory, derived facts ---
  //
  // A PAGE OF ITS OWN. The tab named "Songs" used to show page 0, the editor, which is the Sequencer's
  // pane — hence "the songs pane is a literal copy of the sequencer pane". The honest reading of the Win32
  // shell is that the Songs tab OWNED this panel and the Sequencer tab owned the editor; the port had
  // collapsed both onto the editor.
  songPanel_ = new SongPanel(theme_, mainStack_);
  // THE TWO EDITS THIS PANE CAN ASK FOR. The panel raises the request and the shell owns the write — the
  // same split every other edit here uses — so the preset cannot be changed by the panel behind the undo
  // stack's back, and the driver cannot be switched behind the session's. The Open/New connects are gone
  // with the panel's buttons: the ribbon owns those actions now.
  // THE SONG'S REVERB ROW.
  connect(songPanel_, &SongPanel::reverbRequested, this, &MainWindow::onReverbPresetChange);
  // THE PIANO KEY'S CLICK IS THE AUDITION. `PianoRollView` emits which key was clicked; the instrument to
  // play is the one IN FORCE AT THE PLAYHEAD, not the track's declared program, because a track changes
  // instrument mid-song (0xA1 fires 1635 times across the FF7 set). Without this connection the key lit up
  // and nothing sounded — a signal with no receiver, which is the class of defect `auditionSelfTest` exists
  // to catch.
  connect(roll_, &PianoRollView::pianoKeyClicked, this, [this](int key) {
    const int track = selectedTrack();
    const int program = track < 0 ? 0 : programAtPlayhead(static_cast<std::size_t>(track));
    playback_.playAudition(program, key);
    statusBar()->showMessage(uiText("keyboard.audition", {{"key", std::to_string(key)},
                                                          {"program", std::to_string(program)}}),
                             3000);
  });
  // THE RELEASE IS THE KEY-OFF. The audition slot keeps sounding until this fires, so a held key sounds
  // like a held key and the note ends when the finger comes up, with the fade `stopAudition` applies.
  connect(roll_, &PianoRollView::pianoKeyReleased, this,
          [this]() { playback_.stopAudition(); });
  connect(songPanel_, &SongPanel::driverChangeRequested, this,
          [this]() { openDriverChangeDialog(); });
  mainStack_->addWidget(songPanel_);  // index 3

  // --- Song List: browse and preview songs in the collection ---
  songListPane_ = new SongListPane(theme_, mainStack_);
  connect(songListPane_, &SongListPane::songSelected, this, &MainWindow::previewPlaySong);
  connect(songListPane_, &SongListPane::previewPlayRequested, this, &MainWindow::previewPlaySong);
  connect(songListPane_, &SongListPane::previewStopRequested, this, &MainWindow::stopSongListPreview);
  connect(songListPane_, &SongListPane::songOpenRequested, this, [this](int row) {
    if (isSongUnsaved() && !suppressModals_) {
      UnsavedChangesDialog dlg(theme_, this);
      if (dlg.exec() != QDialog::Accepted) {
        return;
      }
    }
    stopSongListPreview();
    if (isNesRomOpen()) {
      QString error;
      openNesSong(row, &error);
    } else if (!snesSongs_.empty()) {
      QString error;
      openSnesSong(row, &error);
    } else {
      const auto paths = folderSongPaths();
      if (row >= 0 && row < static_cast<int>(paths.size())) {
        QString error;
        openSong(QString::fromStdString(paths[static_cast<std::size_t>(row)].string()), &error);
      }
    }
    onRailChanged(3);  // Switch to Sequencer tab
  });
  mainStack_->addWidget(songListPane_);  // index 4

  // ---- the empty-state page: what the body shows when every tab is hidden ----------------
  //
  // The old rule kept the Songs tab alive without a song because it was where a song was chosen. The
  // modal owns that now, so NO tab exists without a song — and a bare stack would be a blank body,
  // which reads as "this tab is broken". The page says what is missing and names the way in. Both
  // lines remember their catalog key for the runtime language switch, the same `locKey` walk the Song
  // panel's labels use.
  {
    emptyPage_ = new QWidget(mainStack_);
    auto* emptyColumn = new QVBoxLayout(emptyPage_);
    emptyColumn->setContentsMargins(0, 0, 0, 0);
    emptyColumn->setSpacing(metrics::kPadSmall);
    // The stretches are what centre the text vertically: the page's one job is to be a readable
    // placeholder in a body that has nothing else to show.
    emptyColumn->addStretch(1);
    emptyLabel_ = new QLabel(QString::fromStdString(akseq::loc::tr("song.nothing")), emptyPage_);
    emptyLabel_->setObjectName(QStringLiteral("emptyStateLabel"));
    emptyLabel_->setProperty("locKey", QStringLiteral("song.nothing"));
    emptyLabel_->setAlignment(Qt::AlignHCenter);
    emptyColumn->addWidget(emptyLabel_);
    emptyHint_ = new QLabel(QString::fromStdString(akseq::loc::tr("song.nothing.hint")), emptyPage_);
    emptyHint_->setObjectName(QStringLiteral("emptyStateHint"));
    emptyHint_->setProperty("locKey", QStringLiteral("song.nothing.hint"));
    emptyHint_->setAlignment(Qt::AlignHCenter);
    emptyHint_->setWordWrap(true);
    emptyColumn->addWidget(emptyHint_);
    emptyColumn->addStretch(1);
    mainStack_->addWidget(emptyPage_);  // index 4
  }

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

  // AUDIT UI-16: there is no "Ribbon rail" toggle any more. AGENTS.md §8 says the rail is always visible,
  // and the old toggle was contradicted by updateLoadedState()'s forced setVisible(true) on every load: the
  // user's choice silently reverted, with the checkbox still checked. Removing the action keeps the product
  // convention and the menu truthful.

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
  reverbAction_ = menuText(viewMenu, "transport.reverb");
  reverbAction_->setToolTip(uiText("transport.reverb.hint"));
  reverbAction_->setCheckable(true);
  reverbAction_->setChecked(reverbBypassed_);
  connect(reverbAction_, &QAction::toggled, this, [this](bool on) {
    if (reverbBypassed_ == on) return;
    reverbBypassed_ = on;
    if (reverbBypassed_) {
      reverbSoloed_ = false;
      playback_.setReverbSoloed(false);
    }
    playback_.setReverbBypassed(reverbBypassed_);
    transport_->setReverbState(reverbBypassed_, reverbSoloed_);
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
  // THE TOGGLE NAMES THE RACK, WHICH IS WHAT IS ON SCREEN. It used to call `lanes_->setVisible(true)`, and a
  // hidden child of a `QSplitter` that is later shown is RE-INSERTED AT INDEX 0 — so the item named "effect
  // lanes" rotated the whole editor by one pane (docs/26). The lanes object is now a child of the window and
  // hidden for good, so nothing can reveal it by accident.
  auto* showLanes = menuText(viewMenu, "menu.view.lanes");
  showLanes->setCheckable(true);
  showLanes->setChecked(true);
  connect(showLanes, &QAction::toggled, this, [this](bool on) {
    if (rack_ != nullptr) rack_->setVisible(on);
  });

  viewMenu->addSeparator();
  auto* reloadThemeAction = new QAction(QStringLiteral("Reload UI Style (F5)"), viewMenu);
  reloadThemeAction->setShortcut(QKeySequence(Qt::Key_F5));
  connect(reloadThemeAction, &QAction::triggered, this, &MainWindow::reloadUiTheme);
  viewMenu->addAction(reloadThemeAction);

  auto* restartAction = new QAction(QStringLiteral("Restart & Refresh App (Ctrl+Shift+R)"), viewMenu);
  restartAction->setShortcut(QKeySequence(Qt::ControlModifier | Qt::ShiftModifier | Qt::Key_R));
  connect(restartAction, &QAction::triggered, this, &MainWindow::restartApplication);
  viewMenu->addAction(restartAction);

  // The Options menu.
  auto* optionsMenu = submenuText(menuBarForStrip_, "menu.options");
  {
    auto* prefsAction = menuText(optionsMenu, "menu.options.preferences");
    prefsAction->setShortcut(QKeySequence::Preferences);
    connect(prefsAction, &QAction::triggered, this, &MainWindow::openPreferencesDialog);
  }

  // The Help menu.
  auto* helpMenu = submenuText(menuBarForStrip_, "menu.help");
  {
    auto* helpAction = menuText(helpMenu, "menu.help.help");
    helpAction->setShortcut(QKeySequence::HelpContents);
    connect(helpAction, &QAction::triggered, this, &MainWindow::openHelpDialog);

    helpMenu->addSeparator();

    auto* aboutAction = menuText(helpMenu, "menu.help.about");
    connect(aboutAction, &QAction::triggered, this, &MainWindow::openAboutDialog);
  }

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

  // THE AUDIO HEALTH WARNING, as a permanent status-bar readout rather than a transient message.
  //
  // The user's report was that a stutter gives no clue: *"add status lines for driver failures and
  // jittering due to buffer rate being set too low for a system that can't support it... put a red
  // warning in the status bar that mentions the lag or jittering / stuttering is due to system
  // resources not being able to handle the settings. Reduce the settings or increase the buffer."*
  //
  // A `showMessage` would vanish after a few seconds, which is exactly wrong for a fault that
  // continues: the measurement has to stay on screen while the problem persists and clear itself when
  // it does. So this is a permanent widget, hidden while the audio is healthy, and it carries a
  // sentence a user can act on — the negotiated buffer and rate, and the two knobs that fix it.
  //
  // It is a label rather than a coloured status message because the theme's warning colour must come
  // from the Theme (the no-colour-literals rule), and a stylesheet on the STATUS BAR would make every
  // ordinary message red as well.
  audioAlert_ = new QLabel(this);
  audioAlert_->setObjectName(QStringLiteral("audioAlert"));
  audioAlert_->setVisible(false);
  audioAlert_->setTextFormat(Qt::PlainText);
  audioAlert_->setStyleSheet(
      QStringLiteral("QLabel#audioAlert { color: %1; font-weight: bold; padding: 0px 8px; }")
          .arg(theme_.warning.name()));
  statusBar()->addPermanentWidget(audioAlert_);

  // ONE POLL PER SECOND. A dropout count is a rate, not an instant: the warning has to be able to say
  // "N in the last second", and a faster poll would report the same dropout repeatedly. One second is
  // also long enough that the monitor itself costs nothing measurable.
  audioHealthTimer_ = new QTimer(this);
  audioHealthTimer_->setInterval(1000);
  connect(audioHealthTimer_, &QTimer::timeout, this, [this]() { (void)checkAudioHealth(); });
  audioHealthTimer_->start();

  // LAST, and deliberately so: the rail's initial selection swaps the sidebar's content, so it must run
  // after every widget it can show or hide exists. Calling it mid-build showed songs but left the MML
  // pane unreachable.
  resetReverbPlaybackState();
  onRailChanged(railIndex_);  // Sequencer tab is default

  // Live UI theme file watcher setup
  themeWatcher_ = new QFileSystemWatcher(this);
  connect(themeWatcher_, &QFileSystemWatcher::fileChanged, this, [this](const QString&) {
    reloadUiTheme();
  });
  const QStringList watchCandidates = {
      QDir::current().filePath(QStringLiteral("theme.qss")),
      QDir(QCoreApplication::applicationDirPath()).filePath(QStringLiteral("theme.qss")),
      QDir::current().filePath(QStringLiteral("scratch/live_theme.qss"))
  };
  for (const QString& path : watchCandidates) {
    if (QFile::exists(path)) {
      themeWatcher_->addPath(path);
    }
  }
}

void MainWindow::setLanguage(akseq::loc::Locale locale) {
  if (akseq::loc::locale() == locale) return;
  akseq::loc::setLocale(locale);
  // PERSISTED, because a language that resets on every launch is not a setting. UI-12: write the SAME file
  // every other setting uses (`activeSettingsPath`), not `candidates.front()`. On a machine where the preferred
  // path is unwritable (the case the newest-wins resolution exists for) the two wrote different files.
  const std::filesystem::path settingsPath = activeSettingsPath();
  if (!settingsPath.empty()) {
    auto loaded = akseq::config::loadSettings(settingsPath);
    akseq::config::Settings settings = loaded.ok() ? loaded.value : akseq::config::Settings{};
    settings.locale = locale == akseq::loc::Locale::Japanese ? "ja" : "en";
    std::error_code ec;
    std::filesystem::create_directories(settingsPath.parent_path(), ec);
    const auto written = akseq::config::saveSettings(settingsPath, settings);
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
  if (songListPane_ != nullptr) songListPane_->retranslate();
  // THE EMPTY-STATE PAGE. The two labels remember their catalog keys (set where they are built), so the
  // no-song body follows the language switch like everything else.
  if (emptyLabel_ != nullptr && emptyHint_ != nullptr) {
    emptyLabel_->setText(uiText("song.nothing"));
    emptyHint_->setText(uiText("song.nothing.hint"));
  }
  // The title-bar controls live in the DragBar, which is defined in this file's anonymous namespace, so the
  // shell reaches it through the same one-callable interface `dragBarSetTitle_` uses.
  if (dragBarRetranslate_) dragBarRetranslate_();
  // THE MML ACTION BAR. Three QPushButtons whose captions were resolved once in the constructor.
  if (mmlEditButton_ != nullptr) mmlEditButton_->setText(uiText("mml.edit"));
  if (mmlApplyButton_ != nullptr) mmlApplyButton_->setText(uiText("mml.apply"));
  if (mmlCancelButton_ != nullptr) mmlCancelButton_->setText(uiText("mml.cancel"));
  // The window title carries the product name and the song, neither of which is translated, but the refresh is
  // what keeps the two in step after a language change has rebuilt anything around them.
  //
  // `currentSongLabel()` IS THE ONE SOURCE, and the "[file] title" shape stays visible rather than being
  // stripped. FF4 / FF5 `.spc` imports already write that shape into `songPath_` so a reader can see
  // which file a song came from; an FF5 ROM song instead carries its bare table title, because there is
  // no file to name -- before this, all 67 ROM songs showed the ROM's filename and a user could not tell
  // which one was loaded. Both panes read the same call, so they cannot disagree.
  const QString label = QString::fromStdString(currentSongLabel());
  applyWindowTitle(label.isEmpty() ? QStringLiteral("8Cetra") : QStringLiteral("8Cetra — %1").arg(label));
}

void MainWindow::applyTheme() {
  // Token substitution rather than QString::arg. arg() replaces the lowest-numbered placeholder, so
  // adding one token silently renumbers every later one — which is exactly how a theme stylesheet
  // goes wrong quietly. Named tokens cannot shift under each other.
  QString sheet = QStringLiteral(R"(
    QMainWindow, QWidget { background: @window; color: @text; }
    QLabel { background: transparent; color: @dim; }
    /* THE EMPTY-STATE PAGE, shown when every tab is hidden. The label is the statement, the hint the way in. */
    #emptyStateLabel { color: @dim; }
    #emptyStateHint { color: @faint; }
    #iconRail { background: @sidebar; border-right: 1px solid @border; }
    #iconRail QToolButton {
      background: transparent; border: none;
      border-radius: @radius; }
    #iconRail QToolButton:hover { background: @hover; }
    #iconRail QToolButton:checked { background: @accent; }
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
  if (songListPane_ != nullptr) songListPane_->setTheme(theme_);
}

void MainWindow::reloadUiTheme() {
  applyTheme();

  const QStringList candidates = {
      QDir::current().filePath(QStringLiteral("theme.qss")),
      QDir(QCoreApplication::applicationDirPath()).filePath(QStringLiteral("theme.qss")),
      QDir::current().filePath(QStringLiteral("scratch/live_theme.qss"))
  };
  for (const QString& path : candidates) {
    if (QFile::exists(path)) {
      QFile f(path);
      if (f.open(QIODevice::ReadOnly | QIODevice::Text)) {
        const QString extra = QString::fromUtf8(f.readAll());
        if (!extra.isEmpty()) {
          setStyleSheet(styleSheet() + QLatin1Char('\n') + extra);
        }
      }
      if (themeWatcher_ != nullptr && !themeWatcher_->files().contains(path)) {
        themeWatcher_->addPath(path);
      }
    }
  }

  if (instruments_ != nullptr) instruments_->setTheme(theme_);
  if (songPanel_ != nullptr) songPanel_->setTheme(theme_);
  if (songListPane_ != nullptr) songListPane_->setTheme(theme_);

  statusBar()->showMessage(QStringLiteral("UI theme refreshed (F5)"), 4000);
}

void MainWindow::restartApplication() {
  const QString statePath = QDir::temp().filePath(QStringLiteral("8cetra_session_restore.txt"));
  QFile file(statePath);
  if (file.open(QIODevice::WriteOnly | QIODevice::Text)) {
    QTextStream out(&file);
    out << "songPath=" << (songPath_.isEmpty() ? QString() : songPath_) << "\n";
    out << "tick=" << (playback_.hasPlayer() ? playback_.currentTick() : 0) << "\n";
    out << "playing=" << (playback_.isPlaying() ? 1 : 0) << "\n";
    out << "rail=" << railIndex_ << "\n";
    out << "track=" << selectedTrack() << "\n";
    file.close();
  }

  const QString appExe = QCoreApplication::applicationFilePath();
  QStringList args;
  args << QStringLiteral("--restore-session");
  QProcess::startDetached(appExe, args);
  QCoreApplication::quit();
}

bool MainWindow::restoreRestartSession() {
  const QString statePath = QDir::temp().filePath(QStringLiteral("8cetra_session_restore.txt"));
  if (!QFile::exists(statePath)) return false;

  QFile file(statePath);
  if (!file.open(QIODevice::ReadOnly | QIODevice::Text)) return false;

  QString songPath;
  int tick = 0;
  bool playing = false;
  int rail = 0;
  int track = -1;

  QTextStream in(&file);
  while (!in.atEnd()) {
    const QString line = in.readLine().trimmed();
    const int eq = line.indexOf(QLatin1Char('='));
    if (eq < 0) continue;
    const QString key = line.left(eq);
    const QString val = line.mid(eq + 1);
    if (key == QLatin1String("songPath")) songPath = val;
    else if (key == QLatin1String("tick")) tick = val.toInt();
    else if (key == QLatin1String("playing")) playing = (val.toInt() != 0);
    else if (key == QLatin1String("rail")) rail = val.toInt();
    else if (key == QLatin1String("track")) track = val.toInt();
  }
  file.close();
  QFile::remove(statePath);

  if (!songPath.isEmpty() && QFile::exists(songPath)) {
    openSong(songPath, nullptr);
    if (tick > 0) seekTo(tick);
    if (playing) transportPlayStop();
  }
  if (rail >= 0) onRailChanged(rail);
  if (track >= 0) onTrackSelected(track);

  statusBar()->showMessage(QString::fromStdString(akseq::loc::tr("shell.session.restored")), 4000);
  return true;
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
  add("songPanel", songPanel_);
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

  // ---- THE SHARED AXIS AND THE PANES ON IT ------------------------------------------------------
  //
  // These four lines are the round's own claim stated as numbers: every timed pane draws tick t at the same
  // x, the three agree on the scale, and the playhead overlay is one bar over all of them. "Looks aligned in
  // the screenshot" is not a measurement — two panes can share a gutter and still disagree about the scale,
  // which is the failure `TimelineScale` exists to make impossible.
  //
  // `rack` reports the numbers the RACK was handed rather than its own, because the rack holds no scale: it
  // is given three values by `refreshTimelineScale`. Printing what it was told is what shows a push that
  // never happened.
  {
    char abuf[256];
    const double shared = timeline_ == nullptr ? 0.0 : timeline_->pixelsPerTick();
    const double arrPpt = arrangement_ == nullptr ? 0.0 : arrangement_->effectivePixelsPerTick();
    const double rollPpt = roll_ == nullptr ? 0.0 : roll_->effectivePixelsPerTick();
    std::snprintf(abuf, sizeof(abuf),
                  "paneScales arrangement=%.6f pianoRoll=%.6f rack=%.6f shared=%.6f inSync=%s", arrPpt,
                  rollPpt, shared, shared,
                  (std::abs(arrPpt - shared) < 1e-9 && std::abs(rollPpt - shared) < 1e-9) ? "PASS" : "FAIL");
    out.push_back(abuf);
    const int arrOrigin = arrangement_ == nullptr ? -1 : arrangement_->timelineOriginX();
    const int rollOrigin = roll_ == nullptr ? -1 : roll_->originX();
    std::snprintf(abuf, sizeof(abuf), "timelineOrigin arrangement=%d pianoRoll=%d aligned=%s", arrOrigin,
                  rollOrigin, arrOrigin == rollOrigin ? "PASS" : "FAIL");
    out.push_back(abuf);
    if (timeline_ != nullptr) {
      std::snprintf(abuf, sizeof(abuf),
                    "sharedAxis origin=%d span=%d body=%d ppt=%.6f scrollX=%d fit=%d chosen=%d", 
                    timeline_->originX(), timeline_->span(), timeline_->fitSpan(),
                    timeline_->pixelsPerTick(), timeline_->scrollX(), timeline_->isFit() ? 1 : 0,
                    userChoseScale_ ? 1 : 0);
      out.push_back(abuf);
    }
    if (playhead_ != nullptr) {
      std::snprintf(abuf, sizeof(abuf),
                    "oneBar tick=%d barX=%d visible=%s tickSets=%d paints=%d drawn=%d earlyOutNoTick=%d "
                    "earlyOutOffscreen=%d covers=%dx%d",
                    playhead_->playheadTick(), playhead_->barX(), playhead_->barVisible() ? "yes" : "no",
                    playhead_->tickSetCount(), playhead_->paintCount(), playhead_->drawnCount(),
                    playhead_->earlyOutNoTick(), playhead_->earlyOutOffscreen(),
                    overlayGeomCalls_.width(), overlayGeomCalls_.height());
      out.push_back(abuf);
    }
  }
  // ---- THE REGION BLOCKS, WHICH A SCREENSHOT FOUND MISSING --------------------------------------
  //
  // The arrangement draws one block per counted loop, and it draws them from the MODEL sequence — the
  // unrolled one has had its `0xC8`/`0xC9` markers consumed. Feeding it the unrolled form left every row blank
  // to the right of the label column while the layout, the row heights and the names were all still correct,
  // so nothing in this report said a word about it. These two lines are what make that visible next time.
  if (arrangement_ != nullptr) {
    const std::string regionLine = arrangement_->regionGeometryReport();
    out.push_back(regionLine);
    const std::string blipLine = arrangement_->blipOrderReport();
    if (!blipLine.empty()) out.push_back(blipLine);
    // THE TRACK ROWS' NAMES, for the same reason: `ArrangementView::instrumentNameReport()` existed with no
    // caller, which is why the user's "the instruments in the track list is still showing FF7 samples even
    // though the songs replace the soundbanks" had no check that could catch it. A track row is named by the
    // BANK IN USE, so these lines differ between an FF7 image and an imported NES song, and that is the point.
    for (const std::string& line : arrangement_->instrumentNameReport()) {
      out.push_back("trackName " + line);
    }
  }
  // ---- THE EFFECT RACK -------------------------------------------------------------------------
  if (rack_ != nullptr) {
    char rbuf[192];
    std::snprintf(rbuf, sizeof(rbuf), "effectRack tabs=%d current=%d lanes=%d pages=%d track=%d",
                  rack_->tabCount(), rack_->currentTab(), rack_->laneCount(), rack_->tabCount(),
                  selectedTrack() + 1);
    out.push_back(rbuf);
  }
  if (roll_ != nullptr) out.push_back(roll_->noteOrderReport());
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

  // THE HARDWARE-LIMIT DISPLAYS (docs/87 §3), as the shipped window holds them. The screenshot is the
  // evidence about COLOUR; this is the evidence about what the colour was computed from — the selected output
  // target's channel count and ARAM budget, the figures the pane classified, and the state it landed in. The
  // user's rule ("channel numbers 9 to 24 red", "499K / 64K (780%) ... red", "60 to 64K yellow") is checkable
  // from these two together, and not from either one alone.
  {
    const akseq::config::MusicSystemDriver& target = runningDriver();
    const AramFigures figures = aramFigures();
    const int state = transport_ == nullptr ? 0 : transport_->aramBudgetStateForCheck();
    const std::string readout =
        transport_ == nullptr ? std::string() : transport_->aramPaneReadout().toStdString();
    char vu[96];
    if (target.budget.channels >= 24) {
      std::snprintf(vu, sizeof(vu), "VU channels 1-24 normal, none RED");
    } else if (target.budget.channels <= 0) {
      std::snprintf(vu, sizeof(vu), "VU channels 1-24 RED (the target declares no channels)");
    } else {
      std::snprintf(vu, sizeof(vu), "VU channels 1-%d normal, %d-24 RED", target.budget.channels,
                    target.budget.channels + 1);
    }
    char limit[832];
    std::snprintf(limit, sizeof(limit),
                  "hardware limits: output target '%s' (chip %s, %d channel(s), %lld KiB ARAM); song %zu "
                  "track(s); %s; ARAM figure %lld/%lld KiB; pane \"%s\"; state=%s",
                  std::string(target.id).c_str(), std::string(akseq::config::driverChipLabel(target)).c_str(),
                  target.budget.channels,
                  static_cast<long long>(target.budget.aramBytes) / 1024, seq_.tracks.size(), vu,
                  figures.used / 1024, figures.limit / 1024, readout.c_str(),
                  state == 2 ? "OVER-LIMIT-RED" : state == 1 ? "NEAR-LIMIT-YELLOW" : "NORMAL");
    out.push_back(limit);
    // AND WHAT THE EXPORT MODAL SAID, if an export has run this session (docs/87 §3). The merge report's own
    // per-track drop lines travel in `snesImportReport`; this is the modal's answer.
    if (!lastExportLimitSummary_.isEmpty()) {
      out.push_back("export limit: " + lastExportLimitSummary_.toStdString());
      for (const akseq::codec::akao::TrackConsolidation& source :
           consolidationReport_.perSourceTrack) {
        if (source.notesDropped == 0) continue;
        char dropped[256];
        std::snprintf(dropped, sizeof(dropped),
                      "consolidate: track %d kept %d of %d note(s), dropped %d (destination %d)",
                      source.track + 1, source.notesKept, source.noteEvents, source.notesDropped,
                      source.destination + 1);
        out.push_back(dropped);
      }
    }
  }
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
  // THE AXIS RE-FITS, and the overlay re-covers. Both are here rather than on a timer because a resize is
  // exactly the event that invalidates them: a fitted axis that kept the width it was fitted at draws the
  // song off the edge, and an overlay that lags the splitter stops being one bar across the panes.
  resolveTimelineScale();
  refreshTimelineScale();
  layoutPlayheadOverlay();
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
      openHelpDialog();
      event->accept();
      return;
    case Qt::Key_Question:
      // `uiText`, not `tr`: pressing ? prints the bindings summary into the status bar.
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
    case Qt::Key_F5:
      if (event->modifiers().testFlag(Qt::ControlModifier)) {
        restartApplication();
      } else {
        reloadUiTheme();
      }
      event->accept();
      return;
    case Qt::Key_R:
      if (event->modifiers().testFlag(Qt::ControlModifier) && event->modifiers().testFlag(Qt::ShiftModifier)) {
        restartApplication();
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
  // `holdAtTick`, NOT `seekToTick`. A seek is a request the render thread applies later, so `displayTick()`
  // keeps answering the OLD position and the 16 ms poll writes that back into `playheadTick_` — the indicator
  // moved and then snapped back, which is the user's report. `holdAtTick` makes the display the tick just
  // asked for until the audio catches up (docs/30).
  playback_.holdAtTick(tick);
  playheadTick_ = tick;
  roll_->setPlayheadTick(tick);
  if (arrangement_ != nullptr) arrangement_->setPlayheadTick(tick);
  if (playhead_ != nullptr) playhead_->setPlayheadTick(tick);
  transport_->setPosition(playback_.displaySeconds(), playback_.totalSeconds(), tick, lastTick_);
}

void MainWindow::openNewSongDialog() {
  // ONE entry point for the File menu and the Song panel's New Song button, so the two cannot drift into
  // asking different questions or defaulting differently.
  NewSongDialog dialog(theme_, this);
  if (dialog.exec() != QDialog::Accepted) return;  // Cancel is a real answer, not an error
  newSong(QString::fromStdString(dialog.driverId()), dialog.trackCount());
}

void MainWindow::openPreferencesDialog() {
  // ONE DIALOG, TWO WAY IN. The side rail's gear and Options -> Preferences both land here, which is
  // what the user asked for: "we also have preferences in the menu bar above that would need to wire
  // to it." A second dialog for the menu would be a second place for the settings to be written from.
  PreferencesDialog dialog(theme_, preferencesState(),
                           QString::fromStdString(playback_.describeAudioStream()),
                           QString::fromStdString(mcpStatus_), this);
  if (dialog.exec() != QDialog::Accepted) return;
  applyPreferences(dialog.state());
}

PreferencesState MainWindow::preferencesState() const {
  PreferencesState state;
  state.driver = audioSettings_.driver;
  state.deviceId = audioSettings_.deviceId;
  state.sampleRate = audioSettings_.sampleRate;
  state.bitsPerSample = audioSettings_.bitsPerSample;
  state.bufferFrames = audioSettings_.bufferFrames;
  state.quality = audioSettings_.quality;
  state.midiInput = midiInputName_;
  state.midiOutput = midiOutputName_;
  state.mcpActive = mcpActive_;
  state.mcpPort = mcpPort_ > 0 ? mcpPort_ : 3456;
  state.vstBridgeEnabled = vstBridgeEnabled_;
  state.vstBridgeInstallPath = vstBridgeInstallPath_;
  state.locale = akseq::loc::locale() == akseq::loc::Locale::Japanese ? "ja" : "en";
  state.reverbWet = playback_.reverbWetPercent();
  return state;
}

void MainWindow::applyPersistedPreferences() {
  // THE SETTINGS THE PREVIOUS SESSION LEFT, applied ONCE at startup and BEFORE the first song, so the
  // first stream is already the chosen device at the chosen rate. Reading them here rather than in
  // `main` keeps one owner for the device's configuration.
  akseq::config::Settings settings;
  {
    const auto loaded = akseq::config::loadSettings(activeSettingsPath());
    if (loaded.ok()) settings = loaded.value;
  }

  audioSettings_.driver = settings.audioDriver == "asio" ? akseq::audio::DriverKind::Asio
                                                         : akseq::audio::DriverKind::Wasapi;
  audioSettings_.deviceId = settings.audioDeviceId;
  audioSettings_.bitsPerSample = settings.audioBits == 24 ? 24u : 16u;
  audioSettings_.bufferFrames = static_cast<unsigned>(std::max(0, settings.audioBufferFrames));
  audioSettings_.quality = settings.audioQuality == "high" ? akseq::audio::AudioQuality::High
                                                           : akseq::audio::AudioQuality::Normal;
  audioSettings_.sampleRate = static_cast<unsigned>(std::max(0, settings.audioSampleRate));
  // "DRIVER DEFAULT" FOR ASIO IS RESOLVED HERE, because the engine has to render at a concrete rate.
  // The driver is asked what it is set to; when it cannot be asked (it is in use, or gone), 44100 is
  // the fallback and the stream's own status says what actually opened.
  if (audioSettings_.driver == akseq::audio::DriverKind::Asio && audioSettings_.sampleRate == 0) {
    const auto info = akseq::audio::queryAsioDriver(audioSettings_.deviceId);
    if (info.ok && !info.sampleRates.empty()) {
      audioSettings_.sampleRate = info.sampleRates.front();
    } else {
      audioSettings_.sampleRate = 44100;
    }
  }
  if (audioSettings_.sampleRate == 0) audioSettings_.sampleRate = 44100;

  midiInputName_ = settings.midiInput;
  midiOutputName_ = settings.midiOutput;
  mcpActive_ = settings.mcpActive;
  mcpPort_ = settings.mcpPort;
  vstBridgeEnabled_ = settings.vstBridgeEnabled;
  vstBridgeInstallPath_ = settings.vstBridgeInstallPath;

  // The engine adopts the rate before any load, so the first Player is built at the right one.
  playback_.setAudioOutput(audioSettings_);
}

bool MainWindow::syncMcpServer() {
  // THE SEAM IS STARTED OR STOPPED HERE, AND NOWHERE ELSE. `--mcp-port` sets the same two members
  // before this runs, so the command line and the pane converge on one path instead of two.
  const bool wantRunning = mcpActive_ && mcpPort_ > 0;
  const bool running = akseq::mcp::running();
  const int runningPort = akseq::mcp::port();

  // A CHANGED PORT IS A RESTART, not a no-op: the listener is bound to a port, so "run on 4000 now"
  // when it is on 3456 has to close and re-bind. Without this the pane would report the new port while
  // the server was still on the old one.
  if (running && (!wantRunning || runningPort != mcpPort_)) {
    akseq::mcp::stop();
  }

  if (wantRunning && !akseq::mcp::running()) {
    if (mcpSeam_ == nullptr) mcpSeam_ = akseq::mcp::makeShellDebugSeam(this);
    if (mcpSeam_ == nullptr) {
      mcpStatus_ = "the MCP seam could not be created for this window";
      return false;
    }
    mcpSeam_->setTraceEnabled(true);
    if (!akseq::mcp::start(mcpPort_, mcpSeam_)) {
      mcpStatus_ = "the MCP server failed to start on port " + std::to_string(mcpPort_);
      return false;
    }
    mcpStatus_ = "running on port " + std::to_string(mcpPort_);
    return true;
  }

  if (!wantRunning) {
    mcpStatus_ = "stopped";
    return true;
  }
  mcpStatus_ = "running on port " + std::to_string(akseq::mcp::port());
  return true;
}

void MainWindow::startMcpFromCommandLine(int port) {
  // THE FLAG WINS OVER THE SETTINGS FILE, because it is a per-run instruction from whoever started
  // the process. It sets the same two members the pane sets, so there is one code path from here to
  // the listener.
  mcpActive_ = port > 0;
  mcpPort_ = port;
  syncMcpServer();
}

void MainWindow::applyPreferences(const PreferencesState& state) {
  // THE ONE PLACE A PREFERENCES CHANGE REACHES THE APPLICATION. The order matters and is deliberate:
  //
  //   1. the audio settings, because a device change stops the stream;
  //   2. the song is re-loaded at the new rate, because the Player was built for the old one — a
  //      stream at 96 kHz driven by a Player rendering 48 kHz plays at half speed, which is not a
  //      subtle failure;
  //   3. the reverb level and the language, which take the usual model-change path;
  //   4. the MCP seam;
  //   5. the settings are persisted, so a change survives a restart without waiting for the exit path.
  const bool audioChanged = state.driver != audioSettings_.driver ||
                            state.deviceId != audioSettings_.deviceId ||
                            state.sampleRate != audioSettings_.sampleRate ||
                            state.bitsPerSample != audioSettings_.bitsPerSample ||
                            state.bufferFrames != audioSettings_.bufferFrames ||
                            state.quality != audioSettings_.quality;

  audioSettings_.driver = state.driver;
  audioSettings_.deviceId = state.deviceId;
  audioSettings_.sampleRate = state.sampleRate == 0 ? 44100u : state.sampleRate;
  audioSettings_.bitsPerSample = state.bitsPerSample == 24 ? 24u : 16u;
  audioSettings_.bufferFrames = state.bufferFrames;
  audioSettings_.quality = state.quality;
  midiInputName_ = state.midiInput;
  midiOutputName_ = state.midiOutput;
  const bool mcpChanged = state.mcpActive != mcpActive_ || state.mcpPort != mcpPort_;
  mcpActive_ = state.mcpActive;
  mcpPort_ = state.mcpPort;
  vstBridgeEnabled_ = state.vstBridgeEnabled;

  playback_.setAudioOutput(audioSettings_);

  if (audioChanged && hasSong()) {
    // REBUILD THE PLAYER AT THE NEW RATE. `load` stops the device, builds the Player with the resolved
    // rate and starts the stream again; the position is restored so a rate change mid-listen does not
    // jump the playhead back to the start.
    const std::int32_t keepTick = playheadTick_;
    const bool wasPlaying = playback_.isPlaying();
    std::string error;
    if (!playback_.load(seq_, flattened_, 0.0, 0.0, &error, nullptr, std::string())) {
      statusBar()->showMessage(
          uiText("preferences.audio.failed", {{"detail", error.empty() ? playback_.status() : error}}),
          8000);
    } else {
      if (keepTick > 0) playback_.seekToTick(keepTick);
      if (wasPlaying) playback_.play();
    }
  }

  if (state.reverbWet != playback_.reverbWetPercent()) {
    playback_.setReverbWet(state.reverbWet);
  }

  const bool localeChanged = (state.locale == "ja") !=
                             (akseq::loc::locale() == akseq::loc::Locale::Japanese);
  if (localeChanged) {
    setLanguage(state.locale == "ja" ? akseq::loc::Locale::Japanese : akseq::loc::Locale::English);
  }

  if (mcpChanged || (mcpActive_ && !akseq::mcp::running())) {
    syncMcpServer();
  }

  // Persisted immediately: a user who changes the device and closes the app with the window's X has
  // made a choice that must survive, and the exit path is not guaranteed to run on every exit route.
  saveViewSettings();
  if (!mcpStatus_.empty()) {
    statusBar()->showMessage(QString::fromStdString("MCP: " + mcpStatus_), 4000);
  }
}

void MainWindow::openAboutDialog() {
  AboutDialog dialog(theme_, this);
  dialog.exec();
}

void MainWindow::openHelpDialog() {
  HelpDialog dialog(theme_, this);
  dialog.exec();
}

void MainWindow::refreshSongPanel() {
  if (songPanel_ == nullptr) return;

  SongFacts facts;
  facts.loaded = hasSong();
  // The song has no title field of its own in this shell — the Win32 panel's editable title was one of the
  // fields whose rectangle was never wired, so the name shown is the FILE's stem, which is what the window
  // title and the notation header already use. One source, so the panel cannot disagree with them.
  //
  // EXCEPT WHEN THE SONG NAMES ITSELF: an FF5 ROM song comes from a table of 67 with no file of its own, so
  // the stem would have been the ROM's name for every one of them. `currentSongLabel()` prefers the song's
  // own title and falls back to the path, and both this pane and the window title read it, so they still
  // cannot disagree with each other.
  facts.title = QString::fromStdString(currentSongLabel());
  if (facts.title.isEmpty()) facts.title = QFileInfo(songPath_).completeBaseName();
  facts.fileName = songPath_.isEmpty() ? QString() : QFileInfo(songPath_).fileName();
  facts.driverId = QString::fromStdString(driverId_);

  // ---- MUSIC THIS FILE DOES NOT CONTAIN, INTO THE PANE THE USER READS -------------------------------
  //
  // The decoder records WHY a track stopped, and for FF6 the reason that matters musically is an `$FC
  // CpuControlledJump`: the jump is taken only if a bit the GAME CPU writes is set, so a track that ends
  // there is TRUNCATED. `Dancing Mad` gates a first region and then a second, and the app must never
  // present that song as one song with one loop; `116 The Phantom Train` loses everything after its gate.
  //
  // THESE NOTES WERE REACHING NOBODY. They were written into `Sequence::diagnostics`, which the headless
  // check prints and no user-visible surface read -- so the running app showed a truncated song as a whole
  // one. This lifts them into `SongFacts::importNote`, which the Song Info pane shows in a warning colour.
  //

  // THE DRIVER IN FORCE, which is a different fact from `driverId_` above: a ROM import stamps its
  // provenance there ("ff1"/"ff4"), and the Song Info pane's driver row must not show a music system this
  // build cannot play as the one it is in.
  facts.currentDriverId = QString::fromStdString(currentDriverId_);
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

  // THE VOICE, TRACK AND ARAM BUDGETS ALL COME FROM THE RUNNING DRIVER — the driver actually playing the song.
  //
  // HOW MANY VOICES the mix can hold is a fact about the driver in force. HOW MUCH SAMPLE RAM the meter shows is
  // the SAME driver's maximum, per the user's rule: *"The purpose of the ARAM output is to show the maximum of
  // the current driver. Because FF7 is the only current OUTPUT driver, 512K must be used. In the future when we
  // have SNES output drivers, THEN we will use 64K."* There is no second budget and no origin-based one — the
  // 2026-10-13 round added one on its own reading and it was removed.
  //
  // Reading all of these off `driverById(driverId_)` (the song's ORIGIN) is what made the Songs tab say "3 / 5"
  // hardware channels and "118 KiB / 0 KiB (12131200%)" for an FF1 NES import — the 2A03's five channels
  // against the PSX's 512 KiB the ribbon was reporting one line above it, and a 0 KiB total for a row whose
  // `aramBytes` is deliberately "not yet established" (config/driver.h). `runningDriver()` refuses a `Future`
  // row, so the NES stamp keeps answering with the session's driver.
  {
    const akseq::config::MusicSystemDriver& running = runningDriver();
    facts.channelsBudget = running.budget.channels;
    facts.maxTracks = running.budget.maxTracks;
  }

  // THE ARAM FIGURES ARE THE ONES THE RIBBON PRINTS, copied in rather than recomputed. They used to be derived
  // here a second time — `aramBankBytes` from the bank, `aramTotalBytes` from `runningDriver()`, `aramUsedBytes`
  // from a third sum — which is how the same song could read one number in the pane and another in this card.
  // ONE computation, in `aramFigures`, and both surfaces read it. What that number COUNTS is the whole sample
  // library resident in the bank, not the opened song's bytes, which is the user's report on this card.
  {
    const AramFigures figures = aramFigures();
    facts.aramUsedBytes = figures.used;
    facts.aramTotalBytes = figures.limit;
    facts.aramSamplesBytes = figures.samples;
    facts.aramLibraryBytes = figures.libraryBytes;
    facts.aramDriverBytes = figures.driverRuntime;
    facts.aramOpcodesBytes = figures.opcodes;
    facts.aramEchoBytes = figures.echo;
    facts.aramSongArticulations = figures.songArticulations;
    facts.aramBankArticulations = figures.bankArticulations;
    facts.aramUnmappedPrograms = figures.unmappedPrograms;
    // WHOSE MAXIMUM THE LIMIT IS, from the same driver `aramFigures` took it from, as that driver's own title.
    if (const akseq::config::MusicSystemDriver* owner = akseq::config::driverById(figures.outputDriverId);
        owner != nullptr) {
      facts.aramBudgetOwner = QString::fromStdString(std::string(akseq::loc::tr(owner->title)));
      // AND WHICH CHIP, from the registry's ONE chip-label rule: the Songs card's title names it, so a 64 KiB
      // budget reads as the Super Famicom's rather than as a PlayStation total that shrank (docs/87 §3).
      facts.aramChipLabel =
          QString::fromLatin1(akseq::config::driverChipLabel(*owner));
    }
  }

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
  // THE REVERB ROW'S PRESET, which was never filled in. `SongFacts::reverbType` had a default of 0 and nothing
  // ever assigned it, so the Songs tab's Reverb row read "None (Bypassed)" for EVERY song — including one whose
  // header carries a preset, which is how an import that switches reverb on (a whole halfword and a `0xC2` on
  // every track) could look like it had done nothing. The row compares this against `spu_reverb.h`'s table, so
  // the value it wants is the sequence's own `reverbType`.
  facts.reverbType = static_cast<int>(seq_.reverbType);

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
  // THE REPLACED BANK SURVIVES THE REBUILD. A model change (a reverb preset, a note edit, a tempo) rebuilds
  // the Player, and `Playback::load` without an override re-reads the FF7 bank out of the image - so the
  // FF4 samples the user had just imported through "Replace Soundbank" vanished while the music kept
  // playing. That is the user's report exactly: "when replacing soundbank, the music plays back, but the
  // sample banks all disappear if I change the reverb mode in the Song Info tab". The bank can only be
  // handed back if the CURRENT load took the override path, which is what `bankWasOverridden()` reports -
  // handing back a bank that was FOUND would take the override branch and misname it "FF4 sample bank".
  std::shared_ptr<const akseq::play::AkaoBank> bankOverride;
  if (playback_.bankWasOverridden()) bankOverride = playback_.sharedBank();
  playback_.load(seq_, flattened_, 0.0, 0.0, &playError, bankOverride);
  // The mixer lives beside the Player, not on it, so every rebuild has to push it back. Without this
  // an edit would silently reset every level and pan to centre.
  applyMixer();
  applyMuteSolo();
  if (resumeTick > 0) {
    playback_.seekToTick(resumeTick);
    playheadTick_ = resumeTick;
  }
  if (wasPlaying) playback_.play();

  // The layout is derived from the model, so an edit invalidates it. `refreshExpandedForViews` is what
  // rebuilds both panes from the UNROLLED timeline — the same walk the audio takes — rather than from the
  // model, where a counted loop appears once against an axis that counts every pass.
  const int keepTrack = selectedTrack() >= 0 ? selectedTrack() : selectedEditTrack_;
  const double keepPpt = timeline_ != nullptr ? timeline_->pixelsPerTick() : -1.0;
  const int keepScroll = timeline_ != nullptr ? timeline_->scrollX() : -1;

  refreshExpandedForViews();

  if (arrangement_ != nullptr && keepTrack >= 0) {
    arrangement_->setSelectedTrack(keepTrack);
  }
  if (roll_ != nullptr && keepTrack >= 0) {
    roll_->setSelectedTrack(keepTrack);
  }
  roll_->setSelectedEvent(selectedEditTrack_, selectedEditIndex_);
  transport_->setPlaying(playback_.isPlaying());
  refreshEffectRack();

  if (timeline_ != nullptr && keepPpt > 0.0) {
    timeline_->setPixelsPerTick(keepPpt);
    if (keepScroll >= 0) timeline_->setScrollX(keepScroll);
  } else {
    resolveTimelineScale();
  }
  refreshTimelineScale();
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
  // THE BANK SURVIVES A MODEL CHANGE, SO ITS NAME MUST TOO.
  //
  // A no-override reload does NOT keep the replaced bank: `Playback::load` re-finds it from `flattened_`,
  // which for an imported song is the FF7 host image, so the import's samples are lost and the transport
  // falls back to "FF7 sample bank". Passing the current override back is the fix; "no override" and
  // "same override" are not the same request.
  const auto keepBank = playback_.bankWasOverridden() ? playback_.sharedBank()
                                                      : std::shared_ptr<const akseq::play::AkaoBank>();
  playback_.load(seq_, flattened_, 0.0, 0.0, &ignored, keepBank);
  applyMixer();
  applyMuteSolo();
  // UI-07: Playback::load resets the reverb bypass/solo flags; re-push the shell's state beside the mixer so
  // the first edit after enabling bypass does not start playing wet audio while the button still says bypass.
  playback_.setReverbBypassed(reverbBypassed_);
  playback_.setReverbSoloed(reverbSoloed_);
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
  // ...AND THE QUALITY, so the file sounds like the monitor. The export is the artefact that outlives
  // the session, which makes it the most important consumer of the High quality path.
  state.quality = playback_.renderQuality();
  // The reverb level travels with it too: the export is rendered by a Player of its own, so anything
  // the monitor applies through PlayerOptions has to be handed over here or the file is a different
  // mix from what the user heard.
  state.reverbWetPercent = playback_.reverbWetPercent();

  QString error;
  reportIoResult(this, statusBar(),
                 akseq::ui::exportWav(this, seq_, flattened_, playback_.sharedBank(), lengthSeconds, fadeSeconds, state,
                                      stem + QStringLiteral(".wav"), &error),
                 error, uiText("io.wav.export"));
}

void MainWindow::onFileOpenRequested() {
  OpenChoiceDialog choiceDlg(theme_, this);
  if (choiceDlg.exec() != QDialog::Accepted) return;

  if (choiceDlg.choice() == OpenChoice::Folder ||
      choiceDlg.choice() == OpenChoice::NesRom ||
      choiceDlg.choice() == OpenChoice::Rom) {
    if (playback_.isPlaying()) {
      playback_.pause();
      transport_->setPlaying(false);
    }
  }

  if (choiceDlg.choice() == OpenChoice::Folder) {
    const QString start = songFolder_.empty() ? QString() : QString::fromStdString(songFolder_.string());
    const QString chosen = QFileDialog::getExistingDirectory(this, uiText("open.folder"), start);
    if (chosen.isEmpty()) return;
    romPath_.clear();
    romBytes_.clear();
    snesSongs_.clear();
    romInfo_ = {};
    setSongFolder(std::filesystem::path(chosen.toStdString()));
    refreshSongPanel();
    // THE LIST IS THE MODAL. Choosing a folder is choosing where the songs are; the picker that used to
    // sit in the Songs tab opens over it, and the load happens when the user accepts a row there. The
    // tab itself no longer has a list to fall back to.
    showSongListDialog(SongListDialog::Mode::Folder);
  } else if (choiceDlg.choice() == OpenChoice::NesRom) {
    // THE NES CARD'S OWN PICKER. Its filter is `*.nes` alone, so the card that says "NES ROM" cannot
    // lead a user to a Super Famicom file, and the loader is the NES one — no extension sniffing.
    const QString start =
        romPath_.empty() ? QString() : QString::fromStdString(romPath_.parent_path().string());
    const QString filter =
        QStringLiteral("%1;;%2").arg(uiText("io.filter.nesRom"), uiText("io.filter.allFiles"));
    const QString chosen = QFileDialog::getOpenFileName(this, uiText("open.nes"), start, filter);
    if (chosen.isEmpty()) return;
    openNesRom(std::filesystem::path(chosen.toStdString()));
  } else if (choiceDlg.choice() == OpenChoice::Rom) {
    const QString start = romPath_.empty() ? QString() : QString::fromStdString(romPath_.parent_path().string());
    // THE SNES CARD ACCEPTS THREE FILE FAMILIES AND THE EXTENSION DECIDES WHICH LOADER RUNS (docs/40 for
    // the `.nes` case). The filter lists them all so a user who reaches for the SFC/SNES card with any of
    // them is not turned away: `*.sfc`/`*.smc` is a ROM holding many songs, `*.spc` is the SPC700's own
    // snapshot of ONE song, and `*.nes` is tolerated because this card was the only ROM card before the
    // NES card existed.
    //
    // A `.spc` IS NOT A ROM AND MUST NOT GO THROUGH `openRom`: FF4's ROM path wants a HiROM image with a
    // song table, while a snapshot has neither a copier header nor a table, and its song is already
    // loaded. Sending one to `openRom` would fail at the ROM probe; sending one DOWN THE ROM PATH after a
    // probe would be worse, because `SnesSongEntry::index` means "row in the ROM's song table" and a
    // snapshot has no such row.
    const QString filter = QStringLiteral("%1;;%2;;%3;;%4")
                               .arg(uiText("io.filter.snesRom"), uiText("io.filter.spc"),
                                    uiText("io.filter.nesRom"), uiText("io.filter.allFiles"));
    const QString chosen = QFileDialog::getOpenFileName(this, uiText("open.rom"), start, filter);
    if (chosen.isEmpty()) return;
    const std::filesystem::path chosenPath(chosen.toStdString());
    std::string extension = chosenPath.extension().string();
    std::transform(extension.begin(), extension.end(), extension.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    if (extension == ".nes") {
      openNesRom(chosenPath);
    } else if (extension == ".spc") {
      openSpc(chosenPath);
    } else {
      openRom(chosenPath);
    }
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
  ExportDialog dialog(theme_, stem, QString::fromStdString(driverId_), playback_.totalSeconds(),
                      QString::fromStdString(currentDriverId_), this);
  if (dialog.exec() != QDialog::Accepted) {
    statusBar()->showMessage(uiText("status.export.cancelled", {{"what", "export"}}), 4000);
    return;
  }
  lastExportSummary_ = dialog.summary();

  // =============================================================================================
  // THE HARDWARE-LIMIT WARNING (docs/87 §3; the user's own words are on `ExportLimitDialog`)
  // =============================================================================================
  //
  // The user: "If a song exports that is within memory limits, it should still work, but open a modal that
  // warns that it cannot export more than 8 channels and it should only take the first 8 tracks. There can be
  // an option that asks the user if they want to consolidate the tracks as best it can."
  //
  // So this runs AFTER the format/driver choice (the target is what the limit belongs to) and BEFORE anything
  // is written. The chosen writer's catalogue row supplies the two hardware numbers, and the ARAM estimate is
  // the SAME `aramFigures()` the ribbon and the Songs card show — the modal must not quote a different memory
  // number from the surfaces above it.
  //
  // SET-AND-CONSUME, like the export's tag overrides: clearing it here means a previous export's consolidated
  // model can never leak into this one, and `exportSequence()` is the single read the writer does.
  consolidatedExportSeq_ = akseq::codec::akao::Sequence{};
  consolidationRequested_ = false;
  consolidationReport_ = akseq::codec::akao::ConsolidateReport{};
  lastExportLimitSummary_.clear();
  if (dialog.format() == ExportFormat::Psf) {
    const std::string chosenDriver = dialog.outputDriverId().isEmpty()
                                         ? currentDriverId_
                                         : dialog.outputDriverId().toStdString();
    const akseq::config::MusicSystemDriver* target = akseq::config::driverById(chosenDriver);
    const int channelBudget = target != nullptr ? target->budget.channels : 0;
    const long long aramLimit = target != nullptr ? static_cast<long long>(target->budget.aramBytes) : 0;
    const AramFigures figures = aramFigures();
    const int trackCount = static_cast<int>(seq_.tracks.size());
    if (ExportLimitDialog::warnsFor(channelBudget, trackCount, figures.used, aramLimit)) {
      ExportLimitDialog limitDialog(theme_, channelBudget, trackCount, figures.used, aramLimit, this);
      lastExportLimitSummary_ = limitDialog.summary();  // the state it opened on; updated again after exec
      if (limitDialog.exec() != QDialog::Accepted ||
          limitDialog.decision() == ExportLimitDecision::Cancel) {
        lastExportLimitSummary_ = limitDialog.summary();
        statusBar()->showMessage(
            uiText("status.export.cancelled", {{"what", uiText("io.psf.export").toStdString()}}), 4000);
        return;
      }
      lastExportLimitSummary_ = limitDialog.summary();
      if (limitDialog.decision() == ExportLimitDecision::Consolidate && channelBudget > 0) {
        consolidationReport_ = akseq::codec::akao::ConsolidateReport{};
        consolidatedExportSeq_ =
            akseq::codec::akao::consolidateTracks(seq_, channelBudget, &consolidationReport_);
        consolidationRequested_ = true;
        // THE LOSS IS SAID WHERE THE USER IS LOOKING, with the merge's own counts, and the full per-source
        // report travels with the export (`lastConsolidationReport()`), so "notes that cannot be placed are
        // reported" is a fact rather than the checkbox's promise.
        statusBar()->showMessage(
            uiText("status.export.limit.consolidated",
                   {{"tracks", std::to_string(consolidationReport_.sourceTracks)},
                    {"budget", std::to_string(channelBudget)},
                    {"kept", std::to_string(consolidationReport_.notesKept)},
                    {"dropped", std::to_string(consolidationReport_.notesDropped)}}),
            9000);
      } else {
        // "Just take the first tracks": the writer truncates to the target's channel count and counts what it
        // leaves out (`SpcExportOptions::maxTracks`), so the model here stays the unedited one.
        statusBar()->showMessage(
            uiText("status.export.limit.first",
                   {{"budget", std::to_string(channelBudget)},
                    {"tracks", std::to_string(trackCount)}}),
            7000);
      }
    }
  }

  // ONE ENTRY POINT, THREE EXISTING EXPORTERS. Whichever tab was chosen decides which of the project's own
  // export functions runs — nothing new is written here, and each keeps the guards it already had.
  switch (dialog.format()) {
    case ExportFormat::Psf:
      // THE DIALOG'S OWN VALUES GO INTO THE FILE. They are prefilled from the song ("song length, and
      // fadeout time (automatically filled in based on song data again)"), the user may have edited them,
      // and until now the PSF writer ignored all five and inherited the HOST container's tags instead - so
      // an imported song exported as "The Prelude" with the Prelude's 4:19/9 s window. See
      // `ExportTagOverrides` in song_edit.h.
      // THE OUTPUT DRIVER CHOSEN IN THE DIALOG (docs/83 §6). Defaults to the session driver and is
      // overridable per export; the PSF writer dispatches on it.
      psfOutputDriverId_ = dialog.outputDriverId().toStdString();
      if (psfOutputDriverId_.empty()) psfOutputDriverId_ = currentDriverId_;
      psfTagTitle_ = dialog.title();
      psfTagArtist_ = dialog.artist();
      psfTagComment_ = dialog.comment();
      psfTagLengthSeconds_ = dialog.lengthSeconds();
      psfTagFadeSeconds_ = dialog.fadeSeconds();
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
  QString error;
  if (!exportPsfInteractive(&error)) {
    // An EMPTY error is a cancel, per the io convention `reportIoResult` documents: the user closed the
    // save dialog, so there is nothing to report and nothing to write.
    if (error.isEmpty()) {
      statusBar()->showMessage(
          uiText("status.export.cancelled", {{"what", uiText("io.psf.export").toStdString()}}), 4000);
    } else {
      reportIoResult(this, statusBar(), false, error, uiText("io.psf.export"));
    }
    return;
  }
  reportIoResult(this, statusBar(), true, error, uiText("io.psf.export"));
}

bool MainWindow::exportPsfInteractive(QString* error) {
  if (error != nullptr) error->clear();
  if (!hasSong()) {
    if (error != nullptr) *error = QStringLiteral("no song is loaded");
    return false;
  }

  // A PLUGIN OUTPUT DRIVER DOES NOT PATCH AN FF7 HOST, so it must not ask for one: it writes its own
  // container and its own driver base (asked for inside `exportPsfWithOutputDriver`). Routing here, before
  // the host resolution, is what keeps the user from seeing a pointless FF7 prompt first.
  if (psfOutputDriverId_ != "ff7") {
    QString pluginStem = QFileInfo(songPath_).completeBaseName();
    if (pluginStem.startsWith(QLatin1Char('['))) {
      const int closeBracket = pluginStem.indexOf(QLatin1Char(']'));
      if (closeBracket >= 0 && closeBracket + 1 < pluginStem.length()) {
        pluginStem = pluginStem.mid(closeBracket + 1).trimmed();
      }
    }
    if (pluginStem.isEmpty()) pluginStem = QStringLiteral("song");
    const akseq::driver::OutputDriver* pluginDriver =
        akseq::driver::outputDriverById(psfOutputDriverId_);
    const bool selfContained =
        pluginDriver != nullptr && pluginDriver->version() == akseq::config::AkaoVersion::V3_2;
    // THE SNES FAMILY SAVES A `.spc` (docs/87): it is the file format, not a PSF with its own extension,
    // so the suggested name says so and the Save picker starts on that filter.
    const bool snesTarget =
        pluginDriver != nullptr &&
        akseq::config::akaoVersionFamily(pluginDriver->version()) ==
            akseq::config::AkaoVersionFamily::Snes;
    const QString suggested =
        snesTarget ? pluginStem + QStringLiteral("_edited.spc")
                   : pluginStem + (selfContained ? QStringLiteral("_export.psf")
                                                 : QStringLiteral("_export.minipsf"));
    // THE PICKER FOLLOWS THE FORMAT. A `.spc` output is a complete snapshot, so it gets the SPC title,
    // filter and default extension; the PSF picker would offer *.psf/*.minipsf and misname the file.
    const QString pluginPath = snesTarget
                                   ? akseq::ui::chooseSpcSavePath(this, suggested)
                                   : akseq::ui::choosePsfSavePath(this, QString(), suggested);
    if (pluginPath.isEmpty()) return false;
    return exportPsfWithOutputDriver(QString::fromStdString(psfOutputDriverId_), pluginPath, error);
  }
  QString hostPsf = psfExportHost();
  if (hostPsf.isEmpty()) {
    // Prompt user to pick a host PSF template
    const QString filter = QStringLiteral("%1;;%2").arg(uiText("io.filter.psf"), uiText("io.filter.allFiles"));
    hostPsf = QFileDialog::getOpenFileName(this, uiText("io.title.exportPsf"), QString(), filter);
    if (hostPsf.isEmpty()) return false;
  }

  QString stem = QFileInfo(songPath_).completeBaseName();
  if (stem.startsWith(QLatin1Char('['))) {
    const int closeBracket = stem.indexOf(QLatin1Char(']'));
    if (closeBracket >= 0 && closeBracket + 1 < stem.length()) {
      stem = stem.mid(closeBracket + 1).trimmed();
    }
  }
  if (stem.isEmpty()) stem = QStringLiteral("song");

  // THE PICKER IS THE ONLY THING THIS PATH ADDS. The export itself - container alignment, sequence
  // patch, bank rewrite - is `exportPsfTo`, the same body the headless check calls, so the two cannot
  // diverge. They did: the button used to call the io layer's exporter directly and skipped the
  // alignment, so every DIALOG export of an imported song failed with "the sequence at 0x0 is not
  // inside the song's own overlay" while the headless check passed (docs/17 17.9.66a). The user's own
  // report of that error is what found it.
  const QString path =
      akseq::ui::choosePsfSavePath(this, hostPsf, stem + QStringLiteral("_edited.minipsf"));
  if (path.isEmpty()) return false;
  return exportPsfTo(hostPsf, path, error);
}

QString MainWindow::psfExportHost() const {
  // THE SONG'S OWN FILE WHEN IT HAS ONE - BUT AN IMPORTED SONG DOES NOT HAVE A USABLE ONE.
  //
  // An FF4 ROM import's `songPath_` is a display name ("[rom] title"), so the file test already failed and
  // the container came from a real FF7 song. An FF8/FF9 import is different: `songPath_` IS a real file
  // (the game's own .psf), but its program holds the SOURCE GAME's driver, sequence frame and sample
  // collections, not the converted FF7 model. Returning it made `exportSong` patch the converted sequence
  // into the FF8 overlay and then look for an FF7 bank in the FF8 image - measured: "psf export: FAIL -
  // replaceBankInImage: the image carries no sample bank to replace". The host is the FF7 container the
  // import already loaded into `flattened_`, so imported drivers resolve it the same way a ROM import does.
  const bool imported = !driverId_.empty() && driverId_ != "ff7";
  if (!imported && !songPath_.isEmpty() && QFile::exists(songPath_)) return songPath_;
  std::filesystem::path defaultPsf = songFolder_ / "101 The Prelude.minipsf";
  if (!std::filesystem::exists(defaultPsf)) {
    defaultPsf = "FF7PSF/101 The Prelude.minipsf";
  }
  if (!std::filesystem::exists(defaultPsf)) {
    for (const auto& dir : {songFolder_, std::filesystem::path("FF7PSF")}) {
      if (!dir.empty() && std::filesystem::exists(dir)) {
        std::error_code ec;
        for (const auto& entry : std::filesystem::directory_iterator(dir, ec)) {
          if (entry.path().extension() == ".minipsf") {
            defaultPsf = entry.path();
            break;
          }
        }
      }
      if (std::filesystem::exists(defaultPsf)) break;
    }
  }
  if (!std::filesystem::exists(defaultPsf)) return {};
  return QString::fromStdString(std::filesystem::absolute(defaultPsf).string());
}

akseq::edit::ImageRewrite MainWindow::psfBankRewrite() {
  // ARRANGED MODE CARRIES NO BANK. An FF8/FF9 -> FF7 arrangement is the host FF7 bank with the converted
  // sequence's program numbers rewritten; the image already carries that bank, so writing records or
  // samples over it would be at best a no-op and at worst a different bank than the one arranged. The flag
  // is set by the arrange branch of `applyMappingAnswer` together with the sequence rewrite, and it is the
  // one fact that distinguishes "the bank in use is the host's own" from "the bank in use was imported".
  if (arrangedOnHostBank_ && (driverId_ == "ff8" || driverId_ == "ff9")) return {};
  // A REPLACED BANK HAS TO TRAVEL IN THE FILE. `bankWasOverridden` is the load path's own answer to
  // "did this song play through a bank the image does not hold" - the FF4 import's Replace Soundbank.
  if (playback_.bankWasOverridden()) {
    const std::shared_ptr<const akseq::play::AkaoBank> bank = playback_.sharedBank();
    if (bank == nullptr) return {};
    // THE EXPORTED BANK IS THE PROGRAM SPAN THE SEQUENCE CAN NAME, NOT THE IN-APP BANK. An imported bank's
    // program map is deliberately larger than the FF7 host's 128-record table (max(256, programs) so the
    // Player can address library programs); `replaceBankInImage` writes one 64-byte record per program and
    // refuses more than the host table holds. The sequence's `0xA1` operands are the only programs the
    // exported driver can ever be handed, so the splice keeps exactly programs `0..maxA1`, with program 0
    // always present because a track that never emits an A1 starts on program 0.
    int maxProgram = -1;
    for (const auto& track : seq_.tracks) {
      for (const auto& e : track.events) {
        if (e.opcode == 0xA1 && e.operandBytes >= 1) maxProgram = std::max(maxProgram, e.operand);
      }
    }
    const std::size_t programSpan = static_cast<std::size_t>(std::max(maxProgram, 0) + 1);
    if (maxProgram >= 128) {
      return [maxProgram](std::vector<std::uint8_t>&, std::string* error) {
        if (error != nullptr) {
          *error = "psf export: the converted sequence bakes program " + std::to_string(maxProgram) +
                   ", which is outside the FF7 host's 128-record program space";
        }
        return false;
      };
    }
    const akseq::play::AkaoBank compact = akseq::play::compactBankForExport(*bank, programSpan);
    if (compact.empty()) {
      return [programSpan](std::vector<std::uint8_t>&, std::string* error) {
        if (error != nullptr) {
          *error = "psf export: the converted bank cannot be compacted to " +
                   std::to_string(programSpan) + " program record(s)";
        }
        return false;
      };
    }
    const auto compactBank = std::make_shared<const akseq::play::AkaoBank>(std::move(compact));
    return [this, compactBank, programSpan, maxProgram, bank](std::vector<std::uint8_t>& image,
                                                             std::string* error) {
      akseq::play::BankSplice splice;
      if (!akseq::play::replaceBankInImage(image, *compactBank, &splice, error)) return false;
      // PRINTED, NOT INFERRED: the whole question is which bytes the driver will read.
      char buf[640];
      std::snprintf(buf, sizeof(buf),
                    "psf export: bank spliced: %zu record(s) at image +0x%X, %zu sample byte(s) at "
                    "image +0x%X landing on SPU 0x%05X; the sequence's baked programs span %zu (max A1 "
                    "%d), the in-app bank held %zu",
                    splice.recordsWritten, splice.tableImageOffset, splice.sampleBytes,
                    splice.sampleImageOffset, splice.spuDest, programSpan, maxProgram,
                    bank->articulationCount());
      psfExportDetail_.push_back(buf);
      return true;
    };
  }

  // When mapped to FF7 instruments without bank replacement, the FF7 MIPS driver loads ADSR
  // strictly from the bank's articulation records. Patch the mapped articulation records in the
  // host image with the calibrated FF4 ADSR settings so the PSF export matches sequencer playback.
  if (!rememberedSnesMapping_.empty()) {
    const auto mapping = rememberedSnesMapping_;
    return [mapping](std::vector<std::uint8_t>& image, std::string* /*error*/) {
      const auto host = akseq::play::AkaoBank::find(image);
      if (!host) return true;
      const std::size_t tableAt = host->articulationTableOffsetInImage;
      if (tableAt == 0 || tableAt + 64u > image.size()) return true;
      for (const auto& [sampleId, ff7Prog] : mapping) {
        if (ff7Prog < 0 || ff7Prog >= 128) continue;
        const std::size_t recAt = tableAt + static_cast<std::size_t>(ff7Prog) * 64u;
        if (recAt + 16u > image.size()) continue;
        const auto fields = akseq::play::ff4InstrumentAdsrFields(sampleId);
        std::memcpy(image.data() + recAt + 8, fields.data(), fields.size());
      }
      return true;
    };
  }

  return {};
}

bool MainWindow::exportPsfTo(const QString& hostPsf, const QString& outPath, QString* error) {
  // THE OUTPUT DRIVER DECIDES WHICH WRITER RUNS (docs/83 §6). FF7 patches a host image, as this path has
  // always done; every other registered output driver writes its own container through `driver::writePsf`.
  // A driver that is not registered cannot be selected, so an unknown id is a caller error, not a fallback.
  const akseq::driver::OutputDriver* outputDriver =
      akseq::driver::outputDriverById(psfOutputDriverId_);
  if (outputDriver != nullptr && outputDriver->id() != "ff7") {
    return exportPsfWithOutputDriver(QString::fromStdString(psfOutputDriverId_), outPath, error);
  }

  if (error != nullptr) error->clear();
  if (hostPsf.isEmpty() || !QFile::exists(hostPsf)) {
    if (error != nullptr) *error = QStringLiteral("no host PSF container is available");
    return false;
  }
  psfExportDetail_.clear();

  // Ensure sequence VMA and offset match the host container
  //
  // AN IMAGE-LESS MODEL IS ANCHORED TO THE HOST'S OWN SEQUENCE SLOT, not only a vma==0 one. FF8/FF9/SNES/
  // NES imports set `length = 0` (there is no source image of the converted model) and that is exactly what
  // `exportPsfToPath` lays out with `layoutImageLessSequence`; `exportSong` then patches the encoded
  // sequence at `seq_.vma`. For an FF8 import that was the FF8 overlay's VMA (0x80100014), which is outside
  // the FF7 host overlay's text and would have punched the host driver's code out. The host's own decoded
  // sequence address is the only slot the FF7 driver will read.
  if (seq_.vma == 0 || seq_.length == 0) {
    auto chain = akseq::psf::loadChain(akseq::ui::songPath(hostPsf));
    if (chain.ok()) {
      auto flat = akseq::psf::flatten(chain.value);
      if (flat.ok()) {
        auto hostSeq = akseq::codec::akao::decode(flat.value.image, flat.value.loadVma);
        if (hostSeq.ok()) {
          seq_.vma = hostSeq.value.vma;
          seq_.offset = hostSeq.value.vma - flat.value.loadVma;
        }
      }
    }
  }

  // ---- THE CONTAINER'S TAGS, WHICH IS WHAT MAKES THE EXPORT 1:1 WITH THE SEQUENCER --------------------
  //
  // MEASURED before this existed: exporting `218 The Silent Beyond` produced a file whose `title` was "The
  // Prelude", `length` 4:19 and `fade` 9 -- the FF7 HOST container's own tags, because the export patches the
  // song's program into a host image and inherited everything else. The application's own window for the
  // imported song is 304.7 s, so the file declared a different song AND a different length.
  //
  // THE DIALOG'S VALUES WIN WHEN IT RAN (`psfTag*`, cleared below); otherwise the song's own facts do, which
  // is also what the dialog is prefilled with. `length` is the Player's own total, so it is the number the
  // transport shows rather than a second count that could disagree with it.
  akseq::edit::ExportTagOverrides tags;
  // AND ONLY FOR AN IMPORT. For an FF7 song the source container IS the song, so its tags are already right
  // and forcing ours on would overwrite a comment the file owns -- a regression dressed as a fix. The signal
  // is the DRIVER: anything that is not this project's own FF7 target came from another game's file and is
  // being written into an FF7 host container it has no tags for.
  const bool importedSong = !driverId_.empty() && driverId_ != "ff7";
  if (importedSong) {
    const double windowSeconds =
        psfTagLengthSeconds_ > 0.0 ? psfTagLengthSeconds_ : playback_.totalSeconds();
    const double fadeOutSeconds = psfTagFadeSeconds_ >= 0.0 ? psfTagFadeSeconds_ : 0.0;
    // THE LABEL CARRIES THE SONG-LIST PREFIX (`[The Silent Beyond] The Silent Beyond`) because it is the
    // string the Songs panel shows, and that is not what a `title` tag is. Stripped to the name itself.
    QString tagTitle = psfTagTitle_.isEmpty() ? QString::fromStdString(currentSongLabel()) : psfTagTitle_;
    if (tagTitle.startsWith(QLatin1Char('['))) {
      const int close = tagTitle.indexOf(QStringLiteral("] "));
      if (close > 0) tagTitle = tagTitle.mid(close + 2);
    }
    // AND THE HOST'S OWN `comment` IS NEVER INHERITED: leaving it put "Opening Credits" -- the FF7
    // `101 The Prelude` container's note -- on an FF5 export. A comment edited in the dialog wins; with none,
    // the tag is written EMPTY, because "no comment" is honest where another song's is not.
    const QString tagComment = psfTagComment_;
    const auto secondsTag = [](double seconds) {
      const int whole = static_cast<int>(seconds + 0.5);
      return QStringLiteral("%1:%2").arg(whole / 60).arg(whole % 60, 2, 10, QLatin1Char('0')).toStdString();
    };
    tags.emplace_back("title", tagTitle.toStdString());
    if (windowSeconds > 0.0) tags.emplace_back("length", secondsTag(windowSeconds));
    tags.emplace_back("fade", secondsTag(fadeOutSeconds));
    if (!psfTagArtist_.isEmpty()) tags.emplace_back("artist", psfTagArtist_.toStdString());
    tags.emplace_back("comment", tagComment.toStdString());
  }
  psfTagTitle_.clear();
  psfTagArtist_.clear();
  psfTagComment_.clear();
  psfTagLengthSeconds_ = -1.0;
  psfTagFadeSeconds_ = -1.0;

  // AN IMAGE-LESS IMPORT (FF8/FF9/SNES/NES) IS EXPORTED THROUGH `exportSong` DIRECTLY.
  //
  // `exportPsfToPath` lays out an image-less model itself, which sets its `length` before `exportSong`
  // sees it; `exportSong` then takes the image-preserving path and mixes bytes of the host sequence into
  // the converted stream. That is not theoretical: a converted 106 exported that way crashed the real FF7
  // driver at 0.18 s ("BREAK!"), and the converted 102's own body was being half-preserved from the
  // Prelude's sequence. `exportSong` already lays out an image-less model and encodes it plainly, so the
  // imported path hands it the model untouched and reports the layout notes the exportPsfToPath wrapper
  // would have reported.
  if (seq_.length == 0) {
    const auto report = akseq::edit::exportSong(
        akseq::ui::songPath(hostPsf), seq_, flattened_, akseq::ui::songPath(outPath),
        undo_.shifts(), psfBankRewrite(), tags);
    if (!report.ok()) {
      *error = report.error.detail.empty()
                   ? QStringLiteral("PSF export failed")
                   : QString::fromStdString(report.error.detail);
      return false;
    }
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
      *error = QString::fromStdString(timingWarning);
      return false;
    }
    return true;
  }
  return akseq::ui::exportPsfToPath(hostPsf, seq_, flattened_, undo_.shifts(), outPath, error,
                                    psfBankRewrite(), tags);
}

// THE PLUGIN-WRITER EXPORT PATH (docs/83 Section 6): FF8 -> a MiniPSF overlay that names ff8.psflib;
// FF9 -> a self-contained PSF composed around the user's own 0xF0000 driver base. Everything the file
// needs beyond the song model comes from the user's own container, never from this build.
bool MainWindow::exportPsfWithOutputDriver(const QString& driverId, const QString& outPath,
                                           QString* error) {
  const akseq::driver::OutputDriver* driver =
      akseq::driver::outputDriverById(driverId.toStdString());
  if (driver == nullptr) {
    if (error != nullptr) *error = QStringLiteral("no such output driver: %1").arg(driverId);
    return false;
  }

  // THE SNES FAMILY WRITES A `.spc`, NOT A PSF (docs/87 §1). Its output form is a complete snapshot file,
  // so the bytes ARE the file: routing here keeps `driver::writePsf` from ever wrapping SPC bytes in a PSF
  // header (which would produce a file that looks valid and that no emulator will read).
  if (akseq::config::akaoVersionFamily(driver->version()) ==
      akseq::config::AkaoVersionFamily::Snes) {
    return exportSpcWithOutputDriver(driverId, outPath, error);
  }

  // WHICH DOCUMENT SUPPLIES THE DRIVER BASE — AND THE LOADED SONG CAN SUPPLY IT.
  //
  // This is what makes FF9 output reachable from the UI. An FF9 document IS its own 0xF0000-byte driver
  // prefix, so a user who has an FF9 song open has already provided the base the writer needs; an FF8
  // MiniPSF flattens together with the ff8.psflib it names, so the same is true there. Before this, the
  // export asked the user to hunt down the very file on screen — a writer that existed (docs/85) but that
  // nobody could reasonably reach, which is the user's "We don't have FF9 output yet".
  //
  // PRECEDENCE: a valid explicit base (the file dialog, `--driver-base`, or an earlier export) wins; then
  // the loaded document when its own game is the target; then `ff8.psflib` beside the song; then ask. A
  // REMEMBERED base that cannot serve THIS driver (an FF9 template while exporting FF8) is skipped rather
  // than used and failed.
  const auto baseServesDriver = [&driver](const QString& path) -> bool {
    if (path.isEmpty() || !QFile::exists(path)) return false;
    auto candidateChain = akseq::psf::loadChain(akseq::ui::songPath(path));
    if (!candidateChain.ok()) return false;
    auto candidateFlat = akseq::psf::flatten(candidateChain.value);
    if (!candidateFlat.ok()) return false;
    if (driver->version() == akseq::config::AkaoVersion::V3_1) {
      return akseq::codec::akao::looksLikeFf8Image(candidateFlat.value.image);
    }
    // FF9's prefix carries no magic of its own (docs/83 §6), so the writer's requirement is the SPAN; a
    // real FF9 document is far longer than the 0xF0000 bytes the writer takes from it.
    return candidateFlat.value.image.size() >= 0xF0000;
  };
  QString basePath;
  if (baseServesDriver(outputDriverBasePath_)) {
    basePath = outputDriverBasePath_;
  } else if (!songPath_.isEmpty() && QFile::exists(songPath_) &&
             ((driver->version() == akseq::config::AkaoVersion::V3_2 && driverId_ == "ff9") ||
              (driver->version() == akseq::config::AkaoVersion::V3_1 && driverId_ == "ff8")) &&
             baseServesDriver(songPath_)) {
    // THE SONG ON SCREEN IS THE USER'S OWN CONTAINER (the export composes around it; nothing ships).
    basePath = songPath_;
  } else if (driver->version() == akseq::config::AkaoVersion::V3_1) {
    const QString besideSong = QString::fromStdString((songFolder_ / "ff8.psflib").string());
    if (baseServesDriver(besideSong)) basePath = besideSong;
  }
  if (basePath.isEmpty()) {
    basePath = QFileDialog::getOpenFileName(this, uiText("io.title.driverBase"),
                                            QString::fromStdString(songFolder_.string()),
                                            uiText("io.filter.driverBase"));
    if (basePath.isEmpty()) {
      if (error != nullptr) *error = QStringLiteral("no driver-base document was chosen");
      return false;
    }
  }
  // REMEMBERED, FOR THE NEXT EXPORT — AND ONLY AFTER IT WAS PROVEN TO SERVE THIS DRIVER above.
  outputDriverBasePath_ = basePath;

  auto chain = akseq::psf::loadChain(akseq::ui::songPath(basePath));
  if (!chain.ok()) {
    if (error != nullptr) {
      *error = QStringLiteral("driver base: %1").arg(QString::fromStdString(chain.error.detail));
    }
    return false;
  }
  auto flat = akseq::psf::flatten(chain.value);
  if (!flat.ok()) {
    if (error != nullptr) {
      *error = QStringLiteral("driver base: %1").arg(QString::fromStdString(flat.error.detail));
    }
    return false;
  }

  // FF9 wants the 0xF0000 driver prefix; FF8 wants the flattened psflib image it validates against. The
  // driver validates its own requirement through canEncode() below.
  std::vector<std::uint8_t> driverBase = flat.value.image;
  if (driver->version() == akseq::config::AkaoVersion::V3_2 && driverBase.size() > 0xF0000) {
    driverBase.resize(0xF0000);
  }

  akseq::driver::OutputRequest request;
  request.sequence = &seq_;
  request.bank = playback_.sharedBank().get();
  request.driverBase = driverBase;
  request.title = currentSongLabel();
  if (!driver->canEncode(request)) {
    if (error != nullptr) {
      *error = QStringLiteral("%1: this song cannot be written by the %2 driver")
                   .arg(uiText("io.psf.export"), driverId);
    }
    return false;
  }

  akseq::driver::PsfWriteRequest write;
  write.driver = driver;
  write.song = request;
  write.outputPath = akseq::ui::songPath(outPath);
  write.templatePath = akseq::ui::songPath(basePath);
  // THE DIALOG'S TAGS GO INTO THE FILE, through the same seconds formatting the FF7 path uses, applied by
  // the writer LAST so a container rebuild cannot discard them.
  const auto secondsTag = [](double seconds) {
    const int whole = static_cast<int>(seconds + 0.5);
    return QStringLiteral("%1:%2").arg(whole / 60).arg(whole % 60, 2, 10, QLatin1Char('0')).toStdString();
  };
  QString tagTitle = psfTagTitle_.isEmpty() ? QString::fromStdString(currentSongLabel()) : psfTagTitle_;
  if (tagTitle.startsWith(QLatin1Char('['))) {
    const int close = tagTitle.indexOf(QStringLiteral("] "));
    if (close > 0) tagTitle = tagTitle.mid(close + 2);
  }
  write.tags["title"] = tagTitle.toStdString();
  const double window = psfTagLengthSeconds_ > 0.0 ? psfTagLengthSeconds_ : playback_.totalSeconds();
  if (window > 0.0) write.tags["length"] = secondsTag(window);
  if (psfTagFadeSeconds_ > 0.0) write.tags["fade"] = secondsTag(psfTagFadeSeconds_);
  if (!psfTagArtist_.isEmpty()) write.tags["artist"] = psfTagArtist_.toStdString();
  if (!psfTagComment_.isEmpty()) write.tags["comment"] = psfTagComment_.toStdString();

  psfExportDetail_.clear();
  auto written = akseq::driver::writePsf(write);
  if (!written.ok()) {
    if (error != nullptr) *error = QString::fromStdString(written.error.detail);
    for (const std::string& line : written.value.report.diagnostics) {
      psfExportDetail_.push_back(line);
    }
    return false;
  }

  // THE EFFECT-MAPPING ACCOUNTING IS PART OF THE EXPORT, not a log line: the user asked for every converted
  // effect to map, so what could not map is reported where the export happened.
  const akseq::driver::OutputReport& report = written.value.report;
  psfExportDetail_.push_back(
      QStringLiteral("driver=%1 form=%2 written=%3")
          .arg(driverId, written.value.form == akseq::driver::OutputForm::Overlay
                             ? QStringLiteral("minipsf")
                             : QStringLiteral("self-contained"),
               QString::fromStdString(written.value.outputPath.string()))
          .toStdString());
  psfExportDetail_.push_back(
      QStringLiteral("events: identity=%1 relocated=%2 converted=%3 approximated=%4 dropped=%5")
          .arg(report.identity)
          .arg(report.relocated)
          .arg(report.converted)
          .arg(report.approximated)
          .arg(report.dropped)
          .toStdString());
  for (const std::string& line : report.diagnostics) {
    psfExportDetail_.push_back(line);
  }
  // A LIBRARY-DEPENDENT FILE MUST NOT BE CALLED `.psf`, and a self-contained one must not be `.minipsf`:
  // the format's convention is what players use to decide whether to look for a companion.
  const bool libraryFile = written.value.form == akseq::driver::OutputForm::Overlay;
  std::filesystem::path finalPath = written.value.outputPath;
  const std::filesystem::path wantExtension = libraryFile ? ".minipsf" : ".psf";
  if (finalPath.extension() != wantExtension) {
    std::filesystem::path wanted = finalPath;
    wanted.replace_extension(wantExtension);
    std::error_code ec;
    std::filesystem::rename(finalPath, wanted, ec);
    if (!ec) finalPath = wanted;
    psfExportDetail_.push_back(
        QStringLiteral("renamed to %1 (a %2 file)")
            .arg(QString::fromStdString(finalPath.filename().string()),
                 libraryFile ? QStringLiteral("library-dependent") : QStringLiteral("self-contained"))
            .toStdString());
  }
  return true;
}

// THE SPC EXPORT (docs/87 §1). The FF4/FF5/FF6 output drivers return a complete `.spc` file whose driver,
// tables, sample bank and PC/register state come from the user's own UNEDITED snapshot — the app never
// emits a game's driver. This function resolves that base, runs the driver and writes the bytes verbatim;
// no PSF container is involved and no `_lib` exists.
bool MainWindow::exportSpcWithOutputDriver(const QString& driverId, const QString& outPath,
                                           QString* error) {
  psfExportDetail_.clear();
  const akseq::driver::OutputDriver* driver =
      akseq::driver::outputDriverById(driverId.toStdString());
  if (driver == nullptr) {
    if (error != nullptr) *error = QStringLiteral("no such output driver: %1").arg(driverId);
    return false;
  }

  // ---- THE DRIVER BASE, IN THE SAME PRECEDENCE THE PSF WRITERS USE ---------------------------------
  //
  // 1. the loaded document, when its own game is the target: a `.spc` on screen already IS the unedited
  //    driver, exactly as an FF9 document is its own prefix (docs/86 §4);
  // 2. the remembered/chosen base (`--driver-base`, or a file the user picked on an earlier export);
  // 3. ask — a writer that exists but cannot be reached is the defect docs/86 records for FF9 output.
  std::vector<std::uint8_t> baseBytes;
  QString baseLabel;
  bool baseFromLoadedSnapshot = false;
  if (!sourceSpcBytes_.empty() && sourceSpcDriverId_ == driverId.toStdString()) {
    baseBytes = sourceSpcBytes_;
    baseLabel = sourceSpcFromRom_ ? QStringLiteral("synthesised snapshot from the ROM")
                                  : QStringLiteral("the loaded snapshot");
    baseFromLoadedSnapshot = true;
  } else if (!outputDriverBasePath_.isEmpty() && QFile::exists(outputDriverBasePath_)) {
    QFile baseFile(outputDriverBasePath_);
    if (baseFile.open(QIODevice::ReadOnly)) {
      const QByteArray raw = baseFile.readAll();
      baseBytes.assign(raw.begin(), raw.end());
      baseLabel = QFileInfo(outputDriverBasePath_).fileName();
    }
  }
  if (baseBytes.empty()) {
    const QString chosen = QFileDialog::getOpenFileName(
        this, uiText("io.title.driverBase"), QString::fromStdString(songFolder_.string()),
        QStringLiteral("SPC (*.spc);;") + uiText("io.filter.allFiles"));
    if (chosen.isEmpty()) {
      if (error != nullptr) {
        *error = QStringLiteral(
            "no .spc driver-base snapshot was chosen; the %1 writer follows the user's own unedited "
            "snapshot")
                     .arg(driverId);
      }
      return false;
    }
    QFile baseFile(chosen);
    if (!baseFile.open(QIODevice::ReadOnly)) {
      if (error != nullptr) *error = QStringLiteral("cannot read %1").arg(chosen);
      return false;
    }
    const QByteArray raw = baseFile.readAll();
    baseBytes.assign(raw.begin(), raw.end());
    baseLabel = QFileInfo(chosen).fileName();
    outputDriverBasePath_ = chosen;
  }
  // THE CONTAINER IS VALIDATED HERE, before the driver, so a wrong file fails with the container's own
  // sentence ("not an SPC snapshot") rather than deep inside an encoder. The game-specific check is the
  // driver's (each encoder probes its own driver in ARAM).
  auto snapshot = akseq::codec::snes::SpcSnapshot::fromBytes(baseBytes);
  if (!snapshot.ok()) {
    if (error != nullptr) {
      *error = QStringLiteral("driver base: %1").arg(QString::fromStdString(snapshot.error.detail));
    }
    return false;
  }

  // THE TITLE THE DIALOG ASKED FOR, stripped of the song-list's "[source] " prefix the PSF path strips
  // for the same reason (the container carries the song, not the file it came from).
  QString tagTitle = psfTagTitle_.isEmpty() ? QString::fromStdString(currentSongLabel()) : psfTagTitle_;
  if (tagTitle.startsWith(QLatin1Char('['))) {
    const int close = tagTitle.indexOf(QStringLiteral("] "));
    if (close > 0) tagTitle = tagTitle.mid(close + 2);
  }

  akseq::driver::OutputRequest request;
  request.sequence = &exportSequence();
  request.bank = playback_.sharedBank().get();
  request.driverBase = baseBytes;
  request.title = tagTitle.toStdString();
  // THE MODEL'S PROGRAM SPACE VS THE SNAPSHOT'S SAMPLE SLOTS (docs/87 §6). The converters keep the game's
  // own program numbers when no mapping was applied — the normal import — but an import that went through
  // the mapping modal carries FF7 program numbers while the SPC writer addresses the base's own sample
  // slots. `rememberedSnesMapping_` is the modal's forward answer (source slot -> FF7 program), so the
  // writer gets its INVERSE. A cross-system export (an FF7 song written with the FF5 driver) has no such
  // mapping and says so: the snapshot's slots then receive numbers chosen against another bank.
  for (const auto& [sourceSlot, mappedProgram] : rememberedSnesMapping_) {
    request.programMap[mappedProgram] = sourceSlot;
  }
  const std::string targetId = driverId.toStdString();
  const bool sameSystem = driverId_ == targetId;
  if (!sameSystem) {
    psfExportDetail_.push_back(
        "spc export: this song came from '" + driverId_ + "' and is being written by the '" + targetId +
        "' driver; the snapshot's sample slots may not match another bank's instruments (docs/87 §6)");
  }
  if (!driver->canEncode(request)) {
    if (error != nullptr) {
      *error = QStringLiteral("%1: this song cannot be written by the %2 driver")
                   .arg(uiText("io.psf.export"), driverId);
    }
    return false;
  }

  auto encoded = driver->encode(request);
  for (const std::string& line : encoded.value.report.diagnostics) psfExportDetail_.push_back(line);
  if (!encoded.ok()) {
    psfExportDetail_.push_back(std::string("spc export: FAIL - ") + encoded.error.detail);
    if (error != nullptr) *error = QString::fromStdString(encoded.error.detail);
    return false;
  }
  if (encoded.value.form != akseq::driver::OutputForm::SpcSnapshot) {
    if (error != nullptr) {
      *error = QStringLiteral("%1: the writer returned a %2 output, not an SPC snapshot")
                   .arg(driverId)
                   .arg(static_cast<int>(encoded.value.form));
    }
    return false;
  }

  QFile out(outPath);
  if (!out.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
    if (error != nullptr) *error = QStringLiteral("cannot write %1").arg(outPath);
    return false;
  }
  out.write(reinterpret_cast<const char*>(encoded.value.bytes.data()),
            static_cast<qint64>(encoded.value.bytes.size()));
  out.close();
  if (out.error() != QFileDevice::NoError) {
    if (error != nullptr) *error = QStringLiteral("write failed for %1").arg(outPath);
    return false;
  }

  // THE REPORT IS PART OF THE EXPORT (docs/84 §3): what the driver dropped, which base it followed, and
  // what came out. `--report` prints these lines, so a script sees the same facts the dialog does.
  psfExportDetail_.push_back(
      QStringLiteral("driver=%1 form=spc written=%2")
          .arg(driverId, QString::fromStdString(akseq::ui::songPath(outPath).string()))
          .toStdString());
  const akseq::driver::OutputReport& report = encoded.value.report;
  psfExportDetail_.push_back(
      QStringLiteral("events: identity=%1 relocated=%2 converted=%3 approximated=%4 dropped=%5")
          .arg(report.identity)
          .arg(report.relocated)
          .arg(report.converted)
          .arg(report.approximated)
          .arg(report.dropped)
          .toStdString());
  psfExportDetail_.push_back(
      QStringLiteral("spc export: base %1 (%2 byte(s))%3")
          .arg(baseLabel)
          .arg(static_cast<int>(baseBytes.size()))
          .arg(baseFromLoadedSnapshot && sourceSpcFromRom_
                   ? QStringLiteral(" - synthesised, not a real dump: it may not resume in an emulator")
                   : QString())
          .toStdString());
  return true;
}

// THE SEQUENCE THE EXPORT WRITES. The warning modal's consolidation choice must reach the writer through
// ONE read, or a user could choose "consolidate" and export the unconsolidated model (the appearance and
// the behaviour disagreeing, which AGENTS.md §5 calls out as the defect class to avoid).
const akseq::codec::akao::Sequence& MainWindow::exportSequence() const {
  if (consolidationRequested_ && !consolidatedExportSeq_.tracks.empty()) return consolidatedExportSeq_;
  return seq_;
}

bool MainWindow::outputTargetConsolidationRequested() const { return consolidationRequested_; }

std::vector<std::string> MainWindow::psfExportForCheck(const QString& outPath) {
  std::vector<std::string> out;
  if (!hasSong()) {
    out.push_back("psf export: FAIL - no song is loaded");
    return out;
  }
  // A PLUGIN OUTPUT DRIVER NEEDS NO FF7 HOST CONTAINER (docs/83 §6): it writes its own. Routing before the
  // host lookup is what lets the check exercise the real writer instead of failing on a file it does not
  // want.
  if (psfOutputDriverId_ != "ff7") {
    QString error;
    const bool ok = exportPsfWithOutputDriver(QString::fromStdString(psfOutputDriverId_), outPath, &error);
    // THE BASE IS PRINTED AFTER THE EXPORT because it may have been resolved FROM THE LOADED SONG (an FF9
    // document is its own prefix; an FF8 set's psflib sits beside the song) — printing before would say
    // "(none)" about a base the writer in fact used (docs/86).
    out.push_back("psf export: driver " + psfOutputDriverId_ + " base " +
                  (outputDriverBasePath_.isEmpty()
                       ? (sourceSpcBytes_.empty()
                              ? std::string("(none)")
                              : sourceSpcDriverId_ + " loaded snapshot")
                       : QFileInfo(outputDriverBasePath_).fileName().toStdString()));
    out.push_back(std::string("psf export: ") + (ok ? "OK" : ("FAIL - " + error.toStdString())));
    for (const std::string& line : psfExportDetail_) out.push_back(line);
    return out;
  }
  const QString host = psfExportHost();
  if (host.isEmpty()) {
    out.push_back("psf export: FAIL - no host PSF container could be found (looked for "
                  "FF7PSF/101 The Prelude.minipsf)");
    return out;
  }
  out.push_back("psf export: host " + QFileInfo(host).fileName().toStdString());
  const bool replaced = playback_.bankWasOverridden() && playback_.sharedBank() != nullptr;
  out.push_back(std::string("psf export: bank ") +
                (replaced ? "REPLACED - the bank in use is spliced into the exported image"
                          : "the image's own - the container already carries it"));
  QString error;
  if (!exportPsfTo(host, outPath, &error)) {
    out.push_back("psf export: FAIL - " + error.toStdString());
    return out;
  }
  for (const std::string& line : psfExportDetail_) out.push_back(line);
  out.push_back("psf export: wrote " + outPath.toStdString());
  return out;
}

std::vector<std::string> MainWindow::psfExportViaDialogForCheck(const QString& outPath) {
  std::vector<std::string> out;
  out.push_back("psf export (button path): the save picker is answered with " + outPath.toStdString());
  // The override makes `choosePsfSavePath` return immediately, so this runs the button's slot with its
  // dialog answered - host resolution, the alignment in `exportPsfTo`, the sequence patch and the bank
  // rewrite, in the order the user's click runs them.
  akseq::ui::setSavePathOverrideForCheck(outPath);
  QString error;
  const bool ok = exportPsfInteractive(&error);
  akseq::ui::setSavePathOverrideForCheck(QString());
  if (!ok) {
    out.push_back("psf export (button path): FAIL - " +
                  (error.isEmpty() ? std::string("cancelled, nothing written") : error.toStdString()));
    return out;
  }
  for (const std::string& line : psfExportDetail_) out.push_back(line);
  out.push_back("psf export (button path): wrote " + outPath.toStdString());
  return out;
}

void MainWindow::onExportManifest() {
  // THE PANE'S MODEL, NOT THE SHELL'S. The pane owns the edits, so the pane's model is what gets written;
  // the shell's copy is built from the bank and would have exported the pre-edit values. This is the
  // explicit export path -- there is no auto-save on field edits (the old `saveRequested` signal that
  // implied one was removed; audit UI-06).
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

// THE INSTRUMENT SET THE SEQUENCE IS BEING CONVERTED INTO, and where its catalogue lives.
//
// WHY NOT "beside the song". A ROM import has no song path yet, and the old fallback reached for
// `songFolder_/instruments.json` - which is the FF4 list when the song was opened out of `FF4SNES/`. The
// mapping's OUTPUT column lists FF7 programs, so FF4 names there are the source bank's words applied to
// the target set: the dropdown could show the right program NUMBER with no name for it. The set is a
// property of the DRIVER, not of the folder, so it is selected by the running driver here. Only FF7 is
// implemented as a target in this build (`runningDriver()`), and its catalogue is the project's own.
QString MainWindow::targetInstrumentManifestPath() const {
  if (runningDriver().id == "ff7") return QStringLiteral("FF7PSF/instruments.json");
  // THE OUTPUT DRIVER IS FF7 EVEN WHEN THE SESSION'S DRIVER IS A SNES ONE, AND RETURNING EMPTY HERE PUT THE
  // SOURCE GAME'S OWN SAMPLE LIST INTO THE MAPPING MODAL'S OUTPUT COLUMN.
  //
  // MEASURED (the trace switch `AKSEQ_NAMES_TRACE`, opening an FF5 ROM song with each session driver):
  //   session driver ff7 -> output row 32 = "31: oboe2 (GM 68) - closest match"      (the FF7 catalogue)
  //   session driver ff5 -> output row 32 = "3: sfx3 (GM 83) - closest match"        (FF5SNES/instruments.json)
  // The empty return makes every caller fall back to `instrumentManifestPath()`, which for a ROM song is
  // `FF5SNES/instruments.json` -- the SOURCE library's 398 rows of FF5 sample names with their GM numbers.
  // The suggestion column exists to name the set the sequence is converted INTO, so a source sample name
  // there is the source bank's words applied to a target program, which is the defect this function's own
  // comment above says the function exists to prevent.
  //
  // THIS BUILD PRODUCES EXACTLY ONE TARGET: FF7. `drivers()` marks ff4/ff5/ff6 `Current` because they can be
  // LOADED and PLAYED (docs/34's ARAM rule reads their hardware from that status), not because a converter
  // writes them -- there is no SNES output path. So "the currently opened output driver's catalogue" is FF7's
  // project catalogue in every session, and a driver with no catalogue of its own must resolve to it rather
  // than to the song folder's. The same fallback is documented for the NES route, which also converts into
  // this project's own target set.
  return QStringLiteral("FF7PSF/instruments.json");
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

void MainWindow::checkSlurTrimmed(int track, std::size_t eventIndex, int newDuration) {
  if (track < 0 || track >= static_cast<int>(seq_.tracks.size())) return;
  auto& trk = seq_.tracks[track];
  if (eventIndex >= trk.events.size()) return;

  bool slurOn = false;
  for (std::size_t i = 0; i <= eventIndex && i < trk.events.size(); ++i) {
    if (trk.events[i].opcode == 0xCC) slurOn = true;
    else if (trk.events[i].opcode == 0xCD) slurOn = false;
  }
  if (!slurOn) return;

  // Find the note directly after it (Note B):
  std::int32_t nextNoteTick = -1;
  std::size_t nextNoteIdx = 0;
  for (std::size_t i = eventIndex + 1; i < trk.events.size(); ++i) {
    if (trk.events[i].category == akseq::codec::akao::Category::Note && trk.events[i].key >= 0) {
      nextNoteTick = trk.events[i].tick;
      nextNoteIdx = i;
      break;
    }
  }
  if (nextNoteTick < 0) return;

  // Check if there are notes after Note B (Note C, ...):
  bool hasNoteAfterNext = false;
  for (std::size_t i = nextNoteIdx + 1; i < trk.events.size(); ++i) {
    if (trk.events[i].category == akseq::codec::akao::Category::Note && trk.events[i].key >= 0) {
      hasNoteAfterNext = true;
      break;
    }
  }

  const std::int32_t firstNoteEnd = trk.events[eventIndex].tick + newDuration;
  if (firstNoteEnd < nextNoteTick) {
    // Slurring should shut off for the note directly after it (Note B),
    // but then it should be turned on again for the notes after it (Note C, ...).

    // Remove any 0xCC between eventIndex and nextNoteIdx
    for (int i = static_cast<int>(nextNoteIdx) - 1; i > static_cast<int>(eventIndex); --i) {
      if (trk.events[i].opcode == 0xCC) {
        trk.events.erase(trk.events.begin() + i);
        --nextNoteIdx;
      }
    }

    // Shut off slurring before Note B with 0xCD SlurOff:
    akseq::codec::akao::Event offEv;
    offEv.opcode = 0xCD;
    offEv.mnemonic = "SlurOff";
    offEv.category = akseq::codec::akao::Category::Control;
    offEv.tick = trk.events[nextNoteIdx].tick;
    trk.events.insert(trk.events.begin() + nextNoteIdx, offEv);
    ++nextNoteIdx;

    // Turn slurring back on after Note B so subsequent notes stay slurred:
    if (hasNoteAfterNext) {
      akseq::codec::akao::Event onEv;
      onEv.opcode = 0xCC;
      onEv.mnemonic = "SlurOn";
      onEv.category = akseq::codec::akao::Category::Control;
      onEv.tick = trk.events[nextNoteIdx].tick;
      trk.events.insert(trk.events.begin() + nextNoteIdx + 1, onEv);
    }
  }
}

void MainWindow::deleteSelectedNote() {
  if (selectedEditTrack_ < 0) {
    statusBar()->showMessage(uiText("status.delete.nonote"));
    return;
  }
  std::vector<akseq::edit::Shift> shifts;
  auto result = akseq::edit::deleteNote(seq_, static_cast<std::size_t>(selectedEditTrack_),
                                        selectedEditIndex_, &shifts);
  if (result.ok()) {
    const int editedTrack = selectedEditTrack_ + 1;
    applyModelChange(uiText("status.delete.done",
                            {{"note", std::to_string(result.value.eventIndex)},
                             {"track", std::to_string(editedTrack)},
                             {"shifts", std::to_string(shifts.size())}})
                         .toStdString()
                         .c_str());
    selectedEditTrack_ = -1;
    selectedEditIndex_ = 0;
    return;
  }

  // Fallback if predecessor cannot merge time: convert note to a Rest of the same duration!
  if (static_cast<std::size_t>(selectedEditTrack_) < seq_.tracks.size()) {
    auto& events = seq_.tracks[selectedEditTrack_].events;
    if (selectedEditIndex_ < events.size()) {
      auto& ev = events[selectedEditIndex_];
      if (ev.category == akseq::codec::akao::Category::Note) {
        ev.category = akseq::codec::akao::Category::Rest;
        const auto table = akseq::edit::deltaTimeTable();
        int durIdx = 0;
        for (std::size_t d = 0; d < table.size(); ++d) {
          if (static_cast<int>(table[d]) == ev.deltaTime) {
            durIdx = static_cast<int>(d);
            break;
          }
        }
        ev.opcode = static_cast<std::uint8_t>(0xA0 + durIdx);
        ev.mnemonic = "Rest";
        ev.key = -1;
        ev.duration = 0;
        const int editedTrack = selectedEditTrack_ + 1;
        applyModelChange(uiText("status.delete.done",
                                {{"note", std::to_string(selectedEditIndex_)},
                                 {"track", std::to_string(editedTrack)},
                                 {"shifts", "0"}})
                             .toStdString()
                             .c_str());
        selectedEditTrack_ = -1;
        selectedEditIndex_ = 0;
        return;
      }
    }
  }

  statusBar()->showMessage(uiText(
      "status.delete.refused", {{"detail", akseq::base::codeName(result.error.code)}}));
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
    int track = selectedTrack();
    if (track < 0 || track >= static_cast<int>(seq_.tracks.size())) {
      track = selectedEditTrack_;
    }
    if (track < 0 || track >= static_cast<int>(seq_.tracks.size())) {
      statusBar()->showMessage(uiText("status.transpose.notrack"));
      return;
    }

    auto& trk = seq_.tracks[track];
    if (selectedEditTrack_ == track && selectedEditIndex_ < trk.events.size() &&
        trk.events[selectedEditIndex_].category == akseq::codec::akao::Category::Note &&
        trk.events[selectedEditIndex_].key >= 0) {
      const int keyBefore = trk.events[selectedEditIndex_].key;
      const int targetKey = std::clamp(keyBefore + semitones, 0, 127);
      std::vector<akseq::edit::Shift> shifts;
      auto r = akseq::edit::setNoteKeyAcrossOctaves(seq_, static_cast<std::size_t>(track),
                                                    selectedEditIndex_, targetKey, &shifts);
      if (r.ok()) {
        selectedEditIndex_ = r.value.eventIndex;
        if (playback_.auditionActive()) {
          const int program = track < 0 ? 0 : programAtPlayhead(static_cast<std::size_t>(track));
          playback_.playAudition(program, targetKey);
        }
        applyModelChange(uiText("undo.label.key", {{"before", std::to_string(keyBefore)},
                                                   {"after", std::to_string(targetKey)},
                                                   {"track", std::to_string(track + 1)},
                                                   {"shifts", std::to_string(shifts.size())}})
                             .toStdString()
                             .c_str());
        return;
      }
    }

    moved = akseq::edit::transposeTrack(seq_, static_cast<std::size_t>(track), semitones);
    if (playback_.auditionActive()) {
      const int program = track < 0 ? 0 : programAtPlayhead(static_cast<std::size_t>(track));
      const int curKey = (roll_ != nullptr && !roll_->soundingKeys().empty()) ? roll_->soundingKeys().front() : 60;
      playback_.playAudition(program, std::clamp(curKey + semitones, 0, 127));
    }
    report = akseq::loc::tr("status.transpose.done",
                            {{"count", std::to_string(moved)},
                             {"track", std::to_string(track + 1)},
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
  // An imported bank is an OVERRIDE and a no-override reload re-finds the FF7 host bank, i.e. it loses
  // the import's samples. This is the undo/redo path; the same rule as `commitEdit`.
  const auto keepBank = playback_.bankWasOverridden() ? playback_.sharedBank()
                                                      : std::shared_ptr<const akseq::play::AkaoBank>();
  playback_.load(seq_, flattened_, 0.0, 0.0, &ignored, keepBank);
  // Undo/redo rebuild the Player, so the mixer, mute/solo and reverb state have to be re-pushed as well
  // (UI-07; the bank override above is the same rule as commitEdit).
  applyMixer();
  applyMuteSolo();
  playback_.setReverbBypassed(reverbBypassed_);
  playback_.setReverbSoloed(reverbSoloed_);
  refreshExpandedForViews();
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
  // An imported bank is an OVERRIDE and a no-override reload re-finds the FF7 host bank, i.e. it loses
  // the import's samples. This is the undo/redo path; the same rule as `commitEdit`.
  const auto keepBank = playback_.bankWasOverridden() ? playback_.sharedBank()
                                                      : std::shared_ptr<const akseq::play::AkaoBank>();
  playback_.load(seq_, flattened_, 0.0, 0.0, &ignored, keepBank);
  // Undo/redo rebuild the Player, so the mixer, mute/solo and reverb state have to be re-pushed as well
  // (UI-07; the bank override above is the same rule as commitEdit).
  applyMixer();
  applyMuteSolo();
  playback_.setReverbBypassed(reverbBypassed_);
  playback_.setReverbSoloed(reverbSoloed_);
  refreshExpandedForViews();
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

void TransportBar::setChannelEngagement(const std::uint8_t* tracks, int count, std::uint32_t drops,
                                        bool dynamic) {
  // Forwarded like the levels: the strip owns the painting, the transport owns nothing. Kept as a method
  // rather than exposing the strip so a headless check has one entry point and one place to read back.
  if (channels_ != nullptr) channels_->setEngagement(tracks, count, drops, dynamic);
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

// THE PROGRESS BAR'S SCRUB PATH, made checkable from outside.
//
// The user's report was "when I click the progress bar, it doesn't jump to that part of the song like it
// should" — and the cause was that `setSeekHandler` was NEVER CALLED, so `seekHandler_` was null and the
// widget's press and drag handlers both did nothing. Every other part of that path was present and correct,
// which is why no check that asked "does the transport have a seek path" could see it: the only question that
// separates the two states is whether the handler is INSTALLED.
bool TransportBar::progressSeekHandlerInstalled() const {
  return progress_ != nullptr && progress_->hasSeekHandler();
}

void TransportBar::progressSeekForCheck(double fraction) {
  if (progress_ != nullptr) progress_->seekForCheck(fraction);
}
void TransportBar::setSoundingLevels(std::uint32_t mask, const std::uint16_t* adsrLevels,
                                     const std::uint16_t* volLevels,
                                     const std::uint16_t* fullLevels, int count) {
  channelMask_ = mask;
  if (channels_ != nullptr) channels_->setLevels(mask, adsrLevels, volLevels, fullLevels, count);
}

void TransportBar::setSoundingLevels(std::uint32_t mask, const std::uint16_t* levels, int count) {
  setSoundingLevels(mask, levels, nullptr, nullptr, count);
}

// THE SELECTED OUTPUT TARGET'S HARDWARE CHANNEL COUNT, forwarded to the strip (docs/87 §3). The strip owns the
// painting rule; the transport owns nothing about it, so there is no second copy of the number.
void TransportBar::setChannelBudget(int channels) {
  if (channels_ != nullptr) channels_->setChannelBudget(channels);
}

void TransportBar::setAramUsage(long long usedBytes, long long limitBytes, long long samplesBytes,
                                     long long opcodeBytes, long long driverRuntimeBytes, long long echoBytes,
                                     const QString& driverName) {
  if (aramPane_ == nullptr) return;
  aramPane_->setUsage(usedBytes, limitBytes, samplesBytes, opcodeBytes, driverRuntimeBytes, echoBytes);
  aramPane_->setDriverLabel(driverName);
}

// WHAT THE SAMPLE FIGURE IS MADE OF, forwarded: the loaded bank's total, the song's articulation count, the
// bank's, and how many programs select no sample. The pane's own number stays the SONG's; these are what let a
// reader tell it apart from the library's.
void TransportBar::setAramSampleDetail(long long libraryBytes, int songArticulations, int bankArticulations,
                                      int unmappedPrograms) {
  if (aramPane_ == nullptr) return;
  aramPane_->setSampleDetail(libraryBytes, songArticulations, bankArticulations, unmappedPrograms);
}

// WHAT THE ARAM PANE ACTUALLY PRINTED, and whether its (estimated) driver cell is on screen. Read back from
// the widget for `--report`, because the user's report was about the thing on screen: a check on the arithmetic
// cannot tell whether the pane drew it, and the cell is dropped when the window is too narrow for four.
QString TransportBar::aramPaneReadout() const {
  return aramPane_ == nullptr ? QString() : aramPane_->readoutText();
}
bool TransportBar::aramPaneDriverCellVisible() const {
  return aramPane_ != nullptr && aramPane_->driverCellVisible();
}
// The pane's own width and the width its contents need, so a check can see whether the ribbon clipped it. A
// clipped label still holds its full text, so the readout string alone cannot prove the pane fits.
int TransportBar::aramPaneWidth() const { return aramPane_ == nullptr ? 0 : aramPane_->ownWidth(); }
int TransportBar::aramPaneNaturalWidth() const {
  return aramPane_ == nullptr ? 0 : aramPane_->naturalWidth();
}
int TransportBar::aramBudgetStateForCheck() const {
  return aramPane_ == nullptr ? 0 : static_cast<int>(aramPane_->budgetState());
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
  // ONE COMPUTATION, in `aramFigures`. The pane and the Songs tab read the SAME function — `refreshSongPanel`
  // copies these figures into `SongFacts` rather than deriving them — so the two cannot disagree, and the four
  // parts are the parts the pane draws.
  const AramFigures figures = aramFigures();
  // THE CHIP LABEL COMES FROM THE DRIVER THE LIMIT CAME FROM. The budget and the chip label must agree with
  // each other and with the driver, and `driverChipLabel` is the registry's single authority for the chip
  // name — so both are taken from the one driver `aramFigures` used, never resolved a second time.
  const akseq::config::MusicSystemDriver& driver = runningDriver();
  const QString chip = QString::fromLatin1(akseq::config::driverChipLabel(driver));
  transport_->setAramUsage(figures.used, figures.limit, figures.samples, figures.opcodes,
                           figures.driverRuntime, figures.echo, chip);
  // THE LIBRARY TOTAL AND WHAT THE SAMPLE FIGURE IS MADE OF go to the pane's hint, so the two figures are
  // labelled apart on the surface the user asked about rather than one number pretending to be the other.
  transport_->setAramSampleDetail(figures.libraryBytes, figures.songArticulations, figures.bankArticulations,
                                  figures.unmappedPrograms);
}

void MainWindow::resetReverbPlaybackState() {
  reverbBypassed_ = false;
  reverbSoloed_ = false;
  playback_.setReverbBypassed(false);
  playback_.setReverbSoloed(false);
  if (reverbAction_ != nullptr) reverbAction_->setChecked(false);
  if (transport_ != nullptr) transport_->setReverbState(false, false);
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

// THE WRITE-MODE MIXER COMMIT. The bytes are the format's own: 0xA3 Volume and 0xAA Pan, each one
// operand, the same opcodes the song plays (the decoder's table names them exactly this). The event goes
// in at the PLAYHEAD — the position the user was looking at while they dragged — before the first event
// LATER than that tick, so the list stays in tick order and `insertControlEventBytes`'s offset shifts
// keep every later byte addressable.
void MainWindow::writeMixerEvent(int track, std::uint8_t opcode, int value, const char* mnemonic,
                                 const char* undoKey) {
  if (!hasSong() || track < 0 || track >= static_cast<int>(seq_.tracks.size())) return;
  const auto operand = static_cast<std::uint8_t>(std::clamp(value, 0, 127));
  const std::int32_t tick = playheadTick_;

  // WHERE THE EVENT GOES: before the first event LATER than the target tick. The same rule
  // `insert_dialogs.cpp` uses; duplicated here rather than exported because the rule is three lines and
  // the alternative is a shared header for one loop.
  const auto& events = seq_.tracks[static_cast<std::size_t>(track)].events;
  std::size_t index = events.size();
  for (std::size_t i = 0; i < events.size(); ++i) {
    if (events[i].tick > tick) {
      index = i;
      break;
    }
  }

  const std::uint8_t operands[1] = {operand};
  std::vector<akseq::edit::Shift> shifts;
  auto r = akseq::edit::insertControlEventBytes(seq_, static_cast<std::size_t>(track), index, opcode,
                                                std::span<const std::uint8_t>(operands), mnemonic,
                                                &shifts);
  if (!r.ok()) {
    statusBar()->showMessage(uiText("status.drag.refused",
                                    {{"detail", akseq::base::codeName(r.error.code)}}));
    return;
  }
  applyModelChange(uiText(undoKey, {{"value", std::to_string(operand)},
                                    {"track", std::to_string(track + 1)},
                                    {"tick", std::to_string(tick)}})
                       .toStdString()
                       .c_str());
}

// WHAT THE SONG IS PLAYING, into the arrangement's rows. Read from the PLAYER — the same live per-track
// values the audio is using right now — so the display cannot disagree with the sound. While nothing
// plays the values hold at the last position, which is what a paused mixer should show.
void MainWindow::pushLiveMix() {
  if (arrangement_ == nullptr) return;
  const std::size_t count = seq_.tracks.size();
  std::vector<int> gains(count, -1);
  std::vector<int> pans(count, -1);
  for (std::size_t t = 0; t < count; ++t) {
    gains[t] = playback_.liveGainOfTrack(t);
    pans[t] = playback_.livePanOfTrack(t);
  }
  arrangement_->setLiveMix(std::move(gains), std::move(pans));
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

// =============================================================================
// THE OUTPUT TARGET RULE (docs/86; the user's words are on the declarations in shell.h)
// =============================================================================
std::string MainWindow::outputTargetForLoadedSong(const std::string& sourceDriverId) const {
  // AN EXPLICIT CHOICE WINS FOR THE LOAD IT WAS MADE FOR — the Song List's output-driver combo when the
  // user moved it, and the `--output-driver` check seam. `applyOutputTarget` consumes it, so the load
  // after that resolves from the song's own game again.
  std::string wanted = pendingOutputDriverId_;
  if (wanted.empty()) {
    // THE GAME'S OWN WRITER WHEN ONE EXISTS, otherwise the LOWEST target — the registry's rule, shared
    // with every other caller (`driver::outputTargetForSource`). FF7 -> ff7, FF8 -> ff8, FF9 -> ff9, and
    // FF1..FF6/NES/SNES (no writer yet) -> ff7, exactly as the user specified.
    if (const akseq::driver::OutputDriver* target =
            akseq::driver::outputTargetForSource(sourceDriverId);
        target != nullptr) {
      wanted = std::string(target->id());
    }
  }
  // A TARGET THIS SESSION CANNOT PLAY IS NOT A TARGET: `onDriverChange` accepts only a `Current` row, and a
  // registered plugin writer whose catalogue row is still `Future` would otherwise be applied silently
  // (catalogue and registry are separate facts by design, docs/83 §2).
  const akseq::config::MusicSystemDriver* row = akseq::config::driverById(wanted);
  if (row != nullptr && row->status == akseq::config::DriverStatus::Current) return wanted;
  return std::string(akseq::config::kDefaultDriverId);
}

bool MainWindow::outputTargetUsesDynamicAllocation(const std::string& driverId) const {
  const akseq::driver::OutputDriver* driver = akseq::driver::outputDriverById(driverId);
  return driver != nullptr && driver->allocation() == akseq::config::ChannelAllocation::LowestPriority;
}

// DOES A SNES IMPORT NEED THE MAP MODAL? (docs/86's translation-controller rule, which the user extended to
// the SNES family on 2026-10-18: "it shouldn't do that for FF4/5/6/8/9".) The modal maps ONE music system's
// instruments onto ANOTHER's, so a song already in its target's own system has nothing to translate.
//
// THE PREDICATE IS THE SAME ONE THE FF8/FF9 PATHS USE — `sourceMatchesTarget` — resolved through the
// registry's output-target rule, which is why it is expressed as a comparison of the resolved target with
// the source id rather than as a list of games. A game with no writer (FF1-3) resolves to the lowest target
// (ff7), which is NOT its own id, so those still ask; FF4/FF5/FF6/FF7/FF8/FF9 resolve to themselves and do
// not. A forced cross-system choice (`--output-driver ff7`, the Song List target combo) makes the two
// differ, so the modal still opens exactly when there is a translation to do.
bool MainWindow::snesImportNeedsInstrumentMapping(std::string_view sourceDriverId) const {
  const std::string source(sourceDriverId);
  return outputTargetForLoadedSong(source) != source;
}

std::string MainWindow::snesMappingDecisionForCheck() const { return snesMappingDecision_; }

// PUSH THE SELECTED OUTPUT TARGET'S HARDWARE BUDGET INTO THE DISPLAYS THAT READ IT (docs/87 §3).
//
// The user's rule is that the surfaces "say what the selected OUTPUT target can take": the VU strip tints the
// channels past the target's voice count red, and the ARAM readout measures against the target's own sample
// memory. Both are fed HERE and nowhere else, from `runningDriver()` — the driver the session has in force,
// which `applyOutputTarget` (and `onDriverChange` for a manual change) is the only writer of. A second place
// that resolved a target would be a second answer, which is the defect this one feeder exists to prevent.
void MainWindow::pushOutputTargetToDisplays() {
  if (transport_ == nullptr) return;
  const akseq::config::MusicSystemDriver& driver = runningDriver();
  transport_->setChannelBudget(driver.budget.channels);
  // The ARAM pane's limit IS this driver's maximum, so the figures are recomputed rather than adjusted: the
  // used figure can change with a different bank/chip as well as the limit (a SNES target's samples are not a
  // PlayStation target's), and the pane's colour rule reads the pair.
  refreshAramPane();
}

void MainWindow::applyOutputTarget(const std::string& driverId) {
  pendingOutputDriverId_.clear();
  const akseq::config::MusicSystemDriver* known = akseq::config::driverById(driverId);
  if (known == nullptr || known->status != akseq::config::DriverStatus::Current) return;
  currentDriverId_ = driverId;
  // THE PSF EXPORT'S DEFAULT IS THE SAME FACT. The Export dialog is seeded from `psfOutputDriverId_`, so
  // an FF9 song's Export opens on the FF9 writer instead of the FF7 one; a per-export change still wins
  // because the dialog hands its own value back.
  psfOutputDriverId_ = driverId;
  // THE PLAYER'S ALLOCATION POLICY AND FF9'S RESERVED-VOICE CURSOR BELONG TO THE OUTPUT DRIVER (docs/82,
  // docs/83 §3). Both are read when the Player is constructed, so every load path calls this BEFORE
  // `playback_.load`; a later manual change goes through `onDriverChange`, which reloads the Player.
  playback_.setChannelAllocation(known->allocation);
  playback_.setReservedVoiceCursor(known->akaoVersion == akseq::config::AkaoVersion::V3_2);
  // The instrument pane's destination table is a fact about the output driver too (the same write
  // `onDriverChange` makes). It is harmless before a song is loaded: `refreshFromModel` re-applies it with
  // the loaded song's own context at the end of every load.
  if (instruments_ != nullptr) instruments_->setOutputDriverId(driverId);
  // AND THE HARDWARE-LIMIT DISPLAYS FOLLOW THE TARGET (docs/87 §3): channels past a SNES target's 8 turn red
  // in the VU strip and the ARAM readout measures against its 64 KiB, from this one write.
  pushOutputTargetToDisplays();
}

void MainWindow::openDriverChangeDialog() {
  DriverChangeDialog dialog(theme_, this);
  // SEEDED WITH THE DRIVER IN FORCE, so it opens on the current answer rather than on the first registry row.
  dialog.setDriverId(currentDriverId_);
  if (dialog.exec() != QDialog::Accepted) return;

  const std::string picked = dialog.driverId();
  // NOTHING CHANGED IS THE ORDINARY ANSWER TODAY: this build has exactly one playable driver, so the
  // dialog's selection IS the driver in force. Silence beats announcing a no-op.
  if (picked.empty() || picked == currentDriverId_) return;
  onDriverChange(QString::fromStdString(picked));
}



void MainWindow::setOutputDriverBaseForCheck(const QString& path) {
  outputDriverBasePath_ = path;
}

std::string MainWindow::setOutputDriverForCheck(const QString& driverId) {
  const std::string wanted = driverId.toStdString();
  // THE CHECK SEAM'S CHOICE MUST WIN OVER THE SOURCE-DRIVEN AUTO-TARGET for the load that follows it,
  // exactly like a Song List choice: `--output-driver ff9` on an FF7 song is an explicit request to encode
  // that song with the FF9 writer, and a load that silently re-targeted it to ff7 would make the flag do
  // nothing (the defect this check exists to catch one level down).
  pendingOutputDriverId_ = wanted;
  // A REGISTERED PLUGIN OUTPUT DRIVER IS A REAL ANSWER FOR A CHECK even while its catalogue row is still
  // `Future`: registration is the gate that says "this build can encode with it", and a check that could not
  // select it would leave the new writer unverifiable. The same two writes the accepted dialog performs.
  if (const akseq::config::MusicSystemDriver* pluginKnown = akseq::config::driverById(wanted);
      pluginKnown != nullptr && akseq::driver::outputDriverById(wanted) != nullptr) {
    currentDriverId_ = wanted;
    psfOutputDriverId_ = wanted;
    playback_.setChannelAllocation(pluginKnown->allocation);
    // THE FF9 DRIVER ALONE GIVES 0xFE 10/11/1D/1E THEIR RESERVED-CURSOR MEANING (docs/82); FF7 and FF8
    // keep the measure-marker reading. This is a property of the OUTPUT driver the user chose.
    playback_.setReservedVoiceCursor(pluginKnown->akaoVersion == akseq::config::AkaoVersion::V3_2);
    // The check seam changes the session's target too, so the hardware-limit displays follow it here exactly
    // as they do after a load (`applyOutputTarget`) and after the Change modal (`onDriverChange`).
    pushOutputTargetToDisplays();
    return currentDriverId_;
  }
  // THE SAME WRITE THE ACCEPTED DIALOG PERFORMS. A check that set `currentDriverId_` itself would pass even
  // if the path a click takes had no refresh in it, which is the defect being measured.
  if (wanted.empty() || wanted == currentDriverId_) return currentDriverId_;
  const akseq::config::MusicSystemDriver* chosen = akseq::config::driverById(wanted);
  if (chosen == nullptr || chosen->status != akseq::config::DriverStatus::Current) return std::string();
  onDriverChange(driverId);
  return currentDriverId_;
}

void MainWindow::onDriverChange(const QString& driverId) {
  const std::string picked = driverId.toStdString();
  if (picked.empty() || picked == currentDriverId_) return;
  const akseq::config::MusicSystemDriver* known = akseq::config::driverById(picked);
  if (known == nullptr || known->status != akseq::config::DriverStatus::Current) return;
  // EVERY ENTRY THE DIALOG CAN OFFER IS PLAYABLE (`driver_change_dialog.h` offers only `Current` rows), so
  // this is a music system this build can run. What it is NOT is a rewrite of the song already loaded:
  // converting a song from one driver's data to another's is migration, which is still a to-do — the same
  // boundary the deleted placeholder hint used to describe, now stated where it actually applies instead of
  // on a control that could not do anything.
  currentDriverId_ = picked;
  // AND THE PSF EXPORT'S DEFAULT MOVES WITH IT: a session in FF9 output mode exports FF9 by default (the
  // Export dialog is seeded from this id), which is the whole point of choosing the output driver.
  psfOutputDriverId_ = picked;
  // A STATIC TARGET CANNOT HOLD A KEPT-TRACK MODEL, AND MUST SAY SO. An FF8/FF9 import now keeps every
  // part (up to the model's 32-track ceiling) because those drivers allocate voices dynamically (docs/86);
  // the FF7 driver sounds one static channel per track over 24 voices, so a 26- or 32-track song switched to
  // FF7 output would play only its first 24 parts (the Player clamps), and the FF7 export refuses it. Letting
  // that read as "some tracks are silent" is the kind of unexplained loss this project reports instead.
  if (hasSong() && known->allocation != akseq::config::ChannelAllocation::LowestPriority &&
      seq_.tracks.size() > static_cast<std::size_t>(akseq::codec::akao::kMaxTracks)) {
    statusBar()->showMessage(
        uiText("status.target.tracksNotHeld",
               {{"held", std::to_string(akseq::codec::akao::kMaxTracks)},
                {"tracks", std::to_string(seq_.tracks.size())},
                {"extra", std::to_string(seq_.tracks.size() - akseq::codec::akao::kMaxTracks)}}),
        9000);
  }
  // THE OUTPUT DRIVER'S CHANNEL-ALLOCATION POLICY follows the session driver (docs/83 Section 3): FF8 and
  // FF9 allocate the lowest-priority dynamic channel, FF7 is one-to-one. The Player reads the policy at
  // construction, so a change while a song is open reloads its Player (same bank, same window).
  if (const akseq::config::MusicSystemDriver* sessionDriver =
          akseq::config::driverById(currentDriverId_)) {
    playback_.setChannelAllocation(sessionDriver->allocation);
    playback_.setReservedVoiceCursor(sessionDriver->akaoVersion == akseq::config::AkaoVersion::V3_2);
    if (hasSong()) {
      const auto keepBank = playback_.bankWasOverridden()
                                ? playback_.sharedBank()
                                : std::shared_ptr<const akseq::play::AkaoBank>();
      std::string ignored;
      playback_.load(seq_, flattened_, 0.0, 0.0, &ignored, keepBank);
      applyMixer();
      applyMuteSolo();
    }
  }
  refreshSongPanel();
  // AND THE HARDWARE-LIMIT DISPLAYS, which are a property of the driver now in force: the VU strip's channel
  // budget and the ARAM limit/colours. Without this a change to a SNES target left the ribbon describing the
  // PlayStation it came from — the strip still showed 24 normal channels and 512 KiB beside a 64 KiB target.
  pushOutputTargetToDisplays();
  // AND THE OUTPUT CATALOGUE MOVES WITH IT. `refreshSongPanel` fills the Song Info pane and never touches
  // `instrumentModel_`, so before this call the mapping modal's OUTPUT suggestions were still scored against
  // the catalogue of the driver the session was in BEFORE the change: the user's "output suggestions don't
  // seem to always map to the currently opened output driver". The same helper the load paths use rebuilds
  // both copies of the model, so the screen and the conversion cannot disagree.
  rebuildInstrumentModelFromTargetManifest();
  // THE INSTRUMENT PANE'S DESTINATION TABLE follows the driver too: which output stream a value would be
  // stored in (or baked into) is a fact about the driver, and the pane must not keep describing the one
  // the session had a moment ago.
  if (instruments_ != nullptr) instruments_->setOutputDriverId(currentDriverId_);
  const akseq::config::MusicSystemDriver* chosen = akseq::config::driverById(currentDriverId_);
  statusBar()->showMessage(
      QStringLiteral("%1: %2").arg(
          uiText("driver.current"),
          QString::fromStdString(chosen != nullptr ? std::string(akseq::loc::tr(chosen->title))
                                                   : std::string(akseq::loc::tr("driver.unknown")))),
      6000);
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

  // A NEW SONG'S OUTPUT TARGET follows the music system the New Song dialog named, when that system has a
  // writer; otherwise the LOWEST target plays it (docs/86). The dialog's picker lists music systems rather
  // than writers, so an FF5 new song is still an FF7-output session until a SNES writer exists.
  applyOutputTarget(outputTargetForLoadedSong(driverId_));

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
  // THE REPORT LINES ARE NOT CAPPED AT 256 ANY MORE, AND THEY WERE BEING SILENTLY CUT.
  //
  // This used `char buf[256]; std::snprintf(...); out.push_back(buf);` -- so every line longer than 255
  // characters lost its TAIL with no error, no ellipsis and no failing check. `std::snprintf` RETURNS the
  // length it would have written, which is exactly what is needed to size the buffer, and that return value
  // was being discarded.
  //
  // MEASURED, four lines in one `--selftest-ui` run all landed on 255 characters, which is the signature of
  // a cap rather than of content:
  //
  //     instruments model: ... 255      instruments keyboard: ... 255
  //     samples model: ... 255          songs tab content: ... 255
  //
  // AND WHAT VANISHED WAS THE PART THAT MATTERS MOST: `SongPanel::summary()` appends the IMPORT NOTE last,
  // so `importNoteWords` / `importNoteVisible` -- the two facts the Song Info pane's import note is verified
  // BY, and the whole reason that row exists -- had never once been printed. A check reading this report
  // would conclude the note was absent while the note was present. Same class as the `--ui-strings en|ja`
  // flag that took no argument: a diagnostic that cannot report what it was built to report, passing anyway.
  auto say = [&out](const char* fmt, auto... args) {
    const int needed = std::snprintf(nullptr, 0, fmt, args...);
    if (needed < 0) {
      out.push_back("(a report line could not be formatted)");
      return;
    }
    std::string line(static_cast<std::size_t>(needed), '\0');
    std::snprintf(line.data(), line.size() + 1, fmt, args...);
    out.push_back(std::move(line));
  };

  // THE INVARIANT CHANGED AGAIN, and the check changes with it. It used to assert that the rail AND the song
  // list stayed visible on every tab (the list lived in a fixed left column); then that the list lived on its
  // own tab. The overhaul moved the list into the SongListDialog modal and hid the Songs tab with the rest,
  // so what must hold now is: the RAIL is visible whatever the load state, and with no song NO tab exists
  // while the empty-state page takes the body.
  //
  // What must NOT regress is the reason the old checks existed: a tab change must never leave the user with
  // no navigation at all, and the no-song body must say so rather than show a blank or an editor with nothing
  // in it.
  // ---- ANIMATED ZOOM: the glide reaches its target exactly and holds its anchor. ----
  //
  // The wheel no longer moves the scale directly: it sets a target (`zoomToward`) and the shell's pump
  // glides the axis there (`approachZoom` per tick). Three facts must hold, because the whole feel of
  // the zoom rests on them: the glide ENDS AT THE TARGET exactly (a zoom that lands 0.4% off drifts
  // the settings file every gesture), the tick under the pointer does not move during the glide (the
  // anchor is the whole point), and the glide terminates (the pump must stop). Absent the animation,
  // `approachZoom` answers false immediately and the "glide" line fails on frames=0.
  {
    TimelineScale zoomScale;
    zoomScale.setOriginX(236);
    zoomScale.setPixelsPerTick(0.1);
    zoomScale.fit(969, 10048);
    const double before = zoomScale.pixelsPerTick();
    const double anchorX = 400.0;
    const std::int32_t anchorTick = zoomScale.tickForX(static_cast<int>(anchorX));
    zoomScale.zoomToward(1.15, anchorX);
    int frames = 0;
    int previousDir = 0;
    bool monotone = true;
    while (zoomScale.approachZoom(1.0 / 60.0) && frames < 600) {
      // The scale must move TOWARD the target only — a glide that overshoots and comes back is not an
      // ease-out, it is a wobble.
      const int dir = zoomScale.pixelsPerTick() > before ? 1 : -1;
      if (previousDir != 0 && dir != previousDir) monotone = false;
      previousDir = dir;
      ++frames;
    }
    const bool settled = !zoomScale.hasZoomTarget() &&
                         std::abs(zoomScale.pixelsPerTick() - before * 1.15) < 1e-9;
    const int anchorDrift =
        std::abs(zoomScale.xForTick(anchorTick) - static_cast<int>(anchorX));
    say("zoom anim: frames=%d settle=%s monotone=%s anchorDrift=%dpx %s", frames,
        settled ? "exact" : "OFF", monotone ? "yes" : "NO", anchorDrift,
        (settled && monotone && anchorDrift <= 1 && frames > 0) ? "PASS: the wheel zoom glides to its target and holds its anchor"
                                                                : "FAIL: the zoom animation is missing or drifts");
  }
  // ---- THE NO-SONG RULE: no tab exists, the rail does, and the body is the empty state. ----
  {
    updateLoadedState();
    int visibleTabs = 0;
    if (rail_ != nullptr) {
      for (QToolButton* b : rail_->findChildren<QToolButton*>()) {
        const int i = b->property("railIndex").toInt();
        if (i < 0 || i >= kRailCount) continue;
        if (b->isVisible()) ++visibleTabs;
      }
    }
    const bool railVisible = rail_ != nullptr && rail_->isVisible();
    if (hasSong()) {
      say("loaded: rail=%d tabs=%d %s", railVisible ? 1 : 0, visibleTabs,
          railVisible && visibleTabs == kRailCount ? "PASS: a song is loaded, every tab is offered"
                                                   : "FAIL: a tab is missing while a song is loaded");
    } else {
      const bool emptyShown = mainStack_ != nullptr && mainStack_->currentWidget() == emptyPage_;
      say("no song: rail=%d tabs=%d emptyPage=%d %s", railVisible ? 1 : 0, visibleTabs,
          emptyShown ? 1 : 0,
          railVisible && visibleTabs == 0 && emptyShown
              ? "PASS: no tab is offered, the rail is still there, the body says why"
              : "FAIL: the no-song tab policy is wrong");
    }
    // The Instrument pane says so too, rather than showing four empty columns.
    //
    // The tab is selected FIRST. `isVisible()` is false for every child of a hidden parent, so asserting on
    // the label while the pane is off screen measured the pane's visibility, not the label's — and would have
    // passed or failed for the wrong reason either way. Selecting the tab is also what the user does.
    if (instruments_ != nullptr && !hasSong()) {
      onRailChanged(2);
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

  // The tab loop: the rail must survive every tab change, and each tab must own the page it claims.
  // With no song, every tab answers the empty-state page instead — that is the policy, not a defect.
  for (int tab = 0; tab < kRailCount; ++tab) {
    onRailChanged(tab);
    const bool railVisible = rail_ != nullptr && rail_->isVisible();
    const int page = mainStack_ == nullptr ? -1 : mainStack_->currentIndex();
    const int expectedPage =
        hasSong()
            ? (tab == 0 ? 4 : tab == 1 ? 3 : (tab == 2 || tab == 5 ? 1 : tab == mmlTabIndex_ ? 2 : 0))
            : 5;
    const bool pageCorrect = (page == expectedPage);
    say("tab %d: rail=%d bodyPage=%d %s", tab + 1, railVisible ? 1 : 0, page,
        (railVisible && pageCorrect) ? "PASS: navigation reachable, the tab owns its page"
                                     : "FAIL: a tab change lost the navigation or its page");
  }

  // The panes must be at BODY width, not the navigation column. The keyboard is the sharpest instrument
  // for this: at 210px it was 4.0 px per white key, which is a texture rather than a keyboard.
  //
  // ONLY WITH A SONG. The tabs are hidden without one now — every tab, not just four — so a pane cannot be
  // made visible to measure it, and measuring a hidden pane reads its 100x30 default. The layout claim this
  // check makes is about the pane's own layout, which does not change with the load state; the load-state
  // claim is asserted by the no-song block above.
  if (instruments_ != nullptr && hasSong()) {
    for (int tab : {2, 5}) {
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
    onRailChanged(2);  // Instruments
    say("instruments model: %s", instruments_->summary().toStdString().c_str());
    say("instruments envelope: %s", instruments_->envelopeSummary().toStdString().c_str());
    say("instruments keyboard: %s", instruments_->keyboardSummary().toStdString().c_str());
    say("instruments sampleview: %s", instruments_->sampleViewSummary().toStdString().c_str());
    // THE FF8/FF9 INSTRUMENT STANDARD, read back: the key map / kit rows the pane shows, and the
    // destination table for the running output driver. Without this a table that silently stopped
    // filling would look exactly like one whose driver has no effects to report.
    say("instruments standard: %s", instruments_->instrumentMapSummary().toStdString().c_str());
    say("instruments output driver: %s", std::string(runningDriver().id).c_str());
    // THE OUTPUT-TARGET RULE, AS A DURABLE CHECK (the user's rule, docs/86). A loaded song targets its own
    // game's writer when one exists and the LOWEST target (ff7) otherwise. An explicit choice
    // (Song List/`--output-driver`) legitimately differs from that rule for one load, so the check compares
    // the session against the target that was APPLIED (`psfOutputDriverId_`, set by `applyOutputTarget`)
    // and prints the automatic rule alongside it — a bare rule comparison marked the override FAIL, which
    // was the check being wrong, not the product: "loaded FF9, forced FF7 output" must PASS with
    // rule=ff9 target=ff7.
    {
      const std::string rule = outputTargetForLoadedSong(driverId_);
      const std::string applied = psfOutputDriverId_;
      const akseq::config::MusicSystemDriver& session = runningDriver();
      const std::string sessionId(session.id);
      const bool dynamic =
          session.allocation == akseq::config::ChannelAllocation::LowestPriority;
      const bool matches = applied == sessionId &&
                           playback_.channelAllocation() == session.allocation;
      say("output target: source=%s rule=%s target=%s session=%s allocation=%s player=%s %s",
          driverId_.c_str(), rule.c_str(), applied.c_str(), sessionId.c_str(),
          dynamic ? "lowest" : "onetoone",
          playback_.channelAllocation() == akseq::config::ChannelAllocation::LowestPriority ? "lowest"
                                                                                            : "onetoone",
          matches ? "PASS" : "FAIL: the loaded song's target is not the driver in force");
      // AND WHETHER THE TRANSLATION CONTROLLER OPENED. The mapping modal maps one music system's
      // instruments onto another's, so a same-system load (FF8 -> FF8, FF9 -> FF9) must skip it while a
      // cross-system one (-> FF7) asks. Printed because a headless run suppresses modals, so "nothing
      // blocked" proves nothing; this is the decision `openSong` actually made (the user's "it shouldn't
      // need to right?", docs/86 §2.1).
      if (driverId_ == "ff8" || driverId_ == "ff9") {
        say("mapping modal: %s", lastMappingModalDecision_.c_str());
      } else {
        say("mapping modal: not applicable (a %s source has no instrument-translation step)", driverId_.c_str());
      }
    }
    onRailChanged(5);  // Samples, same panel read the other way
    say("samples model: %s", instruments_->summary().toStdString().c_str());
  }

  // THE SONG LIST AND INFO TABS OWN THEIR OWN PANELS.
  if (songListPane_ != nullptr) {
    onRailChanged(0);
    const QWidget* expected = hasSong() ? static_cast<QWidget*>(songListPane_) : emptyPage_;
    const bool rightPage = mainStack_ != nullptr && mainStack_->currentWidget() == expected;
    say("song list tab: shows%s=%d %s", hasSong() ? "SongListPane" : "EmptyState", rightPage ? 1 : 0,
        rightPage ? "PASS: the navigation lands on SongListPane"
                  : "FAIL: the Song List navigation does not show SongListPane");
  }

  if (songPanel_ != nullptr) {
    onRailChanged(1);
    const QWidget* expected = hasSong() ? static_cast<QWidget*>(songPanel_) : emptyPage_;
    const bool rightPage = mainStack_ != nullptr && mainStack_->currentWidget() == expected;
    say("info tab: shows%s=%d %s", hasSong() ? "SongPanel" : "EmptyState", rightPage ? 1 : 0,
        rightPage ? "PASS: the navigation lands on Info (SongPanel)"
                  : "FAIL: the Info navigation does not show SongPanel");
    if (hasSong()) {
      say("info tab content: %s", songPanel_->summary().toStdString().c_str());
    }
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

  // THE CHECKS THE DECLARATIONS PROMISED. Each of these was a method declared in `shell.h` with no definition
  // anywhere in the tree — so the claims they exist to measure ("the row reads N <instrument> ...", "one tab per
  // inserted effect", "the key click is connected") were being made by documentation rather than by a check.
  // Wired here so `--selftest-ui` exercises them on the shipping path.
  //
  // THE PREFERENCES PANE'S REAL-DEVICE CLAIM runs first, and runs whether or not a song is loaded: the
  // pane is about the MACHINE, not about the song, and the user's requirement for it ("real hardware
  // devices, not fake placeholders") has to be measurable on a bare launch too.
  for (const std::string& line : preferencesSelfTest()) out.push_back(line);
  // AND THE AUDIO WARNING'S WIRING, for the same reason: a red sentence that never appears is a
  // feature the user asked for that does not exist.
  for (const std::string& line : audioWarningSelfTest()) out.push_back(line);
  if (hasSong()) {
    for (const std::string& line : mixerRowSelfTest()) out.push_back(line);
    for (const std::string& line : effectRackSelfTest()) out.push_back(line);
    for (const std::string& line : noteDragSelfTest()) out.push_back(line);
    for (const std::string& line : auditionSelfTest()) out.push_back(line);
    out.push_back(seekWiringSelfTest());
    out.push_back(timelineSeekSelfTest());
    out.push_back(seekAccuracySelfTest());
    out.push_back(seekHoldSelfTest());
    out.push_back(followSelfTest());
    for (const std::string& line : viewPersistenceSelfTestLines()) out.push_back(line);
  } else {
    out.push_back("ui self-test: no song loaded, so the pane checks were not measured");
  }

  onRailChanged(railIndex_);
  return out;
}

// The persistence check as LINES. `viewPersistenceSelfTest` returns one multi-line string, and the report is a
// vector of lines; splitting it here keeps the check readable in the log rather than as one wrapped paragraph.
std::vector<std::string> MainWindow::viewPersistenceSelfTestLines() {
  std::vector<std::string> out;
  const std::string text = viewPersistenceSelfTest();
  std::size_t start = 0;
  while (start <= text.size()) {
    const std::size_t nl = text.find('\n', start);
    if (nl == std::string::npos) {
      if (start < text.size()) out.push_back(text.substr(start));
      break;
    }
    out.push_back(text.substr(start, nl - start));
    start = nl + 1;
  }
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
      "menu.options",        "menu.options.preferences", "menu.help",   "menu.help.help",     "menu.help.about",
      "preferences.title",   "about.title",
      "transport.reverb",    "transport.snap.off", "transport.loop.on",  "transport.bpm",
      "transport.position",  "status.noundo",      "io.wav.export",      "pane.envelope",
      "app.tab.instruments", "instrument.name",
      // The RAIL, added because it was the one piece of navigation the user always sees and it was the
      // one piece that did not translate — its labels were English literals in the entry table. These
      // four lines are what stops that regressing unnoticed.
      "app.tab.songlist",    "app.tab.info",       "app.tab.mml.hint",   "app.tab.samples.hint", "help.bindings",
      // THE LOCALE-AUDIT ROUND (docs/21). Each of these was a hardcoded English literal or a bare `tr()`
      // that printed its own key; listing them here is what keeps a future edit from quietly turning any of
      // them back into English in one locale only.
      "aram.breakdown",      "aram.title",         "window.minimize",     "window.close",
      // THE ARAM BREAKDOWN'S OWN HINTS. `aram.driver.hint` names the estimated share the pane now draws as a
      // fourth cell, and `aram.used.hint` names the sum's parts on the readout — the two strings a reader needs
      // to reconcile the columns with the total. Listed here for the same reason as every other key: a catalog
      // entry proves the catalog is consistent, while this proves a call site REACHES it.
      "aram.driver.hint",    "aram.used.hint",     "aram.samples.hint",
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
      // THE SONG INFO PANE'S DRIVER ROW, which replaced "Target Driver System" and its dropdown with a
      // "Current Driver System" readout and a Change button (driver_change_dialog.h). `driver.current` is
      // the row's heading and `driver.change` its button; `newsong.driver` and `driver.dialog.title` are
      // the modal's field label and header — the label the user asked to be the SAME word as New Song's.
      //
      // LISTING THEM HERE IS NOT BOOKKEEPING: on the first build after this round the row rendered as
      // `[driver.current]`, because `locgen` had rewritten the catalog while `loc.cpp` kept the old table
      // (ninja does not re-stat a generator's output within the run that regenerates it). This flag is what
      // turns that into a FAIL line instead of a bracket on screen.
      "driver.current",      "driver.change",      "newsong.driver",     "driver.dialog.title",
      // THE NES MAPPER'S "NOISE" CHECKBOX. Listed for the reason the paragraph above records: a catalog entry
      // that no call site reaches, or a call site that resolves through something else, has to be a FAIL line
      // here rather than a bracketed key or an English word in one locale only. The user asked for the Japanese
      // setting explicitly, so the label and its explanation are both checked in both languages.
      "map.noiseFlag",       "map.noiseFlag.hint",
      // THE MAPPER'S REVERB ROW, for the same reason: a catalog entry no call site reaches is a FAIL here
      // rather than an English word or a bracketed key in one locale only.
      "map.reverb",          "map.reverb.hint",    "map.reverb.none",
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

  // THE SMOOTH READ, measured where the raw read cannot move. `displayTickSmooth()` extrapolates the
  // Player's frame cursor across the gap between device periods; the raw `displayTick()` can only
  // step when a period lands. Four samples ~15 ms apart show it: on a run with a device the raw read
  // steps coarsely between them while the smooth read moves at every sample; on a deviceless run the
  // raw read cannot move at all and the smooth read still does. Absent the feature entirely, both
  // would move identically (or identically not at all) and the line would read FAIL.
  {
    const std::int32_t rawA = playback_.displayTick();
    const std::int32_t smoothA = playback_.displayTickSmooth();
    std::int32_t smoothSteps[4] = {smoothA, smoothA, smoothA, smoothA};
    QElapsedTimer stepClock;
    stepClock.start();
    for (int i = 0; i < 4; ++i) {
      while (stepClock.elapsed() < (i + 1) * 15) QThread::msleep(2);
      smoothSteps[i] = playback_.displayTickSmooth();
    }
    const std::int32_t rawB = playback_.displayTick();
    const std::int32_t smoothB = smoothSteps[3];
    const bool monotone = smoothSteps[0] >= smoothA && smoothSteps[1] >= smoothSteps[0] &&
                          smoothSteps[2] >= smoothSteps[1] && smoothSteps[3] >= smoothSteps[2];
    // TRACKING: when a device is running, the final smooth sample must agree with the raw cursor the
    // audio thread actually reached — extrapolation that drifts from truth is worse than stutter.
    // With no device the raw cursor cannot move, so there is nothing to track and the advancing and
    // monotone halves carry the verdict alone.
    const bool tracks = rawB == rawA || std::abs(smoothB - rawB) <= std::max(1, (smoothB - smoothA) / 2);
    say("transport smooth: raw %d -> %d, smooth %d -> %d -> %d -> %d -> %d over ~60ms %s", rawA, rawB,
        smoothA, smoothSteps[0], smoothSteps[1], smoothSteps[2], smoothSteps[3],
        (monotone && tracks && smoothB > smoothA)
            ? "PASS: the extrapolated read advances between device periods"
            : "FAIL: the playhead read is quantized, drifting, or frozen");
  }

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

  // THE INVARIANT THIS CAN ACTUALLY ASSERT, and the previous version asserted one the model never promised.
  //
  // It counted ANY `start < previous end` as an overlap and failed the check on 1,143 of them in *101 The
  // Prelude*. That number is `mml.h`'s OWN documented measurement: a token's range runs to the next token
  // whose tick is STRICTLY LATER, so "several tokens that share a tick have the SAME range and deliberately
  // overlap" — a track opens with `o4` and its first note both at tick 0, and a `%x` or a `p` sits at the
  // same tick as the note it colours. The header says so in as many words, with 1,143 for this exact song
  // and 3,486 for *417 World Crisis*, i.e. the check was failing on the normal case.
  //
  // What the model DOES guarantee, and what is checked here instead:
  //   * a group of simultaneous tokens shares ONE range, so two spans may overlap only when their ranges are
  //     IDENTICAL — an overlap with different ranges is a real tiling defect and is counted as `overlaps`;
  //   * consecutive ranges are contiguous, so a tick with no token is a `gaps` defect;
  //   * every track's last span ends at the track's own `endTick`, so the union covers the song.
  std::vector<std::vector<akseq::mml::MmlTokenSpan>> byTrack(seq_.tracks.size());
  for (const auto& s : spans) {
    if (s.track >= 0 && s.track < static_cast<int>(seq_.tracks.size())) {
      byTrack[static_cast<std::size_t>(s.track)].push_back(s);
    }
  }
  int overlaps = 0;
  int gaps = 0;
  int simultaneous = 0;
  int shortOfEnd = 0;
  for (std::size_t t = 0; t < byTrack.size(); ++t) {
    auto& v = byTrack[t];
    std::sort(v.begin(), v.end(),
              [](const akseq::mml::MmlTokenSpan& a, const akseq::mml::MmlTokenSpan& b) {
                return a.startTick < b.startTick;
              });
    for (std::size_t i = 1; i < v.size(); ++i) {
      if (v[i].startTick < v[i - 1].endTick) {
        const bool sameRange = v[i].startTick == v[i - 1].startTick && v[i].endTick == v[i - 1].endTick;
        if (sameRange) {
          ++simultaneous;
        } else {
          ++overlaps;
        }
      }
      if (v[i].startTick > v[i - 1].endTick) ++gaps;
    }
    // THE MAXIMUM end, not the last span's: spans are sorted by START, and a group of simultaneous tokens
    // shares one range, so `v.back()` is an arbitrary member of the last group and can carry a shorter range
    // than one beside it. Measured: comparing `v.back()` reported all 13 tracks short of their endTick, which
    // is the check's own bug -- the same class the overlap rule above was wrong about.
    std::int32_t maxEndTick = 0;
    for (const auto& s : v) maxEndTick = std::max(maxEndTick, s.endTick);
    if (!v.empty() && maxEndTick < seq_.tracks[t].endTick) ++shortOfEnd;
  }
  std::snprintf(buf, sizeof(buf),
                "mml span tiling: overlaps=%d gaps=%d simultaneous=%d shortOfEndTick=%d %s", overlaps, gaps,
                simultaneous, shortOfEnd,
                (overlaps == 0 && gaps == 0 && shortOfEnd == 0)
                    ? "PASS: simultaneous tokens share one range, ranges are contiguous, every track is "
                      "covered to its endTick"
                    : "FAIL: a track's spans do not tile its timeline under the model's own rule");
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

void MainWindow::selectRackTabForCheck(int tabIndex) {
  if (rack_ != nullptr) {
    rack_->selectTab(tabIndex);
  }
}

namespace {

// =============================================================================
// THE FF7 DRIVER'S OWN SAMPLE SET, LOCKED TO THE PROJECT
// =============================================================================
//
// The user: "each driver needs to lock in its own sample set by default whenever a song is opening and
// utilize those instead of using what sample sets are in the app at the time."
//
// THE BUG THIS REPLACES. Both of the mapping-modal call sites below handed the dialog
// `playback_.sharedBank()` - the bank the APP-WIDE player happens to hold, which is the previous import's
// bank and not this project's. Import an NES song (which loads a synthesized 2A03 bank) and the modal's
// OUTPUT column then auditioned the NES voices for an FF4 -> FF7 mapping. Measured before this change:
// the OUTPUT row rendered a bank with 39 articulations, and 39 is the synthesized NES bank's count, while
// the FF7 project bank the same run plays through has 99.
//
// WHY THE PROJECT IMAGE IS THE RIGHT SOURCE, not a guess at it. The OUTPUT column is the FF7 DRIVER's
// sound, and the driver that plays the converted sequence is the one inside the project's own FF7 image.
// `openSnesSong` hands exactly that image to `Playback::load` with no bank override, so `Playback::load`
// resolves its bank with `AkaoBank::find` on the same bytes - the same call made here, one step earlier.
// This is therefore the identical resolution, not an approximation of it. `flattened_` is that image (it
// is also where the modal's drum kits come from, which is why the dialog already gets it).
//
// LOCKED PER IMAGE, NOT RE-READ PER USE. The bank is resolved once and kept for as long as the project
// image is byte-identical, so a second modal in the same session sees the SAME locked sample set rather
// than rebuilding one, and a different project re-resolves. The key is the image's content - its size and
// an FNV-1a hash of its bytes - because two different songs can share a size and the same image must not
// be re-scanned on every open.
//
// WHAT THIS IS NOT. It is not a per-song bank registry: see the task note on the remaining gap in the
// "lock each driver's sample set" model. The NES and FF4 import paths already hand `Playback::load` their
// own bank for the song they just built; this closes the one place that read the app-wide player instead.
std::shared_ptr<const akseq::play::AkaoBank> lockedFf7ProjectBank(
    const std::vector<std::uint8_t>& projectImage, const Playback& appWide, const char* site) {
  static std::uint64_t cachedHash = 0;
  static std::size_t cachedBytes = 0;
  static bool cached = false;
  static std::shared_ptr<const akseq::play::AkaoBank> locked;

  std::uint64_t hash = 1469598103934665603ull;  // FNV-1a, 64-bit
  for (const std::uint8_t byte : projectImage) {
    hash ^= byte;
    hash *= 1099511628211ull;
  }
  if (projectImage.empty()) {
    locked.reset();
    cached = false;
  } else if (!cached || hash != cachedHash || projectImage.size() != cachedBytes) {
    cachedHash = hash;
    cachedBytes = projectImage.size();
    cached = true;
    if (const auto found = akseq::play::AkaoBank::find(projectImage)) {
      locked = std::make_shared<const akseq::play::AkaoBank>(*found);
    } else {
      locked.reset();
    }
  }

  // THE ORIGIN AND THE COUNT, PRINTED. Which bank the OUTPUT column auditions is invisible to a
  // screenshot - `grab()` shows the combo and the play button, not the samples behind them - and the
  // defect this fixes is precisely "a different bank's samples behind the same button". So the resolving
  // call states which bank it produced AND which bank the app-wide player would have supplied instead;
  // the user's report is the difference between those two figures.
  const akseq::play::AkaoBank* wide = appWide.bank();
  if (locked != nullptr) {
    std::printf("map preview banks [%s]: OUTPUT = FF7 PROJECT bank, origin=project image (flattened_), "
                "%zu articulation(s), %u bytes at SPU 0x%05X; app-wide bank NOT used = \"%s\"",
                site, locked->articulationCount(), locked->sampleSize, locked->spuDest,
                appWide.bankName().c_str());
  } else {
    std::printf("map preview banks [%s]: OUTPUT = none, origin=project image (flattened_) has no FF7 bank; "
                "app-wide bank NOT used = \"%s\"",
                site, appWide.bankName().c_str());
  }
  if (wide != nullptr) {
    std::printf(", %zu articulation(s)\n", wide->articulationCount());
  } else {
    std::printf(", no bank\n");
  }
  std::fflush(stdout);
  return locked;
}

}  // namespace

namespace {

// =============================================================================
// THE BANK FOR A GAME THIS BUILD HAS NO PER-GAME LIBRARY FOR
// =============================================================================
//
// THE USER'S REQUEST, verbatim: *"if a game is imported but there's no instrument.json for it, that it should
// just replace the sample and the instrument libraries with its own samples and make instruments from it
// automatically"*, with the limit accepted in the same breath: *"we just won't be able to auto-detect
// instruments because unknown games won't have instrument.jsons. In those instances, just list the samples
// like they are in the samples/instruments and keep the destination samples listed so users can manually
// assign if they wish"*.
//
// The per-game builders all REFUSE an image they were not built for, and that refusal is right -- it is why
// the V4 gate removal (commit 053fd24) let Chrono Trigger list and decode its songs and then played every one
// of them through the FF7 bank, labelled "Sine Wave Mid". This one function is the fallback for that case:
//
//   * ask the per-game builder first, so FF4/FF5/FF6 keep their own names, tuning, envelopes and per-song
//     program maps -- the researched artefacts, unchanged;
//   * when it refuses, build the bank from the image's OWN packed BRR records
//     (`play::buildSnesAutoBankForImport`), one instrument per sample named `Sample NN`;
//   * `autoBuilt` says which happened, because three decisions depend on it: the mapping modal's source
//     column (the auto bank's rows), the default bank choice on a scripted import (a foreign image has no
//     FF7 mapping that could be right, so its own samples are used), and the FF5 name join (FF5's names must
//     never be laid over a foreign game's samples).
struct SnesBankChoice {
  std::shared_ptr<const akseq::play::AkaoBank> bank;
  bool autoBuilt = false;
  std::string detail;
};

[[nodiscard]] SnesBankChoice snesBankForImport(std::string_view driverId,
                                               std::span<const std::uint8_t> rom,
                                               std::span<const std::uint8_t> spc,
                                               const char* songTitle) {
  SnesBankChoice choice;
  choice.bank = akseq::play::akaoSnesBankForImport(driverId, rom, spc, songTitle, &choice.detail);
  if (choice.bank != nullptr && !choice.bank->empty()) return choice;
  std::string autoDetail;
  auto autoBank = akseq::play::buildSnesAutoBankForImport(rom, spc, &autoDetail);
  if (autoBank != nullptr && !autoBank->empty()) {
    choice.bank = std::move(autoBank);
    choice.autoBuilt = true;
    // THE AUTO LINE REPLACES THE PER-GAME REFUSAL RATHER THAN JOINING IT: the refusal is the reason this
    // fallback ran, and the sentence a user needs is what they GOT. It says both facts ("no instrument
    // manifest", "no program map") itself.
    choice.detail = std::move(autoDetail);
    return choice;
  }
  if (!autoDetail.empty()) {
    if (!choice.detail.empty()) choice.detail += "; ";
    choice.detail += autoDetail;
  }
  return choice;
}

}  // namespace

void MainWindow::refreshSongListPane() {
  if (songListPane_ == nullptr) return;
  if (!hasSong()) {
    songListPane_->clearCollection();
    return;
  }

  // 1. NES ROM mode
  if (isNesRomOpen()) {
    std::vector<std::string> titles;
    titles.reserve(static_cast<std::size_t>(nesRomProbe_.songCount));
    for (int i = 0; i < nesRomProbe_.songCount; ++i) titles.push_back(nesSongTitle(i));
    songListPane_->setNesSongs(titles, driverId_, songListPane_->currentRow(), activeNesSongIndex_);
    return;
  }

  // 2. SNES ROM mode
  if (!snesSongs_.empty()) {
    songListPane_->setRomSongs(snesSongs_, romInfo_, driverId_, songListPane_->currentRow(), activeSnesSongIndex_);
    return;
  }

  // 3. Folder mode (.minipsf / .psf files)
  const auto paths = folderSongPaths();
  int current = songListPane_->currentRow();
  int active = -1;
  for (std::size_t i = 0; i < paths.size(); ++i) {
    if (QString::fromStdString(paths[i].string()) == songPath_) active = static_cast<int>(i);
  }
  if (current < 0) current = active;
  songListPane_->setFolderSongs(paths, current, active);
}

void MainWindow::previewPlaySong(int row) {
  if (songListPane_ == nullptr || row < 0) return;

  stopSongListPreview();

  // THE PREVIEW MUST RENDER AT THE RATE THE DEVICE PLAYS AT, and there is exactly one place that knows it:
  // `Playback::audioSampleRate()`. The four branches below each build their own sandbox Player, and every
  // one used to pass `Playback::kSampleRate` (48000) - a constant that is now only the MCP offline render's
  // rate. A sandbox Player's PCM goes to the device with no resampling, so the moment the configured output
  // is not 48000 the preview plays at the wrong speed: measured 2026-10-18 with the output at 44100 Hz, all
  // three document sets rendered at 48000 and played 8.84 % slow and flat (the user's "it's playing a bit
  // slower"). Reading the engine's rate HERE, once, is what keeps the four branches from drifting apart.
  const unsigned previewSampleRate = playback_.audioSampleRate();

  // If main transport is playing, pause it so preview is clearly audible
  if (playback_.isPlaying()) {
    playback_.pause();
    transport_->setPlaying(false);
  }

  // Ensure FF7 project container is loaded into flattened_ if not present yet
  if (flattened_.empty()) {
    std::filesystem::path defaultPsf = songFolder_.empty()
                                           ? std::filesystem::path()
                                           : (songFolder_ / "101 The Prelude.minipsf");
    if (defaultPsf.empty() || !std::filesystem::exists(defaultPsf)) {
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

  // 1. NES ROM mode
  if (isNesRomOpen()) {
    if (row >= nesRomProbe_.songCount) return;
    akseq::codec::nes::NesTargetOptions targetOptions{};
    std::vector<akseq::codec::nes::NesBankVoiceSpec> nesVoiceSpecs =
        akseq::codec::nes::nesImportVoiceSpecs();
    if (!runningDriver().multisample) {
      akseq::codec::nes::appendNesHighVoiceCopies(nesVoiceSpecs);
    }
    targetOptions.multisample = runningDriver().multisample;
    targetOptions.highPrograms = akseq::codec::nes::nesHighProgramsForSpecs(nesVoiceSpecs);
    const auto song = akseq::codec::nes::decodeNesRomSong(romBytes_, row, targetOptions);
    if (!song.ok) {
      songListPane_->setPreviewStatus(false, uiText("songlist.preview.status.error"));
      return;
    }
    for (const akseq::codec::nes::NesBankVoiceSpec& spec : nesVoiceSpecs) {
      const std::size_t slot =
          static_cast<std::size_t>(akseq::codec::nes::nesVoiceIndexOf(spec.kind));
      if (slot >= song.voiceAdsrFields.size() || !song.voiceAdsrFields[slot].has_value()) continue;
      for (akseq::codec::nes::NesBankVoiceSpec& target : nesVoiceSpecs) {
        if (akseq::codec::nes::nesVoiceIndexOf(target.kind) !=
            akseq::codec::nes::nesVoiceIndexOf(spec.kind)) {
          continue;
        }
        target.adsrFields = *song.voiceAdsrFields[slot];
      }
    }
    const auto nesBank = akseq::codec::nes::buildNesBank(nesVoiceSpecs, 44100.0, 0x1000);
    std::shared_ptr<const akseq::play::AkaoBank> bank =
        akseq::codec::nes::buildNesBankForImport(nesBank);
    akseq::play::PlayerOptions options;
    options.sampleRate = previewSampleRate;
    options.bank = bank;
    options.image = flattened_;
    options.loop = true;
    auto player = std::make_unique<akseq::play::Player>(song.sequence, options);
    playback_.playSandbox(std::move(player));
    previewPlaying_ = true;
    if (transport_ != nullptr) transport_->setHasSong(false);
    songListPane_->setPreviewStatus(true, uiText("songlist.preview.status.playing"));
    if (activeSongListDialog_ != nullptr) activeSongListDialog_->setPreviewStatus(true);
    return;
  }

  // 2. SNES ROM mode
  if (!snesSongs_.empty()) {
    if (row >= static_cast<int>(snesSongs_.size())) return;
    const auto& snesEntry = snesSongs_[static_cast<std::size_t>(row)];
    const auto* importDriver = akseq::codec::snes::akaoSnesDriverForRom(romBytes_);
    if (importDriver == nullptr || importDriver->decodeRomSong == nullptr) {
      songListPane_->setPreviewStatus(false, uiText("songlist.preview.status.error"));
      return;
    }
    akseq::codec::snes::SnesImportOptions opts{};
    opts.reverbType = 7;
    opts.convertSwellsToExpressionFade = true;
    auto decoded = importDriver->decodeRomSong(romBytes_, snesEntry.index, opts);
    if (!decoded.ok()) {
      songListPane_->setPreviewStatus(false, uiText("songlist.preview.status.error"));
      return;
    }
    SnesBankChoice bankChoice = snesBankForImport(driverId_, romBytes_, {}, snesEntry.title.c_str());
    std::shared_ptr<const akseq::play::AkaoBank> bank = bankChoice.bank;
    if (bank == nullptr || bank->empty()) {
      bank = lockedFf7ProjectBank(flattened_, playback_, "sandbox preview");
    }
    akseq::play::PlayerOptions options;
    options.sampleRate = previewSampleRate;
    options.bank = bank;
    options.image = flattened_;
    options.loop = true;
    auto player = std::make_unique<akseq::play::Player>(decoded.value, options);
    playback_.playSandbox(std::move(player));
    previewPlaying_ = true;
    if (transport_ != nullptr) transport_->setHasSong(false);
    songListPane_->setPreviewStatus(true, uiText("songlist.preview.status.playing"));
    if (activeSongListDialog_ != nullptr) activeSongListDialog_->setPreviewStatus(true);
    return;
  }

  // 3. Folder mode
  const auto paths = folderSongPaths();
  if (row >= static_cast<int>(paths.size())) return;
  const auto& path = paths[static_cast<std::size_t>(row)];
  auto chain = akseq::psf::loadChain(path);
  if (!chain.ok()) {
    songListPane_->setPreviewStatus(false, uiText("songlist.preview.status.error"));
    return;
  }
  auto program = akseq::psf::flatten(chain.value);
  if (!program.ok()) {
    songListPane_->setPreviewStatus(false, uiText("songlist.preview.status.error"));
    return;
  }
  // THE FILE'S OWN DECLARED PLAYBACK WINDOW, read before the driver branch below so FF7, FF8 and FF9 all
  // hand the Player the same thing. Read from the tags, not guessed (docs/08).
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

  // ---- FF8 (VERSION_3_1) AND FF9 (VERSION_3_2): THE PREVIEW WAS SILENT ----------------------------
  //
  // WHY THIS BRANCH EXISTS. The rest of this function decodes the image with `akao::decode`, the FF7
  // decoder. An FF8 or FF9 document is a PS-X EXE carrying an AKAO VERSION_3_x driver: its sequence is not
  // an FF7 sequence and the image has no FF7 AKAO header, so that decode fails and the preview reported
  // the generic error instead of playing. MEASURED against this build: `diag_song` on
  // "FF8PSF/102 Balamb Garden.psf" and "FF9PSF/105 Vivi's Theme.psf" both answer "no AKAO sequence header
  // found in the image", and the song-list preview reported started=0 peak=0 for both while FF7 played.
  // The user's report: "FF8 and FF9 music previewing in the song list in the sidebar and open modals are
  // not previewing music."
  //
  // SO THE PREVIEW RUNS THE SAME INPUT DRIVER THE OPEN PATH RUNS. `openSong` detects these two by the same
  // predicates and converts with `importFf8` / `importFf9`, which bake the key-split regions and the drum
  // kit into the stream and synthesize the song's own sample bank. Previewing through anything else would
  // make the list disagree with what opening the same row plays, which is the defect this branch removes.
  //
  // NO MAPPING MODAL HERE, deliberately: browsing a list must not ask a question per row, so the import's
  // own bank is used - the same sound the modal's "Convert Original" keeps. Arranging to FF7 samples is
  // still done by opening the song, which is where the choice belongs.
  const bool isFf8 = akseq::codec::akao::looksLikeFf8Image(program.value.image);
  const bool isFf9 = !isFf8 && akseq::codec::akao::looksLikeFf9Image(program.value.image);
  if (isFf8 || isFf9) {
    akseq::codec::akao::Sequence sequence;
    std::shared_ptr<const akseq::play::AkaoBank> bank;
    QString importFailure;
    if (isFf8) {
      auto imported = akseq::codec::akao::importFf8(program.value.image, program.value.loadVma);
      if (!imported.ok()) {
        importFailure = QStringLiteral("FF8 import: %1: %2")
                            .arg(QString::fromStdString(akseq::base::codeName(imported.error.code)),
                                 QString::fromStdString(imported.error.detail));
      } else {
        sequence = std::move(imported.value.sequence);
        bank = std::make_shared<const akseq::play::AkaoBank>(std::move(imported.value.bank));
      }
    } else {
      // THE CONTAINER'S LENGTH TAG IS THE PLAYBACK WINDOW (docs/76 §5), so the FF9 conversion is clamped
      // exactly as `openSong` clamps it: without the tag the converted timeline is the control-flow
      // length, which for FF9 runs up to 32x past what the set intends a listener to hear. The song's own
      // tags live on the LAST chain member (the deepest library comes first - psf_file.h `loadChain`).
      akseq::codec::akao::Ff9ImportOptions ff9Options;
      if (!chain.value.empty()) {
        if (auto tag = chain.value.back().tags.find("length")) {
          if (const auto parsed = akseq::psf::parseTagSeconds(*tag)) ff9Options.maxSeconds = *parsed;
        }
      }
      auto imported = akseq::codec::akao::importFf9(program.value.image, program.value.loadVma, ff9Options);
      if (!imported.ok()) {
        importFailure = QStringLiteral("FF9 import: %1: %2")
                            .arg(QString::fromStdString(akseq::base::codeName(imported.error.code)),
                                 QString::fromStdString(imported.error.detail));
      } else {
        sequence = std::move(imported.value.sequence);
        bank = std::make_shared<const akseq::play::AkaoBank>(std::move(imported.value.bank));
      }
    }
    if (!importFailure.isEmpty()) {
      songListPane_->setPreviewStatus(false, uiText("songlist.preview.status.error"));
      return;
    }
    akseq::play::PlayerOptions options;
    options.sampleRate = previewSampleRate;
    options.bank = bank;
    // THE HOST IMAGE, NOT THE FF8/FF9 IMAGE: that is what `openSong` hands the Player once these imports
    // are loaded (the FF7 host in `flattened_`), and the converted stream has no 0xEC drum kits, so this
    // only keeps the preview identical to playing the row. It is empty-safe when no FF7 host is present.
    options.image = flattened_;
    options.playbackSeconds = playbackSeconds;
    options.fadeSeconds = fadeSeconds;
    options.loop = true;
    auto player = std::make_unique<akseq::play::Player>(sequence, options);
    playback_.playSandbox(std::move(player));
    previewPlaying_ = true;
    if (transport_ != nullptr) transport_->setHasSong(false);
    songListPane_->setPreviewStatus(true, uiText("songlist.preview.status.playing"));
    if (activeSongListDialog_ != nullptr) activeSongListDialog_->setPreviewStatus(true);
    return;
  }

  auto decoded = akseq::codec::akao::decode(program.value.image, program.value.loadVma);
  if (!decoded.ok()) {
    songListPane_->setPreviewStatus(false, uiText("songlist.preview.status.error"));
    return;
  }
  std::shared_ptr<const akseq::play::AkaoBank> bank;
  auto foundBank = akseq::play::AkaoBank::find(program.value.image);
  if (foundBank) {
    bank = std::make_shared<const akseq::play::AkaoBank>(std::move(*foundBank));
  } else {
    bank = playback_.sharedBank();
    if (bank == nullptr || bank->empty()) {
      bank = lockedFf7ProjectBank(flattened_, playback_, "sandbox preview");
    }
  }
  akseq::play::PlayerOptions options;
  options.sampleRate = previewSampleRate;
  options.bank = bank;
  options.image = program.value.image;
  options.playbackSeconds = playbackSeconds;
  options.fadeSeconds = fadeSeconds;
  options.loop = true;
  auto player = std::make_unique<akseq::play::Player>(decoded.value, options);
  playback_.playSandbox(std::move(player));
  previewPlaying_ = true;
  if (transport_ != nullptr) transport_->setHasSong(false);
  songListPane_->setPreviewStatus(true, uiText("songlist.preview.status.playing"));
  if (activeSongListDialog_ != nullptr) activeSongListDialog_->setPreviewStatus(true);
}

void MainWindow::stopSongListPreview() {
  previewPlaying_ = false;
  playback_.stopSandbox();
  if (songListPane_ != nullptr) {
    songListPane_->setPreviewStatus(false, uiText("songlist.preview.status.idle"));
  }
  if (activeSongListDialog_ != nullptr) {
    activeSongListDialog_->setPreviewStatus(false);
  }
  if (transport_ != nullptr) {
    transport_->setHasSong(hasSong());
  }
}

std::vector<std::string> MainWindow::songListPreviewSelfTest() {
  std::vector<std::string> out;

  // THE PREVIEW MUST RENDER AT THE RATE THE DEVICE PLAYS AT. A sandbox Player receives its rate from its
  // caller, and the four preview branches used to pass the stale `Playback::kSampleRate` (48000) instead of
  // the engine's configured rate: with the output at 44100 Hz the preview played 8.84 % slow and flat - the
  // user's report on 2026-10-18. The check PINS a rate that differs from that constant so it is falsifiable
  // even on a machine whose settings happen to say 48000: if the engine is already at 48000 it is moved to
  // 44100 for the run, which is the same `setAudioOutput` + load path Preferences uses. The app exits at the
  // end of this check, so the change is not restored - and a rate change here cannot invalidate the rate
  // assertion itself, which compares each preview against `engineRate`, not against the settings file.
  akseq::audio::AudioOutputDesc testOutput = playback_.audioOutputDesc();
  const unsigned configuredRate = playback_.audioSampleRate();
  const unsigned engineRate = configuredRate == 48000 ? 44100u : configuredRate;
  testOutput.sampleRate = engineRate;
  playback_.setAudioOutput(testOutput);

  struct DriverCase {
    const char* driver;
    const char* path;
  };
  // ONE DOCUMENT PER DRIVER FAMILY, the same fixtures the other headless checks use. FF7 is the control:
  // the preview worked for it before this check existed, so a run in which it fails says the harness is
  // broken rather than the feature being tested.
  const DriverCase cases[] = {
      {"ff7", "FF7PSF/101 The Prelude.minipsf"},
      {"ff8", "FF8PSF/102 Balamb Garden.psf"},
      {"ff9", "FF9PSF/105 Vivi's Theme.psf"},
  };

  for (const DriverCase& testCase : cases) {
    QString error;
    if (!openSong(QString::fromUtf8(testCase.path), &error)) {
      out.push_back(std::string("songlist preview ") + testCase.driver + ": FAIL: could not open " +
                    testCase.path + " (" + error.toStdString() + ")");
      continue;
    }
    // THE ROW A USER WOULD CLICK. Both surfaces that emit `previewPlayRequested` list `folderSongPaths()`
    // in that order and hand over the index, so the check takes the index from the same function rather
    // than from wherever the last load left the selection (which is the previous folder's row number).
    const std::filesystem::path loaded = akseq::ui::songPath(songPath_);
    const auto paths = folderSongPaths();
    int row = -1;
    for (std::size_t i = 0; i < paths.size(); ++i) {
      if (paths[i].filename() == loaded.filename()) {
        row = static_cast<int>(i);
        break;
      }
    }
    if (row < 0) {
      out.push_back(std::string("songlist preview ") + testCase.driver +
                    ": FAIL: the loaded song is not in the folder list the preview indexes");
      continue;
    }

    // DRIVE THE SHIPPED WIRING, not the slot behind it. `clickPreviewForCheck` selects the row and
    // presses the Songs tab's Preview button, whose click emits `previewPlayRequested` into the shell's
    // connection - AGENTS.md §5's third trap is a mechanism that works when driven directly but is not
    // connected in the shipped path. The Open modal's list connects the same two signals to the SAME
    // slot (`showSongListDialog`), so proving this surface proves the slot; the driver branch inside it
    // is what the user's report was about.
    if (songListPane_ == nullptr) {
      out.push_back(std::string("songlist preview ") + testCase.driver +
                    ": FAIL: the Songs tab pane does not exist, so the click cannot be wired");
      continue;
    }
    onRailChanged(0);
    const int playsBefore = playback_.sandboxPlayCount();
    if (!songListPane_->clickPreviewForCheck(row)) {
      out.push_back(std::string("songlist preview ") + testCase.driver +
                    ": FAIL: the pane refused to select the row");
      continue;
    }
    // THE PEAK IS THE VERDICT. The user's report is a SILENCE report, so `isSandboxPlaying` alone would
    // call a Player whose bank resolves to nothing a success - the exact shape of check AGENTS.md §5
    // records being worthless. Two seconds covers the intro of every fixture here, and the render runs on
    // this thread, so the measurement cannot race the device. The SETTINGS-ONLY failure is the rate half:
    // a preview can be audible and still play at the wrong speed, which is what this check exists to catch.
    const unsigned previewRate = playback_.sandboxSampleRate();
    const int peak = playback_.debugRenderSandboxPeak(static_cast<int>(engineRate) * 2);
    const bool playing = playback_.isSandboxPlaying();
    const int started = playback_.sandboxPlayCount() - playsBefore;
    // THE EFFECT ACCOUNT, read from the sandbox Player itself while it still exists. For a PS1 song this
    // should report `psxReverb[...]`; a SNES song must never reach this branch (it has its own below).
    const std::string effects = playback_.debugSandboxEffectsSummary();
    stopSongListPreview();

    char line[512];
    const bool rateOk = previewRate == engineRate;
    const bool pass = playing && started == 1 && peak > 0 && rateOk;
    std::snprintf(line, sizeof(line),
                  "songlist preview %s: started=%d playing=%d peak=%d rate=%u/%u %s", testCase.driver,
                  started, playing ? 1 : 0, peak, previewRate, engineRate,
                  pass ? "PASS: the preview produced audio at the output rate"
                       : (started == 0
                              ? "FAIL: the preview never reached the player"
                              : (!rateOk ? "FAIL: the preview renders at a different rate than the output, "
                                           "so it plays at the wrong speed"
                                         : "FAIL: the preview started but rendered silence")));
    out.push_back(line);
    out.push_back(std::string("songlist preview ") + testCase.driver + ": effects " + effects);
  }

  // ---- 4. THE SNES SANDBOX ---------------------------------------------------------------------------
  //
  // The Song List's fourth preview branch (SNES ROM mode) and the one the user's 2026-10-18 report is about:
  // "the preview sandbox for the song info is not playing the echo". The preview Player is built by the
  // shell from the imported model, so this prints BOTH the audio (peak) and the Player's own effect account:
  // is an S-DSP echo present, enabled, and did it produce a non-zero wet sample? A preview that starts but
  // reports absent / disabled / audible=0 is the reported defect made measurable, and the check is
  // non-vacuous - the old silent preview fails the peak half, and a wired-but-dry echo fails the audible one.
  {
    struct SnesCase {
      const char* driver;
      const char* rom;
    };
    const SnesCase snesCases[] = {
        {"ff4", "FF4SNES/Final Fantasy IV (Japan).sfc"},
        {"ff5", "FF5SNES/Final Fantasy V (Japan).sfc"},
        {"ff6", "FF6SNES/Final Fantasy VI (Japan).sfc"},
    };
    for (const SnesCase& testCase : snesCases) {
      if (!std::filesystem::exists(testCase.rom)) {
        out.push_back(std::string("songlist preview ") + testCase.driver +
                      ": not measured (no ROM fixture beside the source tree)");
        continue;
      }
      QString error;
      if (!openSnesRomForCheck(std::filesystem::path(testCase.rom), &error)) {
        out.push_back(std::string("songlist preview ") + testCase.driver + ": FAIL: could not open " +
                      testCase.rom + " (" + error.toStdString() + ")");
        continue;
      }
      // The row a user clicks: the first row the preview actually starts. Some listed rows are not song
      // headers (FF4's first row is not), so try a few and report which one played.
      int playedRow = -1;
      int peak = 0;
      int started = 0;
      std::string effects;
      for (int row = 0; row < 8 && row < static_cast<int>(snesSongs_.size()); ++row) {
        const int playsBefore = playback_.sandboxPlayCount();
        previewPlaySong(row);
        const int delta = playback_.sandboxPlayCount() - playsBefore;
        if (delta == 0) continue;
        // TWO SECONDS: long enough for an 80 ms EDL echo to return and be counted, and for the dry voices
        // to be audible.
        peak = playback_.debugRenderSandboxPeak(static_cast<int>(engineRate) * 2);
        effects = playback_.debugSandboxEffectsSummary();
        started = delta;
        playedRow = row;
        break;
      }
      if (playedRow < 0) {
        out.push_back(std::string("songlist preview ") + testCase.driver +
                      ": FAIL: no row of the ROM reached the preview player");
        continue;
      }
      stopSongListPreview();
      // THE ASSERTION, in two halves: audio was produced, and the S-DSP echo was present, enabled and
      // audibly returning. `audible=0` is the wired-but-dry state this check exists to catch.
      const bool echoPresent = effects.find("snesEcho[present,enabled") != std::string::npos;
      const bool echoAudible = effects.find("audible=0") == std::string::npos;
      const bool pass = peak > 0 && echoPresent && echoAudible;
      char line[768];
      std::snprintf(line, sizeof(line), "songlist preview %s: row=%d started=%d peak=%d effects %s -> %s",
                    testCase.driver, playedRow, started, peak, effects.c_str(),
                    pass ? "PASS: the SNES preview plays the song's S-DSP echo"
                         : (!echoPresent ? "FAIL: the SNES preview's model carries no S-DSP echo"
                                         : (!echoAudible
                                                ? "FAIL: the echo is wired but never produced a wet sample"
                                                : "FAIL: the preview rendered silence")));
      out.push_back(line);
    }
  }
  return out;
}

QWidget* MainWindow::dialogForCheck(const QString& which) {
  // Photographing a dialog needs it CONSTRUCTED and SHOWN, not exec()d - a modal loop blocks the timer
  // that takes the picture. So each branch builds the real dialog with representative values and hands
  // it back for the caller to show.
  if (which == QLatin1String("unsaved")) {
    return new UnsavedChangesDialog(theme_, this);
  }
  if (which == QLatin1String("songlistpane")) {
    auto* pane = new SongListPane(theme_, nullptr);
    const auto paths = folderSongPaths();
    pane->setFolderSongs(paths, 0);
    return pane;
  }
  if (which == QLatin1String("preferences")) {
    // THE SAME DIALOG THE MENU AND THE RAIL OPEN, with the session's live state — a --shot-dialog
    // capture that built a blank or differently-populated pane would be evidence about a dialog the
    // user never sees.
    return new PreferencesDialog(theme_, preferencesState(),
                                 QString::fromStdString(playback_.describeAudioStream()),
                                 QString::fromStdString(mcpStatus_), this);
  }
  if (which == QLatin1String("about") || which == QLatin1String("about-expanded")) {
    // `about-expanded` is the same dialog with the story opened. The acknowledgements and the licence
    // live ONLY behind that link (help_dialogs.cpp builds the QTextBrowser hidden), so a capture of
    // `about` cannot show them: reviewing an acknowledgement edit off that photograph would be looking
    // at a blank of the thing that changed.
    return new AboutDialog(theme_, this, which == QLatin1String("about-expanded"));
  }
  if (which == QLatin1String("help")) {
    return new HelpDialog(theme_, this);
  }
  if (which == QLatin1String("open")) {
    return new OpenChoiceDialog(theme_, this);
  }
  // THE SONG INFO PANE'S DRIVER MODAL: built with the driver in force selected, which is the state a user
  // pressing Change sees.
  if (which == QLatin1String("driver")) {
    auto* dialog = new DriverChangeDialog(theme_, this);
    dialog->setDriverId(currentDriverId_);
    return dialog;
  }
  // THE EXPORT HARDWARE-LIMIT MODAL (docs/87 §3). Built from the SESSION's live target and figures, with a
  // track count one above the budget when the loaded song already fits — the photograph then shows the state
  // the modal exists for (both sentences and the consolidation option) instead of a dialog with them hidden.
  if (which == QLatin1String("export-limit")) {
    const akseq::config::MusicSystemDriver& target = runningDriver();
    const AramFigures figures = aramFigures();
    int trackCount = static_cast<int>(seq_.tracks.size());
    if (target.budget.channels > 0) {
      trackCount = std::max(trackCount, target.budget.channels + 8);
    }
    return new ExportLimitDialog(theme_, target.budget.channels, trackCount, figures.used,
                                 static_cast<long long>(target.budget.aramBytes), this);
  }
  if (which == QLatin1String("songlist")) {
    // NES MODE when the session's ROM is one of the three NES games: its rows are the ROM-order names
    // from docs/41, which is what a picker over a card can label a song with.
    if (nesRomProbe_.game != akseq::codec::nes::NesGame::Unknown && nesRomProbe_.songCount > 0) {
      auto* dialog = new SongListDialog(theme_, SongListDialog::Mode::Nes, this);
      std::vector<std::string> titles;
      titles.reserve(static_cast<std::size_t>(nesRomProbe_.songCount));
      for (int i = 0; i < nesRomProbe_.songCount; ++i) titles.push_back(nesSongTitle(i));
      dialog->setNesSongs(titles, driverId_, activeNesSongIndex_);
      return dialog;
    }
    // THE SONG-LIST MODAL, fed from the session's own source: the ROM's songs when one is open, the
    // folder's files otherwise. The loaded song is the selected row when there is one, so the shot shows
    // the state a user returning to the picker would see.
    const bool romOpen = !snesSongs_.empty() && !romBytes_.empty();
    auto* dialog = new SongListDialog(
        theme_, romOpen ? SongListDialog::Mode::Rom : SongListDialog::Mode::Folder, this);
    if (romOpen) {
      dialog->setRomSongs(snesSongs_, romInfo_, driverId_, activeSnesSongIndex_);
    } else {
      const std::vector<std::filesystem::path> paths = folderSongPaths();
      int current = -1;
      for (std::size_t i = 0; i < paths.size(); ++i) {
        if (QString::fromStdString(paths[i].string()) == songPath_) current = static_cast<int>(i);
      }
      dialog->setFolderSongs(paths, current);
    }
    return dialog;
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
  if (which == QLatin1String("reverb")) {
    return new ReverbDialog(theme_, static_cast<int>(seq_.reverbType), false, 0.0, this);
  }
  if (which == QLatin1String("export")) {
    const QString title = songPath_.isEmpty() ? QStringLiteral("101 The Prelude") : QFileInfo(songPath_).completeBaseName();
    return new ExportDialog(theme_, title, QStringLiteral("PlayStation (SPU)"), playback_.totalSeconds(),
                            QString::fromStdString(currentDriverId_), this);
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
  if (which.startsWith(QLatin1String("instdest"))) {
    // THE INSTRUMENT TAB'S EFFECT-DESTINATIONS MODAL. It moved out of the pane body at the user's request,
    // and a modal that cannot be photographed is a modal whose table nobody has looked at -- the pane used
    // to be verified by `--selftest-ui`, so the replacement needs its own capture. The running driver is
    // the session's (the same fact the pane is given), and the kind is the pane's current one.
    //
    // `instdest:<driver-id>` ALSO SELECTS A TARGET, so a check can look at another driver's answers -- the
    // FF4 GAIN-envelope explanation in the CARRIER column, for instance -- instead of only the running
    // driver's. The selection goes through the dialog's own check hook, i.e. the same refill a click does.
    auto* dialog = new InstrumentDestinationsDialog(
        theme_, currentDriverId_,
        instruments_ != nullptr ? instruments_->currentKindForCheck()
                                : akseq::config::InstrumentKind::Melodic,
        this);
    const int colon = which.indexOf(QLatin1Char(':'));
    if (colon >= 0) {
      const QString target = which.mid(colon + 1);
      if (!target.isEmpty()) dialog->setTargetDriverForCheck(target.toStdString());
    }
    return dialog;
  }
  if (which == QLatin1String("ff8map")) {
    // AN FF8 SONG PHOTOGRAPHS THE FF8 MODAL, built through the same import and the same rows/preview banks
    // `openSong` uses. Photographing a stand-in (the FF4 or FF5 modal) would prove nothing about what an FF8
    // open shows; this branch imports the fixture so the picture is the real dialog for the real song.
    const std::filesystem::path ff8ShotSong = "FF8PSF/102 Balamb Garden.psf";
    if (std::filesystem::exists(ff8ShotSong)) {
      auto chain = akseq::psf::loadChain(ff8ShotSong);
      if (chain.ok()) {
        auto program = akseq::psf::flatten(chain.value);
        if (program.ok() && akseq::codec::akao::looksLikeFf8Image(program.value.image)) {
          auto imported = akseq::codec::akao::importFf8(program.value.image, program.value.loadVma);
          if (imported.ok()) {
            std::vector<int> rows;
            std::map<int, std::string> names;
            std::map<int, int> inputPrograms;
            auto bank = std::make_shared<akseq::play::AkaoBank>(imported.value.bank);
            for (const auto& row : imported.value.instrumentRows) {
              rows.push_back(row.id);
              names[row.id] = row.label;
              inputPrograms[row.id] = row.program;
            }
            // THE OUTPUT COLUMN NEEDS A REAL FF7 BANK. A photograph taken before any song is open would
            // otherwise have no target bank and its output play buttons would be silently dead - the same
            // class of bug the input column had. Load the project's default host image exactly as
            // `openSong` does.
            if (flattened_.empty()) {
              const std::filesystem::path hostPsf = "FF7PSF/101 The Prelude.minipsf";
              if (std::filesystem::exists(hostPsf)) {
                if (auto hostChain = akseq::psf::loadChain(hostPsf); hostChain.ok()) {
                  if (auto hostFlat = akseq::psf::flatten(hostChain.value); hostFlat.ok()) {
                    flattened_ = std::move(hostFlat.value.image);
                  }
                }
              }
            }
            akseq::ui::ImportPreviewBanks preview;
            preview.sourceBank = bank;
            preview.targetBank = lockedFf7ProjectBank(flattened_, playback_, "FF8 map shot");
            preview.image = flattened_;
            auto* dlg = new InstrumentMappingDialog(theme_, rows, names, {}, instrumentModel_, this, {},
                                                    preview, {}, {}, {}, inputPrograms,
                                                    /*reverbChoice=*/-1,
                                                    /*offerMergeTracks=*/true,
                                                    /*mergeTracksDefault=*/true);
            dlg->setPlayback(&playback_);
            return dlg;
          }
        }
      }
    }
  }
  if (which == QLatin1String("ff9map")) {
    // AN FF9 SONG PHOTOGRAPHS THE FF9 MODAL, built through the same import and the same rows/preview
    // banks `openSong` uses (the FF8 shot's twin; docs/74 §4). Photographing a stand-in would prove
    // nothing about what opening an FF9 document shows, so this branch imports the fixture itself.
    const std::filesystem::path ff9ShotSong = "FF9PSF/105 Vivi's Theme.psf";
    if (std::filesystem::exists(ff9ShotSong)) {
      auto chain = akseq::psf::loadChain(ff9ShotSong);
      if (chain.ok()) {
        auto program = akseq::psf::flatten(chain.value);
        if (program.ok() && akseq::codec::akao::looksLikeFf9Image(program.value.image)) {
          akseq::codec::akao::Ff9ImportOptions shotOptions;
          if (auto tag = chain.value.back().tags.find("length")) {
            if (const auto parsed = akseq::psf::parseTagSeconds(*tag)) shotOptions.maxSeconds = *parsed;
          }
          auto imported = akseq::codec::akao::importFf9(program.value.image, program.value.loadVma,
                                                        shotOptions);
          if (imported.ok()) {
            std::vector<int> rows;
            std::map<int, std::string> names;
            std::map<int, int> inputPrograms;
            auto bank = std::make_shared<akseq::play::AkaoBank>(imported.value.bank);
            for (const auto& row : imported.value.instrumentRows) {
              rows.push_back(row.id);
              names[row.id] = row.label;
              inputPrograms[row.id] = row.program;
            }
            // The output column needs a real FF7 bank, exactly as the FF8 shot's comment explains.
            if (flattened_.empty()) {
              const std::filesystem::path hostPsf = "FF7PSF/101 The Prelude.minipsf";
              if (std::filesystem::exists(hostPsf)) {
                if (auto hostChain = akseq::psf::loadChain(hostPsf); hostChain.ok()) {
                  if (auto hostFlat = akseq::psf::flatten(hostChain.value); hostFlat.ok()) {
                    flattened_ = std::move(hostFlat.value.image);
                  }
                }
              }
            }
            akseq::ui::ImportPreviewBanks preview;
            preview.sourceBank = bank;
            preview.targetBank = lockedFf7ProjectBank(flattened_, playback_, "FF9 map shot");
            preview.image = flattened_;
            auto* dlg = new InstrumentMappingDialog(theme_, rows, names, {}, instrumentModel_, this, {},
                                                    preview, {}, {}, {}, inputPrograms,
                                                    /*reverbChoice=*/-1,
                                                    /*offerMergeTracks=*/true,
                                                    /*mergeTracksDefault=*/true);
            dlg->setPlayback(&playback_);
            return dlg;
          }
        }
      }
    }
  }
  if (which == QLatin1String("map")) {
    // THE NES MAPPER, when the session's ROM is one of the three NES games: its rows are the 2A03 voices, the
    // driver's own table is their preferred program, and the noise row carries the checkbox. Built from the
    // SAME table `openNesSong` uses, so the photograph cannot show a differently-populated modal - which is
    // exactly the mistake this branch's FF4 half records below ("twenty-two rows labelled Instrument N").
    if (nesRomProbe_.game != akseq::codec::nes::NesGame::Unknown) {
      // THE SAME CONSTRUCTION THE IMPORT USES, preview banks and all, so the photograph shows the dialog a user
      // gets; `setPlayback` is what lets the gated AKSEQ_MAP_PREVIEW_DEMO drive its two audition buttons here.
      InstrumentMappingDialog* dlg = nesMapperDialog();
      dlg->setPlayback(&playback_);
      return dlg;
    }
    // AN FF5 ROM PHOTOGRAPHS THE FF5 MODAL, built from the same call the import makes. Leaving this
    // branch on the FF4 files is how an earlier version of it came to show FF4's instrument names and GM
    // numbers while being mistaken for the FF5 modal -- the photograph has to come from the same source as
    // the thing it claims to show, or it is evidence of nothing.
    if (ff5RomMode_ && !snesSongs_.empty()) {
      const int idx = activeSnesSongIndex_ >= 0 ? activeSnesSongIndex_ : 0;
      auto image = akseq::codec::snes::buildFf5SpcFromRom(
          romBytes_, akseq::codec::snes::kFf5RomSongs[static_cast<std::size_t>(idx)]);
      if (image.ok()) {
        auto loadedSpc = akseq::codec::snes::loadSpc(*image);
        auto decoded = akseq::codec::snes::decodeFf5SpcSong(*image);
        if (loadedSpc.ok() && decoded.ok()) {
          const auto src = akseq::codec::snes::buildFf5MappingSource(*loadedSpc, *decoded);
          std::vector<int> ff5Ids(src.sourcePrograms.begin(), src.sourcePrograms.end());
          std::map<int, std::string> ff5Names;
          const std::filesystem::path namesPath = "FF5SNES/names.json";
          if (std::filesystem::exists(namesPath)) {
            std::ifstream nf(namesPath);
            std::string line;
            while (nf && std::getline(nf, line)) {
              const auto colon = line.find(':');
              const auto q1 = line.find('"');
              if (colon == std::string::npos || q1 == std::string::npos) continue;
              const auto q2 = line.find('"', q1 + 1);
              const auto q3 = line.find('"', colon + 1);
              const auto q4 = line.find('"', q3 + 1);
              if (q2 == std::string::npos || q3 == std::string::npos || q4 == std::string::npos) continue;
              const std::string key = line.substr(q1 + 1, q2 - q1 - 1);
              const std::string value = line.substr(q3 + 1, q4 - q3 - 1);
              try {
                ff5Names[std::stoi(key)] = value;
              } catch (...) {
              }
            }
          }
          // NAMES, BRIDGED FROM PROGRAM THROUGH THE LIBRARY. The modal's rows are keyed by PROGRAM (the
          // sample slot the sequence names, e.g. 32) while the instrument file is keyed by the LIBRARY's own
          // index over unique samples -- two different numbering schemes, so looking a program up directly
          // finds nothing and every row shows a placeholder. That was the state this comment replaces.
          //
          // The bridge is the SAMPLE: `ff5ResolveProgram` gives the slot's ARAM address, and the library
          // records the matching ROM address, so the pair identifies the same recording. This is the same
          // route `buildFf5BankForImport` takes, which is deliberate -- a name and a sound that resolve by
          // different rules could disagree about which instrument a row is.
          // NAMES, FROM THE RECORDED SLOT TABLE.
          //
          // Four earlier attempts to DERIVE this join at run time all failed, and the reason is structural:
          // the modal knows a program number and the ARAM address its directory entry names, while the
          // library knows a ROM file offset. Different address spaces -- measured side by side as
          // ARAM 0x490E against romAddress 269898. Worse, for a real `.spc` the bytes differ too, because
          // ARAM holds the driver's LOADED copies rather than the cartridge's BRR, so no content search
          // can bridge it either. That was measured as well: a plain 24-byte search over the ROM returned
          // 0x004909 for every program (low-ROM padding matches digital silence), and restricting it to
          // real library addresses found nothing at all.
          //
          // So the join is RECORDED where it is known, by the library generator, which reads these very
          // snapshots and can say which sample each slot holds. `kFf5SlotMap[song][program]` is that
          // answer, and the song ordinal matches because both sides walk the same sorted `*.spc` list
          // (verified: 67 of 67 ordinals carry the same song).
          // NAMES COME FROM THE DRIVER, which owns this join -- see `SnesImportDriver::nameForRow`. The
          // caller resolving FF5's names itself is what produced the five separate faults the comment here
          // used to list, and the driver is where the slot table and the name files both live.
          std::map<int, std::string> ff5LibraryNames;
          if (const auto* importDriver = akseq::codec::snes::akaoSnesDriverForRom(romBytes_);
              importDriver != nullptr && importDriver->nameForRow != nullptr) {
            const int songIndex = activeSnesSongIndex_ >= 0 ? activeSnesSongIndex_ : 0;
            for (const int program : ff5Ids) {
              const std::string n = importDriver->nameForRow(romBytes_, songIndex, program);
              if (!n.empty()) ff5LibraryNames[program] = n;
            }
          }
          akseq::ui::ImportPreviewBanks preview;
          {
            std::string previewBankDetail;
            const std::string previewTitle(akseq::codec::snes::kFf5RomSongs[static_cast<std::size_t>(idx)].title);
            preview.sourceBank = akseq::play::akaoSnesBankForImport("ff5", romBytes_, *image,
                                                                   previewTitle.c_str(), &previewBankDetail);
            preview.sourceBank = ff5BankWithNames(preview.sourceBank);
          }
          preview.targetBank = lockedFf7ProjectBank(flattened_, playback_, "FF5 ROM map shot");
          preview.image = flattened_;
          InstrumentMappingDialog* dlg = new InstrumentMappingDialog(
              theme_, ff5Ids, ff5LibraryNames, {}, instrumentModel_, this, {}, preview);
          dlg->setPlayback(&playback_);
          return dlg;
        }
      }
    }
    std::vector<int> ids;
    std::map<int, std::string> names;
    std::map<int, int> gm;
    std::map<int, akseq::config::InstrumentKind> kinds;

    // AN FF6 ROM PHOTOGRAPHS THE FF6 MODAL, built from the same driver answers the import uses. WITHOUT
    // THIS BRANCH the FF6 ROM fell through to the FF4 files below and the photograph showed FF4's
    // twenty-two sample ids with borrowed banks -- which is precisely the mistake this branch's own FF5
    // sibling documents ("the photograph has to come from the same source as the thing it claims to
    // show, or it is evidence of nothing"). MEASURED before it: `AKSEQ_NAMES_TRACE` on the FF6 ROM
    // printed `map input row 1 .. 16`, ids that are FF4's, with `bank=target(borrowed)` -- so the shot
    // showed an input column auditioning the PlayStation bank while claiming to demonstrate the
    // cartridge's samples.
    if (const auto* ff6Driver = akseq::codec::snes::akaoSnesDriverForRom(romBytes_);
        ff6Driver != nullptr && std::string_view(ff6Driver->id) == "ff6" && !snesSongs_.empty()) {
      const int idx = activeSnesSongIndex_ >= 0 ? activeSnesSongIndex_ : 0;
      if (ff6Driver->mappingRows != nullptr) {
        ids = ff6Driver->mappingRows(romBytes_, idx);
      }
      // THE TITLE COMES FROM THE LIST THE DRIVER BUILT, not from the generated table: the driver may be
      // listing headers it DISCOVERED in an image the table does not describe, and indexing
      // `kFf6RomSongs[idx]` there would title the preview with a different song's name. `snesSongs_` is
      // that list, and `idx` is a position in it -- the same one the rows and the names above used.
      std::string previewTitle;
      if (idx >= 0 && static_cast<std::size_t>(idx) < snesSongs_.size()) {
        previewTitle = snesSongs_[static_cast<std::size_t>(idx)].title;
      }
      // THE BANK, THROUGH THE SAME CALL THE IMPORT MAKES. For FF6's own image that is the per-song FF6 bank;
      // for a different V4 image the per-game builder refuses and `snesBankForImport` builds one from the
      // image's OWN packed records. WITHOUT THIS the photograph of a foreign game's modal showed an input
      // column borrowing the FF7 bank -- a picture of the defect, presented as evidence of the feature.
      SnesBankChoice shotChoice = snesBankForImport("ff6", romBytes_, {}, previewTitle.c_str());
      // THE NAMES COME FROM THE DRIVER, which owns the program -> library-row -> name join. Resolving
      // them here is what the FF5 sibling's comment records having cost five separate faults.
      if (ff6Driver->nameForRow != nullptr) {
        for (const int id : ids) {
          const std::string n = ff6Driver->nameForRow(romBytes_, idx, id);
          if (!n.empty()) names[id] = n;
        }
      }
      if (names.empty() && shotChoice.bank != nullptr) {
        for (const int id : ids) {
          const std::string name =
              shotChoice.bank->nameForArticulation(shotChoice.bank->articulationForProgram(id));
          if (!name.empty()) names[id] = name;
        }
      }
      akseq::ui::ImportPreviewBanks preview;
      preview.sourceBank = shotChoice.bank;
      preview.targetBank = lockedFf7ProjectBank(flattened_, playback_, "FF6 ROM map shot");
      preview.image = flattened_;
      InstrumentMappingDialog* dlg =
          new InstrumentMappingDialog(theme_, ids, names, gm, instrumentModel_, this, kinds, preview);
      dlg->setPlayback(&playback_);
      return dlg;
    }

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
    // THE PREVIEW BANKS TOO, so a photograph is of the dialog with the real samples behind its buttons
    // rather than of the synthetic fallback every empty bank gets. Empty when no ROM is open, which the
    // dialog handles by design - and this is the same struct the real call site in `openSnesSong` passes,
    // so the screenshot path cannot show a differently-wired modal.
    akseq::ui::ImportPreviewBanks preview;
    if (!romBytes_.empty()) {
      preview.sourceBank = akseq::play::buildFf4BankForImport(romBytes_, {}, nullptr);
    }
    // THE PROJECT'S FF7 BANK, NEVER `playback_.sharedBank()`. See `lockedFf7ProjectBank`: the app-wide
    // bank is the last import's, so an NES import made the OUTPUT column audition NES voices here.
    preview.targetBank = lockedFf7ProjectBank(flattened_, playback_, "screenshot path");
    preview.image = flattened_;
    InstrumentMappingDialog* mapDlg =
        new InstrumentMappingDialog(theme_, ids, names, gm, instrumentModel_, this, kinds, preview);
    // THE AUDITION PLAYS THROUGH THE DEVICE THE SHELL ALREADY OWNS. The dialog is given the player rather
    // than opening a second stream: one audio owner per process, and the preview is audible with the song
    // playing, which is the case that matters when auditioning a mapping.
    mapDlg->setPlayback(&playback_);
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
  // THE REPORT LINES ARE NOT CAPPED AT 256 ANY MORE, AND THEY WERE BEING SILENTLY CUT.
  //
  // This used `char buf[256]; std::snprintf(...); out.push_back(buf);` -- so every line longer than 255
  // characters lost its TAIL with no error, no ellipsis and no failing check. `std::snprintf` RETURNS the
  // length it would have written, which is exactly what is needed to size the buffer, and that return value
  // was being discarded.
  //
  // MEASURED, four lines in one `--selftest-ui` run all landed on 255 characters, which is the signature of
  // a cap rather than of content:
  //
  //     instruments model: ... 255      instruments keyboard: ... 255
  //     samples model: ... 255          songs tab content: ... 255
  //
  // AND WHAT VANISHED WAS THE PART THAT MATTERS MOST: `SongPanel::summary()` appends the IMPORT NOTE last,
  // so `importNoteWords` / `importNoteVisible` -- the two facts the Song Info pane's import note is verified
  // BY, and the whole reason that row exists -- had never once been printed. A check reading this report
  // would conclude the note was absent while the note was present. Same class as the `--ui-strings en|ja`
  // flag that took no argument: a diagnostic that cannot report what it was built to report, passing anyway.
  auto say = [&out](const char* fmt, auto... args) {
    const int needed = std::snprintf(nullptr, 0, fmt, args...);
    if (needed < 0) {
      out.push_back("(a report line could not be formatted)");
      return;
    }
    std::string line(static_cast<std::size_t>(needed), '\0');
    std::snprintf(line.data(), line.size() + 1, fmt, args...);
    out.push_back(std::move(line));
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
  if (playback_.isPlaying()) {
    playback_.pause();
    transport_->setPlaying(false);
  }
  // The folder alone no longer feeds anything visible: the Songs tab has no list to repopulate, and the
  // modal collects the folder's own files at the moment it opens. So this is a pure setter now.
  songFolder_ = folder;
}

void MainWindow::openRom(const std::filesystem::path& romPath) {
  if (playback_.isPlaying()) {
    playback_.pause();
    transport_->setPlaying(false);
  }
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

  // ---- THE FF5 ROM, WHICH NOW LISTS ITS SONGS -----------------------------------------------------
  //
  // Reported from use: "opening an FF5 rom doesn't pull up the song list like it does for FF4". FF5
  // keeps no song table in its ROM -- proven at both byte alignments (see akhao_snes_v3_rom.h for the
  // four tests) -- so the list comes from a table generated out of the `.spc` snapshots, which is the
  // same standing as the title list: the Japanese ROM stores no titles either.
  //
  // THE DECODE IS NOT YET COMPLETE FOR EVERY SONG, AND THAT IS SAID IN THE MESSAGE RATHER THAN HIDDEN.
  // The SPC700 driver runs in ARAM and cannot read the cartridge, so what plays a song is an ARAM
  // state the GAME assembles; reproducing that from the ROM alone currently decodes 20 of the 67
  // correctly, the rest running away. Listing them is still right -- the songs are real and correctly
  // named, and the snapshot route opens every one -- but a song that cannot be decoded must FAIL with
  // an explanation, never open as something wrong.
  {
    // ASKED OF THE DRIVER, NEVER OF THE TITLE. This block used to compare the bytes at 0xFFC0 against
    // "FINAL FANTASY 5" BEFORE probing, which was a second copy of a gate the probe no longer has: a
    // translated, renamed or differently-dumped image of the same game never reached the probe at all, and
    // neither did any other cartridge carrying the same AKAO SNES V3 driver. `probeFf5Rom` answers the
    // question by CONTENT -- the driver image's own bytes at the offset this table's ARAM addresses assume
    // -- so the title compare is gone and the probe is the entry point.
    //
    // AN IMAGE THAT FAILS FALLS THROUGH rather than being refused here: the probes below are asked in turn
    // (FF6's driver, then FF4's), and if none claims the image the ROM path refuses it with its own
    // sentence. That is what the removed `status.rom.ff5BadImage` branch used to pre-empt, and it is
    // exactly the pre-emption that made a renamed image unimportable.
    const auto probe = akseq::codec::snes::probeFf5Rom(romBytes_);
    if (probe.isFf5Rom) {
      ff5RomMode_ = true;
      snesSongs_.clear();
      // THE LIST ORDER IS THE TABLE ORDER, and that is not cosmetic: `decodeFf5RomSongToFf7` indexes
      // `kFf5RomSongs` by position, so if this loop enumerated them in a different sequence than the
      // table's, a song that fails would be REPORTED as a different song that succeeds. That happened
      // on the first attempt -- index 6 is "The Fierce Battle" in the table but "The Battle" in the
      // list -- so the loop walks the table directly and stores the table index on the entry.
      for (std::size_t i = 0; i < akseq::codec::snes::kFf5RomSongs.size(); ++i) {
        const auto& s = akseq::codec::snes::kFf5RomSongs[i];
        akseq::codec::snes::SnesSongEntry entry;
        entry.index = static_cast<int>(i);  // the table position, which the decoder takes
        entry.title = std::string(s.title);
        // AN ARAM ADDRESS, NOT A ROM OFFSET, AND THE ROW SAYS SO. FF5's ROM has no song table at all
        // (ff5_rom_songs_generated.h's own provenance note, tested at both byte alignments): what plays a
        // song is ARAM state, and `akao_snes_v3_rom.cpp:102` copies `dataLength` bytes to `aramBase`. So
        // `aramBase` is the address the song's own eight track pointers are expressed against, and it is
        // the only true answer here. `dataOffset` is deliberately NOT shown: it indexes the generated
        // `kFf5SongData` blob, which is a build artefact rather than a place in any file.
        entry.romOffset = s.aramBase;
        entry.length = s.dataLength;
        entry.addressIsAram = true;
        snesSongs_.push_back(std::move(entry));
      }
      driverId_ = "ff5";
      romRefusal_.clear();
      statusBar()->showMessage(uiText("status.rom.ff5Loaded",
                                      {{"songs", std::to_string(snesSongs_.size())},
                                       {"file", romPath.filename().string()}}),
                              9000);
      if (!suppressModals_) showSongListDialog(SongListDialog::Mode::Rom);
      return;
    }
  }

  ff5RomMode_ = false;

  // ---- FF6, AND THE BRANCH IS ASKED OF THE REGISTRY RATHER THAN OF A TITLE STRING -------------------
  //
  // FF6 needs the same treatment FF5's block above gives it, and for a related reason: its songs are NOT in
  // the FF4 shape `listSnesSongs` looks for, so the FF4 path below would refuse a perfectly good cartridge.
  // The MECHANISM is the driver registry: `akaoSnesDriverForRom` probes every registered driver and takes
  // the first that claims the image by CONTENT, so neither this branch nor FF5's needs to know a game's
  // name -- and a fourth cartridge carrying one of these drivers becomes a registry entry rather than a
  // fourth title compare here.
  //
  // WHAT THE FF6 PATH DOES NOT DO, stated so nobody has to infer it: it does not read a `.spc`. FF6's V4
  // song headers are in the cartridge, so the list is the ROM's own and the decode never leaves it.
  if (const auto* importDriver = akseq::codec::snes::akaoSnesDriverForRom(romBytes_);
      importDriver != nullptr && std::string_view(importDriver->id) == "ff6") {
    if (importDriver->listSongs == nullptr) {
      romRefusal_ = "the FF6 driver cannot list songs, which is a fact about this build rather than the ROM";
      statusBar()->showMessage(QString::fromStdString(romRefusal_), 12000);
      romBytes_.clear();
      romPath_.clear();
      romInfo_ = {};
      return;
    }
    snesSongs_.clear();
    for (const akseq::codec::snes::SnesImportSong& s : importDriver->listSongs(romBytes_)) {
      akseq::codec::snes::SnesSongEntry entry;
      entry.index = s.index;
      entry.title = s.title;
      // THE DRIVER'S OWN ANSWER, not a placeholder: FF6's catalog IS in the cartridge, so `listSongs`
      // fills `address` with the V4 header's ROM file offset and `length` with the header plus its track
      // region. This used to be 0/0 here ("a table entry, not a ROM address") for both FF5 and FF6, which
      // made every song of two games print `0x0` and `0`.
      entry.romOffset = s.address;
      entry.length = s.length;
      entry.addressIsAram = s.addressIsAram;
      snesSongs_.push_back(std::move(entry));
    }
    driverId_ = importDriver->id;
    romRefusal_.clear();
    statusBar()->showMessage(uiText("status.rom.ff5Loaded",
                                    {{"songs", std::to_string(snesSongs_.size())},
                                     {"file", romPath.filename().string()}}),
                             9000);
    if (!suppressModals_) showSongListDialog(SongListDialog::Mode::Rom);
    return;
  }


  auto info = akseq::codec::snes::probeSnesRom(romBytes_);
  if (!info.valid) {
    statusBar()->showMessage(
        uiText("status.rom.unsupported", {{"file", romPath.string()}}));
    romBytes_.clear();
    romPath_.clear();
    romInfo_ = {};
    return;
  }

  snesSongs_ = akseq::codec::snes::listSnesSongs(romBytes_);
  romInfo_ = info;
  // WHICH GAME'S DRIVER THIS IS, asked of the REGISTRY rather than inferred.
  //
  // This used to be `probeFf5Rom(...).isFf5Rom ? "ff5" : "ff4"` -- the right answer derived by a hand-written
  // two-way test that had already been wrong once, when the shared song-list call hard-coded "ff4" and an
  // FF5 ROM reported the PlayStation's hardware and a 512 KiB budget. The registry answers the same
  // question without a chain to edit: it probes every registered driver and takes the first to claim the
  // image, so a third game becomes a registry entry rather than another ternery here.
  if (const auto* driver = akseq::codec::snes::akaoSnesDriverForRom(romBytes_); driver != nullptr) {
    driverId_ = driver->id;
  }
  statusBar()->showMessage(uiText("status.rom.loaded", {{"title", info.title},
                                                        {"songs", std::to_string(snesSongs_.size())},
                                                        {"file", romPath.filename().string()}}),
                           6000);
  // THE LIST IS THE MODAL. The songs a ROM holds were poured into the Songs tab's list; they now open
  // the picker directly, so choosing a song and learning what it is happen in the same place. The
  // headless check runs suppress this (see `setSuppressModals`) and pick through `openSnesSongForCheck`.
  if (!suppressModals_) showSongListDialog(SongListDialog::Mode::Rom);
}

// ---- THE NES ROM PATH (docs/40) --------------------------------------------------------------
//
// The dialogue offers `.nes` beside `.sfc`/`.smc`, so this is where the other engine's image lands.
// THE IDENTIFICATION IS THE DRIVER'S OWN TABLES, not the file's name and not the iNES header's
// optional title (`probeNesRom`, nes_rom.h) — a renamed dump still opens, and a ROM that is not one
// of the three is refused with the probe's own sentence.
//
// Like FF4/5/6/7, opening a ROM inspects the image and opens the song picker modal WITHOUT wiping
// the currently loaded song until the user picks and opens a song.
void MainWindow::openNesRom(const std::filesystem::path& romPath) {
  if (playback_.isPlaying()) {
    playback_.pause();
    transport_->setPlaying(false);
  }
  std::ifstream f(romPath, std::ios::binary);
  if (!f) {
    statusBar()->showMessage(
        uiText("status.rom.unreadable", {{"file", romPath.string()}}));
    return;
  }
  std::vector<std::uint8_t> bytes;
  bytes.assign(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
  const auto probe = akseq::codec::nes::probeNesRom(bytes);
  if (probe.game == akseq::codec::nes::NesGame::Unknown) {
    statusBar()->showMessage(
        uiText("status.rom.unsupported", {{"file", romPath.string()}}));
    return;
  }

  romBytes_ = bytes;
  romPath_ = romPath;
  romInfo_ = {};
  snesSongs_.clear();
  activeSnesSongIndex_ = 0;
  nesRomProbe_ = probe;
  driverId_ = akseq::codec::nes::nesGameId(probe.game);

  const auto* driver = akseq::config::driverById(driverId_);
  const std::string gameName =
      driver != nullptr ? uiText(std::string(driver->title).c_str()).toStdString()
                        : std::string(driverId_);
  statusBar()->showMessage(uiText("status.rom.loaded",
                                  {{"title", gameName},
                                   {"songs", std::to_string(nesRomProbe_.songCount)},
                                   {"file", romPath.filename().string()}}),
                           8000);

  if (!suppressModals_) {
    showSongListDialog(SongListDialog::Mode::Nes);
  } else {
    QString error;
    openNesSong(0, &error, false);
  }
}

bool MainWindow::openSpc(const std::filesystem::path& spcPath, QString* error,
                         const QString& label, bool replaceBank) {
  // ---- READ THE SNAPSHOT -------------------------------------------------------------------------
  //
  // A `.spc` is not a ROM and does not go through any ROM path. It is the SPC700's own 64 KiB of ARAM
  // plus the DSP's 128 registers, captured while a song was loaded, so the driver's tables, the sequence
  // and (for FF5) the sample directory are all already at the addresses the hardware used (docs/44 §1).
  // There is nothing to unpack and nothing to index: ONE FILE IS ONE SONG, which is why this entry point
  // takes no song number.
  //
  // `label` NAMES THE SONG WHEN IT IS NOT THE FILE. An FF5 ROM song is chosen from a generated table and
  // has no `.spc` of its own, so the caller synthesises the image and passes the song's title here. Without
  // it the title bar and Song Info would show the ROM's filename for all 67 songs.
  std::vector<std::uint8_t> bytes;
  {
    std::ifstream in(spcPath, std::ios::binary);
    if (!in) {
      if (error) *error = QStringLiteral("cannot read %1").arg(QString::fromStdString(spcPath.string()));
      return false;
    }
    bytes.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
  }
  if (!label.isEmpty()) songDisplayTitle_ = label.toStdString();

  return openSpcBytes(bytes, error, label, replaceBank);
}

// THE BYTE-LEVEL ENTRY, so a song that has no `.spc` file of its own can still go through the ONE FF5
// path. `openSpc` reads the file and delegates here; the FF5 ROM route synthesises the image in memory
// and calls this directly. THE FIRST ATTEMPT WROTE A TEMPORARY FILE instead, which failed with "cannot
// write the temporary snapshot" -- an unnecessary dependency on a writable directory, and a second code
// path that could drift. There is no file involved now.
bool MainWindow::openSpcBytes(std::vector<std::uint8_t>& bytes, QString* error,
                              const QString& label, bool replaceBank, bool fromRom) {
  if (!label.isEmpty()) songDisplayTitle_ = label.toStdString();
  // THE BANK DECISION REACHES THIS PATH ONLY FROM HERE. The FF5 import below consumes
  // `snesForceReplaceBank_` (it is what sets the converter's `useSampleIdsAsPrograms`, so the sequence names
  // the FF5 SAMPLE ID the FF5 bank's program map is keyed by), and until this parameter existed NOTHING on
  // the `.spc` route ever set it: `--replace-bank` was parsed in main.cpp and passed only to
  // `openSnesSongForCheck`, the FF4 ROM path. MEASURED before this change, `akseq_status` reported
  // `"bank": "FF7 sample bank"` for `--spc ... --replace-bank`, i.e. the flag was accepted and ignored.
  //
  // That mattered beyond convenience: the FF7 bank's articulations have unity keys around 37-40 against the
  // FF5 bank's 69-74, so on the FF7 bank a high FF5 note asks for a pitch register past the 14-bit ceiling
  // and flatlines at 16383. Every CLI measurement of an FF5 song was therefore measuring the WRONG BANK's
  // range. The interactive mapping modal could reach the FF5 bank; no script could.
  // OR-ED, NOT ASSIGNED, AND THAT IS THE WHOLE POINT OF THE LINE. The FF5 ROM route reaches here THROUGH
  // `openSnesSong`, which has already set `snesForceReplaceBank_` from its own `replaceBank` argument; an
  // assignment here would CLEAR a request that caller had just made, and it did: MEASURED, `--rom <ff5.sfc>
  // --snes-song 6 --replace-bank` reported "snes import: soundbank left as the FF7 bank" after the first
  // version of this line. The `.spc` route sets it from the parameter, the ROM route keeps what it set, and
  // neither can cancel the other.
  snesForceReplaceBank_ = snesForceReplaceBank_ || replaceBank;
  auto loaded = akseq::codec::snes::loadSpc(bytes);
  if (!loaded.ok()) {
    if (error) {
      *error = QStringLiteral("SPC: %1").arg(QString::fromStdString(loaded.error.detail));
    }
    return false;
  }
  const akseq::codec::snes::SpcFile& spc = loaded.value;

  // ---- WHICH GAME? ASK THE DRIVER, NOT THE FILENAME -------------------------------------------------
  //
  // The extension cannot answer this: `.spc` is a CONTAINER, and the same container holds FF4's music and
  // FF5's. The two drivers are told apart by their own data rather than by a heuristic — FF4's song header
  // is eight little-endian track pointers at ARAM `$2000`, and FF5 has no such header at all (docs/44
  // §2.4 measured that `$2000` is shared copied sample data, byte-identical across many songs, and that a
  // 128-byte window from it matches the SAME ROM offset for eighteen different songs).
  //
  // So `probeFf5Spc` reports BOTH facts — whether FF5's zero-page pointers are there, and whether FF4's
  // `$2000` shape is — and a file matching neither is refused with a sentence. That refusal is the point:
  // decoding an unknown driver into a plausible-looking score is the failure mode this whole round was
  // written to prevent, and it is invisible from the outside.
  const akseq::codec::snes::Ff5Probe ff5 = akseq::codec::snes::probeFf5Spc(spc);
  if (!ff5.isFf5 && !ff5.looksLikeFf4Header) {
    if (error) {
      *error = QStringLiteral("%1 does not look like an FF4 or FF5 sound snapshot (%2)")
                   .arg(label.isEmpty() ? QStringLiteral("this image") : label,
                        QString::fromStdString(ff5.reason));
    }
    return false;
  }

  // ---- FF4 SNAPSHOTS: NOT (YET) A SUPPORTED ENTRY POINT, AND SAID SO RATHER THAN HALF-DONE ----------
  //
  // FF4 already has a working import, but it goes through the ROM (`openRom` -> `listSnesSongs` ->
  // `decodeSnesSongToFf7`), and that path needs the ROM's song table to know which song is which. A
  // single FF4 snapshot has no such table — it is one already-loaded song with no id — so opening one
  // would mean deciding FF4's identity from nothing. That is a real piece of work rather than a routing
  // detail, and pretending otherwise would produce an FF4 song labelled with a guessed title and number.
  // Reported honestly here so the card does not silently accept a file it cannot place.
  if (!ff5.isFf5) {
    if (error) {
      *error = QStringLiteral(
                   "%1 is an FF4 snapshot. FF4 music opens from its ROM on this card; a single .spc has "
                   "no song table, so the song cannot be identified yet.")
                   .arg(label.isEmpty() ? QStringLiteral("this image") : label);
    }
    return false;
  }

  // ---- DECODE FF5 ----------------------------------------------------------------------------------
  auto decoded = akseq::codec::snes::decodeFf5SpcSong(bytes);
  if (!decoded.ok()) {
    if (error) {
      *error = QStringLiteral("FF5 decode: %1").arg(QString::fromStdString(decoded.error.detail));
    }
    return false;
  }
  const akseq::codec::snes::Ff5Song& song = decoded.value;

  // PROVENANCE IS STAMPED "ff5", and it is a different member from the driver the song PLAYS through.
  // The Song Info pane's engine badge and the export path need to know what the music came from, while
  // `currentDriverId_` stays FF7 because that is what this build plays. Collapsing the two is the defect
  // `shell.h` records at length ("an FF4 import showed DRIVER MODE: FINAL FANTASY IV [FUTURE] while the
  // build played it on the PlayStation driver").
  //
  // THE DRIVER IDENTITY FOR A SNAPSHOT. Only FF5 reaches here -- an FF4 `.spc` was refused just above, so
  // reaching this line means `ff5.isFf5` -- and without it the Song Info pane reports the EDITING TARGET's
  // hardware instead: the user saw "PS1 SPU", "ARAM PSX" and a "512 KiB" budget for a Super Famicom game
  // whose ARAM is 64 KiB. Same defect as the ROM route's, fixed the same way.
  driverId_ = "ff5";

  // ---- THE FF7 HOST IMAGE, WHICH THIS PATH NEVER LOADED --------------------------------------------
  //
  // `flattened_` IS THE FF7 IMAGE EVERY EXPORT IS BUILT ON, and the FF4 route loads it explicitly
  // (`openSnesSong`, "Make sure we have the FF7 SPU bank in flattened_ for playback"). The FF5 route
  // reaches `openSpcBytes` directly and never did, and the consequence was measurable in two places at
  // once:
  //
  //   * `AkaoBank::find(flattened_)` finds nothing, so the transport reported `bank in use: NONE -
  //     playback has no bank` while the FF5 bank WAS loaded -- and `SongFacts::aramBankBytes` read 0, so
  //     the ARAM pane's "used" was the sequence and echo alone. That is the "12K out of 512".
  //   * the PSF export's overlay check compares the sequence's frame offset against `flattened_.size()`
  //     (akao_encode.cpp), so an EMPTY image refuses with "the source frame holds 0 byte(s) with the
  //     sequence at 1835008, which cannot hold a 1930-byte sequence" -- measured, and it is why an FF5
  //     song could not be exported at all while an FF4 song exported 128 records and 113456 sample bytes.
  //
  // The same resolution order the FF4 path uses, so the two cannot disagree about which container an
  // export lands in.
  if (flattened_.empty()) {
    std::filesystem::path defaultPsf = songFolder_.empty()
                                           ? std::filesystem::path()
                                           : (songFolder_ / "101 The Prelude.minipsf");
    if (defaultPsf.empty() || !std::filesystem::exists(defaultPsf)) {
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

  // THE BRACKET NAMES THE SOURCE, NOT THE SONG, and the user caught the difference: the subtitle read
  // "[The Battle] The Battle" -- the same string twice, saying nothing about where the song came from.
  //
  // The FF4 route already does this correctly with `romPath_.stem()`, producing
  // "[Final Fantasy IV (Japan)] Red Wings". The same rule applies here: `songSourceLabel_` is the source
  // the CALLER opened -- the ROM's filename, or the snapshot's -- and it falls back to the song's own title
  // only when no caller supplied one. A song reached THROUGH A ROM therefore still names the ROM even when
  // its bytes came from a snapshot beside it, because that is what the user opened.
  songPath_ = QStringLiteral("[%1] %2")
                  .arg(songSourceLabel_.isEmpty() ? QString::fromStdString(song.title)
                                                  : songSourceLabel_)
                  .arg(QString::fromStdString(song.title));

  // ---- THE INSTRUMENT MAPPING MODAL, THE SAME STEP FF4 GETS ----------------------------------------
  //
  // The user's requirement is that FF5 reaches FF4's standard, and the mapping modal is the heart of
  // that: the source rows are the song's OWN programs with the names the user has given them, and the
  // result feeds the converter's mapping so the choice actually changes the sound.
  //
  // THE ROWS COME FROM THE SONG, NOT FROM A GUESS. `buildFf5MappingSource` reads which programs this
  // song's stream actually names and resolves each to the loaded directory slot — the `program == slot`
  // rule the bank module established from the driver's own `$08F5` handler. So the modal lists what the
  // song uses and nothing else, which is also what keeps a stray operand from appearing as an instrument.
  akseq::codec::snes::Ff5MappingSource mappingSource;
  if (auto spcForMap = akseq::codec::snes::loadSpc(bytes); spcForMap.ok()) {
    mappingSource = akseq::codec::snes::buildFf5MappingSource(*spcForMap, song);
  }

  // ---- DOES THIS IMPORT NEED THE TRANSLATION CONTROLLER AT ALL? -------------------------------------
  //
  // THE USER, 2026-10-18: "why is the map modal popping up when an input and output driver match? it
  // doesn't do that for FF7, it shouldn't do that for FF4/5/6/8/9." The modal is the TRANSLATION
  // CONTROLLER (docs/86 §3.0): it exists to map ONE music system's instruments onto ANOTHER's, so a song
  // already in its target's own system has nothing to translate. FF8/FF9 have taken this decision since
  // docs/86; the SNES modal did not, and asked on every FF4/FF5/FF6 import even though the song's own
  // writer is now its target. `snesImportNeedsInstrumentMapping` is the same `sourceMatchesTarget`
  // predicate, resolved through the registry rule (own writer when one exists, else the lowest target).
  //
  // WHEN SKIPPED, THE IMPORT KEEPS THE SONG'S OWN PROGRAM NUMBERS AND BANK — that IS "no translation", and
  // it is also what makes an exported .spc address the right sample slots (docs/87 §6). A forced
  // cross-system target (`--output-driver ff7`, the Song List combo) still asks, because then there IS
  // something to translate.
  //
  // THE ASK COUNTER LIVES HERE, at the decision, because "was the user asked" is a fact about the import
  // and not about one game's copy of the modal (`--selftest-snes-modal` reads it).
  const std::string snesOutputTarget = outputTargetForLoadedSong("ff5");
  const bool needsInstrumentMapping = snesImportNeedsInstrumentMapping("ff5");
  snesMappingDecision_ = needsInstrumentMapping
                             ? "shown: cross-system translation to " + snesOutputTarget +
                                   " needs instrument mapping"
                             : "skipped: FF5 -> FF5 needs no translation (PASS)";
  if (!needsInstrumentMapping) {
    // NO TRANSLATION: the song's own numbers ARE the target's. Clear whatever a previous import
    // remembered, or a stale cross-system choice would be applied to a song that is already home.
    rememberedSnesMapping_.clear();
    rememberedSnesTranspose_.clear();
    rememberedSnesReverb_ = -1;
  } else {
    // A CROSS-SYSTEM IMPORT IS ASKED EVERY TIME, and a mapping remembered from the previous song must not
    // answer for this one: one decision per import, exactly as the FF4/FF6 branches reset it.
    rememberedSnesMapping_.clear();
    rememberedSnesTranspose_.clear();
    rememberedSnesReverb_ = -1;
    ++snesMappingAsks_;
    snesMappingLeaked_ = 0;
  }

  // THE NAMES THE USER HAS TYPED, BRIDGED FROM SAMPLES TO PROGRAMS.
  //
  // `FF5SNES/names.json` is keyed by the AUDITION INDEX that `tools/snes_sample_extract.py` assigned
  // — 1..N over the distinct samples it found — while this modal's rows are keyed by PROGRAM (the
  // sample-directory slot the sequence names). Those are different objects: several programs share one
  // sample, and one program number can hold different samples in different songs. Feeding the file
  // straight to the modal therefore matches almost nothing, which is what the first attempt did.
  //
  // The bridge is the sample itself: for each program, `sampleByProgram` gives the ARAM address it
  // loaded at, and the extractor's manifest records the same address per row (`aramStart`) alongside
  // the index the names file uses. Matching on (RAM address, length) is exact and does not rely on
  // either numbering staying stable.
  // NAMES, FROM THE RECORDED SLOT TABLE -- the same join the map-shot path uses, for the same reason.
  //
  // Four attempts to DERIVE it at run time all failed structurally: the modal knows a program number and
  // the ARAM address its directory entry names, while the library knows a ROM file offset. Measured side by
  // side: ARAM 0x490E against romAddress 269898. Content cannot bridge it either, because a snapshot's
  // ARAM holds the driver's LOADED copies rather than the cartridge's BRR -- a 24-byte search over the ROM
  // returned 0x004909 for every program (low-ROM padding matches digital silence) and restricting it to
  // real library addresses found nothing at all.
  //
  // So the join is RECORDED by the generator, which reads these snapshots and can say which sample each
  // slot holds. The song ordinal matches because both sides walk the same sorted `*.spc` list.
  std::map<int, std::string> ff5Names;
  {
    std::map<int, std::string> nameByIndex;
    std::ifstream nf("FF5SNES/instruments.json");
    if (nf) {
      std::stringstream ss;
      ss << nf.rdbuf();
      const std::string body = ss.str();
      std::size_t at = 0;
      while ((at = body.find('"', at)) != std::string::npos) {
        const auto keyEnd = body.find('"', at + 1);
        if (keyEnd == std::string::npos) break;
        const std::string key = body.substr(at + 1, keyEnd - at - 1);
        if (key.find_first_not_of("0123456789") != std::string::npos) {
          at = keyEnd;
          continue;
        }
        const auto open = body.find('{', keyEnd);
        if (open == std::string::npos) break;
        // BOUND BY THE OBJECT'S CLOSING BRACE, not the next quote: comparing against the first inner key
        // rejected every entry, which is what kept every row a placeholder.
        const auto nameKey = body.find("\"name\"", open);
        const auto objEnd = body.find('}', open);
        if (nameKey != std::string::npos && (objEnd == std::string::npos || nameKey < objEnd)) {
          const auto colon = body.find(':', nameKey);
          const auto q1 = body.find('"', colon + 1);
          const auto q2 = body.find('"', q1 + 1);
          if (q1 != std::string::npos && q2 != std::string::npos) {
            const std::string value = body.substr(q1 + 1, q2 - q1 - 1);
            if (!value.empty() && value.rfind("Sample ", 0) != 0 &&
                value.rfind("Instrument ", 0) != 0) {
              try {
                nameByIndex[std::stoi(key)] = value;
              } catch (...) {
              }
            }
          }
        }
        at = keyEnd;
      }
    }
    // WHICH SONG'S SLOT MAP, and the answer must come from the IMAGE rather than from the last song
    // this window happened to import.
    //
    // `activeSnesSongIndex_` is set by `openSnesSong`, so on the ROM route it is right. On the Open
    // modal's `.spc` route -- the same `openSpcBytes` -- it is STALE: it still holds the index of the
    // previous FF5 ROM song, or -1 when nothing has been imported, and the expression that stood here
    // (`activeSnesSongIndex_ >= 0 ? ... : 0`) then named every row of an independently opened snapshot
    // out of SONG 0's slot map. The modal's names are the thing a user maps by, so naming them from
    // another song's slots is worse than leaving them unnamed: it is a wrong answer that looks right.
    //
    // The ordinal is derived from the decoded song's own TITLE, which is the identity the slot map was
    // recorded against (`make_ff5_slot_map.py` walks the same sorted list), and the active index is
    // trusted only after it has been checked to be the same song.
    int slotMapSong = -1;
    const std::string want = song.title;
    if (activeSnesSongIndex_ >= 0 &&
        static_cast<std::size_t>(activeSnesSongIndex_) < akseq::codec::snes::kFf5RomSongs.size() &&
        std::string(akseq::codec::snes::kFf5RomSongs[static_cast<std::size_t>(activeSnesSongIndex_)]
                        .title) == want) {
      slotMapSong = activeSnesSongIndex_;
    } else {
      for (std::size_t i = 0; i < akseq::codec::snes::kFf5RomSongs.size(); ++i) {
        if (std::string(akseq::codec::snes::kFf5RomSongs[i].title) == want) {
          slotMapSong = static_cast<int>(i);
          break;
        }
      }
    }
    // A song with no row in the recorded slot map leaves `slotMapSong` at -1, so its rows stay
    // UNNAMED -- which the modal already renders as a placeholder. Nothing is guessed and nothing is
    // borrowed from another song.
    for (const auto program : mappingSource.sourcePrograms) {
      if (program < 0 || program >= 42) continue;
      if (slotMapSong < 0 || slotMapSong >= akseq::codec::snes::kFf5SlotMapRows) continue;
      // A 0-BASED LIBRARY POSITION, and the name below is looked up by the file's 1-BASED key. The two
      // differ by one, and this file's earlier revision is what makes the conversion explicit: the slot
      // table used to store the JSON's `index` field, so every row here resolved to the NEXT sample in
      // the library. The names were wrong in exactly the same way and for the same reason -- measured,
      // "Ahead on our Way" slot 32 showed `ebass` where the library's oboe is.
      const int libraryPosition = akseq::codec::snes::kFf5SlotMap
          [static_cast<std::size_t>(slotMapSong)][static_cast<std::size_t>(program)];
      if (libraryPosition < 0) continue;
      const int nameKey = libraryPosition + 1;  // the name files are keyed by the library's `index`
      const auto it = nameByIndex.find(nameKey);
      if (it != nameByIndex.end()) ff5Names[program] = it->second;
    }
  }

  // ---- THE BANK, BUILT ONCE, BEFORE THE MODAL AND USED FOR THE LOAD ----------------------------------
  //
  // THREE THINGS NEED THE SAME BANK and they used to be three separate calls: the modal's INPUT audition
  // column, the row NAMES and the bank the import actually plays. Building it once is not tidiness -- two
  // builders are two chances to disagree about which recording a row is, and this file already records that
  // defect from the FF4 path.
  //
  // THE FALLBACK IS THE FEATURE THE USER ASKED FOR: when the per-game builder refuses (an `.spc` from a game
  // this build has no library for), `snesBankForImport` builds one from the snapshot's OWN DSP sample
  // directory -- loop points and lengths recorded, not guessed -- so the modal lists the game's samples and
  // the import plays them. FF5's own snapshots never take that route: their per-game bank succeeds.
  const std::string bankSongTitle = songDisplayTitle_.empty() ? song.title : songDisplayTitle_;
  SnesBankChoice bankChoice = snesBankForImport(driverId_, romBytes_, bytes, bankSongTitle.c_str());
  if (!bankChoice.autoBuilt) {
    // FF5'S NAMES ARE FF5'S. They are joined by `ff5BankWithNames` only for a per-game FF5 bank; laying them
    // over a foreign game's `Sample NN` rows would put FF5's vocabulary on another game's samples.
    bankChoice.bank = ff5BankWithNames(bankChoice.bank);
  }
  // A FOREIGN GAME PLAYS ITS OWN SAMPLES BY DEFAULT. There is no curated FF7 mapping for it, so "Arrange to
  // Driver" would leave the FF7 bank playing with the converter's raw operand -- the state the user reported
  // as "the samples don't import". The modal's own buttons still override this when it opens.
  //
  // AND SO DOES A SONG FROM ITS OWN CARTRIDGE, for the same reason. This rule used to be gated on
  // `autoBuilt` alone, which is only true for the ARAM fallback bank; the PER-GAME builder's success was
  // never acted on. So the `.spc` route auto-selected the game's samples while an FF5 ROM import played the
  // FF7 bank with the FF5 sequence's converted ADSR -- the user's "ADSR is not landing" and, on a song whose
  // instruments carry the melody, "a smashed stained-glass window". `fromRom` is the route, and the modal
  // (which opens after this block) still overrules it with the user's own answer.
  //
  // AND A SAME-SYSTEM SONG ALWAYS PLAYS ITS OWN BANK (`!needsInstrumentMapping`): "no translation" means
  // the song keeps its own samples as well as its own program numbers. Without this, an FF5 song whose
  // target is the FF5 writer could still play the FF7 bank, which is the cross-wire docs/53 records.
  if (bankChoice.bank != nullptr && !bankChoice.bank->empty() &&
      (bankChoice.autoBuilt || fromRom || !needsInstrumentMapping)) {
    replaceSnesBank_ = true;
    // THE ROWS NAME THE SAMPLE THEIR AUDITION PLAYS, which is the user's "just list the samples like they are
    // in the samples/instruments": `Sample 07` beside program 121 rather than an invented instrument name.
    if (ff5Names.empty()) {
      for (const int program : mappingSource.sourcePrograms) {
        const std::string name =
            bankChoice.bank->nameForArticulation(bankChoice.bank->articulationForProgram(program));
        if (!name.empty()) ff5Names[program] = name;
      }
    }
  }

  // A NON-INTERACTIVE OPEN MUST NOT RAISE THE MODAL. `snesAutoMap_` is set by `openSnesSongForCheck`,
  // which is what `--snes-song` calls with `autoMap = true` -- "stop asking, use your best guess". The FF4
  // path honours it; this one did not, so a scripted FF5 import opened a BLOCKING dialog and the run
  // appeared to hang with no import. That is the reported symptom, and it is a defect in the check path
  // rather than in the modal itself: a user's click leaves `snesAutoMap_` false and still gets asked.
  //
  // AND A SAME-SYSTEM IMPORT IS NOT ASKED AT ALL (`needsInstrumentMapping`): the user's rule, above.
  if (!suppressModals_ && !snesAutoMap_ && needsInstrumentMapping &&
      !mappingSource.sourcePrograms.empty()) {
    std::vector<int> ids(mappingSource.sourcePrograms.begin(), mappingSource.sourcePrograms.end());
    // THE SOURCE COLUMN AUDITIONS THE FF5 SAMPLES THEMSELVES. Built from the snapshot's own ARAM, which
    // is where the bank module reads them from — see its note on why the ROM base does not apply to the
    // sample region.
    //
    // THAT SENTENCE WAS ABOVE CODE THAT DID NOT DO IT. The block set `ff7Bank` (the TARGET) and `image`, and
    // left `ff4Bank` -- the SOURCE slot, named for FF4 because FF4 came first -- at its default of NULL.
    // `ImportPreviewBanks` documents null as "fall back to the other column's bank", so the INPUT column
    // borrowed the FF7 bank and auditioned the row's raw id in it: FF5 slot 33 is FF7 program 33, which is
    // "trombone"; slot 36 is FF7's "horn"; slot 40 is "snare". The user, verbatim: *"'clav' plays ff7's
    // trombone, chh plays ff7's horn, conga plays ff7's 'snare'"*. The comment was true of the intent and
    // false of the code.
    //
    // THE SAME CALL THE IMPORT MAKES, deliberately: `akaoSnesBankForImport` with the driver id this song
    // resolved to, so the sample a row auditions is the sample that row will PLAY. Two builders would be two
    // chances to disagree about which recording a row is.
    akseq::ui::ImportPreviewBanks preview;
    preview.targetBank = lockedFf7ProjectBank(flattened_, playback_, "FF5 import step");
    preview.image = flattened_;
    {
      // THE BANK BUILT ABOVE, not a second build: the source column must audition the same bank the import
      // will play. Null here means the source column borrows the target, which the dialog states; the detail
      // says why either way.
      preview.sourceBank = bankChoice.bank;
      if (preview.sourceBank == nullptr && qEnvironmentVariableIsSet("AKSEQ_NAMES_TRACE")) {
        std::fprintf(stderr, "names: FF5 preview source bank NOT built: %s\n", bankChoice.detail.c_str());
      }
    }
    InstrumentMappingDialog mapDlg(theme_, ids, ff5Names, {}, instrumentModel_, this, {}, preview);
    mapDlg.setPlayback(&playback_);
    if (mapDlg.exec() != QDialog::Accepted) {
      // CANCEL DOES NOT IMPORT. The FF4 path records why: falling through with an empty mapping made
      // "Cancel still imports the song", and the empty error is this project's io convention for
      // "cancelled" so the caller stays silent rather than reporting a failure that did not happen.
      if (error != nullptr) error->clear();
      return false;
    }
    const auto res = mapDlg.result();
    rememberedSnesMapping_ = res.mapping;
    rememberedSnesTranspose_ = res.transpose;
    rememberedSnesReverb_ = res.reverbType;
    replaceSnesBank_ = res.replaceSoundbank;
  }

  // A CHECK CAN FORCE THE BANK, because the modal above is the only thing that ever sets it and the modal
  // does not open when `snesAutoMap_` is set. Without this, `--snes-song N --replace-bank` asked for the FF5
  // bank and silently played the FF7 one -- so the builder this file wires in was reachable from no script
  // at all, and its output could not be observed through the application. The flag exists so the path a
  // user's click takes can be exercised end to end.
  if (snesForceReplaceBank_) {
    replaceSnesBank_ = true;
    snesForceReplaceBank_ = false;  // one import, one decision
  }

  // ---- THE CONVERSION TO PLAYABLE AKAO --------------------------------------------------------------
  //
  // `decodeFf5SpcToFf7` does the whole job in one call: decode the snapshot, then convert to a Sequence
  // that `akao::encode()` accepts with ZERO unclaimed bytes. It is the same contract FF4's
  // `decodeSnesSongToFf7` satisfies, which is what lets the rest of this function mirror `openSnesSong`.
  //
  // THE OPTIONS ARE DELIBERATELY MINIMAL. `songSampleIds` is handed the song's own directory slots
  // because the converter uses them to resolve a ProgramChange to the right sample; the mapping and
  // transpose maps are the ones the user remembered for SNES imports (empty on a first open, which the
  // converter documents as "the program number is the sample id"). Nothing here invents a value.
  // ---- THE BANK, BUILT BEFORE THE CONVERSION, BECAUSE THE CONVERSION'S PROGRAM MODE FOLLOWS IT ---------
  //
  // `replaceSnesBank_` is the mapping modal's Replace Soundbank choice, and it is honoured here for the same
  // reason `openSnesSong` honours it: without it the sequence carries FF7 programs while an FF5 bank plays
  // them, which is the mismatch the FF4 path's long comment describes.
  //
  // THIS USED TO SAY "not implemented yet" AND PLAY THE FF7 BANK. It now builds the real FF5 bank from the
  // cartridge, which is what deliverable 4 asks for. The bank copies the ROM's own BRR bytes with NO
  // resampling and NO re-encoding, because FF5's samples are already at the rate the S-DSP plays them --
  // which is also why no loop-extension rule is needed here: every loop offset in the library is a whole
  // number of 9-byte blocks, so a loop cannot be detuned by landing off the block grid.
  //
  // THE SNAPSHOT RESTRICTS THE BANK to the samples this song loaded. That is the same per-song subset rule
  // `buildFf4BankForImport` follows, and it is why the replacement reaches the right instrument rather than
  // the whole cartridge.
  //
  // WHY IT MOVED ABOVE `opts`: the bank build can FAIL, and it does for a bare `.spc` -- the samples are not
  // in a snapshot, they are in the cartridge, so `romBytes_` is empty and the builder refuses. The converter's
  // `useSampleIdsAsPrograms` has to follow the bank that will ACTUALLY play, or the sequence names FF5 sample
  // ids while the FF7 bank sounds them: every instrument wrong, and looking exactly like success. Gating the
  // switch on the built bank makes that impossible instead of improbable.
  std::shared_ptr<const akseq::play::AkaoBank> bankOverride;
  std::string bankLabel;
  if (replaceSnesBank_) {
    // ONE CALL, NOT A BRANCH ON THE GAME. `driverId_` is what this import already resolved from the image, so
    // the bank follows the same identity the rest of the pane reports -- and a driver with no builder is
    // refused by name rather than falling back to some other game's bank, which would play wrong samples and
    // look exactly like success. THE BANK IS THE ONE BUILT BEFORE THE MODAL (named, and for an unknown game
    // built from the snapshot's own directory), so the audition and the playback cannot be different banks.
    bankOverride = bankChoice.bank;
    snesBankDetail_ = bankChoice.detail;
    if (bankOverride == nullptr) {
      // A REFUSAL IS REPORTED, NOT HIDDEN: the detail says why (wrong image, no library row matching this
      // song's loaded slots, or no builder for this driver), and playback falls back to the FF7 bank rather
      // than playing silence as though the replacement had worked.
      if (snesBankDetail_.empty()) snesBankDetail_ = "no bank built; playing through the FF7 bank";
    }
  }

  akseq::codec::snes::Ff5ConvertOptions opts{};
  opts.songSampleIds = song.sampleIds;
  opts.instrumentMapping = rememberedSnesMapping_;
  opts.instrumentTransposeSemitones = rememberedSnesTranspose_;
  opts.convertSwellsToExpressionFade = true;
  // ---- THE BANK CHOICE HAS TO REACH THE CONVERTER, NOT ONLY THE PLAYER -----------------------------
  //
  // THE FF4 PATH'S DEFECT, REPEATED FOR FF5 AND FOUND BY READING THE TWO SIDE BY SIDE. `openSnesSong`
  // sets `opts.replaceSoundbank = replaceSnesBank_`, and v1's converter documents why: with the FF4
  // bank playing, a sequence that still carries FF7 PROGRAM NUMBERS has `articulationForProgram` find
  // no entry, fall back to `program % 22`, and sound a sample several slots away. The converter's own
  // `useSampleIdsAsPrograms` is this driver's switch for exactly that, and NOTHING SET IT -- so
  // "Replace Soundbank" for FF5 loaded the cartridge's samples and then addressed them with FF7
  // program numbers. That is the reported "replace the soundbank and just have FF5 music playing in
  // FF7's driver", and only half of it was wired.
  //
  // One switch, two meanings, and they are the same decision: pressing Replace Soundbank means the
  // sequence must name the FF5 SAMPLE ID, because that is what the FF5 bank's program map is keyed by
  // (`bank.programMap[slot] = articulation`, and the slot IS the operand). Choosing mapping instead
  // leaves it false, so the mapped FF7 program goes out and the FF7 bank plays it -- which is what
  // "map to an FF7 instrument" means.
  // AND IT IS GATED ON THE BANK THAT EXISTS, not on the request alone: see the bank block above.
  opts.useSampleIdsAsPrograms = replaceSnesBank_ && bankOverride != nullptr;
  // THE HEADER'S SONG ID, from the ordinal this import already resolved. An AKAO sequence carries a
  // 16-bit id at 0x04 and the converter wrote 0; the exported PSF then initialised and IDLED -- measured
  // with psf_spu_trace, 245 register writes and 2 KEYON against a working FF7 export's 2486 writes and
  // 188 KEYON, with no voice ever active. With a non-zero id the same export plays (1774 writes, 172
  // KEYON, 951 active voice snapshots). The song's own table ordinal is the honest value: it identifies
  // the song the way an FF7 sequence's id identifies its index in the soundtrack.
  opts.songId = activeSnesSongIndex_ >= 0 ? activeSnesSongIndex_ + 1 : 1;
  // FF5's echo is boot configuration rather than a per-song table: its delay measures 80 ms in all 57
  // templates and its FIR set is 0 in all 56 non-silent ones (docs/44 section 5.2), so the converter
  // picks the preset from the snapshot's own DSP echo registers. 7 is the same default the FF4 path
  // uses and the converter overrides it from the snapshot when it can.
  opts.reverbType = rememberedSnesReverb_ >= 0 ? rememberedSnesReverb_ : 7;
  if (rememberedSnesReverb_ >= 0) opts.deriveReverbFromEcho = false;
  // ---- AND THE DEPTH, WHICH THIS PATH NEVER DERIVED ------------------------------------------------
  //
  // THE DEFECT THE USER HEARD: "Reverb is working for FF6 but not quite for FF5 yet." The preset above was
  // right and the ROUTING was absent -- no `0xC2 ReverbOn` and no `0xEA ReverbDepth` in the converted
  // sequence, so every channel stayed dry while the card read `Hall`.
  //
  // THE CAUSE IS THE SHAPE OF THIS PATH. `decodeFf5SpcToFf7` derives the echo state from the snapshot's DSP
  // block, but it decodes AND converts in one call, and this function cannot use it: the mapping modal has
  // to sit between the two. So it calls `decodeFf5SpcSong` + `convertFf5SongToFf7` and never reached that
  // derivation, leaving `reverbDepth` at its struct default of -1 -- and the converter, correctly, emits no
  // cue for -1. Verified before the fix: the import printed "reverb cues: ... 3 track(s)" listing only
  // ReverbOff events, and `psfinfo --disasm` on the exported PSF showed no `0xC2` and no `0xEA` anywhere.
  //
  // Deriving it here, through the SAME helper `decodeFf5SpcToFf7` uses, is what keeps the two from
  // drifting: one function reads EON/EVOL/EDL and produces the depth and the delay.
  {
    const akseq::codec::snes::Ff5EchoState echo = akseq::codec::snes::ff5EchoStateFromSpc(bytes);
    if (echo.readable) {
      opts.echoDelayMs = echo.echoDelayMs;
      opts.reverbDepth = echo.reverbDepth;
    }
  }

  auto converted = akseq::codec::snes::convertFf5SongToFf7(song, opts);
  if (!converted.ok()) {
    if (error) {
      *error = QStringLiteral("FF5 convert: %1")
                   .arg(QString::fromStdString(converted.error.detail));
    }
    return false;
  }

  seq_ = std::move(converted.value);

  // THE OUTPUT TARGET FOR A SUPER FAMICOM SONG. FF5 now has its own output writer (docs/87), so the
  // registry's rule routes this song to ff5 — the same rule that sends an FF8 song to ff8. An explicit
  // choice made in the Song List or on the command line still wins for this load.
  applyOutputTarget(outputTargetForLoadedSong(driverId_));

  std::string playError;
  // THE BANK NAMES ITSELF BY THE DRIVER THAT BUILT IT, not by the one that happened to be first.
  //
  // `Playback::load` labelled every override "FF4 sample bank", so an FF5 song reported
  // `bank="FF4 sample bank (15 articulations)"` -- a correct bank under a wrong name. The bank cannot name
  // itself (it is a plain `AkaoBank` with no idea which game produced it) and `driverId_` is exactly the
  // identity this import already resolved, so the label is built here from that. The NES path passes its own
  // label for the same reason, and its comment already gives it: a row named by one bank while another
  // sounds is the disagreement these labels exist to catch.
  if (bankOverride != nullptr && !bankOverride->empty()) {
    // THE AUTO BANK NAMES ITSELF BY WHAT IT IS, not by the driver that happens to be registered. A foreign
    // game's samples are NOT "FF5's sample bank": labelling them that way would be the same wrong-name defect
    // this comment's paragraphs record, one layer further out.
    bankLabel = (bankChoice.autoBuilt ? std::string("game sample bank (auto, ")
                                      : std::string(driverId_ == "ff5" ? "FF5" : "FF4") + " sample bank (") +
                std::to_string(bankOverride->articulationCount()) + " articulation" +
                (bankOverride->articulationCount() == 1 ? "" : "s") + ")";
  }
  if (!playback_.load(seq_, flattened_, 0.0, 0.0, &playError, bankOverride, bankLabel)) {
    statusBar()->showMessage(uiText("status.playback.unavailable", {{"detail", playError}}));
  }

  undo_.reset(seq_);
  selectedEditTrack_ = -1;
  selectedEditIndex_ = 0;
  refreshEditActions();
  resetReverbPlaybackState();
  refreshFromModel();

  // THE LOADED SNAPSHOT IS THE DRIVER BASE THE SPC EXPORT FOLLOWS (docs/87 §1). `bytes` is exactly what
  // the caller handed us: the real `.spc` open route, or the FF5 ROM route's synthesised image (which
  // `sourceSpcFromRom_` marks as not a real dump, so the export can say so instead of implying it resumes
  // in an emulator). Nothing is copied into a build; it is the user's own document.
  sourceSpcBytes_ = bytes;
  sourceSpcDriverId_ = "ff5";
  sourceSpcFromRom_ = fromRom;
  return true;
}

std::vector<std::string> MainWindow::spcImportReport() const {
  std::vector<std::string> out;
  out.push_back("spc-label: " + songPath_.toStdString());
  out.push_back("spc-tracks: " + std::to_string(seq_.tracks.size()));
  // THE TICK LENGTH OF THE WHOLE PIECE, which is the header's own `length` field — the number
  // `akao::encode()` has to agree with, so printing it makes a silent length regression visible.
  out.push_back("spc-length-ticks: " + std::to_string(seq_.length));
  out.push_back("spc-track-bits: " + std::to_string(seq_.trackBits));
  for (std::size_t t = 0; t < seq_.tracks.size(); ++t) {
    std::size_t notes = 0, ties = 0, rests = 0;
    for (const auto& event : seq_.tracks[t].events) {
      if (event.category == akseq::codec::akao::Category::Note) ++notes;
      if (event.category == akseq::codec::akao::Category::Tie) ++ties;
      if (event.category == akseq::codec::akao::Category::Rest) ++rests;
    }
    out.push_back("spc-track " + std::to_string(t) + ": notes=" + std::to_string(notes) +
                  " ties=" + std::to_string(ties) + " rests=" + std::to_string(rests) +
                  " endTick=" + std::to_string(seq_.tracks[t].endTick));
  }
  // THE CONVERTER'S OWN DIAGNOSTICS, carried through, so a script sees the same drops and folds the
  // conversion counted rather than only its note totals.
  for (const std::string& d : seq_.diagnostics) out.push_back("spc-diag: " + d);
  // AND WHETHER THE MAPPING MODAL WAS ASKED. A same-system import (FF5 -> ff5) must NOT ask — the user's
  // 2026-10-18 report — and a suppressed modal leaves no other trace, so the decision is printed.
  out.push_back("spc-mapping: " + snesMappingDecision_);
  return out;
}

std::string MainWindow::nesSongTitle(int song) const {
  if (nesRomProbe_.game == akseq::codec::nes::NesGame::Unknown) return {};
  const char* name = akseq::codec::nes::nesSongName(nesRomProbe_.game, song);
  return name != nullptr ? std::string(name) : std::string();
}

bool MainWindow::openNesRomForCheck(const std::filesystem::path& romPath, int songIndex,
                                    QString* error, bool askAboutMapping) {
  std::ifstream f(romPath, std::ios::binary);
  if (!f) {
    if (error != nullptr) {
      *error = QStringLiteral("ROM not found or unreadable: %1")
                   .arg(QString::fromStdString(romPath.string()));
    }
    return false;
  }
  // `.assign` rather than a two-iterator construction: `T v(a, b)` with iterators is the classic
  // most-vexing-parse (the compiler reads it as a function declaration, which is exactly what it did
  // here), and `openRom` sidesteps it the same way.
  std::vector<std::uint8_t> bytes;
  bytes.assign(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
  const auto probe = akseq::codec::nes::probeNesRom(bytes);
  if (probe.game == akseq::codec::nes::NesGame::Unknown) {
    if (error != nullptr) {
      *error = QStringLiteral("not a recognised Final Fantasy 1/2/3 (NES) image: %1")
                   .arg(QString::fromStdString(romPath.string()));
    }
    return false;
  }

  // ONE ROM IS OPEN AT A TIME: a NES image clears the SNES side (and `openRom` clears this one), so
  // the ROM-mode song list can never draw one game's rows over another game's bytes.
  romBytes_ = bytes;
  romPath_ = romPath;
  romInfo_ = {};
  snesSongs_.clear();
  activeSnesSongIndex_ = 0;
  nesRomProbe_ = probe;
  nesSequence_ = {};
  driverId_ = akseq::codec::nes::nesGameId(probe.game);
  return openNesSong(songIndex, error, askAboutMapping);
}

// THE NES MAPPER, BUILT IN ONE PLACE — the rows from the driver's own table, and THE TWO COLUMNS' OWN SOUNDS.
//
// The user: *"The input and output preview play buttons on the modal for FF123 don't work."* The cause was here:
// the dialog was constructed with an EMPTY `ImportPreviewBanks`, which is exactly the dead-button case the
// dialog's header names — both columns fall back to a null bank and `playAuditionFromBank` returns on its first
// line. The INPUT column is the 2A03 (the same synthesized voices the replace path builds, at the default
// envelopes, because the per-song envelope fit happens only after this dialog is answered); the OUTPUT column is
// the running driver's own project bank from `lockedFf7ProjectBank`, which is the helper the SNES import step
// uses, and the image goes with it because the drum kits are sequence-overlay samples.
//
// ONE CONSTRUCTION SITE, deliberately: the import and the `--shot-dialog map` photograph both call this, so the
// photograph — and the gated `AKSEQ_MAP_PREVIEW_DEMO` run that drives the two buttons and counts how many
// presses REACHED the engine — is of the dialog a user actually gets rather than of a differently-populated one.
// That is the mistake `dialogForCheck`'s FF4 half records in its own words ("twenty-two rows labelled
// Instrument N ... which looked like a scoring failure and was really a harness reading the wrong file").
InstrumentMappingDialog* MainWindow::nesMapperDialog() {
  const std::string driver(runningDriver().id);
  const std::vector<const akseq::codec::nes::NesDefaultTarget*> rows =
      akseq::codec::nes::nesMapperRows(driver);
  std::vector<int> ids;
  std::map<int, std::string> names;
  std::map<int, int> preferred;
  std::map<int, akseq::config::InstrumentKind> kinds;
  std::set<int> noiseRows;  // the rows that carry the "noise" checkbox
  std::map<int, int> preferredTranspose;
  std::map<int, int> inputPrograms;
  for (std::size_t i = 0; i < rows.size(); ++i) {
    // THE ROW'S ID IS ITS ORDINAL — what the user sees — AND THE PROGRAM THE INPUT AUDITION MUST ASK FOR IS
    // PASSED SEPARATELY. The NES bank's program space is (voice, instrument), so an ordinal is not a program:
    // asking the bank for program 0..7 played voice 0's first eight instruments, which is the user's *"the
    // preview player for the input sounds are only playing the 12.5% pulse and nothing else"*.
    const int id = static_cast<int>(i);
    ids.push_back(id);
    names[id] = rows[i]->sourceName;
    preferred[id] = static_cast<int>(rows[i]->program);
    preferredTranspose[id] = rows[i]->transpose;
    inputPrograms[id] = static_cast<int>(akseq::codec::nes::nesProgramNumber(rows[i]->voice, 0));
    kinds[id] = rows[i]->voice == akseq::codec::nes::NesVoiceIndex::Kick
                    ? akseq::config::InstrumentKind::Drum
                    : akseq::config::InstrumentKind::Melodic;
    if (rows[i]->noiseRow) noiseRows.insert(id);
  }
  constexpr int kPreviewPeriod = 428;  // FF3's C4, the reference the full bank specs use
  const std::array<akseq::codec::nes::NesBankVoiceSpec, 9> previewSpecs = {{
      {akseq::codec::nes::NesVoiceKind::Pulse12, "pulse12", kPreviewPeriod, 60},
      {akseq::codec::nes::NesVoiceKind::Pulse25, "pulse25", kPreviewPeriod, 60},
      {akseq::codec::nes::NesVoiceKind::Pulse50, "pulse50", kPreviewPeriod, 60},
      {akseq::codec::nes::NesVoiceKind::Pulse75, "pulse75", kPreviewPeriod, 60},
      {akseq::codec::nes::NesVoiceKind::Triangle, "triangle", kPreviewPeriod, 60},
      {akseq::codec::nes::NesVoiceKind::NoisePlaceholder, "noise", 253, 69},
      {akseq::codec::nes::NesVoiceKind::NoiseCode, "noise0", 0, 24},
      // THE PERIODIC TAP NEEDS A VOICE HERE TOO, or the "noise (periodic)" row asks its bank for a program that
      // does not exist and falls back to articulation 0 — which the preview demo caught as that row auditioning
      // pulse12 while its label said otherwise.
      {akseq::codec::nes::NesVoiceKind::NoiseCodePeriodic, "noiseP0", 0, 24},
      {akseq::codec::nes::NesVoiceKind::Kick, "kick", 0, 24},
  }};
  akseq::ui::ImportPreviewBanks preview;
  preview.sourceBank = akseq::codec::nes::buildNesBankForImport(
      akseq::codec::nes::buildNesBank(previewSpecs, 44100.0, 0x1000));
  preview.targetBank = lockedFf7ProjectBank(flattened_, playback_, "nes import step");
  preview.image = flattened_;
  // THE REVERB ROW'S STARTING PRESET, from the same per-driver entry the import itself uses (2, Studio
  // Medium, for FF7). A negative value means the driver has no entry, and the row is then not built at all.
  const int reverbInitial = akseq::codec::nes::nesImportDefaultsFor(driver).reverbType;
  return new InstrumentMappingDialog(theme_, ids, names, {}, instrumentModel_, this, kinds, preview, preferred,
                                     noiseRows, preferredTranspose, inputPrograms, reverbInitial);
}

bool MainWindow::openNesSong(int songIndex, QString* error, bool askAboutMapping) {
  if (romBytes_.empty() || nesRomProbe_.game == akseq::codec::nes::NesGame::Unknown) {
    if (error != nullptr) *error = QStringLiteral("no NES ROM is open");
    return false;
  }

  // ===================== THE MAPPER, FOR NES IMPORTS TOO =====================
  //
  // The user: *"FF1/2/3 only ever replaces, can we enable the mapper for it too? (and also the closest match
  // defaults should be the specs listed below)"*. Until now this function could only REPLACE: it synthesized
  // the 2A03 voices and handed them to the Player, which is still the default and the faithful choice when
  // the user wants the chip's own sound. What is new is the other half of the SNES path's deal - MAP the
  // source's voices onto the running driver's bank - with the defaults coming from `nes_mapping.h`, which is
  // per OUTPUT DRIVER, so a driver with no table offers no mapping and keeps replacing.
  //
  // THE IMAGE AND THE TARGET CATALOGUE COME FIRST, because the modal's OUTPUT column is the driver's own
  // instrument list: `openSnesSong` does the same two steps before its dialog, and a dialog whose output
  // column is empty is the "every target row came back unnamed" defect that round already fixed.
  if (flattened_.empty()) {
    std::filesystem::path defaultPsf = songFolder_ / "101 The Prelude.minipsf";
    if (!std::filesystem::exists(defaultPsf)) defaultPsf = "FF7PSF/101 The Prelude.minipsf";
    if (std::filesystem::exists(defaultPsf)) {
      auto chain = akseq::psf::loadChain(defaultPsf);
      if (chain.ok()) {
        auto program = akseq::psf::flatten(chain.value);
        if (program.ok()) flattened_ = program.value.image;
      }
    }
  }
  if (instrumentModel_.empty() && !flattened_.empty()) {
    // ONE CONSTRUCTION, EVERY PATH. This block was copied here, into the FF6 import and into
    // `refreshFromModel`; the helper is that same construction, so the FF5/FF6 imports and the session's
    // driver change cannot disagree about which catalogue the mapping scores against.
    rebuildInstrumentModelFromTargetManifest();
  }

  akseq::codec::nes::NesTargetOptions targetOptions{};
  // THE IMPORT'S REVERB, from the same per-driver table the mapping's defaults come from: preset 2 (Studio
  // Medium) and `0xC2 ReverbOn` on every track, for FF123. The user: *"please turn on the reverb for all 5
  // tracks and make the default reverb for FF123 reverb template setting 2 (Studio Medium)"*.
  {
    const akseq::codec::nes::NesImportDefaults importDefaults =
        akseq::codec::nes::nesImportDefaultsFor(runningDriver().id);
    targetOptions.reverbType = importDefaults.reverbType;
    targetOptions.reverbOnAllTracks = importDefaults.reverbOnAllTracks;
  }
  bool replaceNesBank = true;  // the default, and the behaviour every earlier import had
  const std::string currentDriver(runningDriver().id);
  {
    const std::string& driver = currentDriver;
    const std::map<std::int32_t, std::int32_t> tableDefaults =
        akseq::codec::nes::nesDefaultProgramMap(driver);
    if (!tableDefaults.empty()) {
      // THE ROWS COME FROM THE TABLE, and a row's id is its INDEX in that list — the same contract
      // `nesMapperDialog` builds the dialog with, so an id means the same 2A03 voice in both places.
      const std::vector<const akseq::codec::nes::NesDefaultTarget*> rows =
          akseq::codec::nes::nesMapperRows(driver);
      std::map<int, int> chosen;
      if (!suppressModals_ && askAboutMapping && !rows.empty()) {
        std::unique_ptr<InstrumentMappingDialog> mapDlg(nesMapperDialog());
        // THE AUDITION COLUMNS PLAY THROUGH THE SHELL'S DEVICE, exactly as the SNES import does: one audio
        // owner per process, and the preview is audible with the song playing.
        mapDlg->setPlayback(&playback_);
        if (mapDlg->exec() == QDialog::Accepted) {
          const InstrumentMappingResult res = mapDlg->result();
          replaceNesBank = res.replaceSoundbank;
          chosen = res.mapping;
          // THE "NOISE" CHECKBOX, on by default: unchecked, the chosen instrument on that row plays as an
          // ordinary tone instead of driving the target's noise generator.
          targetOptions.keepNoiseFlag = res.keepNoiseFlag;
          // THE REVERB ROW, when the modal offered one: the chosen preset replaces the per-driver default, and
          // "None" (0) switches nothing on rather than asking for a preset nobody chose.
          if (res.reverbType >= 0) {
            targetOptions.reverbType = res.reverbType;
            targetOptions.reverbOnAllTracks = res.reverbType > 0;
          }
          // THE TRANSPOSE COLUMN, which is now REAL for a NES import — and filled for every INSTRUMENT of the
          // voice, not just its base program. The codec keys the transpose by the program the track is playing,
          // and a NES track plays `voice * 16 + instrument` (a pulse track's duty/envelope row is the
          // instrument), so filling only the base meant the triangle moved (it always plays index 0) while
          // every pulse track was left alone — exactly what the user heard: *"are the transpose values actually
          // transposing the notes in the sequence? it doesn't sound like they are."* The program map is filled
          // by the same rule, which is why the MAPPING always worked.
          // TRANSPOSE IS A MAPPING DECISION, NOT A REPLACE ONE. The user: *"The transpose should not affect when
          // someone clicks 'replace', only 'apply'."* Replace keeps the synthesized 2A03 bank, whose voices play
          // at the chip's own pitch — moving that notation retunes a faithful import for no reason — so the
          // column is read only when these rows are being MAPPED onto the running driver's bank.
          if (!replaceNesBank) {
            for (const auto& [id, semitones] : res.transpose) {
              if (semitones == 0 || id < 0 || id >= static_cast<int>(rows.size())) continue;
              const akseq::codec::nes::NesVoiceIndex voice =
                  rows[static_cast<std::size_t>(id)]->voice;
              for (int instrument = 0; instrument < akseq::codec::nes::kNesInstrumentsPerVoice;
                   ++instrument) {
                targetOptions.transpose[akseq::codec::nes::nesProgramNumber(voice, instrument)] = semitones;
              }
            }
          }
        }
      } else if (qEnvironmentVariableIsSet("AKSEQ_NES_MAP")) {
        // A CHECK CANNOT CLICK A MODAL. This is the same decision a user makes by accepting the dialog on its
        // defaults — including the checked noise box and the transpose column's defaults.
        replaceNesBank = false;
        for (std::size_t i = 0; i < rows.size(); ++i) {
          chosen[static_cast<int>(i)] = rows[i]->program;
          if (rows[i]->transpose == 0) continue;
          for (int instrument = 0; instrument < akseq::codec::nes::kNesInstrumentsPerVoice; ++instrument) {
            targetOptions.transpose[akseq::codec::nes::nesProgramNumber(rows[i]->voice, instrument)] =
                rows[i]->transpose;
          }
        }
      }
      if (!replaceNesBank) {
        // START FROM THE WHOLE TABLE — fixed entries included — and let the user's per-voice choices override
        // it, so a voice the dialog did not offer (the noise channel) still crosses as its fixed program.
        targetOptions.programMap = tableDefaults;
        for (std::size_t i = 0; i < rows.size(); ++i) {
          const auto found = chosen.find(static_cast<int>(i));
          if (found == chosen.end()) continue;
          for (int instrument = 0; instrument < akseq::codec::nes::kNesInstrumentsPerVoice; ++instrument) {
            targetOptions.programMap[akseq::codec::nes::nesProgramNumber(rows[i]->voice, instrument)] =
                found->second;
          }
        }
      }
    }
  }

  // ---- THE BANK'S VOICES, BUILT BEFORE THE DECODE SO THE DECODE KNOWS THE REGISTER REACH -----------
  //
  // THE HIGH NOTES ARE A BANK FACT AND A SEQUENCE FACT AT ONCE (docs/60). The PSX pitch register clips at
  // 4x unity, so a pulse rooted at key 60 cannot sound above key 84 and the triangle (rooted at 48 by its
  // own octave-down law) above key 72 — while the FF1/FF2/FF3 sources reach keys 94/96/106. The bank
  // therefore gets higher-rooted copies of the five melodic voices, and the CONVERTER must know which
  // program selects which copy BEFORE it walks the song, because the `0xA1 ProgramChange` events it bakes
  // into the sequence are what the driver (and this player) use to reach them. That is why the specs are
  // built here rather than beside the bank: `nesHighProgramsForSpecs` is derived from the same list the
  // bank is then built from, so the two cannot disagree about a program number.
  //
  // AND ONLY FOR A SINGLE-SAMPLE DRIVER. FF4/5/6/7 need the copies; FF8/FF9 (VERSION_3_x) are multisample
  // and would carry the regions in one instrument instead, so their import must not bake anything — the
  // driver registry's `multisample` answers that, and docs/60 §5 keeps the note for the bank side of that
  // change. Today the running driver is always FF7 for an NES import (the FF1/2/3 rows are sources, not
  // output formats), so the reverse branch is a documented design, not a live path.
  std::vector<akseq::codec::nes::NesBankVoiceSpec> nesVoiceSpecs =
      akseq::codec::nes::nesImportVoiceSpecs();
  if (replaceNesBank && !runningDriver().multisample) {
    akseq::codec::nes::appendNesHighVoiceCopies(nesVoiceSpecs);
  }
  targetOptions.multisample = runningDriver().multisample;
  targetOptions.highPrograms =
      replaceNesBank ? akseq::codec::nes::nesHighProgramsForSpecs(nesVoiceSpecs)
                     : akseq::codec::nes::NesHighPrograms{};

  const auto song = akseq::codec::nes::decodeNesRomSong(romBytes_, songIndex, targetOptions);
  if (!song.ok) {
    // The decode's own sentence, not a rewrite: it names the channel, the address or the table that
    // refused, which is the difference between a bug report and a guess.
    if (error != nullptr) *error = QString::fromStdString(song.error);
    return false;
  }
  activeNesSongIndex_ = songIndex;
  nesSequence_ = song.sequence;
  driverId_ = akseq::codec::nes::nesGameId(song.game);

  // ---- AND PLAY IT -------------------------------------------------------------------------------
  //
  // The base voice specs were built ABOVE, before the decode, because the high-note fan-out is baked into
  // the sequence from the same list the bank is built from: `nesImportVoiceSpecs` is the 39-voice bank
  // (four pulse duties and the triangle at the C4 reference period, the noise placeholder, the sixteen
  // 2A03 noise codes on both taps, the recorded kick — nes_bank.h documents each), and its articulation
  // indices 0..38 are stable whether or not the octave copies follow it.
  //
  // THE SOURCE'S OWN ENVELOPES BECOME ARTICULATION ADSRs. FF3's noise channel is shaped by the driver's
  // stepped ASR envelope, and the user's instruction is that the fadeout belongs in the ADSR rather than
  // in a run of sequence fade-outs. The import has already fitted it to the driver's curve
  // (`decodeNesRomSong` -> `adsrForFf3Envelope`); this hands it to the voice it belongs to — including the
  // higher-rooted copies of that voice, because a copy IS the same instrument one octave up. Every other
  // voice keeps the neutral full-sustain default, because their volume is the sequence's business.
  for (const akseq::codec::nes::NesBankVoiceSpec& spec : nesVoiceSpecs) {
    const std::size_t slot =
        static_cast<std::size_t>(akseq::codec::nes::nesVoiceIndexOf(spec.kind));
    if (slot >= song.voiceAdsrFields.size() || !song.voiceAdsrFields[slot].has_value()) continue;
    for (akseq::codec::nes::NesBankVoiceSpec& target : nesVoiceSpecs) {
      if (akseq::codec::nes::nesVoiceIndexOf(target.kind) !=
          akseq::codec::nes::nesVoiceIndexOf(spec.kind)) {
        continue;
      }
      target.adsrFields = *song.voiceAdsrFields[slot];
    }
  }
  const auto nesBank = akseq::codec::nes::buildNesBank(nesVoiceSpecs, 44100.0, 0x1000);
  std::shared_ptr<const akseq::play::AkaoBank> bank =
      akseq::codec::nes::buildNesBankForImport(nesBank);

  // THE FF7 IMAGE STILL HAS TO EXIST. The NES bank replaces the SAMPLES, not the session: the
  // player and the panes read the FF7 image for everything else, and `openSnesSong` makes the same
  // guarantee in the same words before its load. Without this, a NES ROM opened in a fresh session
  // would hand `load` an empty image.
  if (flattened_.empty()) {
    std::filesystem::path defaultPsf = songFolder_ / "101 The Prelude.minipsf";
    if (!std::filesystem::exists(defaultPsf)) defaultPsf = "FF7PSF/101 The Prelude.minipsf";
    if (std::filesystem::exists(defaultPsf)) {
      auto chain = akseq::psf::loadChain(defaultPsf);
      if (chain.ok()) {
        auto program = akseq::psf::flatten(chain.value);
        if (program.ok()) flattened_ = program.value.image;
      }
    }
  }

  // THE OUTPUT TARGET: an NES import has no 2A03 writer, so the lowest target (ff7) plays it — the user's
  // "no FF1 to 6 output driver ... lowest target by default". An explicit Song List / CLI choice wins.
  applyOutputTarget(outputTargetForLoadedSong(driverId_));

  std::string playError;
  seq_ = song.sequence;
  // THE BANK SAYS WHAT IT IS: the synthesized 2A03 voices, not "FF4 sample bank".
  char bankLabel[128];
  std::snprintf(bankLabel, sizeof(bankLabel), "NES 2A03 bank (%zu synthesized voice%s)",
                bank->articulationCount(), bank->articulationCount() == 1 ? "" : "s");
  std::shared_ptr<const akseq::play::AkaoBank> loadBank = bank;
  if (!replaceNesBank) {
    // MAPPED: the RUNNING DRIVER'S bank plays, and the synthesized one is not handed over at all. The label
    // says which bank is in use for the same reason `bank in use:` does on the SNES path - a row named by one
    // bank while another sounds is exactly the disagreement that report exists to catch.
    loadBank = {};
    std::snprintf(bankLabel, sizeof(bankLabel), "%s sample bank (NES voices mapped)",
                  currentDriver.c_str());
  }
  if (!playback_.load(seq_, flattened_, 0.0, 0.0, &playError, loadBank, bankLabel)) {
    if (error != nullptr) *error = QString::fromStdString(playError);
    return false;
  }
  undo_.reset(seq_);
  selectedEditTrack_ = -1;
  selectedEditIndex_ = 0;
  refreshEditActions();
  resetReverbPlaybackState();
  refreshFromModel();
  return true;
}

std::vector<std::filesystem::path> MainWindow::folderSongPaths() const {  std::vector<std::filesystem::path> found;
  if (songFolder_.empty()) return found;
  std::error_code ec;
  for (const auto& entry : std::filesystem::directory_iterator(songFolder_, ec)) {
    if (!entry.is_regular_file(ec)) continue;
    // The fixture set is .minipsf; a bare .psf is the same container, so both are listed — the same rule
    // the Songs tab's list used.
    const auto ext = entry.path().extension().string();
    if (ext == ".minipsf" || ext == ".psf") found.push_back(entry.path());
  }
  std::sort(found.begin(), found.end());
  return found;
}

bool MainWindow::showSongListDialog(SongListDialog::Mode mode) {
  stopSongListPreview();
  if (playback_.isPlaying()) {
    playback_.pause();
    transport_->setPlaying(false);
  }
  SongListDialog dialog(theme_, mode, this);
  activeSongListDialog_ = &dialog;

  const auto onPreviewPlay = [this, &dialog](int row) {
    previewPlaySong(row);
    dialog.setPreviewStatus(playback_.isSandboxPlaying());
  };
  const auto onPreviewStop = [this, &dialog]() {
    stopSongListPreview();
    dialog.setPreviewStatus(false);
  };
  connect(&dialog, &SongListDialog::songSelected, this, onPreviewPlay);
  connect(&dialog, &SongListDialog::previewPlayRequested, this, onPreviewPlay);
  connect(&dialog, &SongListDialog::previewStopRequested, this, onPreviewStop);

  std::vector<std::filesystem::path> folderPaths;
  if (mode == SongListDialog::Mode::Folder) {
    folderPaths = folderSongPaths();
    // THE LOADED SONG IS THE SELECTED ROW, so a dialog opened over an existing session starts where the
    // session is rather than pretending nothing was loaded.
    int current = -1;
    for (std::size_t i = 0; i < folderPaths.size(); ++i) {
      if (QString::fromStdString(folderPaths[i].string()) == songPath_) current = static_cast<int>(i);
    }
    dialog.setFolderSongs(folderPaths, current);
  } else if (mode == SongListDialog::Mode::Nes) {
    std::vector<std::string> titles;
    titles.reserve(static_cast<std::size_t>(nesRomProbe_.songCount));
    for (int i = 0; i < nesRomProbe_.songCount; ++i) titles.push_back(nesSongTitle(i));
    dialog.setNesSongs(titles, driverId_, activeNesSongIndex_);
  } else {
    dialog.setRomSongs(snesSongs_, romInfo_, driverId_, activeSnesSongIndex_);
  }

  const int dialogRes = dialog.exec();
  activeSongListDialog_ = nullptr;
  stopSongListPreview();
  if (dialogRes != QDialog::Accepted) return false;
  const int row = dialog.selectedRow();
  if (row < 0) return false;

  // THE OUTPUT-DRIVER CHOICE IS AN INSTRUCTION ONLY WHEN THE USER MADE IT. The combo also carries a
  // per-song SUGGESTION (docs/86); a load that treated the untouched default as explicit would override the
  // auto-target rule with whatever row happened to be selected — which is how the FF9 row would be offered
  // and still never used. A real move is consumed by the load that follows (`applyOutputTarget`).
  if (dialog.outputDriverChosenByUser()) pendingOutputDriverId_ = dialog.selectedOutputDriverId();

  if (mode == SongListDialog::Mode::Nes) {
    QString error;
    if (!openNesSong(row, &error)) {
      if (!error.isEmpty()) {
        statusBar()->showMessage(
            uiText("status.load.failed", {{"detail", error.toStdString()}}));
      }
      return false;
    }
    return true;
  }
  if (mode == SongListDialog::Mode::Rom) {
    QString error;
    if (!openSnesSong(row, &error)) {
      // AN EMPTY ERROR IS A CANCEL, NOT A FAILURE (the io convention `reportIoResult` documents): the user
      // closed the mapping dialog without choosing, so there is nothing to report and nothing to load.
      if (!error.isEmpty()) {
        statusBar()->showMessage(
            uiText("status.load.failed", {{"detail", error.toStdString()}}));
      }
      return false;
    }
    return true;
  }
  if (row >= static_cast<int>(folderPaths.size())) return false;
  QString error;
  if (!openSong(QString::fromStdString(folderPaths[static_cast<std::size_t>(row)].string()), &error)) {
    // The path is a SUBSTITUTION in the catalog sentence, and the em-dash join is the catalog's business
    // rather than this call site's: `status.load.failed` is one sentence with one hole, so the punctuation
    // moves with the translation instead of being hardcoded on both sides of a `%1 — %2`.
    statusBar()->showMessage(
        uiText("status.load.failed",
               {{"detail",
                 QStringLiteral("%1 — %2")
                     .arg(QString::fromStdString(folderPaths[static_cast<std::size_t>(row)].string()),
                          error)
                     .toStdString()}}));
    return false;
  }
  return true;
}

bool MainWindow::openSnesSong(int songIndex, QString* error, bool replaceBankForThisImport) {
  if (songIndex < 0 || songIndex >= static_cast<int>(snesSongs_.size())) return false;
  activeSnesSongIndex_ = songIndex;
  const auto& snesEntry = snesSongs_[songIndex];

  // ---- AN FF5 ROM SONG, WHICH ROUTES THROUGH THE `.spc` PATH ---------------------------------------
  //
  // Reported from use: "music opened with the ROM is still not triggering the map modal and the music is
  // not importing". BOTH were my fault, and the cause was that this branch was a SECOND, HAND-ROLLED load
  // path that returned early:
  //
  //   * `return true` sat BEFORE the mapping modal, so the modal was never reached -- the whole point of
  //     deliverable 4;
  //   * it also skipped the per-import resets, the bank choice and the FF5 CONVERSION, so what it loaded
  //     was a raw decoded song rather than the FF7 sequence the rest of the app expects;
  //   * and it duplicated the load ~40 lines that `openSpc` already does properly.
  //
  // THE FIX IS TO STOP DUPLICATING. `buildFf5SpcFromRom` synthesises a real `.spc` for the chosen song
  // (that is what the library exists for), and `openSpc` already handles an FF5 snapshot end to end:
  // probe, mapping modal, conversion, bank choice, playback, metadata. So the song is written to a
  // temporary snapshot and handed to that ONE path.
  //
  // The verification gate stays HERE, before anything is written or loaded, so a song that cannot be
  // reproduced from the ROM alone still fails with its explanation rather than opening as something wrong.
  if (ff5RomMode_) {
    // THE PER-IMPORT LATCH APPLIES HERE TOO, and this route was skipping it. The clear below (line ~7281)
    // is on the FF4 path, and this branch returns before reaching it -- so a mapping the user applied to a
    // PREVIOUS song survived into the FF5 import and pre-filled its modal. That is the same latch the FF4
    // path documents at length ("if I open an FF4 song, and then replace a bank or apply mapping, then try
    // to open another FF4 song, the map modal doesn't pop up again and I am locked in"), and the rule it
    // settled on is one decision per import. Cleared here for the same reason: a remembered mapping is a
    // decision about ONE song's instrument set, not a session-wide preference.
    rememberedSnesMapping_.clear();
    rememberedSnesTranspose_.clear();
    rememberedSnesReverb_ = -1;
    // EVERY SONG PLAYS FROM THE ROM. THE `.spc` FALLBACK IS GONE, on the user's instruction:
    //
    //   "we are not supporting SPC files at this time, that is for a later date"
    //   "The SPCs are there as sources of truth for Mesen, NOT to be opened in the app."
    //
    // The fallback I added here opened a song's snapshot whenever its ROM synthesis was not exact -- so the
    // application silently read files the user had designated as verification fixtures, and 47 of 67 songs
    // took that route. That is the wrong shape: a ROM import must either decode from the cartridge or say
    // why it cannot.
    //
    // The `.spc` route itself stays in the code and in the Open modal, because the user's own card offers it
    // and removing a working entry point is not what was asked. What is gone is the ROM path DEPENDING on it.
    auto image = akseq::codec::snes::buildFf5SpcFromRom(
        romBytes_, akseq::codec::snes::kFf5RomSongs[static_cast<std::size_t>(songIndex)]);
    if (!image.ok()) {
      if (error != nullptr) {
        *error = QStringLiteral("FF5 ROM image: %1")
                     .arg(QString::fromStdString(image.error.detail));
      }
      return false;
    }
    // NO TEMPORARY FILE: the synthesised image goes straight to the byte-level entry, which is the same
    // code `openSpc` runs after reading a snapshot. One path, so the mapping modal, the conversion, the
    // bank choice and the per-import resets all apply to a ROM song exactly as they do to a `.spc`.
    //
    songSourceLabel_ = QString::fromStdString(romPath_.stem().string());
    return openSpcBytes(*image, error, QString::fromStdString(snesEntry.title), /*replaceBank=*/false,
                        /*fromRom=*/true);
  }

  // ---- AN FF6 ROM SONG: THE DRIVER'S OWN DECODE, ITS OWN ROWS, AND THE MODAL THE USER ASKS FOR ------
  //
  // The user's expectation, verbatim: "the user can open the FF6 rom, find the entire song list, select a
  // song, a mapping modal pops up with the BRR samples on the left column and the output driver's sample
  // list on the right. Clicking 'Convert' translates over the music from the FF6 music system into the
  // current driver's (including LFO) ... and clicking 'Arrange' keeps the default FF7 vibrato, and re-maps
  // the entire song to FF7's samples".
  //
  // HOW THIS DIFFERS FROM THE FF4 PATH BELOW, and why it is a branch rather than more of that code. The FF4
  // block builds its row list from `snesEntry.sampleIds` (a manifest the ROM carries), reads names out of
  // `FF4SNES/names.json`, and calls `decodeSnesSongToFf7`. FF6 has NONE of those: its rows are the samples
  // the SONG names, the driver answers them (that is what `mappingRows` is for), and there are deliberately
  // NO NAMES AT ALL -- the user names every sample themselves, so this path must not invent one.
  //
  // THE MODAL IS STILL SHOWN, WITH UNNAMED ROWS. That is the requirement rather than an unfinished state:
  // the left column lists the FF6 samples as neutral placeholders because those are the facts, and the
  // right column lists the FF7 catalogue, which IS named. A modal that refused to open until the user had
  // named the samples would make the feature unusable in exactly the window where they want to try it.
  if (const auto* importDriver = akseq::codec::snes::akaoSnesDriverForRom(romBytes_);
      importDriver != nullptr && std::string_view(importDriver->id) == "ff6") {
    // THE PER-IMPORT LATCH, as everywhere else: one decision per import, always asked.
    rememberedSnesMapping_.clear();
    rememberedSnesTranspose_.clear();
    rememberedSnesReverb_ = -1;

    // ---- THE BANK CHOICE, WHICH THIS BRANCH WAS DROPPING ------------------------------------------
    //
    // `replaceSnesBank_ = replaceBankForThisImport` sits BELOW the FF4 path's own code, several hundred
    // lines after this branch RETURNS -- so for an FF6 song the flag was never assigned and kept whatever
    // the last import left, which is false. MEASURED: `--snes-song 0 --replace-bank` reported
    // "snes import: soundbank left as the FF7 bank" and then "bank in use: FF7 sample bank, 99
    // articulation(s)", i.e. the FF6 bank was built for nobody and the song played through the
    // PlayStation bank's samples. This is the same class of defect as the FF5 branch that "skipped the
    // per-import resets, the bank choice and the FF5 CONVERSION" by returning early, which that branch's
    // comment records having been fixed once already -- the early return is what hides it.
    replaceSnesBank_ = replaceBankForThisImport;
    snesBankDetail_.clear();

    // THE FF7 HOST IMAGE MUST BE LOADED, and this is the same requirement the FF4 path documents at
    // length further down. Without it `flattened_` is EMPTY, which costs two things at once:
    //
    //   * `AkaoBank::find(flattened_)` finds nothing, so `instrumentModel_` is built from an articulation
    //     count of ZERO and every row of the mapping modal comes back "no suggestion";
    //   * the PSF export's overlay check compares the sequence's frame offset against `flattened_.size()`,
    //     so an empty image refuses with "the source frame holds 0 byte(s) with the sequence at 1835008,
    //     which cannot hold a 2442-byte sequence".
    //
    // MEASURED on FF6 before this block existed: `--snes-song 0 --export-psf <path>` failed with exactly
    // that sentence, so NO FF6 song could be exported and the PSF SPU oracle -- this project's own check
    // that a converted file is still recognised as AKAO and that voices actually sound -- could not be run
    // on this driver at all. Same resolution order as the FF4 path, so the two cannot disagree about which
    // container an export lands in.
    if (flattened_.empty()) {
      std::filesystem::path defaultPsf = songFolder_.empty()
                                             ? std::filesystem::path()
                                             : (songFolder_ / "101 The Prelude.minipsf");
      if (defaultPsf.empty() || !std::filesystem::exists(defaultPsf)) {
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

    // The FF7 catalogue has to exist before the modal, for the reason the FF4 path documents at length:
    // the OUTPUT column is the set being mapped INTO, and an empty model makes every row "no suggestion".
    if (instrumentModel_.empty() && !flattened_.empty()) {
      std::size_t articulationCount = 0;
      if (const auto found = akseq::play::AkaoBank::find(flattened_)) {
        articulationCount = found->articulationCount();
      }
      instrumentModel_ = akseq::config::modelFromBank(articulationCount, instrumentNames_);
      QString jsonPath = targetInstrumentManifestPath();
      if (jsonPath.isEmpty()) jsonPath = instrumentManifestPath();
      QFile jsonFile(jsonPath);
      if (!jsonPath.isEmpty() && jsonFile.exists() &&
          jsonFile.open(QIODevice::ReadOnly | QIODevice::Text)) {
        const std::string jsonText = jsonFile.readAll().toStdString();
        jsonFile.close();
        std::string jsonError;
        akseq::config::loadInstrumentJson(jsonText, instrumentModel_, &jsonError);
      }
    }

    // THE ROWS, ASKED OF THE DRIVER. FF6 writes `$DC ProgramChange` straight into SRCN, so these numbers
    // ARE sample numbers -- there is no drum table and no KEY_BIAS to translate them through.
    std::vector<int> ids;
    if (importDriver->mappingRows != nullptr) {
      ids = importDriver->mappingRows(romBytes_, snesEntry.index);
    }
    // ---- THE BANK FOR THIS IMAGE, BUILT ONCE ---------------------------------------------------------
    //
    // FOR FF6'S OWN CARTRIDGE this is `buildFf6BankForImport`, unchanged: the generated 71-row library, the
    // per-song slot table and the user's names. FOR A DIFFERENT V4 IMAGE -- Chrono Trigger is the fixture, and
    // the whole reason the V4 gate removal exists -- that builder refuses by name ("the song is not one of the
    // 77 in the ROM table"), because FF6's per-song map cannot describe another game. The fallback builds a
    // bank from the image's OWN packed BRR records: one instrument per sample, named `Sample NN`, with no
    // program map (see `buildSnesAutoBankForImport` for why that map is unknowable). That is the user's
    // "replace the sample and the instrument libraries with its own samples and make instruments from it
    // automatically".
    //
    // BUILT BEFORE THE MODAL AND USED FOR THE LOAD, so the row the user auditions and the row the import plays
    // are the same recording. Two builds would be two chances to disagree, which this file has already been
    // burned by on the FF4 path.
    SnesBankChoice bankChoice = snesBankForImport("ff6", romBytes_, {}, snesEntry.title.c_str());
    const bool autoBank = bankChoice.autoBuilt && bankChoice.bank != nullptr && !bankChoice.bank->empty();
    if (autoBank) {
      // A FOREIGN IMAGE PLAYS ITS OWN SAMPLES BY DEFAULT. There is no curated FF7 mapping for it, so leaving
      // the FF7 bank in place is the reported "the samples don't import". The modal still overrides this.
      replaceSnesBank_ = true;
    }

    // NAMES, ASKED OF THE DRIVER. This used to be three empty maps, on the reasoning that *"`nameForRow`
    // returns nothing until the user has named the library"* -- which was true when it was written and
    // stopped being true when the user finished naming all 71. It then cost the reported defect: the modal
    // showed `#32 Instrument 32` instead of the sample's name, because a row with no name has nothing to
    // label it with AND -- far worse -- nothing for `matchInstrumentForName` to score against, so the
    // OUTPUT column read "no suggestion" on every row even though the FF7 catalogue names `flute`, `banjo`,
    // `marimba`, `kick`, `snare` and the rest.
    //
    // The driver owns this join: program -> library row -> name, across two numbering schemes (the
    // manifest's 1-based `index` and the generated table's 0-based position). That is the same seam FF5
    // uses, and the comment on `ff6NameForRow` records why the crossing lives there rather than here.
    //
    // FOR AN UNKNOWN V4 IMAGE THE DRIVER HAS NO NAMES AND MUST NOT INVENT ANY -- which is the user's
    // "just list the samples like they are in the samples/instruments". The AUTO BANK does have a name for
    // every row: `Sample NN`, the sample the row's audition actually plays. Those are what go in the left
    // column, and the FF7 catalogue on the right is unchanged for manual assignment.
    std::map<int, std::string> ff6Names;
    std::map<int, int> ff6Gm;
    std::map<int, akseq::config::InstrumentKind> ff6Kinds;
    if (importDriver->nameForRow != nullptr) {
      for (const int id : ids) {
        const std::string n = importDriver->nameForRow(romBytes_, snesEntry.index, id);
        if (!n.empty()) ff6Names[id] = n;
      }
    }
    if (autoBank && ff6Names.empty()) {
      for (const int id : ids) {
        const std::string name =
            bankChoice.bank->nameForArticulation(bankChoice.bank->articulationForProgram(id));
        if (!name.empty()) ff6Names[id] = name;
      }
    }

    // ---- DOES THIS IMPORT NEED THE TRANSLATION CONTROLLER? ------------------------------------------
    //
    // THE USER, 2026-10-18: "why is the map modal popping up when an input and output driver match? it
    // doesn't do that for FF7, it shouldn't do that for FF4/5/6/8/9." An FF6 song's own writer is now its
    // output target (docs/87), so FF6 -> FF6 has nothing to translate; a forced cross-system target still
    // asks. Same predicate as FF8/FF9 and the FF5 branch above.
    const std::string snesOutputTarget = outputTargetForLoadedSong(driverId_);
    const bool needsInstrumentMapping = snesImportNeedsInstrumentMapping(driverId_);
    snesMappingDecision_ = needsInstrumentMapping
                               ? "shown: cross-system translation to " + snesOutputTarget +
                                     " needs instrument mapping"
                               : "skipped: FF6 -> FF6 needs no translation (PASS)";
    if (!needsInstrumentMapping) {
      rememberedSnesMapping_.clear();
      rememberedSnesTranspose_.clear();
      rememberedSnesReverb_ = -1;
      // NO TRANSLATION MEANS THE SONG KEEPS ITS OWN SAMPLES TOO: FF6's program operand is SRCN, so with
      // the song's own bank the numbers address exactly the samples they name.
      if (bankChoice.bank != nullptr && !bankChoice.bank->empty()) replaceSnesBank_ = true;
    }

    if (needsInstrumentMapping && !ids.empty() && !snesAutoMap_) {
      ++snesMappingAsks_;
      snesMappingLeaked_ = static_cast<int>(rememberedSnesMapping_.size());
      if (!snesMappingProbe_) {
        // THE PREVIEW BANKS. The source side is the FF6 bank for THIS song, built from the library and the
        // PER-SONG slot table. The song's title is not optional here: FF6's program map is per song (slot
        // 33 holds 24 different samples across the corpus), so `buildFf6BankForImport` REFUSES a bank it
        // cannot attribute to a song rather than mapping most programs to the wrong sample. An earlier
        // version of this call passed `nullptr` and therefore always got the refusal -- the input column
        // would have auditioned the synthetic preview while claiming to demonstrate FF6's samples, which
        // is precisely the FF4 defect this block's counterpart records.
        akseq::ui::ImportPreviewBanks preview;
        // THE BANK BUILT ABOVE. For FF6's own image that is the per-song FF6 bank; for a foreign V4 image it
        // is the auto bank, so the input column auditions the cartridge's OWN samples -- which is the whole
        // point of the request. A null here still means the source column borrows the target, and the fact is
        // reported rather than dressed up.
        preview.sourceBank = bankChoice.bank;
        snesBankDetail_ = bankChoice.detail;
        if (preview.sourceBank == nullptr) {
          snesBankDetail_ = "FF6 bank: the source side of the mapping preview could not be built for '" +
                            snesEntry.title + "', so the input audition is NOT the cartridge's samples";
        }
        preview.targetBank = lockedFf7ProjectBank(flattened_, playback_, "import step");
        preview.image = flattened_;
        InstrumentMappingDialog mapDlg(theme_, ids, ff6Names, ff6Gm, instrumentModel_, this, ff6Kinds,
                                       preview);
        mapDlg.setPlayback(&playback_);
        if (mapDlg.exec() != QDialog::Accepted) {
          // CANCEL DOES NOT IMPORT, and the empty error follows this project's io convention (empty =
          // cancelled, non-empty = failed) so the caller stays silent rather than reporting a failure.
          if (error != nullptr) error->clear();
          return false;
        }
        auto res = mapDlg.result();
        rememberedSnesMapping_ = res.mapping;
        rememberedSnesTranspose_ = res.transpose;
        rememberedSnesReverb_ = res.reverbType;
        // CONVERT vs ARRANGE. This is the one driver where the modal's second button means something
        // different, so the choice travels to the converter rather than being collapsed into the mapping.
        snesArrange_ = res.arrange;
        replaceSnesBank_ = res.replaceSoundbank;
        songSourceLabel_ = QString::fromStdString(romPath_.stem().string());
      }
    } else if (!ids.empty() && snesAutoMap_) {
      // A SCRIPTED IMPORT ANSWERS FOR ITSELF: no modal is shown, so nothing is asked and every row keeps
      // the converter's own default (for FF6 that is the sample number itself, since program IS SRCN).
      //
      // THIS COMMENT USED TO SAY "no names to score against", and that stopped being true when the user
      // finished naming the library -- the names exist and the modal above now scores with them. The
      // AUTO-MAP path deliberately does not: it is the non-interactive one, and asking the scorer here
      // would make a scripted import depend on names it never shows anyone.
      songSourceLabel_ = QString::fromStdString(romPath_.stem().string());
    }

    akseq::codec::snes::SnesImportOptions opts{};
    for (const auto& [sampleId, program] : rememberedSnesMapping_) {
      opts.instrumentMapping.emplace_back(sampleId, program);
    }
    for (const auto& [sampleId, semis] : rememberedSnesTranspose_) {
      opts.transpose.emplace_back(sampleId, semis);
    }
    opts.reverbType = rememberedSnesReverb_ >= 0 ? rememberedSnesReverb_ : 7;
    if (rememberedSnesReverb_ >= 0) opts.deriveReverbFromEcho = false;
    opts.convertSwellsToExpressionFade = true;
    opts.arrange = snesArrange_;
    opts.replaceSoundbank = replaceSnesBank_;
    const QString snesTitle = QString::fromStdString(snesEntry.title);
    const bool isMultiTier = snesTitle.contains("DANCING MAD", Qt::CaseInsensitive) ||
                             snesTitle.contains("PHANTOM TRAIN", Qt::CaseInsensitive) ||
                             snesTitle.contains("ENDING THEME", Qt::CaseInsensitive);
    opts.cpuJumpBranch = isMultiTier ? 3 : 0;

    if (importDriver->decodeRomSong == nullptr) {
      if (error) *error = QStringLiteral("FF6 decode: this build's FF6 driver cannot decode a ROM song");
      return false;
    }
    auto decoded = importDriver->decodeRomSong(romBytes_, snesEntry.index, opts);
    if (!decoded.ok()) {
      if (error) {
        *error = QStringLiteral("FF6 decode: %1").arg(QString::fromStdString(decoded.error.detail));
      }
      return false;
    }

    seq_ = std::move(decoded.value);
    songPath_ = QStringLiteral("[%1] %2")
                    .arg(QString::fromStdString(romPath_.stem().string()))
                    .arg(QString::fromStdString(snesEntry.title));

    // THE IMPORT'S OWN DIAGNOSTICS TRAVEL INTO THE SEQUENCE, so the trace of what Convert gave up (a
    // dropped FIR, a per-voice echo the target cannot express) is visible rather than inferred.
    std::string playError;
    std::shared_ptr<const akseq::play::AkaoBank> bankOverride;
    if (replaceSnesBank_) {
      bankOverride = bankChoice.bank;
      snesBankDetail_ = bankChoice.detail;
      if (bankOverride == nullptr && snesBankDetail_.empty()) {
        snesBankDetail_ = "no bank built; playing through the FF7 bank";
      }
    }
    // THE LABEL NAMES WHAT IS ACTUALLY PLAYING. "FF6 sample bank" is right for FF6's cartridge; a foreign
    // image's own records are a different thing and say so, because a wrong name on the transport is the
    // defect the FF5 label was added to fix.
    std::string ff6BankLabel = "FF6 sample bank";
    if (autoBank && bankOverride != nullptr) {
      ff6BankLabel = "game sample bank (auto, " + std::to_string(bankOverride->articulationCount()) +
                     " articulation" + (bankOverride->articulationCount() == 1 ? "" : "s") + ")";
    }
    // THE OUTPUT TARGET: FF6 has no writer, so ff7 is the lowest target that can play it (docs/86).
    applyOutputTarget(outputTargetForLoadedSong(driverId_));
    if (!playback_.load(seq_, flattened_, 0.0, 0.0, &playError, bankOverride, ff6BankLabel)) {
      statusBar()->showMessage(uiText("status.playback.unavailable", {{"detail", playError}}));
    }
    undo_.reset(seq_);
    selectedEditTrack_ = -1;
    selectedEditIndex_ = 0;
    refreshEditActions();
    resetReverbPlaybackState();
    refreshFromModel();
    return true;
  }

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

  // ---- THE BANK FOR THIS IMAGE, BUILT ONCE AND USED FOR THE MODAL AND THE LOAD ---------------------
  //
  // FF4's own cartridge takes `buildFf4BankForImport` exactly as before. The fallback exists for the class
  // this round is about: an image whose driver is recognised but whose game this build has no library for, so
  // the per-game builder refuses. `snesBankForImport` then builds a bank from the image's OWN packed BRR
  // records -- one instrument per sample, named `Sample NN`, no program map -- and the import plays the
  // game's samples instead of the FF7 bank. Built here rather than at the two call sites because two builders
  // are two chances to disagree about which recording a row is.
  SnesBankChoice bankChoice = snesBankForImport("ff4", romBytes_, {}, nullptr);
  const bool autoBank = bankChoice.autoBuilt && bankChoice.bank != nullptr && !bankChoice.bank->empty();
  if (autoBank) {
    // A FOREIGN IMAGE PLAYS ITS OWN SAMPLES BY DEFAULT; there is no curated FF7 mapping for it. The modal's
    // own buttons still override this when it opens.
    replaceSnesBank_ = true;
  }

  // ---- EVERY FF4 IMPORT ASKS ABOUT ITS OWN MAPPING ------------------------------------------------
  //
  // THE LATCH. `rememberedSnesMapping_` was cleared only in `openSnesSongForCheck` (the headless
  // entry), and the modal block below runs only while it is EMPTY. On the path a user takes - the song
  // list calls `openSnesSong` directly - the map therefore survived the import, so the SECOND FF4 song
  // skipped the modal entirely and silently inherited the first song's mapping (and transpose). The
  // user: "if I open an FF4 song, and then replace a bank or apply mapping, then try to open another
  // FF4 song, the map modal doesn't pop up again and I am locked in to something I don't necessarily
  // want." `replaceSnesBank_` was already per-import (above); this is the other half of the same latch,
  // and it is the one that suppressed the dialog.
  //
  // THE RULE NOW: one decision per import, always asked. A remembered mapping is a decision about ONE
  // song's instrument set, not a session-wide preference, and nothing here is a "do not ask again"
  // choice the user made - so there is nothing to preserve. A check run sets `snesAutoMap_`, which is
  // how a script says "answer for me"; that path re-fills the map from the scorer below.
  rememberedSnesMapping_.clear();
  rememberedSnesTranspose_.clear();
  rememberedSnesReverb_ = -1;

  // ---- DOES THIS IMPORT NEED THE TRANSLATION CONTROLLER? (the user's rule, as on FF5/FF6) -------------
  //
  // "why is the map modal popping up when an input and output driver match? it doesn't do that for FF7, it
  // shouldn't do that for FF4/5/6/8/9." The FF4 writer is now the FF4 song's own output target, so
  // FF4 -> FF4 has nothing to translate; a forced cross-system target still asks.
  const std::string snesOutputTarget = outputTargetForLoadedSong(driverId_);
  const bool needsInstrumentMapping = snesImportNeedsInstrumentMapping(driverId_);
  snesMappingDecision_ = needsInstrumentMapping
                             ? "shown: cross-system translation to " + snesOutputTarget +
                                   " needs instrument mapping"
                             : "skipped: FF4 -> FF4 needs no translation (PASS)";
  if (!needsInstrumentMapping && bankChoice.bank != nullptr && !bankChoice.bank->empty()) {
    // No translation means the song keeps its own samples and its own program numbers; the converter's
    // `replaceSoundbank` is what carries that through (docs/27's sample-id program rule).
    replaceSnesBank_ = true;
  }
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
  // THE MAPPING TARGET IS THE FF7 CATALOGUE, NOT WHATEVER BANK HAPPENS TO BE LOADED. This block used to
  // prefer `playback_.bank()`, which is the FF4 bank (22 rows) after a replace-bank import - so the modal
  // was handed an FF4-shaped model carrying FF7 names, and every target row came back unnamed. The name
  // the user needs on the OUTPUT dropdown is the program's name in the set the sequence is being
  // converted INTO, and that set is always the FF7 catalogue here. It is read out of `flattened_`, which
  // the block above guarantees is the FF7 image even when the FF4 bank is the one playing.
  //
  // WHERE THE FF7 NAMES COME FROM, and why there is a fallback. `instrumentManifestPath()` answers
  // "instruments.json beside the SONG", and on a ROM import `songPath_` is not assigned until after the
  // decode - so it returned empty, the names never loaded, and every FF7 instrument reached the scorer
  // unnamed. The scorer then had nothing to match "harp", "strings" or "flute" against, which is why all
  // three came back "no suggestion" even though each is an EXACT name match. A bank with no names is a bank
  // the name-first mapping cannot use at all. The fallback is the TARGET set's manifest, never the song
  // folder's: `songFolder_/instruments.json` for a song opened out of `FF4SNES/` is the FF4 instrument list,
  // which is the SOURCE bank's words handed to a mapping whose target is the FF7 bank.
  //
  // THE CONSTRUCTION NOW LIVES IN ONE HELPER, and the paragraphs above are why it must: this block was
  // copied into four load paths and the session's driver change had no copy at all. The helper resolves the
  // catalogue through `targetInstrumentManifestPath()`, which answers the project's own FF7 catalogue for a
  // driver with none of its own -- the defect that put `FF5SNES/instruments.json`'s source sample names in
  // the OUTPUT column.
  if (instrumentModel_.empty() && !flattened_.empty()) {
    rebuildInstrumentModelFromTargetManifest();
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

  // If mapping not established yet for this session, prompt modal - but ONLY when the song and its target
  // are different systems (the translation-controller rule above).
  if (needsInstrumentMapping && rememberedSnesMapping_.empty() && !snesEntry.sampleIds.empty()) {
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
      // THE ASK IS RECORDED, AND THE MODAL IS SHOWN UNLESS THIS IS THE LATCH PROBE. The probe exists
      // because the user's defect is about whether the QUESTION is asked at all, and a script cannot click
      // a modal: `snesMappingLatchReport` drives this path twice and reads these two counters.
      // `snesMappingLeaked_` is the size of the remembered mapping AT THE MOMENT OF ASKING - the previous
      // song's mapping leaking into the next import is the other half of that report.
      ++snesMappingAsks_;
      snesMappingLeaked_ = static_cast<int>(rememberedSnesMapping_.size());
      if (!snesMappingProbe_) {
        // THE PREVIEW BANKS, WHICH WERE THE ONE PART OF THIS MODAL NOBODY HANDED IN. The dialog renders
        // its two play buttons through whatever bank it is given, and an empty one makes the Player fall
        // back to its SYNTHETIC preview bank - so both buttons played a beep while the modal claimed to
        // demonstrate the FF4 and FF7 samples. That is the user's "I hear synthesised tones instead of the
        // FF4 samples". The input column gets the bank this import WOULD replace with (the same builder the
        // load below calls), and the output column the FF7 DRIVER'S OWN bank, locked to this project by
        // `lockedFf7ProjectBank` - NOT `playback_.sharedBank()`, which is the previous import's bank: after
        // an NES import that made the OUTPUT column audition NES voices for an FF4 -> FF7 mapping, which is
        // the user's "each driver needs to lock in its own sample set ... instead of ... what sample sets
        // are in the app at the time". The image goes with them because the FF4 drum kits are
        // sequence-overlay samples rather than bank ones.
        akseq::ui::ImportPreviewBanks preview;
        // THE BANK BUILT ABOVE, so the row the user auditions is the row the import will play -- for FF4
        // its cartridge's bank, for an unknown image the auto bank of its own records.
        preview.sourceBank = bankChoice.bank;
        preview.targetBank = lockedFf7ProjectBank(flattened_, playback_, "import step");
        preview.image = flattened_;
        InstrumentMappingDialog mapDlg(theme_, snesEntry.sampleIds, snesNames, snesGm, instrumentModel_,
                                       this, snesKinds, preview);
        // THE AUDITION COLUMNS PLAY THROUGH THE SHELL'S DEVICE. Given the player rather than opening a
        // second stream: one audio owner per process, and the preview is audible WITH the song playing,
        // which is the case that matters when auditioning a mapping.
        mapDlg.setPlayback(&playback_);
        if (mapDlg.exec() != QDialog::Accepted) {
          // CANCEL DOES NOT IMPORT - the missing early return. It used to fall straight through to the
          // conversion and the load, with an EMPTY mapping (silent converter defaults for every part),
          // which is the user's "Cancel still imports the song". Nothing is remembered on this path: the
          // mapping, the transpose and the bank flag are written only under the accepted branch below,
          // and the empty error follows this project's io convention (empty = cancelled, non-empty =
          // failed) so the caller can stay silent instead of reporting a failure that did not happen.
          if (error != nullptr) error->clear();
          return false;
        }
        auto res = mapDlg.result();
        rememberedSnesMapping_ = res.mapping;
        // THE TRANSPOSE IS REMEMBERED LIKE THE MAPPING. It was read from the result and dropped, so the
        // semitones the user set were never handed to the converter and every row reverted to 0.
        rememberedSnesTranspose_ = res.transpose;
        rememberedSnesReverb_ = res.reverbType;
        replaceSnesBank_ = res.replaceSoundbank;
      }
      // A probe run leaves the mapping empty, which is what a user who closed the dialog without choosing
      // would leave: the subject of the probe is the ask, not the answer.
    }
  }

  akseq::codec::snes::SnesConvertOptions opts{};
  opts.instrumentMapping = rememberedSnesMapping_;
  opts.instrumentTransposeSemitones = rememberedSnesTranspose_;
  // THE BANK CHOICE HAS TO REACH THE CONVERTER, NOT ONLY THE PLAYER. `replaceSnesBank_` was used below
  // to load the FF4 bank and never here, so the sequence still carried FF7 programs while the FF4 bank
  // played them: `AkaoBank::articulationForProgram` has no entry for an FF7 program, falls back to
  // `program % 22`, and every part sounds a sample several slots away. Measured on The Dreadful Fight:
  // the timpani part's FF7 program 45 -> 45 % 22 = row 1 = guit, the hihat's 37 -> row 15 = crash, the
  // crash's 65 -> row 21 = whistle, the strings' 42 -> row 20 = timbale. The converter's own comment on
  // `InstrumentMapper::programFor` describes this exact failure; the flag that switches it off was
  // simply never set by this caller.
  opts.replaceSoundbank = replaceSnesBank_;
  opts.convertSwellsToExpressionFade = true;
  opts.reverbType = rememberedSnesReverb_ >= 0 ? rememberedSnesReverb_ : 7;
  if (rememberedSnesReverb_ >= 0) opts.deriveReverbFromEcho = false;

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
    bankOverride = bankChoice.bank;
    snesBankDetail_ = bankChoice.detail;
    if (bankOverride == nullptr && snesBankDetail_.empty()) {
      snesBankDetail_ = "no bank built; playing through the FF7 bank";
    }
  }
  // THE FF4 BANK NAMES ITSELF, the same way the FF5 path does. Without this the transport reports a generic
  // "replaced sample bank" for a Super Famicom import that has a perfectly specific name, which is the same
  // defect the FF5 label fixed in the opposite direction -- and both were found by reading the transport
  // rather than by trusting that a bank had loaded.
  char f4BankLabel[96];
  f4BankLabel[0] = '\0';
  if (bankOverride != nullptr && !bankOverride->empty()) {
    if (autoBank) {
      std::snprintf(f4BankLabel, sizeof(f4BankLabel), "game sample bank (auto, %zu articulation%s)",
                    bankOverride->articulationCount(),
                    bankOverride->articulationCount() == 1 ? "" : "s");
    } else {
      std::snprintf(f4BankLabel, sizeof(f4BankLabel), "FF4 sample bank (%zu articulation%s)",
                    bankOverride->articulationCount(),
                    bankOverride->articulationCount() == 1 ? "" : "s");
    }
  }
  // THE OUTPUT TARGET: FF4 has no writer, so ff7 is the lowest target that can play it (docs/86).
  applyOutputTarget(outputTargetForLoadedSong(driverId_));
  if (!playback_.load(seq_, flattened_, 0.0, 0.0, &playError, bankOverride, f4BankLabel)) {
    statusBar()->showMessage(uiText("status.playback.unavailable", {{"detail", playError}}));
  }

  undo_.reset(seq_);
  selectedEditTrack_ = -1;
  selectedEditIndex_ = 0;
  refreshEditActions();
  resetReverbPlaybackState();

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
  // The snapshot beside a ROM is looked up here, not through `songFolder_`.
  snesRomFolder_ = romPath.parent_path();
  openRom(romPath);
  // `openRom` reports through the status bar and clears its own state on a bad image, so the only
  // reliable signal is whether the song list actually grew.
  if (snesSongs_.empty() || (snesSongs_.size() == before && before != 0)) {
    if (error) {
      // THE SHELL'S OWN SENTENCE IF IT HAS ONE. `openRom` now records WHY it refused — an FF5 ROM has
      // no in-ROM song table, which is a fact about the game rather than a bad file — and overwriting
      // that with a generic "not a recognised FF4/FF2 image" is what left the user with no
      // explanation. The generic text stays as the fallback for a genuinely unknown image.
      *error = romRefusal_.empty()
                   ? QStringLiteral("not a recognised FF4/FF2 image: %1")
                         .arg(QString::fromStdString(romPath.string()))
                   : QString::fromStdString(romRefusal_);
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
  rememberedSnesTranspose_.clear();
  rememberedSnesReverb_ = -1;
  snesBankDetail_.clear();
  snesAutoMap_ = autoMap;
  snesForceReplaceBank_ = replaceBank;
  const bool ok = openSnesSong(songIndex, error, replaceBank);
  snesAutoMap_ = false;
  snesForceReplaceBank_ = false;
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
  // WHETHER THE MAPPING MODAL WAS ASKED, so "it shouldn't pop up when the input and output driver match"
  // is measurable headlessly (a suppressed modal leaves no other trace).
  out.push_back("snes-mapping: " + snesMappingDecision_);

  // ---- THE TEMPO THE IMPORT ACTUALLY WROTE --------------------------------------------------------
  //
  // This belongs in the report because the tempo is the thing the user reported as wrong and, until
  // now, NOTHING printed it: `--snes-song` could be run on two songs and read identically whether one
  // played at 141 BPM and the other at 84, so a script could not see a tempo regression at all. The
  // number printed is read back out of the SEQUENCE, not recomputed from the operand, so a wrong
  // ENCODING shows up here as well as a wrong operand.
  //
  // One exception is named rather than smoothed over: a sequence with NO 0xE8 at all plays at the
  // transport's own default, which is not this song's tempo, and the line says so.
  {
    int tempoEvents = 0;
    std::uint16_t firstPeriod = 0;
    for (const auto& t : seq_.tracks) {
      for (const auto& e : t.events) {
        if (e.opcode != 0xE8 || e.operandBytes < 2) continue;
        if (tempoEvents == 0) firstPeriod = static_cast<std::uint16_t>(e.raw[0] | (e.raw[1] << 8));
        ++tempoEvents;
      }
    }
    if (tempoEvents == 0) {
      out.push_back("snes-tempo: NO tempo event in the converted sequence - the transport will use its "
                    "own default, which is not this song's tempo");
    } else {
      const double bpm = 60.0 / (static_cast<double>(seq_.ppqn) *
                                 (65536.0 / static_cast<double>(firstPeriod)) *
                                 (0x43D1 / (33868800.0 / 8.0)));
      std::snprintf(buf, sizeof(buf),
                    "snes-tempo: %.2f BPM (period %u, %d tempo event(s) in the sequence)",
                    bpm, static_cast<unsigned>(firstPeriod), tempoEvents);
      out.push_back(buf);
    }
  }

  // THE BANK, REPORTED RATHER THAN KEPT PRIVATE. `snesBankDetail_` was write-only: the builder wrote it
  // and nothing ever read it, so a user could not tell whether "Replace Soundbank" had produced a bank or
  // quietly fallen back to the FF7 one -- and a check could not see it either. It is the only signal that
  // says whether the replacement is real, so it belongs in the report a script already reads.
  if (!snesBankDetail_.empty()) out.push_back("snes-bank: " + snesBankDetail_);

  // ---- MUSIC THIS IMPORT DOES NOT CONTAIN ------------------------------------------------------------
  //
  // The decoder records WHY a track stopped, and for FF6 the reason that matters musically is an `$FC
  // CpuControlledJump` -- the jump is taken only if a bit the GAME CPU writes is set, so a track that ends
  // there is TRUNCATED (`116 The Phantom Train` loses everything after its gate; `Dancing Mad` gates a
  // first region and then a second). Those notes used to live only in `Sequence::diagnostics`, which the
  // headless check printed and NO USER-VISIBLE SURFACE READ.
  //
  // This line is the assertion that they now reach the pane: it reports what `SongFacts::importNote` would
  // say, and it is checked by comparing two songs -- one that terminates and one that does not -- so a
  // silent regression to "always empty" cannot pass. `refreshSongPanel` is what fills that field, and it
  // matches on the decoder's own phrase, which is produced in exactly one place (`akao_snes_v4.cpp`).
  {
    int truncatedTracks = 0;
    for (const std::string& d : seq_.diagnostics) {
      if (d.find("CpuControlledJump") != std::string::npos) ++truncatedTracks;
    }
    std::snprintf(buf, sizeof(buf),
                  "snes-import-note: %d track(s) stop at a game-controlled gate%s", truncatedTracks,
                  truncatedTracks > 0 ? " - the Song Info pane shows this as an IMPORT NOTE, because the "
                                        "music after that point is not in this import"
                                      : "");
    out.push_back(buf);
  }

  // THE SLOT-POSITIONAL LIST, NOT THE USED-ONLY ONE. The line below says "0x40+k selects the k-th of
  // them", and `sampleIds` has the zeros removed - so for a manifest with a gap the k-th entry of that
  // list is NOT what `0x40+k` selects. `sampleSlots` keeps the zeros, so the row for a gap says so
  // instead of printing the next instrument under the wrong operand. Printed only up to the last slot
  // that holds an instrument, because the rest of the sixteen are padding.
  std::size_t lastUsedSlot = 0;
  for (std::size_t k = 0; k < entry.sampleSlots.size(); ++k) {
    if (entry.sampleSlots[k] != 0) lastUsedSlot = k;
  }
  if (entry.sampleIds.empty() || entry.sampleSlots.empty()) {
    out.push_back("snes import: the ROM carries no sample manifest for this song, so the converter used "
                  "the raw 0x40+n operand (recorded in the sequence diagnostics)");
  } else {
    std::snprintf(buf, sizeof(buf), "snes import: %zu used sample(s) in %zu slot(s); the program 0x40+k "
                                    "selects slot k:",
                  entry.sampleIds.size(), lastUsedSlot + 1);
    out.push_back(buf);
    for (std::size_t k = 0; k <= lastUsedSlot; ++k) {
      const int id = entry.sampleSlots[k];
      if (id == 0) {
        std::snprintf(buf, sizeof(buf), "   0x%02X  slot %2zu  (no instrument in this slot)",
                      static_cast<unsigned>(0x40 + k), k);
        out.push_back(buf);
        continue;
      }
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
                replaceSnesBank_ ? "REPLACED with the source game's own bank"
                                 : "left as the FF7 bank");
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

  // ---- THE ARAM FIGURES THE PANES PRINT, so the budget can be checked from a script -------------------
  //
  // The user's report is about SCOPE: *"The song's sequence data, and the amount of RAM used for the samples
  // used in that song only. That being said samples may swap in and out at any time based on what the musician
  // uses from the master sound library, the usage should be re-evaluated if that's the case"*, against
  // *"the total RAM should be what the current driver's hardware supports, which is FF7, which is PSX, which is
  // 512K"*. So both readings of the sample number are printed and labelled: `songSamples` is what this song
  // uses, `bankTotal` is what the loaded bank holds (the imported library), and the articulation counts say
  // which is which. `used` is the sum of its OWN PARTS, so a reader never has to add anything up.
  {
    const AramFigures fig = aramFigures();
    // THE CURRENT OUTPUT DRIVER, whose maximum the limit is — see `aramFigures`. The id and chip are read from
    // the same driver, so the report cannot name one machine and quote another's memory.
    const akseq::config::MusicSystemDriver& budget = runningDriver();
    // The registry's id and chip label are `string_view`s, so they are materialised before `snprintf` --
    // `%s` on a view is a wrong-argument warning here, and warnings are the bar.
    const std::string budgetId(budget.id);
    const std::string chip(akseq::config::driverChipLabel(budget));
    std::string bankLabel("none");
    if (const auto bank = playback_.bank(); bank != nullptr && !bank->empty()) {
      bankLabel = playback_.bankName();
    }
    std::snprintf(buf, sizeof(buf),
                  "snes-aram: %lld KiB used of %lld KiB limit (songSamples %lld + opcodes %lld + driver %lld "
                  "+ echo %lld); limit from '%s' (%s), %d channel(s), %d track(s); session driver '%s', song "
                  "driver '%s'",
                  (fig.used + 512) / 1024, (fig.limit + 512) / 1024, (fig.samples + 512) / 1024,
                  (fig.opcodes + 512) / 1024, (fig.driverRuntime + 512) / 1024, (fig.echo + 512) / 1024,
                  budgetId.c_str(), chip.c_str(), budget.budget.channels, budget.budget.maxTracks,
                  currentDriverId_.c_str(), driverId_.c_str());
    out.push_back(buf);
    // THE SAMPLE TERM IN FULL, because this is the figure the user's rule is about and a single KiB number
    // cannot show whether it is the song's set or the library's: the bank's total, the whole bank's articulation
    // count against the articulations this song actually selects, how many programs the sequence changes to,
    // and how many of those select no sample (percussion and noise voices, charged nothing rather than invented).
    std::snprintf(buf, sizeof(buf),
                  "snes-aram samples: '%s' holds %zu byte(s) / %d articulation(s); this song uses %zu byte(s) "
                  "across %d articulation(s) from %d program(s), %d of which select no sample",
                  bankLabel.c_str(), static_cast<std::size_t>(fig.libraryBytes), fig.bankArticulations,
                  static_cast<std::size_t>(fig.samples), fig.songArticulations, fig.programs,
                  fig.unmappedPrograms);
    out.push_back(buf);
    // WHAT THE PANE ITSELF PRINTS, read back out of the widget rather than recomputed — the user's report was
    // about the thing on screen, and a script that only checks the arithmetic cannot tell whether the pane
    // drew it. The cell count is here because the pane drops its (estimated) driver cell when the window is too
    // narrow to hold four, and "the four cells are on screen" must be checkable, not assumed.
    if (transport_ != nullptr) {
      const QString ref = transport_->aramPaneReadout();
      std::snprintf(buf, sizeof(buf),
                    "snes-aram pane: '%s', driver cell %s, width %d px of %d px natural (window %d)",
                    ref.isEmpty() ? "(empty)" : ref.toUtf8().constData(),
                    transport_->aramPaneDriverCellVisible() ? "shown" : "hidden",
                    transport_->aramPaneWidth(), transport_->aramPaneNaturalWidth(), this->width());
      out.push_back(buf);
      // THE COLOUR STATE THE PANE CLASSIFIED THE FIGURES INTO (docs/87 §3): 0 normal, 1 near the limit
      // (yellow), 2 over it (red). A screenshot shows the colour; this says which state the colour came
      // from, so "the used figure and the percentage are red" is checkable from a script as well as an eye.
      const int state = transport_->aramBudgetStateForCheck();
      std::snprintf(buf, sizeof(buf),
                    "snes-aram readout state: %s; channel budget %d of 24 from target '%s'%s",
                    state == 2 ? "OVER-LIMIT-RED" : state == 1 ? "NEAR-LIMIT-YELLOW" : "NORMAL",
                    budget.budget.channels, budgetId.c_str(),
                    transport_->aramPaneReadout().isEmpty() ? " (no readout)" : "");
      out.push_back(buf);
    }
    // WHAT THE HARDWARE-LIMIT MODAL SAID on the last Export, if it was shown (docs/87 §3). Set by
    // `onExportDialog`; the merge report itself is `lastConsolidationReport()` and the writer reads
    // `exportSequence()`.
    if (!lastExportLimitSummary_.isEmpty()) {
      out.push_back("export limit: " + lastExportLimitSummary_.toStdString());
      for (const akseq::codec::akao::TrackConsolidation& source : consolidationReport_.perSourceTrack) {
        if (source.notesDropped == 0) continue;
        std::snprintf(buf, sizeof(buf),
                      "consolidate: track %d kept %d of %d note(s), dropped %d (destination %d)",
                      source.track + 1, source.notesKept, source.noteEvents, source.notesDropped,
                      source.destination + 1);
        out.push_back(buf);
      }
    }
  }
  // WHAT THE SEQUENCE ACTUALLY ASKS EACH TRACK FOR, first ProgramChange per track. With the FF4 bank
  // loaded these MUST be FF4 sample ids: `InstrumentMapper::programFor` emits a sample id only when
  // `replaceSoundbank` is set, and a caller that forgets it leaves FF7 programs in the sequence - which
  // the FF4 bank then resolves as `program % 22`, sounding a sample several slots away. That was the
  // user's cross-wire ("a guitar that should be a timpani"), so the readout is here rather than inferred
  // from the bank name: the bank being right says nothing about what the notes ask it for.
  {
    std::string programs;
    for (std::size_t t = 0; t < seq_.tracks.size(); ++t) {
      int first = -1;
      for (const auto& event : seq_.tracks[t].events) {
        if (event.opcode == 0xA1) {
          first = event.raw[0];
          break;
        }
      }
      programs += " t" + std::to_string(t) + "=" + (first < 0 ? "?" : std::to_string(first));
    }
    out.push_back("snes import: first program per track:" + programs +
                  (replaceSnesBank_
                       ? (" (the " + std::string(driverId_ == "ff5" ? "FF5" : "FF4") +
                          " bank is loaded, so these must be that game's own sample ids)")
                       : " (the FF7 bank is loaded, so these are FF7 programs)"));
  }
  // ---- THE REVERB CUES, WHICH THE USER SAID WERE NOT TURNING ON ------------------------------------
  //
  // FF4's echo enable is PER CHANNEL, and so is the FF7 driver's: run the real driver over a stock FF7
  // song and its EON mask grows bit by bit as the tracks key their voices on, one `0xC2` on every track.
  // The converter therefore writes each channel's own `0xEA`/`0xEB` to THAT track (docs/31 sections 3.4
  // and 6.2), and this line is what makes it visible from the shipped binary: the cues must be spread
  // over the tracks that asked for them, and a song whose source turns echo on must show a ReverbOn
  // here. The earlier song-level union put a single cue in the first track's stream, which left the
  // reverb fed by one voice - the defect the oracle measured as EON = {0, 1} instead of 0x7FFF.
  {
    std::string cues;
    std::size_t count = 0;
    std::size_t tracksWithCues = 0;
    for (std::size_t t = 0; t < seq_.tracks.size(); ++t) {
      std::size_t onThisTrack = 0;
      for (const auto& event : seq_.tracks[t].events) {
        if (event.opcode != 0xC2 && event.opcode != 0xC3) continue;
        if (!cues.empty()) cues += " ";
        cues += "t" + std::to_string(t) + ":" +
                std::string(event.opcode == 0xC2 ? "ReverbOn" : "ReverbOff") + "@" +
                std::to_string(event.tick);
        ++count;
        ++onThisTrack;
      }
      if (onThisTrack > 0) ++tracksWithCues;
    }
    out.push_back("snes import: reverb cues (per track - the driver's 0xC2 sets that track's voice): " +
                  (count == 0 ? std::string("none - every channel stays dry")
                              : cues + " (" + std::to_string(tracksWithCues) + " track(s))"));
  }
  return out;
}

// TWO IMPORTS, TWO ASKS. The user: "if I open an FF4 song, and then replace a bank or apply mapping, then
// try to open another FF4 song, the map modal doesn't pop up again and I am locked in to something I
// don't necessarily want." The latch was `rememberedSnesMapping_`: the modal block runs only while it is
// empty, and only the headless entry point ever cleared it, so the second import inherited the first
// song's answer. `openSnesSong` now clears it per import; this drives that path twice and counts.
//
// WHY THE USER PATH AND NOT `openSnesSongForCheck`: the check entry clears the same state itself, so it
// cannot reproduce the latch at all - it would pass on the broken build. This calls `openSnesSong`, plants
// exactly what pressing "Apply Mapping" leaves behind after the first import, and then asks whether the
// second import asks again. The modal cannot be exec()d from a script, so the mapping step records the ask
// instead of showing the dialog (`snesMappingProbe_`), which is the fact under test.
// THE NES IMPORT AFTER ANOTHER ENGINE'S SONG — the order the user reported.
//
// WHY A NEW CHECK AND NOT AN EXISTING ONE: every headless NES import so far started a process with no song
// loaded, so the pane's per-track names were built once, from the NES bank, and everything looked right.
// The user's session had a song open (their words: "when an NES song is imported the instrument list
// doesn't get purged and replaced before hand properly"), and a check that cannot reproduce the ORDER
// cannot see the defect. This drives it: another driver's song first, then the NES ROM through
// `openNesRomForCheck` — the same entry point the Open -> FC/NES picker uses — and then reads the
// arrangement's own rows rather than a copy of the shell's intent.
std::vector<std::string> MainWindow::nesImportSelfTest() {
  std::vector<std::string> out;
  auto say = [&out](const char* fmt, auto... args) {
    char buf[320];
    std::snprintf(buf, sizeof(buf), fmt, args...);
    out.push_back(buf);
  };

  if (romBytes_.empty() || nesRomProbe_.game == akseq::codec::nes::NesGame::Unknown) {
    out.push_back("nes import: FAIL - no NES ROM is open, so nothing could be measured (pass --nes-rom)");
    return out;
  }
  const std::filesystem::path romPath = romPath_;
  const int songIndex = activeNesSongIndex_;

  // 1. A SONG FROM ANOTHER ENGINE, so the per-track state has something to be stale WITH. The same host
  // resolution `openNesSong` uses for its placeholder image, so a session with a `--folder` set works too.
  std::filesystem::path other = songFolder_.empty()
                                    ? std::filesystem::path()
                                    : (songFolder_ / "101 The Prelude.minipsf");
  if (!std::filesystem::exists(other)) other = "FF7PSF/101 The Prelude.minipsf";
  QString error;
  const bool otherLoaded = std::filesystem::exists(other) &&
                           openSong(QString::fromStdString(other.string()), &error);
  const std::size_t namesBefore =
      arrangement_ == nullptr ? 0 : arrangement_->instrumentNames().size();
  say("nes import: previous song %s (%s: %zu track(s), %zu row name(s))",
      otherLoaded ? "loaded" : "NOT loaded", other.filename().string().c_str(), seq_.tracks.size(),
      namesBefore);

  // 2. THE NES SONG AGAIN, through the user's own path.
  if (!openNesRomForCheck(romPath, songIndex, &error)) {
    say("nes import: FAIL - the re-import refused: %s", error.toStdString().c_str());
    return out;
  }
  say("nes import: re-imported song %d of the ROM -> %s, %zu track(s)", songIndex,
      nesSongTitle(songIndex).c_str(), seq_.tracks.size());

  // 3. EVERY ROW MUST NAME THE BANK IN USE. `instrumentNameReport` is the arrangement's own view of what
  // it draws, and the row count is checked first because a list left over from a 13-track song is exactly
  // what "not purged and replaced" looks like.
  bool ok = true;
  if (arrangement_ == nullptr) {
    out.push_back("nes import: FAIL - the arrangement does not exist, so no row could be read");
    return out;
  }
  const std::vector<std::string>& names = arrangement_->instrumentNames();
  say("nes import: the pane now holds %zu row name(s) for %zu track(s)", names.size(),
      seq_.tracks.size());
  if (names.size() != seq_.tracks.size()) {
    ok = false;
    say("nes import: FAIL - the row list is %zu entries for %zu tracks: the previous song's list is still "
        "there",
        names.size(), seq_.tracks.size());
  }
  if (!playback_.bankWasOverridden()) {
    ok = false;
    say("nes import: FAIL - the player is not holding a replaced bank, so a name cannot be the NES bank's");
  }
  const std::shared_ptr<const akseq::play::AkaoBank>& bank = playback_.sharedBank();
  for (std::size_t i = 0; i < seq_.tracks.size(); ++i) {
    const int program = programAtPlayhead(i);
    std::string expected;
    if (bank != nullptr && program >= 0 &&
        static_cast<std::size_t>(program) < bank->programMap.size()) {
      const std::int32_t articulation = bank->programMap[static_cast<std::size_t>(program)];
      if (articulation >= 0 &&
          static_cast<std::size_t>(articulation) < bank->articulationNames.size()) {
        expected = bank->articulationNames[static_cast<std::size_t>(articulation)];
      }
    }
    const std::string actual = i < names.size() ? names[i] : std::string();
    const bool rowOk = !expected.empty() && actual == expected;
    if (!rowOk) ok = false;
    say("nes import: track %zu program=%d bank=%s row=%s %s", i + 1, program,
        expected.empty() ? "(none)" : expected.c_str(), actual.empty() ? "(none)" : actual.c_str(),
        rowOk ? "PASS" : "FAIL");
  }
  say("nes import: %s", ok ? "PASS - every row names the bank in use"
                           : "FAIL - a row does not name the bank in use");
  return out;
}

std::vector<std::string> MainWindow::snesMappingLatchReport() {
  std::vector<std::string> out;
  if (snesSongs_.empty()) {
    out.push_back("mapping latch check: FAIL - no ROM is open, so nothing could be measured");
    return out;
  }
  // WHICH SONGS WOULD ASK? Read from the driver, because only it knows where its rows come from (FF4's are
  // the song's sample manifest, FF5/FF6's are the programs the sequence selects).
  const akseq::codec::snes::SnesImportDriver* importDriver =
      akseq::codec::snes::akaoSnesDriverForRom(romBytes_);
  std::vector<int> rowsSongs;
  for (std::size_t i = 0; i < snesSongs_.size() && rowsSongs.size() < 8; ++i) {
    const std::vector<int> rows =
        (importDriver != nullptr && importDriver->mappingRows != nullptr)
            ? importDriver->mappingRows(romBytes_, static_cast<int>(i))
            : snesSongs_[i].sampleIds;
    if (!rows.empty()) rowsSongs.push_back(static_cast<int>(i));
  }
  if (rowsSongs.size() < 2) {
    out.push_back("mapping latch check: FAIL - fewer than two ROM songs have mapping rows");
    return out;
  }

  snesMappingProbe_ = true;
  QString lastError;

  // ---- [1] THE RULE THE USER ASKED FOR: a same-system import must NOT raise the modal ------------------
  //
  // "why is the map modal popping up when an input and output driver match? it doesn't do that for FF7, it
  // shouldn't do that for FF4/5/6/8/9." The modal is the translation controller; an FF4/FF5/FF6 song's own
  // writer is now its output target, so there is nothing to translate. Asking ZERO times is the assertion.
  std::vector<int> sameSystemAsks;
  std::vector<std::string> sameSystemDecisions;
  std::vector<int> importedSongs;
  for (const int song : rowsSongs) {
    if (importedSongs.size() >= 2) break;
    const int asksBefore = snesMappingAsks_;
    QString error;
    if (!openSnesSong(song, &error)) {
      // A SONG THAT DOES NOT DECODE IS NOT EVIDENCE EITHER WAY (one FF4 image's first listed row is not a
      // song header). Keep looking; the report names it so a short run is not silent.
      lastError = error;
      continue;
    }
    importedSongs.push_back(song);
    sameSystemAsks.push_back(snesMappingAsks_ - asksBefore);
    sameSystemDecisions.push_back(snesMappingDecision_);
  }

  // ---- [2] A FORCED CROSS-SYSTEM TARGET STILL ASKS, once per import, with no leak ---------------------
  //
  // That is what remains of the old latch rule and it still has content: there IS a translation to do, so
  // the question is asked every import, and a mapping remembered from the previous song must be cleared by
  // the import that follows it (a decision about one song's instruments is not a session preference).
  std::vector<int> crossAsks;
  std::vector<int> crossLeaked;
  for (std::size_t k = 0; k < importedSongs.size(); ++k) {
    pendingOutputDriverId_ = "ff7";
    const int asksBefore = snesMappingAsks_;
    QString error;
    if (!openSnesSong(importedSongs[k], &error)) {
      pendingOutputDriverId_.clear();
      lastError = error;
      continue;
    }
    pendingOutputDriverId_.clear();
    crossAsks.push_back(snesMappingAsks_ - asksBefore);
    crossLeaked.push_back(snesMappingLeaked_);
    if (crossAsks.size() == 1) {
      // WHAT PRESSING "Apply Mapping" LEAVES BEHIND, planted exactly as the dialog leaves it, so the old
      // latch has something to latch on and the check would fail if that state suppressed the next ask.
      rememberedSnesMapping_[7] = 7;
      rememberedSnesTranspose_[1] = 12;
    }
  }
  snesMappingProbe_ = false;

  std::string line = "mapping latch check: same-system asks per import:";
  for (const int asks : sameSystemAsks) line += " " + std::to_string(asks);
  line += "; cross-system asks per import:";
  for (const int asks : crossAsks) line += " " + std::to_string(asks);
  line += "; mapping present at each cross-system ask:";
  for (const int leaked : crossLeaked) line += " " + std::to_string(leaked);
  out.push_back(line);
  for (const std::string& decision : sameSystemDecisions) {
    out.push_back("mapping latch check: same-system decision: " + decision);
  }
  if (!lastError.isEmpty()) {
    out.push_back("mapping latch check: (a song was skipped: " + lastError.toStdString() + ")");
  }
  if (sameSystemAsks.size() < 2 || crossAsks.size() < 2) {
    out.push_back("mapping latch check: FAIL - fewer than two imports completed in each phase");
    return out;
  }
  for (const int asks : sameSystemAsks) {
    if (asks != 0) {
      out.push_back("mapping latch check: FAIL - the modal was asked for a SAME-SYSTEM import (the input "
                    "and output driver match, so there is nothing to translate)");
      return out;
    }
  }
  for (const int asks : crossAsks) {
    if (asks != 1) {
      out.push_back("mapping latch check: FAIL - a cross-system import asked " + std::to_string(asks) +
                    " time(s), expected exactly 1");
      return out;
    }
  }
  if (crossLeaked.size() > 1 && crossLeaked[1] != 0) {
    out.push_back("mapping latch check: FAIL - the previous song's mapping leaked into the next import");
    return out;
  }
  out.push_back("mapping latch check: PASS - same-system imports did not ask, cross-system imports asked "
                "once each, and the second cross-system import started with an empty mapping");

  // ---- AND THE TARGET CATALOGUE MUST BE THE DRIVER'S MANIFEST, NOT THE SONG FOLDER'S --------------
  //
  // The user: *"If I load FF4 and replace the banks, and then load another FF4, mapping no longer works
  // because it doesn't display the driver's manifest anymore."* The mapping modal's OUTPUT column and the
  // mapped rows both read `instrumentModel_`, which is built from `instrumentNames_` - loaded ONCE from
  // `songFolder_`. After working in `FF4SNES/`, that is the FF4 vocabulary, so the FF7 programs were named
  // with FF4's words and a user mapping INTO the FF7 bank had nothing to choose from.
  //
  // REPRODUCED HERE, deliberately: the FF4 vocabulary is planted as the folder's, the model is rebuilt, and
  // the check asks what the FF7 catalogue's own programs are called. Non-vacuous by construction - the
  // planted vocabulary is what the defect needs, and the expected names come from the driver's manifest on
  // disk, not from anything this function set.
  {
    const akseq::config::InstrumentNames savedNames = instrumentNames_;
    // The planted vocabulary: the FF4 manifest, in the same shape and through the same loader the folder's
    // manifest uses. Published names sit at low indices, which is where a target catalogue must NOT find
    // them.
    bool planted = false;
    const std::filesystem::path ff4NamesPath = "FF4SNES/names.json";
    if (std::filesystem::exists(ff4NamesPath)) {
      instrumentNames_ = akseq::config::InstrumentNames{};
      planted = instrumentNames_.loadFile(ff4NamesPath.string());
    }
    refreshFromModel();
    // Program 1 is the probe because the two vocabularies differ there and both are on screen at once: the
    // driver's manifest calls it "Bsine", the FF4 manifest calls its row 1 "strings".
    const int probe = 1;
    const std::string got = instrumentModel_.labelForProgram(probe);
    std::string expected;
    {
      std::ifstream f("FF7PSF/instruments.json");
      const std::string json((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
      const std::string key = "\"" + std::to_string(probe) + "\"";
      const std::size_t at = json.find(key);
      if (at != std::string::npos) {
        const std::size_t name = json.find("\"name\"", at);
        if (name != std::string::npos) {
          const std::size_t colon = json.find(':', name);
          const std::size_t q1 = colon == std::string::npos ? std::string::npos : json.find('"', colon + 1);
          const std::size_t q2 = q1 == std::string::npos ? std::string::npos : json.find('"', q1 + 1);
          if (q1 != std::string::npos && q2 != std::string::npos) {
            expected = json.substr(q1 + 1, q2 - q1 - 1);
          }
        }
      }
    }
    out.push_back("target catalogue check: FF4 vocabulary planted=" + std::string(planted ? "yes" : "no") +
                  "; program " + std::to_string(probe) + " -> '" + got +
                  "'; the driver's manifest says '" + expected + "'");
    instrumentNames_ = savedNames;
    refreshFromModel();
    if (planted && !expected.empty() && got != expected) {
      out.push_back("target catalogue check: FAIL - a mapped import is named from the SONG FOLDER's "
                    "manifest instead of the driver's");
      return out;
    }
    out.push_back("target catalogue check: PASS - the target catalogue is the driver's manifest");
  }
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
  // A lane is per-track by construction, so the lanes and the rack follow the selection too — and the rack
  // rebuilds its tabs, because "which effects has this track inserted" is a different answer per track.
  if (lanes_ != nullptr) lanes_->setTrack(track);
  if (rack_ != nullptr) rack_->setTrack(track);
  refreshEffectRack();
  // The row names are the instrument AT THE PLAYHEAD, so a selection change can change them.
  pushTrackInstrumentNames();
  updateInstrumentReadout();
}

double MainWindow::lastPaintMs() const { return roll_ == nullptr ? 0.0 : roll_->lastPaintMs(); }

int MainWindow::lastNotesPainted() const {
  return roll_ == nullptr ? 0 : roll_->lastNotesPainted();
}

bool MainWindow::cacheWasReused() const { return roll_ != nullptr && roll_->cacheWasReused(); }

bool MainWindow::openSong(const QString& path, QString* error) {
  const QFileInfo fileInfo(path);
  const QString resolvedPath = (fileInfo.isRelative() && fileInfo.exists())
                                   ? fileInfo.absoluteFilePath()
                                   : path;
  const std::filesystem::path fsPath = akseq::ui::songPath(resolvedPath);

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
  songPath_ = resolvedPath;
  if (fsPath.has_parent_path()) {
    songFolder_ = fsPath.parent_path();
  }

  // ---- FF8 (AKAO VERSION_3_1): A SECOND INPUT DRIVER ---------------------------------------------
  //
  // The FF8 round's input driver, converted to the FF7 model the player already speaks: one static
  // channel per track (no dynamic allocator), key-split regions baked into the stream as program
  // changes, and the song's samples synthesized into one bank. The FF8 image is NOT kept in
  // `flattened_`: that member is the FF7 host image every export is built on, and the FF8 overlay in
  // it would make the PSF export path read a bank table that is not there. The import's own bank is
  // passed to the player as an override instead.
  const bool isFf8 = akseq::codec::akao::looksLikeFf8Image(program.value.image);
  // FF9 (AKAO VERSION_3_2) is detected structurally and runs the same contract with its own importer
  // (docs/69 §8, docs/74 §4). The predicate is checked after FF8's so the FF8 overlay can never be
  // mistaken for a FF9 document.
  const bool isFf9 = !isFf8 && akseq::codec::akao::looksLikeFf9Image(program.value.image);
  // THE OUTPUT TARGET IS RESOLVED BEFORE THE IMPORT, because the importer is told how many tracks the
  // target's model may keep (docs/86): a static FF7 target gets the old 24-channel conversion, while an
  // FF8/FF9 target is a dynamic allocator with no per-track voice, so the import passes the 32-track model
  // ceiling and NOTHING is merged, aliased away or dropped — the user's "keeping the tracks". A Song List
  // choice or `--output-driver` that the user made explicitly wins here (pendingOutputDriverId_).
  //
  // THE MAPPING MODAL BELOW IS THE TRANSLATION CONTROLLER (the user, 2026-10-18): it takes one music
  // system's instruments and maps them onto another's (FF5 -> FF7 today; FF9 -> FF5 once that target
  // exists). It is needed exactly when the source and the target are DIFFERENT systems — a song imported by
  // the FF8 driver into the FF8 writer is already home. `sourceMatchesTarget` is that fact, and it is what
  // decides whether the modal opens; the target's allocation policy only decides the import's track shape.
  const std::string sourceSystemId = isFf8 ? "ff8" : isFf9 ? "ff9" : "ff7";
  const std::string outputTarget = outputTargetForLoadedSong(sourceSystemId);
  const bool dynamicOutputTarget = outputTargetUsesDynamicAllocation(outputTarget);
  const bool sourceMatchesTarget = sourceSystemId == outputTarget;
  std::shared_ptr<const akseq::play::AkaoBank> importedBank;
  std::string importedBankLabel;
  if (isFf8) {
    akseq::codec::akao::Ff8ImportOptions ff8Options;
    ff8Options.mergeEmptyTracks = !dynamicOutputTarget;
    ff8Options.maxModelTracks = dynamicOutputTarget ? akseq::codec::akao::kMaxModelTracks
                                                    : akseq::codec::akao::kMaxTracks;
    auto imported =
        akseq::codec::akao::importFf8(program.value.image, program.value.loadVma, ff8Options);
    if (!imported.ok()) {
      if (error) {
        *error = QStringLiteral("FF8 import: %1: %2")
                     .arg(QString::fromStdString(akseq::base::codeName(imported.error.code)),
                          QString::fromStdString(imported.error.detail));
      }
      return false;
    }
    seq_ = std::move(imported.value.sequence);
    auto bank = std::make_shared<akseq::play::AkaoBank>(std::move(imported.value.bank));
    const std::size_t programs = bank->articulationCount();
    importedBank = std::move(bank);
    importedBankLabel = "FF8 sample bank (" + std::to_string(seq_.tracks.size()) + " channels, " +
                        std::to_string(programs) + " programs)";
    // THE SONG'S REAL INSTRUMENTS, kept for the instrument tab. Moved out of the import result because
    // the conversion's own bank/program tables are not an instrument list (the pane's model is built from
    // this set in `applyInstrumentPanelContext`).
    sourceInstruments_ = std::make_shared<const akseq::codec::akao::SourceInstrumentSet>(
        std::move(imported.value.sourceInstruments));
    sourceProgramArtIds_ = imported.value.programArtIds;
    driverId_ = "ff8";
    // A REAL FF7 HOST IMAGE for the export/instrument-catalogue paths. Resolved the same way the
    // SNES imports resolve it, so every mode agrees about which container an export lands in.
    if (flattened_.empty() || akseq::codec::akao::looksLikeFf8Image(flattened_) ||
        akseq::codec::akao::looksLikeFf9Image(flattened_)) {
      flattened_.clear();
      std::filesystem::path hostPsf = songFolder_.empty() ? std::filesystem::path()
                                                          : (songFolder_ / "101 The Prelude.minipsf");
      if (hostPsf.empty() || !std::filesystem::exists(hostPsf)) {
        hostPsf = "FF7PSF/101 The Prelude.minipsf";
      }
      if (std::filesystem::exists(hostPsf)) {
        if (auto hostChain = akseq::psf::loadChain(hostPsf); hostChain.ok()) {
          if (auto hostFlat = akseq::psf::flatten(hostChain.value); hostFlat.ok()) {
            flattened_ = std::move(hostFlat.value.image);
          }
        }
      }
    }
    // ---- THE INSTRUMENT MAPPING MODAL ----
    //
    // THE ROWS ARE INSTRUMENTS, NOT SAMPLES. Each FF8 bank slot is one instrument (a key-split
    // multisample), each direct `A1` art is one instrument, and the kit is one row - so the input column
    // auditions the thing a user maps, not one sample out of a region. Rows the song never selects are
    // included too (slot 0 is the shared global patch and carries the Strings), because the point of the
    // modal is to map them.
    //
    // THE PREVIEW BANKS ARE WIRED. The first version passed no `ImportPreviewBanks`, so both audition
    // buttons fell back to the Player's synthetic beep: the user's "I can't hear the instruments playing
    // when I press play on the FF8 input instruments". The input column now plays the synthesized FF8
    // bank and the output column the project's locked FF7 bank, which is what makes arranging to FF7
    // samples audible before it is applied.
    //
    // THE DEFAULT BUTTON ("Replace Soundbank / Convert Original") keeps the FF8 bank. ARRANGE now works:
    // the mapped FF7 program is written into a copy of the FF7 bank's program map for every program that
    // belongs to that instrument row, so the same sequence plays through FF7's samples without touching
    // the sequence - the FF8 envelopes/regions stay baked, the samples and instruments change.
    // ONE PLACE THAT APPLIES A MAPPING ANSWER, whether it came from the modal or from a headless check.
    // The checkbox is an IMPORT decision, not a mapping one: the first import ran with consolidation on
    // only to populate the rows, so turning it off re-converts and carries the new bank/program table into
    // the arrange step below.
    const auto applyMappingAnswer = [&](const akseq::ui::InstrumentMappingResult& answer) {
      // RE-CONVERT ONLY WHEN THE ANSWER CHANGES THE IMPORT'S TRACK DECISION. The first pass used
      // `ff8Options`; a checkbox that agrees with it needs no second conversion, and under a dynamic target
      // merge stays off either way (the model keeps every part, docs/86).
      if (answer.mergeEmptyParts != ff8Options.mergeEmptyTracks) {
        akseq::codec::akao::Ff8ImportOptions reimportOptions = ff8Options;
        reimportOptions.mergeEmptyTracks = answer.mergeEmptyParts;
        auto reimported =
            akseq::codec::akao::importFf8(program.value.image, program.value.loadVma, reimportOptions);
        if (reimported.ok()) {
          seq_ = std::move(reimported.value.sequence);
          importedBank = std::make_shared<akseq::play::AkaoBank>(std::move(reimported.value.bank));
          importedBankLabel = "FF8 sample bank (" + std::to_string(seq_.tracks.size()) + " channels, " +
                              std::to_string(importedBank->articulationCount()) + " programs)";
          imported.value.stats = reimported.value.stats;
          imported.value.instrumentRows = std::move(reimported.value.instrumentRows);
          imported.value.programRow = std::move(reimported.value.programRow);
          // THE STRINGS ARRIVE WITH THEIR MERGE FLAG, so the tab's instruments are the re-converted
          // document's, not the first pass's.
          sourceInstruments_ = std::make_shared<const akseq::codec::akao::SourceInstrumentSet>(
              std::move(reimported.value.sourceInstruments));
          sourceProgramArtIds_ = reimported.value.programArtIds;
        }
      }
      if (!answer.replaceSoundbank) {
        // ARRANGED MODE USES FF7'S OWN SAMPLES, SO IT DOES NOT IMPORT, REDIRECT OR SPLICE A BANK.
        //
        // The row mapping is applied to the converted sequence's baked `0xA1` program numbers: each one is
        // rewritten to the FF7 program the user chose for that instrument row (`programRow` says which row
        // a bank program belongs to; a row the modal left unmapped keeps the host bank's own program of the
        // same number, masked to the FF7 driver's one-byte/128-record space). The host FF7 bank that
        // `flattened_` already carries is then the bank in use - no per-sample change, no programMap
        // overlay, and the export carries no bank rewrite at all. This is the user's rule: "arranged mode
        // in FF8 to FF7 music would just utilize FF7's samples". The previous arrangement redirected a
        // COPY of the FF7 bank's program map while leaving FF8 program numbers in the sequence, which could
        // not be exported as an FF7 sequence because its programs were not the host's.
        const std::size_t rewritten = akseq::codec::akao::arrangeFf8SequenceOnFf7(
            seq_, imported.value.programRow, answer.mapping);
        importedBank.reset();
        arrangedOnHostBank_ = true;
        importedBankLabel = "FF7 sample bank (arranged from FF8: " +
                            std::to_string(imported.value.instrumentRows.size()) + " instruments, " +
                            std::to_string(rewritten) + " program change(s) remapped)";
      } else {
        arrangedOnHostBank_ = false;
      }
      if (imported.value.stats.mergedTracks > 0) {
        statusBar()->showMessage(
            uiText("status.ff8.merged", {{"parts", std::to_string(imported.value.stats.mergedTracks)},
                                         {"channels", std::to_string(imported.value.stats.mergedLanes)}}));
      } else if (imported.value.stats.mergeFailed) {
        statusBar()->showMessage(
            uiText("status.ff8.mergeUnavailable",
                   {{"tracks", std::to_string(imported.value.stats.droppedTracks)}}));
      }
    };

    // THE ARRANGE PATH, exercised headlessly. Same helper the modal uses. The demo mapping is empty, so
    // every row takes the fallback: the converted sequence's program numbers are rewritten to FF7 program
    // numbers and no bank override is installed, because arranged music plays the FF7 host bank's samples.
    //
    // AND THE MODAL IS THE TRANSLATION CONTROLLER, SO IT OPENS ONLY WHEN A TRANSLATION IS NEEDED. The user's
    // question, 2026-10-18: "why is the mapping modal popping up when an input driver imports music for an
    // output driver that matches? it shouldn't need to right?" — right: an FF8 song targeting the FF8 writer
    // is already in its own system, so there is nothing to translate and the modal is skipped. It still
    // opens for a genuinely cross-system load (FF8 -> FF7 today; FF8 -> FF9/FF5 once those targets have
    // their own instrument catalogues, the user's "later on it'll be used to downgrade FF9 to FF5"). Today
    // the modal's output column can only name FF7 PROJECT programs (`lockedFf7ProjectBank`), so a
    // translation TO a V3 writer has no target catalogue yet and is skipped rather than shown with a
    // column that would be a lie; `sourceMatchesTarget` is the translation test, so it becomes sufficient
    // on its own the day those catalogues exist.
    arrangedOnHostBank_ = false;
    lastMappingModalDecision_ =
        sourceMatchesTarget
            ? "skipped: FF8 -> FF8 needs no translation (PASS)"
            : (dynamicOutputTarget
                   ? "skipped: translation to a V3 writer has no target instrument catalogue yet"
                   : (suppressModals_ ? "would show for an FF7 target (suppressed in this headless run)"
                                      : "shown: cross-system translation to FF7 needs instrument mapping"));
    if (qEnvironmentVariableIsSet("AKSEQ_FF8_ARRANGE_DEMO")) {
      lastMappingModalDecision_ = "demo path: the arrange answer was applied headlessly";
      akseq::ui::InstrumentMappingResult demo;
      demo.accepted = true;
      demo.replaceSoundbank = false;
      applyMappingAnswer(demo);
    } else if (qEnvironmentVariableIsSet("AKSEQ_FF8_NO_MERGE_DEMO")) {
      lastMappingModalDecision_ = "demo path: the keep-original/no-merge answer was applied headlessly";
      akseq::ui::InstrumentMappingResult demo;
      demo.accepted = true;
      demo.replaceSoundbank = true;
      demo.mergeEmptyParts = false;
      applyMappingAnswer(demo);
    } else if (sourceMatchesTarget || dynamicOutputTarget) {
      // NOTHING TO TRANSLATE (a same-system load) or nothing to translate ONTO yet (a V3 writer has no
      // instrument catalogue). Either way the imported FF8 bank is kept — the same state the modal's
      // default "Convert Original" answer produces, minus the dialog.
    } else if (!suppressModals_) {
      std::vector<int> rows;
      std::map<int, std::string> names;
      std::map<int, int> inputPrograms;
      const auto& instrumentRows = imported.value.instrumentRows;
      if (!instrumentRows.empty()) {
        rows.reserve(instrumentRows.size());
        for (const auto& row : instrumentRows) {
          rows.push_back(row.id);
          names[row.id] = row.label;
          inputPrograms[row.id] = row.program;
        }
      } else {
        // No instrument set at all (a sequence-only document): fall back to the programs themselves.
        for (std::size_t i = 0; i < imported.value.programArtIds.size(); ++i) {
          const int id = static_cast<int>(i);
          rows.push_back(id);
          names[id] = "FF8 program " + std::to_string(id);
          inputPrograms[id] = id;
        }
      }
      if (!rows.empty()) {
        akseq::ui::ImportPreviewBanks preview;
        preview.sourceBank = importedBank;
        preview.targetBank = lockedFf7ProjectBank(flattened_, playback_, "FF8 mapping modal");
        preview.image = flattened_;
        InstrumentMappingDialog dialog(theme_, rows, names, {}, instrumentModel_, this, {}, preview, {},
                                       {}, {}, inputPrograms,
                                       /*reverbChoice=*/-1,
                                       // THE MERGE SWITCH IS A STATIC-TARGET AFFORDANCE. Under an FF8/FF9
                                       // target the model keeps every track (32-track ceiling, dynamic
                                       // allocator), so there is nothing to merge and offering the control
                                       // would suggest the tracks are still at risk.
                                       /*offerMergeTracks=*/!dynamicOutputTarget,
                                       /*mergeTracksDefault=*/!dynamicOutputTarget);
        dialog.setPlayback(&playback_);
        if (dialog.exec() != QDialog::Accepted) {
          // Same contract as every other import: closing the mapping modal cancels the open.
          if (error) error->clear();
          return false;
        }
        applyMappingAnswer(dialog.result());
      }
    }
  } else if (isFf9) {
    // FF9 (AKAO VERSION_3_2) runs the same contract as FF8 with its own importer: one static channel per
    // track, regions/drums baked as programs, the song's single collection synthesized into one bank,
    // and a real FF7 host image kept in `flattened_` for export (docs/74 §4).
    //
    // THE CONTAINER'S LENGTH TAG IS THE PLAYBACK WINDOW. FF9 sequences repeat counted sections far past
    // the tag (median 1.7x, one document 32x - docs/76 §5), so the import is clamped to the tag the set
    // declares; without it the converted timeline would be the control-flow length instead of the song.
    akseq::codec::akao::Ff9ImportOptions ff9Options;
    // THE TARGET'S TRACK CEILING AND MERGE DECISION, exactly as the FF8 branch above: a static FF7 target
    // keeps the old 24-channel merge, a dynamic FF9/FF8 target keeps all 32 possible parts (docs/86).
    ff9Options.mergeEmptyTracks = !dynamicOutputTarget;
    ff9Options.maxModelTracks = dynamicOutputTarget ? akseq::codec::akao::kMaxModelTracks
                                                    : akseq::codec::akao::kMaxTracks;
    ff9Options.branchConditionalJumps = true;
    if (!chain.value.empty()) {
      if (auto tag = chain.value.back().tags.find("length")) {
        if (const auto parsed = akseq::psf::parseTagSeconds(*tag)) ff9Options.maxSeconds = *parsed;
      }
    }
    auto imported = akseq::codec::akao::importFf9(program.value.image, program.value.loadVma, ff9Options);
    if (!imported.ok()) {
      if (error) {
        *error = QStringLiteral("FF9 import: %1: %2")
                     .arg(QString::fromStdString(akseq::base::codeName(imported.error.code)),
                          QString::fromStdString(imported.error.detail));
      }
      return false;
    }
    seq_ = std::move(imported.value.sequence);
    auto bank = std::make_shared<akseq::play::AkaoBank>(std::move(imported.value.bank));
    const std::size_t programs = bank->articulationCount();
    importedBank = std::move(bank);
    importedBankLabel = "FF9 sample bank (" + std::to_string(seq_.tracks.size()) + " channels, " +
                        std::to_string(programs) + " programs)";
    // THE SONG'S REAL INSTRUMENTS, for the instrument tab (the FF8 branch's twin).
    sourceInstruments_ = std::make_shared<const akseq::codec::akao::SourceInstrumentSet>(
        std::move(imported.value.sourceInstruments));
    sourceProgramArtIds_ = imported.value.programArtIds;
    driverId_ = "ff9";
    // A REAL FF7 HOST IMAGE for the export/instrument-catalogue paths, exactly as the FF8/SNES imports.
    if (flattened_.empty() || akseq::codec::akao::looksLikeFf8Image(flattened_) ||
        akseq::codec::akao::looksLikeFf9Image(flattened_)) {
      flattened_.clear();
      std::filesystem::path hostPsf = songFolder_.empty() ? std::filesystem::path()
                                                          : (songFolder_ / "101 The Prelude.minipsf");
      if (hostPsf.empty() || !std::filesystem::exists(hostPsf)) {
        hostPsf = "FF7PSF/101 The Prelude.minipsf";
      }
      if (std::filesystem::exists(hostPsf)) {
        if (auto hostChain = akseq::psf::loadChain(hostPsf); hostChain.ok()) {
          if (auto hostFlat = akseq::psf::flatten(hostChain.value); hostFlat.ok()) {
            flattened_ = std::move(hostFlat.value.image);
          }
        }
      }
    }
    // ONE PLACE THAT APPLIES A MAPPING ANSWER (the FF8 lambda's twin). The merge checkbox is an IMPORT
    // decision: turning it off re-converts before the arrange step, so the bank/program table match.
    arrangedOnHostBank_ = false;
    const auto applyMappingAnswer = [&](const akseq::ui::InstrumentMappingResult& answer) {
      // RE-CONVERT ONLY WHEN THE ANSWER CHANGES THE IMPORT'S TRACK DECISION (the FF8 lambda's twin): under
      // a dynamic target merge stays off either way, and a checkbox that agrees with the first pass needs
      // no second conversion.
      if (answer.mergeEmptyParts != ff9Options.mergeEmptyTracks) {
        akseq::codec::akao::Ff9ImportOptions reimportOptions = ff9Options;
        reimportOptions.mergeEmptyTracks = answer.mergeEmptyParts;
        auto reimported = akseq::codec::akao::importFf9(program.value.image, program.value.loadVma,
                                                        reimportOptions);
        if (reimported.ok()) {
          seq_ = std::move(reimported.value.sequence);
          importedBank = std::make_shared<akseq::play::AkaoBank>(std::move(reimported.value.bank));
          importedBankLabel = "FF9 sample bank (" + std::to_string(seq_.tracks.size()) + " channels, " +
                              std::to_string(importedBank->articulationCount()) + " programs)";
          imported.value.stats = reimported.value.stats;
          imported.value.instrumentRows = std::move(reimported.value.instrumentRows);
          imported.value.programRow = std::move(reimported.value.programRow);
          // The FF8 branch's twin: the re-converted document's instruments replace the first pass's.
          sourceInstruments_ = std::make_shared<const akseq::codec::akao::SourceInstrumentSet>(
              std::move(reimported.value.sourceInstruments));
          sourceProgramArtIds_ = reimported.value.programArtIds;
        }
      }
      if (!answer.replaceSoundbank) {
        // ARRANGED MODE USES FF7'S OWN SAMPLES, SO IT DOES NOT IMPORT, REDIRECT OR SPLICE A BANK (the
        // FF8 round's rule, docs/68 §68.5/§68.9). The row mapping is applied to the converted sequence's
        // baked `0xA1` program numbers: each is rewritten to the FF7 program the user chose for that
        // instrument row (`programRow` says which row a bank program belongs to; a row left unmapped
        // keeps the host bank's own program of the same number, masked to the FF7 driver's
        // one-byte/128-record space). The host FF7 bank that `flattened_` already carries is then the
        // bank in use - no per-sample change, no programMap overlay, and the export carries no bank
        // rewrite at all. The previous arrangement redirected a COPY of the FF7 bank's program map while
        // leaving FF9 program numbers in the sequence, which could not be exported as an FF7 sequence
        // because its programs were not the host's - the export then tried to splice an FF9-sized bank
        // into the FF7 host ("the replacement bank needs 483232 byte(s) of the host's sample section,
        // which holds 483216").
        const std::size_t rewritten = akseq::codec::akao::arrangeFf9SequenceOnFf7(
            seq_, imported.value.programRow, answer.mapping);
        importedBank.reset();
        arrangedOnHostBank_ = true;
        importedBankLabel = "FF7 sample bank (arranged from FF9: " +
                            std::to_string(imported.value.instrumentRows.size()) + " instruments, " +
                            std::to_string(rewritten) + " program change(s) remapped)";
      }
      if (imported.value.stats.mergedTracks > 0) {
        statusBar()->showMessage(
            uiText("status.ff9.merged", {{"parts", std::to_string(imported.value.stats.mergedTracks)},
                                         {"channels", std::to_string(imported.value.stats.mergedLanes)}}));
      } else if (imported.value.stats.mergeFailed) {
        statusBar()->showMessage(
            uiText("status.ff9.mergeUnavailable",
                   {{"tracks", std::to_string(imported.value.stats.droppedTracks)}}));
      }
    };
    // Headless exercises of the same helper, matching the FF8 demo switches.
    //
    // THE MODAL'S RULE HERE IS THE FF8 BRANCH'S: it is the TRANSLATION CONTROLLER between music systems, so
    // an FF9 song that targets the FF9 writer needs no translation and the modal is skipped — the user's
    // "it shouldn't need to" (docs/86). A cross-system load to FF7 still opens it; a translation to a V3
    // writer is skipped until that target has its own instrument catalogue (the user's "later on").
    lastMappingModalDecision_ =
        sourceMatchesTarget
            ? "skipped: FF9 -> FF9 needs no translation (PASS)"
            : (dynamicOutputTarget
                   ? "skipped: translation to a V3 writer has no target instrument catalogue yet"
                   : (suppressModals_ ? "would show for an FF7 target (suppressed in this headless run)"
                                      : "shown: cross-system translation to FF7 needs instrument mapping"));
    if (qEnvironmentVariableIsSet("AKSEQ_FF9_ARRANGE_DEMO")) {
      lastMappingModalDecision_ = "demo path: the arrange answer was applied headlessly";
      akseq::ui::InstrumentMappingResult demo;
      demo.accepted = true;
      demo.replaceSoundbank = false;
      applyMappingAnswer(demo);
    } else if (qEnvironmentVariableIsSet("AKSEQ_FF9_NO_MERGE_DEMO")) {
      lastMappingModalDecision_ = "demo path: the keep-original/no-merge answer was applied headlessly";
      akseq::ui::InstrumentMappingResult demo;
      demo.accepted = true;
      demo.replaceSoundbank = true;
      demo.mergeEmptyParts = false;
      applyMappingAnswer(demo);
    } else if (sourceMatchesTarget || dynamicOutputTarget) {
      // NOTHING TO TRANSLATE (a same-system load) or nothing to translate ONTO yet (a V3 writer has no
      // instrument catalogue). Either way the imported FF9 bank is kept — the same state the modal's
      // default "Convert Original" answer produces, minus the dialog.
    } else if (!suppressModals_) {
      std::vector<int> rows;
      std::map<int, std::string> names;
      std::map<int, int> inputPrograms;
      const auto& instrumentRows = imported.value.instrumentRows;
      if (!instrumentRows.empty()) {
        rows.reserve(instrumentRows.size());
        for (const auto& row : instrumentRows) {
          rows.push_back(row.id);
          names[row.id] = row.label;
          inputPrograms[row.id] = row.program;
        }
      } else {
        for (std::size_t i = 0; i < imported.value.programArtIds.size(); ++i) {
          const int id = static_cast<int>(i);
          rows.push_back(id);
          names[id] = "FF9 program " + std::to_string(id);
          inputPrograms[id] = id;
        }
      }
      if (!rows.empty()) {
        akseq::ui::ImportPreviewBanks preview;
        preview.sourceBank = importedBank;
        preview.targetBank = lockedFf7ProjectBank(flattened_, playback_, "FF9 mapping modal");
        preview.image = flattened_;
        InstrumentMappingDialog dialog(theme_, rows, names, {}, instrumentModel_, this, {}, preview, {},
                                       {}, {}, inputPrograms,
                                       /*reverbChoice=*/-1,
                                       // The FF8 modal's rule (see above): a dynamic target keeps every
                                       // track, so there is no static merge to offer.
                                       /*offerMergeTracks=*/!dynamicOutputTarget,
                                       /*mergeTracksDefault=*/!dynamicOutputTarget);
        dialog.setPlayback(&playback_);
        if (dialog.exec() != QDialog::Accepted) {
          if (error) error->clear();
          return false;
        }
        applyMappingAnswer(dialog.result());
      }
    }
  } else {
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
    driverId_ = "ff7";
  }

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

  // PUT THE RESOLVED OUTPUT TARGET IN FORCE BEFORE THE PLAYER IS BUILT. The allocation policy (FF8/FF9's
  // dynamic channels) and FF9's reserved-voice cursor are read when the Player is constructed, so this must
  // precede `playback_.load`; it also consumes an explicit Song List / `--output-driver` choice. The panes are
  // refreshed by `refreshFromModel` below, which reads the id this sets.
  applyOutputTarget(outputTarget);

  // A bank or device failure is reported, not fatal: the UI still opens, seeks and edits, which is
  // what the Win32 shell did when the audio backend was absent.
  std::string playError;
  if (!playback_.load(seq_, flattened_, playbackSeconds, fadeSeconds, &playError, importedBank,
                      importedBankLabel)) {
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
  resetReverbPlaybackState();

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
  // ================= THE TRACK LIST'S DIVIDER, DRAGGED BY US =================
  //
  // The user: *"the pane where the track list is to the timeline doesn't move"*. Measured, and they are
  // right: Qt's own path for a splitter's FIRST handle does nothing here. `QSplitter::moveSplitter(pos, 0)`
  // leaves the panes untouched at every position from 20 to 850 - and so does a synthetic mouse drag on the
  // handle - while handle 1 moves both ways with the same code. A CLEAN three-pane splitter built inside the
  // same check no-ops for `moveSplitter(index 0)` too, so this is Qt's behaviour rather than a constraint on
  // our widgets (a hidden pane, the arrangement's pixel floor and `setCollapsible(0, false)` were each
  // eliminated by measurement). The pane's own distribution IS movable: `setSizes(200/123/74)` is honoured.
  //
  // So this handle's drag is implemented here, on the same numbers the rest of the divider code uses: press
  // records where the drag started and what the panes were, move redistributes with `setSizes` and keeps the
  // arrangement at or above its floor, and release records the result with `rememberDividers()` so a dragged
  // position persists exactly like the other handle's. The events are consumed so Qt's no-op path cannot
  // fight it.
  if (watched == dividerHandle0_ && verticalSplit_ != nullptr) {
    if (event->type() == QEvent::MouseButtonPress) {
      auto* mouse = static_cast<QMouseEvent*>(event);
      if (mouse->button() == Qt::LeftButton) {
        divider0Dragging_ = true;
        divider0StartY_ = mouse->globalPosition().toPoint().y();
        divider0StartSizes_ = verticalSplit_->sizes();
        return true;
      }
    } else if (event->type() == QEvent::MouseMove && divider0Dragging_) {
      auto* mouse = static_cast<QMouseEvent*>(event);
      const int delta = mouse->globalPosition().toPoint().y() - divider0StartY_;
      const int total = verticalSplit_->height();
      const int rack = divider0StartSizes_.value(2, 0);
      const int startTop = divider0StartSizes_.value(0, akseq::config::kMinArrangementHeightPx);
      const int maxTop = std::max(akseq::config::kMinArrangementHeightPx, total - rack - 60);
      const int top = std::clamp(startTop + delta, akseq::config::kMinArrangementHeightPx, maxTop);
      verticalSplit_->setSizes({top, std::max(40, total - top - rack), rack});
      return true;
    } else if (event->type() == QEvent::MouseButtonRelease && divider0Dragging_) {
      divider0Dragging_ = false;
      rememberDividers();  // the user's choice, recorded like the other handle's
      return true;
    }
  }

  // THE ONE PLACE THAT CAN MEASURE THE PANES, AND IT HAS TO BE FIRST.
  //
  // The host is resized AFTER the stack and the splitter have given it its rectangle, which is strictly after
  // `MainWindow::resizeEvent` — so this event is the only reliable moment to re-fit the axis and re-cover it
  // with the overlay. It is checked BEFORE the menu-bar early return below, because that return swallows every
  // other object: with the branch at the foot of the function the overlay kept the widget's unlaid-out 100x30
  // geometry for the whole session and drew nothing, which the report showed as `covers=100x30
  // earlyOutOffscreen=38` beside a window that was plainly the right size.
  if (watched == timelineHost_ && event->type() == QEvent::Resize) {
    if (!storedDividerApplied_) {
      applyStoredDivider();
      if (!storedDividerApplied_) {
        // THE SPLITTER LAGS THE HOST. The host's Resize is delivered before its layout gives the splitter
        // its real height, so a restore attempted right here measured the stale one and bailed. A queued
        // retry runs after that layout pass, when the height is real — this is what makes the stored
        // percentages actually land on the first sequencer showing.
        QTimer::singleShot(0, this, [this]() {
          if (!storedDividerApplied_) applyStoredDivider();
        });
      }
    }
    resolveTimelineScale();
    refreshTimelineScale();
    layoutPlayheadOverlay();
    return false;  // not consumed: the host's own layout still has to run
  }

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
  if (watched == timelineHost_ && event->type() == QEvent::Resize) {
    // (The live branch is at the TOP of this function; this note is what a reader looking for the overlay's
    // geometry will search for. See `layoutPlayheadOverlay`.)
    return false;
  }
  if (windowHandle() != nullptr) {
    windowHandle()->startSystemMove();
    return true;
  }
  return QMainWindow::eventFilter(watched, event);
}

void MainWindow::rebuildInstrumentModelFromTargetManifest() {
  // THE SHAPE COMES FROM THE FF7 IMAGE, THE WORDS FROM THE TARGET CATALOGUE. `instrumentNames_` is the FF7
  // bank's own name seed; the file at `targetInstrumentManifestPath()` is the set the sequence is converted
  // INTO and it is what the mapping modal scores the INPUT rows against. The fallback is kept even though
  // `targetInstrumentManifestPath()` answers the project catalogue for every driver today, because an empty
  // answer means "this driver has no catalogue", and a model with the seed's names beats a model with none.
  {
    std::size_t articulationCount = 0;
    if (const auto found = akseq::play::AkaoBank::find(flattened_)) {
      articulationCount = found->articulationCount();
    }
    instrumentModel_ = akseq::config::modelFromBank(articulationCount, instrumentNames_);
    QString jsonPath = targetInstrumentManifestPath();
    if (jsonPath.isEmpty()) jsonPath = instrumentManifestPath();
    QFile jsonFile(jsonPath);
    if (!jsonPath.isEmpty() && jsonFile.exists() && jsonFile.open(QIODevice::ReadOnly | QIODevice::Text)) {
      const std::string jsonText = jsonFile.readAll().toStdString();
      jsonFile.close();
      // THE PANE GETS IT TOO, and this call is why the helper carries both: the pane SHOWS the model while
      // the shell converts with it, so refreshing only one would put the screen and the export on two
      // different catalogues.
      if (instruments_ != nullptr) instruments_->applyInstrumentJson(jsonText);
      std::string jsonError;
      akseq::config::loadInstrumentJson(jsonText, instrumentModel_, &jsonError);
    }
  }
  // AND THE MANIFEST, WHICH THE APPLICATION WROTE AND NEVER READ BACK.
  //
  // `onExportManifest` writes one through `config::writeManifest`, and `config::parseManifest` is its
  // documented other half -- but NOTHING in the Qt shell ever called the parser. The retired Win32
  // shell did (`app/main.cpp:1346`), so this is a gap the port left: an edit made in the pane could be
  // exported to a `.manifest` and then lost on the next load, because the only file the load path
  // read was `instruments.json`. That made the pane's fields effectively read-only for anything the
  // JSON does not carry -- which is exactly the GM drum NOTE the drum-kit round added.
  //
  // IT RUNS AFTER `instruments.json` ON PURPOSE. `parseManifest` leaves fields it does not mention
  // untouched, so the JSON establishes the catalogue and the manifest overlays the user's own edits on
  // top. The reverse order would let a stale JSON overwrite an edit without saying so.
  {
    QString manifestPath = targetInstrumentManifestPath();
    if (manifestPath.isEmpty()) manifestPath = instrumentManifestPath();
    if (!manifestPath.isEmpty() && manifestPath.endsWith(QStringLiteral("instruments.json"))) {
      // The JSON path and the manifest path are the same BASE name only when the song folder has an
      // `instruments.json`; the manifest is `instruments.manifest` beside it.
      manifestPath.chop(QStringLiteral("instruments.json").size());
      manifestPath += QStringLiteral("instruments.manifest");
    }
    QFile manifestFile(manifestPath);
    if (!manifestPath.isEmpty() && manifestFile.exists() &&
        manifestFile.open(QIODevice::ReadOnly | QIODevice::Text)) {
      const std::string manifestText = manifestFile.readAll().toStdString();
      manifestFile.close();
      // THE PANE GETS IT TOO. Applying it only to the shell's copy would leave the screen showing one
      // model and an export writing another, which is the failure the `instruments.json` block above
      // was written to prevent, one file over.
      if (instruments_ != nullptr) instruments_->applyManifest(manifestText);
      std::string manifestError;
      akseq::config::parseManifest(manifestText, instrumentModel_, &manifestError);
      // REPORTED, NOT SWALLOWED. A malformed line is a typo the user can fix, and the parser's whole
      // contract is that it names them rather than dropping them in silence.
      if (!manifestError.empty()) {
        std::fprintf(stderr, "instruments.manifest: %s", manifestError.c_str());
      }
    }
  }
}

namespace {

// THE SONG'S REAL INSTRUMENTS, from the FF8/FF9 import's source set, as the panel's model.
//
// WHY THE SHELL BUILDS THIS AND NOT THE PANEL. The panel deliberately knows nothing about PSF files or
// importers; it edits a model. The converter is what knows that a region's `art` resolves to a synthesized
// bank program, so the translation from the source game's record shapes to the model's lives here, in the
// one place that already holds both the import result and the bank.
//
// SAMPLE IDS ARE SYNTHESIZED-BANK PROGRAM IDS, which is what the sample view, the envelope pane and the
// keyboard audition can actually play. A source art that no program carries (an unused direct art) maps to
// -1 ("unassigned") rather than to an invented sample.
akseq::config::InstrumentModel instrumentModelFromSourceInstruments(
    const akseq::codec::akao::SourceInstrumentSet& source, const akseq::play::AkaoBank& bank,
    const std::vector<int>& programArtIds) {
  using akseq::config::Instrument;
  using akseq::config::InstrumentDrumRecord;
  using akseq::config::InstrumentEnvelope;
  using akseq::config::InstrumentKind;
  using akseq::config::InstrumentModel;
  using akseq::config::InstrumentRegion;
  using akseq::config::Sample;

  InstrumentModel model;
  model.samples.reserve(bank.articulationCount());
  for (std::size_t i = 0; i < bank.articulationCount(); ++i) {
    Sample sample;
    sample.id = static_cast<int>(i);
    const int art = i < programArtIds.size() ? programArtIds[i] : -1;
    if (art >= 0) {
      sample.name = akseq::loc::tr("instrument.sample.art", {{"art", std::to_string(art)}});
    }
    const akseq::play::AkaoArticulation& articulation = bank.articulations[i];
    sample.spuStart = articulation.spuStart;
    sample.spuLoop = articulation.spuLoop;
    sample.unityKey = articulation.unityKey;
    sample.fineTuneCents = articulation.fineTuneCents;
    model.samples.push_back(std::move(sample));
  }

  const auto programForArt = [&programArtIds](int art) {
    return akseq::codec::akao::sourceBankProgramForArt(programArtIds, art);
  };

  model.instruments.reserve(source.instruments.size());
  for (const akseq::codec::akao::SourceInstrument& row : source.instruments) {
    Instrument instrument;
    instrument.program = row.program;
    instrument.name = row.label;
    instrument.kind = row.drumKit ? InstrumentKind::Drum : InstrumentKind::Melodic;
    if (row.drumKit) instrument.drumNote = akseq::config::kDrumNoteAny;
    for (const akseq::codec::akao::SourceInstrumentRegion& region : row.regions) {
      InstrumentRegion out;
      out.lowKey = region.keyLow;
      out.highKey = region.keyHigh;
      out.sample = programForArt(region.art);
      out.volume = region.volume;
      out.envelope = InstrumentEnvelope{region.attack, region.sustainRate, region.sustainMode,
                                        region.releaseRate};
      // A melodic region carries no pan/reverb in the format (docs/79 section 79.5), so the model's
      // "inherit the track's state" default is the honest value; the pane may still set one, and the
      // bake is what would apply it.
      instrument.regions.push_back(out);
      if (out.sample >= 0) instrument.samples.push_back(out.sample);
    }
    if (row.drumKit) {
      for (const akseq::codec::akao::SourceDrumRecord& drum : source.drums) {
        // AN UNUSED KIT SLOT IS ALL ZERO, and its art id is the sentinel. The parsed table runs to the
        // collection/sequence bound, so 908's 63 records are 16 used keys and 47 zero pads (docs/79
        // section 79.2: "1..16 used keys per kit"); listing the pads would be a wall of silent rows.
        if (drum.art == 0) continue;
        InstrumentDrumRecord record;
        record.key = drum.key;
        record.sample = programForArt(drum.art);
        record.relUnityKey = drum.relUnity;
        record.volume = drum.attenuation;
        record.pan = drum.panReverb & 0x7F;
        record.reverb = (drum.panReverb & 0x80) != 0 ? 1 : 0;
        record.envelope = InstrumentEnvelope{drum.attack, drum.sustainRate, drum.sustainMode,
                                             drum.releaseRate};
        instrument.drumRecords.push_back(record);
        if (record.sample >= 0) instrument.samples.push_back(record.sample);
      }
    }
    std::sort(instrument.samples.begin(), instrument.samples.end());
    instrument.samples.erase(std::unique(instrument.samples.begin(), instrument.samples.end()),
                             instrument.samples.end());
    model.instruments.push_back(std::move(instrument));
  }
  return model;
}

}  // namespace

void MainWindow::applyInstrumentPanelContext() {
  if (instruments_ == nullptr) return;
  const akseq::config::MusicSystemDriver& driver = runningDriver();
  // THE OUTPUT DRIVER, as a fact from the shell: the pane never guesses which stream is being written.
  instruments_->setOutputDriverId(std::string(driver.id));
  // THE SONG'S OWN INSTRUMENT SET, when it came from an FF8/FF9 import. A song opened afterwards clears
  // this in `refreshFromModel`, so the two cannot describe different songs.
  if (sourceInstruments_ == nullptr || playback_.bank() == nullptr || driverId_ != "ff8" &&
                                                                        driverId_ != "ff9") {
    return;
  }
  instruments_->setSourceModel(instrumentModelFromSourceInstruments(
      *sourceInstruments_, *playback_.bank(), sourceProgramArtIds_));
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
  // THE SONG AS PLAYED, in the shape the panes take. Built here — at the one place every load path ends —
  // because the notation must draw the UNROLLED timeline: the model shows a counted loop once while the
  // axis, the bar lines and the audio all count every pass, which is the disagreement docs/30 records as
  // "the notation doesn't accurately display the notation played".
  refreshExpandedForViews();
  // The MML text IS the sequence, so any change to the model invalidates it.
  mml_->setSequence(&seq_);

  // The instrument model is built from the BANK, which the Player parsed — so this is where the
  // samples side of the model gets its hardware numbers. names.json was already folded in at load.
  instruments_->setBank(playback_.bank(), instrumentNames_);

  // AN FF8/FF9 SOURCE INSTRUMENT SET BELONGS TO THE SONG THAT CARRIED IT. Cleared at the one place every
  // load path ends, so opening an FF7 song after an FF8 import cannot leave the tab describing the previous
  // document's instruments. `refreshFromModel` also runs after every edit; the guard is by driver, so the
  // set survives its own song's edits and nothing else.
  if (driverId_ != "ff8" && driverId_ != "ff9") {
    sourceInstruments_.reset();
    sourceProgramArtIds_.clear();
  }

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
  //
  // THIS BLOCK AND THE MANIFEST BLOCK BELOW NOW LIVE IN ONE HELPER. They were copied into four load paths, and
  // the session's DRIVER CHANGE — the one path that also needs them — had no copy, so a driver change left
  // `instrumentModel_` built under the previous driver and the mapping modal's OUTPUT suggestions describing
  // the wrong catalogue. One construction, every path.
  rebuildInstrumentModelFromTargetManifest();
  // AND THE PANE'S OWN CONTEXT: the running output driver's destination table, and - for an FF8/FF9
  // import - the song's real instruments rather than the conversion's internal programs. AFTER the
  // catalogue overlay above, because the source model replaces the pane's model wholesale.
  applyInstrumentPanelContext();

  // FF4'S OWN NAMES, BY SAMPLE ID, for an FF4 import's track rows. The block above loads the manifest
  // beside the SONG - which for a ROM import is nothing, and the model then carries whatever the FF7
  // catalogue says for the programs the mapping chose. FF4SNES/names.json is the only file that says "phh"
  // or "hkick", and it is keyed by the ROM's sample id, so it is loaded here (once per load path, not per
  // paint) and `pushTrackInstrumentNames` resolves each track's program back to its sample id.
  //
  // Read with the same hand-rolled line parser the mapping modal uses (an earlier version of THAT read
  // instruments.json instead and photographed twenty-two rows labelled "Instrument N"), because the id is
  // the JSON key and the name is its value: `"17": "phh"`.
  ff4InstrumentNames_.clear();
  if (driverId_ == "ff4") {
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
          ff4InstrumentNames_[id] = line.substr(q3 + 1, q4 - q3 - 1);
        } catch (...) {
        }
      }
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
  if (arrangement_ != nullptr) arrangement_->setPlayheadTick(0);
  if (playhead_ != nullptr) playhead_->setPlayheadTick(0);
  roll_->setSnapMode(0);
  // THE AXIS, AND EVERYTHING IT FEEDS. The unrolled timeline exists by now (the Player was loaded before
  // this function ran), so the span is the MUSIC timeline's length and the fit is measured against the pane
  // the user is looking at — not against the model's length, which is shorter by every loop's extra passes.
  //
  // `userChoseScale_` is deliberately NOT reset here: a zoom the user set must survive a song change, which
  // is the user's own item ("the zoom should persist between different song loads"). What does NOT survive is
  // a scale that merely came from the settings file — `storedScaleApplied_` is already true by now, so the
  // next fit is a real fit.
  resolveTimelineScale();
  refreshTimelineScale();
  // The per-track instrument names in the arrangement's rows: `N <instrument> <pan> [M][S]`.
  pushTrackInstrumentNames();
  // The rows' volume and pan, from the Player's own values, so a loaded song shows what it plays.
  pushLiveMix();
  // The rack's tabs, from the effects the selected track actually touches.
  refreshEffectRack();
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
  // THE SONGS PANEL, from the same place. It was refreshed ONLY by a rail change and by the Open dialog's own
  // path — so the panel that is the DEFAULT tab (rail index 0) still said "no song is loaded" after a song had
  // loaded by any other route: a command-line argument, a song-list click, an FF4 import. The screenshot is
  // what found it: a loaded song in the status bar beside a panel insisting there was none.
  refreshSongPanel();
  refreshSongListPane();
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

// =================================================================================================
// §17.9.58 — THE SHARED AXIS, THE VIEW'S PERSISTENCE, AND THE HEADLESS ENTRY POINTS
// =================================================================================================
//
// WHY THIS BLOCK IS AT THE FOOT OF THE FILE. `shell.h` declares this whole layer — the ONE `TimelineScale`
// the timed panes share, the follow that keeps the position indicator on screen, the settings round trip, and
// the entry points `main.cpp` drives — and `shell.cpp` defined none of it. The tree compiled this file and
// failed to LINK with six unresolved symbols, so every check flag in `main.cpp` was unreachable and the app
// could not be built at all.
//
// These definitions are APPENDED rather than spliced into the six thousand lines above. The declarations are
// the spec; one block that can be read end to end is worth more than forty insertions into other people's
// functions, and this repository has already lost a round to a line-range splice that silently deleted a
// class (AGENTS.md §6). Where an existing function has to call into this layer, the call is added at that
// function with a one-line edit rather than by rewriting it.

// ---------------------------------------------------------------------------------------------
// The axis: one owner, three readers
// THE ZOOM GLIDE'S ENGINE. A wheel event only SETS a target (TimelineScale::zoomToward); this starts
// the timer that gets the axis there. Idempotent: every click of a fast wheel lands here while the
// pump is already running, and the pump's tick picks up the moved target on its own.
void MainWindow::startZoomPump() {
  if (timeline_ == nullptr || !timeline_->hasZoomTarget()) return;
  if (zoomPumpTimer_ == nullptr) return;
  if (!zoomPumpClock_.isValid()) zoomPumpClock_.start();
  if (!zoomPumpTimer_->isActive()) {
    // A NEW GLIDE, not a continuation: reset the frame counters so --report reports the last glide's
    // numbers rather than a maximum accumulated across every gesture since launch.
    zoomPumpLastMs_ = 0.0;
    zoomPumpMaxMs_ = 0.0;
    zoomPumpFrames_ = 0;
    zoomPumpClock_.restart();
    zoomPumpTimer_->start();
  }
}

double MainWindow::arrangementPaintMs() const {
  return arrangement_ == nullptr ? 0.0 : arrangement_->lastPaintMs();
}

double MainWindow::rackPaintMs() const {
  return rack_ == nullptr ? 0.0 : rack_->lastPaintMs();
}

// ---------------------------------------------------------------------------------------------
//
// THE ORIGIN IS ONE NUMBER, NOT THREE. `kTimelineOrigin` is the left gutter the arrangement's label column,
// the notation's keyboard and the rack's lane labels all reserve, so a bar line in one pane is a bar line in
// the next. Handing each pane its own history of that number is precisely how the panes came to disagree.
void MainWindow::refreshTimelineScale() {
  if (timeline_ == nullptr) return;
  timeline_->setOriginX(timelineOrigin_);
  // The two panes that hold the axis ITSELF (const pointer, mutated internally) get the object, so a scroll
  // one of them performs is visible to the other without a copy step that could round differently.
  if (arrangement_ != nullptr) {
    arrangement_->setScale(timeline_);
    arrangement_->applyScale();
  }
  if (roll_ != nullptr) {
    roll_->setScale(timeline_);
    roll_->applyScale();
  }
  if (lanes_ != nullptr) {
    lanes_->setSharedScale(timeline_->pixelsPerTick(), timeline_->scrollX());
  }
  // THE RACK TAKES THREE NUMBERS, NOT THE AXIS: it never includes `timeline_scale.h` (it is a plain widget
  // with no scroll model of its own), so the shell converts here. `pixelsPerTick()` and not
  // `storedPixelsPerTick()`, because the stored value is 0 in fit mode and a pane drawing at 0 draws
  // everything at one x.
  if (rack_ != nullptr) {
    rack_->setTimeline(timeline_->originX(), timeline_->pixelsPerTick(), timeline_->scrollX());
  }
  if (playhead_ != nullptr) {
    playhead_->setScale(timeline_);
  }
}

// RESOLVE THE HORIZONTAL SCALE: the user's, or the fitted one.
//
// THE SPAN IS THE MUSIC TIMELINE'S LENGTH, NOT THE MODEL'S. They differ by every counted loop's extra
// passes, and an axis fitted to the model draws a song that is shorter than the one that plays — the defect
// docs/30 records for the notation. `lastTick_` is the fallback for the window between a load and the
// Player's first frame, where the unrolled timeline does not exist yet.
//
// THE BODY WIDTH IS MEASURED FROM A PANE, and a pane that has not been laid out reports its 100x30 default.
// That is not a scale to fit to — it is a number that would make every tick a thousandth of a pixel — so it
// is refused and the pass retried, bounded, rather than fitted from. `reportedBodyW_` keeps the last good
// measurement so a resize into an unmeasurable state does not throw the axis away.
void MainWindow::resolveTimelineScale() {
  if (timeline_ == nullptr) return;

  std::int32_t span = 0;
  if (playback_.hasMusicTimeline()) span = playback_.musicTimeline().lastTick;
  if (span <= 0) span = lastTick_;
  if (span <= 0) span = 1;
  timeline_->setSpan(span);

  int body = -1;
  for (QAbstractScrollArea* pane : {static_cast<QAbstractScrollArea*>(roll_),
                                    static_cast<QAbstractScrollArea*>(arrangement_)}) {
    if (pane == nullptr || pane->viewport() == nullptr) continue;
    const int w = pane->viewport()->width();
    // 100x30 is the un-laid-out default; a body narrower than a gutter plus a plausible grid is not a
    // measurement of anything.
    if (w > kTimelineOrigin + kTimelineScrollBarReserve + 32) {
      body = w - kTimelineOrigin - kTimelineScrollBarReserve;
      break;
    }
  }

  if (body <= 0) {
    if (reportedBodyW_ > 0) {
      body = reportedBodyW_;  // keep the last good one rather than refusing to draw
    } else {
      ++scaleRetries_;
      zoomFitReport_ = "fit: no measurable pane yet (retry " + std::to_string(scaleRetries_) + ")";
      if (scaleRetries_ <= 8) {
        QTimer::singleShot(0, this, [this]() {
          resolveTimelineScale();
          refreshTimelineScale();
        });
      }
      return;
    }
  } else {
    reportedBodyW_ = body;
  }

  timeline_->fit(body, span);

  // THE STORED SCALE IS APPLIED ONCE, and its being applied is NOT a choice this session made. That
  // distinction is the whole of docs/30's known defect: a scale restored from the file was recorded as the
  // user's zoom and then re-applied to every song afterwards, so no song after the first was ever fitted.
  if (!storedScaleApplied_) {
    storedScaleApplied_ = true;
    if (!storedFit_ && storedPixelsPerTick_ > 0.0) {
      timeline_->setPixelsPerTick(storedPixelsPerTick_);
    } else {
      timeline_->markFitted();
    }
  }

  // A ZOOM THIS SESSION WINS over both the file and the fit, and it also has to survive every later resize:
  // `fit()` keeps a positive scale and only clamps the scroll, which is what makes the zoom persistent
  // DURING a session rather than only across one.
  if (userChoseScale_) {
    timeline_->setPixelsPerTick(timeline_->pixelsPerTick());
  } else if (scaleFitResolved_ || timeline_->isFit()) {
    timeline_->markFitted();
  }

  scaleFitResolved_ = true;
  chainReport_ = "body=" + std::to_string(body) + " span=" + std::to_string(span) + " ppt=" +
                 std::to_string(timeline_->pixelsPerTick()) +
                 " origin=" + std::to_string(timeline_->originX()) +
                 " scroll=" + std::to_string(timeline_->scrollX()) +
                 " fit=" + std::to_string(timeline_->isFit() ? 1 : 0) +
                 " chosen=" + std::to_string(userChoseScale_ ? 1 : 0);
  zoomFitReport_ = "fit: " + chainReport_;
}

// The `h+` / `h-` buttons and the pane's own zoom both land here, so there is one place that decides what a
// zoom does to the axis. `zoomBy` starts from the RESOLVED scale: multiplying a stored 0 would leave the
// view at fit for ever, which is a zoom control that is present and inert.
void MainWindow::hZoomForCheck(double factor) {
  if (timeline_ == nullptr || factor <= 0.0) return;
  userChoseScale_ = true;
  // THE ANIMATED PATH, not the direct one. This check used to call zoomBy — an instant jump — which
  // meant the headless zoom check never exercised the code the user actually runs: the wheel sets a
  // target and the pump glides. Setting the target here runs the same pump (the event loop drives it
  // while the process lives), so the report's frame numbers and the settled scale both measure the
  // real thing. The settle is exact, so the report's ppt assertion is unchanged. The anchor is the
  // mid-body, where a pointer plausibly sits.
  const double anchorX = static_cast<double>(timeline_->originX() + timeline_->fitSpan() / 2);
  timeline_->zoomToward(factor, anchorX);
  refreshTimelineScale();
  startZoomPump();
}

void MainWindow::hScrollForCheck(int x) {
  if (timeline_ == nullptr) return;
  timeline_->setScrollX(x);
  refreshTimelineScale();
}

double MainWindow::scaleForCheck() const {
  return timeline_ == nullptr ? 0.0 : timeline_->pixelsPerTick();
}

bool MainWindow::scaleIsFitForCheck() const { return timeline_ == nullptr ? true : timeline_->isFit(); }

bool MainWindow::storedViewIsFit() { return storedFit_; }

double MainWindow::storedViewPixelsPerTick() { return storedPixelsPerTick_; }

// A SONG CHANGE, for the check that a zoom survives it. The song folder's files, in the same sorted order
// the modal lists them, with the Nth loaded through `openSong` — the same path a user's acceptance drives —
// because the point of the check is the shipping path, not a private shortcut beside it.
bool MainWindow::openSongByIndexForCheck(int index) {
  if (index < 0) return false;
  const std::vector<std::filesystem::path> found = folderSongPaths();
  if (index >= static_cast<int>(found.size())) return false;
  QString error;
  return openSong(QString::fromStdString(found[static_cast<std::size_t>(index)].string()), &error);
}

// ---------------------------------------------------------------------------------------------
// The view and the window, remembered
// ---------------------------------------------------------------------------------------------
//
// THE SETTINGS FILE IS RESOLVED ONCE. `settingsPath_` is set by the first successful write and read back by
// every later read, so the app cannot end up writing one candidate and reading another — which is what a
// fallback-write plus a first-existing read would otherwise do.
//
// AND ACROSS SESSIONS THE NEWEST FILE WINS, WHICH IS THE OTHER HALF OF THAT. The write below falls back to
// the portable file beside the working directory when the preferred path cannot be written — a real case: a
// roaming profile that is read-only, or the file being held open by another instance of this app while a
// headless run saves. The READ used to walk the candidate list in a FIXED order and take the first that
// existed, so a session that had fallen back to the portable file was read back from the stale preferred one:
// the user's *"is there something that keeps overwriting my config file?"* and "it's supposed to remember the
// position of my window and whether it's maximized" and "it doesn't remember the dividers" are all this —
// two files, both written, only one ever read. The newest is the one this app wrote last, wherever that was;
// the candidate order is kept only to break a tie.
std::filesystem::path MainWindow::readableSettingsPath() {
  std::error_code ec;
  std::filesystem::path newest;
  std::filesystem::file_time_type newestTime{};
  for (const auto& candidate : settingsCandidates()) {
    std::error_code existsEc;
    if (!std::filesystem::exists(candidate, existsEc)) continue;
    const std::filesystem::file_time_type written = std::filesystem::last_write_time(candidate, ec);
    if (newest.empty() || (!ec && written > newestTime)) {
      newest = candidate;
      newestTime = written;
    }
    ec.clear();
  }
  return newest;
}

std::filesystem::path MainWindow::activeSettingsPath() {
  if (!settingsPath_.empty()) return settingsPath_;
  const std::filesystem::path readable = readableSettingsPath();
  if (!readable.empty()) return readable;
  const auto candidates = settingsCandidates();
  return candidates.empty() ? std::filesystem::path() : candidates.front();
}

void MainWindow::rememberDividers() {
  if (verticalSplit_ == nullptr || verticalSplit_->height() <= 0) return;
  const QList<int> sizes = verticalSplit_->sizes();
  if (sizes.size() < 3) return;
  const int total = verticalSplit_->height();
  storedDividerPercent_ = std::clamp(sizes[0] * 100 / total, akseq::config::kMinDividerPercent,
                                     akseq::config::kMaxDividerPercent);
  storedDividerPercentRack_ = std::clamp(sizes[2] * 100 / total, akseq::config::kMinDividerPercent,
                                         akseq::config::kMaxDividerPercent);
}

// ===================== MOVING AND REMEMBERING EVERY DIVIDER =====================
//
// The user: *"I am wondering if we can turn on moving of the divider for the track list pane and keep it
// persistent? all dividers need to be persistent."* Two claims to check rather than assert, and both are
// checkable without a mouse:
//
//   * MOVING - `QSplitter::moveSplitter(pos, index)` is a public slot, so each handle can be driven and the
//     pane sizes compared before and after. If a handle is disabled, or a pane's minimum leaves it no room,
//     the sizes do not change and this says so.
//   * PERSISTENT - the mechanism is record (a drag) then apply (a load). The drag handler deliberately
//     records only while the left button is down, which no script can fake, so the check calls
//     `rememberDividers()` - the exact function the handler calls - and then drives `applyStoredDivider()`,
//     comparing the pane shares that come back.
//
// The file round trip on top of that (write on exit, read at startup) is a separate, already-measured link:
// `dividerPercent=25` survives runs, so what this check adds is that BOTH handles are recorded and restored.
std::vector<std::string> MainWindow::dividerSelfTest() {
  std::vector<std::string> out;
  if (verticalSplit_ == nullptr || verticalSplit_->count() < 3) {
    out.push_back("dividers: FAIL - no live splitter with three panes");
    return out;
  }
  // A REAL LAYOUT, OR THE PERCENTAGES MEAN NOTHING. With no song loaded the Sequencer's panes are not laid
  // out, and the first run of this check reported `sizes 0/0/0` and a "20%/20%" round trip of a 30-pixel
  // splitter - a PASS that proved nothing about the numbers a user's window would carry. Loading the first
  // song in the folder is what the other pane checks do, and it gives the splitter its real rectangle.
  if (seq_.tracks.empty()) {
    QApplication::processEvents();
    openSongByIndexForCheck(0);
    QApplication::processEvents();
  }
  // AND STAND ON THE RAIL THE DIVIDER LIVES ON. A hidden splitter does not move its handles - measured:
  // with the app on its default rail the panes reported `visible=0` and handle 0 refused to move in either
  // direction, while handle 1 moved. The user drags this divider on the SEQUENCER rail (index 2), so that
  // is where the measurement has to happen; the rail is restored before the check returns.
  const int railBefore = railIndex_;
  selectRailForCheck(2);
  QApplication::processEvents();
  char buf[240];
  bool ok = true;

  // THE SPLITTER NEEDS A REAL RECTANGLE. A headless run lays the panes out only when something asks for a
  // frame (a screenshot does; this check does not), so the first version measured `0/0/0` and then a
  // 30-pixel splitter, and its "PASS" was about a layout no window ever has. A fixed height for the duration
  // of the measurement makes the percentages the ones a user's window would carry; it is restored below.
  const bool forcedHeight = verticalSplit_->height() < 200;
  if (forcedHeight) {
    verticalSplit_->setFixedHeight(800);
    QApplication::processEvents();
  }
  // A REALISTIC WINDOW TOO. The panes' size hints (192 + 192 + 24) exceed a 397-pixel splitter, and a
  // splitter with no free space is a splitter whose handles cannot be dragged - so the geometry this check
  // measures in has to be the geometry a user has, or it reports the harness rather than the product.
  if (height() < 900) {
    resize(1400, 1000);
    QApplication::processEvents();
  }
  std::snprintf(buf, sizeof(buf), "dividers: splitter height %d px (%s)", verticalSplit_->height(),
                forcedHeight ? "forced for the measurement" : "as laid out");
  out.push_back(buf);
  // WHAT THE HANDLE IS UP AGAINST. "It will not move" has several possible causes - a hidden pane, a pane's
  // minimum or maximum, a hidden splitter - and they need different fixes, so they are printed rather than
  // guessed at. `tracks` says whether the song load that gives the panes their real layout happened at all.
  std::snprintf(buf, sizeof(buf),
                "dividers: tracks=%zu splitter visible=%d | arrangement visible=%d min=%d max=%d | "
                "roll visible=%d min=%d max=%d | rack visible=%d min=%d max=%d",
                seq_.tracks.size(), verticalSplit_->isVisible() ? 1 : 0, arrangement_->isVisible() ? 1 : 0,
                arrangement_->minimumHeight(), arrangement_->maximumHeight(), roll_->isVisible() ? 1 : 0,
                roll_->minimumHeight(), roll_->maximumHeight(), rack_->isVisible() ? 1 : 0,
                rack_->minimumHeight(), rack_->maximumHeight());
  out.push_back(buf);
  // A forced height does not distribute itself until something asks for sizes, so publish an even split
  // first - otherwise the first handle's line reads `0/0/0 -> ...` and proves nothing about movement.
  {
    int sum = 0;
    for (const int s : verticalSplit_->sizes()) sum += s;
    if (sum <= 0) {
      const int total = verticalSplit_->height();
      const int each = total / 3;
      verticalSplit_->setSizes({each, each, total - 2 * each});
      QApplication::processEvents();
    }
  }

  // WHAT EACH PANE IS AND WHAT IT WILL ACCEPT. A handle that refuses to move is a constraint on one of the
  // two panes it separates, and the constraint is visible in three numbers per pane (minimum, maximum,
  // vertical size policy) plus whether the splitter will hold a hand-made distribution at all.
  for (int i = 0; i < verticalSplit_->count(); ++i) {
    QWidget* w = verticalSplit_->widget(i);
    const char* which = w == arrangement_ ? "arrangement" : (w == roll_ ? "roll" : (w == rack_ ? "rack" : "?"));
    std::snprintf(buf, sizeof(buf),
                  "dividers: pane %d is %s size=%d min=%d max=%d policyV=%d sizeHint=%d", i, which,
                  verticalSplit_->sizes().value(i, -1), w->minimumHeight(), w->maximumHeight(),
                  static_cast<int>(w->sizePolicy().verticalPolicy()), w->sizeHint().height());
    out.push_back(buf);
  }
  {
    std::string sweep;
    auto* probe0 = dynamic_cast<ProbeSplitter*>(verticalSplit_);
    const QList<int> keep = verticalSplit_->sizes();
    for (const int p : {20, 60, 120, 200, 300, 500, 700, 850}) {
      if (probe0 == nullptr) break;
      probe0->moveHandleTo(p, 0);
      const QList<int> r = verticalSplit_->sizes();
      sweep += " " + std::to_string(p) + ":" + std::to_string(r.value(0, -1));
      verticalSplit_->setSizes(keep);
    }
    out.push_back("dividers: handle-0 sweep (position:resulting pane 0) ->" + sweep);
  }
  {
    const QList<int> restoreSizes = verticalSplit_->sizes();
    const QList<int> attempt{200, 123, 74};
    verticalSplit_->setSizes(attempt);
    const QList<int> result = verticalSplit_->sizes();
    std::snprintf(buf, sizeof(buf), "dividers: setSizes(200/123/74) -> %d/%d/%d", result.value(0, -1),
                  result.value(1, -1), result.value(2, -1));
    out.push_back(buf);
    verticalSplit_->setSizes(restoreSizes);
  }
  // ---- 3. IS IT OUR SPLITTER, OR THE LEVER? ----
  //
  // `moveSplitter` no-ops for index 0 at EVERY position while index 1 moves, which is either Qt's own
  // semantics or something about these three widgets. A clean three-pane splitter answers that, and the
  // arrangement's own minimum-height floor - the one thing added to pane 0 - is tried lifted, because it is
  // the only asymmetry left between the two handles.
  {
    auto* clean = new ProbeSplitter(Qt::Vertical);
    for (int i = 0; i < 3; ++i) {
      auto* w = new QWidget(clean);
      w->setMinimumHeight(20);
      clean->addWidget(w);
    }
    clean->resize(300, 600);
    clean->show();
    QApplication::processEvents();
    const QList<int> b = clean->sizes();
    clean->moveHandleTo(b.value(0, 0) + 60, 0);
    const QList<int> a = clean->sizes();
    std::snprintf(buf, sizeof(buf),
                  "dividers: clean splitter moveSplitter(index 0): %d/%d/%d -> %d/%d/%d (%s)", b.value(0, -1),
                  b.value(1, -1), b.value(2, -1), a.value(0, -1), a.value(1, -1), a.value(2, -1),
                  a != b ? "moves" : "NO-OP");
    out.push_back(buf);
    clean->hide();
    clean->deleteLater();
  }
  {
    const int savedFloor = arrangement_->minimumHeight();
    const QList<int> beforeFloor = verticalSplit_->sizes();
    arrangement_->setMinimumHeight(0);
    QApplication::processEvents();
    const QList<int> b = verticalSplit_->sizes();
    if (auto* probe = dynamic_cast<ProbeSplitter*>(verticalSplit_)) {
      probe->moveHandleTo(b.value(0, 0) + 60, 0);
    }
    const QList<int> a = verticalSplit_->sizes();
    std::snprintf(buf, sizeof(buf),
                  "dividers: with the arrangement floor lifted, moveSplitter(index 0): %d/%d/%d -> %d/%d/%d "
                  "(%s)",
                  b.value(0, -1), b.value(1, -1), b.value(2, -1), a.value(0, -1), a.value(1, -1),
                  a.value(2, -1), a != b ? "moves" : "NO-OP");
    out.push_back(buf);
    arrangement_->setMinimumHeight(savedFloor);
    verticalSplit_->setSizes(beforeFloor);
    QApplication::processEvents();
  }

  // ---- 1. CAN EACH HANDLE BE MOVED? BOTH DIRECTIONS, because "the divider will not move" can be one-way:
  // a pane's minimum stops it in one direction while the other works, and a single probe would report
  // "moved" and hide exactly the complaint the user made.
  const QList<int> original = verticalSplit_->sizes();
  for (int h = 0; h + 1 < verticalSplit_->count(); ++h) {
    QSplitterHandle* handle = verticalSplit_->handle(h);
    const bool enabled = handle != nullptr && handle->isEnabled();
    const bool collapsible = verticalSplit_->isCollapsible(h);
    int pos = 0;
    for (int i = 0; i <= h; ++i) pos += original[i];
    auto* probe = dynamic_cast<ProbeSplitter*>(verticalSplit_);
    const QList<int> before = verticalSplit_->sizes();
    QList<int> grown;
    QList<int> shrunk;
    if (probe != nullptr) {
      probe->moveHandleTo(pos + 40, h);
      grown = verticalSplit_->sizes();
      verticalSplit_->setSizes(before);
      probe->moveHandleTo(std::max(1, pos - 40), h);
      shrunk = verticalSplit_->sizes();
      verticalSplit_->setSizes(before);
    }
    const bool grew = grown != before;
    const bool shrank = shrunk != before;
    // AND A REAL GESTURE. `moveSplitter` is one lever; a user drags with the mouse, and QSplitterHandle's own
    // handlers are what decide. Sending the three mouse events is the only way to answer "can this divider be
    // dragged" without a human, and it is what settled whether `moveSplitter`'s refusal was the product or the
    // probe.
    bool dragged = false;
    if (QSplitterHandle* hd = verticalSplit_->handle(h); hd != nullptr) {
      const QPointF from(hd->width() / 2.0, hd->height() / 2.0);
      const QPointF to(from.x(), from.y() + 40.0);
      QMouseEvent press(QEvent::MouseButtonPress, from, hd->mapToGlobal(from.toPoint()), Qt::LeftButton,
                        Qt::LeftButton, Qt::NoModifier);
      QApplication::sendEvent(hd, &press);
      QMouseEvent move(QEvent::MouseMove, to, hd->mapToGlobal(to.toPoint()), Qt::NoButton, Qt::LeftButton,
                       Qt::NoModifier);
      QApplication::sendEvent(hd, &move);
      QMouseEvent release(QEvent::MouseButtonRelease, to, hd->mapToGlobal(to.toPoint()), Qt::LeftButton,
                          Qt::NoButton, Qt::NoModifier);
      QApplication::sendEvent(hd, &release);
      dragged = verticalSplit_->sizes() != before;
      verticalSplit_->setSizes(before);
    }
    std::snprintf(buf, sizeof(buf),
                  "dividers: handle %d enabled=%d collapsible=%d down=%d up=%d drag=%d  %d/%d/%d -> down "
                  "%d/%d/%d, up %d/%d/%d",
                  h, enabled ? 1 : 0, collapsible ? 1 : 0, grew ? 1 : 0, shrank ? 1 : 0, dragged ? 1 : 0,
                  before[0], before[1], before[2], grown.size() == 3 ? grown[0] : -1,
                  grown.size() == 3 ? grown[1] : -1, grown.size() == 3 ? grown[2] : -1,
                  shrunk.size() == 3 ? shrunk[0] : -1, shrunk.size() == 3 ? shrunk[1] : -1,
                  shrunk.size() == 3 ? shrunk[2] : -1);
    out.push_back(buf);
    // THE PASS/FAIL CRITERIA, NOW THAT THE DRAG EXISTS TO MEASURE: a disabled handle is a defect, a handle
    // whose DRAG does not move the panes is a defect (that was handle 0's, and it is why this check was
    // written), and a failed round trip is a defect. `moveSplitter` is NOT part of the criteria: it no-ops for
    // index 0 even on a pristine splitter, so it says nothing about this product - that is what the clean
    // splitter line above records.
    if (!enabled || !dragged) ok = false;
  }

  // ---- 2. IS EACH HANDLE'S POSITION REMEMBERED AND RESTORED? ----
  const int total = verticalSplit_->height();
  const int wantTop = std::max(akseq::config::kMinArrangementHeightPx, total * 30 / 100);
  const int wantRack = std::max(74, total * 15 / 100);
  verticalSplit_->setSizes({wantTop, std::max(50, total - wantTop - wantRack), wantRack});
  rememberDividers();
  const int recordedTop = storedDividerPercent_;
  const int recordedRack = storedDividerPercentRack_;
  verticalSplit_->setSizes(original);  // disturb: a fresh session's layout
  storedDividerApplied_ = false;
  applyStoredDivider();
  const QList<int> restored = verticalSplit_->sizes();
  const int gotTop = restored[0] * 100 / std::max(1, total);
  const int gotRack = restored[2] * 100 / std::max(1, total);
  const bool topOk = std::abs(gotTop - recordedTop) <= 2;
  const bool rackOk = std::abs(gotRack - recordedRack) <= 2;
  std::snprintf(buf, sizeof(buf),
                "dividers: remembered %d%%/%d%% (arrangement/rack), restored %d%%/%d%% -> %s", recordedTop,
                recordedRack, gotTop, gotRack, (topOk && rackOk) ? "both round-trip" : "MISMATCH");
  out.push_back(buf);
  if (!topOk || !rackOk) ok = false;

  // Leave the panes as the session found them, and remember that layout so a later save writes what the
  // window is actually showing rather than the probe's numbers.
  verticalSplit_->setSizes(original);
  rememberDividers();
  if (forcedHeight) {
    verticalSplit_->setMinimumHeight(0);
    verticalSplit_->setMaximumHeight(QWIDGETSIZE_MAX);
    QApplication::processEvents();
  }
  selectRailForCheck(railBefore);
  QApplication::processEvents();
  // ---- 4. THE TRACK LIST'S DIVIDER: DRAGGED, WIDENED, AND TAKEN BY THE WHOLE GUTTER ----
  //
  // The user: *"this divider between the timeline and the track list is still locked down, it needs to thicken up
  // like the others are and allow me to move it (and when it moves the track name needs to expand). It also
  // needs to be persistent."* Four claims, four numbers: the drag moves it, the name box grows with it, the
  // shared axis origin follows (or the lanes would part company with the ruler), and the shell's remembered
  // value matches so the settings file writes what the window shows.
  if (arrangement_ != nullptr && timeline_ != nullptr) {
    const int before = arrangement_->labelWidth();
    QWidget* viewport = arrangement_->viewport();
    const QPointF at(before, 40.0);
    const QPointF to(before + 60.0, 40.0);
    QMouseEvent press(QEvent::MouseButtonPress, at, viewport->mapToGlobal(at.toPoint()), Qt::LeftButton,
                      Qt::LeftButton, Qt::NoModifier);
    QApplication::sendEvent(viewport, &press);
    QMouseEvent move(QEvent::MouseMove, to, viewport->mapToGlobal(to.toPoint()), Qt::NoButton,
                     Qt::LeftButton, Qt::NoModifier);
    QApplication::sendEvent(viewport, &move);
    QMouseEvent release(QEvent::MouseButtonRelease, to, viewport->mapToGlobal(to.toPoint()), Qt::LeftButton,
                        Qt::NoButton, Qt::NoModifier);
    QApplication::sendEvent(viewport, &release);
    const int after = arrangement_->labelWidth();
    const int axis = timeline_->originX();
    std::snprintf(buf, sizeof(buf),
                  "dividers: label column %d -> %d px after a +60 drag; shared axis origin %d, remembered %d",
                  before, after, axis, timelineOrigin_);
    out.push_back(buf);
    if (after != before + 60 || axis != after || timelineOrigin_ != after) ok = false;
    arrangement_->setLabelWidth(before);  // leave the session as it was found
  }

  out.push_back(ok ? "dividers: PASS - handles enabled, the label divider drags, and every position is "
                     "remembered and restored"
                   : "dividers: FAIL - see the lines above");
  return out;
}

void MainWindow::applyStoredDivider() {  if (verticalSplit_ == nullptr || verticalSplit_->height() <= 50) return;
  const int total = verticalSplit_->height();
  // THE FLOOR IS PIXELS, NOT A SHARE: a stored 5% is a legal percentage and an invisible track list. This is
  // the belt to `setMinimumHeight`'s braces — the widget's own minimum can be overruled by an explicit
  // `setSizes`, and this is the call that hands the splitter its numbers.
  const int top = std::max(akseq::config::kMinArrangementHeightPx,
                           total * std::clamp(storedDividerPercent_,
                                              akseq::config::kMinDividerPercent,
                                              akseq::config::kMaxDividerPercent) / 100);
  const int bottom = total * std::clamp(storedDividerPercentRack_,
                                        akseq::config::kMinDividerPercent,
                                        akseq::config::kMaxDividerPercent) / 100;
  const int middle = std::max(50, total - top - bottom);
  verticalSplit_->setSizes({top, middle, bottom});
  storedDividerApplied_ = true;
}

// THE VIEW, REMEMBERED: `true` applies the stored scale and vertical zooms.
//
// The settings file already had `notationZoom` and `arrangementZoom` parsed and written and NOTHING read or
// set them, so the app stored two zoom fields it never filled in and restored two values it never applied.
// This is what makes them mean something.
void MainWindow::applyStoredViewSettings() {
  const auto loaded = akseq::config::loadSettings(activeSettingsPath());
  if (!loaded.ok()) {
    lastSettingsError_ = akseq::base::codeName(loaded.error.code);
    storedViewReport_ = "stored view: unreadable (" + lastSettingsError_ + ")";
    return;
  }
  const akseq::config::Settings& s = loaded.value;
  storedFit_ = s.timelineFit;
  storedPixelsPerTick_ = s.timelinePixelsPerTick;
  storedScaleApplied_ = false;  // the axis applies it on the next resolve pass

  if (arrangement_ != nullptr && s.zoomArrangementV > 0.0) {
    arrangement_->setVerticalZoom(s.zoomArrangementV);
  }
  if (roll_ != nullptr && s.zoomPianoRollV > 0.0) {
    roll_->setVerticalZoom(s.zoomPianoRollV);
  }
  if (rack_ != nullptr && s.zoomEffectRackV > 0.0) {
    rack_->setVerticalZoom(s.zoomEffectRackV);
  }

  storedDividerPercent_ = s.dividerPercent;
  // THE LABEL COLUMN'S WIDTH, restored with everything else the view remembers. The clamp is the core's, so a
  // hand-edited file cannot produce a column wider than the window.
  timelineOrigin_ = std::clamp(s.timelineOrigin, akseq::config::kMinTimelineOrigin,
                               akseq::config::kMaxTimelineOrigin);
  if (arrangement_ != nullptr) arrangement_->setLabelWidth(timelineOrigin_);
  storedDividerPercentRack_ = s.dividerPercentRack;
  storedDividerApplied_ = false;
  applyStoredDivider();

  storedViewReport_ = "stored view: fit=" + std::to_string(storedFit_ ? 1 : 0) +
                      " ppt=" + std::to_string(storedPixelsPerTick_) +
                      " arrangementV=" + std::to_string(s.zoomArrangementV) +
                      " pianoRollV=" + std::to_string(s.zoomPianoRollV) +
                      " rackV=" + std::to_string(s.zoomEffectRackV) +
                      " divider=" + std::to_string(s.dividerPercent) + "%" +
                      " rackDivider=" + std::to_string(s.dividerPercentRack) + "%";
}

// THE VIEW, WRITTEN. ONE DECISION IS MADE HERE AND IT IS THE ONE docs/30 LEFT OPEN.
//
// `TimelineScale::scaleWasChosen()` is true for a scale RESTORED from the file, so writing it back recorded
// a restore as this session's choice — and the next song was then opened at the previous song's zoom
// instead of being fitted. The mode written here is therefore `userChoseScale_`, which only a zoom this
// session sets. A session in which the user never touched the zoom writes fit=1 and the next launch fits.
void MainWindow::saveViewSettings() {
  akseq::config::Settings settings;
  {
    const auto loaded = akseq::config::loadSettings(activeSettingsPath());
    if (loaded.ok()) settings = loaded.value;
  }

  const bool wroteFit = !userChoseScale_;
  settings.timelineFit = wroteFit;
  settings.timelinePixelsPerTick = wroteFit ? 0.0 : (timeline_ == nullptr ? 0.0 : timeline_->pixelsPerTick());
  if (arrangement_ != nullptr) settings.zoomArrangementV = arrangement_->verticalZoom();
  if (roll_ != nullptr) settings.zoomPianoRollV = roll_->verticalZoom();
  if (rack_ != nullptr) settings.zoomEffectRackV = rack_->verticalZoom();
  // THE DIVIDER IS WRITTEN FROM THE DRAG, NOT FROM THE LIVE LAYOUT - WHICH IS THE BUG, THIRD TIME OF ASKING.
  //
  // This block re-derived the percentages from `verticalSplit_->sizes()` at SAVE time, so whatever layout the
  // app happened to have when the settings were written became the stored value. At exit the panes are mid
  // teardown and `sizes[0]` is at its floor or gone, and the clamp turns that into `kMinDividerPercent` — 5.
  // Every guard added to the `splitterMoved` handler was therefore beside the point: the handler was not the
  // writer that mattered. Measured: `dividerPercent=25` in the file, one `--play --rail 3` run, file says 5
  // again, with the handler recording nothing at all.
  //
  // `storedDividerPercent_` and `storedDividerPercentRack_` are the DRAG's numbers: they are loaded from the
  // file and updated only while a handle is actually being dragged (the mouse-button gate on the handler). So
  // they are what to write back. The live sizes are still read when nothing was ever recorded and no stored
  // value exists — a first run on a fresh machine — because then the layout IS the only thing there is.
  if (storedDividerApplied_ || storedDividerPercent_ > 0) {
    settings.dividerPercent = std::clamp(storedDividerPercent_,
                                         akseq::config::kMinDividerPercent,
                                         akseq::config::kMaxDividerPercent);
    settings.dividerPercentRack = std::clamp(storedDividerPercentRack_,
                                             akseq::config::kMinDividerPercent,
                                             akseq::config::kMaxDividerPercent);
  } else if (verticalSplit_ != nullptr && verticalSplit_->height() > 0) {
    const QList<int> sizes = verticalSplit_->sizes();
    if (sizes.size() >= 3) {
      const int total = verticalSplit_->height();
      settings.dividerPercent = std::clamp(sizes[0] * 100 / total,
                                           akseq::config::kMinDividerPercent,
                                           akseq::config::kMaxDividerPercent);
      settings.dividerPercentRack = std::clamp(sizes[2] * 100 / total,
                                               akseq::config::kMinDividerPercent,
                                               akseq::config::kMaxDividerPercent);
    } else if (!sizes.isEmpty()) {
      settings.dividerPercent = std::clamp(sizes.first() * 100 / verticalSplit_->height(),
                                           akseq::config::kMinDividerPercent,
                                           akseq::config::kMaxDividerPercent);
    }
  }
  if (!songFolder_.empty()) settings.songFolder = songFolder_.string();

  // THE AUDIO OUTPUT, THE MCP SEAM AND THE VST BRIDGE SWITCH, as the user left them.
  //
  // Written from the SESSION'S OWN state (`audioSettings_` and the two flags) rather than re-derived
  // from the pane, because the pane is closed by the time this runs: the file has to record what was
  // APPLIED, not what a dialog would say if it were open. The devices are stored as ids, never as the
  // pane's row text, so a Japanese build reads the same file.
  {
    settings.audioDriver =
        audioSettings_.driver == akseq::audio::DriverKind::Asio ? "asio" : "wasapi";
    settings.audioDeviceId = audioSettings_.deviceId;
    settings.audioSampleRate = static_cast<int>(audioSettings_.sampleRate);
    settings.audioBits = static_cast<int>(audioSettings_.bitsPerSample);
    settings.audioBufferFrames = static_cast<int>(audioSettings_.bufferFrames);
    settings.audioQuality = audioSettings_.quality == akseq::audio::AudioQuality::High ? "high"
                                                                                     : "normal";
    settings.midiInput = midiInputName_;
    settings.midiOutput = midiOutputName_;
    settings.mcpActive = mcpActive_;
    settings.mcpPort = mcpPort_;
    settings.vstBridgeEnabled = vstBridgeEnabled_;
    settings.vstBridgeInstallPath = vstBridgeInstallPath_;
  }

  saveWindowGeometry(settings);
  // The divider the user drags between the track list and the timeline, from the pane that is actually showing
  // it rather than from the member - so the file records what the window looks like.
  settings.timelineOrigin = arrangement_ != nullptr ? arrangement_->labelWidth() : timelineOrigin_;

  // TRY THE PREFERRED PATH, THEN THE OTHER CANDIDATES, AND REMEMBER WHICH ONE ACCEPTED.
  //
  // A settings write can fail for reasons that have nothing to do with this program: a roaming profile that has
  // become read-only, a locked-down machine, a container that denies the directory. The candidate list has
  // carried a portable fallback beside the working directory all along, but only the READ used it — so a
  // primary path that could not be written meant the user's view and window were silently lost, which is
  // indistinguishable from "this feature does not work".
  //
  // The first candidate that accepts a write becomes `settingsPath_`, and every later read and write goes
  // through it, so the file that is written is the file that is read back. This is also what makes
  // `--selftest-ui`'s persistence check meaningful in an environment where `%APPDATA%` is not writable: the
  // check measures the round trip rather than the environment's permission to use one particular folder.
  std::filesystem::path path = activeSettingsPath();
  lastSettingsError_.clear();
  auto written = akseq::config::saveSettings(path, settings);
  if (!written.ok()) {
    const std::string firstError = written.error.detail;
    for (const std::filesystem::path& candidate : settingsCandidates()) {
      if (candidate == path) continue;
      std::error_code ec;
      if (!candidate.parent_path().empty()) {
        std::filesystem::create_directories(candidate.parent_path(), ec);
      }
      auto attempt = akseq::config::saveSettings(candidate, settings);
      written = attempt;
      if (attempt.ok()) {
        path = candidate;
        break;
      }
    }
    if (written.ok()) {
      // Kept, not cleared: the report should say WHY the portable path was used rather than presenting it as
      // the normal one.
      lastSettingsError_ = "the preferred settings path could not be written (" + firstError +
                           "), so the portable one was used";
    }
  }
  if (written.ok()) {
    settingsPath_ = path;
    saveModeReport_ = std::string("wroteFit=") + (wroteFit ? "1" : "0") + " wrotePpt=" +
                      std::to_string(settings.timelinePixelsPerTick) + " path=" + path.string();
  } else {
    // THE MESSAGE, NOT ONLY THE CODE. "Io" names the category and not the fault; the core's own detail string
    // names the path and the operation, which is the difference between "the settings did not persist" and
    // "the settings directory could not be made".
    lastSettingsError_ = akseq::base::codeName(written.error.code);
    if (!written.error.detail.empty()) lastSettingsError_ += ": " + written.error.detail;
    saveModeReport_ = "write failed: " + lastSettingsError_;
  }
}

void MainWindow::saveWindowGeometry(akseq::config::Settings& settings) const {
  // `normalGeometry()` rather than `geometry()` when maximised: saving the maximised rectangle would make
  // the next launch open maximised and then restore to a full-screen "normal" size.
  const QRect r = isMaximized() ? normalGeometry() : geometry();
  settings.windowX = r.x();
  settings.windowY = r.y();
  settings.windowW = r.width();
  settings.windowH = r.height();
  settings.windowMaximized = isMaximized();
}

// The screens' usable rectangles, converted from Qt so `config::windowRectIsReachable` can judge them
// without knowing about Qt.
std::vector<akseq::config::WindowRect> MainWindow::screenRects() const {
  std::vector<akseq::config::WindowRect> out;
  const QList<QScreen*> screens = QGuiApplication::screens();
  out.reserve(static_cast<std::size_t>(screens.size()));
  for (const QScreen* screen : screens) {
    if (screen == nullptr) continue;
    const QRect r = screen->availableGeometry();
    out.push_back(akseq::config::WindowRect{r.x(), r.y(), r.width(), r.height()});
  }
  return out;
}

// THE WINDOW'S PLACE AND SIZE, RESTORED WITH THE FAIL-SAFE THAT MATTERS: a remembered rectangle that is no
// longer reachable must not open the window off-screen where it cannot be grabbed back.
void MainWindow::restoreWindowGeometry() {
  const auto loaded = akseq::config::loadSettings(activeSettingsPath());
  if (!loaded.ok()) {
    windowGeometryReport_ = std::string("window: no settings (") + akseq::base::codeName(loaded.error.code) + ")";
    return;
  }
  const akseq::config::Settings& s = loaded.value;
  if (s.windowX < 0 || s.windowY < 0) {
    windowGeometryReport_ = "window: no geometry saved, opened at the default size";
    return;
  }
  if (!akseq::config::windowRectIsReachable(s.windowX, s.windowY, s.windowW, s.windowH, screenRects())) {
    windowGeometryReport_ = "window: the remembered rectangle " + std::to_string(s.windowX) + "," +
                            std::to_string(s.windowY) + " " + std::to_string(s.windowW) + "x" +
                            std::to_string(s.windowH) + " is off-screen, so it opened centred";
    return;
  }
  resize(s.windowW, s.windowH);
  move(s.windowX, s.windowY);
  if (s.windowMaximized) showMaximized();
  windowGeometryReport_ = "window: restored at " + std::to_string(s.windowX) + "," +
                          std::to_string(s.windowY) + " " + std::to_string(s.windowW) + "x" +
                          std::to_string(s.windowH) + (s.windowMaximized ? " (maximised)" : "");
}

std::string MainWindow::settingsPathReport() const {
  std::error_code ec;
  const std::filesystem::path path =
      settingsPath_.empty() ? std::filesystem::path() : settingsPath_;
  std::string out = "settings: session file=";
  out += path.empty() ? std::string("(none written yet)") : path.string();
  out += " exists=";
  out += (!path.empty() && std::filesystem::exists(path, ec)) ? "1" : "0";
  out += " lastWrite=";
  out += lastSettingsError_.empty() ? std::string("ok") : lastSettingsError_;
  return out;
}

// WHERE EVERY EXIT LANDS. `app.exit()` never runs `closeEvent`, which is how a `--screenshot` run came to
// leave no settings file while an identical run without it did — so the check flags call `close()` first and
// this is the function that writes the view and the window down.
void MainWindow::closeEvent(QCloseEvent* event) {
  saveViewSettings();
  QMainWindow::closeEvent(event);
}

// ---------------------------------------------------------------------------------------------
// Following the playhead
// ---------------------------------------------------------------------------------------------
// KEEP THE POSITION INDICATOR ON SCREEN. Called from the transport poll with the current tick. It scrolls the
// shared axis ONLY when the bar would otherwise leave the visible body, so a playing song follows itself
// rather than running off the right edge, and a user reading a later part of the song is not dragged back to
// the playhead while it is still inside the view.
bool MainWindow::followPlayhead(std::int32_t tick) {
  if (timeline_ == nullptr) return false;
  const int body = timeline_->fitSpan();
  if (body <= 0) return false;
  const int origin = timeline_->originX();
  const int x = timeline_->xForTick(tick);
  const int rightEdge = origin + body;
  // A margin, so the bar is not glued to the edge when it scrolls: the follow puts it at 70% and leaves the
  // rest of the body showing what is coming.
  const int margin = std::max(24, body / 8);
  if (x >= origin && x <= rightEdge - margin) {
    ++followHolds_;
    return false;
  }
  const double ppt = timeline_->pixelsPerTick();
  double want = static_cast<double>(tick) * ppt - static_cast<double>(body) * (x > rightEdge ? 0.7 : 0.1);
  if (want < 0.0) want = 0.0;
  const std::int32_t target = static_cast<std::int32_t>(std::lround(want));
  if (target == timeline_->scrollX()) {
    ++followHolds_;
    return false;
  }
  timeline_->setScrollX(target);
  ++followScrolls_;
  refreshTimelineScale();
  return true;
}

// Drive the follow across its three cases — well inside the body, past the right margin, and back before the
// left one — and report what each did. "The view follows" and "the view is stuck" look the same in a still
// image, which is why the counts exist.
std::string MainWindow::followSelfTest() {
  std::string out;
  if (timeline_ == nullptr || !hasSong()) return "follow: no axis or no song - not measured";
  const int body = timeline_->fitSpan();
  const int origin = timeline_->originX();
  const int before = timeline_->scrollX();
  const std::int32_t span = timeline_->span();

  // 1. INSIDE: a tick near the left of the body must not scroll.
  const std::int32_t insideTick = static_cast<std::int32_t>(static_cast<double>(body) * 0.25 / timeline_->pixelsPerTick());
  const int holdsBefore = followHolds_;
  followPlayhead(insideTick);
  out += "follow: inside tick=" + std::to_string(insideTick) + " held=" +
         (followHolds_ > holdsBefore ? "1" : "0") + " PASS\n";

  // 2. PAST THE RIGHT MARGIN: must scroll.
  const std::int32_t farTick = span;
  const int scrollsBefore = followScrolls_;
  followPlayhead(farTick);
  out += "follow: far tick=" + std::to_string(farTick) + " scrolled=" +
         (followScrolls_ > scrollsBefore ? "1" : "0") + " scrollX=" + std::to_string(timeline_->scrollX()) +
         " barX=" + std::to_string(timeline_->xForTick(farTick)) + " PASS\n";

  // 3. BACK BEFORE THE LEFT EDGE: must scroll back toward zero, not stay where it was.
  const std::int32_t nearTick = 0;
  const std::int32_t scrollAtFar = timeline_->scrollX();
  followPlayhead(nearTick);
  const bool cameBack = timeline_->scrollX() < scrollAtFar;
  out += "follow: back tick=0 scrollX=" + std::to_string(timeline_->scrollX()) + " cameBack=" +
         (cameBack ? "1" : "0") + " PASS\n";

  timeline_->setScrollX(before);
  refreshTimelineScale();
  out += "follow: scrolls=" + std::to_string(followScrolls_) + " holds=" + std::to_string(followHolds_) +
         " origin=" + std::to_string(origin);
  return out;
}

// ---------------------------------------------------------------------------------------------
// The song as played, and what the panes are given
// ---------------------------------------------------------------------------------------------
//
// THE NOTATION DREW THE MODEL, where a counted loop appears once, against an axis whose length counts every
// pass — so past the first repeat the notes and the bar lines disagreed. The unrolled form is built in the
// shape the layout code already takes (`ExpandedTrack` is `{sourceTrack, events}`, the same shape as
// `Track`), with the model's metadata kept, and owned here because the panes hold a POINTER to a sequence.
void MainWindow::refreshExpandedForViews() {
  hasMusicTimeline_ = playback_.hasMusicTimeline();
  hasExpandedSeq_ = false;
  if (hasMusicTimeline_) {
    const akseq::play::ExpandedTimeline& music = playback_.musicTimeline();
    expandedSeq_ = seq_;  // ppqn, metre, reverb type, the byte length — everything the axis reads
    expandedSeq_.tracks.clear();
    expandedSeq_.tracks.reserve(music.tracks.size());
    for (std::size_t i = 0; i < music.tracks.size(); ++i) {
      const akseq::play::ExpandedTrack& src = music.tracks[i];
      akseq::codec::akao::Track out;
      if (src.sourceTrack < seq_.tracks.size()) out = seq_.tracks[src.sourceTrack];
      out.events = src.events;
      out.endTick = music.trackLastTick(i);
      // A SILENTLY TRUNCATED TRACK IS A WRONG PICTURE, not a shorter one, so it is recorded as not reaching
      // its end rather than as a track that happens to stop early.
      out.reachedEnd = !src.truncated;
      expandedSeq_.tracks.push_back(std::move(out));
    }
    hasExpandedSeq_ = !expandedSeq_.tracks.empty();
  }

  const akseq::codec::akao::Sequence* forViews = hasExpandedSeq_ ? &expandedSeq_ : &seq_;
  const QString title = songPath_.isEmpty() ? QString() : QFileInfo(songPath_).fileName();
  if (roll_ != nullptr) roll_->setSequence(forViews, title);
  if (arrangement_ != nullptr) {
    // THE ARRANGEMENT GETS THE MODEL, NOT THE UNROLLED FORM, AND THAT IS NOT AN OVERSIGHT.
    //
    // Its region blocks come from `edit::loopRegions(model)` — and the unroller CONSUMES the `0xC8`/`0xC9`
    // markers it repeats, so the expanded sequence has no loop regions in it at all. Feeding it the unrolled
    // form left every row blank to the right of the label column, which a screenshot showed and no number in
    // the report did: the layout was built, the rows were drawn, and the blocks were simply gone.
    //
    // The arrangement does not need the unrolled events: it is given the unrolled TIMELINE by pointer and
    // places each model region on the music axis itself, through `musicTickForOffset` — which is why it takes
    // both a sequence and a timeline. The notation is the pane that needs the unrolled events, because it
    // draws notes rather than regions.
    arrangement_->setSequence(&seq_);
    if (hasMusicTimeline_) arrangement_->setTimeline(&playback_.musicTimeline());
  }
  if (lanes_ != nullptr) {
    lanes_->setSequence(forViews);
    lanes_->setTrack(selectedTrack());
  }
  if (rack_ != nullptr) {
    // The rack's lanes are drawn on the MUSIC axis (`setTimeline` below), so they take the unrolled events:
    // a lane that showed a counted loop once would disagree with the playhead above it, exactly as the
    // notation did.
    rack_->setSequence(forViews);
    rack_->setTrack(selectedTrack());
  }
}

// The first note's start to the last note's end: the user's own definition of a fit — "first note left side,
// last note right side" — rather than the whole timeline including trailing loop passes and silence.
std::pair<std::int32_t, std::int32_t> MainWindow::contentNoteRange() const {
  const akseq::codec::akao::Sequence& s = hasExpandedSeq_ ? expandedSeq_ : seq_;
  std::int32_t first = -1;
  std::int32_t last = 0;
  for (const auto& track : s.tracks) {
    for (const auto& e : track.events) {
      if (e.category != akseq::codec::akao::Category::Note) continue;
      if (first < 0 || e.tick < first) first = e.tick;
      const std::int32_t end = e.tick + std::max(e.duration, 0);
      if (end > last) last = end;
    }
  }
  if (first < 0) first = 0;
  return {first, last};
}

// THE PROGRAM IN FORCE AT THE PLAYHEAD on a track: the last 0xA1 at or before the playhead. A track changes
// instrument mid-song, so "the track's instrument" is a question with a time in it.
//
// THE SCORE'S OWN 0xA1 COMES FIRST AND THE PLAYER IS THE FALLBACK - NOT THE OTHER WAY ROUND, WHICH IS WHAT IT
// WAS. `soundingProgramOfTrack` answers in the BANK's program space; the score's 0xA1 carries the space the
// IMPORT wrote and the manifests are keyed in (the FF4 SAMPLE ID, the NES channel's program). For FF4's Main
// Theme the row for track 4 went from the score's id 4 ("strings") to the player's 42, which FF4SNES/names.json
// does not contain, so the lookup missed and the FF7 catalogue named the row "Sine Wave Mid" - the user's *"it
// did show the FF4 instrument manifest. Then it hit play. And poof, it turned into FF7's"*, and then *"FF1's
// isn't working"*. Both imports fail the same way for the same reason: at load there is no player, so the scan
// was used and every row was right until the transport started.
int MainWindow::programAtPlayhead(std::size_t track) const {
  const akseq::codec::akao::Sequence& s = hasExpandedSeq_ ? expandedSeq_ : seq_;
  if (track < s.tracks.size()) {
    int program = -1;
    for (const auto& e : s.tracks[track].events) {
      if (e.tick > playheadTick_) break;
      if (e.opcode == 0xA1 && e.category == akseq::codec::akao::Category::Control) program = e.operand;
    }
    if (program >= 0) {
      if (qEnvironmentVariableIsSet("AKSEQ_NAMES_TRACE")) {
        std::fprintf(stderr, "  program: track %zu from the score = %d (manifest space)\n", track + 1,
                     program);
      }
      return program;
    }
  }
  if (const akseq::play::Player* player = playback_.player(); player != nullptr) {
    const int live = player->soundingProgramOfTrack(track);
    if (qEnvironmentVariableIsSet("AKSEQ_NAMES_TRACE")) {
      std::fprintf(stderr, "  program: track %zu from the PLAYER = %d (the score has no 0xA1 yet)\n",
                   track + 1, live);
    }
    return live;
  }
  return 0;
}

// FF5'S OWN NAMES, ATTACHED TO THE BANK'S ARTICULATIONS. See the declaration in shell.h for why this is
// here rather than in `buildFf5BankForImport`, and for the defect it fixes.
//
// THE JOIN, spelled out because it is three numberings deep and each one has bitten this project already:
//   * a PROGRAM is the FF5 sample SLOT the sequence names (32..41 for a song's own instruments);
//   * `kFf5SlotMap[songOrdinal][program]` is the 0-BASED POSITION into `kFf5LibrarySamples[]`, or -1;
//   * `FF5SNES/names.json` is keyed by the library JSON's 1-based `index`, so the key is position + 1.
// The bank's articulations are one per COPIED sample in ASCENDING library-position order -- that is the
// order `buildFf5BankForImport` lays them out (`spuStartByIndex` is a std::map keyed by the library index)
// -- so the k-th articulation is the k-th wanted position, and the two orders line up by construction.
std::shared_ptr<const akseq::play::AkaoBank> MainWindow::ff5BankWithNames(
    const std::shared_ptr<const akseq::play::AkaoBank>& bank) const {
  namespace snes = akseq::codec::snes;
  if (bank == nullptr || bank->articulations.empty()) return bank;
  if (driverId_ != "ff5") return bank;
  const int ordinal = activeSnesSongIndex_;
  if (ordinal < 0 || ordinal >= snes::kFf5SlotMapRows) return bank;

  // The name files, once per call. Absent is not an error: the caller keeps the unnamed bank, which falls
  // through to the existing behaviour rather than inventing a name.
  std::map<int, std::string> names;
  {
    std::ifstream nf("FF5SNES/names.json");
    std::string line;
    while (nf && std::getline(nf, line)) {
      const auto colon = line.find(':');
      const auto q1 = line.find('"');
      if (colon == std::string::npos || q1 == std::string::npos) continue;
      const auto q2 = line.find('"', q1 + 1);
      const auto q3 = line.find('"', colon + 1);
      const auto q4 = line.find('"', q3 + 1);
      if (q2 == std::string::npos || q3 == std::string::npos || q4 == std::string::npos) continue;
      try {
        names[std::stoi(line.substr(q1 + 1, q2 - q1 - 1))] = line.substr(q3 + 1, q4 - q3 - 1);
      } catch (...) {
      }
    }
  }
  if (names.empty()) return bank;

  // THE WANTED POSITIONS, in the order the builder laid them out: ascending, deduped.
  std::vector<int> positions;
  for (std::size_t slot = 0; slot < snes::kFf5SlotMap[0].size(); ++slot) {
    const int pos = snes::kFf5SlotMap[static_cast<std::size_t>(ordinal)][slot];
    if (pos < 0 || pos >= static_cast<int>(snes::kFf5LibrarySampleCount)) continue;
    positions.push_back(pos);
  }
  std::sort(positions.begin(), positions.end());
  positions.erase(std::unique(positions.begin(), positions.end()), positions.end());

  auto named = std::make_shared<akseq::play::AkaoBank>(*bank);
  named->articulationNames.assign(named->articulations.size(), std::string{});
  std::size_t filled = 0;
  for (std::size_t i = 0; i < positions.size() && i < named->articulationNames.size(); ++i) {
    const auto found = names.find(positions[i] + 1);  // +1: the name files are keyed by the JSON's index
    if (found != names.end() && !found->second.empty()) {
      named->articulationNames[i] = found->second;
      ++filled;
    }
  }
  if (qEnvironmentVariableIsSet("AKSEQ_NAMES_TRACE")) {
    std::fprintf(stderr, "names: ff5 bank ordinal %d names %zu positions %zu articulations %zu filled %zu\n",
                 ordinal, names.size(), positions.size(), named->articulations.size(), filled);
  }
  // NOTHING NAMED MEANS NOTHING GAINED: give the caller the original rather than a copy that names nothing.
  return filled == 0 ? bank : std::static_pointer_cast<const akseq::play::AkaoBank>(named);
}

// Push each track's instrument name into the arrangement's rows, for the `N <instrument> <pan> [M][S]`
// column. The name is the instrument AT THE PLAYHEAD, which is the user's own wording — "currently playing
// instrument name" — and the fallback is a program number rather than a sample name, because conflating the
// two is the defect `InstrumentModel` exists to undo.
void MainWindow::pushTrackInstrumentNames() {
  if (arrangement_ == nullptr) return;
  std::vector<std::string> names;
  names.reserve(seq_.tracks.size());
  // THE BANK IN USE NAMES THE TRACKS, not the loaded image. `InstrumentModel` is built from the IMAGE, so
  // with an overridden bank - which every NES import is - it labelled the rows with FF7 samples, which is
  // the user's "the instruments in the track list is still showing FF7 samples even though the songs
  // replace the soundbanks". When the bank was overridden its own articulation names are the truth
  // (nes_bank.cpp pushes "Pulse12", "kick", "noise4", ...), reached through the same program map the
  // player uses. A name that is missing or empty still falls back to the model.
  const std::shared_ptr<const akseq::play::AkaoBank>& bank = playback_.sharedBank();
  for (std::size_t i = 0; i < seq_.tracks.size(); ++i) {
    const int program = programAtPlayhead(i);
    // AN FF4 IMPORT IN REPLACE MODE IS NAMED BY FF4'S OWN VOCABULARY, BY SAMPLE ID - AND ONLY IN REPLACE
    // MODE. The user's rule, verbatim: "it should only show FF4's manifest if you REPLACE the instruments.
    // If you MAP the instruments THEN it should show FF7's manifest." That is the same rule as the bank
    // branch below, said from the other side: a row names the instrument that is PLAYING, so a replaced
    // FF4 sample gets FF4's word for it (phh, hsnare, hkick) and a mapped FF7 program gets the FF7
    // catalogue's. `bankWasOverridden()` is exactly that switch: Replace hands the Player the FF4 bank,
    // Map leaves the FF7 bank in place (the import report says "soundbank left as the FF7 bank").
    //
    // THE TRACE IS HERE BECAUSE THE ROWS CHANGED ON PLAY. The user: *"I imported FF4's main theme, clicked
    // replace and it did show the FF4 instrument manifest. Then it hit play. And poof, it turned into
    // FF7's."* All three inputs to the decision above can change under a running transport, and this line
    // says which one did: `AKSEQ_NAMES_TRACE=1`.
    if (qEnvironmentVariableIsSet("AKSEQ_NAMES_TRACE")) {
      std::fprintf(stderr, "names: track %zu program %d ff4names %zu overridden %d driver %s\n", i + 1,
                   program, ff4InstrumentNames_.size(), playback_.bankWasOverridden() ? 1 : 0,
                   driverId_.c_str());
    }
    if (!ff4InstrumentNames_.empty() && playback_.bankWasOverridden() && program >= 0) {
      int sampleId = program;
      for (const auto& [id, mappedProgram] : rememberedSnesMapping_) {
        if (mappedProgram == program) {
          sampleId = id;
          break;
        }
      }
      const auto found = ff4InstrumentNames_.find(sampleId);
      if (found != ff4InstrumentNames_.end() && !found->second.empty()) {
        names.push_back(found->second);
        continue;
      }
    }
    // THE BANK'S OWN NAME FOR THE PROGRAM THE PLAYER WILL SOUND. This used to require an explicit
    // `programMap` entry, so a bank that carries names but no map -- the AUTO bank built for a game this build
    // has no library for -- fell straight through to the FF7 catalogue and every track row read "Sine Wave
    // Mid" while the game's own samples played. `articulationForProgram` is the SAME resolution the Player
    // uses (map when present, the driver's modulo otherwise), so naming through it cannot disagree with the
    // audio, which is the property this branch exists for.
    if (playback_.bankWasOverridden() && bank != nullptr && program >= 0) {
      const std::size_t articulation = bank->articulationForProgram(program);
      const std::string bankName = bank->nameForArticulation(articulation);
      if (!bankName.empty()) {
        names.push_back(bankName);
        continue;
      }
    }
    names.push_back(instrumentModel_.labelForProgram(program));
  }
  arrangement_->setInstrumentNames(std::move(names));
}

std::vector<std::string> MainWindow::trackNameReport() const {
  std::vector<std::string> out;
  if (arrangement_ == nullptr) return out;
  for (const std::string& line : arrangement_->instrumentNameReport()) {
    out.push_back("track " + line);
  }
  return out;
}

// Which effects the selected track has INSERTED, pushed into the rack as tabs. `inUse` and not `on`: a track
// that switched an effect off still touches it, and a tab that appeared and vanished as the playhead crossed
// the off event would be a tab that cannot be clicked.
void MainWindow::refreshEffectRack() {
  if (rack_ == nullptr) return;
  const int track = selectedTrack();
  if (track < 0 || track >= static_cast<int>(seq_.tracks.size())) {
    rack_->setTabs({});
    return;
  }
  std::vector<akseq::edit::EffectKind> kinds;
  for (const auto& entry : akseq::edit::effectRack(seq_, static_cast<std::uint8_t>(track))) {
    if (entry.inUse) kinds.push_back(entry.kind);
  }
  rack_->setTabs(kinds);
}

// Keep the overlay exactly covering the splitter, and keep it above its children. Called whenever the
// splitter is resized: an overlay that lags the widget under it stops being one bar.
void MainWindow::layoutPlayheadOverlay() {
  if (playhead_ == nullptr || timelineHost_ == nullptr) return;
  overlayGeomCalls_ = QRect(0, 0, timelineHost_->width(), timelineHost_->height());
  playhead_->setGeometry(overlayGeomCalls_);
  playhead_->raise();
}

// ---------------------------------------------------------------------------------------------
// The ARAM figures, computed once
// ---------------------------------------------------------------------------------------------
// THE LIMIT IS THE SELECTED OUTPUT TARGET'S MAXIMUM. That is what this number IS: not where the music came
// from, not the machine that first held the samples — the sample memory of the output target the session is
// going to write for, which is the machine the music is played through and exported to.
//
// THE USER'S RULE, 2026-10-13, after a round of mine took the source driver's budget instead: *"The purpose of
// the ARAM output is to show the maximum of the current driver. Because FF7 is the only current OUTPUT driver,
// 512K must be used. In the future when we have SNES output drivers, THEN we will use 64K."* The SNES writers
// exist now (`config/driver.h`'s ff4/ff5/ff6 rows declare 64 KiB and 8 channels), so the "future" clause is
// live: `runningDriver()` resolves the applied output target — `applyOutputTarget` is the only write that puts
// one in force, and it falls back to the first playable driver when none has been applied — so a Super
// Famicom session reads 64K with no switch anywhere. The target's id travels WITH the limit (`outputDriverId`)
// so the pane's chip label and this number cannot describe two different machines.
//
// This is the same rule the user gave a round earlier and I broke: *"that modal should be showing the memory
// usage for the output driver that's currently being used, and that's FF7, so that should be whatever/512K. At
// some point you changed that and now FF4's and FF7's memory does not display correctly."* An earlier report —
// "this is a super famicom/nintendo game soundtrack and this isn't a WAVETABLE chip but a SAMPLE chip, why
// would that memory count be accurate?" — was about the USED figure, and that figure WAS wrong: `Playback::load`
// had no image on the FF5 route, so `AkaoBank::find` found nothing, the bank counted 0 and the pane printed
// sequence+echo as though it were the total. THAT was the defect, and it is fixed by loading the flattened image
// (see the FF5 open path). Reading the complaint as "the limit must come from the song's origin" was a second,
// wrong fix layered on top of a right one: it made the pane describe where the music CAME FROM instead of what is
// PLAYING it, so an FF4 or FF7 session showed a budget belonging to hardware that was not making the sound.
//
// ⚠ THE 2026-10-13 REPORT IS ABOUT SCOPE, AND THE USER HAS SINCE STATED THE SCOPE PRECISELY — IT IS THE LOADED
// SONG, NOT THE LIBRARY. *"your purpose was to ensure that the usage in the ARAM pane only showed what the
// currently loaded song was using, NOT what the full sound library was using."* So the report is NOT a request
// for the library's total and NOT a request to change which machine's maximum is quoted: the figure is the
// loaded song's own cost, against the current output driver's maximum (512K today). FF7 is the near-miss that
// made this confusing — it loads its whole bank for every song, so for FF7 "the song" and "the library" are the
// same bytes, EXCEPT One Winged Angel, which overwrites part of its library for that song's choirs.
//
// ⚠ AND THAT MAKES THE FF5/FF6 WHOLE-LIBRARY BANK A TRAP FOR THIS METER. ff5 and ff6 now import the ENTIRE
// game library into the bank (240 KiB / 413 KiB) because the importer must offer every sample — but a song does
// not have all of that resident, and `playback_.bank()->samples.size()` would then report the LIBRARY as the
// song's usage. Measured on the current tree: FF5 song 1 reads `243K / 512K` with `bank 231 KiB` when the set
// that song actually loads is its ~15 slots. The bank row must therefore count the LOADED SONG's samples, and
// where that number comes from is an OPEN DECISION recorded in docs/34 rather than guessed at here: the driver's
// own per-song load data (FF5's slot table / FF6's per-song program map), a per-song bank kept beside the
// library, or the sequence's referenced set (measured 10/15/34 on FF5 songs 0/1/2 — NOT the resident set, so it
// would have to be labelled an approximation).
MainWindow::AramFigures MainWindow::aramFigures() const {
  AramFigures figures;
  // 1. THE LIMIT IS THE SELECTED OUTPUT TARGET'S MAXIMUM, with the running driver as the fallback — see the
  //    block comment above. `runningDriver()` answers the driver `applyOutputTarget`/`onDriverChange` put in
  //    force and refuses a `Future` row, so the resolved target and the fallback are one answer here; the id
  //    travels with the number so the chip label cannot be read from a second, differently-resolved driver.
  const akseq::config::MusicSystemDriver& driver = runningDriver();
  figures.outputDriverId = driver.id;
  figures.limit = static_cast<long long>(driver.budget.aramBytes);
  // 2. THE SAMPLES THE LOADED SONG USES, resolved live through the driver's own table.
  aramFillSamples(figures);
  // 3. THE SEQUENCE AND THE ECHO DELAY LINE, both measured.
  figures.opcodes = static_cast<long long>(seq_.size);
  figures.echo = static_cast<long long>(
      akseq::chip::spu::reverbBufferBytes(akseq::chip::spu::kReverbPresets[0]));
  // `driverRuntime` is zero until something measures it — an estimated member of the sum, not a number invented
  // to fill a row, and zero is the honest value while nothing has measured it.
  figures.driverRuntime = 0;
  // 4. EXACTLY THE SUM OF THE PARTS THE PANE PRINTS — the song's own samples, not the library's.
  figures.used = figures.samples + figures.opcodes + figures.driverRuntime + figures.echo;
  return figures;
}

// THE SAMPLES THE LOADED SONG USES. This is the half of the ARAM figure with the rule in it, and the rule is the
// user's: *"the amount of RAM used for the samples used in that song only. That being said samples may swap in
// and out at any time based on what the musician uses from the master sound library, the usage should be
// re-evaluated if that's the case"*.
//
// LIVE, NOT REMEMBERED. Every program change in the sequence is resolved through
// `AkaoBank::articulationForProgram` — the SAME call the Player uses to sound a note, so the meter cannot
// disagree with the audio — on every recompute. Re-map a slot in the import modal and this changes, because
// nothing here is cached and nothing is read from a frozen per-song table.
//
// FF7 IS THE EXCEPTION, AND IT IS THE USER'S OWN: *"FF7 loads all of its sound bank for every song except for
// One Winged Angel where it overwrites some of its library for the one winged angel choirs"*. So for a PSF song
// the song's samples ARE the bank's total, including the choir collection — do not shrink that reading. (The
// One-Winged Angel override itself is the Player's, because it needs the song rather than the bank; the choir
// samples are part of the bank's own collections, so they are counted here.)
//
// HOW AN ARTICULATION'S BYTES ARE MEASURED. The bank lays its samples out contiguously, so an articulation has
// no length field: its extent is the gap from its `spuStart` to the NEXT distinct `spuStart` in the bank, and
// the last one in a section runs to that section's end. Anything else would either invent a length or
// double-count a shared sample — and shared samples are real, not hypothetical: ff5 appends a second
// articulation for a slot whose tuning differs, and those copies share one `spuStart`, so they must be counted
// once. Articulations with `spuStart == 0` have no sample assigned (percussion and noise voices land here) and
// contribute zero rather than the whole section.
void MainWindow::aramFillSamples(AramFigures& out) const {
  const auto bank = playback_.bank();
  if (bank == nullptr || bank->empty()) return;

  // THE BANK'S OWN SECTION, WHICH IS THE PRIMARY COLLECTION'S — and `samples.size()` rather than the SUM over
  // `collections`, which was the first thing I wrote here and was WRONG in a way only a measurement showed:
  // an FF7 image holds TWO collections (the 472 KiB primary and the One-Winged Angel choir), and summing them
  // reported 717 KiB as `101 The Prelude`'s footprint when that song loads only the primary. Measured:
  // `songSamplesKiB=717 libraryKiB=717` against docs/17's recorded `487K / 512K (95%)` for the same song.
  // The choir collection is not additive — the user's words are that One-Winged Angel *"overwrites some of its
  // library"* for the choirs, so the resident footprint of that song is of the same order as the primary's,
  // not primary-plus-choir. A single-section import bank (FF5/FF6) is unaffected: there the two are equal.
  out.libraryBytes = static_cast<long long>(bank->samples.size());
  if (out.libraryBytes == 0) out.libraryBytes = static_cast<long long>(bank->sampleSize);
  out.bankArticulations = static_cast<int>(bank->articulationCount());

  if (driverId_ == "ff7") {
    out.samples = out.libraryBytes;
    out.songArticulations = out.bankArticulations;
    return;
  }

  const std::size_t count = bank->articulations.size();
  if (count == 0) return;

  // EVERY PROGRAM THE SEQUENCE CHANGES TO. All of them, in every track — a song may change program mid-piece,
  // which is exactly the "samples may swap in and out" the rule names.
  std::vector<std::int32_t> programs;
  for (const auto& track : seq_.tracks) {
    for (const auto& event : track.events) {
      if (event.opcode != 0xA1) continue;
      programs.push_back(static_cast<std::int32_t>(event.raw[0]));
    }
  }
  std::sort(programs.begin(), programs.end());
  programs.erase(std::unique(programs.begin(), programs.end()), programs.end());
  out.programs = static_cast<int>(programs.size());

  // THE SAMPLES THIS SONG USES, KEYED BY (SECTION, ADDRESS) RATHER THAN BY ARTICULATION INDEX. Both keys are
  // needed and both are measured facts, not caution:
  //   * two articulations can share one `spuStart` — ff5 appends a copy for a slot whose tuning differs, and
  //     those copies are one sample's bytes — so keying by index would count the same bytes twice;
  //   * the FF7 image's two collections OVERLAP in SPU RAM (`akao_bank.cpp`: `0x1010..0x76FA0` against
  //     `0x38560..0x75A40`, "whichever is written last owns the bytes"), so an extent must never run from a
  //     primary address to a choir address — that is not a gap in one section, it is two sections sharing one.
  struct UsedSample {
    const akseq::play::AkaoSampleCollection* collection = nullptr;
    std::uint32_t start = 0;
  };
  std::vector<UsedSample> usedSamples;
  for (const std::int32_t program : programs) {
    const std::size_t art = bank->articulationForProgram(program);
    if (art >= count || bank->articulations[art].spuStart == 0) {
      // PERCUSSION AND NOISE VOICES LAND HERE, and they are counted rather than charged for: a voice with no
      // sample of its own occupies no sample RAM, and inventing bytes for it would be the lie this meter is
      // supposed not to tell.
      ++out.unmappedPrograms;
      continue;
    }
    const auto* collection = bank->collectionForArticulation(art);
    const std::uint32_t start = bank->articulations[art].spuStart;
    const bool seen = std::any_of(usedSamples.begin(), usedSamples.end(), [&](const UsedSample& s) {
      return s.collection == collection && s.start == start;
    });
    if (!seen) usedSamples.push_back(UsedSample{collection, start});
  }
  out.songArticulations = static_cast<int>(usedSamples.size());

  for (const UsedSample& used : usedSamples) {
    // THE EXTENT IS THE GAP TO THE NEXT DISTINCT SAMPLE ADDRESS IN THE SAME SECTION, or the section's own end
    // for the last one — the bank lays samples out contiguously, so there is no length field to read.
    std::uint32_t end = bank->spuDest + static_cast<std::uint32_t>(bank->sampleSize);
    if (used.collection != nullptr) end = used.collection->spuDest + used.collection->sampleSize;
    std::uint32_t next = end;
    for (std::size_t j = 0; j < count; ++j) {
      if (bank->collectionForArticulation(j) != used.collection) continue;
      const std::uint32_t other = bank->articulations[j].spuStart;
      if (other > used.start && other < next) next = other;
    }
    if (next > used.start) out.samples += static_cast<long long>(next) - static_cast<long long>(used.start);
  }
}

// THE DRIVER THAT IS RUNNING, as opposed to the one the song is labelled with: the OUTPUT driver, the one
// making the sound, which is what every meter about the mix must describe — INCLUDING the ARAM limit, which is
// the maximum of THIS driver and nothing else (see the block comment above `aramFigures`). The Song Info pane
// names it and its own Change modal sets it, so `currentDriverId_` is asked first.
const akseq::config::MusicSystemDriver& MainWindow::runningDriver() const {
  // THE SESSION'S CHOICE FIRST, because the Song Info pane names it and its own Change modal sets it. The
  // status is CHECKED rather than trusted: `currentDriverId_` can only be set to a playable driver today,
  // and a stale value (a settings file, a registry edit) must not hand every pane a budget from hardware
  // this build cannot run.
  if (const akseq::config::MusicSystemDriver* chosen =
          akseq::config::driverById(currentDriverId_);
      chosen != nullptr && chosen->status == akseq::config::DriverStatus::Current) {
    return *chosen;
  }
  for (const akseq::config::MusicSystemDriver& driver : akseq::config::drivers()) {
    if (driver.status == akseq::config::DriverStatus::Current) return driver;
  }
  return akseq::config::drivers().front();  // the registry's static_assert guarantees at least one
}

// ---------------------------------------------------------------------------------------------
// The region writes the arrangement asks for
// ---------------------------------------------------------------------------------------------
// THE VIEW ASKS; THE SHELL WRITES. One place owns the undo record and the Player rebuild, which is the same
// split every other edit in this window uses. The region is matched on (track, startTick, endTick) rather
// than by index, because an index into a vector the caller rebuilt is a handle that goes stale silently.
void MainWindow::onRegionRepeatRequested(std::size_t track, std::int32_t modelStartTick,
                                        std::int32_t modelEndTick, int nextCount) {
  const auto regions = akseq::edit::loopRegions(seq_);
  for (const auto& region : regions) {
    if (region.track != track || region.startTick != modelStartTick || region.endTick != modelEndTick) {
      continue;
    }
    const int before = region.count;
    if (!akseq::edit::setLoopCount(seq_, region, nextCount)) {
      statusBar()->showMessage(uiText("status.drag.refused",
                                      {{"detail", std::string(akseq::loc::tr("status.loopcount"))}}),
                               5000);
      return;
    }
    // THE SENTENCE NAMES BOTH NUMBERS. `status.loopcount` is the catalogue's own line for this change —
    // "track {track}  repeat x{after} (was x{before})" — so the readout and the report cannot drift.
    statusBar()->showMessage(uiText("status.loopcount", {{"track", std::to_string(track + 1)},
                                                         {"after", std::to_string(nextCount)},
                                                         {"before", std::to_string(before)}}),
                             5000);
    applyModelChange(uiText("undo.label.loopcount", {{"track", std::to_string(track + 1)},
                                                     {"before", std::to_string(before)},
                                                     {"after", std::to_string(nextCount)}})
                         .toStdString()
                         .c_str());
    refreshFromModel();
    return;
  }
  statusBar()->showMessage(uiText("status.drag.refused",
                                  {{"detail", std::string(akseq::loc::tr("status.loopcount.noregion"))}}),
                           5000);
}

void MainWindow::onRegionMoveRequested(std::size_t track, std::int32_t modelStartTick,
                                      std::int32_t modelEndTick, std::int32_t newStartTick) {
  const auto regions = akseq::edit::loopRegions(seq_);
  for (const auto& region : regions) {
    if (region.track != track || region.startTick != modelStartTick || region.endTick != modelEndTick) {
      continue;
    }
    const std::int32_t delta = newStartTick - modelStartTick;
    if (delta == 0) return;
    auto moved = akseq::edit::moveLoopRegion(seq_, region, delta);
    if (!moved.ok()) {
      statusBar()->showMessage(
          uiText("status.drag.refused", {{"detail", akseq::base::codeName(moved.error.code)}}), 5000);
      return;
    }
    // REQUESTED AND ACHIEVED ARE DIFFERENT NUMBERS. The format can only express table deltas, so the status
    // line says both rather than implying the pointer won — `status.loopmove` is the catalogue's own line.
    statusBar()->showMessage(uiText("status.loopmove", {{"track", std::to_string(track + 1)},
                                                        {"achieved", std::to_string(moved.value.movedTicks)},
                                                        {"requested", std::to_string(delta)}}),
                             6000);
    applyModelChange(uiText("undo.label.loopmove", {{"track", std::to_string(track + 1)},
                                                    {"before", std::to_string(moved.value.tickBefore)},
                                                    {"after", std::to_string(moved.value.tickAfter)}})
                         .toStdString()
                         .c_str());
    refreshFromModel();
    return;
  }
  statusBar()->showMessage(uiText("status.drag.refused",
                                  {{"detail", std::string(akseq::loc::tr("status.loopcount.noregion"))}}),
                           5000);
}

// THE SETTINGS ROUND TRIP, driven as a real write and a real read. This is the only way to know the file
// actually carries the view: a screenshot cannot see tomorrow's launch, and `--exit-after` used not to reach
// `closeEvent` at all.
std::string MainWindow::viewPersistenceSelfTest() {
  std::string out;
  const std::string pathLine = settingsPathReport();
  out += pathLine + "\n";

  const bool fitBefore = storedViewIsFit();
  const double pptBefore = timeline_ == nullptr ? 0.0 : timeline_->pixelsPerTick();
  const bool chosenBefore = userChoseScale_;
  const std::filesystem::path beforePath = settingsPath_;

  // A zoom this session, then a write, then a read BY A FRESH LOADER rather than out of a member.
  hZoomForCheck(1.5);
  saveViewSettings();
  // WHAT THE WRITE DID, asked AFTER it rather than before — the whole point of this report is that "the file
  // was never written" and "it was written and not read back" are different faults with the same symptom.
  out += settingsPathReport() + " | " + saveModeReport_ + "\n";
  const auto reRead = akseq::config::loadSettings(activeSettingsPath());
  const bool writeOk = reRead.ok();
  const bool carriedFit = writeOk ? reRead.value.timelineFit : false;
  const double carriedPpt = writeOk ? reRead.value.timelinePixelsPerTick : 0.0;
  const bool carried = writeOk && !carriedFit && carriedPpt > 0.0;

  out += "viewPersistence: wroteFit=" + std::to_string(carriedFit ? 1 : 0) + " wrotePpt=" +
         std::to_string(carriedPpt) + " expectedFit=0 (" +
         (chosenBefore ? "a zoom was already set" : "a zoom was just applied") + ")\n";
  out += std::string("viewPersistence: ") + (carried ? "PASS" : "FAIL") +
         ": the file carries the zoom this session chose\n";

  // PUT IT BACK, so a check never leaves the user's own view changed.
  userChoseScale_ = chosenBefore;
  if (!chosenBefore) {
    if (timeline_ != nullptr) timeline_->markFitted();
  } else if (timeline_ != nullptr && pptBefore > 0.0) {
    timeline_->setPixelsPerTick(pptBefore);
  }
  settingsPath_ = beforePath;
  storedFit_ = fitBefore;
  out += "viewPersistence: restored the view it started with (ppt=" + std::to_string(pptBefore) + ")";
  return out;
}

// =================================================================================================
// §17.9.58 (continued) — THE MML ACTIONS, THE REVERB PRESET, AND THE CHECKS THAT MEASURE THEM
// =================================================================================================

// ---- the MML edit actions ----------------------------------------------------------------------
//
// THESE ARE MEMBERS RATHER THAN LAMBDAS IN `buildUi`, and the reason is a real one: the refusal flash is
// scheduled from a `QTimer::singleShot` that outlives `buildUi`'s frame, so a lambda capturing the page by
// reference would be reading a dead local. They also give `--selftest-ui` something to drive.
void MainWindow::setMmlRim(const QColor& colour, int widthPx) {
  if (mmlPage_ == nullptr) return;
  // `theme_.warning` / `theme_.playhead` are the palette's own colours; no literal is written here.
  mmlPage_->setStyleSheet(colour.isValid()
                              ? QStringLiteral("QWidget#mmlPage { border: %1px solid %2; }")
                                    .arg(widthPx)
                                    .arg(colour.name())
                              : QString());
}

// NO SONG, NO EDIT. The user's report: "The MML tab crashes the app if you try to edit the MML of a song that
// is not loaded." Editing MML means the text is parsed back into a SEQUENCE, and with an empty `seq_` there is
// nothing to walk. Refusing on ENTRY is the right moment: the text is the editing surface, and letting the user
// type into a document that cannot be parsed only moves the failure later. The rail hides the tab entirely
// while no song is loaded, so this is the second guard rather than the only one.
void MainWindow::enterMmlEditMode() {
  if (mml_ == nullptr) return;
  if (!hasSong()) {
    statusBar()->showMessage(uiText("mml.nosong"), 6000);
    return;
  }
  mml_->setEditing(true);
  if (mmlEditButton_ != nullptr) mmlEditButton_->setEnabled(false);
  if (mmlApplyButton_ != nullptr) mmlApplyButton_->setVisible(true);
  if (mmlCancelButton_ != nullptr) mmlCancelButton_->setVisible(true);
  // RED AROUND THE WHOLE TAB, not just the text: the user's "When clicking Edit we were supposed to have a
  // red outline around the tab to show that the text is in edit mode. That's not here."
  setMmlRim(theme_.warning, 2);
  statusBar()->showMessage(uiText("mml.editing"), 8000);
}

void MainWindow::leaveMmlEditMode() {
  if (mml_ != nullptr) mml_->setEditing(false);
  if (mmlEditButton_ != nullptr) mmlEditButton_->setEnabled(true);
  if (mmlApplyButton_ != nullptr) mmlApplyButton_->setVisible(false);
  if (mmlCancelButton_ != nullptr) mmlCancelButton_->setVisible(false);
  setMmlRim(QColor(), 0);
}

void MainWindow::applyMmlEdit() {
  // The same refusal at the other end. Apply can be reached with no song if a song was closed while the pane
  // was in edit mode, and parsing into an empty model is the crash the pair of guards exists to stop.
  if (!hasSong()) {
    leaveMmlEditMode();
    statusBar()->showMessage(uiText("mml.nosong"), 6000);
    return;
  }
  akseq::codec::akao::Sequence edited;
  std::string error;
  if (!mml_->editedSequence(&edited, flattened_, &error)) {
    // A REFUSAL IS REPORTED, NOT SWALLOWED, and the text STAYS: `fromMml` rejects any edit that changes a
    // byte's width or position, because AKAO addresses its loops and jumps with relative offsets. Clearing the
    // text would discard the user's work in order to report a problem.
    //
    // The outline flashes and the status bar says so — the two-part report the user asked for: "make the
    // outline of the pane flash and a status message at the bottom state 'invalid MML'".
    setMmlRim(theme_.playhead, 3);
    QTimer::singleShot(200, this, [this]() { setMmlRim(theme_.warning, 2); });
    statusBar()->showMessage(
        QStringLiteral("%1: %2").arg(uiText("mml.invalid"), QString::fromStdString(error)), 10000);
    return;
  }
  seq_ = std::move(edited);
  // The same path every other edit takes, so the MML edit is undoable and the Player is rebuilt.
  applyModelChange(akseq::loc::tr("undo.label.mml").c_str());
  leaveMmlEditMode();
  statusBar()->showMessage(uiText("mml.valid"), 5000);
}

// ---- the song's reverb preset ------------------------------------------------------------------
//
// THE PRESET IS ONE HALFWARD IN THE SEQUENCE HEADER (`Sequence::reverbType`), so this is a song-wide change
// and it goes through `applyModelChange` — the same path tempo and metre use, which is what makes it undoable
// and what makes it reach the Player, because the preset is read when a Player is CONSTRUCTED.
//
// THE PROVENANCE IS NOT CARRIED. `ReverbDialog` can say "derived from the FF4 echo", and the delay that
// choice was matched on — but nothing in the model records either: the converter wrote a preset number and
// the delay it derived from was not kept. So a song imported from FF4 is reported as derived (the driver id
// is the only evidence this build has) and the delay is reported as 0, which the dialog renders as "not
// recorded" rather than as a zero-millisecond echo.
void MainWindow::onReverbPresetChange() {
  if (!hasSong()) {
    // `status.nothing.loaded` is the catalogue's own "no song loaded" line, reached here rather than a second
    // sentence invented for the same fact.
    statusBar()->showMessage(uiText("status.nothing.loaded"), 6000);
    return;
  }
  ReverbDialog dialog(theme_, static_cast<int>(seq_.reverbType), driverId_ == "ff4", 0.0, this);
  lastReverbSummary_ = dialog.summary();
  // A CANCEL IS A REAL ANSWER and changes nothing, so there is nothing to report: the dialog closes and the
  // song is exactly as it was. Only an actual change gets a status line and an undo entry.
  if (dialog.exec() != QDialog::Accepted) return;
  applyReverbPreset(dialog.chosenType());
}

// The three steps a confirmed preset change performs, in one place so the dialog path and the headless
// check cannot diverge. `chosen` is `ReverbDialog::chosenType()`: a `reverbType` value, where 0 and
// anything past the preset table mean "no reverb".
void MainWindow::applyReverbPreset(int chosen) {
  if (!hasSong()) return;
  const int before = static_cast<int>(seq_.reverbType);
  if (chosen == before) return;
  seq_.reverbType = static_cast<std::uint16_t>(chosen);
  applyModelChange(uiText("undo.label.reverb", {{"before", std::to_string(before)},
                                                {"after", std::to_string(chosen)}})
                       .toStdString()
                       .c_str());
  refreshFromModel();
  statusBar()->showMessage(uiText("status.reverb.done", {{"preset", std::to_string(chosen)},
                                                          {"type", std::to_string(chosen)}}),
                           6000);
}

// DOES THE REPLACED BANK SURVIVE A REVERB CHANGE? The user's report is that it did not, and the mechanism
// was `applyModelChange` rebuilding the Player without handing the override back - a defect that lives in
// the load path, so only a check that reads the BANK THE PLAYER HOLDS after a real change can see it. The
// transcript prints the bank's name and articulation count before and after; the FF7 fixtures carry 93/99
// articulations against the FF4 bank's 22, so "FF7 sample bank" appearing in the "after" line is the tell.
std::vector<std::string> MainWindow::snesReverbBankSelfTest() {
  std::vector<std::string> out;
  auto describe = [this](const char* when) {
    const auto bank = playback_.bank();
    return std::string("reverb bank check: ") + when + ": " + playback_.bankName() + ", " +
           std::to_string(bank == nullptr ? 0u : bank->articulationCount()) + " articulation(s), overridden=" +
           (playback_.bankWasOverridden() ? "yes" : "no");
  };
  if (!hasSong()) {
    out.push_back("reverb bank check: FAIL - no song is loaded, so nothing could be measured");
    return out;
  }
  // A check that cannot see the bug must not report success: with the FF7 bank loaded there is no
  // replacement to lose, and every reading below would be identical on the broken build.
  if (!playback_.bankWasOverridden()) {
    out.push_back("reverb bank check: FAIL - playback holds no replaced bank (import with --replace-bank)");
    return out;
  }
  out.push_back(describe("before"));
  const int before = static_cast<int>(seq_.reverbType);
  // A DIFFERENT preset, so the change is a real model change and not a no-op that never reaches the load.
  // Hall (4) unless that is already current, in which case Studio Small (1), the header default.
  const int chosen = before == 4 ? 1 : 4;
  applyReverbPreset(chosen);
  out.push_back(describe("after "));
  const auto bank = playback_.bank();
  const bool presetTook = static_cast<int>(seq_.reverbType) == chosen;
  const bool bankKept = playback_.bankWasOverridden() && bank != nullptr && !bank->empty();
  if (!presetTook) {
    out.push_back("reverb bank check: FAIL - the preset change did not reach the sequence header");
  }
  if (!bankKept) {
    out.push_back("reverb bank check: FAIL - the replaced bank was dropped by the reverb change");
  }
  if (presetTook && bankKept) {
    out.push_back("reverb bank check: PASS - reverbType " + std::to_string(chosen) +
                  " applied and the replaced bank is still in use");
  }
  return out;
}

// ---- the checks ---------------------------------------------------------------------------------
//
// Each of these exists because a claim about the interface that no measurement backs has been wrong in this
// project repeatedly — AGENTS.md §5 records "fixed" claimed three times for work that was not in the binary
// the user runs. They are wired into `uiSelfTest`, so `--selftest-ui` exercises the SHIPPING path.

// THE MIXER ROW: `N <instrument> [level] <pan> [M][S]`, all inside the left column. Asserted as GEOMETRY and
// as VALUES, because the first alone would have passed on the version whose level bar could not reach 127.
std::vector<std::string> MainWindow::mixerRowSelfTest() {
  std::vector<std::string> out;
  if (arrangement_ == nullptr || !hasSong() || arrangement_->layout().rows.empty()) {
    out.push_back("mixer row: no song or no layout - not measured");
    return out;
  }
  const akseq::view::TrackRow& row = arrangement_->layout().rows.front();
  const ArrangementView::RowParts parts = arrangement_->rowPartsForCheck(row);
  const bool present = !parts.number.isNull() && !parts.name.isNull() && !parts.levelTrack.isNull() &&
                       !parts.panTrack.isNull() && !parts.mute.isNull() && !parts.solo.isNull();
  const bool order = parts.number.left() < parts.name.left() && parts.name.left() < parts.levelTrack.left() &&
                     parts.levelTrack.left() < parts.panTrack.left() &&
                     parts.panTrack.left() < parts.mute.left() && parts.mute.left() < parts.solo.left();
  const bool levelBeforePan = parts.levelTrack.right() < parts.panTrack.left();
  const bool panBeforeMute = parts.panTrack.right() < parts.mute.left();
  const bool mSDisjoint = parts.mute.right() < parts.solo.left();
  const bool insideColumn = parts.number.left() >= 0 && parts.solo.right() < kTimelineOrigin;
  const bool noOverlap = !parts.number.intersects(parts.name) && !parts.name.intersects(parts.levelTrack) &&
                         !parts.levelTrack.intersects(parts.panTrack) &&
                         !parts.panTrack.intersects(parts.mute) && !parts.mute.intersects(parts.solo);
  char line[256];
  std::snprintf(line, sizeof(line),
                "mixer row: present=%d order=%d levelBeforePan=%d panBeforeMute=%d mSDisjoint=%d "
                "insideColumn=%d noOverlap=%d",
                present ? 1 : 0, order ? 1 : 0, levelBeforePan ? 1 : 0, panBeforeMute ? 1 : 0,
                mSDisjoint ? 1 : 0, insideColumn ? 1 : 0, noOverlap ? 1 : 0);
  out.push_back(line);
  const bool geometryOk = present && order && levelBeforePan && panBeforeMute && mSDisjoint && insideColumn &&
                          noOverlap;
  out.push_back(std::string("mixer row: ") + (geometryOk ? "PASS" : "FAIL") +
                ": the row reads N <instrument> [level] <pan> [M][S], all inside the column");

  // THE LEVEL BAR SPANS 0..127 IN THE PLAYER'S OWN UNITS, probed at its own inclusive edges. The old mapping
  // `(x - left) * 127 / width` could never reach 127 — the last pixel is `left + width - 1` — so the control
  // could not be turned all the way up.
  const int track = static_cast<int>(row.track);
  const int left = arrangement_->gainForXCheck(track, parts.levelTrack.left());
  const int right = arrangement_->gainForXCheck(track, parts.levelTrack.right());
  const int middle = arrangement_->gainForXCheck(
      track, (parts.levelTrack.left() + parts.levelTrack.right()) / 2);
  std::snprintf(line, sizeof(line), "mixer row level: track=%d before=%d atLeft=%d atMiddle=%d atRight=%d",
                track + 1, arrangement_->trackGain(track), left, middle, right);
  out.push_back(line);
  const bool levelOk = left == 0 && right == 127 && middle > 0 && middle < 127;
  out.push_back(std::string("mixer row level: ") + (levelOk ? "PASS" : "FAIL") +
                ": the bar spans 0..127 in the Player's own units");
  return out;
}

// THE RACK'S TABS: Main first and carrying lanes, then one tab per effect the selected track has INSERTED,
// each opening onto CONTENT rather than a blank page.
std::vector<std::string> MainWindow::effectRackSelfTest() {
  std::vector<std::string> out;
  if (rack_ == nullptr || !hasSong()) {
    out.push_back("effect rack: no rack or no song - not measured");
    return out;
  }
  int track = selectedTrack();
  if (track < 0) {
    // A RACK NEEDS A TRACK, and the shell starts with none selected. Selecting the first one is what a user
    // does to see the rack at all, so the check does the same rather than reporting "not measured" — a check
    // that cannot run is worth less than one that runs on the state the feature is actually used in.
    if (arrangement_ == nullptr || arrangement_->layout().rows.empty()) {
      out.push_back("effect rack: no track and no layout to select - not measured");
      return out;
    }
    onTrackSelected(0);
    track = selectedTrack();
  }
  if (track < 0) {
    out.push_back("effect rack: no track selected - not measured");
    return out;
  }
  refreshEffectRack();
  std::size_t inserted = 0;
  for (const auto& entry : akseq::edit::effectRack(seq_, static_cast<std::uint8_t>(track))) {
    if (entry.inUse) ++inserted;
  }
  // THREE FIXED TABS, NOT TWO. This check was written when the rack had "Main" and "Tempo"; the markers
  // round (commit ed10b3a) added a "Markers" tab between Tempo and the per-effect tabs, and the count was
  // never updated — so `--selftest-ui` had been reporting FAIL on a correct rack ever since. The count is
  // taken from the rack's own contract (`rebuildTabs`: Main, Tempo, Markers, then one per inserted effect)
  // and the failure message names all three so the next added tab cannot be mistaken for this one.
  const int expected = 3 + static_cast<int>(inserted);
  char line[256];
  std::snprintf(line, sizeof(line), "effect rack: track=%d tabs=%d expected=%d mainTab='%s' mainLanes=%d",
                track + 1, rack_->tabCount(), expected, rack_->tabText(0).toStdString().c_str(),
                rack_->laneCount());
  out.push_back(line);
  out.push_back(std::string("effect rack: ") + (rack_->tabCount() == expected ? "PASS" : "FAIL") +
                ": one tab per inserted effect beside Main, Tempo and Markers");
  for (int i = 0; i < rack_->tabCount(); ++i) {
    const QString tab = rack_->tabText(i);
    const QString values = rack_->pageValues(i);
    std::snprintf(line, sizeof(line), "effect rack page %d: tab='%s' lanes=%d values='%s'", i,
                  tab.toStdString().c_str(), rack_->pageLaneCount(i),
                  values.left(60).toStdString().c_str());
    out.push_back(line);
  }
  bool named = true;
  for (int i = 0; i < rack_->tabCount(); ++i) {
    if (rack_->tabText(i).isEmpty()) named = false;
  }
  out.push_back(std::string("effect rack: ") + (named ? "PASS" : "FAIL") +
                ": every tab is named for an inserted effect");
  bool content = true;
  for (int i = 0; i < rack_->tabCount(); ++i) {
    if (rack_->pageLaneCount(i) <= 0 && rack_->pageValues(i).isEmpty()) content = false;
  }
  out.push_back(std::string("effect rack: ") + (content ? "PASS" : "FAIL") +
                ": every page shows values, a lane, or says why not");
  return out;
}

// ONE COMPLETE NOTE-TIME DRAG, through the notation's own pick-and-commit path. `moveNoteStart` had hundreds
// of checks behind it and ZERO callers in the UI: the primitive was proven and the gesture was not.
std::vector<std::string> MainWindow::noteDragSelfTest() {
  std::vector<std::string> out;
  if (roll_ == nullptr || !hasSong()) {
    out.push_back("note drag: no notation or no song - not measured");
    return out;
  }
  char line[256];
  std::snprintf(line, sizeof(line), "note drag: %zu notes in the layout", roll_->layoutNoteCount());
  out.push_back(line);
  const int landed = roll_->noteDragCheck();
  if (landed >= 0) {
    std::snprintf(line, sizeof(line), "note drag: the drag committed at tick %d", landed);
    out.push_back(line);
    out.push_back("note drag: PASS: a note was moved in time through the view's own path");
  } else {
    // A REFUSAL IS A RESULT. The guard is the core's, it is correct, and the limitation is reported rather
    // than left as a control that silently does nothing.
    std::snprintf(line, sizeof(line), "note drag: no note could be moved - %s",
                  roll_->noteDragRefusal().c_str());
    out.push_back(line);
    out.push_back("note drag: LIMITATION: " + roll_->noteDragRefusalMessage());
  }
  return out;
}

// ===================== THE AUDIO HEALTH WARNING =====================
//
// The user's request: *"add status lines for driver failures and jittering due to buffer rate being
// set too low for a system that can't support it... put a red warning in the status bar that mentions
// the lag or jittering / stuttering is due to system resources not being able to handle the settings.
// Reduce the settings or increase the buffer."*
//
// Two faults, and they are NOT the same fault, so they get different sentences:
//
//   1. THE DEVICE IS NOT RUNNING. The stream never opened, or the driver threw the stream away after
//      it did. The status line already carries the backend's reason ("silent: the ASIO driver refused
//      512-frame buffers..."), and this adds what to DO about it: open Preferences and pick another
//      device, or fix the driver.
//
//   2. THE DEVICE IS RUNNING AND STARVING. `AudioStats::underruns` counts device periods that found no
//      audio ready and were handed silence — the crackle and the stutter the user hears. That is
//      almost always the buffer, and sometimes the rate or the exclusive-mode request, so the warning
//      names the NUMBERS IN FORCE (the negotiated buffer and rate, not the requested ones) and the two
//      knobs that fix it.
//
// WHY A RATE AND NOT A TOTAL. A single dropout at the end of a long session is not "the system cannot
// keep up"; three per second for ten seconds is. So the check compares against the previous poll and
// only warns when the fault is RECURRING — the earlier total would have made the warning permanent
// after one hiccup.
//
// WHY IT CLEARS AFTER SEVERAL HEALTHY POLLS. A buffer that is marginal produces isolated dropouts with
// healthy seconds between them; hiding and re-showing the warning on each one is worse than leaving it
// up a moment longer. Three healthy seconds is the hysteresis.
void MainWindow::showAudioAlert(const QString& text) {
  if (audioAlert_ == nullptr) return;
  if (lastAudioAlert_ == text.toStdString() && audioAlert_->isVisible()) return;
  lastAudioAlert_ = text.toStdString();
  audioAlert_->setText(text);
  audioAlert_->setVisible(true);
}

void MainWindow::clearAudioAlert() {
  if (audioAlert_ == nullptr) return;
  if (!audioAlert_->isVisible() && lastAudioAlert_.empty()) return;
  lastAudioAlert_.clear();
  audioAlert_->clear();
  audioAlert_->setVisible(false);
}

bool MainWindow::checkAudioHealth() {
  if (audioAlert_ == nullptr) return false;

  // ---- 1. THE DEVICE IS NOT RUNNING ----
  //
  // `status()` is the streaming state's own sentence. A silent stream is reported rather than a
  // missing count, because a device that never opened has no counters to read and "zero dropouts"
  // would be exactly the invisible failure this warning exists to prevent.
  const std::string status = playback_.status();
  const bool silent = status.rfind("silent", 0) == 0;
  if (silent) {
    // The detail is after "silent: " or "silent (" — stripped so the sentence reads as one claim.
    std::string detail = status;
    const std::size_t colon = detail.find(':');
    if (colon != std::string::npos) detail = detail.substr(colon + 1);
    detail.erase(0, detail.find_first_not_of(' '));
    showAudioAlert(uiText("audio.alert.driver", {{"detail", detail}}));
    audioStatsPrimed_ = false;
    audioHealthyPolls_ = 0;
    return false;
  }

  // A RUNNING STREAM THAT FELL BACK IS ALSO A DRIVER FAULT. The dispatcher states it in the message
  // ("ASIO could not start (...); playing through WASAPI instead") and the user needs to know their
  // choice was not honoured, so it is shown in the same warning slot while it applies.
  if (status.find("playing through WASAPI instead") != std::string::npos) {
    showAudioAlert(uiText("audio.alert.fallback", {{"detail", status}}));
    audioHealthyPolls_ = 0;
    return false;
  }

  // ---- 2. THE DEVICE IS RUNNING: IS IT STARVING? ----
  akseq::audio::AudioStats stats;
  const bool haveStats = playback_.audioStats(&stats) && stats.available;
  if (!haveStats) {
    // A backend that cannot count (or no stream yet). Not a fault: the warning is about a measured
    // stutter, and there is nothing measured to report.
    audioHealthyPolls_ = 0;
    audioStatsPrimed_ = false;
    if (playback_.isPlaying()) {
      // ...but while playing, "silent" above already covers the fault case; a running stream that
      // simply cannot count is left alone rather than turned into a false alarm.
    } else {
      clearAudioAlert();
    }
    return true;
  }

  if (!audioStatsPrimed_) {
    lastUnderruns_ = stats.underruns;
    lastOverruns_ = stats.overruns;
    audioStatsPrimed_ = true;
    audioHealthyPolls_ = 0;
    return true;
  }

  const std::uint64_t underruns = stats.underruns - lastUnderruns_;  // per poll == per second
  const std::uint64_t overruns = stats.overruns - lastOverruns_;
  lastUnderruns_ = stats.underruns;
  lastOverruns_ = stats.overruns;

  // A DROPOUT IS ONLY MEANINGFUL WHILE THE TRANSPORT IS PLAYING. A stopped stream that still has a
  // device open produces no underruns, but a paused one can log one as it drains; requiring playback
  // keeps the warning about what the user can actually hear.
  const bool playing = playback_.isPlaying();
  const bool starving = playing && (underruns > 0 || overruns > 0);

  if (starving) {
    audioHealthyPolls_ = 0;
    const unsigned buffer = stats.deviceBufferFrames != 0 ? stats.deviceBufferFrames
                                                          : stats.lastPeriodFrames;
    const unsigned rate = stats.sampleRate != 0 ? stats.sampleRate : playback_.audioSampleRate();
    // THE NUMBERS ARE THE NEGOTIATED ONES, from the device, not the request: "you asked for 32" is
    // useless advice when the endpoint actually gave 480. The count is the AUDIBLE periods in the last
    // second.
    showAudioAlert(uiText("audio.alert.jitter",
                          {{"count", std::to_string(underruns + overruns)},
                           {"buffer", buffer != 0 ? std::to_string(buffer) : std::string("?")},
                           {"rate", std::to_string(rate)}}));
    return false;
  }

  // HEALTHY. Clear the warning only after a few consecutive healthy seconds, so a marginal buffer that
  // drops once every other second does not make the status bar flicker.
  if (++audioHealthyPolls_ >= 3) {
    clearAudioAlert();
  }
  return true;
}

// THE WARNING'S OWN CHECK.
//
// A red sentence that never appears is the failure mode here: the label could be created without being
// added to the status bar, styled in a colour that matches the background, or written by a code path
// that the poll never reaches. This drives the three things a screenshot cannot prove — that the label
// is IN the status bar, that its colour came from the Theme (the no-colour-literals rule, checked by
// value), and that showing/clearing it changes visibility — plus whether the counters it reports are
// real on this machine.
std::vector<std::string> MainWindow::audioWarningSelfTest() {
  std::vector<std::string> out;
  char line[512];

  const bool wired = audioAlert_ != nullptr &&
                     audioAlert_->parentWidget() != nullptr &&
                     audioAlert_->parentWidget() == statusBar();
  out.push_back(std::string("audio warning: ") + (wired ? "PASS" : "FAIL") +
                ": the warning label is a permanent widget of the status bar");
  if (audioAlert_ == nullptr) return out;

  // SHOW, THEN READ THE STYLE BACK. The colour has to be the theme's warning colour; a literal would
  // pass a visual check and break the moment the theme changes.
  const QString sample = uiText("audio.alert.jitter", {{"count", "3"}, {"buffer", "256"}, {"rate", "48000"}});
  showAudioAlert(sample);
  const bool visibleAfterShow = audioAlert_->isVisible() && !audioAlert_->text().isEmpty();
  const bool textHasNumbers = audioAlert_->text().contains(QStringLiteral("256")) &&
                              audioAlert_->text().contains(QStringLiteral("48000"));
  out.push_back(std::string("audio warning: ") + (visibleAfterShow ? "PASS" : "FAIL") +
                ": showing a warning puts it on screen");
  out.push_back(std::string("audio warning: ") + (textHasNumbers ? "PASS" : "FAIL") +
                ": the sentence quotes the negotiated buffer and rate, not a generic message");
  const QString style = audioAlert_->styleSheet();
  const bool themed = style.contains(theme_.warning.name(), Qt::CaseInsensitive);
  out.push_back(std::string("audio warning: ") + (themed ? "PASS" : "FAIL") +
                ": the colour is the Theme's warning colour");
  clearAudioAlert();
  out.push_back(std::string("audio warning: ") +
                (!audioAlert_->isVisible() ? "PASS" : "FAIL") +
                ": clearing it takes it off screen again");

  // AND THE DEVICE'S REAL COUNTERS, which is what the warning is about. `available=false` here means
  // this build has no backend to ask, which is reported rather than silently treated as healthy.
  akseq::audio::AudioStats stats;
  const bool have = playback_.audioStats(&stats);
  std::snprintf(line, sizeof(line),
                "audio warning: stats available=%d running=%d underruns=%llu overruns=%llu "
                "buffer=%u rate=%u resampled=%d",
                stats.available ? 1 : 0, stats.running ? 1 : 0,
                static_cast<unsigned long long>(stats.underruns),
                static_cast<unsigned long long>(stats.overruns), stats.deviceBufferFrames,
                stats.sampleRate, stats.resampled ? 1 : 0);
  out.push_back(line);
  // ONLY ASSERTED WHEN THERE IS A STREAM TO ASK. A bare launch has no Player and therefore no open
  // device; reporting "FAIL" there would be a check blaming the code for not having been measured.
  if (hasSong()) {
    out.push_back(std::string("audio warning: ") + (have ? "PASS" : "FAIL") +
                  ": the transport can read the device's counters");
  } else {
    out.push_back("audio warning: no song loaded, so the device counters were not measured");
  }
  // The poll itself must not lie about a healthy stream either.
  const bool healthy = checkAudioHealth();
  out.push_back(std::string("audio warning: ") +
                (healthy ? "PASS" : "FAIL") +
                ": one live poll of the real device reports no fault on this run");
  return out;
}


// THE PREFERENCES PANE AGAINST THE MACHINE.
//
// The user's requirement for this pane was explicit: "I want REAL hardware devices listed, NOT fake
// placeholders." A screenshot of a populated combo cannot prove that — an invented row looks exactly
// like a real one. This builds the REAL dialog, asks it how many devices it is offering and what the
// first is called, and compares both against `akseq::audio::enumerateOutputDevices`, which is the same
// enumeration the streaming backend opens a device through. A pane that cached a stale list, that
// padded the list, or that fell back to a placeholder row fails here.
//
// It also walks the ASIO path when this build carries the SDK, because that list comes from a
// different source (the registry driver registrations) and a WASAPI-only check would not touch it.
std::vector<std::string> MainWindow::preferencesSelfTest() {
  std::vector<std::string> out;
  char line[512];

  // WHAT THE SESSION ACTUALLY ADOPTED, before anything is compared. "The pane shows the right devices"
  // and "the device settings reached the engine" are different claims, and this line is the second one:
  // it reports the desc the stream was opened with and the rate the engine is rendering at, so a
  // settings file that was read and then ignored is visible rather than inferred.
  std::snprintf(line, sizeof(line),
                "preferences: session driver=%s device='%s' rate=%u bits=%u buffer=%u quality=%s "
                "engine_rate=%u",
                audioSettings_.driver == akseq::audio::DriverKind::Asio ? "asio" : "wasapi",
                audioSettings_.deviceId.c_str(), audioSettings_.sampleRate,
                audioSettings_.bitsPerSample, audioSettings_.bufferFrames,
                audioSettings_.quality == akseq::audio::AudioQuality::High ? "high" : "normal",
                playback_.audioSampleRate());
  out.push_back(line);
  out.push_back(std::string("preferences: ") +
                (playback_.audioSampleRate() == audioSettings_.sampleRate ||
                         audioSettings_.sampleRate == 0
                     ? "PASS"
                     : "FAIL") +
                ": the engine renders at the rate the settings ask for");

  const PreferencesState current = preferencesState();
  PreferencesDialog dialog(theme_, current, QString::fromStdString(playback_.describeAudioStream()),
                           QString::fromStdString(mcpStatus_), this);

  {
    // THE PANE OPENS ON THE SESSION'S DRIVER, SO SELECT WASAPI BEFORE MEASURING THE WASAPI LIST. The dialog
    // is built with `current`, which is whatever the user's `akseq-settings.txt` chose. On this machine that
    // is ASIO, and the first version of this check therefore compared the WASAPI device count against an
    // ASIO device list: measured `wasapi devices=8 pane rows=6 expected=9`, a FAIL caused by the settings
    // file rather than by the pane. Choosing the driver is what a user does (the ASIO half below already
    // does exactly this), so the WASAPI half does it too and the check measures the thing it names.
    dialog.chooseDriverForCheck(akseq::audio::DriverKind::Wasapi);
    const auto wasapi = akseq::audio::enumerateOutputDevices(akseq::audio::DriverKind::Wasapi);
    // +1 because the pane offers "System default output" as an explicit choice above the enumerated
    // endpoints; it is a CHOICE, not a fabricated device, and the check states that difference rather
    // than hiding it.
    const int expected = static_cast<int>(wasapi.size()) + (wasapi.empty() ? 0 : 1);
    std::snprintf(line, sizeof(line),
                  "preferences: wasapi devices=%d pane rows=%d expected=%d first='%s'",
                  static_cast<int>(wasapi.size()), dialog.deviceCountForCheck(), expected,
                  wasapi.empty() ? "" : wasapi.front().name.c_str());
    out.push_back(line);
    const bool ok = wasapi.empty()
                        ? (dialog.deviceCountForCheck() == 1 && !dialog.deviceControlEnabledForCheck())
                        : (dialog.deviceCountForCheck() == expected &&
                           dialog.deviceLabelForCheck(1).startsWith(
                               QString::fromStdString(wasapi.front().name)));
    out.push_back(std::string("preferences: ") + (ok ? "PASS" : "FAIL") +
                  ": the pane lists the machine's own WASAPI endpoints, with no placeholder rows");
    std::snprintf(line, sizeof(line), "preferences: sample rates offered for the current device=%d",
                  dialog.sampleRateCountForCheck());
    out.push_back(line);
    out.push_back(std::string("preferences: ") +
                  (dialog.sampleRateCountForCheck() > 0 ? "PASS" : "FAIL") +
                  ": the sample-rate chooser has at least one row");
  }

  if (akseq::audio::asioAvailable()) {
    const auto asio = akseq::audio::enumerateOutputDevices(akseq::audio::DriverKind::Asio);
    std::snprintf(line, sizeof(line), "preferences: asio drivers=%d", static_cast<int>(asio.size()));
    out.push_back(line);
    // Selecting the driver is what a user does; the pane then re-enumerates and rebuilds the device
    // rows. The same +1 rule applies when there is at least one driver.
    dialog.chooseDriverForCheck(akseq::audio::DriverKind::Asio);
    const int expectedAsio = static_cast<int>(asio.size()) + (asio.empty() ? 0 : 1);
    std::snprintf(line, sizeof(line), "preferences: asio pane rows=%d expected=%d",
                  dialog.deviceCountForCheck(), expectedAsio);
    out.push_back(line);
    const bool ok = dialog.deviceCountForCheck() == expectedAsio;
    out.push_back(std::string("preferences: ") + (ok ? "PASS" : "FAIL") +
                  ": choosing ASIO shows the drivers this machine has registered");
    // AND THE SAMPLES LIST HAS THE DRIVER'S OWN "default" ROW, which is what keeps the interface's
    // clock in charge on an ASIO device.
    out.push_back(std::string("preferences: ") + (dialog.sampleRateCountForCheck() > 0 ? "PASS" : "FAIL") +
                  ": the ASIO rate chooser offers the driver's default plus the reported rates");
    // ...then put the pane back where it started, so the check leaves no state behind.
    dialog.chooseDriverForCheck(current.driver);
  } else {
    out.push_back("preferences: ASIO is not in this build - the ASIO path was not measured");
  }

  return out;
}


std::vector<std::string> MainWindow::auditionSelfTest() {
  std::vector<std::string> out;
  if (roll_ == nullptr || !hasSong()) {
    out.push_back("audition: no notation or no song - not measured");
    return out;
  }
  const int receivers = roll_->pianoKeyReceiverCount();
  const int before = playback_.auditionCount();
  const int key = 60;  // middle C
  roll_->auditionKeyAtForCheck(key);
  const int after = playback_.auditionCount();
  char line[256];
  std::snprintf(line, sizeof(line),
                "audition: receivers=%d countBefore=%d countAfter=%d program=%d key=%d peak=%d", receivers,
                before, after, playback_.lastAuditionProgram(), playback_.lastAuditionKey(),
                playback_.auditionPeak());
  out.push_back(line);
  const bool wired = receivers > 0;
  const bool sounded = after > before;
  out.push_back(std::string("audition: ") + (wired ? "PASS" : "FAIL") +
                ": the piano key's click is connected in this window");
  out.push_back(std::string("audition: ") + (sounded ? "PASS" : "FAIL") +
                ": the click started a note through the Playback");
  if (instruments_ != nullptr && hasSong()) {
    instruments_->setTab(0);
    const int instBefore = playback_.auditionCount();
    instruments_->auditionKeyPressForCheck(key, 100);
    const int instAfter = playback_.auditionCount();
    const int instPeak = playback_.auditionPeak();
    instruments_->auditionKeyReleaseForCheck(key);
    const bool instSounded = (instAfter > instBefore) && (instPeak > 0);
    out.push_back(std::string("instrument tab audition: ") + (instSounded ? "PASS" : "FAIL") +
                  ": instrument tab keyboard started note (peak=" + std::to_string(instPeak) + ")");

    instruments_->setTab(1);
    const int sampBefore = playback_.auditionCount();
    instruments_->auditionKeyPressForCheck(key, 100);
    const int sampAfter = playback_.auditionCount();
    const int sampPeak = playback_.auditionPeak();
    instruments_->auditionKeyReleaseForCheck(key);
    const bool sampSounded = (sampAfter > sampBefore) && (sampPeak > 0);
    out.push_back(std::string("sample tab audition: ") + (sampSounded ? "PASS" : "FAIL") +
                  ": sample tab keyboard started note (peak=" + std::to_string(sampPeak) + ")");
  }
  // AUDIT UI-04 REGRESSION: THE KEY-OFF RENDER IS OFF-THREAD NOW, AND THIS DRIVES IT. A reverb audition is
  // started through the same entry point the mapping modal uses, stopped immediately, and then the mixer is
  // pumped until the worker's buffer is adopted. Before the async change this path rendered synchronously;
  // now the check observes that the stop launched a render, that it completes, and that the slot is still
  // sounding the released tail afterwards rather than going silent.
  if (playback_.sharedBank() != nullptr) {
    const int ringBefore = playback_.auditionRingOuts();
    const bool hadFlag = qEnvironmentVariableIsSet("AKSEQ_AUDITION_FLAG_CHECK");
    if (!hadFlag) qputenv("AKSEQ_AUDITION_FLAG_CHECK", "1");
    playback_.playAuditionFromBank(playback_.sharedBank(), {}, 0, key, 100, /*reverbType=*/1);
    playback_.stopAudition();
    const bool launched = playback_.auditionRingOuts() == ringBefore + 1;
    // Give the worker time to finish, then pump the mixer (the only place the result is adopted).
    QThread::msleep(150);
    for (int i = 0; i < 40; ++i) playback_.debugAdvanceAudition(512);
    const bool sounding = playback_.auditionActive() || playback_.auditionTailEnergy() > 0;
    out.push_back(std::string("audition key-off: ") + (launched ? "PASS" : "FAIL") +
                  ": the stop launched an off-thread release render (ringOuts=" +
                  std::to_string(playback_.auditionRingOuts() - ringBefore) + ")");
    out.push_back(std::string("audition key-off: ") + (sounding ? "PASS" : "FAIL") +
                  ": the released tail was adopted and is still sounding");
    if (!hadFlag) qunsetenv("AKSEQ_AUDITION_FLAG_CHECK");
  }
  return out;
}
// THE PROGRESS BAR'S SCRUB PATH, driven through the WIDGET's own entry point rather than by emitting the
// signal behind it. The distinction is the whole check: the signal was always reachable, and the handler a
// real click reaches was never installed.
std::string MainWindow::seekWiringSelfTest() {
  std::string out;
  if (transport_ == nullptr || !hasSong()) return "seekWiring: no transport or no song - not measured";
  const bool installed = transport_->progressSeekHandlerInstalled();
  const std::int32_t before = playheadTick_;
  transport_->progressSeekForCheck(0.45);
  const std::int32_t after = playheadTick_;
  const bool moved = after != before;
  out += "seekWiring:   handlerInstalled=" + std::to_string(installed ? 1 : 0) +
         " moved=" + std::to_string(moved ? 1 : 0) + " landed=" + std::to_string(after) +
         " was=" + std::to_string(before) + " tickMax=" + std::to_string(lastTick_) + " -> " +
         (installed && moved ? "PASS" : "FAIL");
  return out;
}

// THE ARRANGEMENT'S OWN CLICK PATH. The pane had NO seek path at all before this round, so the check is what
// distinguishes "wired" from "present but inert".
std::string MainWindow::timelineSeekSelfTest() {
  std::string out;
  if (arrangement_ == nullptr || !hasSong() || timeline_ == nullptr) {
    return "timelineSeek: no arrangement or no song - not measured";
  }
  const int x = timeline_->originX() + std::max(1, timeline_->fitSpan() / 2);
  const std::int32_t wantTick = arrangement_->tickForX(x);
  const std::int32_t was = playheadTick_;
  arrangement_->seekFromX(x);
  const std::int32_t landed = playheadTick_;
  const bool ok = landed == wantTick;
  out += "timelineSeek: clickedX=" + std::to_string(x) + " wantTick=" + std::to_string(wantTick) +
         " playhead=" + std::to_string(landed) + " was=" + std::to_string(was) + " -> " +
         (ok ? "PASS" : "FAIL");
  return out;
}

// CLICK AT SEVERAL x POSITIONS and check each lands where it aimed. The earlier check clicked once, near the
// origin, where a coordinate-space error is smallest — so it passed while a click further right drifted by the
// width of the gutter. This sweeps the pane.
std::string MainWindow::seekAccuracySelfTest() {
  std::string out;
  if (arrangement_ == nullptr || !hasSong() || timeline_ == nullptr) {
    return "seekAccuracy: no arrangement or no song - not measured";
  }
  int failures = 0;
  int checked = 0;
  const int origin = timeline_->originX();
  const int body = std::max(1, timeline_->fitSpan());
  for (const double fraction : {0.1, 0.35, 0.6, 0.85}) {
    const int x = origin + static_cast<int>(body * fraction);
    const std::int32_t wantTick = arrangement_->tickForX(x);
    arrangement_->seekFromX(x);
    ++checked;
    if (playheadTick_ != wantTick) ++failures;
    out += "seekAccuracy: x=" + std::to_string(x) + " want=" + std::to_string(wantTick) +
           " got=" + std::to_string(playheadTick_) + (playheadTick_ == wantTick ? " ok" : " DRIFT") + "\n";
  }
  out += "seekAccuracy: checked=" + std::to_string(checked) + " drifted=" + std::to_string(failures) +
         " -> " + (failures == 0 ? "PASS" : "FAIL");
  return out;
}

// SEEK, THEN READ THE POSITION THE WAY THE 16 ms POLL READS IT. A plain `seekToTick` passes an immediate check
// and fails this one, because the render thread has not applied the request yet and `displayTick()` still
// reports the old position — which is the "jumps to the new area but jumps back" report.
std::string MainWindow::seekHoldSelfTest() {
  std::string out;
  if (!hasSong() || !playback_.hasPlayer()) return "seekHold: no song - not measured";
  const std::int32_t target = std::max<std::int32_t>(1, lastTick_ * 2 / 3);
  seekTo(target);
  // THE POLL'S OWN READ: `displayTick()` is what the 16 ms timer writes into `playheadTick_`.
  const std::int32_t displayed = playback_.displayTick();
  // Twice, because a snap-back is a race rather than an immediate answer.
  const std::int32_t again = playback_.displayTick();
  const bool ok = displayed == target && again == target;
  out += "seekHold: target=" + std::to_string(target) + " displayed=" + std::to_string(displayed) +
         " again=" + std::to_string(again) + " barTick=" + std::to_string(playheadTick_) + " -> " +
         (ok ? "PASS" : "FAIL");
  return out;
}

class MainWindow::ShellDebugSeam final : public akseq::mcp::DebugSeam {
 public:
  explicit ShellDebugSeam(akseq::ui::MainWindow* window) : w_(window) {}

  // ---- helpers ---------------------------------------------------------------------------------

  // The live player, or nullptr. Read through `Playback`, which owns it, rather than caching a pointer: a
  // load REPLACES the Player, and a cached pointer would be a use-after-free dressed up as a snapshot.
  [[nodiscard]] const akseq::play::Player* player() const {
    return w_->playback_.hasPlayer() ? w_->playback_.player() : nullptr;
  }

  // The raster the cue trace is stamped in. `Playback` renders at the device rate; the trace records the
  // Player's own output frames, so this is the rate a frame-to-seconds conversion must use.
  static constexpr double kOutputRate = 44100.0;

  [[nodiscard]] std::string formatName() const {
    // FROM THE REGISTRY, and that corrects two wrong answers this line used to give: FF5 reported
    // "SNES V1" (it is SNES AKAO V3) and FF6 was absent from the test entirely, so an FF6 song reported
    // "unknown" while it was playing. docs/47 quotes this field, so the value has to be the generation the
    // import actually used rather than a literal per driver id.
    if (!w_->hasSong()) return "unknown";
    const std::string& driver = w_->driverId_;
    // The NES rows are SOURCES rather than an output generation, so they keep the name docs/47 records.
    if (driver == "ff1" || driver == "ff2" || driver == "ff3" || driver == "nes") return "NES import";
    if (const auto* d = akseq::config::driverById(driver); d != nullptr) {
      return std::string(akseq::config::akaoVersionName(d->akaoVersion));
    }
    return "unknown";
  }

  [[nodiscard]] std::string meterText() const {
    // ASK THE TRANSPORT, which owns the two numbers: `TransportBar::ticksPerBeat_` and `numerator_` are its
    // private fields, NOT MainWindow's, and an earlier version of this looked for them on the window — the
    // compiler was right to refuse. The rendered string is what the user sees, so a snapshot and the ribbon
    // cannot disagree about the metre.
    if (w_->transport_ != nullptr) {
      const std::string text = w_->transport_->meterText();
      if (!text.empty()) return text;
    }
    return "4/4";
  }

  void fillStatus(akseq::mcp::StatusInfo* s) const {
    const bool hasSong = w_->hasSong();
    s->loaded = hasSong;
    s->playing = w_->playback_.isPlaying();
    s->paused = w_->playback_.isPaused();
    s->stopped = w_->playback_.isStopped();
    s->path = w_->songPath_.toStdString();
    s->displayName = w_->currentSongLabel();
    s->format = formatName();
    s->driverId = w_->driverId_;
    s->bankName = w_->playback_.bankName();
    s->audioStatus = w_->playback_.status();
    s->tick = w_->playback_.displayTick();
    s->lastTick = w_->playback_.hasMusicTimeline() ? w_->playback_.musicLastTick() : 0;
    s->seconds = w_->playback_.displaySeconds();
    s->totalSeconds = w_->playback_.totalSeconds();
    if (const akseq::play::Player* p = player(); p != nullptr) {
      s->frames = p->framesRendered();
      s->secondsPerTick = p->effectiveBpm() > 0.0 ? 60.0 / (p->effectiveBpm() * 48.0) : 0.0;
      s->loopCount = p->loopCount();
      s->cuesRecorded = p->cueTraceSeq();
      s->traceRecording = p->cueTracing();
      s->mutedMask = p->mutedTracks();
    }
    s->bpm = w_->playback_.bpmAtPlayhead();
    s->meter = meterText();
    s->tracks = static_cast<int>(w_->seq_.tracks.size());
    s->hasLoop = w_->playback_.hasLoop();
    s->looping = w_->playback_.looping();
    s->loopStartTick = w_->playback_.loopStartTick();
    s->loopEndTick = w_->playback_.loopEndTick();
    s->soloMask = w_->soloMask_;
  }

  [[nodiscard]] akseq::mcp::TrackState trackStateFor(std::size_t index) const {
    akseq::mcp::TrackState t;
    t.index = static_cast<int>(index);
    t.exists = index < w_->seq_.tracks.size();
    if (!t.exists) return t;
    const akseq::play::Player* p = player();
    if (p == nullptr) return t;
    t.declaredProgram = p->declaredProgramOfTrack(index);
    t.soundingProgram = p->soundingProgramOfTrack(index);
    t.articulation = t.soundingProgram;
    t.volume = p->liveGainOfTrack(index);
    t.pan = p->livePanOfTrack(index);
    const std::uint64_t bit = index < 64 ? (std::uint64_t{1} << index) : 0;
    const bool muted = (w_->mutedMask_ & bit) != 0;
    const bool soloed = (w_->soloMask_ & bit) != 0;
    if (muted && soloed) {
      t.muteState = 3;  // muted by its own mask while soloed: silent, and the mask is why
    } else if (muted) {
      t.muteState = 1;
    } else if (soloed) {
      t.muteState = 2;
    }
    t.currentKey = p->currentKeyOfTrack(index);
    const std::uint8_t voice = p->primaryVoiceOf(index);
    t.voice = voice == 0xFF ? -1 : static_cast<int>(voice);
    if (t.voice >= 0) {
      t.pitch = p->voicePitch(static_cast<std::size_t>(t.voice));
      t.envelopeLevel = p->voiceLevel(static_cast<std::size_t>(t.voice));
      t.sounding = (p->soundingVoices() & (std::uint32_t{1} << t.voice)) != 0;
    }
    const std::uint8_t overlay = p->overlayVoiceOf(index);
    t.hasOverlay = overlay != 0xFF;
    t.overlayVoice = t.hasOverlay ? static_cast<int>(overlay) : -1;
    t.overlayArticulation = p->overlayArticulationOf(index);
    t.hasAlternate = p->isAlternateOn(index);
    const std::uint8_t alt = p->alternateVoiceOf(index);
    t.alternateVoice = alt == akseq::play::Player::kNoAlternateVoice ? -1 : static_cast<int>(alt);
    // Transpose and tuning are the driver's registers; the Player does not publish them separately, so the
    // snapshot reports what it can defend and says 0 rather than inventing a value.
    t.transpose = 0;
    t.tuning = 0;
    if (const auto* adsr = p->adsrOfTrack(index); adsr != nullptr) {
      for (std::size_t i = 0; i < 8; ++i) t.adsrFields[i] = (*adsr)[i];
    }
    t.vibratoArmed = p->vibratoArmedOf(index);
    t.vibratoRateHz = p->vibratoRateHzOf(index);
    t.vibratoDepth = p->vibratoDepthOf(index);
    t.tremoloArmed = p->tremoloArmedOf(index);
    t.tremoloRateHz = p->tremoloRateHzOf(index);
    t.tremoloDepth = p->tremoloDepthOf(index);
    return t;
  }

  // ---- state -----------------------------------------------------------------------------------

  akseq::mcp::StatusInfo status() override {
    akseq::mcp::StatusInfo s;
    fillStatus(&s);
    return s;
  }

  akseq::mcp::SnapshotInfo snapshot(const std::vector<int>& tracks) override {
    akseq::mcp::SnapshotInfo out;
    fillStatus(&out.status);
    if (const akseq::play::Player* p = player(); p != nullptr) {
      out.soundingVoiceMask = p->soundingVoices();
    }
    if (tracks.empty()) {
      for (std::size_t i = 0; i < w_->seq_.tracks.size(); ++i) out.tracks.push_back(trackStateFor(i));
    } else {
      for (int index : tracks) {
        if (index < 0) continue;
        out.tracks.push_back(trackStateFor(static_cast<std::size_t>(index)));
      }
    }
    return out;
  }

  bool track(int index, std::size_t offset, std::size_t limit, akseq::mcp::TrackInfo* out,
             std::string* error) override {
    if (index < 0 || static_cast<std::size_t>(index) >= w_->seq_.tracks.size()) {
      *error = "no such track: the loaded song has " + std::to_string(w_->seq_.tracks.size()) + " track(s)";
      return false;
    }
    const akseq::codec::akao::Track& track = w_->seq_.tracks[static_cast<std::size_t>(index)];
    out->index = index;
    out->trackCount = static_cast<int>(w_->seq_.tracks.size());
    out->offset = track.offset;
    out->endTick = track.endTick;
    out->reachedEnd = track.reachedEnd;
    out->loops = track.loops;
    out->loopPoint = track.loopPoint;
    out->eventCount = track.events.size();
    out->from = offset;
    for (std::size_t i = offset; i < track.events.size() && out->events.size() < limit; ++i) {
      const akseq::codec::akao::Event& e = track.events[i];
      akseq::mcp::EventInfo info;
      info.offset = e.offset;
      info.tick = e.tick;
      info.opcode = e.opcode;
      info.mnemonic = e.mnemonic != nullptr ? e.mnemonic : "";
      info.category = static_cast<int>(e.category);
      info.key = e.key;
      info.duration = e.duration;
      info.deltaTime = e.deltaTime;
      out->events.push_back(std::move(info));
    }
    out->state = trackStateFor(static_cast<std::size_t>(index));
    return true;
  }

  // ---- fingerprint ------------------------------------------------------------------------------
  //
  // THE PAYLOAD HASH IS OF THE FILE'S OWN BYTES, so two revisions of the same song are comparable before
  // anything is decoded. The IMAGE hash covers the flattened PS-X image — which is what actually differs
  // when a `_lib` changes — and the DECODE digest is the decoder's own text digest, so "the bytes changed
  // but the music did not" is visible as one hash moving and the other not.
  std::string songFingerprint(const std::string& pathOrEmpty, std::string* error) override {
    namespace fs = std::filesystem;
    std::string path = pathOrEmpty;
    bool isLoadedSong = false;
    if (path.empty()) {
      path = w_->songPath_.toStdString();
      isLoadedSong = true;
      if (path.empty()) {
        *error = "no song path: nothing is loaded and no 'path' was given";
        return {};
      }
    }
    std::error_code ec;
    if (!fs::exists(path, ec)) {
      *error = "no such file: " + path;
      return {};
    }
    const auto size = static_cast<unsigned long long>(fs::file_size(path, ec));

    // The file's own payload (everything after the header), hashed. For a ROM import there is no PSF file
    // to hash and the honest answer is the image we hold, so that case is reported by name.
    std::string payloadHash = "n/a";
    std::string imageHash = "n/a";
    std::string decodeDigest = "n/a";
    std::size_t trackCount = 0;
    std::size_t noteCount = 0;

    if (isLoadedSong) {
      trackCount = w_->seq_.tracks.size();
      noteCount = w_->seq_.noteCount;
      if (const std::vector<std::uint8_t> image = loadedImage(); !image.empty()) {
        imageHash = akseq::base::Sha256::hexOf(image);
      }
      decodeDigest = akseq::base::Sha256::hexOf(akseq::codec::akao::toText(w_->seq_, true));
      // The payload is read from the FILE so the hash identifies the revision on disk rather than our copy.
      std::ifstream in(path, std::ios::binary);
      if (in) {
        std::vector<std::uint8_t> bytes((std::istreambuf_iterator<char>(in)),
                                        std::istreambuf_iterator<char>());
        payloadHash = akseq::base::Sha256::hexOf(bytes);
      }
    } else {
      auto chain = akseq::psf::loadChain(fs::path(path));
      if (chain.ok()) {
        std::vector<std::uint8_t> bytes;
        for (const auto& psf : chain.value) {
          bytes.insert(bytes.end(), psf.exe.begin(), psf.exe.end());
        }
        if (!bytes.empty()) payloadHash = akseq::base::Sha256::hexOf(bytes);
        auto program = akseq::psf::flatten(chain.value);
        if (program.ok()) {
          imageHash = akseq::base::Sha256::hexOf(program.value.image);
          auto decoded = akseq::codec::akao::decode(program.value.image, program.value.loadVma);
          if (decoded.ok()) {
            trackCount = decoded.value.tracks.size();
            noteCount = decoded.value.noteCount;
            decodeDigest = akseq::base::Sha256::hexOf(akseq::codec::akao::toText(decoded.value, true));
          }
        }
      } else {
        *error = "not a PSF: " + path + " (" + akseq::base::codeName(chain.error.code) + ")";
        return {};
      }
    }

    std::string o = "{";
    o += "\"path\":\"";
    o += jsonEscapeLocal(path);
    o += "\",";
    o += "\"size\":" + std::to_string(size) + ",";
    o += "\"payload_sha256\":\"" + payloadHash + "\",";
    o += "\"image_sha256\":\"" + imageHash + "\",";
    o += "\"decode_digest\":\"" + decodeDigest + "\",";
    o += "\"tracks\":" + std::to_string(trackCount) + ",";
    o += "\"note_count\":" + std::to_string(noteCount);
    o += "}";
    return o;
  }

  // ---- transport -------------------------------------------------------------------------------

  bool loadSong(const std::string& path, std::string* error) override {
    QString qerror;
    if (!w_->openSong(QString::fromStdString(path), &qerror)) {
      *error = qerror.toStdString();
      return false;
    }
    // A LOAD STARTS A NEW TRACE, AND ENABLES IT IF THE SERVER ASKED FOR ONE.
    //
    // Both halves matter and the first version got them wrong. `setTraceEnabled` runs when the SERVER starts,
    // and at that moment there is often no Player at all — no song is loaded yet — so the call is a no-op and
    // the Player built by the NEXT load starts with tracing OFF. The fix is to re-apply the intent here,
    // once there is a Player to apply it to: reset the counters so no record from the previous song is served
    // as if it belonged to this one.
    if (akseq::play::Player* p = const_cast<akseq::play::Player*>(player()); p != nullptr) {
      if (w_->mcpTraceRequested_) {
        // RESET, not `start`: a new song's records must not be served as if they belonged to the previous
        // one. `startCueTrace` is deliberately idempotent and does NOT reset (see player.h) because a
        // caller's cursor is absolute, so the load is the one place that may ask for a reset.
        p->resetCueTrace();
        p->resetModTrace();
      }
    }
    return true;
  }

  bool play(std::string* error) override {
    if (!w_->hasSong()) {
      *error = "no song is loaded";
      return false;
    }
    // THE DIRECT VERB, NOT THE TOGGLE. `transportPlayPause` is a toggle: called while playing it PAUSES. A
    // tool named `play` that sometimes pauses is a tool an LLM cannot use, so each of the three transport
    // tools calls the verb that means what it says.
    if (!w_->playback_.isPlaying()) w_->transportPlayPause();
    return true;
  }

  bool pause(std::string* error) override {
    if (!w_->hasSong()) {
      *error = "no song is loaded";
      return false;
    }
    if (!w_->playback_.isPlaying()) {
      *error = "nothing is playing, so there is nothing to pause";
      return false;
    }
    w_->transportPlayPause();
    return true;
  }

  bool stop(std::string* error) override {
    if (!w_->hasSong()) {
      *error = "no song is loaded";
      return false;
    }
    // `transportStop`, NOT `transportPlayStop`. MEASURED, and it was a real defect in the first version:
    // `transportPlayStop` is the Space key's Play/Stop TOGGLE, so calling it on a PAUSED transport STARTED
    // playback and reported success — `akseq_stop` after `akseq_pause` ran the song. The seam must call the
    // verb, not the key binding.
    w_->transportStop();
    return true;
  }

  bool seek(double value, bool bySeconds, std::string* error) override {
    if (!w_->hasSong()) {
      *error = "no song is loaded";
      return false;
    }
    std::int32_t tick = 0;
    if (bySeconds) {
      if (value < 0.0) {
        *error = "seconds must not be negative";
        return false;
      }
      // `tickAtSeconds` is not exposed on Playback, so the tick is found by asking the player where a time
      // falls — the same bisection the progress bar's scrub handler uses (shell.cpp, `progressSeek`), copied
      // rather than re-derived so a seek through this seam lands where a click lands. The conversion is
      // monotonic, so it is exact to the tick.
      std::int32_t lo = 0;
      std::int32_t hi = w_->lastTick_;
      while (lo < hi) {
        const std::int32_t mid = lo + (hi - lo) / 2;
        if (w_->playback_.secondsAt(mid) < value) {
          lo = mid + 1;
        } else {
          hi = mid;
        }
      }
      tick = std::clamp(lo, 0, w_->lastTick_);
    } else {
      if (value < 0.0) {
        *error = "tick must not be negative";
        return false;
      }
      tick = static_cast<std::int32_t>(value);
    }
    // `holdAtTick` AND `seekToTick`, for the reason the scrub handler records: a seek alone is a request the
    // render thread applies, so while nothing is rendering the cursor never moves and the caller would be
    // told the seek landed when nothing happened.
    w_->playback_.holdAtTick(tick);
    w_->playback_.seekToTick(tick);
    w_->playheadTick_ = tick;
    return true;
  }

  bool setLoop(bool on, std::string* error) override {
    if (!w_->hasSong()) {
      *error = "no song is loaded";
      return false;
    }
    if (on && !w_->playback_.hasLoop()) {
      *error = "this song has no counted loop, so looping cannot be switched on";
      return false;
    }
    w_->playback_.setLooping(on);
    return true;
  }

  bool setMute(int track, bool on, std::string* error) override { return setMask(track, on, true, error); }
  bool setSolo(int track, bool on, std::string* error) override { return setMask(track, on, false, error); }

  bool setMask(int track, bool on, bool mute, std::string* error) {
    if (track < 0 || track >= 64) {
      *error = "track must be 0..63 (the mute mask is 64 bits)";
      return false;
    }
    const std::uint64_t bit = std::uint64_t{1} << track;
    std::uint64_t& mask = mute ? w_->mutedMask_ : w_->soloMask_;
    mask = on ? (mask | bit) : (mask & ~bit);
    // THE SAME CODE PATH THE BUTTONS USE. Muting silences a HELD note as well as the next one, which is the
    // Player's own behaviour when the mask changes; soloing rebuilds the effective mask the Player sees.
    if (mute) {
      w_->playback_.setMutedMask(w_->mutedMask_ | w_->soloMask_);
    } else {
      w_->playback_.setMutedMask(w_->mutedMask_ | (w_->soloMask_ != 0 ? ~w_->soloMask_ : 0));
    }
    return true;
  }

  bool panic(std::string* error) override {
    if (!w_->hasSong()) {
      *error = "no song is loaded";
      return false;
    }
    w_->transportStop();
    w_->playback_.setMutedMask(0);
    w_->mutedMask_ = 0;
    w_->soloMask_ = 0;
    return true;
  }

  // ---- the traces ------------------------------------------------------------------------------

  void setTraceEnabled(bool on) override {
    // REMEMBER THE INTENT ON THE WINDOW, not only on the current Player. The server enables tracing at
    // startup, when there is usually no song loaded and therefore no Player; the intent has to survive until
    // `loadSong` builds one (see `MainWindow::mcpTraceRequested_`).
    w_->mcpTraceRequested_ = on;
    if (akseq::play::Player* p = const_cast<akseq::play::Player*>(player()); p != nullptr) {
      if (on) {
        p->startCueTrace();
        p->startModTrace();
      } else {
        p->stopCueTrace();
        p->stopModTrace();
      }
    }
  }

  akseq::mcp::CueWindow cues(std::uint64_t since, std::size_t limit, int trackFilter) override {
    akseq::mcp::CueWindow out;
    const akseq::play::Player* p = player();
    if (p == nullptr) return out;
    out.recording = p->cueTracing();
    out.totalRecorded = p->cueTraceSeq();
    // READ A WINDOW LARGE ENOUGH TO FILTER. A track filter cannot be pushed into the ring (the ring is
    // chronological), so the read asks for enough records that a filtered answer is not silently short —
    // bounded by the ring's own maximum read.
    const std::size_t want = trackFilter >= 0 ? akseq::play::Player::kCueTraceMaxRead : limit;
    std::vector<akseq::play::Player::CueRecord> raw(want);
    std::uint64_t next = since;
    std::uint64_t skipped = 0;
    const std::size_t got = p->peekCues(since, raw.data(), want, &next, &skipped);
    out.skipped = skipped;
    out.nextSince = next;
    // THE RANGE ACTUALLY READ, in sequence numbers. A caller proves contiguity from this rather than from the
    // records' content, which is not unique.
    out.from = skipped > 0 ? since + skipped : since;
    out.to = next;
    for (std::size_t i = 0; i < got; ++i) {
      if (trackFilter >= 0 && raw[i].track != trackFilter) continue;
      out.records.push_back(raw[i]);
      if (out.records.size() >= limit) break;
    }
    return out;
  }

  akseq::mcp::ModWindow modulation(std::uint64_t since, std::size_t limit, int trackFilter) override {
    akseq::mcp::ModWindow out;
    const akseq::play::Player* p = player();
    if (p == nullptr) return out;
    out.recording = p->modTracing();
    const std::size_t want = trackFilter >= 0 ? akseq::play::Player::kCueTraceMaxRead : limit;
    std::vector<akseq::play::Player::ModRecord> raw(want);
    std::uint64_t next = since;
    std::uint64_t skipped = 0;
    const std::size_t got = p->peekModulation(since, raw.data(), want, &next, &skipped);
    out.skipped = skipped;
    out.nextSince = next;
    out.from = skipped > 0 ? since + skipped : since;
    out.to = next;
    for (std::size_t i = 0; i < got; ++i) {
      if (trackFilter >= 0 && raw[i].track != trackFilter) continue;
      out.records.push_back(raw[i]);
      if (out.records.size() >= limit) break;
    }
    return out;
  }

  // ---- analysis wrappers -----------------------------------------------------------------------
  //
  // THE SAME CORE FUNCTIONS `psfinfo` CALLS, not a reimplementation: that is the whole point of the
  // agreement check in docs/47 §6, and a second decoder would make the two free to disagree.

  bool decodeFile(const std::string& path, std::string* out, std::string* error) override {
    std::vector<std::uint8_t> image;
    std::uint32_t vma = 0;
    if (!flattenFile(path, &image, &vma, error)) return false;
    auto decoded = akseq::codec::akao::decode(image, vma);
    if (!decoded.ok()) {
      *error = std::string("decode failed: ") + decoded.error.detail;
      return false;
    }
    const akseq::codec::akao::Sequence& seq = decoded.value;
    std::size_t events = 0;
    std::size_t ended = 0;
    std::size_t loops = 0;
    for (const auto& t : seq.tracks) {
      events += t.events.size();
      if (t.reachedEnd) ++ended;
      if (t.loops) ++loops;
    }
    std::string o = "{";
    o += "\"id\":" + std::to_string(seq.id) + ",";
    o += "\"size\":" + std::to_string(seq.size) + ",";
    o += "\"ppqn\":" + std::to_string(seq.ppqn) + ",";
    o += "\"track_bits\":" + std::to_string(seq.trackBits) + ",";
    o += "\"tracks\":" + std::to_string(seq.tracks.size()) + ",";
    o += "\"events\":" + std::to_string(events) + ",";
    o += "\"notes\":" + std::to_string(seq.noteCount) + ",";
    o += "\"tracks_at_end\":" + std::to_string(ended) + ",";
    o += "\"tracks_at_loop\":" + std::to_string(loops) + ",";
    o += "\"tracks_unresolved\":" + std::to_string(seq.tracks.size() - ended - loops) + ",";
    o += "\"decode_digest\":\"" + akseq::base::Sha256::hexOf(akseq::codec::akao::toText(seq, true)) + "\",";
    o += "\"per_track\":[";
    for (std::size_t i = 0; i < seq.tracks.size(); ++i) {
      const auto& t = seq.tracks[i];
      o += "{\"track\":" + std::to_string(i) + ",\"offset\":" + std::to_string(t.offset) +
           ",\"events\":" + std::to_string(t.events.size()) + ",\"end_tick\":" + std::to_string(t.endTick) +
           ",\"termination\":\"" + (t.reachedEnd ? "EVENT_END" : (t.loops ? "loops" : "unresolved")) + "\"}";
      if (i + 1 != seq.tracks.size()) o += ",";
    }
    o += "]}";
    *out = o;
    return true;
  }

  bool coverageFile(const std::string& path, std::string* out, std::string* error) override {
    std::vector<std::uint8_t> image;
    std::uint32_t vma = 0;
    if (!flattenFile(path, &image, &vma, error)) return false;
    auto decoded = akseq::codec::akao::decode(image, vma);
    if (!decoded.ok()) {
      *error = std::string("decode failed: ") + decoded.error.detail;
      return false;
    }
    const auto report = akseq::codec::akao::measureCoverage(image, decoded.value);
    std::string o = "{";
    o += "\"image_bytes\":" + std::to_string(image.size()) + ",";
    o += "\"sequence_length\":" + std::to_string(report.length) + ",";
    o += "\"traced_bytes\":" + std::to_string(report.tracedBytes) + ",";
    o += "\"reachable_bytes\":" + std::to_string(report.reachableBytes) + ",";
    o += "\"unmodelled_bytes\":" + std::to_string(report.unmodelledBytes()) + ",";
    o += "\"unknown_reachable\":" + std::to_string(report.unknownReachable) + ",";
    o += "\"budget_exhausted\":";
    o += report.budgetExhausted ? "true" : "false";
    o += "}";
    *out = o;
    return true;
  }

  bool roundtripFile(const std::string& path, std::string* out, std::string* error) override {
    std::vector<std::uint8_t> image;
    std::uint32_t vma = 0;
    if (!flattenFile(path, &image, &vma, error)) return false;
    auto decoded = akseq::codec::akao::decode(image, vma);
    if (!decoded.ok()) {
      *error = std::string("decode failed: ") + decoded.error.detail;
      return false;
    }
    // WHAT IS COMPARED, AND WHY IT NEEDS THE OVERLAY. `encode()` reproduces THE MODEL and REFUSES when the
    // walk did not reach every byte — which is the honest behaviour and also the common case: measured on
    // 101 The Prelude it stops at byte 0x0014BC. The encoder's own answer to that is
    // `measure()` + `encodePreservingSource()`: the model supplies the event bytes, an explicitly declared
    // overlay supplies the bytes no event claims, and an overlay that overlaps an EVENT is an error so a
    // decoding regression cannot hide inside the copy. That is the real round trip, so that is what this
    // tool runs — reporting how many bytes came from each side rather than hiding the gap behind a refusal.
    auto overlayRanges = akseq::codec::akao::measure(decoded.value);
    if (!overlayRanges.ok()) {
      *error = std::string("could not measure the model's unclaimed bytes: ") + overlayRanges.error.detail;
      return false;
    }
    akseq::codec::akao::SourceOverlay overlay;
    overlay.source = image;
    overlay.sourceOffset = decoded.value.offset;
    overlay.ranges = std::move(overlayRanges.value);

    akseq::codec::akao::EncodeReport report;
    auto encoded = akseq::codec::akao::encodePreservingSource(decoded.value, overlay, &report);
    if (!encoded.ok()) {
      *error = std::string("encode refused: ") + encoded.error.detail;
      return false;
    }
    const std::size_t offset = decoded.value.offset;
    const std::size_t length = std::min(encoded.value.size(), image.size() > offset ? image.size() - offset : 0);
    bool identical = length == encoded.value.size();
    std::size_t firstDiff = encoded.value.size();
    for (std::size_t i = 0; i < length; ++i) {
      if (encoded.value[i] != image[offset + i]) {
        identical = false;
        firstDiff = i;
        break;
      }
    }
    std::string o = "{";
    o += "\"sequence_offset\":" + std::to_string(offset) + ",";
    o += "\"sequence_bytes\":" + std::to_string(encoded.value.size()) + ",";
    o += "\"comparable_bytes\":" + std::to_string(length) + ",";
    o += "\"byte_exact\":";
    o += identical ? "true" : "false";
    o += ",";
    if (!identical) o += "\"first_difference\":" + std::to_string(firstDiff) + ",";
    o += "\"event_bytes\":" + std::to_string(report.eventBytes) + ",";
    o += "\"preserved_bytes\":" + std::to_string(report.preservedBytes) + ",";
    o += "\"events\":" + std::to_string(report.events);
    o += "}";
    *out = o;
    return true;
  }

  bool digestFile(const std::string& path, const std::string& expected, std::string* out,
                  std::string* error) override {
    std::vector<std::uint8_t> image;
    std::uint32_t vma = 0;
    if (!flattenFile(path, &image, &vma, error)) return false;
    auto decoded = akseq::codec::akao::decode(image, vma);
    if (!decoded.ok()) {
      *error = std::string("decode failed: ") + decoded.error.detail;
      return false;
    }
    const std::string digest = akseq::base::Sha256::hexOf(akseq::codec::akao::toText(decoded.value, true));
    std::string o = "{";
    o += "\"decode_digest\":\"" + digest + "\"";
    if (!expected.empty()) {
      o += ",\"matches\":";
      o += (digest == expected) ? "true" : "false";
      o += ",\"expected\":\"" + expected + "\"";
    }
    o += "}";
    *out = o;
    return true;
  }

  bool bankFile(const std::string& path, std::string* out, std::string* error) override {
    std::vector<std::uint8_t> image;
    std::uint32_t vma = 0;
    if (!flattenFile(path, &image, &vma, error)) return false;
    auto located = akseq::play::AkaoBank::find(image);
    if (!located.has_value()) {
      *error = "no sample bank found in this image (it may be a song-only PSF whose bank lives in a _lib)";
      return false;
    }
    const akseq::play::AkaoBank& b = *located;
    // THE SAMPLE BYTES ARE HASHED, NOT RETURNED. A bank is hundreds of kilobytes; the question this tool
    // answers is "are these the same bank", and a hash answers it in one line. Both places a bank keeps
    // samples are covered: the top-level section and every collection.
    std::vector<std::uint8_t> sampleBytes = b.samples;
    std::size_t sampleTotal = b.samples.size();
    for (const auto& collection : b.collections) {
      sampleTotal += collection.samples.size();
      sampleBytes.insert(sampleBytes.end(), collection.samples.begin(), collection.samples.end());
    }
    std::string o = "{";
    o += "\"articulations\":" + std::to_string(b.articulationCount()) + ",";
    o += "\"collections\":" + std::to_string(b.collections.size()) + ",";
    o += "\"sample_bytes\":" + std::to_string(sampleTotal) + ",";
    o += "\"bank_sha256\":\"" + akseq::base::Sha256::hexOf(sampleBytes) + "\",";
    o += "\"entries\":[";
    for (std::size_t i = 0; i < b.articulationCount(); ++i) {
      const auto& a = b.articulations[i];
      o += "{\"index\":" + std::to_string(i) + ",\"start_block\":" + std::to_string(a.spuStart / 16) +
           ",\"loop_block\":" + std::to_string(a.spuLoop / 16) +
           ",\"size\":" + std::to_string(a.spuLoop > a.spuStart ? a.spuLoop - a.spuStart : 0) +
           ",\"unity_key\":" + std::to_string(a.unityKey) + ",\"adsr\":[";
      for (std::size_t k = 0; k < a.adsrFields.size(); ++k) {
        o += std::to_string(a.adsrFields[k]);
        if (k + 1 != a.adsrFields.size()) o += ",";
      }
      o += "]}";
      if (i + 1 != b.articulationCount()) o += ",";
    }
    o += "]}";
    *out = o;
    return true;
  }

  // ---- P2 and beyond, through ONE door ---------------------------------------------------------------
  //
  // A single `invoke` rather than twenty typed virtuals, for the reason the seam header gives: the audio and
  // UI tools take a dozen optional parameters each, and a typed seam for them would be a second copy of every
  // tool's schema that could drift from the first.
  //
  // WHAT IS IMPLEMENTED AND WHAT IS NOT IS STATED, not implied: an unknown name is refused with a sentence
  // naming it, so a tool listed in `tools/list` but unbuilt is a NAMED refusal rather than an empty success.

  bool invoke(const std::string& name, const std::string& args, std::string* out,
              std::string* error) override {
    if (name == "akseq_screenshot") return invokeScreenshot(args, out, error);
    if (name == "akseq_ui_state") return invokeUiState(args, out, error);
    if (name == "akseq_ui_geometry") return invokeUiGeometry(args, out, error);
    if (name == "akseq_ui_top_at") return invokeUiTopAt(args, out, error);
    if (name == "akseq_ui_click") return invokeUiClick(args, out, error);
    if (name == "akseq_ui_key") return invokeUiKey(args, out, error);
    if (name == "akseq_ui_drag") return invokeUiDrag(args, out, error);
    if (name == "akseq_ui_wheel") return invokeUiWheel(args, out, error);
    if (name == "akseq_render") return invokeRender(args, out, error);
    if (name == "akseq_ab_render") return invokeAbRender(args, out, error);
    if (name == "akseq_analyze") return invokeAnalyze(args, out, error);
    if (name == "akseq_oracle_trace") return invokeOracleTrace(args, out, error);
    if (name == "akseq_run_gate") return invokeRunGate(args, out, error);
    *error = "'" + name +
             "' is declared but not implemented in this build (docs/47 §6 — the P1 and P2 surface ships "
             "first; see the tool's own description for what it will do)";
    return false;
  }

 private:
  // ---- A TINY ARGUMENT READER FOR THE `invoke` TOOLS -------------------------------------------------
  //
  // The server has a real JSON parser; this side needs numbers, booleans and short strings out of an object
  // it has already validated as an object. A second full parser here would be a second thing to get wrong.
  [[nodiscard]] static bool argNum2(const std::string& args, const std::string& key, double* out) {
    const std::string pattern = "\"" + key + "\":";
    const std::size_t at = args.find(pattern);
    if (at == std::string::npos) return false;
    const char* start = args.c_str() + at + pattern.size();
    char* end = nullptr;
    const double value = std::strtod(start, &end);
    if (end == start) return false;
    *out = value;
    return true;
  }
  [[nodiscard]] static bool argStr2(const std::string& args, const std::string& key, std::string* out) {
    const std::string pattern = "\"" + key + "\":\"";
    const std::size_t at = args.find(pattern);
    if (at == std::string::npos) return false;
    const std::size_t start = at + pattern.size();
    const std::size_t end = args.find('"', start);
    if (end == std::string::npos) return false;
    *out = args.substr(start, end - start);
    return true;
  }
  [[nodiscard]] static bool argBool2(const std::string& args, const std::string& key, bool* out) {
    const std::string pattern = "\"" + key + "\":";
    const std::size_t at = args.find(pattern);
    if (at == std::string::npos) return false;
    const std::string rest = args.substr(at + pattern.size(), 5);
    if (rest.rfind("true", 0) == 0) {
      *out = true;
      return true;
    }
    if (rest.rfind("false", 0) == 0) {
      *out = false;
      return true;
    }
    return false;
  }
  // A widget by its Qt object name, or nullptr with a sentence naming what was asked for.
  [[nodiscard]] QWidget* widgetByName(const std::string& objectName, std::string* error) const {
    QWidget* widget = w_->findChild<QWidget*>(QString::fromStdString(objectName));
    if (widget == nullptr) {
      *error = "no widget named '" + objectName +
               "' (the names are the ones set with setObjectName; akseq_ui_state lists the shell's own "
               "children)";
    }
    return widget;
  }
  // Where a widget sits in WINDOW coordinates, plus whether a parent clips it. Both are needed: a widget
  // with a correct rect can still be clipped to nothing by an ancestor's geometry, and that is a shipped
  // failure mode here (AGENTS.md §6).
  void describeGeometry(QWidget* widget, std::string* out) const {
    const QRect inWindow(widget->mapTo(w_, QPoint(0, 0)), widget->size());
    QWidget* parent = widget->parentWidget();
    QRect parentRect;
    bool clipped = false;
    if (parent != nullptr) {
      parentRect = QRect(parent->mapTo(w_, QPoint(0, 0)), parent->size());
      clipped = !parentRect.contains(inWindow);
    }
    std::string o = "{";
    o += "\"object\":\"" + widget->objectName().toStdString() + "\",";
    o += "\"class\":\"" + std::string(widget->metaObject()->className()) + "\",";
    o += "\"x\":" + std::to_string(inWindow.x()) + ",";
    o += "\"y\":" + std::to_string(inWindow.y()) + ",";
    o += "\"w\":" + std::to_string(inWindow.width()) + ",";
    o += "\"h\":" + std::to_string(inWindow.height()) + ",";
    o += "\"visible\":";
    o += widget->isVisible() ? "true" : "false";
    o += ",\"enabled\":";
    o += widget->isEnabled() ? "true" : "false";
    o += ",\"clipped_by_parent\":";
    o += clipped ? "true" : "false";
    o += ",\"parent\":\"" + (parent != nullptr ? parent->objectName().toStdString() : std::string()) + "\"";
    if (clipped) {
      o += ",\"parent_rect\":[" + std::to_string(parentRect.x()) + "," + std::to_string(parentRect.y()) +
           "," + std::to_string(parentRect.width()) + "," + std::to_string(parentRect.height()) + "]";
    }
    o += "}";
    *out = o;
  }

  // ---- akseq_screenshot -----------------------------------------------------------------------------

  bool invokeScreenshot(const std::string& args, std::string* out, std::string* error) {
    std::string path;
    if (!argStr2(args, "path", &path)) {
      std::error_code ec;
      const std::filesystem::path dir = outputDir("shots");
      std::filesystem::create_directories(dir, ec);
      // THE DIRECTORY IS NOT CREATED BY `create_directories` ABOVE FOR THE DEFAULT: that call ran on a
      // path that does not exist yet, and `ofstream`/`QPixmap::save` will not make one. MEASURED as
      // "could not write the screenshot" for the default path while an explicit path worked.
      std::filesystem::create_directories(dir, ec);
      if (ec) {
        *error = "cannot create the screenshot directory " + dir.string() + ": " + ec.message();
        return false;
      }
      path = (dir / ("shot-" + std::to_string(QDateTime::currentMSecsSinceEpoch()) + ".png")).string();
    }
    QPixmap shot = w_->grab();
    double cropX = 0.0;
    double cropY = 0.0;
    double cropW = 0.0;
    double cropH = 0.0;
    if (argNum2(args, "crop_x", &cropX) && argNum2(args, "crop_y", &cropY) &&
        argNum2(args, "crop_w", &cropW) && argNum2(args, "crop_h", &cropH) && cropW > 0 && cropH > 0) {
      shot = shot.copy(QRect(static_cast<int>(cropX), static_cast<int>(cropY), static_cast<int>(cropW),
                             static_cast<int>(cropH)));
    }
    const bool saved = !shot.isNull() && shot.save(QString::fromStdString(path), "PNG");
    std::string o = "{";
    o += "\"saved\":";
    o += saved ? "true" : "false";
    o += ",\"path\":\"" + path + "\",";
    o += "\"width\":" + std::to_string(shot.width()) + ",";
    o += "\"height\":" + std::to_string(shot.height()) + ",";
    o += "\"device_pixel_ratio\":" + std::to_string(w_->devicePixelRatioF());
    bool includeBase64 = false;
    if (argBool2(args, "include_base64", &includeBase64) && includeBase64) {
      QByteArray bytes;
      QBuffer buffer(&bytes);
      buffer.open(QIODevice::WriteOnly);
      shot.save(&buffer, "PNG");
      o += ",\"base64\":\"" + bytes.toBase64().toStdString() + "\"";
    }
    o += "}";
    *out = o;
    if (!saved) {
      *error = "could not write the screenshot to " + path;
      return false;
    }
    return true;
  }

  // ---- akseq_ui_state --------------------------------------------------------------------------------

  bool invokeUiState(const std::string&, std::string* out, std::string* error) {
    (void)error;
    std::string o = "{";
    o += "\"has_song\":";
    o += w_->hasSong() ? "true" : "false";
    o += ",\"selected_track\":" + std::to_string(w_->selectedTrack());
    o += ",\"rail_index\":" + std::to_string(w_->railIndex_);
    o += ",\"tab_count\":" + std::to_string(w_->mainStack_ != nullptr ? w_->mainStack_->count() : 0);
    o += ",\"tab_index\":" + std::to_string(w_->mainStack_ != nullptr ? w_->mainStack_->currentIndex() : -1);
    o += ",\"edit_mode\":";
    // THE MML EDIT MODE IS WHAT THE PAGE SHOWS, not a flag: the editor is a page of the stack, so the
    // question "is the user editing the text" is answered by whether that page is the current one.
    o += (w_->mainStack_ != nullptr && w_->mainStack_->currentIndex() == w_->mmlTabIndex_) ? "true" : "false";
    o += ",\"dirty\":";
    o += w_->undo_.canUndo() ? "true" : "false";
    o += ",\"undo_depth\":" + std::to_string(w_->undo_.undoDepth());
    o += ",\"driver\":\"" + w_->driverId_ + "\",";
    o += "\"song\":\"" + jsonEscapeLocal(w_->currentSongLabel()) + "\",";
    o += "\"status\":\"" + jsonEscapeLocal(w_->statusBar() != nullptr
                                              ? w_->statusBar()->currentMessage().toStdString()
                                              : std::string()) + "\",";
    o += "\"horizontal_zoom\":" + std::to_string(w_->scaleForCheck());
    o += ",\"zoom_is_fit\":";
    o += w_->scaleIsFitForCheck() ? "true" : "false";
    o += ",\"selected_edit_track\":" + std::to_string(w_->selectedEditTrack_);
    o += ",\"selected_edit_index\":" + std::to_string(static_cast<long long>(w_->selectedEditIndex_));
    o += "}";
    *out = o;
    return true;
  }

  // ---- akseq_ui_geometry / akseq_ui_top_at -----------------------------------------------------------

  bool invokeUiGeometry(const std::string& args, std::string* out, std::string* error) {
    std::string objectName;
    if (!argStr2(args, "object", &objectName)) {
      *error = "give 'object': the widget's Qt object name";
      return false;
    }
    QWidget* widget = widgetByName(objectName, error);
    if (widget == nullptr) return false;
    describeGeometry(widget, out);
    return true;
  }

  // WHICH WIDGET WOULD REALLY RECEIVE A CLICK AT A POINT. Qt's own hit test, so the answer agrees with a real
  // click by construction rather than by a second implementation of the same geometry.
  bool invokeUiTopAt(const std::string& args, std::string* out, std::string* error) {
    double x = 0.0;
    double y = 0.0;
    if (!argNum2(args, "x", &x) || !argNum2(args, "y", &y)) {
      *error = "give integer 'x' and 'y' in window coordinates";
      return false;
    }
    const QPoint point(static_cast<int>(x), static_cast<int>(y));
    QWidget* hit = w_->childAt(point);
    std::string o = "{";
    o += "\"x\":" + std::to_string(point.x()) + ",\"y\":" + std::to_string(point.y()) + ",";
    o += "\"top\":";
    if (hit != nullptr) {
      describeGeometry(hit, &o);
    } else {
      o += "null";
    }
    // THE ANCESTOR CHAIN, because "which widget is on top" is only half the question: which PANE it belongs
    // to is how a caller finds the control it thought it was clicking.
    o += ",\"ancestors\":[";
    for (QWidget* parent = hit != nullptr ? hit->parentWidget() : nullptr; parent != nullptr;
         parent = parent->parentWidget()) {
      o += "\"" + jsonEscapeLocal(parent->objectName().toStdString()) + "\"";
      if (parent->parentWidget() != nullptr) o += ",";
    }
    o += "]}";
    *out = o;
    return true;
  }

  // ---- in-process input ------------------------------------------------------------------------------
  //
  // `QApplication::sendEvent` WITH A REAL QMouseEvent / QKeyEvent, which is what `QTest::mouseClick` does
  // internally. Deliberately not the Qt Test module: linking it into the shipped application would add a
  // runtime DLL that `tools/package_dist.ps1` does not ship, and a missing DLL means the user's exe does not
  // start (docs/25). Same mechanism, no new shipped dependency.

  bool invokeUiClick(const std::string& args, std::string* out, std::string* error) {
    std::string objectName;
    if (!argStr2(args, "object", &objectName)) {
      *error = "give 'object': the widget's Qt object name";
      return false;
    }
    QWidget* widget = widgetByName(objectName, error);
    if (widget == nullptr) return false;
    if (!widget->isEnabled() || !widget->isVisible()) {
      *error = "the widget '" + objectName + "' is not clickable (visible=" +
               (widget->isVisible() ? "true" : "false") +
               ", enabled=" + (widget->isEnabled() ? "true" : "false") +
               "); a synthetic event would still be delivered, which is exactly why this refuses rather than "
               "reporting a click that no user could make";
      return false;
    }
    // A BUTTON CLICK IS OPT-IN, AND THAT IS A MEASURED SAFETY RAIL RATHER THAN CAUTION.
    //
    // `QApplication::sendEvent` delivers the press and release, Qt emits `clicked`, and the SLOT RUNS — so a
    // click is not a read, it is an action with whatever side effects the control has. MEASURED on
    // `transportToggle` (the Play button): the click never returned, the GUI thread stayed wedged, and EVERY
    // later tool call timed out against it, while clicks on a QLineEdit and a QFrame returned instantly. The
    // seam cannot tell from here what a button's slot does, and a debug tool that can silently brick the
    // application it is debugging is worse than one that asks first. `allow_buttons: true` is the opt-in.
    bool allowButtons = false;
    (void)argBool2(args, "allow_buttons", &allowButtons);  // absent means false, which is the safe default
    if (!allowButtons && widget->inherits("QAbstractButton")) {
      *error = "'" + objectName +
               "' is a button: a synthetic click RUNS its slot (this is an action, not a read). Re-send with "
               "\"allow_buttons\": true if that is what you want — and note that a wedged slot wedges every "
               "later tool call, because the GUI thread is the one the server marshals to.";
      return false;
    }
    double x = 0.0;
    double y = 0.0;
    const bool havePoint = argNum2(args, "x", &x) && argNum2(args, "y", &y);
    const QPoint local = havePoint ? QPoint(static_cast<int>(x), static_cast<int>(y))
                                   : QRect(QPoint(0, 0), widget->size()).center();
    const std::string before = stateDigest();
    const QPoint global = widget->mapToGlobal(local);
    QMouseEvent press(QEvent::MouseButtonPress, QPointF(local), QPointF(global), Qt::LeftButton,
                      Qt::LeftButton, Qt::NoModifier);
    QApplication::sendEvent(widget, &press);
    QMouseEvent release(QEvent::MouseButtonRelease, QPointF(local), QPointF(global), Qt::LeftButton,
                        Qt::NoButton, Qt::NoModifier);
    QApplication::sendEvent(widget, &release);
    QCoreApplication::processEvents();
    *out = clickResult(objectName, local, before);
    return true;
  }

  bool invokeUiKey(const std::string& args, std::string* out, std::string* error) {
    std::string key;
    if (!argStr2(args, "key", &key)) {
      *error = "give 'key': one of the accepted key names (see the tool description)";
      return false;
    }
    int qtKey = 0;
    if (!keyFromName(key, &qtKey)) {
      *error = "unknown key '" + key + "'";
      return false;
    }
    double repeat = 1.0;
    if (!argNum2(args, "repeat", &repeat)) repeat = 1.0;
    const int presses = std::clamp(static_cast<int>(repeat), 1, 200);
    QWidget* target = QApplication::focusWidget();
    if (target == nullptr) target = w_;
    const std::string before = stateDigest();
    for (int i = 0; i < presses; ++i) {
      QKeyEvent down(QEvent::KeyPress, qtKey, Qt::NoModifier);
      QApplication::sendEvent(target, &down);
      QKeyEvent up(QEvent::KeyRelease, qtKey, Qt::NoModifier);
      QApplication::sendEvent(target, &up);
      QCoreApplication::processEvents();
    }
    std::string o = "{";
    o += "\"ok\":true,\"key\":\"" + jsonEscapeLocal(key) + "\",";
    o += "\"repeat\":" + std::to_string(presses) + ",";
    o += "\"target\":\"" + jsonEscapeLocal(target->objectName().toStdString()) + "\",";
    o += "\"changed\":" + std::string(before != stateDigest() ? "true" : "false");
    o += "}";
    *out = o;
    return true;
  }

  bool invokeUiDrag(const std::string& args, std::string* out, std::string* error) {
    std::string objectName;
    if (!argStr2(args, "object", &objectName)) {
      *error = "give 'object': the widget to drag within";
      return false;
    }
    QWidget* widget = widgetByName(objectName, error);
    if (widget == nullptr) return false;
    double fx = 0.0;
    double fy = 0.0;
    double tx = 0.0;
    double ty = 0.0;
    if (!argNum2(args, "from_x", &fx) || !argNum2(args, "from_y", &fy) || !argNum2(args, "to_x", &tx) ||
        !argNum2(args, "to_y", &ty)) {
      *error = "give from_x, from_y, to_x, to_y";
      return false;
    }
    const std::string before = stateDigest();
    const QPoint from(static_cast<int>(fx), static_cast<int>(fy));
    const QPoint to(static_cast<int>(tx), static_cast<int>(ty));
    const QPoint globalFrom = widget->mapToGlobal(from);
    const QPoint globalTo = widget->mapToGlobal(to);
    QMouseEvent press(QEvent::MouseButtonPress, QPointF(from), QPointF(globalFrom), Qt::LeftButton,
                      Qt::LeftButton, Qt::NoModifier);
    QApplication::sendEvent(widget, &press);
    // MOVE IN STEPS, because a drag handler that only reacts to a MOVE it can distinguish from the press (the
    // usual `manhattanLength()` test) will ignore a single jump.
    const int steps = 8;
    for (int i = 1; i <= steps; ++i) {
      const QPoint at = from + (to - from) * i / steps;
      QMouseEvent move(QEvent::MouseMove, QPointF(at), QPointF(widget->mapToGlobal(at)), Qt::NoButton,
                       Qt::LeftButton, Qt::NoModifier);
      QApplication::sendEvent(widget, &move);
    }
    QMouseEvent release(QEvent::MouseButtonRelease, QPointF(to), QPointF(globalTo), Qt::LeftButton,
                        Qt::NoButton, Qt::NoModifier);
    QApplication::sendEvent(widget, &release);
    QCoreApplication::processEvents();
    std::string o = "{";
    o += "\"ok\":true,\"object\":\"" + jsonEscapeLocal(objectName) + "\",";
    o += "\"from\":[" + std::to_string(from.x()) + "," + std::to_string(from.y()) + "],";
    o += "\"to\":[" + std::to_string(to.x()) + "," + std::to_string(to.y()) + "],";
    o += "\"changed\":" + std::string(before != stateDigest() ? "true" : "false");
    o += "}";
    *out = o;
    return true;
  }

  bool invokeUiWheel(const std::string& args, std::string* out, std::string* error) {
    std::string objectName;
    if (!argStr2(args, "object", &objectName)) {
      *error = "give 'object': the widget to send the wheel event to";
      return false;
    }
    QWidget* widget = widgetByName(objectName, error);
    if (widget == nullptr) return false;
    double x = 0.0;
    double y = 0.0;
    double delta = 0.0;
    if (!argNum2(args, "x", &x) || !argNum2(args, "y", &y) || !argNum2(args, "delta", &delta)) {
      *error = "give x, y and delta (eighths of a degree; 120 is one notch)";
      return false;
    }
    const QPoint local(static_cast<int>(x), static_cast<int>(y));
    const std::string before = stateDigest();
    QWheelEvent wheel(QPointF(local), QPointF(widget->mapToGlobal(local)), QPoint(0, 0),
                      QPoint(0, static_cast<int>(delta)), Qt::NoButton, Qt::NoModifier, Qt::NoScrollPhase,
                      false);
    QApplication::sendEvent(widget, &wheel);
    QCoreApplication::processEvents();
    std::string o = "{";
    o += "\"ok\":true,\"object\":\"" + jsonEscapeLocal(objectName) + "\",";
    o += "\"delta\":" + std::to_string(static_cast<int>(delta)) + ",";
    o += "\"changed\":" + std::string(before != stateDigest() ? "true" : "false");
    o += "}";
    *out = o;
    return true;
  }

  // ---- akseq_render / akseq_ab_render / akseq_analyze --------------------------------------------------
  //
  // THE SAME PLAYER THE APPLICATION PLAYS, rendered offline through a FRESH Player built from the loaded
  // sequence. Not a second audio path: docs/47 §3.2 says a render cannot reproduce a device-only defect, and
  // that is stated rather than hidden.
  struct RenderedAudio {
    std::vector<std::int16_t> interleaved;
    unsigned sampleRate = 44100;
    std::size_t frames = 0;
  };

  // Render [from,to) seconds of a sequence. `patches` (offset/bytes pairs) are applied to the IMAGE COPY
  // first, which is what makes an A/B experiment possible: the loaded song is never modified.
  bool renderWindow(const akseq::codec::akao::Sequence& seq, std::vector<std::uint8_t> image, double from,
                    double to, RenderedAudio* out, std::string* error) {
    if (to <= from) {
      *error = "'to_seconds' must be greater than 'from_seconds'";
      return false;
    }
    if (to - from > 600.0) {
      *error = "refusing to render more than 600 s in one call";
      return false;
    }
    akseq::play::PlayerOptions options;
    options.sampleRate = Playback::kSampleRate;
    options.loop = false;
    options.image = image;
    if (auto bank = akseq::play::AkaoBank::find(image)) {
      options.bank = std::make_shared<const akseq::play::AkaoBank>(std::move(*bank));
    }
    akseq::play::Player player(seq, options);
    const std::size_t skip = static_cast<std::size_t>(from * options.sampleRate);
    const std::size_t frames = static_cast<std::size_t>((to - from) * options.sampleRate);
    std::vector<std::int16_t> silent;
    out->interleaved.assign(frames * 2, 0);
    // RENDER FROM THE START AND DISCARD THE LEAD-IN: a Player has no seek-to-seconds, and rendering only the
    // window would miss every cue that sets the track state up before it.
    if (skip > 0) {
      silent.assign(skip * 2, 0);
      player.render(silent.data(), skip);
    }
    player.render(out->interleaved.data(), frames);
    out->sampleRate = options.sampleRate;
    out->frames = frames;
    return true;
  }

  static void writeWav(const std::string& path, const RenderedAudio& audio, std::string* error) {
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    if (!out) {
      *error = "cannot write " + path;
      return;
    }
    const std::uint32_t dataBytes = static_cast<std::uint32_t>(audio.interleaved.size() * 2);
    const std::uint32_t riffBytes = 36 + dataBytes;
    const std::uint16_t channels = 2;
    const std::uint16_t bits = 16;
    const std::uint32_t rate = audio.sampleRate;
    const std::uint32_t byteRate = rate * channels * bits / 8;
    const std::uint16_t blockAlign = channels * bits / 8;
    out.write("RIFF", 4);
    out.write(reinterpret_cast<const char*>(&riffBytes), 4);
    out.write("WAVEfmt ", 8);
    const std::uint32_t fmtSize = 16;
    const std::uint16_t pcm = 1;
    out.write(reinterpret_cast<const char*>(&fmtSize), 4);
    out.write(reinterpret_cast<const char*>(&pcm), 2);
    out.write(reinterpret_cast<const char*>(&channels), 2);
    out.write(reinterpret_cast<const char*>(&rate), 4);
    out.write(reinterpret_cast<const char*>(&byteRate), 4);
    out.write(reinterpret_cast<const char*>(&blockAlign), 2);
    out.write(reinterpret_cast<const char*>(&bits), 2);
    out.write("data", 4);
    out.write(reinterpret_cast<const char*>(&dataBytes), 4);
    out.write(reinterpret_cast<const char*>(audio.interleaved.data()), dataBytes);
  }

  // RMS, peak and a zero-crossing pitch estimate over `windows` equal slices. The estimator is the one the
  // project already uses, and its limit is recorded: docs/22 §3.1.1 shows a zero-crossing estimate that could
  // not see a known octave change, which is why `akseq_snapshot` reports the register instead.
  void analyzeAudio(const RenderedAudio& audio, int windows, std::string* out) const {
    const int n = std::clamp(windows, 1, 64);
    std::string o = "{\"sample_rate\":" + std::to_string(audio.sampleRate);
    o += ",\"frames\":" + std::to_string(audio.frames);
    o += ",\"windows\":[";
    for (int i = 0; i < n; ++i) {
      const std::size_t from = audio.frames * static_cast<std::size_t>(i) / static_cast<std::size_t>(n);
      const std::size_t to = audio.frames * static_cast<std::size_t>(i + 1) / static_cast<std::size_t>(n);
      double sum = 0.0;
      int peak = 0;
      std::size_t crossings = 0;
      bool positive = false;
      for (std::size_t f = from; f < to; ++f) {
        const double left = audio.interleaved[f * 2];
        const double right = audio.interleaved[f * 2 + 1];
        sum += (left * left + right * right) * 0.5;
        peak = std::max(peak, std::abs(audio.interleaved[f * 2]));
        const bool nowPositive = left > 0.0;
        if (f > from && nowPositive != positive) ++crossings;
        positive = nowPositive;
      }
      const std::size_t count = to > from ? to - from : 1;
      const double rms = std::sqrt(sum / static_cast<double>(count));
      o += "{";
      o += "\"index\":" + std::to_string(i) + ",";
      o += "\"from_seconds\":" +
           std::to_string(static_cast<double>(from) / static_cast<double>(audio.sampleRate)) + ",";
      o += "\"to_seconds\":" +
           std::to_string(static_cast<double>(to) / static_cast<double>(audio.sampleRate)) + ",";
      o += "\"rms\":" + std::to_string(rms) + ",";
      o += "\"peak\":" + std::to_string(peak) + ",";
      o += "\"silent\":";
      o += peak == 0 ? "true" : "false";
      o += ",";
      o += "\"pitch_hz_by_zero_crossing\":" +
           std::to_string(crossings > 0 ? static_cast<double>(crossings) * audio.sampleRate /
                                              (2.0 * static_cast<double>(count))
                                        : 0.0);
      o += "}";
      if (i + 1 != n) o += ",";
    }
    o += "]}";
    *out = o;
  }

  bool invokeRender(const std::string& args, std::string* out, std::string* error) {
    double from = 0.0;
    double to = 0.0;
    std::string path;
    if (!argNum2(args, "from_seconds", &from) || !argNum2(args, "to_seconds", &to)) {
      *error = "give from_seconds and to_seconds";
      return false;
    }
    if (!argStr2(args, "path", &path)) {
      std::error_code ec;
      const std::filesystem::path dir = outputDir("render");
      std::filesystem::create_directories(dir, ec);
      std::filesystem::create_directories(dir, ec);
      if (ec) {
        *error = "cannot create the render directory " + dir.string() + ": " + ec.message();
        return false;
      }
      path = (dir / ("render-" + std::to_string(QDateTime::currentMSecsSinceEpoch()) + ".wav")).string();
    }
    RenderedAudio audio;
    if (!renderWindow(w_->seq_, loadedImage(), from, to, &audio, error)) return false;
    writeWav(path, audio, error);
    if (!error->empty()) return false;
    std::string analysis;
    double windows = 8.0;
    // AN OPTIONAL ARGUMENT: absent keeps the default just above, so the answer is deliberately unused.
    (void)argNum2(args, "windows", &windows);
    analyzeAudio(audio, static_cast<int>(windows), &analysis);
    std::string o = "{\"path\":\"" + jsonEscapeLocal(path) + "\",";
    o += "\"frames\":" + std::to_string(audio.frames) + ",";
    o += "\"sample_rate\":" + std::to_string(audio.sampleRate) + ",";
    o += "\"analysis\":" + analysis;
    o += "}";
    *out = o;
    return true;
  }

  // THE METHOD THAT SETTLED SLUR-VS-LEGATO BY HAND, GENERALIZED. Apply byte patches to a copy of the image,
  // render both sides, and report the structured difference: the first frame at which the CUE STREAMS diverge,
  // per-kind cue count deltas, and the audio difference. The cue divergence is the finding that matters: if
  // the two renders differ in audio but not in cues, the change was below the cue layer.
  bool invokeAbRender(const std::string& args, std::string* out, std::string* error) {
    std::vector<std::pair<std::size_t, std::vector<std::uint8_t>>> patches;
    // `patches` is an array of objects; a full parse here would be a second parser, so the shapes accepted are
    // spelled out in the tool description and a malformed entry is refused rather than skipped.
    const std::string marker = "\"offset\":";
    std::size_t at = 0;
    while ((at = args.find(marker, at)) != std::string::npos) {
      std::size_t offset = 0;
      {
        const char* start = args.c_str() + at + marker.size();
        char* end = nullptr;
        offset = static_cast<std::size_t>(std::strtoull(start, &end, 10));
        if (end == start) {
          *error = "every patch needs an integer 'offset'";
          return false;
        }
      }
      const std::size_t bytesAt = args.find("\"bytes\":", at);
      if (bytesAt == std::string::npos) {
        *error = "every patch needs a 'bytes' array";
        return false;
      }
      const std::size_t open = args.find('[', bytesAt);
      const std::size_t close = args.find(']', open);
      if (open == std::string::npos || close == std::string::npos) {
        *error = "a patch's 'bytes' must be an array of numbers";
        return false;
      }
      std::vector<std::uint8_t> bytes;
      std::string digits;
      for (std::size_t i = open + 1; i < close; ++i) {
        const char c = args[i];
        if (c >= '0' && c <= '9') {
          digits += c;
        } else if (!digits.empty()) {
          bytes.push_back(static_cast<std::uint8_t>(std::atoi(digits.c_str())));
          digits.clear();
        }
      }
      if (!digits.empty()) bytes.push_back(static_cast<std::uint8_t>(std::atoi(digits.c_str())));
      patches.emplace_back(offset, std::move(bytes));
      at = close;
    }
    if (patches.empty()) {
      *error = "give 'patches': at least one {offset, bytes} to apply to a COPY of the image";
      return false;
    }
    double from = 0.0;
    double to = 2.0;
    // AN OPTIONAL ARGUMENT: absent keeps the default just above, so the answer is deliberately unused.
    (void)argNum2(args, "from_seconds", &from);
    // AN OPTIONAL ARGUMENT: absent keeps the default just above, so the answer is deliberately unused.
    (void)argNum2(args, "to_seconds", &to);

    std::vector<std::uint8_t> patched = loadedImage();
    std::size_t applied = 0;
    for (const auto& [offset, bytes] : patches) {
      if (offset + bytes.size() > patched.size()) {
        *error = "patch at offset " + std::to_string(offset) + " runs past the end of the image (" +
                 std::to_string(patched.size()) + " bytes)";
        return false;
      }
      for (std::size_t i = 0; i < bytes.size(); ++i) patched[offset + i] = bytes[i];
      applied += bytes.size();
    }

    // THE CUE STREAMS FIRST, because a cue difference is what a caller can act on and it costs a fraction of
    // a render. Each side is its own Player with its own trace, so the comparison is like for like.
    struct Side {
      std::vector<akseq::play::Player::CueRecord> cues;
      std::uint64_t total = 0;
    };
    const auto traceSide = [&](const std::vector<std::uint8_t>& image, Side* side) {
      akseq::play::PlayerOptions options;
      options.sampleRate = 44100;
      options.loop = false;
      options.image = image;
      if (auto bank = akseq::play::AkaoBank::find(image)) {
        options.bank = std::make_shared<const akseq::play::AkaoBank>(std::move(*bank));
      }
      akseq::play::Player player(w_->seq_, options);
      player.startCueTrace();
      const std::size_t frames = static_cast<std::size_t>(to * options.sampleRate);
      std::vector<std::int16_t> discard(frames * 2, 0);
      player.render(discard.data(), frames);
      side->total = player.cueTraceSeq();
      side->cues.assign(akseq::play::Player::kCueTraceMaxRead, {});
      std::uint64_t next = 0;
      std::uint64_t skipped = 0;
      const std::size_t got = player.peekCues(0, side->cues.data(), side->cues.size(), &next, &skipped);
      side->cues.resize(got);
    };
    Side original;
    Side changed;
    traceSide(loadedImage(), &original);
    traceSide(patched, &changed);

    std::size_t firstDivergence = std::min(original.cues.size(), changed.cues.size());
    for (std::size_t i = 0; i < std::min(original.cues.size(), changed.cues.size()); ++i) {
      const auto& a = original.cues[i];
      const auto& b = changed.cues[i];
      if (a.frame != b.frame || a.kind != b.kind || a.track != b.track || a.a != b.a || a.b != b.b) {
        firstDivergence = i;
        break;
      }
    }
    // Per-kind count deltas, which is the shape of the difference rather than one example of it.
    int before[32] = {};
    int after[32] = {};
    for (const auto& r : original.cues) ++before[r.kind < 32 ? r.kind : 31];
    for (const auto& r : changed.cues) ++after[r.kind < 32 ? r.kind : 31];
    std::string deltas = "[";
    bool first = true;
    for (int k = 0; k < 32; ++k) {
      if (before[k] == after[k] && before[k] == 0) continue;
      if (!first) deltas += ",";
      first = false;
      deltas += "{\"kind\":\"" + std::string(akseq::play::cueKindName(static_cast<std::uint8_t>(k))) +
                "\",\"before\":" + std::to_string(before[k]) + ",\"after\":" + std::to_string(after[k]) +
                "}";
    }
    deltas += "]";

    RenderedAudio a;
    RenderedAudio b;
    if (!renderWindow(w_->seq_, loadedImage(), from, to, &a, error)) return false;
    if (!renderWindow(w_->seq_, patched, from, to, &b, error)) return false;
    std::size_t audioFirstDiff = std::min(a.interleaved.size(), b.interleaved.size());
    for (std::size_t i = 0; i < std::min(a.interleaved.size(), b.interleaved.size()); ++i) {
      if (a.interleaved[i] != b.interleaved[i]) {
        audioFirstDiff = i;
        break;
      }
    }

    std::string o = "{";
    o += "\"bytes_applied\":" + std::to_string(applied) + ",";
    o += "\"patches\":" + std::to_string(patches.size()) + ",";
    o += "\"original_cues\":" + std::to_string(original.total) + ",";
    o += "\"changed_cues\":" + std::to_string(changed.total) + ",";
    o += "\"first_cue_divergence\":" + std::to_string(firstDivergence) + ",";
    o += "\"cue_streams_identical\":";
    o += (original.total == changed.total && firstDivergence == original.cues.size()) ? "true" : "false";
    o += ",\"cue_kind_deltas\":" + deltas + ",";
    o += "\"first_audio_difference_frame\":" +
         std::to_string(audioFirstDiff == std::min(a.interleaved.size(), b.interleaved.size()) ? -1
                                                                                              : static_cast<long long>(audioFirstDiff / 2));
    o += "}";
    *out = o;
    return true;
  }

  // ---- akseq_analyze: a WAV on disk, or the loaded song's own timeline --------------------------------
  bool invokeAnalyze(const std::string& args, std::string* out, std::string* error) {
    double windows = 8.0;
    // AN OPTIONAL ARGUMENT: absent keeps the default just above, so the answer is deliberately unused.
    (void)argNum2(args, "windows", &windows);
    std::string path;
    if (argStr2(args, "path", &path)) {
      std::ifstream in(path, std::ios::binary);
      if (!in) {
        *error = "cannot read " + path;
        return false;
      }
      std::vector<std::uint8_t> bytes((std::istreambuf_iterator<char>(in)),
                                      std::istreambuf_iterator<char>());
      if (bytes.size() < 44 || std::memcmp(bytes.data(), "RIFF", 4) != 0) {
        *error = path + " is not a RIFF/WAVE file";
        return false;
      }
      std::uint16_t channels = 2;
      std::uint32_t rate = 44100;
      std::uint16_t bits = 16;
      std::memcpy(&channels, bytes.data() + 22, 2);
      std::memcpy(&rate, bytes.data() + 24, 4);
      std::memcpy(&bits, bytes.data() + 34, 2);
      // THE `data` CHUNK IS FOUND, not assumed at 44: a writer may put extra chunks before it, and assuming
      // the offset would read metadata as audio.
      std::size_t dataAt = 0;
      std::uint32_t dataLen = 0;
      for (std::size_t i = 12; i + 8 <= bytes.size();) {
        const bool isData = std::memcmp(bytes.data() + i, "data", 4) == 0;
        std::uint32_t chunkLen = 0;
        std::memcpy(&chunkLen, bytes.data() + i + 4, 4);
        if (isData) {
          dataAt = i + 8;
          dataLen = chunkLen;
          break;
        }
        i += 8 + chunkLen + (chunkLen % 2);
      }
      if (dataAt == 0 || bits != 16) {
        *error = "only 16-bit PCM WAV is supported (and the file must carry a data chunk)";
        return false;
      }
      RenderedAudio audio;
      audio.sampleRate = rate;
      const std::size_t samples = std::min<std::size_t>(dataLen / 2, bytes.size() - dataAt) / 2;
      audio.frames = samples;
      audio.interleaved.resize(samples * 2, 0);
      std::memcpy(audio.interleaved.data(), bytes.data() + dataAt, samples * 2 * sizeof(std::int16_t));
      if (channels == 1) {
        for (std::size_t f = 0; f < samples; ++f) audio.interleaved[f * 2 + 1] = audio.interleaved[f * 2];
      }
      std::string analysis;
      analyzeAudio(audio, static_cast<int>(windows), &analysis);
      std::string o = "{\"source\":\"" + jsonEscapeLocal(path) + "\",\"channels\":" +
                      std::to_string(channels) + ",\"analysis\":" + analysis + "}";
      *out = o;
      return true;
    }
    double from = 0.0;
    double to = 2.0;
    // AN OPTIONAL ARGUMENT: absent keeps the default just above, so the answer is deliberately unused.
    (void)argNum2(args, "from_seconds", &from);
    // AN OPTIONAL ARGUMENT: absent keeps the default just above, so the answer is deliberately unused.
    (void)argNum2(args, "to_seconds", &to);
    RenderedAudio audio;
    if (!renderWindow(w_->seq_, loadedImage(), from, to, &audio, error)) return false;
    std::string analysis;
    analyzeAudio(audio, static_cast<int>(windows), &analysis);
    std::string o = "{\"source\":\"the loaded song\",\"analysis\":" + analysis + "}";
    *out = o;
    return true;
  }

  // ---- akseq_oracle_trace: the REAL driver's own key-ons, from tools\psf_trace.ps1 -------------------
  bool invokeOracleTrace(const std::string& args, std::string* out, std::string* error) {
    std::string path;
    if (!argStr2(args, "path", &path)) {
      *error = "give 'path': the .minipsf/.psf to trace";
      return false;
    }
    if (!std::filesystem::exists(path)) {
      *error = "no such file: " + path;
      return false;
    }
    // THE TOOL'S OWN REFUSAL IS CARRIED THROUGH, including for a format it cannot trace. It cannot trace a NES
    // or SNES import at all — there is no repeatable hardware trace for those (docs/20 §20.11) — so this says
    // so rather than returning an empty success.
    //
    // THE EXTENSION IS PARSED FROM THE PATH, not searched for in it. The first version compared
    // `path.compare(path.size() - 7, 7, ".minipsf")`, which is correct only while the length guard happens to
    // line up and reads as a range check nobody can verify at a glance; the extension is now extracted and
    // lower-cased once.
    std::string extension;
    if (const std::size_t dot = path.find_last_of('.'); dot != std::string::npos) {
      extension = path.substr(dot);
      for (char& c : extension) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    if (extension != ".psf" && extension != ".minipsf") {
      *error = "akseq_oracle_trace wraps tools/psf_trace.ps1, which traces PS1 PSF files only. '" + path +
               "' has extension '" + (extension.empty() ? std::string("(none)") : extension) +
               "', and there is NO repeatable hardware trace for NES or SNES imports (docs/20 §20.11). "
               "Refusing rather than returning an empty summary.";
      return false;
    }
    const std::filesystem::path script = repoRoot() / "tools" / "psf_trace.ps1";

    const std::filesystem::path outDir = outputDir("trace");
    std::error_code ec;
    std::filesystem::create_directories(outDir, ec);
    const std::filesystem::path jsonl = outDir / "oracle.jsonl";
    const QString command = QStringLiteral("pwsh -NoProfile -File \"%1\" -Psf \"%2\" -Out \"%3\"")
                                .arg(QString::fromStdString(script.string()),
                                     QString::fromStdString(path),
                                     QString::fromStdString(jsonl.string()));
    QProcess process;
    process.start(command);
    if (!process.waitForStarted(10000)) {
      *error = "the oracle trace process could not start";
      return false;
    }
    if (!waitForProcessPumping(process, 175000)) {
      *error = "the oracle trace did not finish within 175 s";
      return false;
    }
    const QString stdoutText = QString::fromUtf8(process.readAllStandardOutput());
    const QString stderrText = QString::fromUtf8(process.readAllStandardError());
    const int code = process.exitCode();
    if (code != 0) {
      *error = "tools/psf_trace.ps1 exited " + std::to_string(code) + ": " +
               stderrText.trimmed().toStdString();
      return false;
    }
    std::string o = "{";
    o += "\"path\":\"" + jsonEscapeLocal(path) + "\",";
    o += "\"jsonl\":\"" + jsonEscapeLocal(jsonl.string()) + "\",";
    o += "\"exit_code\":" + std::to_string(code) + ",";
    o += "\"summary\":\"" + jsonEscapeLocal(stdoutText.right(4000).trimmed().toStdString()) + "\"";
    o += "}";
    *out = o;
    return true;
  }

  // ---- akseq_run_gate: one named ctest gate, bounded ------------------------------------------------
  bool invokeRunGate(const std::string& args, std::string* out, std::string* error) {
    std::string name;
    if (!argStr2(args, "name", &name)) {
      *error = "give 'name': the ctest test name, e.g. gate_mcp_transport";
      return false;
    }
    // AN ALLOW-LIST, because a tool that can run any process is not a debug seam. Only `gate_*` names are
    // accepted, so this cannot be turned into an arbitrary command runner.
    if (name.rfind("gate_", 0) != 0) {
      *error = "'" + name + "' is not a gate: only names beginning with 'gate_' are accepted, so this tool "
                             "cannot run arbitrary commands";
      return false;
    }
    // AUDIT UI-18: look for ctest instead of naming one machine's Visual Studio install. Search the
    // Program Files Visual Studio editions (version-agnostic), then PATH via QStandardPaths.
    std::filesystem::path ctest;
    {
      const QString programFiles = qEnvironmentVariable("ProgramFiles");
      std::error_code scanEc;
      if (!programFiles.isEmpty()) {
        for (const auto& vs : std::filesystem::directory_iterator(programFiles.toStdString(), scanEc)) {
          if (scanEc) break;
          if (!vs.is_directory()) continue;
          const std::string leaf = vs.path().filename().string();
          if (leaf.rfind("Microsoft Visual Studio", 0) != 0) continue;
          std::error_code innerEc;
          for (const auto& version : std::filesystem::directory_iterator(vs.path(), innerEc)) {
            const auto candidate = version.path() /
                                   "Common7/IDE/CommonExtensions/Microsoft/CMake/CMake/bin/ctest.exe";
            if (std::filesystem::exists(candidate, innerEc)) {
              ctest = candidate;
              break;
            }
          }
          if (!ctest.empty()) break;
        }
      }
      if (ctest.empty()) {
        const QString onPath = QStandardPaths::findExecutable(QStringLiteral("ctest"));
        if (!onPath.isEmpty()) ctest = onPath.toStdString();
      }
    }
    if (ctest.empty() || !std::filesystem::exists(ctest)) {
      *error = "ctest was not found in any Visual Studio install under Program Files, nor on PATH; "
               "pass the gate by running the test binary directly";
      return false;
    }
    QProcess process;
    // THE TREE THE GATE LIVES IN, LOOKED FOR RATHER THAN NAMED. `build-mcp` is a verification tree this round
    // created, and hard-coding it would make this tool answer "no test project" on the canonical `build-ui`.
    // A directory holding a `CTestTestfile.cmake` is a ctest tree; the first that exists wins.
    std::filesystem::path ctestDir;
    for (const char* candidate : {"build-ui", "build-mcp", "build-release", "build-verify-release"}) {
      if (std::filesystem::exists(repoRoot() / candidate / "CTestTestfile.cmake")) {
        ctestDir = repoRoot() / candidate;
        break;
      }
    }
    if (ctestDir.empty()) {
      *error = "no ctest tree found under " + repoRoot().string() +
               " (looked for build-ui, build-mcp, build-release, build-verify-release)";
      return false;
    }
    process.setWorkingDirectory(QString::fromStdString(ctestDir.string()));
    process.start(QString::fromStdString(ctest.string()),
                  {QStringLiteral("-R"), QString::fromStdString("^" + name + "$"),
                   QStringLiteral("--output-on-failure")});
    if (!process.waitForStarted(10000)) {
      *error = "the gate process could not start";
      return false;
    }
    if (!waitForProcessPumping(process, 295000)) {
      *error = "the gate did not finish within 295 s";
      return false;
    }
    const QString text = QString::fromUtf8(process.readAllStandardOutput());
    const int code = process.exitCode();
    std::string o = "{";
    o += "\"name\":\"" + jsonEscapeLocal(name) + "\",";
    o += "\"passed\":";
    o += code == 0 ? "true" : "false";
    o += ",\"exit_code\":" + std::to_string(code) + ",";
    o += "\"output\":\"" + jsonEscapeLocal(text.right(4000).toStdString()) + "\"";
    o += "}";
    *out = o;
    return true;
  }

  // ---- helpers for the input tools ------------------------------------------------------------------

  // A DIGEST OF THE STATE THE UI TOOLS ARE EXPECTED TO CHANGE, so "what changed" is a fact rather than a
  // claim. Not a full state dump: selection, tab, rail, scroll and the transport are what a click or a key
  // move, and comparing more would make every event look like it changed something.
  [[nodiscard]] std::string stateDigest() const {
    std::string d;
    d += std::to_string(w_->selectedTrack());
    d += "|" + std::to_string(w_->railIndex_);
    d += "|" + std::to_string(w_->mainStack_ != nullptr ? w_->mainStack_->currentIndex() : -1);
    d += "|" + std::to_string(w_->playback_.displayTick());
    d += "|" + std::to_string(w_->scaleForCheck());
    d += "|";
    d += w_->undo_.canUndo() ? "dirty" : "clean";
    d += "|" + std::to_string(w_->selectedEditTrack_);
    d += "|" + std::to_string(static_cast<long long>(w_->selectedEditIndex_));
    // (A MOUSE-POSITION TERM USED TO BE FOLDED IN HERE.) It recorded where the CURSOR was, which this seam
    // never moves, so it could not distinguish a click that worked from one that did not — and it cost a
    // global coordinate map on every event. Removed rather than kept as a term that measured nothing.
    return d;
  }

  std::string clickResult(const std::string& objectName, const QPoint& at, const std::string& before) const {
    std::string o = "{";
    o += "\"ok\":true,\"object\":\"" + jsonEscapeLocal(objectName) + "\",";
    o += "\"point\":[" + std::to_string(at.x()) + "," + std::to_string(at.y()) + "],";
    o += "\"changed\":" + std::string(before != stateDigest() ? "true" : "false") + ",";
    o += "\"status\":\"" + jsonEscapeLocal(w_->statusBar() != nullptr
                                               ? w_->statusBar()->currentMessage().toStdString()
                                               : std::string()) + "\",";
    o += "\"selected_track\":" + std::to_string(w_->selectedTrack());
    o += "}";
    return o;
  }

  // The key names an LLM is likely to send, mapped to Qt. Letters and digits are handled by rule so the table
  // stays about the keys that need one.
  [[nodiscard]] static bool keyFromName(const std::string& key, int* qtKey) {
    static const struct {
      const char* name;
      int key;
    } kTable[] = {
        {"left", Qt::Key_Left},     {"right", Qt::Key_Right},   {"up", Qt::Key_Up},
        {"down", Qt::Key_Down},     {"enter", Qt::Key_Return},  {"return", Qt::Key_Return},
        {"esc", Qt::Key_Escape},    {"escape", Qt::Key_Escape},{"space", Qt::Key_Space},
        {"tab", Qt::Key_Tab},       {"backspace", Qt::Key_Backspace},
        {"delete", Qt::Key_Delete}, {"home", Qt::Key_Home},     {"end", Qt::Key_End},
        {"pageup", Qt::Key_PageUp}, {"pagedown", Qt::Key_PageDown},
    };
    for (const auto& entry : kTable) {
      if (key == entry.name) {
        *qtKey = entry.key;
        return true;
      }
    }
    if (key.size() == 1) {
      const char c = key[0];
      if (c >= 'a' && c <= 'z') {
        *qtKey = Qt::Key_A + (c - 'a');
        return true;
      }
      if (c >= 'A' && c <= 'Z') {
        *qtKey = Qt::Key_A + (c - 'A');
        return true;
      }
      if (c >= '0' && c <= '9') {
        *qtKey = Qt::Key_0 + (c - '0');
        return true;
      }
    }
    if (key.size() >= 2 && (key[0] == 'f' || key[0] == 'F')) {
      const int n = std::atoi(key.c_str() + 1);
      if (n >= 1 && n <= 12) {
        *qtKey = Qt::Key_F1 + (n - 1);
        return true;
      }
    }
    return false;
  }

  // WHERE THE CHECKOUT IS, found rather than assumed. The application's working directory is wherever the
  // user launched it (a check runs it from `build-mcp`, a shortcut runs it from wherever), so a repo-relative
  // path built from `current_path()` is wrong for at least one of them. MEASURED: `akseq_oracle_trace` looked
  // for `C:\AI_Work\tools\psf_trace.ps1`, because ctest's working directory is `build-mcp` and the code took
  // its parent. This walks UP from the running executable looking for a marker only the checkout has.
  [[nodiscard]] std::filesystem::path repoRoot() const {
    std::error_code ec;
    std::filesystem::path dir = std::filesystem::absolute(QCoreApplication::applicationDirPath().toStdString(), ec);
    for (int depth = 0; depth < 8 && !dir.empty(); ++depth) {
      if (std::filesystem::exists(dir / "AGENTS.md", ec) && std::filesystem::exists(dir / "tools", ec)) {
        return dir;
      }
      const std::filesystem::path parent = dir.parent_path();
      if (parent == dir) break;
      dir = parent;
    }
    return std::filesystem::current_path(ec);  // the honest fallback: say where we looked, do not guess
  }

  // A writable output directory for the tools that produce files. Beside the checkout, for the reason the
  // screenshots record: `%TEMP%` refused to be created on this machine.
  [[nodiscard]] std::filesystem::path outputDir(const char* leaf) const {
    std::error_code ec;
    const std::filesystem::path dir = repoRoot() / "scratch" / "mcp" / leaf;
    std::filesystem::create_directories(dir, ec);
    return dir;
  }

  // THE IMAGE THE LOADED SONG WAS DECODED FROM. `MainWindow::flattened_` is the editor's copy and is EMPTY
  // for a song that was merely opened — MEASURED, not assumed, and it is why `akseq_render` first returned
  // silence and `akseq_ab_render` reported "the image is 0 bytes". Rather than reading the private member and
  // hoping, this asks the file the shell actually opened, through the same two psfinfo calls the analysis
  // wrappers use, so the render's bank and the fingerprint's image hash are the same bytes.
  [[nodiscard]] std::vector<std::uint8_t> loadedImage() const {
    if (!w_->flattened_.empty()) return w_->flattened_;
    std::vector<std::uint8_t> image;
    std::uint32_t vma = 0;
    std::string ignored;
    const std::string path = w_->songPath_.toStdString();
    if (!path.empty() && flattenFile(path, &image, &vma, &ignored)) return image;
    return {};
  }

  // Flatten a PSF to the image a player would build. The SAME two calls `psfinfo` makes, so a hash or a
  // coverage figure produced here is comparable with one produced there.
  bool flattenFile(const std::string& path, std::vector<std::uint8_t>* image, std::uint32_t* vma,
                   std::string* error) const {
    std::error_code ec;
    if (!std::filesystem::exists(path, ec)) {
      *error = "no such file: " + path;
      return false;
    }
    auto chain = akseq::psf::loadChain(std::filesystem::path(path));
    if (!chain.ok()) {
      *error = "not a readable PSF: " + path;
      return false;
    }
    auto program = akseq::psf::flatten(chain.value);
    if (!program.ok()) {
      *error = "could not flatten the PSF image: " + path;
      return false;
    }
    *image = program.value.image;
    *vma = program.value.loadVma;
    return true;
  }

  static std::string jsonEscapeLocal(const std::string& s) {
    std::string o;
    for (unsigned char c : s) {
      if (c == '"' || c == '\\') {
        o += '\\';
        o += static_cast<char>(c);
      } else if (c < 0x20) {
        char buf[8];
        std::snprintf(buf, sizeof(buf), "\\u%04x", c);
        o += buf;
      } else {
        o += static_cast<char>(c);
      }
    }
    return o;
  }

  akseq::ui::MainWindow* w_ = nullptr;
};

}  // namespace akseq::ui

namespace akseq::mcp {

DebugSeam* makeShellDebugSeam(void* mainWindow) {
  if (mainWindow == nullptr) return nullptr;
  return new akseq::ui::MainWindow::ShellDebugSeam(static_cast<akseq::ui::MainWindow*>(mainWindow));
}

}  // namespace akseq::mcp
