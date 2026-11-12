#include "snap_pane.h"

#include "icons.h"

#include "akseq/loc/loc.h"

#include <QComboBox>
#include <QHBoxLayout>
#include <QLineEdit>
#include <QPushButton>
#include <QResizeEvent>

#include <algorithm>

namespace akseq::ui {
namespace {

// The catalog lookup for this file. `uiText` is the shell's own helper and is not visible here; every string this
// pane shows comes out of the same `loc::tr` the shell's helper wraps.
QString text(std::string_view key) {
  return QString::fromStdString(akseq::loc::tr(key));
}

QString text(std::string_view key, std::initializer_list<akseq::loc::Substitution> values) {
  return QString::fromStdString(akseq::loc::tr(key, values));
}

// The dropdown's rows, in the user's own order (2026-10-24). The ORDER here IS the menu order, and the indexes
// are what `selectLevelForCheck` and the settings file speak, so it must not be sorted by value.
struct LevelRow {
  SnapUnit unit;
  const char* key;
};
constexpr LevelRow kLevels[] = {
    {SnapUnit::Smart, "snap.level.smart"},
    {SnapUnit::Whole, "snap.level.whole"},
    {SnapUnit::Half, "snap.level.half"},
    {SnapUnit::Quarter, "snap.level.quarter"},
    {SnapUnit::Eighth, "snap.level.eighth"},
    {SnapUnit::Sixteenth, "snap.level.sixteenth"},
    {SnapUnit::ThirtySecond, "snap.level.thirtysecond"},
    {SnapUnit::SixtyFourth, "snap.level.sixtyfourth"},
    {SnapUnit::Measure, "snap.level.measure"},
    {SnapUnit::Ticks, "snap.level.ticks"},
    {SnapUnit::Seconds, "snap.level.seconds"},
};
constexpr int kLevelCount = static_cast<int>(sizeof(kLevels) / sizeof(kLevels[0]));

// THE PANE IS TWO ROWS INSIDE the ribbon's height. The TOP row is the tall one — the user, 2026-10-24: "Snap button
// must be large, top left. "3" and "." button must be as tall as one of the vu meter channels" — so nothing in that
// row has a fixed height: the row takes everything the level list below it does not, and the two modifiers stretch to
// fill it exactly as a VU channel stretches to fill its strip. Only the level list is a fixed height, and it is pushed
// against the pane's BOTTOM edge ("The smart dropdown should be aligned to the button of the pane if possible").
constexpr int kModifierWidth = 20;
constexpr int kSnapMinWidth = 54;
// The To/By switch is a short strip; the modifiers under it take the rest of the tall row (and are therefore half the
// height they had when they owned that row themselves).
// NO FIXED HEIGHTS IN THE RIGHT-HAND STACK. The first attempt pinned the To/By row to 12px and let the modifiers take
// the rest, which rendered as roughly a third and two thirds — the user's correction, 2026-10-24: "your to/by and
// "3" "." buttons are not halfed, it's like 1/3 for the to/by and 2/3 for the 3 . can you please make them half like I
// asked". Both rows now take an equal share of the stack, and the self-test compares their two heights so the ratio is
// a measurement rather than a claim.
constexpr int kLevelBoxHeight = 18;
constexpr int kArrowWidth = 14;

}  // namespace

SnapPane::SnapPane(const Theme& theme, QWidget* parent) : QFrame(parent), theme_(theme) {
  setObjectName(QStringLiteral("snapPane"));
  // TWO ROWS, WITH THE CONTROLS IN THE PROPORTIONS THE USER SPECIFIED (2026-10-24):
  //
  //   [ SNAP (large) ][3][.]     <- the tall row: the switch is big and top-left, 3 and . are full-height like VU channels
  //   [ Smart        v ]         <- the level list, flush to the pane's BOTTOM edge
  //
  // No bottom margin on purpose: "The smart dropdown should be aligned to the button of the pane if possible" — the
  // list sits on the pane's own bottom border rather than floating a couple of pixels above it.
  auto* column = new QVBoxLayout(this);
  column->setContentsMargins(4, 2, 4, 1);
  column->setSpacing(2);

  auto* topRow = new QHBoxLayout();
  topRow->setContentsMargins(0, 0, 0, 0);
  topRow->setSpacing(2);

  // THE SNAP SWITCH, IN THE ADSR / VOL / FULL IDIOM (the user, 2026-10-24: "Model them after the ADSR / VOL / FULL
  // buttons please"). Those three are REAL buttons — a 1px border over the window background, grey text when off, an
  // ACCENT FILL when on — and my first version copied the SFC/PSX/PS2 labels beside them, which are indicators with no
  // fill and no border at all. The user's words for that: "You modeled after the buttons in the VU Meter that weren't
  // actually buttons."
  snapButton_ = new QPushButton(this);
  snapButton_->setObjectName(QStringLiteral("snapToggle"));
  snapButton_->setCheckable(true);
  snapButton_->setFocusPolicy(Qt::NoFocus);
  // LARGE, AND TOP LEFT: no fixed size — it takes the tall row's height and shares the row's width with nothing but the
  // two narrow modifiers, so it is the biggest control in the header apart from the transport buttons.
  snapButton_->setMinimumWidth(kSnapMinWidth);
  snapButton_->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
  snapButton_->setToolTip(text("snap.toggle.hint"));
  connect(snapButton_, &QPushButton::clicked, this, [this](bool on) {
    grid_.enabled = on;
    // THE GLYPH IS REPAINTED HERE, not only in `applyGridToWidgets`. The switch's icon colour is its only state readout
    // on a one-glyph control, and leaving it to the apply path made a click look like nothing happened — which is
    // exactly what "the snap button seems disabled" was.
    updateSnapIcon();
    emitChanged();
  });
  topRow->addWidget(snapButton_, 1);

  // THE RIGHT-HAND STACK: the To/By switch on top, the two modifiers at HALF their former height underneath (the user,
  // 2026-10-24: "half the height of "3" and "." and above it put a toggle switch "To" and "By""). The switch is above
  // them and both rows live in the space the big Snap button spans, so the pane's height is unchanged.
  auto* rightStack = new QVBoxLayout();
  rightStack->setContentsMargins(0, 0, 0, 0);
  rightStack->setSpacing(1);

  auto* whenRow = new QHBoxLayout();
  whenRow->setContentsMargins(0, 0, 0, 0);
  // ZERO SPACING: the two halves are one control (the user, 2026-10-24: "can you connect the to/by buttons so they're
  // connected without inner borders?"). The seam is removed in the stylesheet as well, because a gap alone would still
  // leave two 1px borders facing each other down the middle.
  whenRow->setSpacing(0);
  const auto makeWhenButton = [this, whenRow](SnapWhen when, const char* labelKey, const char* hintKey) {
    auto* b = new QPushButton(text(labelKey), this);
    b->setCheckable(true);
    b->setFocusPolicy(Qt::NoFocus);
    // Half the stack, by policy rather than by a number: the row's two buttons expand vertically exactly as much as the
    // modifier row below them.
    b->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
    b->setToolTip(text(hintKey));
    {
      QFont f = b->font();
      f.setBold(true);
      f.setPixelSize(8);
      b->setFont(f);
    }
    connect(b, &QPushButton::clicked, this, [this, when, b](bool on) {
      // A TOGGLE, NOT A RADIO GROUP THAT CAN EMPTY ITSELF: pressing the active side keeps it active, because "neither
      // To nor By" is not a state this grid has. Pressing the other side moves the mode and unchecks this one.
      if (!on) {
        b->setChecked(true);
        return;
      }
      grid_.when = when;
      if (toButton_ != nullptr) toButton_->setChecked(when == SnapWhen::To);
      if (byButton_ != nullptr) byButton_->setChecked(when == SnapWhen::By);
      emitChanged();
    });
    whenRow->addWidget(b);
    return b;
  };
  toButton_ = makeWhenButton(SnapWhen::To, "snap.when.to", "snap.when.to.hint");
  byButton_ = makeWhenButton(SnapWhen::By, "snap.when.by", "snap.when.by.hint");
  rightStack->addLayout(whenRow, 1);

  // THE MODIFIERS, AT HALF HEIGHT now that the switch took the top half of the stack.
  auto* modifierRow = new QHBoxLayout();
  modifierRow->setContentsMargins(0, 0, 0, 0);
  modifierRow->setSpacing(1);
  const auto makeModifier = [this, modifierRow](const char* key, const char* hintKey, const QString& glyph) {
    auto* b = new QPushButton(glyph, this);
    b->setCheckable(true);
    b->setFocusPolicy(Qt::NoFocus);
    b->setFixedWidth(kModifierWidth);
    b->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Expanding);
    b->setToolTip(text(hintKey));
    b->setObjectName(QString::fromLatin1(key));
    {
      QFont f = b->font();
      f.setBold(true);
      f.setPixelSize(10);
      b->setFont(f);
    }
    modifierRow->addWidget(b);
    return b;
  };
  tripletButton_ = makeModifier("snapTriplet", "snap.triplet.hint", QStringLiteral("3"));
  dottedButton_ = makeModifier("snapDotted", "snap.dotted.hint", QStringLiteral("."));
  rightStack->addLayout(modifierRow, 1);

