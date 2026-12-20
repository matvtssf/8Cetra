// The Qt theme: ONE place where colour and metric tokens live.
//
// WHY THIS FILE EXISTS. The Win32 shell this replaces accumulated 190 distinct `RGB(...)` literals
// across 324 call sites, with no name for any of them. That is what "messy" meant, and no toolkit
// fixes it — only a palette does. Porting rule (docs/16 §16.6): a paint routine may not contain a
// colour literal. Everything it draws comes from here.

#pragma once

#include <QColor>
#include <QFont>
#include <QString>

#include <cstdint>

// AUDIT UI-25: THE QSS FONT SIZES, IN ONE PLACE.
//
// These are CSS pixels inside stylesheet text, not QFont point sizes (those come from Theme::uiFont). They
// used to be 60 literal `font-size: Npx` values across seven UI files, so a size change meant grepping and
// hoping. C++ can concatenate only string literals, not constexpr values, so the tokens are macros; every
// stylesheet now reads `font-size: " AKSEQ_QSS_PX_11` and the number comes from here.
#define AKSEQ_QSS_PX_8 "8px"
#define AKSEQ_QSS_PX_10 "10px"
#define AKSEQ_QSS_PX_11 "11px"
#define AKSEQ_QSS_PX_12 "12px"
#define AKSEQ_QSS_PX_13 "13px"
#define AKSEQ_QSS_PX_14 "14px"
#define AKSEQ_QSS_PX_15 "15px"
#define AKSEQ_QSS_PX_16 "16px"
#define AKSEQ_QSS_PX_20 "20px"
#define AKSEQ_QSS_PX_22 "22px"

namespace akseq::edit {
enum class EffectKind : std::uint8_t;
}

namespace akseq::ui {

// A metric scale, so spacing is a decision rather than an accident. Values are device-independent
// pixels: Qt applies the display scale factor, which is something GDI could not do at all.
namespace metrics {
constexpr int kRowHeight = 22;
constexpr int kRowHeightCompact = 18;
constexpr int kToolbarHeight = 40;
// The ribbon's height. It was 34, sized when the transport was a row of icon buttons and a few short labels.
// The transport data pane is now a bordered panel holding four lines plus two editable fields, and it needs
// 78px — so in a 60px ribbon its bottom edge was cut off, which is what the user saw: "the bottom of the
// position data pane is getting clipped."
//
// MEASURED, NOT DERIVED. The pane GROWS to fill the space it is offered, so raising the ribbon raises the pane
// and the clip persists — a feedback loop, and trying to compute the right number from `kTitleHeight` walked
// straight into it (52 gave a 104px pane in a 104px ribbon; the pane always takes everything, and the overflow
// is what is left over after the row's other needs). What is known and stable is the pane's CONTENT height:
// 78px, from `--report`. 44 makes the header 26 + 44 = 70 and leaves the row ~78px after its margins, which is
// clearance, plus 4px so the bottom rim is not touching the boundary.
//
// 48 still clipped, reported from the sequencer view: the data pane's bottom rim sat on the ribbon's edge. 52
// gives the row four more pixels of clearance — the padding the user asked for — without recomputing anything
// from the pane, which is the trap the paragraph above records.
// 64 SINCE THE METRONOME BUTTON (the user, 2026-10-24: "it needs to be a taller button than that, give it twice the
// height please"). The tempo column now stacks three things — the tempo field, the metre and a 28px metronome — which
// needs 58px of pane content plus the pane's margins, and the pane grows with the ribbon, so the ribbon is what had to
// move. The transport and file buttons are CAPPED at their old height (see TransportButton), so the extra 12px goes to
// the panes and the buttons do not grow with them.
constexpr int kRibbonHeight = 64;
constexpr int kTitleHeight = 26;
constexpr int kHeaderTopPad = 4;
constexpr int kHeaderBottomPad = 8;
constexpr int kHeaderDividerHeight = 1;
constexpr int kHeaderHeight =
    kTitleHeight + kRibbonHeight + kHeaderTopPad + kHeaderBottomPad + kHeaderDividerHeight;
// The frameless window's top strip: the menu bar plus the drag area beside it. This REPLACES the OS caption,
// so it is the only thing that carries "move the window" — see `DragBar` in shell.cpp.
constexpr int kMenuBarHeight = 24;
constexpr int kStatusHeight = 24;
// The sidebar is the icon rail plus its content column, and the transport ribbon reserves this so
// the ribbon lines up with the body. Win32's 268 was a single flat tab strip; the rail costs 46px on
// top of it. 210 rather than 268 because at 200% display scaling the whole window is only ~875
// logical pixels wide — the fixture names still fit, and the extra 58px is worth more to the panes.
constexpr int kRailWidth = 48;
constexpr int kRailIconSize = 21;
constexpr int kSidebarWidth = kRailWidth + 210;
constexpr int kAxisWidth = 56;
constexpr int kArrangementRulerHeight = 22;
constexpr int kNotationRulerHeight = 16;
constexpr int kScrollBarThickness = 14;
constexpr int kDividerThickness = 6;
constexpr int kPad = 8;
constexpr int kPadSmall = 4;
// Corner rounding. The user, 2026-11-11: "take all rounded squares and round them just by a bit more;
// everything's just a little too squared." Every chrome corner is 2px larger than it was (these two
// tokens were 2/2, and every literal in the QSS and in the painted chrome moved by the same 2px), so the
// whole product rounds by one step rather than the user having to name each widget.
constexpr int kRadius = 4;
constexpr int kRadiusSmall = 4;
constexpr int kMinPaneHeight = 90;
}  // namespace metrics

// The palette. A DAW reads as "professional" mostly because its darks are few, consistent, and
// ordered — not because it has more colours. Depth comes from a small number of surface levels,
// each one step lighter than the one behind it.
struct Theme {
  // surfaces, darkest first
  QColor windowBg;      // the outermost shell
  QColor paneBg;        // an arrangement or notation body
  QColor panelBg;       // a raised panel
  QColor panelAltBg;    // a panel on a panel, or a row stripe
  QColor headerBg;      // title strip and transport ribbon
  QColor sidebarBg;
  QColor gridLine;      // faint bar lines
  QColor gridLineStrong;
  QColor rowLine;       // octave / beat rows

