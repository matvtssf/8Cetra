#include "theme.h"

#include "akseq/edit/effect_lanes.h"
#include "akseq/view/piano_roll.h"

#include <QFontDatabase>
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

QFont Theme::monoFont() {
  // The system fixed face, because the MML document is a column of aligned tokens. The size lives here so a
  // pane does not carry its own 9.5 (audit UI-25).
  QFont f = QFontDatabase::systemFont(QFontDatabase::FixedFont);
  f.setPointSizeF(9.5);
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
  t.textOnAccent = QColor(255, 255, 255);

  t.accent = QColor(88, 148, 232);
  t.accentHover = QColor(116, 174, 250);
  // The playhead is the one element that must never be lost. Warm, not blue, so it separates from
  // both the cool grid and the note colours.
  t.playhead = QColor(255, 176, 84);
  t.selection = QColor(96, 156, 240, 70);
  t.warning = QColor(224, 118, 96);
  t.muted = QColor(190, 92, 92);
  t.soloed = QColor(226, 176, 96);

  // THE HARDWARE-LIMIT PAIR (docs/87 §3; the header carries the user's words). Chosen to stay legible on
  // the near-black surfaces and to be distinguishable from each other at 7px, where the VU strip's channel
  // numbers are drawn: a saturated red reads as "the target cannot sound this", an amber-yellow reads as
  // "close to the budget" without meaning the same thing. They are deliberately NOT `warning` (the audio
  // health alarm's salmon) and NOT `soloed` (the mute/solo amber): a warning about the audio device and a
  // warning about the export target are different facts, and sharing a colour would make them look like one.
  t.danger = QColor(232, 66, 66);
  t.caution = QColor(240, 198, 70);

  // THE HEX VIEWER (docs/89). The three families the header describes: code is cool and bright, music is warm
  // and the loudest thing on the grid (an opcode is what a musician came to read), data is desaturated so it
  // recedes. The two highlights are translucent so the byte underneath stays readable — a live span that hid
  // its own bytes would be a picture of where the playhead is and not of what it is playing.
  t.hexOffset = t.textDim;
  t.hexAscii = QColor(132, 143, 164);
  t.hexHeader = QColor(120, 168, 232);
  t.hexContainer = QColor(186, 158, 220);
  t.hexOpcode = QColor(238, 222, 128);
  t.hexOperand = QColor(150, 214, 178);
  t.hexUnmapped = QColor(96, 102, 118);
  t.hexRam = QColor(122, 132, 150);
  t.hexDriver = QColor(206, 150, 232);
  t.hexSample = QColor(110, 206, 206);
  t.hexDsp = QColor(235, 160, 110);
  t.hexRom = QColor(232, 196, 126);
  t.hexRomData = QColor(132, 142, 162);
  t.hexLive = QColor(255, 176, 84, 80);
  t.hexSelection = QColor(88, 148, 232, 120);
  t.hexPanelBg = t.panelAltBg;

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

  // The effect lanes with dramatic, unmistakable contrast between actions:
  // Volume: green family (dark green = fade out / decrease, light neon green = fade in / increase, middle green = set / hold).
  t.effectVolume = QColor(36, 195, 75);            // vibrant rich emerald / Kelly green
  t.effectVolumeFadeIn = QColor(100, 255, 100);     // electric glowing neon light green
  t.effectVolumeFadeOut = QColor(12, 105, 38);      // deep dark forest pine green

  // Pan: purple family.
  t.effectPan = QColor(170, 95, 245);              // vibrant medium purple
  t.effectPanFadeIn = QColor(235, 185, 255);        // bright glowing lavender
  t.effectPanFadeOut = QColor(85, 25, 145);         // deep dark royal purple

  // Vibrato: turquoise/cyan family.
  t.effectVibrato = QColor(30, 200, 185);          // vivid bright turquoise
  t.effectVibratoFadeIn = QColor(110, 255, 240);    // electric bright glowing cyan/aqua
  t.effectVibratoFadeOut = QColor(12, 95, 88);      // deep dark teal

  // Tremolo: amber/orange family.
  t.effectTremolo = QColor(240, 150, 35);          // rich warm orange
  t.effectTremoloFadeIn = QColor(255, 225, 100);    // bright glowing sunny yellow/amber
  t.effectTremoloFadeOut = QColor(125, 60, 10);     // deep dark burnt amber

  // Reverb: blue family.
  t.effectReverb = QColor(45, 155, 245);           // vivid saturated azure/blue
  t.effectReverbFadeIn = QColor(135, 225, 255);     // bright electric sky blue
  t.effectReverbFadeOut = QColor(15, 70, 145);      // deep dark navy blue

  // ADSR: muted warm ivory. The one low-saturation colour in the rack, because the eight envelope fields are
  // numbers rather than a modulation the ear hears and the tab draws no curve - it must not compete with the
  // saturated effect colours beside it.
  t.effectAdsr = QColor(212, 198, 168);
  t.effectAdsrFadeIn = QColor(245, 238, 220);
  t.effectAdsrFadeOut = QColor(128, 118, 100);

  // Sample Offset: rose/pink family.
  t.effectSampleOffset = QColor(235, 95, 175);     // vivid hot pink
  t.effectSampleOffsetFadeIn = QColor(255, 185, 230); // bright light pink
  t.effectSampleOffsetFadeOut = QColor(120, 30, 85);  // deep dark wine/plum

  // Slur: warm golden amber family.
  t.effectSlur = QColor(236, 180, 80);            // warm golden amber
  t.effectSlurFadeIn = QColor(255, 215, 130);      // light bright amber
  t.effectSlurFadeOut = QColor(160, 105, 30);      // deep dark amber

  // Legato: vibrant coral/crimson family.
  t.effectLegato = QColor(235, 75, 90);           // vibrant coral red
  t.effectLegatoFadeIn = QColor(255, 150, 160);    // bright coral pink
  t.effectLegatoFadeOut = QColor(140, 25, 40);     // deep dark burgundy

  // Pitch Wheel: vibrant azure / sky blue family.
  t.effectPitchWheel = QColor(40, 175, 245);       // vivid azure blue
  t.effectPitchWheelFadeIn = QColor(130, 220, 255); // bright electric sky blue
  t.effectPitchWheelFadeOut = QColor(20, 90, 165);  // deep dark navy blue

  // Velocity: gold/yellow family.
  t.effectVelocity = QColor(245, 195, 40);         // rich gold
  t.effectVelocityFadeIn = QColor(255, 245, 125);   // bright electric lemon
  t.effectVelocityFadeOut = QColor(135, 95, 12);    // deep dark bronze

  // Sustaining: warm violet/indigo family (channel alternating).
  t.effectSustaining = QColor(165, 105, 245);
  t.effectSustainingFadeIn = QColor(210, 165, 255);
  t.effectSustainingFadeOut = QColor(85, 40, 150);

  // Crossfade: teal/cyan dual voice crossfade family.
  t.effectCrossfade = QColor(40, 205, 195);
  t.effectCrossfadeFadeIn = QColor(130, 245, 235);
  t.effectCrossfadeFadeOut = QColor(15, 105, 95);

  // PMOD: lime/chartreuse family - the bright hue no other effect owns, so it cannot be mistaken for Pan's
  // purple or Sample Offset's pink in the crowded tab strip.
  t.effectPitchMod = QColor(165, 225, 40);
  t.effectPitchModFadeIn = QColor(215, 255, 125);
  t.effectPitchModFadeOut = QColor(80, 115, 10);

  // Noise: neutral grey family. Noise has no pitch, so it has no hue: the desaturation is the label.
  t.effectNoise = QColor(158, 170, 186);
  t.effectNoiseFadeIn = QColor(222, 232, 245);
  t.effectNoiseFadeOut = QColor(82, 92, 108);

  // THE VOLUME PAGE'S TYPED NODES (docs/91): the volume sink uses the Volume lane's own green, the
  // expression sink a cool blue that reads against it without being mistaken for the lane line, and the
  // derived knots the faint text tone (no event behind them).
  t.levelVolume = t.effectVolume;
  t.levelExpression = QColor(130, 192, 255);
  t.levelDerived = t.textFaint;

  // Unknown fallback shares Volume's palette.
  t.effectUnknown = t.effectVolume;
  t.effectUnknownFadeIn = t.effectVolumeFadeIn;
  t.effectUnknownFadeOut = t.effectVolumeFadeOut;

  // The keyboard. A piano key is its own surface, for the reason in the header.
  t.keyWhite = QColor(226, 232, 242);
  t.keyWhiteShadow = QColor(150, 158, 174);
  t.keyWhiteAccent = QColor(255, 224, 150);
  t.keyBlack = QColor(24, 27, 34);
  t.keyBlackEdge = QColor(70, 76, 90);
  t.keyBlackAccent = QColor(210, 180, 100);

  // The slur figure (see the header). The arc is the Win32 shell's own slur-arc colour, so the
  // convention the user already read on screen is preserved; the two note fills are that hue taken
  // darker, because a note is an area and the arc is a line.
  t.slurCurve = QColor(236, 196, 120);
  t.slurNote = QColor(178, 140, 74);
  t.slurHeld = QColor(120, 92, 44);
  return t;
}