  topRow->addLayout(rightStack);

  column->addLayout(topRow, 1);

  levelBox_ = new QComboBox(this);
  levelBox_->setObjectName(QStringLiteral("snapLevelBox"));
  levelBox_->setFocusPolicy(Qt::ClickFocus);
  levelBox_->setToolTip(text("snap.level.hint"));
  levelBox_->setFixedHeight(kLevelBoxHeight);
  levelBox_->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
  for (const auto& level : kLevels) {
    levelBox_->addItem(QString::fromStdString(akseq::loc::tr(level.key)));
  }
  auto* listRow = new QHBoxLayout();
  listRow->setContentsMargins(0, 0, 0, 0);
  listRow->setSpacing(0);
  listRow->addWidget(levelBox_, 1);

  // THE CHEVRON. The list itself is bare (the VU meter's style), and Qt's stock arrow does not survive a transparent
  // combo style — it was invisible in the screenshot, which left the pane looking like a label. This button is the
  // affordance: it opens the same popup, and it is drawn only from Theme tokens.
  arrowButton_ = new QPushButton(this);
  arrowButton_->setObjectName(QStringLiteral("snapArrow"));
  arrowButton_->setFocusPolicy(Qt::NoFocus);
  arrowButton_->setFixedSize(kArrowWidth, kLevelBoxHeight);
  arrowButton_->setText(QStringLiteral("\u25BE"));
  arrowButton_->setToolTip(text("snap.level.hint"));
  connect(arrowButton_, &QPushButton::clicked, this, [this]() {
    if (levelBox_ != nullptr) levelBox_->showPopup();
  });
  listRow->addWidget(arrowButton_);

