// Akao Sequencer — the Score layout checks (docs/149).
//
// FIXTURE-FREE, like `song_layout.cpp`, and for the same reason: the engraver is pure arithmetic over a
// `Sequence`, so its invariants must be provable without a song file. The failures this file is written to
// catch are the ones a screenshot cannot: a note dropped by a tie split, a bar whose durations do not add up,
// a beam group that crosses a beat, an effect that reached the page from an opcode instead of the canonical
// model, a meter that was "assumed" without saying so.
//
// Every synthetic song below puts its own numbers in, so a failure names the invariant rather than a mood.

#include "akseq/view/score.h"
#include "akseq/view/score_effects.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <string>
#include <vector>

using akseq::codec::akao::Category;
using akseq::codec::akao::Event;
using akseq::codec::akao::Sequence;
using akseq::codec::akao::Track;
using akseq::view::ScoreAnnotation;
using akseq::view::ScoreAnnotationPlacement;
using akseq::view::ScoreClefPolicy;
using akseq::view::ScoreGrouping;
using akseq::view::ScoreLayout;
using akseq::view::ScoreOptions;
using akseq::view::ScoreRest;
using akseq::view::ScoreSymbol;

namespace {

int g_checks = 0;
int g_failures = 0;

void check(bool condition, const std::string& what) {
  ++g_checks;
  if (!condition) {
    ++g_failures;
    std::printf("  FAIL: %s\n", what.c_str());
  }
}

Event noteEvent(std::int32_t tick, int key, int ticks) {
  Event e;
  e.category = Category::Note;
  e.opcode = 0x00;
  e.tick = tick;
  e.duration = ticks;
  e.deltaTime = ticks;
  e.key = key;
  return e;
}

Event meterEvent(int ticksPerBeat, int beats) {
  Event e;
  e.category = Category::Meter;
  e.opcode = 0xFD;
  e.operandBytes = 2;
  e.raw[0] = static_cast<std::uint8_t>(ticksPerBeat);
  e.raw[1] = static_cast<std::uint8_t>(beats);
  e.operand = ticksPerBeat | (beats << 8);
  return e;
}

Sequence makeSong(const std::vector<Event>& notes, bool declaredMeter = false) {
  Sequence seq;
  seq.ppqn = 48;
  seq.length = 4096;
  Track track;
  track.events = notes;
  if (declaredMeter) track.events.push_back(meterEvent(48, 4));
  track.endTick = 0;
  for (const Event& e : track.events) track.endTick = std::max(track.endTick, e.tick + e.duration);
  seq.tracks.push_back(std::move(track));
  return seq;
}

std::vector<Event> quarterScale() {
  std::vector<Event> events;
  for (int i = 0; i < 8; ++i) events.push_back(noteEvent(i * 48, 60 + i, 48));
  return events;
}

const akseq::view::ScoreStaff* topStaff(const ScoreLayout& layout) {
  if (layout.systems.empty() || layout.systems.front().staves.empty()) return nullptr;
  return &layout.systems.front().staves.front();
}

// ---- 1. the basic bar ------------------------------------------------------------------------
void checkQuarterScale() {
  const Sequence seq = makeSong(quarterScale());
  ScoreOptions options;
  options.pageWidth = 1240.0;
  const ScoreLayout layout = akseq::view::buildScoreLayout(seq, options);
  check(layout.meterAssumed, "no meter declared -> meterAssumed is true");
  check(layout.measures.size() == 2, "eight quarter notes occupy two 4/4 bars");
  check(layout.noteCount == 8, "every note is printed exactly once (8 of 8)");
  check(layout.systems.size() == 1, "two bars fit one system at the default page width");
  const auto* staff = topStaff(layout);
  check(staff != nullptr, "the page has a staff");
  if (staff == nullptr) return;
  check(staff->notes.size() == 8, "the staff carries 8 notes");
  bool allQuarters = true;
  bool allInside = true;
  for (const auto& note : staff->notes) {
    allQuarters = allQuarters && note.denominator == 4 && note.ticks == 48 && note.dots == 0;
    allInside = allInside && note.x >= layout.measures.front().x && note.x <= layout.width;
  }
  check(allQuarters, "a 48-tick note prints as a quarter note");
  check(allInside, "every notehead sits inside the page");
  // Higher pitch draws higher: y decreases.
  bool descending = true;
  for (std::size_t i = 1; i < staff->notes.size(); ++i) {
    descending = descending && staff->notes[i].y <= staff->notes[i - 1].y;
  }
  check(descending, "higher notes are drawn higher (smaller y)");
}

// ---- 2. durations and ties -------------------------------------------------------------------
void checkLongNoteIsTied() {
  std::vector<Event> events;
  events.push_back(noteEvent(0, 60, 240));  // five quarters: whole + quarter, tied
  const Sequence seq = makeSong(events);
  const ScoreLayout layout = akseq::view::buildScoreLayout(seq, ScoreOptions{});
  const auto* staff = topStaff(layout);
  check(staff != nullptr && staff->notes.size() == 2, "a five-beat note prints as two tied pieces");
  if (staff == nullptr || staff->notes.size() != 2) return;
  const auto& first = staff->notes[0];
  const auto& second = staff->notes[1];
  check(first.ticks == 192 && first.denominator == 1, "the first piece is a whole note");
  check(second.ticks == 48 && second.denominator == 4, "the second piece is a quarter note");
  check(first.tieToNext, "the first piece ties into the second");
  check(second.tieFromPrev, "the second piece reports the tie it lands from");
  check(first.ticks + second.ticks == 240, "the printed pieces add up to the written span");
}

void checkCrossBarTie() {
  std::vector<Event> events;
  events.push_back(noteEvent(168, 64, 48));  // starts on beat 4, crosses the bar line at 192
  Sequence seq = makeSong(events, true);
  ScoreOptions options;
  options.autoKey = false;
  const ScoreLayout layout = akseq::view::buildScoreLayout(seq, options);
  const auto* staff = topStaff(layout);
  check(staff != nullptr && staff->notes.size() == 2, "a note crossing a bar line prints as two pieces");
  if (staff == nullptr || staff->notes.size() != 2) return;
  check(staff->notes[0].ticks == 24 && staff->notes[0].denominator == 8,
        "the piece before the bar line is an eighth note");
  check(staff->notes[1].tick == 192, "the tie lands on the bar line");
  check(staff->notes[0].tieToNext && staff->notes[1].tieFromPrev, "the bar-line split is tied");
}

void checkRestsFillGaps() {
  std::vector<Event> events;
  events.push_back(noteEvent(48, 60, 48));  // one quarter note on beat 2
  const Sequence seq = makeSong(events);
  const ScoreLayout layout = akseq::view::buildScoreLayout(seq, ScoreOptions{});
  const auto* staff = topStaff(layout);
  check(staff != nullptr && staff->rests.size() >= 1, "a gap before the first note becomes a rest");
  if (staff == nullptr || staff->rests.empty()) return;
  check(staff->rests.front().tick == 0 && staff->rests.front().ticks == 48,
        "the opening rest is one quarter long and starts at tick 0");
  check(staff->rests.front().denominator == 4, "the opening rest prints as a quarter rest");
}

// ---- 3. beams --------------------------------------------------------------------------------
void checkEighthBeams() {
  std::vector<Event> events;
  for (int i = 0; i < 4; ++i) events.push_back(noteEvent(i * 24, 60 + i, 24));
  const Sequence seq = makeSong(events);
  const ScoreLayout layout = akseq::view::buildScoreLayout(seq, ScoreOptions{});
  const auto* staff = topStaff(layout);
  check(staff != nullptr && staff->notes.size() == 4, "four eighths print as four notes");
  if (staff == nullptr || staff->notes.size() != 4) return;
  const bool beamed = std::all_of(staff->notes.begin(), staff->notes.end(),
                                  [](const auto& n) { return n.beamGroup >= 0 && n.beamCount == 1; });
  check(beamed, "every eighth note is in a beam group with one beam");
  check(staff->notes[0].beamGroup == staff->notes[1].beamGroup,
        "the two eighths of beat 1 share a beam");
  check(staff->notes[1].beamGroup != staff->notes[2].beamGroup,
        "beat 2 starts a new beam group");
  check(staff->notes[0].beamStart && staff->notes[1].beamEnd, "the first group marks its own ends");
}

// ---- 4. meter --------------------------------------------------------------------------------
void checkDeclaredMeter() {
  const Sequence seq = makeSong(quarterScale(), /*declaredMeter=*/true);
  const ScoreLayout layout = akseq::view::buildScoreLayout(seq, ScoreOptions{});
  check(!layout.meterAssumed, "a declared 0xFD meter is not reported as assumed");
  check(layout.beatsPerMeasure == 4 && layout.denominator == 4, "the declared 4/4 is read");
  check(layout.measures.size() == 2, "8 quarters still make two bars");
}

// ---- 5. grouping -----------------------------------------------------------------------------
void checkInstrumentGrouping() {
  Sequence seq;
  seq.ppqn = 48;
  Track a;
  for (int i = 0; i < 4; ++i) {
    Event e = noteEvent(i * 48, 60 + i, 48);
    e.operand = 0;
    a.events.push_back(e);
  }
  Event programA;
  programA.category = Category::Control;
  programA.opcode = 0xA1;
  programA.operandBytes = 1;
  programA.operand = 0;
  programA.raw[0] = 0;
  a.events.insert(a.events.begin(), programA);
  Track b;
  for (int i = 0; i < 4; ++i) {
    Event e = noteEvent(i * 48, 48 + i, 48);
    e.operand = 5;
    b.events.push_back(e);
  }
  Event programB;
  programB.category = Category::Control;
  programB.opcode = 0xA1;
  programB.operandBytes = 1;
  programB.operand = 5;
  programB.raw[0] = 5;
  b.events.insert(b.events.begin(), programB);
  seq.tracks.push_back(std::move(a));
  seq.tracks.push_back(std::move(b));

  ScoreOptions options;
  options.grouping = ScoreGrouping::Instrument;
  options.programNames = {"Piano", "", "", "", "", "Strings"};
  const ScoreLayout layout = akseq::view::buildScoreLayout(seq, options);
  check(layout.systems.size() == 1 && layout.systems.front().staves.size() == 2,
        "two programs print as two staves");
  if (layout.systems.empty() || layout.systems.front().staves.size() != 2) return;
  const auto& staves = layout.systems.front().staves;
  check(staves[0].label == "Piano" || staves[1].label == "Piano", "program 0 is named from the table");
  check(staves[0].label == "Strings" || staves[1].label == "Strings",
        "program 5 is named from the table");
  check(staves[0].notes.size() == 4 && staves[1].notes.size() == 4,
        "each program's four notes land on its own staff");
}

// ---- 6. clefs --------------------------------------------------------------------------------
void checkAutoClefAndGrand() {
  std::vector<Event> lowNotes;
  for (int i = 0; i < 4; ++i) lowNotes.push_back(noteEvent(i * 48, 36 + i, 48));
  const ScoreLayout bass = akseq::view::buildScoreLayout(makeSong(lowNotes), ScoreOptions{});
  const auto* staff = topStaff(bass);
  check(staff != nullptr && staff->clef == akseq::view::ScoreClef::Bass,
        "a low part gets a bass clef automatically");

  // A part spanning three octaves with the Grand policy gets two staves.
  std::vector<Event> wide;
  for (int i = 0; i < 6; ++i) wide.push_back(noteEvent(i * 48, i % 2 == 0 ? 36 : 84, 48));
  ScoreOptions options;
  options.clefPolicy = ScoreClefPolicy::Grand;
  const ScoreLayout grand = akseq::view::buildScoreLayout(makeSong(wide), options);
  check(!grand.systems.empty() && grand.systems.front().staves.size() == 2,
        "the Grand clef policy prints a grand staff");
  if (grand.systems.empty() || grand.systems.front().staves.size() != 2) return;
  check(grand.systems.front().staves[0].clef == akseq::view::ScoreClef::Treble &&
            grand.systems.front().staves[1].clef == akseq::view::ScoreClef::Bass,
        "the grand staff is treble over bass");
}

// ---- 7. effects ------------------------------------------------------------------------------
Event controlEvent(std::int32_t tick, std::uint8_t opcode, std::uint8_t a, std::uint8_t b,
                   std::uint8_t c = 0) {
  Event e;
  e.category = Category::Control;
  e.opcode = opcode;
  e.tick = tick;
  e.operandBytes = 2;
  e.raw[0] = a;
  e.raw[1] = b;
  e.raw[2] = c;
  e.operand = a | (b << 8);
  return e;
}

void checkVibratoAnnotation() {
  std::vector<Event> events;
  for (int i = 0; i < 8; ++i) events.push_back(noteEvent(i * 48, 60 + i, 48));
  events.push_back(controlEvent(96, 0xB4, 0, 6, 6));  // vibrato arm
  events.push_back(controlEvent(96, 0xB5, 20, 0));    // depth
  events.push_back(controlEvent(288, 0xB6, 0, 0));    // off
  const Sequence seq = makeSong(events);
  const auto annotations = akseq::view::scoreAnnotations(seq, 0, true);
  const auto it = std::find_if(annotations.begin(), annotations.end(),
                               [](const ScoreAnnotation& a) {
                                 return a.nameKey != nullptr &&
                                        std::string(a.nameKey) == "effect.kind.vibrato";
                               });
  check(it != annotations.end(), "a vibrato span produces a vibrato annotation");
  if (it == annotations.end()) return;
  check(it->placement == ScoreAnnotationPlacement::AboveStaff,
        "a vibrato mark is placed above the staff");
  check(it->tick == 96 && it->endTick == 288, "the annotation carries the span's own ticks");
  check(it->glyph == ScoreSymbol::GlyphVibrato, "the annotation carries the vibrato glyph");
  check(it->law != akseq::edit::NodeLaw::Measured ||
            std::string(it->citation).find("docs/32") != std::string::npos,
        "the annotation cites the measurement it relies on");
}

// The `$D8` guard: the same byte is four different effects in four drivers (docs/77). The projection must
// never turn it into a mark on its own; only a canonical span may.
void checkOpcodeDoesNotDecideSymbol() {
  std::vector<Event> events;
  for (int i = 0; i < 4; ++i) events.push_back(noteEvent(i * 48, 60, 48));
  events.push_back(controlEvent(0, 0xD8, 30, 0));  // FF7 fine tuning; FF4 vibrato; FF6 octave down
  const Sequence seq = makeSong(events);
  const auto annotations = akseq::view::scoreAnnotations(seq, 0, true);
  std::size_t vibratoMarks = 0;
  for (const ScoreAnnotation& a : annotations) {
    if (a.nameKey != nullptr && std::string(a.nameKey) == "effect.kind.vibrato") ++vibratoMarks;
  }
  check(vibratoMarks == 0, "a bare $D8 does not become a vibrato mark (opcodes never pick the symbol)");
}

void checkSystemStateSaysWhenMeterIsAssumed() {
  const Sequence seq = makeSong(quarterScale());
  const auto state = akseq::view::scoreSystemStateAnnotations(seq);
  const auto assumed = std::find_if(state.begin(), state.end(), [](const ScoreAnnotation& a) {
    return a.nameKey != nullptr && std::string(a.nameKey) == "score.state.meter.assumed";
  });
  check(assumed != state.end(), "the header block reports an assumed meter");
  check(assumed != state.end() && assumed->law == akseq::edit::NodeLaw::Unmeasured,
        "the assumed meter is marked unmeasured, not presented as fact");
}

void checkAutoKeySignatureOnLayout() {
  // A G-major figure: G, A, B, C, D, E, F#, G (G weighted twice). The estimator should choose one sharp, and
  // the layout must carry that on the staff so the painter has something to draw.
  const int keys[] = {67, 69, 71, 72, 74, 76, 78, 79, 67};
  std::vector<Event> events;
  for (int i = 0; i < 9; ++i) events.push_back(noteEvent(i * 48, keys[i], 48));
  Sequence seq = makeSong(events, true);
  ScoreOptions options;
  options.autoKey = true;
  const ScoreLayout layout = akseq::view::buildScoreLayout(seq, options);
  const auto* staff = topStaff(layout);
  check(staff != nullptr, "the auto-key song has a staff");
  if (staff == nullptr) return;
  check(staff->keySignature == 1, "a G-major part gets a one-sharp key signature");

  ScoreOptions noKey;
  noKey.autoKey = false;
  const ScoreLayout plain = akseq::view::buildScoreLayout(seq, noKey);
  const auto* plainStaff = topStaff(plain);
  check(plainStaff != nullptr && plainStaff->keySignature == 0,
        "the default draws no key signature (the format stores no key)");
}

// ---- 8. triplets and system boundaries --------------------------------------------------------
void checkTripletsArePrinted() {
  // Three 16-tick notes inside one 48-tick beat are eighth-note triplets; a plain 48-tick note after them is not.
  std::vector<Event> events;
  events.push_back(noteEvent(0, 60, 16));
  events.push_back(noteEvent(16, 62, 16));
  events.push_back(noteEvent(32, 64, 16));
  events.push_back(noteEvent(48, 65, 48));
  const Sequence seq = makeSong(events);
  const ScoreLayout layout = akseq::view::buildScoreLayout(seq, ScoreOptions{});
  const auto* staff = topStaff(layout);
  check(staff != nullptr && staff->notes.size() == 4, "the triplet figure prints four notes");
  if (staff == nullptr || staff->notes.size() != 4) return;
  bool triplets = true;
  for (int i = 0; i < 3; ++i) {
    triplets = triplets && staff->notes[static_cast<std::size_t>(i)].triplet &&
               staff->notes[static_cast<std::size_t>(i)].denominator == 8 &&
               staff->notes[static_cast<std::size_t>(i)].ticks == 16;
  }
  check(triplets, "three 16-tick notes print as eighth-note triplets");
  check(!staff->notes[3].triplet, "the following plain quarter note is not a triplet");
}

void checkQuarterNoteTripletsAndTripletsWithRests() {
  // A triplet figure interrupted by a rest:
  // tick 0: 16-tick note
  // tick 16: 16-tick rest (gap between note 0 and note 32)
  // tick 32: 16-tick note
  // The rest and both notes must carry triplet = true.
  std::vector<Event> events;
  events.push_back(noteEvent(0, 60, 16));
  events.push_back(noteEvent(32, 64, 16));
  // Followed by a quarter-note triplet across 2 beats:
  // tick 48: 32 ticks
  // tick 80: 32 ticks
  // tick 112: 32 ticks
  events.push_back(noteEvent(48, 67, 32));
  events.push_back(noteEvent(80, 69, 32));
  events.push_back(noteEvent(112, 71, 32));

  const Sequence seq = makeSong(events, true);
  const ScoreLayout layout = akseq::view::buildScoreLayout(seq, ScoreOptions{});
  const auto* staff = topStaff(layout);
  check(staff != nullptr, "quarter-note triplet song has a staff");
  if (staff == nullptr) return;

  const auto restIt = std::find_if(staff->rests.begin(), staff->rests.end(),
                                   [](const ScoreRest& r) { return r.tick == 16; });
  check(restIt != staff->rests.end() && restIt->triplet,
        "a rest inside an eighth-note triplet figure carries triplet=true");

  check(staff->notes.size() >= 2 && staff->notes[0].triplet && staff->notes[1].triplet,
        "notes surrounding a rest in a triplet figure carry triplet=true");

  bool quarterTriplets = true;
  for (std::size_t i = 2; i < 5 && i < staff->notes.size(); ++i) {
    quarterTriplets = quarterTriplets && staff->notes[i].triplet && staff->notes[i].denominator == 4;
  }
  check(quarterTriplets && staff->notes.size() >= 5,
        "three 32-tick notes print as quarter-note triplets (denominator 4)");
}

void checkSystemBoundaryIsInclusive() {
  const Sequence seq = makeSong(quarterScale());  // 8 quarters = 2 bars
  ScoreOptions options;
  options.pageWidth = 420.0;  // one bar per system at the default label gutter
  const ScoreLayout layout = akseq::view::buildScoreLayout(seq, options);
  check(layout.systems.size() == 2, "the narrow page breaks two bars into two systems");
  if (layout.systems.size() != 2) return;
  check(layout.systemIndexForTick(0) == 0, "bar 1 belongs to system 1");
  check(layout.systemIndexForTick(191) == 0, "the last tick of bar 1 still belongs to system 1");
  check(layout.systemIndexForTick(192) == 1,
        "the first tick of bar 2 belongs to system 2, not to system 1");
  check(layout.systemIndexForTick(383) == 1, "the last tick of bar 2 belongs to system 2");
}

// ---- 9. instrument changes and key estimation ------------------------------------------------
void checkProgramChangeDirection() {
  Sequence seq;
  seq.ppqn = 48;
  Track track;
  Event first;
  first.category = Category::Control;
  first.opcode = 0xA1;
  first.operandBytes = 1;
  first.operand = 0;
  first.raw[0] = 0;
  track.events.push_back(first);
  track.events.push_back(noteEvent(0, 60, 48));
  track.events.push_back(noteEvent(48, 62, 48));
  Event change;
  change.category = Category::Control;
  change.opcode = 0xA1;
  change.operandBytes = 1;
  change.tick = 96;
  change.operand = 5;
  change.raw[0] = 5;
  track.events.push_back(change);
  track.events.push_back(noteEvent(96, 64, 48));
  track.endTick = 144;
  seq.tracks.push_back(std::move(track));

  ScoreOptions options;
  options.programNames = {"Piano", "", "", "", "", "Strings"};
  const ScoreLayout layout = akseq::view::buildScoreLayout(seq, options);
  const auto* staff = topStaff(layout);
  check(staff != nullptr, "the program-change song has a staff");
  if (staff == nullptr) return;
  const auto it = std::find_if(staff->annotations.begin(), staff->annotations.end(),
                               [](const ScoreAnnotation& a) {
                                 return a.nameKey != nullptr &&
                                        std::string(a.nameKey) == "score.program.change";
                               });
  check(it != staff->annotations.end(), "a program change becomes a direction");
  if (it == staff->annotations.end()) return;
  check(it->placement == ScoreAnnotationPlacement::AboveStaff,
        "the instrument change is placed above the staff");
  check(it->tick == 96, "the direction sits at the change's tick");
  check(it->text.find("Strings") != std::string::npos,
        "the direction names the program from the bank table, not its number");
}

void checkKeySignatureEstimator() {
  std::vector<int> cMajor(12, 0);
  cMajor[0] = 10;
  cMajor[4] = 6;
  cMajor[7] = 8;
  check(akseq::view::keySignatureForHistogram(cMajor) == 0, "C major estimates no accidentals");

  std::vector<int> gMajor(12, 0);
  gMajor[7] = 10;
  gMajor[2] = 8;
  gMajor[11] = 6;
  gMajor[6] = 1;
  check(akseq::view::keySignatureForHistogram(gMajor) == 1, "G major estimates one sharp");

  std::vector<int> fMajor(12, 0);
  fMajor[5] = 10;
  fMajor[0] = 8;
  fMajor[9] = 6;
  fMajor[10] = 1;
  check(akseq::view::keySignatureForHistogram(fMajor) == -1, "F major estimates one flat");

  std::vector<int> dMinor(12, 0);
  dMinor[2] = 10;  // D
  dMinor[9] = 8;   // A
  dMinor[5] = 6;   // F
  check(akseq::view::keySignatureForHistogram(dMinor) == -1, "D minor estimates one flat (relative to F major)");
}

void checkRhythmResolutionScaling() {
  // A song with slow tempo and double-length notes (e.g. 96 ticks instead of 48 ticks):
  // Under standard 1/4 resolution (default), 96 ticks prints as a half note (denominator 2) across 2 bars.
  // Under 1/8 resolution (half duration / 2x speed), 96 ticks scales to 48 ticks and prints as a quarter note
  // (denominator 4), fitting all four notes in a single 4/4 bar - the Cakewalk-style resolution setting.
  std::vector<Event> events;
  for (int i = 0; i < 4; ++i) events.push_back(noteEvent(i * 96, 60 + i, 96));
  const Sequence seq = makeSong(events, true);

  ScoreOptions standard;
  standard.rhythmResolution = 4;
  const ScoreLayout standardLayout = akseq::view::buildScoreLayout(seq, standard);
  const auto* stdStaff = topStaff(standardLayout);
  check(stdStaff != nullptr && !stdStaff->notes.empty() && stdStaff->notes.front().denominator == 2,
        "default 1/4 resolution prints 96 ticks as a half note");
  check(standardLayout.measures.size() == 2,
        "under default 1/4 resolution four 96-tick notes occupy two 4/4 bars");

  ScoreOptions halfTime;
  halfTime.rhythmResolution = 8;
  const ScoreLayout halfTimeLayout = akseq::view::buildScoreLayout(seq, halfTime);
  const auto* htStaff = topStaff(halfTimeLayout);
  check(htStaff != nullptr && !htStaff->notes.empty() && htStaff->notes.front().denominator == 4,
        "1/8 resolution scales 96 ticks to print as a quarter note");
  check(halfTimeLayout.measures.size() == 1,
        "under 1/8 resolution four 96-tick notes fit in a single 4/4 bar");
}

void checkMultiSystemMeasureCoordinates() {
  // A song with 16 bars (16 * 192 ticks).
  // On a narrow page (1 bar per system), there are 16 distinct rows / systems.
  // The system's Y bounds and systemIndexForTick must match each row exactly, so clicking on lower rows
  // never jumps to row 1.
  std::vector<Event> events;
  for (int i = 0; i < 16; ++i) events.push_back(noteEvent(i * 192, 60, 192));
  const Sequence seq = makeSong(events, true);

  ScoreOptions options;
  options.pageWidth = 420.0;
  const ScoreLayout layout = akseq::view::buildScoreLayout(seq, options);
  check(layout.systems.size() == 16, "16 bars on a narrow page produce 16 systems");
  if (layout.systems.size() != 16) return;

  bool allSystemsMatchY = true;
  for (std::size_t s = 0; s < layout.systems.size(); ++s) {
    const double midY = (layout.systems[s].topY + layout.systems[s].bottomY) / 2.0;
    allSystemsMatchY = allSystemsMatchY && (layout.systemAtY(midY) == static_cast<int>(s));
  }
  check(allSystemsMatchY, "systemAtY correctly identifies every system from its Y coordinate");

  bool allTicksMatchSystem = true;
  for (std::size_t s = 0; s < 16; ++s) {
    const std::int32_t barStart = static_cast<std::int32_t>(s * 192);
    allTicksMatchSystem = allTicksMatchSystem && (layout.systemIndexForTick(barStart) == static_cast<int>(s));
  }
  check(allTicksMatchSystem, "systemIndexForTick maps every bar to its own system row");
}

// ---- 9. no-note guard ------------------------------------------------------------------------
void checkEmptySongIsNotACrash() {
  Sequence seq;
  seq.ppqn = 48;
  const ScoreLayout layout = akseq::view::buildScoreLayout(seq, ScoreOptions{});
  check(layout.systems.empty(), "an empty sequence produces no systems");
  check(!layout.diagnostics.empty(), "an empty sequence says why there is no page");
}

// ---- 21. US Letter pagination (the user, 2026-10-28) -----------------------------------------
// "every page should be measured to 8 1/2 x 11 and divided with a page indicator". The measure is the
// CALLER's job (the view computes pageHeight = pageWidth * 11 / 8.5); what core must guarantee is that a
// paginated layout puts whole systems on their sheet and never draws one across the paper's foot.
void checkLetterPagination() {
  std::vector<Event> events;
  for (int i = 0; i < 16; ++i) events.push_back(noteEvent(i * 192, 60 + (i % 12), 192));
  const Sequence seq = makeSong(events);
  ScoreOptions options;
  options.pageWidth = 420.0;
  options.pageHeight = options.pageWidth * 11.0 / 8.5;  // US Letter, 8.5 x 11 in portrait
  const ScoreLayout layout = akseq::view::buildScoreLayout(seq, options);
  check(layout.systems.size() == 16, "pagination test song keeps its 16 systems");
  check(layout.pageTops.size() >= 2, "16 systems do not fit one Letter sheet, so more than one sheet exists");
  check(!layout.pageTops.empty() && std::abs(layout.pageTops.front()) < 1e-9, "page 1's top edge is y=0");
  check(layout.pageHeight == options.pageHeight, "the layout carries the caller's sheet height");
  check(layout.pageGap > 0.0, "sheets are separated by a gap the view can put a divider in");
  bool topsAscending = true;
  for (std::size_t i = 1; i < layout.pageTops.size(); ++i) {
    topsAscending = topsAscending && layout.pageTops[i] > layout.pageTops[i - 1];
  }
  check(topsAscending, "page tops descend the canvas in order");

  bool everySystemOnOneSheet = true;
  bool everySheetHasASystem = true;
  int highestPage = -1;
  std::vector<int> systemsPerPage(layout.pageTops.size(), 0);
  for (const auto& system : layout.systems) {
    if (system.page < 0 || static_cast<std::size_t>(system.page) >= layout.pageTops.size()) {
      everySystemOnOneSheet = false;
      continue;
    }
    const double top = layout.pageTops[static_cast<std::size_t>(system.page)];
    everySystemOnOneSheet = everySystemOnOneSheet && system.topY >= top &&
                            system.bottomY <= top + options.pageHeight;
    systemsPerPage[static_cast<std::size_t>(system.page)]++;
    highestPage = std::max(highestPage, system.page);
  }
  check(everySystemOnOneSheet, "no system crosses a page seam (every system lies inside its own sheet)");
  for (const int count : systemsPerPage) everySheetHasASystem = everySheetHasASystem && count > 0;
  check(everySheetHasASystem, "every page holds at least one system");
  check(highestPage + 1 == static_cast<int>(layout.pageTops.size()),
        "the last sheet is the highest page any system names");

  // THE CONTINUOUS PAGE IS UNCHANGED. pageHeight 0 is the default all existing callers get; it must
  // produce no sheets at all and put every system on page 0.
  const ScoreLayout continuous = akseq::view::buildScoreLayout(seq, ScoreOptions{});
  check(continuous.pageTops.empty(), "pageHeight 0 keeps the single continuous page");
  bool allOnPageZero = true;
  for (const auto& system : continuous.systems) allOnPageZero = allOnPageZero && system.page == 0;
  check(allOnPageZero, "the continuous layout puts every system on page 0");
}

void checkFadeInAndFadeOutHairpins() {
  std::vector<Event> events;
  for (int i = 0; i < 8; ++i) events.push_back(noteEvent(i * 48, 60 + i, 48));
  // Initial volume and low expression, then a 96-tick fade-in (crescendo) at tick 0 -> 96,
  // and a 96-tick fade-out (diminuendo) at tick 192 -> 288.
  Event vol = controlEvent(0, 0xA3, 100, 0);
  vol.operandBytes = 1;
  events.push_back(vol);
  Event exprLow = controlEvent(0, 0xA8, 20, 0);
  exprLow.operandBytes = 1;
  events.push_back(exprLow);
  events.push_back(controlEvent(0, 0xA9, 96, 120));    // ExpressionFade to 120 over 96 ticks (fade-in)
  events.push_back(controlEvent(192, 0xA9, 96, 16));   // ExpressionFade to 16 over 96 ticks (fade-out)

  Sequence seq = makeSong(events, true);
  std::stable_sort(seq.tracks[0].events.begin(), seq.tracks[0].events.end(),
                   [](const Event& a, const Event& b) { return a.tick < b.tick; });
  for (std::size_t i = 0; i < seq.tracks[0].events.size(); ++i) {
    seq.tracks[0].events[i].offset = static_cast<std::uint32_t>(i * 4 + 16);
  }

  const auto annotations = akseq::view::scoreAnnotations(seq, 0, true);
  const auto crescIt = std::find_if(annotations.begin(), annotations.end(), [](const ScoreAnnotation& a) {
    return a.glyph == ScoreSymbol::HairpinCrescendo;
  });
  const auto dimIt = std::find_if(annotations.begin(), annotations.end(), [](const ScoreAnnotation& a) {
    return a.glyph == ScoreSymbol::HairpinDiminuendo;
  });
  check(crescIt != annotations.end(), "fade-in produces a HairpinCrescendo annotation");
  check(dimIt != annotations.end(), "fade-out produces a HairpinDiminuendo annotation");
  if (crescIt != annotations.end()) {
    check(crescIt->tick == 0 && crescIt->endTick == 96,
          "fade-in HairpinCrescendo carries both start tick (0) and landing endTick (96)");
  }
  if (dimIt != annotations.end()) {
    check(dimIt->tick == 192 && dimIt->endTick == 288,
          "fade-out HairpinDiminuendo carries both start tick (192) and landing endTick (288)");
  }
}

}  // namespace

int main() {
  std::printf("score layout checks (docs/149)\n");
  checkQuarterScale();
  checkLongNoteIsTied();
  checkCrossBarTie();
  checkRestsFillGaps();
  checkEighthBeams();
  checkDeclaredMeter();
  checkInstrumentGrouping();
  checkAutoClefAndGrand();
  checkVibratoAnnotation();
  checkOpcodeDoesNotDecideSymbol();
  checkSystemStateSaysWhenMeterIsAssumed();
  checkProgramChangeDirection();
  checkKeySignatureEstimator();
  checkAutoKeySignatureOnLayout();
  checkTripletsArePrinted();
  checkQuarterNoteTripletsAndTripletsWithRests();
  checkSystemBoundaryIsInclusive();
  checkRhythmResolutionScaling();
  checkMultiSystemMeasureCoordinates();
  checkEmptySongIsNotACrash();
  checkLetterPagination();
  checkFadeInAndFadeOutHairpins();
  std::printf("%d check(s), %d failure(s)\n", g_checks, g_failures);
  return g_failures == 0 ? 0 : 1;
}
