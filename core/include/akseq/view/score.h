// Akao Sequencer — SCORE layout: staff notation for a decoded game sequence (docs/149).
//
// THE SAME DISCIPLINE AS `piano_roll.h`, FOR THE SAME REASON. Geometry and musical decisions are computed
// here, in portable code, and the Qt view only paints them. The piano roll's history is the argument: every
// defect in that pane that was not a paint bug was a LAYOUT bug, and a layout can be asserted headlessly
// while a screenshot only says "it looks wrong". The score is a much easier thing to get subtly wrong than a
// piano roll, so the split matters more here, not less.
//
// WHAT THIS FILE IS NOT. It is not an engraving engine. It is a readable transcription of what the sequence
// contains, with an explicit support matrix for the symbols it can and cannot justify (docs/149 §4). Three
// rules are load-bearing:
//
//   * A NOTE IS NOTATED ONCE. Counted `0xC8`/`0xC9` loops become repeat marks (the model timeline), not the
//     unrolled playback timeline — a page that typed the loop out twelve times is not the music, it is the
//     expansion. The playhead still runs the music timeline; the view maps between them.
//   * THE FILE'S WRITTEN SPAN IS THE NOTE'S LENGTH (`writtenTicksOfNote`, ties folded), not the driver's
//     two-tick cut. The piano roll paid for this one already ("notes stopping short before the next note
//     starts").
//   * AN APPROXIMATION SAYS SO. A span that the quantise grid cannot express becomes a piece marked
//     `unquantised` and the caller prints it. A meter the driver never declared is `meterAssumed`; a key
//     signature is only drawn when asked for. This is the same honesty rule as `NodeLaw` in the effect rack.
//
// EFFECTS ARE NOT DRAWN FROM OPCODES HERE. `score_effects.h` projects the canonical effect model
// (`effectLanes`/`effectNodes`/`modulationSpans`/`loopRegions`) into `ScoreAnnotation`s; this layout only
// places them. `$D8` means vibrato-on in FF4, vibrato-off in FF5, octave-down in FF6 and fine tuning in FF7
// (docs/77), so an opcode-driven painter would be wrong four ways at once.

#ifndef AKSEQ_VIEW_SCORE_H
#define AKSEQ_VIEW_SCORE_H

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "akseq/codec/akao/akao_seq.h"
#include "akseq/edit/effect_nodes.h"  // NodeLaw: the evidence badge every annotation carries