  column->addLayout(listRow);

  connect(tripletButton_, &QPushButton::clicked, this, [this](bool on) {
    grid_.triplet = on;
    emitChanged();
  });
  connect(dottedButton_, &QPushButton::clicked, this, [this](bool on) {
    grid_.dotted = on;
    emitChanged();
  });

  connect(levelBox_, &QComboBox::currentIndexChanged, this, [this](int index) {
    if (updating_) return;
    grid_.unit = levelAt(index);
    updateQuantityMode();
    emitChanged();
  });
  // THE TYPED QUANTITY. The dropdown is editable ONLY for Measure / Ticks / Seconds; the value is read on Enter and on
  // focus loss, like the tempo field in the transport pane.
  connect(levelBox_->lineEdit(), &QLineEdit::editingFinished, this, [this]() {
    if (updating_ || !grid_.customQuantity()) return;
    bool ok = false;
    const int typed = levelBox_->lineEdit()->text().trimmed().toInt(&ok);
    if (ok) grid_.quantity = std::clamp(typed, 1, 9999);
    emitChanged();
  });

  // THE SAME VERTICAL SIZE AS THE PANES BESIDE IT (the user: "Make the pane the same vertical size as the other
  // panes"). It is not given a fixed height: it fills the header's row exactly as the transport and VU panes do, so a
  // change to the ribbon's height moves all of them together.
  setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Expanding);
  setMinimumWidth(kSnapMinWidth + kModifierWidth * 2 + 16);

  setTheme(theme);
  applyGridToWidgets();
}