  // edges
  QColor border;        // the standard 1px separator
  QColor borderStrong;  // a focused or raised edge
  QColor itemHairline;  // the faint separator between rows inside a pane's list (carries alpha)

  // text
  QColor textPrimary;
  QColor textDim;
  QColor textFaint;
  // Text drawn ON an accent/selection fill. Added so the stylesheets that used to spell `#ffffff` can
  // interpolate a token instead (audit UI-10 / the "one Theme, no colour literals" rule).
  QColor textOnAccent;

  // interaction
  QColor accent;        // selection, the active tab, the playhead when idle
  QColor accentHover;
  // The rail glyph of the SELECTED tab. Pure white, not accentHover: at 21px the accent blue sat too close
  // to the rail's own blue-grey surface and the grey glyphs washed out (the user, 2026-10-26: "change the
  // active SVG to pure white when that tab is in view, the blue washes out the grey").
  QColor railIconActive;
  QColor playhead;      // deliberately hotter than accent: it must win against notes and grid
  QColor selection;
  QColor warning;
  QColor muted;         // a muted track
  QColor soloed;        // a soloed track

  // -------------------------------------------------------------------------------------------
  // THE HEX VIEWER'S ROLE COLOURS (docs/89). One colour per `hexdoc::ByteRole`, so the grid's byte colours
  // and the explanation pane cannot disagree about what a colour MEANS: an opcode byte is `hexOpcode` there
  // and here. Kept in the Theme rather than in the paint code because the project's rule is one palette with
  // no colour literals outside theme.cpp — the same rule the effect lanes and the VU limits follow.
  //
  // The choices are about legibility at the grid's 9.5pt fixed face on `paneBg`, and about separating the
  // three things a reader is looking for: CODE (blue/purple), MUSIC (warm yellow opcodes with green operands),
  // and DATA (desaturated greys/teals that stay quiet under the other two).
  QColor hexOffset;     // the offset/address column
  QColor hexAscii;      // the ASCII column
  QColor hexHeader;     // a sequence/container header field, or a pointer table
  QColor hexContainer;  // PSF container header, tags and payload
  QColor hexOpcode;     // an event's opcode byte (including a note/tie/rest byte)
  QColor hexOperand;    // an event's operand byte
  QColor hexUnmapped;   // inside a decoded frame but not reached by the decoder
  QColor hexRam;        // SPC ARAM with no better classification
  QColor hexDriver;     // driver code and driver tables
  QColor hexSample;     // sample data and the sample directory
  QColor hexDsp;        // the S-DSP register block
  QColor hexRom;        // a ROM's own header
  QColor hexRomData;    // ordinary ROM payload
  QColor hexLive;       // background of the bytes sounding at the playhead (carries alpha)
  QColor hexSelection;  // background of the clicked byte (carries alpha)
  QColor hexPanelBg;    // the explanation panel's background