namespace akseq::view {

using codec::akao::Sequence;

// HOW THE PAGE IS SPLIT INTO PARTS — the header bar's `Group by` control.
enum class ScoreGrouping : std::uint8_t {
  Channel,     // one staff per Sequence::track (the user's first choice)
  Instrument,  // one staff per program/articulation in force; a program change splits a track
  Part,        // the caller's track mask, combined onto one staff (or a grand staff)
};

enum class ScoreClef : std::uint8_t { Treble, Bass, Grand, Percussion };
enum class ScoreClefPolicy : std::uint8_t { Auto, Treble, Bass, Grand };

// THE SYMBOLS THE PAGE CAN DRAW. This is the drawing vocabulary, not the Wikipedia list: every entry here
// has a data fact that can produce it (score_symbols.h carries the status of all the other symbols). The
// custom glyphs at the end are the documented "no standard notation exists" forms from docs/149 §5.7.
enum class ScoreSymbol : std::uint16_t {
  None = 0,
  // staff furniture
  TrebleClef,
  BassClef,
  PercussionClef,
  RepeatBarlineLeft,
  RepeatBarlineRight,
  FinalBarline,
  // noteheads and stems are painted from the duration, not from a glyph; these name the note value
  NoteWhole,
  NoteHalf,
  NoteQuarter,
  NoteEighth,
  NoteSixteenth,
  NoteThirtySecond,
  NoteSixtyFourth,
  // rests
  RestWhole,
  RestHalf,
  RestQuarter,
  RestEighth,
  RestSixteenth,
  RestThirtySecond,
  RestSixtyFourth,
  // pitch
  AccidentalSharp,
  AccidentalFlat,
  AccidentalNatural,
  AccidentalDoubleSharp,
  AccidentalDoubleFlat,
  // relationships
  Tie,
  Slur,
  Glissando,
  TremoloMarks,
  // directions
  DynamicP,
  DynamicMp,
  DynamicMf,
  DynamicF,
  HairpinCrescendo,
  HairpinDiminuendo,
  MetronomeMark,
  PedalDown,
  PedalUp,
  // THE CUSTOM PRODUCTION GLYPHS. A documented shape + a word, never a faked standard symbol.
  GlyphVibrato,
  GlyphTremolo,
  GlyphEcho,
  GlyphPan,
  GlyphAdsr,
  GlyphPitch,
  GlyphNoise,
  GlyphPitchMod,
  GlyphOverlay,
  GlyphTuning,
  GlyphSwitch,
  GlyphWarning,
  Count
};

// WHERE AN ANNOTATION IS DRAWN. The register taxonomy from docs/149 §5.2.
enum class ScoreAnnotationPlacement : std::uint8_t {
  AboveStaff,   // tempo, directions, dynamics placed above
  OnNote,       // a mark that belongs to the note itself (slide, accent)
  BelowStaff,   // dynamics, hairpins, pedal
  EffectStrip,  // the condensed production band under the staff
  SystemState,  // the header block for song-level state
  LegendOnly,   // named in the legend but drawn nowhere (a fact with no place)
};

enum class ScoreEffectScope : std::uint8_t { Track, Voice, Song };

// ONE PROJECTED EFFECT FACT. Produced by `score_effects.h` from the canonical model; placed by this layout;
// painted by the Qt view. `law` is the evidence badge (Measured/Inferred/Unmeasured) and `opcode` is the
// citation the inspector shows — it is deliberately NOT what decides the symbol.
struct ScoreAnnotation {
  std::uint8_t track = 0;
  edit::EffectKind laneKind = edit::EffectKind::Volume;
  edit::EffectNodeSink sink = edit::EffectNodeSink::Pan;
  ScoreSymbol glyph = ScoreSymbol::None;
  ScoreAnnotationPlacement placement = ScoreAnnotationPlacement::EffectStrip;
  ScoreEffectScope scope = ScoreEffectScope::Track;
  std::int32_t tick = 0;
  std::int32_t endTick = -1;  // -1 = a point event
  double value = 0.0;         // in `unit`
  const char* unit = "";
  edit::NodeLaw law = edit::NodeLaw::Measured;
  std::uint8_t opcode = 0;
  std::uint8_t raw[3] = {0, 0, 0};
  // A LOCALE KEY, never a word: the UI resolves it. `detailKey` is the one-line explanation the inspector
  // and the legend show; `textKey` is a short direction word where the symbol is a word ("vib.").
  const char* nameKey = "score.effect.other";
  const char* textKey = "";
  const char* detailKey = "";
  // SHORT UNTRANSLATED TEXT for a proper noun the catalog cannot own - an instrument name in a program-change
  // direction ("-> Strings"). Empty means "use the catalog keys". The UI prefers this when it is set.
  std::string text;
  // A raw citation, untranslated like the docs identifiers elsewhere ("docs/77 FF7 0xB4").
  std::string citation;
};

// ONE NOTATED NOTE PIECE. A note whose written span crosses a bar line or a value the grid cannot express is
// split into several pieces joined by ties — that is standard notation, not an error.
struct ScoreNote {
  std::int32_t tick = 0;
  int ticks = 0;
  int key = 0;         // sounding key (concert pitch)
  int writtenKey = 0;  // after spelling (same value; the accidental makes the written pitch)
  int staffStep = 0;   // diatonic step from C0=0, for vertical placement under the clef
  int accidental = 0;  // -2..+2, 0 = none needed
  // THE PRINTED VALUE. `denominator` 1=whole, 2=half, 4=quarter, 8=eighth, ...; `dots` 0..2.
  int denominator = 4;
  int dots = 0;
  bool triplet = false;
  bool unquantised = false;  // the grid could not express this span; the caller must say so
  bool tieToNext = false;    // a tie begins at the next piece
  bool tieFromPrev = false;  // this piece is the landing of a tie
  // the slur figure, from the same rule the player and the piano roll use
  bool inSlur = false;
  bool slurredInto = false;
  int slurFromKey = 0;
  std::int32_t slurFromTick = 0;
  // the pitch slide/bend figure (FF7 0xA4, FF6 $C8, FF5 $D6, NES envelopes as imported)
  bool hasPitchSlide = false;
  std::int32_t slideTick = 0;
  int slideLength = 0;
  int slideSemitones = 0;
  // identity, so a click can audition/select the model event rather than a screen position
  std::uint8_t track = 0;
  std::size_t eventIndex = 0;
  int program = 0;
  int voice = 0;    // 0 = upper (stems up on average), 1 = lower (stems down)
  int staff = 0;    // grand staff: 0 treble, 1 bass
  bool percussion = false;
  // geometry, page coordinates
  double x = 0.0;
  double y = 0.0;  // notehead centre
  int stem = 1;    // +1 up, -1 down (resolved for the chord)
  int beamGroup = -1;
  int beamCount = 0;  // 1 eighth, 2 sixteenth, 3 thirty-second
  bool beamStart = false;
  bool beamEnd = false;
};

struct ScoreRest {
  std::int32_t tick = 0;
  int ticks = 0;
  int denominator = 4;
  int dots = 0;
  bool triplet = false;
  bool measureRest = false;
  bool unquantised = false;
  int voice = 0;
  int staff = 0;
  double x = 0.0;
  double y = 0.0;
};

// A REPEAT MARK, from `edit::loopRegions`. Drawn as repeat barlines with the count; an uncounted (forever)
// loop is labelled `#loop`, never given an invented number.
struct ScoreLoopMark {
  std::uint8_t track = 0;
  std::int32_t startTick = 0;
  std::int32_t endTick = 0;
  int count = 0;
  bool uncounted = false;
};

struct ScoreTempoMark {
  std::int32_t tick = 0;
  double bpm = 0.0;
};

struct ScoreMeasure {
  int number = 1;
  std::int32_t startTick = 0;
  std::int32_t ticks = 0;
  double x = 0.0;
  double width = 0.0;
  int firstSystemMeasure = -1;  // filled by the system pass; for the view's hit test
};

struct ScoreStaff {
  std::uint64_t trackMask = 0;
  std::string label;       // part name at the left ("Track 1", "Strings", "Piano")
  std::string instrument;  // the program/articulation name, when the caller supplied one
  ScoreClef clef = ScoreClef::Treble;
  int keySignature = 0;  // fifths, 0 = no signature drawn (the format stores no key)
  bool percussion = false;
  int partIndex = 0;   // staves with the same partIndex are one part (a grand staff has two)
  int staffIndex = 0;  // 0 top, 1 bottom (grand staff)
  double topY = 0.0;   // y of the staff's TOP line
  double left = 0.0;
  double right = 0.0;
  std::vector<ScoreNote> notes;
  std::vector<ScoreRest> rests;
  std::vector<ScoreAnnotation> annotations;
};

struct ScoreSystem {
  int firstMeasure = 0;
  int measureCount = 0;
  double topY = 0.0;
  double bottomY = 0.0;
  // WHICH SHEET THIS SYSTEM IS DRAWN ON, when `ScoreOptions::pageHeight` is positive (the user's US Letter
  // pages, 2026-10-28). Always 0 on the continuous page.
  int page = 0;
  // Width of the system header embedded directly on the 5 staff lines (clef + key sig + time sig).
  double headerWidth = 0.0;
  std::vector<ScoreStaff> staves;  // already placed: topY is absolute
};

// ONE ENTRY IN THE HEADER BAR'S PART CHOOSER. The list is built from the WHOLE grouping, even when a filter is
// active, so the chooser can still offer every part after one has been picked. `trackMask` says which tracks a
// part came from (bit i = track i) and is what keeps the label honest when "Instrument" merges several tracks.
struct ScorePartEntry {
  std::string label;       // "Track 3", or the instrument name in Instrument grouping
  std::string instrument;  // the program/articulation name when the caller supplied one
  std::uint64_t trackMask = 0;
  // The program this part answers to, when it has one (-1 for a Part page). Two programs can share one
  // articulation NAME in a bank, so the chooser uses this to disambiguate them without hiding the name.
  int program = -1;
};

struct ScoreOptions {
  ScoreGrouping grouping = ScoreGrouping::Channel;
  ScoreClefPolicy clefPolicy = ScoreClefPolicy::Auto;
  // Quantise denominator: 0 = exact only (mark anything else unquantised), 8, 16, 32.
  int quantise = 16;
  bool triplets = true;
  bool showEffects = true;
  bool showInstrumentChanges = true;
  bool autoKey = false;
  // Rhythm resolution / multiplier (Cakewalk-style time division):
  // 4 = 1/4 note beat (default / 1x), 8 = 1/8 note beat (2x speed, note durations halved so they fit in fewer bars),
  // 16 = 1/16 note beat (4x speed), 2 = 1/2 note beat (half speed / double duration), 1 = 1/1, 32 = 1/32.
  int rhythmResolution = 4;
  // The caller's page width, in pixels. The layout fits systems to it; a resize rebuilds.
  double pageWidth = 1240.0;
  // THE SHEET'S HEIGHT, in the same pixels as `pageWidth`. 0 (the default, and what every existing caller
  // gets) is ONE CONTINUOUS PAGE: systems run down the canvas exactly as before. A positive value turns the
  // canvas into SHEETS — a system that would run past the paper's foot starts the next sheet — which is the
  // user's request of 2026-10-28: "every page should be measured to 8 1/2 x 11 and divided with a page
  // indicator". The view derives it from the paper's aspect: US Letter portrait is 8.5 x 11 in, so
  // pageHeight = pageWidth * 11 / 8.5.
  double pageHeight = 0.0;
  double pixelsPerSpace = 7.0;
  // The left margin reserved for part/track names on the left of the staff lines.
  double labelWidth = 110.0;
  // Which tracks a Part page combines (bit i = track i). Ignored by the other groupings.
  std::uint64_t partTrackMask = 0;
  // THE HEADER BAR'S "SHOW" CHOOSER: -1 = every part, otherwise an index into `ScoreLayout::partList`. This is
  // the user's 2026-10-26 request - "when you choose it by instrument or channel, you should be able to choose
  // which channel you want and the sheet music will only show that channel". The list is still built for every
  // part, so switching back to "All" needs no model walk.
  int partFilter = -1;
  // Optional instrument names by program, for the "Instrument" grouping and the staff labels. Empty means
  // "Program N".
  std::vector<std::string> programNames;
  std::string title;
  std::string subtitle;
};

struct ScoreLayout {
  double width = 0.0;
  double height = 0.0;
  double pixelsPerSpace = 7.0;
  double timeScale = 1.0;
  // THE SHEETS, when `ScoreOptions::pageHeight` is positive. `pageTops` is each sheet's top edge in layout
  // coordinates (page 1 at 0, page 2 at pageHeight + pageGap, ...), so size() IS the page count; the view
  // draws a sheet per entry and its divider indicator in the gap that follows. Empty on the continuous page.
  double pageHeight = 0.0;
  double pageGap = 0.0;
  std::vector<double> pageTops;
  // The height one system's contents may occupy on a sheet, for the caller's fit pass (the UI shrinks the
  // staff spacing until the TALLEST system fits this; 0 when not paginated). It is the SMALLEST content
  // area a sheet has — page 1 also carries the title band, so a system that fits this fits every sheet.
  double pageContentHeight = 0.0;
  [[nodiscard]] int pageCount() const noexcept { return static_cast<int>(pageTops.size()); }
  ScoreOptions options;
  std::vector<ScoreMeasure> measures;
  std::vector<ScoreSystem> systems;
  std::vector<ScoreLoopMark> loops;
  std::vector<ScoreTempoMark> tempos;
  std::vector<ScoreAnnotation> systemState;  // song-level facts for the header block
  // EVERY part the grouping produced, regardless of `options.partFilter`: the chooser's rows.
  std::vector<ScorePartEntry> partList;
  std::string title;
  std::string subtitle;
  // THE HONESTY FLAGS. `meterAssumed` is true when the driver declared no meter and 4/4 was used.
  bool meterAssumed = false;
  int ticksPerBeat = 48;
  int beatsPerMeasure = 4;
  int denominator = 4;
  int systemStateFlags = 0;
  std::size_t noteCount = 0;
  std::size_t restCount = 0;
  std::size_t annotationCount = 0;
  std::vector<std::string> diagnostics;