void SnapPane::setTheme(const Theme& theme) {
  theme_ = theme;
  if (levelBox_ == nullptr) return;
  // THE ADSR / VOL / FULL STYLESHEET, COPIED IN ITS PARTS (the user, 2026-10-24: "Model them after the ADSR / VOL /
  // FULL buttons please"): window background, 1px border and grey text when off; an ACCENT FILL with primary text
  // when on; a hover that lifts the border. My first version copied the SFC/PSX/PS2 labels to their right instead —
  // and those are disabled indicators with no border and no fill, which is why the pane read as a row of dead text.
  const QString buttonSheet = QStringLiteral(
      "QPushButton { background: %1; color: %2; border: 1px solid %3; border-radius: 4px; padding: 0px;"
      " font-weight: bold; }"
      "QPushButton:hover { background: %4; color: %5; }"
      "QPushButton:checked { background: %6; color: %7; border: 1px solid %6; }")
      .arg(theme_.windowBg.name(), theme_.textFaint.name(), theme_.border.name(),
           theme_.controlBgHover.name(), theme_.textPrimary.name(), theme_.accent.name(),
           theme_.textPrimary.name());
  // THE TO / BY PAIR IS ONE CONTROL (the user, 2026-10-24: "connect the to/by buttons so they're connected without inner
  // borders"). Each half keeps the outer border on its own three sides and DROPS the side that faces its partner, so the
  // middle is a single hairline of nothing rather than two borders butted together; only the two OUTER corners are
  // rounded, which is what makes it read as one divided switch instead of two buttons that happen to touch.
  const auto halfSheet = [&theme](bool leftHalf) {
    const QString radius = leftHalf
                               ? QStringLiteral("border-top-left-radius: 4px; border-bottom-left-radius: 4px;"
                                                " border-top-right-radius: 0px; border-bottom-right-radius: 0px;")
                               : QStringLiteral("border-top-left-radius: 0px; border-bottom-left-radius: 0px;"
                                                " border-top-right-radius: 4px; border-bottom-right-radius: 4px;");
    const QString openSide = leftHalf ? QStringLiteral("border-right: none;") : QStringLiteral("border-left: none;");
    return QStringLiteral(
               "QPushButton { background: %1; color: %2; border: 1px solid %3; %8 %9 padding: 0px;"
               " font-weight: bold; }"
               "QPushButton:hover { background: %4; color: %5; }"
               "QPushButton:checked { background: %6; color: %7; border: 1px solid %6; %8 %9 }")
        .arg(theme.windowBg.name(), theme.textFaint.name(), theme.border.name(), theme.controlBgHover.name(),
             theme.textPrimary.name(), theme.accent.name(), theme.textPrimary.name(), radius, openSide);
  };
  if (toButton_ != nullptr) toButton_->setStyleSheet(halfSheet(true));
  if (byButton_ != nullptr) byButton_->setStyleSheet(halfSheet(false));
  if (tripletButton_ != nullptr) tripletButton_->setStyleSheet(buttonSheet);
  if (dottedButton_ != nullptr) dottedButton_->setStyleSheet(buttonSheet);
  if (arrowButton_ != nullptr) arrowButton_->setStyleSheet(buttonSheet);
  if (snapButton_ != nullptr) {
    snapButton_->setStyleSheet(buttonSheet);
    updateSnapIcon();
  }
  // THE LIST IS A CONTROL TOO, so it takes the same border and fill as the buttons beside and above it. Only its own
  // drop-down box is flattened, because the chevron is a separate button at its right end.
  levelBox_->setStyleSheet(
      QStringLiteral(
          "QComboBox { background: %1; color: %2; border: 1px solid %3; border-radius: 4px; padding: 0px 2px; }"
          "QComboBox:hover { border: 1px solid %4; color: %5; }"
          "QComboBox::drop-down { border: none; width: 0px; }"
          "QComboBox QAbstractItemView { background: %6; color: %5; border: 1px solid %3;"
          " selection-background-color: %7; selection-color: %5; }"
          "QComboBox QLineEdit { background: transparent; color: %5; border: none; }")
          .arg(theme_.windowBg.name(), theme_.textFaint.name(), theme_.border.name(),
               theme_.borderStrong.name(), theme_.textPrimary.name(), theme_.controlBg.name(),
               theme_.accent.name()));
}