  // -------------------------------------------------------------------------------------------
  // THE HARDWARE-LIMIT COLOURS (docs/87 §3). A song may be written for more than the SELECTED OUTPUT
  // TARGET can hold — 24 tracks against the S-NES's 8 voices, 487 KiB of samples against its 64 KiB of
  // ARAM — and the user's rule is that playback is unaffected while the surfaces say which numbers the
  // target cannot take: "we should tint the VU meters at the top, and the ARAM meter past hardware
  // limitations … the channel numbers from 9 to 24 should be red … anywhere between 60 to 64K would be
  // yellow."
  //
  // TWO FIELDS, ONE DEFINITION EACH, because four surfaces report the same two states: the VU strip's
  // channels 9-24, the transport's ARAM readout, the ARAM bar's rim, and the Songs tab's card. Painting
  // any of them with a literal is how "red" becomes two different reds, which is exactly the one-Theme
  // rule this header exists to keep.
  QColor danger;   // over the selected output target's hardware limit: RED
  QColor caution;  // close to a limit (the top 6.25% of the budget): YELLOW

  // controls
  QColor controlBg;
  QColor controlBgHover;
  QColor controlBgPressed;
  QColor scrollTrack;
  QColor scrollThumb;

  // transport buttons
  QColor transportPlay;
  QColor transportPlayHover;
  QColor transportStop;
  QColor transportStopHover;
  QColor transportLoop;
  QColor transportLoopHover;
  QColor transportReverb;
  QColor transportReverbHover;
  QColor transportReverbSolo;

  // -------------------------------------------------------------------------------------------
  // The effect lanes' per-kind colours, and the two modulation curve colours.
  //
  // THESE WERE THE LAST RGB LITERALS OUTSIDE THIS FILE, and they are here now because "one Theme, no
  // colour literals in paint code" is the design rule this shell exists to establish — a rule with
  // nineteen documented exceptions is not a rule. They are byte-identical to the Win32 values they
  // replaced, so moving them changes nothing on screen; what changes is that there is now one place to
  // change a colour.
  //
  // They are DERIVED, not invented: `effectKindColour` maps the core's `EffectKind` onto these, so a new
  // effect kind added to the core is a compile-time gap here rather than a silent fallback.
  enum class EffectSegmentType : std::uint8_t {
    Set,      // Static/set value (middle)
    FadeIn,   // Increasing ramp (light)
    FadeOut   // Decreasing ramp (dark)
  };