QColor Theme::effectColour(akseq::edit::EffectKind kind, EffectSegmentType type) const {
  switch (kind) {
    case akseq::edit::EffectKind::Volume:
      return type == EffectSegmentType::FadeIn ? effectVolumeFadeIn
           : type == EffectSegmentType::FadeOut ? effectVolumeFadeOut
           : effectVolume;
    case akseq::edit::EffectKind::Pan:
      return type == EffectSegmentType::FadeIn ? effectPanFadeIn
           : type == EffectSegmentType::FadeOut ? effectPanFadeOut
           : effectPan;
    case akseq::edit::EffectKind::VibratoDepth:
      return type == EffectSegmentType::FadeIn ? effectVibratoFadeIn
           : type == EffectSegmentType::FadeOut ? effectVibratoFadeOut
           : effectVibrato;
    case akseq::edit::EffectKind::TremoloDepth:
      return type == EffectSegmentType::FadeIn ? effectTremoloFadeIn
           : type == EffectSegmentType::FadeOut ? effectTremoloFadeOut
           : effectTremolo;
    case akseq::edit::EffectKind::ReverbDepth:
      return type == EffectSegmentType::FadeIn ? effectReverbFadeIn
           : type == EffectSegmentType::FadeOut ? effectReverbFadeOut
           : effectReverb;
    case akseq::edit::EffectKind::Adsr:
      return type == EffectSegmentType::FadeIn ? effectAdsrFadeIn
           : type == EffectSegmentType::FadeOut ? effectAdsrFadeOut
           : effectAdsr;
    case akseq::edit::EffectKind::SampleOffset:
      return type == EffectSegmentType::FadeIn ? effectSampleOffsetFadeIn
           : type == EffectSegmentType::FadeOut ? effectSampleOffsetFadeOut
           : effectSampleOffset;
    case akseq::edit::EffectKind::Slur:
      return type == EffectSegmentType::FadeIn ? effectSlurFadeIn
           : type == EffectSegmentType::FadeOut ? effectSlurFadeOut
           : effectSlur;
    case akseq::edit::EffectKind::Legato:
      return type == EffectSegmentType::FadeIn ? effectLegatoFadeIn
           : type == EffectSegmentType::FadeOut ? effectLegatoFadeOut
           : effectLegato;
    case akseq::edit::EffectKind::PitchWheel:
      return type == EffectSegmentType::FadeIn ? effectPitchWheelFadeIn
           : type == EffectSegmentType::FadeOut ? effectPitchWheelFadeOut
           : effectPitchWheel;
    case akseq::edit::EffectKind::Velocity:
      return type == EffectSegmentType::FadeIn ? effectVelocityFadeIn
           : type == EffectSegmentType::FadeOut ? effectVelocityFadeOut
           : effectVelocity;
    case akseq::edit::EffectKind::Sustaining:
      return type == EffectSegmentType::FadeIn ? effectSustainingFadeIn
           : type == EffectSegmentType::FadeOut ? effectSustainingFadeOut
           : effectSustaining;
    case akseq::edit::EffectKind::Crossfade:
      return type == EffectSegmentType::FadeIn ? effectCrossfadeFadeIn
           : type == EffectSegmentType::FadeOut ? effectCrossfadeFadeOut
           : effectCrossfade;
    case akseq::edit::EffectKind::PitchMod:
      return type == EffectSegmentType::FadeIn ? effectPitchModFadeIn
           : type == EffectSegmentType::FadeOut ? effectPitchModFadeOut
           : effectPitchMod;
    case akseq::edit::EffectKind::Noise:
      return type == EffectSegmentType::FadeIn ? effectNoiseFadeIn
           : type == EffectSegmentType::FadeOut ? effectNoiseFadeOut
           : effectNoise;
    default:
      return type == EffectSegmentType::FadeIn ? effectUnknownFadeIn
           : type == EffectSegmentType::FadeOut ? effectUnknownFadeOut
           : effectUnknown;
  }
}