// The snap switch's glyph, coloured by its own state: faint when the grid is off, the primary text colour when it is
// on — the same "only the engaged one is bright" rule the VU meter's mode column follows.
void SnapPane::updateSnapIcon() {
  if (snapButton_ == nullptr) return;
  // Same two inks as the ADSR button's text: faint off, primary on. `on` also lets the glyph gain its engaged weight.
  const QColor ink = snapButton_->isChecked() ? theme_.textPrimary : theme_.textFaint;
  // THE GLYPH IS DERIVED FROM THE BUTTON'S BOX, and the pane recomputes it on every resize (see resizeEvent): the switch
  // is large now, and a 12px icon floating in a 40px button would read as a small control in a big frame.
  const int glyph = std::clamp(std::min(snapButton_->width(), snapButton_->height()) - 8, 10, 32);
  snapButton_->setIcon(transportIcon(TransportIcon::Snap, ink, glyph, snapButton_->isChecked()));
  snapButton_->setIconSize(QSize(glyph, glyph));
}

void SnapPane::resizeEvent(QResizeEvent* event) {
  QFrame::resizeEvent(event);
  updateSnapIcon();
}

QString SnapPane::levelText(SnapUnit unit) const {
  for (const auto& level : kLevels) {
    if (level.unit == unit) return text(level.key);
  }
  return text(kLevels[0].key);
}

SnapUnit SnapPane::levelAt(int index) const {
  const int clamped = std::clamp(index, 0, kLevelCount - 1);
  return kLevels[clamped].unit;
}

void SnapPane::retranslate() {
  if (snapButton_ != nullptr) snapButton_->setToolTip(text("snap.toggle.hint"));
  if (levelBox_ != nullptr) {
    {
      const bool wasUpdating = updating_;
      updating_ = true;
      for (int i = 0; i < kLevelCount; ++i) levelBox_->setItemText(i, text(kLevels[i].key));
      updating_ = wasUpdating;
    }
    levelBox_->setToolTip(text("snap.level.hint"));
  }
  if (toButton_ != nullptr) {
    toButton_->setText(text("snap.when.to"));
    toButton_->setToolTip(text("snap.when.to.hint"));
  }
  if (byButton_ != nullptr) {
    byButton_->setText(text("snap.when.by"));
    byButton_->setToolTip(text("snap.when.by.hint"));
  }
  if (tripletButton_ != nullptr) tripletButton_->setToolTip(text("snap.triplet.hint"));
  if (dottedButton_ != nullptr) dottedButton_->setToolTip(text("snap.dotted.hint"));
  updateQuantityMode();
}

void SnapPane::applyGridToWidgets() {
  updating_ = true;
  if (snapButton_ != nullptr) {
    snapButton_->setChecked(grid_.enabled);
    updateSnapIcon();
  }
  if (levelBox_ != nullptr) {
    for (int i = 0; i < kLevelCount; ++i) {
      if (kLevels[i].unit == grid_.unit) {
        levelBox_->setCurrentIndex(i);
        break;
      }
    }
  }
  if (toButton_ != nullptr) toButton_->setChecked(grid_.when == SnapWhen::To);
  if (byButton_ != nullptr) byButton_->setChecked(grid_.when == SnapWhen::By);
  if (tripletButton_ != nullptr) tripletButton_->setChecked(grid_.triplet);
  if (dottedButton_ != nullptr) dottedButton_->setChecked(grid_.dotted);
  updating_ = false;
  updateQuantityMode();
}

