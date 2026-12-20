#include "theme.h"

#include "akseq/edit/effect_lanes.h"
#include "akseq/view/piano_roll.h"

#include <QFile>
#include <QFontDatabase>
#include <QGuiApplication>
#include <array>
#include <utility>

namespace akseq::ui {

namespace {

void ensureBundledFontsRegistered() {
  if (QGuiApplication::instance() == nullptr) return;
  static bool registered = false;
  if (registered) return;
  registered = true;
  static constexpr const char* kFontResources[] = {
      ":/fonts/Inter-Regular.ttf",
      ":/fonts/Inter-SemiBold.ttf",
      ":/fonts/JetBrainsMono-Regular.ttf",
      ":/fonts/JetBrainsMono-Bold.ttf",
      ":/fonts/NotoMusic-Regular.ttf",
  };
  for (const char* path : kFontResources) {
    const QString resourcePath = QString::fromLatin1(path);
    if (QFile::exists(resourcePath)) {
      (void)QFontDatabase::addApplicationFont(resourcePath);
    }
  }
}

QString defaultUiFontFamily() {
  ensureBundledFontsRegistered();
  const QString bundled = QStringLiteral("Inter");
  if (QGuiApplication::instance() != nullptr && QFontDatabase::hasFamily(bundled)) {
    return bundled;
  }
  if (QGuiApplication::instance() != nullptr) {
    return QFontDatabase::systemFont(QFontDatabase::GeneralFont).family();
  }
  return bundled;
}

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
  ensureBundledFontsRegistered();
  QFont f(uiFontFamily.isEmpty() ? defaultUiFontFamily() : uiFontFamily);
  f.setPointSizeF(qMax(6.0, 9.0 + pointSizeDelta));
  if (bold) f.setWeight(QFont::DemiBold);
  return f;
}

QFont Theme::monoFont() {
  // Bundled JetBrains Mono (SIL OFL 1.1) so the MML document, Tracker grid and Hex viewer have
  // identical character cell metrics across Windows, macOS and Linux. Falls back to the system
  // fixed face if a test target links without the font resource bundle.
  ensureBundledFontsRegistered();
  const QString bundledMono = QStringLiteral("JetBrains Mono");
  QFont f = (QGuiApplication::instance() != nullptr && QFontDatabase::hasFamily(bundledMono))
                ? QFont(bundledMono)
                : QFontDatabase::systemFont(QFontDatabase::FixedFont);
  f.setStyleHint(QFont::Monospace);
  f.setFixedPitch(true);
  f.setPointSizeF(9.5);
  return f;
}

Theme Theme::dark() {
  Theme t;
  t.uiFontFamily = defaultUiFontFamily();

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
  t.itemHairline = QColor(255, 255, 255, 10);  // the list-row hairline the item stylesheets used inline

  t.textPrimary = rgb(kTextPrimary);
  t.textDim = rgb(kTextDim);
  t.textFaint = rgb(kTextFaint);
  t.textOnAccent = QColor(255, 255, 255);

  t.accent = QColor(88, 148, 232);
  t.accentHover = QColor(116, 174, 250);
  // THE SELECTED RAIL TAB'S GLYPH IS PURE WHITE (the user, 2026-10-26: "change the active SVG to pure white
  // when that tab is in view, the blue washes out the grey"). The rail's only state indicator is the glyph's
  // colour, and accentHover is a blue-grey that sits too close to the rail background for a 21px grey-stroked
  // glyph to read as selected. White is the brightest thing on the rail by a clear margin; the accent blue is
  // still used for text and selection fills everywhere else.
  t.railIconActive = QColor(255, 255, 255);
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

  // The painted tool cursors (see theme.h). Byte-identical to the literals they replace so the pixels do
  // not move; the point is that the cursor ink is a palette decision now.
  t.cursorOutline = QColor(0, 0, 0);
  t.cursorBladeCore = QColor(255, 255, 255);
  t.cursorHandleHighlight = QColor(220, 220, 220);
  t.cursorPivot = QColor(255, 200, 50);
  t.cursorPencilTip = QColor(25, 25, 25);
  t.cursorPencilWood = QColor(225, 185, 135);
  t.cursorPencilBody = QColor(245, 195, 35);
  t.cursorPencilBodyEdge = QColor(50, 40, 10);
  t.cursorPencilFerrule = QColor(180, 185, 190);
  t.cursorPencilFerruleEdge = QColor(70, 75, 80);
  t.cursorPencilEraser = QColor(240, 110, 130);
  t.cursorPencilEraserEdge = QColor(80, 20, 30);
  t.cursorStopSign = QColor(220, 45, 45);
  t.cursorStopSignFill = QColor(220, 45, 45, 40);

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
  // Colours come from this Theme and nowhere else. They are NAMED TOKENS (`@panel`, `@text`, ...) rather
  // than `%1`-style placeholders; the last paragraph of this comment records the screenshot that made that
  // a requirement.
  //
  // THE BLACK FILLED PANES THIS SHEET NOW PREVENTS (the user, 2026-10-24: "go through every modal and look
  // for black filled panes. Remove the black colour ... there are black boxes in the export and black
  // backgrounds behind text in check boxes ... yes Preferences is also a big one").
  //
  // Two different causes, both fixed here rather than one modal at a time:
  //
  //   * FALL-THROUGH. MainWindow::applyTheme sets `QMainWindow, QWidget { background: @window; }` on the
  //     shell, and a dialog is its child, so every widget inside a modal that this sheet did not name was
  //     filled with `windowBg` (#0e1015, the near-black the user calls black). That is what painted the
  //     Preferences page, the Export format strip, the Modulation dialog's row containers and every
  //     checkbox's own rectangle. The first rule below gives every widget in a modal NO background, so the
  //     dialog's own surface shows through; the rules after it then hand back only the surfaces a modal
  //     needs.
  //   * THIS SHEET'S OWN SURFACES. Inputs, lists, tables, tabs and the checkbox indicator used `paneBg`
  //     (#13161d) as a fill, which is the second near-black. They are now `controlBg` (a control's face)
  //     or `panelAltBg` (a content surface) - never a near-black surface.
  //
  // ORDER IS LOAD-BEARING. Qt merges equal-specificity declarations in source order, the last one winning,
  // so the catch-all MUST stay first: each later `QPushButton`/`QLineEdit`/... rule overrides it. A
  // descendant selector such as `QDialog QWidget` would outrank those plain type selectors and strip the
  // controls' faces - which is exactly the trap this paragraph exists to stop the next editor walking into.
  //
  // NAMED TOKENS, NOT `%1`, AND THAT IS A DEFECT FIX. The first version of this round kept `.arg(...)`
  // placeholders and got the Preferences/Export tab pages painted SOLID ACCENT BLUE: one token in the middle
  // (`paneBg`) stopped being used, so every later `%N` slid one slot and `%9` - meant to be the card surface
  // - received accent #5894e8. QString's multi-argument arg() replaces the lowest-numbered placeholder on
  // each pass, so an unused token silently renumbers everything after it, with no compile error and a
  // plausible-looking colour. Named tokens cannot shift under each other, and a misspelt one leaves a
  // visible `@token` in the sheet instead of a wrong colour. The replacement loop below is longest-token-first
  // so that `@text` cannot eat the prefix of `@textDim`, and `@panel` is replaced before `@panelAlt`.
  QString sheet = QStringLiteral(
             "QWidget { background: transparent; }"
             "QDialog { background: @panel; color: @text; border: 1px solid @border; border-radius: 6px; }"

             // ---- text and labels (transparent: only the card or dialog behind them carries a surface) ----
             "QLabel { background: transparent; color: @text; border: none; }"
             "QLabel#dialogNote { color: @textDim; font-size: " AKSEQ_QSS_PX_11 "; }"
             // The About modal's expandable story pane: a read-only text browser that must disappear
             // into the card it scrolls inside, not draw its own surface over it.
             "QTextBrowser#aboutStory { background: transparent; color: @text; border: none; }"
             "QLabel#dialogHeaderTitle { font-weight: bold; font-size: " AKSEQ_QSS_PX_14 "; color: @text; }"
             "QLabel#openPrompt { font-weight: bold; font-size: " AKSEQ_QSS_PX_14 "; color: @text; }"
             "QLabel#openCardTitle { font-weight: bold; font-size: " AKSEQ_QSS_PX_13 "; color: @text; }"
             "QLabel#openCardDesc { font-size: " AKSEQ_QSS_PX_11 "; color: @textDim; }"
             "QLabel#openCardPlatformLabel { background: transparent; border: none; font-size: " AKSEQ_QSS_PX_14 "; font-weight: bold; color: @accent; }"
             "QLabel#openCardBadge { background: @panel; border: 1px solid @border; border-radius: 4px;"
             " padding: 2px 7px; font-weight: bold; font-size: " AKSEQ_QSS_PX_10 "; color: @accent; }"
             "QLabel#openCardArrow { font-size: " AKSEQ_QSS_PX_14 "; font-weight: bold; color: @textDim; }"
             "QFrame#openCard:hover QLabel#openCardArrow { color: @accentHover; }"
             "QPushButton#modalCloseButton, QPushButton#songListDriverInfo { background: transparent; border: none; color: @textDim; font-size: " AKSEQ_QSS_PX_13 "; font-weight: bold; padding: 0px; border-radius: 4px; }"
             "QPushButton#modalCloseButton:hover, QPushButton#songListDriverInfo:hover { background: @controlHover; color: #ffffff; }"

             // ---- popups ----
             // The effect rack's tab context menu is built with this same sheet, and a QMenu is a QWidget:
             // without these rules the catch-all above would make the popup itself transparent.
             "QMenu { background: @panel; color: @text; border: 1px solid @border; padding: 4px; }"
             "QMenu::item { background: transparent; padding: 4px 22px 4px 18px; }"
             "QMenu::item:selected { background: @accent; color: #ffffff; }"
             "QMenu::item:disabled { color: @textFaint; }"
             "QMenu::separator { height: 1px; background: @border; margin: 4px 6px; }"

             // ---- inputs: the CONTROL surface, never a near-black well ----
             "QLineEdit, QComboBox { background: @control; color: @text; border: 1px solid @border; border-radius: 4px;"
             " padding: 4px 8px; selection-background-color: @accent; min-height: 22px; }"
             "QSpinBox, QDoubleSpinBox { background: @control; color: @text; border: 1px solid @border; border-radius: 4px;"
             " padding: 1px 4px; selection-background-color: @accent; min-height: 22px; }"
             "QSpinBox QLineEdit, QDoubleSpinBox QLineEdit { background: transparent; border: none; padding: 0px; margin: 0px;"
             " min-height: 0px; color: @text; selection-background-color: @accent; selection-color: #ffffff; }"
             "QSpinBox:focus, QDoubleSpinBox:focus, QLineEdit:focus, QComboBox:focus { border: 1px solid @accent; }"
             // A DISABLED INPUT MUST LOOK DISABLED. Without a :disabled rule a turned-off combo keeps the
             // enabled text ink and control plate, so a deliberately inert row (the MIDI import modal's
             // "the file has none" rows are the measured case) reads as a dropdown that ignores clicks
             // (the user, 2026-11-04: "these dropdowns don't seem to be responding"). Same treatment as
             // the sibling QPushButton/QCheckBox/QMenu disabled rules: faint ink, the field keeps its
             // plate so the row still reads as a control with a tooltip rather than vanishing.
             "QComboBox:disabled, QLineEdit:disabled, QSpinBox:disabled, QDoubleSpinBox:disabled { color: @textFaint; }"
             // THE STEPPER AND DROP-DOWN BOXES ARE DELIBERATELY NOT STYLED HERE. Qt's stylesheet engine
             // (qstylesheetstyle.cpp, CC_SpinBox/CC_ComboBox) draws a styled sub-control box ITSELF and then
             // draws the arrow from the `::up-arrow`/`::down-arrow` rule's `image` - once the box has a
             // background or border, the base style is never asked for the glyph, so styling the box without
             // shipping arrow image assets produced two blank tabs and a combo box with no drop-down arrow.
             // Left unstyled, `QWindowsStyle` draws the whole button, and it takes its palette from this very
             // rule (`configurePalette(ButtonText, Button)`), so the plate is the field's control surface and
             // the glyph is the field's text ink. That is the only arrangement that gives a visible arrow
             // without an image file, and images are outside the theme's one-source-of-colour rule.
             "QComboBox QAbstractItemView { background: @panelAlt; color: @text; border: 1px solid @border;"
             " selection-background-color: @accent; selection-color: #ffffff; padding: 4px; outline: none; }"

             // ---- buttons and dialog actions ----
             "QPushButton { background: @control; color: @text; border: 1px solid @border;"
             " border-radius: 4px; padding: 5px 16px; min-height: 22px; font-weight: 600; font-size: " AKSEQ_QSS_PX_12 "; }"
             "QPushButton:hover { background: @controlHover; border-color: @accent; color: #ffffff; }"
             "QPushButton:pressed { background: @panelAlt; }"
             // A DISABLED BUTTON IS A QUIET CONTROL, not a black hole: the dialog's own surface with faint
             // ink, so the Preferences > VST "Install" button (disabled while its switch is off) cannot read
             // as a filled black box.
             "QPushButton:disabled { background: @panel; color: @textFaint; border-color: @border; }"
             "QPushButton:default, QPushButton#primaryButton { background: @accent; color: #ffffff; border: 1px solid @accent; }"
             "QPushButton:default:hover, QPushButton#primaryButton:hover { background: @accentHover; border-color: @accentHover; }"

             // ---- cards and headers ----
             // A PASSIVE CARD — a dialog's header strip. No hover state at all, so a pane the user can
             // only read cannot be mistaken for a control.
             "QFrame#dialogCard { background: @panelAlt; border: 1px solid @border; border-radius: 4px; }"
             // A DIALOG HEADER IS A TITLE AREA, NOT A PANEL: no face, no rim, so the prompt and its
             // sentence read as the top of the dialog instead of a box sitting inside it. Content cards
             // keep `dialogCard`; only the strip carrying the title and the ✕ is this.
             "QFrame#dialogHeaderStrip { background: transparent; border: none; }"
             // THE CLICKABLE CHOICE CARD in the Open modal — the ONLY `openCard` left, now that every
             // passive header is a `dialogCard`. This one IS a button, so it keeps its hover lift.
             "QFrame#openCard { background: @panelAlt; border: 1px solid @border;"
             " border-radius: 5px; padding: 0px; }"
             "QFrame#openCard:hover { background: @controlHover; border: 1px solid @accent; }"
             "QFrame#openCard:focus { border: 1px solid @accent; }"

             // ---- content surfaces: tables and lists are CARDS, so they take panelAlt ----
             "QTableWidget { background: @panelAlt; border: 1px solid @border; border-radius: 5px;"
             " gridline-color: @border; selection-background-color: @controlHover; color: @text; }"
             "QTableWidget::item { padding: 6px 10px; border-bottom: 1px solid @border; color: @text; }"
             "QTableWidget::item:selected { background: @controlHover; color: @text; }"
             "QHeaderView::section { background: @panel; color: @textDim; border: none; border-bottom: 1px solid @border;"
             " border-right: 1px solid @border; padding: 7px 10px; font-weight: bold; font-size: " AKSEQ_QSS_PX_11 "; }"
             "QListWidget { background: @panelAlt; border: 1px solid @border; border-radius: 5px; color: @text; }"
             "QListWidget::item { padding: 6px 10px; border-bottom: 1px solid rgba(255,255,255,0.03); color: @text; }"
             "QListWidget::item:hover { background: @control; }"
             "QListWidget::item:selected { background: @controlHover; color: #ffffff; }"

             // ---- scroll areas and their bars ----
             "QScrollArea { background: transparent; border: none; }"
             "QScrollArea > QWidget > QWidget { background: transparent; }"
             // The shell's bars use paneBg for the track, which is a near-black strip inside a modal. A
             // dialog's track is a card surface, its handle a control.
             "QScrollBar:vertical { background: @panelAlt; width: 14px; margin: 14px 0 14px 0; border: none; }"
             "QScrollBar:horizontal { background: @panelAlt; height: 14px; margin: 0 14px 0 14px; border: none; }"
             "QScrollBar::handle:vertical { background: @controlHover; border-radius: 4px; min-height: 20px; }"
             "QScrollBar::handle:horizontal { background: @controlHover; border-radius: 4px; min-width: 20px; }"
             "QScrollBar:vertical:hover QScrollBar::handle:vertical, QScrollBar:horizontal:hover QScrollBar::handle:horizontal { background: #556885; }"
             "QScrollBar::handle:vertical:hover, QScrollBar::handle:horizontal:hover { background: qlineargradient(x1:0, y1:0, x2:1, y2:1, stop:0 #a6f2ff, stop:0.4 #62d0fa, stop:1 #2a94de); border: 1px solid #c8f5ff; }"
             "QScrollBar::handle:vertical:pressed, QScrollBar::handle:horizontal:pressed { background: #3bb3eb; border: 1px solid #ffffff; }"
             "QScrollBar::sub-line:vertical { subcontrol-position: top; subcontrol-origin: margin; height: 14px; width: 14px; background: @control; border: 1px solid @border; border-radius: 4px; }"
             "QScrollBar::sub-line:vertical:hover { background: qlineargradient(x1:0, y1:0, x2:1, y2:1, stop:0 #a6f2ff, stop:0.4 #62d0fa, stop:1 #2a94de); border: 1px solid #c8f5ff; }"
             "QScrollBar::sub-line:vertical:pressed { background: #3bb3eb; border: 1px solid #ffffff; }"
             "QScrollBar::add-line:vertical { subcontrol-position: bottom; subcontrol-origin: margin; height: 14px; width: 14px; background: @control; border: 1px solid @border; border-radius: 4px; }"
             "QScrollBar::add-line:vertical:hover { background: qlineargradient(x1:0, y1:0, x2:1, y2:1, stop:0 #a6f2ff, stop:0.4 #62d0fa, stop:1 #2a94de); border: 1px solid #c8f5ff; }"
             "QScrollBar::add-line:vertical:pressed { background: #3bb3eb; border: 1px solid #ffffff; }"
             "QScrollBar::up-arrow:vertical { image: url(:/icons/arrow.up.svg); width: 8px; height: 8px; }"
             "QScrollBar::up-arrow:vertical:hover { image: url(:/icons/arrow.up.hover.svg); width: 9px; height: 9px; }"
             "QScrollBar::down-arrow:vertical { image: url(:/icons/arrow.down.svg); width: 8px; height: 8px; }"
             "QScrollBar::down-arrow:vertical:hover { image: url(:/icons/arrow.down.hover.svg); width: 9px; height: 9px; }"
             "QScrollBar::sub-line:horizontal { subcontrol-position: left; subcontrol-origin: margin; width: 14px; height: 14px; background: @control; border: 1px solid @border; border-radius: 4px; }"
             "QScrollBar::sub-line:horizontal:hover { background: qlineargradient(x1:0, y1:0, x2:1, y2:1, stop:0 #a6f2ff, stop:0.4 #62d0fa, stop:1 #2a94de); border: 1px solid #c8f5ff; }"
             "QScrollBar::sub-line:horizontal:pressed { background: #3bb3eb; border: 1px solid #ffffff; }"
             "QScrollBar::add-line:horizontal { subcontrol-position: right; subcontrol-origin: margin; width: 14px; height: 14px; background: @control; border: 1px solid @border; border-radius: 4px; }"
             "QScrollBar::add-line:horizontal:hover { background: qlineargradient(x1:0, y1:0, x2:1, y2:1, stop:0 #a6f2ff, stop:0.4 #62d0fa, stop:1 #2a94de); border: 1px solid #c8f5ff; }"
             "QScrollBar::add-line:horizontal:pressed { background: #3bb3eb; border: 1px solid #ffffff; }"
             "QScrollBar::left-arrow:horizontal { image: url(:/icons/arrow.left.svg); width: 8px; height: 8px; }"
             "QScrollBar::left-arrow:horizontal:hover { image: url(:/icons/arrow.left.hover.svg); width: 9px; height: 9px; }"
             "QScrollBar::right-arrow:horizontal { image: url(:/icons/arrow.right.svg); width: 8px; height: 8px; }"
             "QScrollBar::right-arrow:horizontal:hover { image: url(:/icons/arrow.right.hover.svg); width: 9px; height: 9px; }"
             "QScrollBar::add-page, QScrollBar::sub-page { background: transparent; }"

             // ---- tabs ----
             // THE PAGE IS THE POINT: the tab widget's page widgets are ordinary QWidgets, so before the
             // catch-all above they were filled with the shell's windowBg - the black Export strip and the
             // black Preferences pane. The stack rule gives the surface explicitly, and the page rule styles
             // the page widgets themselves (a direct child of the stack only, so no control inside a page is
             // reached) with the same card surface. Belt and braces on purpose: a page that failed to be
             // found by one selector must not fall back to the shell's windowBg.
             "QTabWidget::pane { background: @panelAlt; border: 1px solid @border; border-radius: 5px; padding: 8px; }"
             "QTabWidget > QStackedWidget { background: @panelAlt; }"
             "QDialog QTabWidget > QStackedWidget > QWidget { background: @panelAlt; }"
             "QTabBar::tab { background: @panel; color: @textDim; border: 1px solid @border; border-top-left-radius: 4px;"
             " border-top-right-radius: 4px; padding: 6px 16px; font-weight: bold; font-size: " AKSEQ_QSS_PX_11 "; margin-right: 2px; }"
             "QTabBar::tab:selected { background: @panelAlt; color: @text; border-bottom: 1px solid @panelAlt; }"
             "QTabBar::tab:hover { background: @controlHover; }"

             // ---- checkboxes ----
             // The ROW is transparent (no black rectangle behind the words) and the INDICATOR is a control
             // face that turns accent when checked - it used to be a near-black square, the other half of
             // the user's "black backgrounds behind text in check boxes".
             "QCheckBox { background: transparent; color: @text; font-size: " AKSEQ_QSS_PX_12 "; spacing: 8px; }"
             "QCheckBox:disabled { color: @textFaint; }"
             "QCheckBox::indicator { width: 15px; height: 15px; border: 1px solid @border; border-radius: 4px;"
             " background: @control; }"
             "QCheckBox::indicator:hover { border-color: @accent; }"
             "QCheckBox::indicator:checked { background: @accent; border-color: @accent; }"
             "QCheckBox::indicator:checked:hover { background: @accentHover; border-color: @accentHover; }"

             // ---- loading progress bar ----
             "QProgressBar { background: @control; color: @text; border: 1px solid @border; border-radius: 4px; "
             "text-align: center; min-height: 12px; max-height: 14px; }"
             "QProgressBar::chunk { background: @accent; border-radius: 3px; }");

  // THE REPLACEMENT TABLE, longest token first. `@text` is a prefix of `@textDim`/`@textFaint`, `@panel` of
  // `@panelAlt`, `@control` of `@controlHover`, `@accent` of `@accentHover` and `@pane` of `@panel`, so
  // replacing a short token before its longer siblings would corrupt the longer one (`#20252fAlt`). Keep
  // this order if a token is ever added.
  const std::pair<const char*, QString> tokens[] = {
      {"@controlHover", controlBgHover.name()}, {"@accentHover", accentHover.name()},
      {"@textFaint", textFaint.name()},         {"@textDim", textDim.name()},
      {"@panelAlt", panelAltBg.name()},         {"@panel", panelBg.name()},
      {"@control", controlBg.name()},           {"@accent", accent.name()},
      {"@border", border.name()},               {"@text", textPrimary.name()},
      {"@pane", paneBg.name()},
  };
  for (const auto& [token, value] : tokens) sheet.replace(QLatin1String(token), value);
  return sheet;
}

}  // namespace akseq::ui