  QColor effectVolume;
  QColor effectVolumeFadeIn;
  QColor effectVolumeFadeOut;
  QColor effectPan;
  QColor effectPanFadeIn;
  QColor effectPanFadeOut;
  QColor effectVibrato;
  QColor effectVibratoFadeIn;
  QColor effectVibratoFadeOut;
  QColor effectTremolo;
  QColor effectTremoloFadeIn;
  QColor effectTremoloFadeOut;
  QColor effectReverb;
  QColor effectReverbFadeIn;
  QColor effectReverbFadeOut;
  // ADSR: a MUTED WARM-IVORY family. The eight envelope fields are numbers, not a hue the ear hears; the
  // low-saturation tone keeps the tab readable beside the saturated effect colours and reads as "envelope
  // paper" rather than as another modulation (the ADSR tab draws no curve, only typed nodes).
  QColor effectAdsr;
  QColor effectAdsrFadeIn;
  QColor effectAdsrFadeOut;
  QColor effectSampleOffset;
  QColor effectSampleOffsetFadeIn;
  QColor effectSampleOffsetFadeOut;
  QColor effectSlur;
  QColor effectSlurFadeIn;
  QColor effectSlurFadeOut;
  QColor effectLegato;
  QColor effectLegatoFadeIn;
  QColor effectLegatoFadeOut;
  QColor effectPitchWheel;
  QColor effectPitchWheelFadeIn;
  QColor effectPitchWheelFadeOut;
  QColor effectVelocity;
  QColor effectVelocityFadeIn;
  QColor effectVelocityFadeOut;
  // THE PAN LFO SHARES PAN'S COLOURS at the call site (its nodes are drawn through EffectKind::Pan); the
  // separate effectPanLfo tokens are gone with the tab that used to need them.
  QColor effectSustaining;
  QColor effectSustainingFadeIn;
  QColor effectSustainingFadeOut;
  QColor effectCrossfade;
  QColor effectCrossfadeFadeIn;
  QColor effectCrossfadeFadeOut;
  // PMOD: a lime/chartreuse family, the one bright hue no other effect owns - it must not be mistaken for
  // the purple pan family beside it in the rack, and the tab strip is the crowded surface this distinction
  // is for.
  QColor effectPitchMod;
  QColor effectPitchModFadeIn;
  QColor effectPitchModFadeOut;
  // Noise: a DESATURATED grey family, because noise is the one effect that has no pitch and therefore no
  // hue of its own. The faint OFF line reads clearly against the dark lane.
  QColor effectNoise;
  QColor effectNoiseFadeIn;
  QColor effectNoiseFadeOut;
  // THE VOLUME PAGE'S TYPED NODE COLOURS (docs/91). A volume sink node shares the Volume lane's green
  // because it IS that lane's own level; the expression sink needs its own hue on the same curve (the
  // curve is volume x expression, so both write it); a derived knot is the faint text colour because no
  // event is behind it. No colour literals in the paint code: these three names are the whole palette.
  QColor levelVolume;
  QColor levelExpression;
  QColor levelDerived;
  QColor effectUnknown;  // the fallback for a kind this build does not know
  QColor effectUnknownFadeIn;
  QColor effectUnknownFadeOut;

  // -------------------------------------------------------------------------------------------
  // THE PAINTED TOOL CURSORS (2026-11-03 audit). These were fourteen colour literals inside
  // `piano_roll_view.cpp`'s `make*Cursor()` functions — exactly what AGENTS.md §8's "one Theme, no colour
  // literals outside theme.cpp / theme.h" forbids. They live here so a theme can recolour the cursors and
  // the paint code holds no ink of its own. The values are byte-identical to the literals they replace, so
  // nothing on screen changes; what changes is where a cursor colour is decided.
  QColor cursorOutline;          // the black pen and fills of the painted tools
  QColor cursorBladeCore;        // the white core down the scissors' blades
  QColor cursorHandleHighlight;  // the grey inner ring of the scissors' finger loops
  QColor cursorPivot;            // the scissors' brass pivot screw
  QColor cursorPencilTip;        // the pencil's graphite tip
  QColor cursorPencilWood;       // the exposed wood cone
  QColor cursorPencilBody;       // the painted barrel
  QColor cursorPencilBodyEdge;   // the barrel's dark outline
  QColor cursorPencilFerrule;    // the metal band above the eraser
  QColor cursorPencilFerruleEdge;
  QColor cursorPencilEraser;
  QColor cursorPencilEraserEdge;
  QColor cursorStopSign;      // the red circle and slash
  QColor cursorStopSignFill;  // its translucent interior (carries alpha)