  [[nodiscard]] int systemAtY(double y) const noexcept;
  [[nodiscard]] const ScoreMeasure* measureForTick(std::int32_t tick) const noexcept;
  // The x for a model tick on the page: the measure's own left edge plus the position inside the measure.
  // -1 when the tick is outside the page.
  [[nodiscard]] double xForTick(std::int32_t tick) const noexcept;
  // Which system contains this tick, or -1. The last bar of a system is `first + count - 1` (INCLUSIVE); the
  // playhead's first version used `first + count` and therefore drew the first bar of the next system on the
  // previous line. Kept in core so the boundary is a test, not a screenshot.
  [[nodiscard]] int systemIndexForTick(std::int32_t tick) const noexcept;
};

// Build the score for `sequence` (the MODEL timeline — one pass, loops as repeat marks).
[[nodiscard]] ScoreLayout buildScoreLayout(const Sequence& sequence, const ScoreOptions& options = {});

// The key signature's fifths, from an estimated tonic pitch class. 0 = C/no accidentals, negative = flats.
// Exposed so the view's auto-key toggle and a test can agree about what was estimated. `histogram` is 12
// counts (pitch class 0..11) already gathered by the caller.
[[nodiscard]] int keySignatureForHistogram(const std::vector<int>& histogram12);

}  // namespace akseq::view

#endif  // AKSEQ_VIEW_SCORE_H