QColor Theme::slurCurveColour(int track) const {
  return trackColour(track).lighter(140);
}

QColor Theme::slurNoteColour(int track) const {
  return trackColour(track).lighter(118);
}

QColor Theme::slurHeldColour(int track) const {
  return trackColour(track).darker(130);
}

QColor Theme::instrumentColour(int program) const {
  return trackColour(program);
}

QColor Theme::slurInstrumentColour(int program) const {
  return instrumentColour(program).lighter(118);
}

QColor Theme::slurHeldInstrumentColour(int program) const {
  return instrumentColour(program).darker(130);
}

QString Theme::dialogStyleSheet() const {
  // Colours come from this Theme and nowhere else: %1 panel, %2 text, %3 pane, %4 border, %5 control,
  // %6 control hover, %7 textDim, %8 accent, %9 panelAlt, %10 accentHover, %11 textFaint.
  return QStringLiteral(
             // The dialog and its plain surfaces.
             "QDialog { background: %1; color: %2; border: 1px solid %4; border-radius: 4px; }"
             "QLabel { background: transparent; color: %2; border: none; }"
             "QLabel#dialogNote { color: %7; font-size: " AKSEQ_QSS_PX_11 "; }"
             // The About modal's expandable story pane: a read-only text browser that must disappear
             // into the card it scrolls inside, not draw its own surface over it.
             "QTextBrowser#aboutStory { background: transparent; color: %2; border: none; }"
             "QLabel#dialogHeaderTitle { font-weight: bold; font-size: " AKSEQ_QSS_PX_14 "; color: %2; }"
             "QLabel#openPrompt { font-weight: bold; font-size: " AKSEQ_QSS_PX_14 "; color: %2; }"
             "QLabel#openCardTitle { font-weight: bold; font-size: " AKSEQ_QSS_PX_13 "; color: %2; }"
             "QLabel#openCardDesc { font-size: " AKSEQ_QSS_PX_11 "; color: %7; }"
             "QLabel#openCardPlatformLabel { background: transparent; border: none; font-size: " AKSEQ_QSS_PX_14 "; font-weight: bold; color: %8; }"
             "QLabel#openCardBadge { background: %1; border: 1px solid %4; border-radius: 2px;"
             " padding: 2px 7px; font-weight: bold; font-size: " AKSEQ_QSS_PX_10 "; color: %8; }"
             "QLabel#openCardArrow { font-size: " AKSEQ_QSS_PX_14 "; font-weight: bold; color: %7; }"
             "QFrame#openCard:hover QLabel#openCardArrow { color: %10; }"
             "QPushButton#modalCloseButton { background: transparent; border: none; color: %7; font-size: " AKSEQ_QSS_PX_13 "; font-weight: bold; padding: 0px; border-radius: 2px; }"
             "QPushButton#modalCloseButton:hover { background: %6; color: #ffffff; }"

             // Inputs.
             "QSpinBox { background: %3; color: %2; border: 1px solid %4; border-radius: 2px; padding: 1px 4px; selection-background-color: %8; min-height: 22px; }"
             "QSpinBox QLineEdit { background: transparent; border: none; padding: 0px; margin: 0px; min-height: 0px; color: %2; selection-background-color: %8; selection-color: #ffffff; }"
             "QLineEdit, QComboBox { background: %3; color: %2; border: 1px solid %4; border-radius: 2px; padding: 4px 8px; selection-background-color: %8; min-height: 22px; }"
             "QSpinBox:focus, QLineEdit:focus, QComboBox:focus { border: 1px solid %8; }"
             "QComboBox QAbstractItemView { background: %1; color: %2; border: 1px solid %4;"
             " selection-background-color: %8; selection-color: #ffffff; padding: 4px; }"

             // Plain buttons and dialog actions.
             "QPushButton { background: %5; color: %2; border: 1px solid %4;"
             " border-radius: 2px; padding: 5px 16px; min-height: 22px; font-weight: 600; font-size: " AKSEQ_QSS_PX_12 "; }"
             "QPushButton:hover { background: %6; border-color: %8; color: #ffffff; }"
             "QPushButton:pressed { background: %9; }"
             "QPushButton:disabled { background: %3; color: %11; border-color: %4; }"
             "QPushButton:default, QPushButton#primaryButton { background: %8; color: #ffffff; border: 1px solid %8; }"
             "QPushButton:default:hover, QPushButton#primaryButton:hover { background: %10; border-color: %10; }"

             // A PASSIVE CARD — a dialog's header strip. No hover state at all, so a pane the user can
             // only read cannot be mistaken for a control.
             "QFrame#dialogCard { background: %9; border: 1px solid %4; border-radius: 2px; }"
             // A DIALOG HEADER IS A TITLE AREA, NOT A PANEL: no face, no rim, so the prompt and its
             // sentence read as the top of the dialog instead of a box sitting inside it. Content cards
             // keep `dialogCard`; only the strip carrying the title and the ✕ is this.
             "QFrame#dialogHeaderStrip { background: transparent; border: none; }"

             // THE CLICKABLE CHOICE CARD in the Open modal — the ONLY `openCard` left, now that every
             // passive header is a `dialogCard`. This one IS a button, so it keeps its hover lift.
             "QFrame#openCard { background: %9; border: 1px solid %4;"
             " border-radius: 3px; padding: 0px; }"
             "QFrame#openCard:hover { background: %6; border: 1px solid %8; }"
             "QFrame#openCard:focus { border: 1px solid %8; }"

             // Tables in modals.
             "QTableWidget { background: %3; border: 1px solid %4; border-radius: 3px;"
             " gridline-color: %4; selection-background-color: %6; color: %2; }"
             "QTableWidget::item { padding: 6px 10px; border-bottom: 1px solid %4; color: %2; }"
             "QTableWidget::item:selected { background: %9; color: %2; }"
             "QHeaderView::section { background: %1; color: %7; border: none; border-bottom: 1px solid %4;"
             " border-right: 1px solid %4; padding: 7px 10px; font-weight: bold; font-size: " AKSEQ_QSS_PX_11 "; }"

             // Lists in modals.
             "QListWidget { background: %3; border: 1px solid %4; border-radius: 3px; color: %2; }"
             "QListWidget::item { padding: 6px 10px; border-bottom: 1px solid rgba(255,255,255,0.03); color: %2; }"
             "QListWidget::item:selected { background: %6; color: #ffffff; }"
             "QListWidget::item:hover { background: %9; }"

             // Scroll areas.
             "QScrollArea { background: transparent; border: none; }"
             "QScrollArea > QWidget > QWidget { background: transparent; }"

             // Tabs in modals.
             "QTabWidget::pane { background: %9; border: 1px solid %4; border-radius: 3px; padding: 8px; }"
             "QTabBar::tab { background: %3; color: %7; border: 1px solid %4; border-top-left-radius: 2px;"
             " border-top-right-radius: 2px; padding: 6px 16px; font-weight: bold; font-size: " AKSEQ_QSS_PX_11 "; margin-right: 2px; }"
             "QTabBar::tab:selected { background: %9; color: %2; border-bottom: 1px solid %9; }"
             "QTabBar::tab:hover { background: %6; }"

             // Checkboxes in modals.
             "QCheckBox { color: %2; font-size: " AKSEQ_QSS_PX_12 "; spacing: 8px; }"
             "QCheckBox::indicator { width: 15px; height: 15px; border: 1px solid %4; border-radius: 2px; background: %3; }"
             "QCheckBox::indicator:checked { background: %8; border-color: %8; }")
      .arg(panelBg.name(), textPrimary.name(), paneBg.name(), border.name(), controlBg.name(),
           controlBgHover.name(), textDim.name(), accent.name(), panelAltBg.name(), accentHover.name())
      .arg(textFaint.name());
}

}  // namespace akseq::ui