  [[nodiscard]] QColor effectColour(akseq::edit::EffectKind kind,
                                    EffectSegmentType type = EffectSegmentType::Set) const;

  // The keyboard's three surfaces. A piano key is not a control and does not follow controlBg: white keys
  // are near-white in every DAW, and the shadowed edge is what makes a black key read as raised.
  QColor keyWhite;
  QColor keyWhiteShadow;
  QColor keyWhiteAccent;
  QColor keyBlack;
  QColor keyBlackEdge;
  QColor keyBlackAccent;

  // The colour a track's notes are drawn in, indexed by track. Derived from the core's own
  // trackColour() hex strings so the Qt shell and the SVG renderer cannot disagree, but brightened
  // and unified in saturation here — the core's values were chosen for an SVG on white paper.
  QColor trackColour(int track) const;

  // -------------------------------------------------------------------------------------------
  // THE SLUR FIGURE. The user's request (2026-10-15): "slurring should display as notation overlapping
  // the previous note very quickly and all the notes should change colour."
  //
  // A slur is a statement about the VOICE, not about the timing — the voice is not re-attacked, it is
  // bent or carried into the next note — and three drivers in this tree say it three ways: FF7 with
  // `0xCC`/`0xCD` over pitched notes, FF6 with the `$E4`/`$E6` run that converts to exactly that pair,
  // and FF5 (which has no slur opcode at all) with the TIE. `NoteRect` carries all three as one figure
  // (see `akseq/view/piano_roll.h`), so one colour says it.
  //
  // DERIVED, not invented: the Win32 shell drew slur arcs in `RGB(236,196,120)`, recorded in docs/15 §7.
  // `slurCurve` is that value exactly, so the figure the user already knew is the figure they get; the
  // note fills are the same hue taken darker, because a note is an area and the arc is a 1px line.
  QColor slurNote;   // every note in the figure: the note bent FROM and the note bent INTO
  QColor slurHeld;   // the TIE continuation, drawn over the note's own span (FF5's slur form)
  QColor slurCurve;  // the arc from the note bent from to the note bent into

  // Slur indicator colors matched to the note's own track color:
  [[nodiscard]] QColor slurCurveColour(int track) const;
  [[nodiscard]] QColor slurNoteColour(int track) const;
  [[nodiscard]] QColor slurHeldColour(int track) const;

  // Colors grouped by active instrument (program) rather than track number:
  [[nodiscard]] QColor instrumentColour(int program) const;
  [[nodiscard]] QColor slurInstrumentColour(int program) const;
  [[nodiscard]] QColor slurHeldInstrumentColour(int program) const;

  QFont uiFont(int pointSizeDelta = 0, bool bold = false) const;
  // AUDIT UI-25: the MML pane's monospaced face and point size lived in mml_view.cpp. One Theme means one
  // place for the family and the size, even when the family is the OS's fixed font.
  [[nodiscard]] static QFont monoFont();
  QString uiFontFamily;

  // THE SHARED STYLESHEET FOR A MODAL DIALOG.
  //
  // Dialogs were the last unstyled surface: each one either set no stylesheet at all (so it came out in
  // Qt's defaults, light and inconsistent with the shell) or carried its own colour literals - the Open
  // modal used `#888` for its description text, which is a colour literal outside this file and the exact
  // thing the one-Theme rule forbids.
  //
  // Two defects this exists to prevent, both seen in a screenshot:
  //   * a BARE `QLabel` RULE WITH A BACKGROUND makes every label draw its own filled, bordered box, so a
  //     card's title and description each rendered as a separate framed element. Labels must be
  //     transparent; only the card carries a background.
  //   * a bare `QPushButton` rule styling child labels leaks borders into card buttons, so a card's inner
  //     labels came out with a 1px frame each. That is why the nested rules below are explicit.
  [[nodiscard]] QString dialogStyleSheet() const;

  // The one dark theme, built once. A light theme is a second factory, not a set of conditions
  // scattered through the paint code.
  static Theme dark();
};

}  // namespace akseq::ui
