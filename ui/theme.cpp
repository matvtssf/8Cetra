#include "theme.h"

#include "akseq/view/piano_roll.h"

#include <array>

namespace akseq::ui {

namespace {

// One hand-built dark theme. The values are ordered rather than picked: each surface is a fixed
// step lighter than the one behind it, and each text level a fixed step brighter than the last.
// That ordering is what stops a UI reading as "a pile of greys".
constexpr int kR = 0, kG = 1, kB = 2;

QColor rgb(std::array<int, 3> c) { return QColor(c[kR], c[kG], c[kB]); }

// The few surfaces, from darkest to lightest. Nothing in the app may invent an eighth.
constexpr std::array<int, 3> kWindow{14, 16, 21};
constexpr std::array<int, 3> kPane{19, 22, 29};
constexpr std::array<int, 3> kPanel{25, 29, 37};
constexpr std::array<int, 3> kPanelAlt{32, 37, 47};
constexpr std::array<int, 3> kHeader{28, 32, 42};
constexpr std::array<int, 3> kSidebar{17, 20, 26};

// Text, from brightest to faintest.
constexpr std::array<int, 3> kTextPrimary{226, 232, 242};
constexpr std::array<int, 3> kTextDim{150, 161, 180};
constexpr std::array<int, 3> kTextFaint{96, 106, 126};

}  // namespace

QColor Theme::trackColour(int track) const {
  // Start from the core's per-track colour so the Qt shell and the SVG cannot drift, then lift it
  // into a dark UI: the core's values were tuned to read on white paper and go muddy on a
  // near-black background.
  const char* hex = akseq::view::trackColour(static_cast<std::size_t>(track < 0 ? 0 : track));
  QColor base(QString::fromLatin1(hex));
  if (!base.isValid()) base = QColor(126, 186, 255);

  // Raise lightness and saturation without letting any channel clip, which would flatten the
  // palette into white at high track counts. Qt 6 spells these as float, not qreal.
  float h = 0.0f, s = 0.0f, l = 0.0f, a = 0.0f;
  base.getHslF(&h, &s, &l, &a);
  const float l2 = 0.42f + l * 0.34f;
  const float s2 = qMin(0.92f, s * 1.18f + 0.08f);
  return QColor::fromHslF(h < 0.0f ? 0.0f : h, s2, qMin(0.80f, l2), 1.0f);
}

QFont Theme::uiFont(int pointSizeDelta, bool bold) const {
  QFont f(uiFontFamily.isEmpty() ? QStringLiteral("Segoe UI") : uiFontFamily);
  f.setPointSizeF(qMax(6.0, 9.0 + pointSizeDelta));
  if (bold) f.setWeight(QFont::DemiBold);
  return f;
}

Theme Theme::dark() {
  Theme t;
  t.uiFontFamily = QStringLiteral("Segoe UI");

  t.windowBg = rgb(kWindow);
  t.paneBg = rgb(kPane);
  t.panelBg = rgb(kPanel);
  t.panelAltBg = rgb(kPanelAlt);
  t.headerBg = rgb(kHeader);
  t.sidebarBg = rgb(kSidebar);
  t.gridLine = QColor(38, 45, 58);
  t.gridLineStrong = QColor(58, 68, 86);
  t.rowLine = QColor(30, 36, 46);

  t.border = QColor(48, 56, 72);
  t.borderStrong = QColor(78, 92, 116);

  t.textPrimary = rgb(kTextPrimary);
  t.textDim = rgb(kTextDim);
  t.textFaint = rgb(kTextFaint);

  t.accent = QColor(88, 148, 232);
  t.accentHover = QColor(116, 174, 250);
  // The playhead is the one element that must never be lost. Warm, not blue, so it separates from
  // both the cool grid and the note colours.
  t.playhead = QColor(255, 176, 84);
  t.selection = QColor(96, 156, 240, 70);
  t.warning = QColor(224, 118, 96);
  t.muted = QColor(190, 92, 92);
  t.soloed = QColor(226, 176, 96);

  t.controlBg = QColor(42, 49, 63);
  t.controlBgHover = QColor(56, 66, 84);
  t.controlBgPressed = QColor(34, 40, 52);
  t.scrollTrack = QColor(22, 26, 34);
  t.scrollThumb = QColor(62, 72, 92);

  t.transportPlay = QColor(46, 184, 92);
  t.transportPlayHover = QColor(60, 204, 108);
  t.transportStop = QColor(88, 148, 232);
  t.transportStopHover = QColor(116, 174, 250);
  t.transportLoop = QColor(46, 184, 92);
  t.transportLoopHover = QColor(60, 204, 108);
  t.transportReverb = QColor(230, 138, 46);
  t.transportReverbHover = QColor(250, 158, 66);
  t.transportReverbSolo = QColor(176, 88, 20);

  // The effect lanes. Byte-identical to the values they were lifted from — these are NOT new colours,
  // they are the same colours with a name. Kept together and in the effect-list order the core uses.
  t.effectVolume = QColor(150, 200, 255);
  t.effectPan = QColor(198, 150, 236);
  t.effectVibrato = QColor(150, 226, 170);
  t.effectTremolo = QColor(226, 176, 96);
  t.effectReverb = QColor(120, 200, 232);
  t.effectSampleOffset = QColor(230, 160, 200);
  t.effectVelocity = QColor(255, 214, 140);
  t.effectPanLfo = t.effectPan;
  t.effectUnknown = t.effectVolume;

  // The keyboard. A piano key is its own surface, for the reason in the header.
  t.keyWhite = QColor(226, 232, 242);
  t.keyWhiteShadow = QColor(150, 158, 174);
  t.keyWhiteAccent = QColor(255, 224, 150);
  t.keyBlack = QColor(24, 27, 34);
  t.keyBlackEdge = QColor(70, 76, 90);
  t.keyBlackAccent = QColor(210, 180, 100);
  return t;
}

QString Theme::dialogStyleSheet() const {
  // Colours come from this Theme and nowhere else: %1 panel, %2 text, %3 pane, %4 border, %5 control,
  // %6 control hover, %7 textDim, %8 accent.
  return QStringLiteral(
             // The dialog and its plain surfaces. LABELS ARE TRANSPARENT ON PURPOSE - a label with a
             // background paints its own box, which is what made a card's two lines look like two
             // separate framed elements in the Open modal.
             "QDialog { background: %1; }"
             "QLabel { background: transparent; color: %2; border: none; }"
             "QLabel#dialogNote { color: %7; }"
             "QLabel#openPrompt { font-weight: bold; font-size: 13px; color: %2; }"
             "QLabel#openCardTitle { font-weight: bold; font-size: 12px; color: %2; }"
             "QLabel#openCardDesc { font-size: 10px; color: %7; }"
             // Inputs.
             "QSpinBox, QLineEdit, QComboBox { background: %3; color: %2;"
             " border: 1px solid %4; border-radius: %9px; padding: 2px 6px;"
             " selection-background-color: %8; }"
             "QSpinBox:focus, QLineEdit:focus, QComboBox:focus { border: 1px solid %8; }"
             // THE SPIN BOX'S STEPPER IS LEFT ENTIRELY TO QT, and that is a deliberate retreat after four
             // failed attempts, each verified by looking at the pixels.
             //
             // What was tried, and what each actually rendered:
             //   1. `::up-arrow { width:0; height:0; border-*: transparent; border-bottom: Npx solid }` -
             //      the border-triangle idiom. Rendered a SOLID FILLED RECTANGLE. `background: none` on the
             //      arrow did not change it.
             //   2. A collapsing `qlineargradient` on the arrow. Also a solid rectangle - Qt paints a
             //      sub-control's background across its ENTIRE rect, so neither trick can make a triangle.
             //   3. Styling `::up-button` but omitting the `::up-arrow` rule, expecting Qt's native glyph to
             //      remain. The arrows DISAPPEARED: styling the button at all stops Qt drawing its indicator.
             //   4. Generating a real triangle PNG with QPainter and pointing `image: url(...)` at it. The
             //      rules were inert and no file was written - not pursued to ground.
             //
             // So the honest choice is to define NOTHING for the stepper and keep Qt's own, which is
             // correctly sized and themed for the widget' palette. It is the one part of these dialogs that
             // does not literally match the stylesheet, and saying so is better than shipping a white block
             // (or an invisible control) and calling it styled.
             //             // Plain buttons: Cancel, and any QDialogButtonBox button.
             "QPushButton { background: %5; color: %2; border: 1px solid %4;"
             " border-radius: %9px; padding: 4px 14px; min-height: 20px; }"
             "QPushButton:hover { background: %6; }"
             // A CARD BUTTON: the big choice buttons in the Open modal. Scoped by objectName so the plain
             // rule cannot give the card a second border, and so the labels inside stay flat. `padding: 0`
             // because the card's own layout supplies the inset - a button padding PLUS a layout margin is
             // what pushed the card's text hard against its edge.
             "QPushButton#openCard { background: %5; border: 1px solid %4;"
             " border-radius: %10px; padding: 0px; text-align: left; }"
             "QPushButton#openCard:hover { background: %6; border: 1px solid %8; }"
             "QPushButton#openCard QLabel { background: transparent; border: none; }")
      .arg(panelBg.name(), textPrimary.name(), paneBg.name(), border.name(), controlBg.name(),
           controlBgHover.name(), textDim.name(), accent.name())
      .arg(metrics::kRadiusSmall)
      .arg(metrics::kRadius);
}

}  // namespace akseq::ui