void SnapPane::updateQuantityMode() {
  if (levelBox_ == nullptr) return;
  const bool custom = grid_.customQuantity();
  // THE MODIFIERS GO AWAY FOR A TYPED LEVEL and the list keeps the whole width. In the two-row layout the list already
  // spans the space the modifiers sit above, so the earlier "extend the dropdown into their width" happens by
  // construction rather than by resizing anything.
  if (tripletButton_ != nullptr) tripletButton_->setVisible(!custom);
  if (dottedButton_ != nullptr) dottedButton_->setVisible(!custom);

  // THE MODE IS ONLY TOUCHED WHEN IT ACTUALLY CHANGES. `setEditable` installs or removes the list's line edit, and doing
  // that on every grid change is what made the dropdown flash on a click that changed nothing about the edit mode.
  if (levelBox_->isEditable() != custom) {
    const bool wasUpdating = updating_;
    updating_ = true;
    levelBox_->setEditable(custom);
    updating_ = wasUpdating;
    ++editModeChanges_;
  }
  const bool wasUpdating = updating_;
  updating_ = true;
  if (custom) {
    if (QLineEdit* edit = levelBox_->lineEdit()) {
      edit->setValidator(nullptr);
      edit->setAlignment(Qt::AlignLeft | Qt::AlignVCenter);
    }
    // THE TEXT IS THE QUANTITY AND IT IS SELECTED, so the user types over it: "make the text highlight and editable
    // after selecting it to enter measure quantity". The selection is only refreshed when the shown number is stale —
    // re-selecting on every repaint of the pane is the second half of the blink.
    const QString wanted = QString::number(grid_.quantity);
    if (QLineEdit* edit = levelBox_->lineEdit()) {
      if (edit->text() != wanted) {
        levelBox_->setEditText(wanted);
        edit->selectAll();
      }
    } else {
      levelBox_->setEditText(wanted);
    }
    levelBox_->setToolTip(text("snap.quantity.hint", {{"unit", levelText(grid_.unit).toStdString()}}));
  } else {
    levelBox_->setToolTip(text("snap.level.hint"));
  }
  updating_ = wasUpdating;
}

void SnapPane::emitChanged() {
  if (updating_) return;
  updateQuantityMode();
  emit gridChanged();
}

void SnapPane::setGrid(const SnapGrid& grid) {
  grid_ = grid;
  applyGridToWidgets();
}

int SnapPane::levelCount() const noexcept { return kLevelCount; }

void SnapPane::setWhenForCheck(SnapWhen when) {
  if (toButton_ == nullptr || byButton_ == nullptr) return;
  if (when == SnapWhen::To) {
    toButton_->click();
  } else {
    byButton_->click();
  }
}

int SnapPane::editModeChangesForCheck() const noexcept { return editModeChanges_; }

std::pair<int, int> SnapPane::switchRibbonHeightsForCheck() const {
  const int when = toButton_ != nullptr ? toButton_->height() : 0;
  const int modifiers = tripletButton_ != nullptr ? tripletButton_->height() : 0;
  return {when, modifiers};
}

bool SnapPane::clickSnapToggleForCheck() {
  if (snapButton_ == nullptr) return grid_.enabled;
  // A REAL click through the button, not a direct write to `grid_`: the failure the user reported was a switch that
  // looked disabled, so the check has to press the control itself and read the grid back.
  snapButton_->click();
  return grid_.enabled;
}

int SnapPane::currentLevelIndex() const noexcept {
  return levelBox_ != nullptr ? levelBox_->currentIndex() : -1;
}

void SnapPane::selectLevelForCheck(int index) {
  if (levelBox_ == nullptr) return;
  levelBox_->setCurrentIndex(std::clamp(index, 0, kLevelCount - 1));
}

void SnapPane::setTripletForCheck(bool on) {
  if (tripletButton_ == nullptr) return;
  tripletButton_->setChecked(on);
  grid_.triplet = on;
  emitChanged();
}

void SnapPane::setDottedForCheck(bool on) {
  if (dottedButton_ == nullptr) return;
  dottedButton_->setChecked(on);
  grid_.dotted = on;
  emitChanged();
}

QString SnapPane::quantityTextForCheck() const {
  if (levelBox_ == nullptr) return QString();
  if (QLineEdit* edit = levelBox_->lineEdit(); edit != nullptr && grid_.customQuantity()) {
    return edit->text();
  }
  return levelBox_->currentText();
}

void SnapPane::setQuantityForCheck(int quantity) {
  grid_.quantity = std::clamp(quantity, 1, 9999);
  updateQuantityMode();
  emitChanged();
}

bool SnapPane::quantityEditableForCheck() const {
  return levelBox_ != nullptr && levelBox_->isEditable();
}

int SnapPane::modifiersVisibleForCheck() const {
  int visible = 0;
  if (tripletButton_ != nullptr && tripletButton_->isVisible()) ++visible;
  if (dottedButton_ != nullptr && dottedButton_->isVisible()) ++visible;
  return visible;
}

}  // namespace akseq::ui

