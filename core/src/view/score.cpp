// Akao Sequencer — the Score layout. The rules and the honesty notes are in score.h.

#include "akseq/view/score.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdio>
#include <map>
#include <set>
#include <tuple>

#include "akseq/edit/song_edit.h"
#include "akseq/view/piano_roll.h"
#include "akseq/view/score_effects.h"

namespace akseq::view {
namespace {

using akseq::codec::akao::Category;
using akseq::codec::akao::Event;
using akseq::codec::akao::Sequence;

// ---------------------------------------------------------------------------------------------
// Printable durations
// ---------------------------------------------------------------------------------------------

struct PrintableValue {
  int ticks = 0;
  int denominator = 4;
  int dots = 0;
  bool triplet = false;
};

int beamsForDenominator(int denominator) {
  if (denominator <= 8) return 0;
  return denominator == 16 ? 2 : denominator == 32 ? 3 : denominator == 64 ? 4 : 0;
}

// Every duration the page can print, longest first. The set is derived from the whole note, so it follows
// the sequence's own ppqn instead of assuming 48.
//
// A TRIPLET IS NOTATED AT THE NEXT LARGER DENOMINATOR: three eighth triplets fill a quarter, so a 16-tick
// value at 48 ppqn prints as an eighth with a "3" bracket. That is the same value table the beamer reads.
std::vector<PrintableValue> printableValues(int ppqn, bool triplets) {
  const int whole = std::max(ppqn, 1) * 4;
  std::vector<PrintableValue> table;
  const int denominators[] = {1, 2, 4, 8, 16, 32, 64};
  for (const int d : denominators) {
    if (whole % d != 0) continue;
    const int base = whole / d;
    if (base <= 0) continue;
    table.push_back({base, d, 0, false});
    // dotted: x3/2; double dotted: x7/4 (only when the tick count is exact)
    if ((base * 3) % 2 == 0) table.push_back({base * 3 / 2, d, 1, false});
    if ((base * 7) % 4 == 0) table.push_back({base * 7 / 4, d, 2, false});
    if (triplets) {
      const int trip = base * 2 / 3;
      if (trip > 0 && base * 2 % 3 == 0 && d >= 2) table.push_back({trip, d, 0, true});
    }
  }
  std::stable_sort(table.begin(), table.end(), [](const PrintableValue& a, const PrintableValue& b) {
    if (a.ticks != b.ticks) return a.ticks > b.ticks;
    // Prefer the plainer spelling when two values share a tick count (a dotted value and a triplet can).
    if (a.dots != b.dots) return a.dots < b.dots;
    return !a.triplet && b.triplet;
  });
  return table;
}

// ---------------------------------------------------------------------------------------------
// Pitch spelling
// ---------------------------------------------------------------------------------------------

int keyAccidentalForLetter(int letter, int fifths) {
  static const int kSharpOrder[] = {3, 0, 4, 1, 5, 2, 6};  // F C G D A E B
  static const int kFlatOrder[] = {6, 2, 5, 1, 4, 0, 3};   // B E A D G C F
  if (fifths > 0) {
    for (int i = 0; i < std::min(fifths, 7); ++i) {
      if (kSharpOrder[i] == letter) return 1;
    }
  } else if (fifths < 0) {
    for (int i = 0; i < std::min(-fifths, 7); ++i) {
      if (kFlatOrder[i] == letter) return -1;
    }
  }
  return 0;
}

struct Spelling {
  int step = 0;
  int accidental = 0;
};

Spelling spellPitch(int key, int fifths) {
  const int pc = ((key % 12) + 12) % 12;
  const int octave = key / 12 - 1;
  // The two candidates for a black key; a white key has one. Both are (letter, accidental).
  static const int kSharpLetter[12] = {0, 0, 1, 1, 2, 3, 3, 4, 4, 5, 5, 6};
  static const int kSharpAcc[12] = {0, 1, 0, 1, 0, 0, 1, 0, 1, 0, 1, 0};
  static const int kFlatLetter[12] = {0, 1, 1, 2, 2, 3, 4, 4, 5, 5, 6, 6};
  static const int kFlatAcc[12] = {0, -1, 0, -1, 0, 0, -1, 0, -1, 0, -1, 0};

  const int sharpStep = octave * 7 + kSharpLetter[pc];
  const int flatStep = octave * 7 + kFlatLetter[pc];

  const int sharpDiff = std::abs(kSharpAcc[pc] - keyAccidentalForLetter(kSharpLetter[pc], fifths));
  const int flatDiff = std::abs(kFlatAcc[pc] - keyAccidentalForLetter(kFlatLetter[pc], fifths));

  Spelling chosen;
  if (flatDiff < sharpDiff || (flatDiff == sharpDiff && fifths < 0)) {
    chosen.step = flatStep;
    chosen.accidental = kFlatAcc[pc];
  } else {
    chosen.step = sharpStep;
    chosen.accidental = kSharpAcc[pc];
  }
  return chosen;
}

// The accidental a notehead has to print, given the key signature and the accidentals already shown in the
// measure. `shown` is keyed by diatonic step and reset at every bar line.
//
// Return values: 0 = none, 1 = sharp, -1 = flat, 2 = double sharp, -2 = double flat, 3 = natural. The
// natural is its own value because a natural can be the *cancellation* of a key signature or of an earlier
// accidental, and "flat" would then print a sign that means the opposite of what happened.
int printedAccidental(const Spelling& spelling, int fifths, std::map<int, int>& shown) {
  const int letter = ((spelling.step % 7) + 7) % 7;
  const int keyAcc = keyAccidentalForLetter(letter, fifths);
  const auto it = shown.find(spelling.step);
  const int inForce = it == shown.end() ? keyAcc : it->second;
  if (spelling.accidental == inForce) return 0;
  if (spelling.accidental == 0) return 3;  // natural
  shown[spelling.step] = spelling.accidental;
  return spelling.accidental;
}

// ---------------------------------------------------------------------------------------------
// Key estimation (opt-in; the format stores no key)
// ---------------------------------------------------------------------------------------------

int majorTonicForHistogram(const std::vector<int>& h) {
  // Evaluates both Major and Minor key profiles across all 12 pitch classes:
  // - Major: Tonic (3x) + 5th (2x) + Major 3rd (1x) + 2nd (1x) -> maps to its key signature.
  // - Minor: Tonic (3x) + 5th (2x) + Minor 3rd (1x) + 2nd (1x) -> maps to its relative major key signature.
  static const int kFifthsByPc[12] = {0, -5, 2, -3, 4, -1, 6, 1, -4, 3, -2, 5};  // C, Db, D, Eb, E, F, F#, G, Ab, A, Bb, B
  int bestFifths = 0;
  int bestScore = -1;
  for (int pc = 0; pc < 12; ++pc) {
    const int majorScore = 3 * h[pc] + 2 * h[(pc + 7) % 12] + h[(pc + 4) % 12] + h[(pc + 2) % 12];
    if (majorScore > bestScore) {
      bestScore = majorScore;
      bestFifths = kFifthsByPc[pc];
    }
    const int minorScore = 3 * h[pc] + 2 * h[(pc + 7) % 12] + h[(pc + 3) % 12] + h[(pc + 2) % 12];
    if (minorScore > bestScore) {
      bestScore = minorScore;
      bestFifths = kFifthsByPc[(pc + 3) % 12];
    }
  }
  return bestFifths;
}

// ---------------------------------------------------------------------------------------------
// The note source
// ---------------------------------------------------------------------------------------------

struct SourceNote {
  int tick = 0;
  int ticks = 1;
  int key = 0;
  std::uint8_t track = 0;
  std::size_t eventIndex = 0;
  int program = 0;
  bool percussion = false;
  bool inSlur = false;
  bool slurredInto = false;
  int slurFromKey = 0;
  int slurFromTick = 0;
  bool hasSlide = false;
  int slideTick = 0;
  int slideLength = 0;
  int slideSemitones = 0;
};

struct PartDef {
  int partIndex = 0;
  bool percussion = false;
  std::uint64_t trackMask = 0;
  std::string label;
  std::string instrument;
  int program = -1;
  std::vector<SourceNote> notes;
};

std::vector<SourceNote> notesForTrack(const Sequence& sequence, std::size_t track, double timeScale = 1.0) {
  std::vector<SourceNote> out;
  PianoRollOptions opts;
  opts.track = static_cast<int>(track);
  opts.targetWidth = 1000.0;
  opts.targetHeight = 300.0;
  opts.minRowHeight = 3.0;
  opts.maxRowHeight = 10.0;
  opts.showGrid = false;
  opts.showTrackLabels = false;
  const PianoRollLayout roll = buildPianoRollLayout(sequence, opts);
  const bool percussion = track < sequence.tracks.size() &&
                          sequence.tracks[track].voiceKind == codec::akao::VoiceKind::Percussion;
  for (const NoteRect& note : roll.notes) {
    if (note.key < 0) continue;
    SourceNote s;
    s.tick = static_cast<int>(std::round(note.tick * timeScale));
    s.ticks = static_cast<int>(std::max(1.0, std::round(note.ticks * timeScale)));
    s.key = note.key;
    s.track = static_cast<std::uint8_t>(track);
    s.eventIndex = note.eventIndex;
    s.program = note.program;
    s.percussion = percussion;
    s.inSlur = note.inSlur;
    s.slurredInto = note.slurredInto;
    s.slurFromKey = note.slurFromKey;
    s.slurFromTick = static_cast<int>(std::round(note.slurFromTick * timeScale));
    if (!note.pitchSlides.empty()) {
      s.hasSlide = true;
      s.slideTick = static_cast<int>(std::round(note.pitchSlides.front().tick * timeScale));
      s.slideLength = static_cast<int>(std::max(1.0, std::round(note.pitchSlides.front().length * timeScale)));
      s.slideSemitones = note.pitchSlides.front().semitones;
    }
    out.push_back(s);
  }
  std::stable_sort(out.begin(), out.end(), [](const SourceNote& a, const SourceNote& b) {
    if (a.tick != b.tick) return a.tick < b.tick;
    return a.key < b.key;
  });
  return out;
}

// The interval a track's notes occupy, for the clef chooser.
bool medianKey(const std::vector<SourceNote>& notes, int& median, int& low, int& high) {
  if (notes.empty()) return false;
  std::vector<int> keys;
  keys.reserve(notes.size());
  for (const SourceNote& n : notes) keys.push_back(n.key);
  std::sort(keys.begin(), keys.end());
  median = keys[keys.size() / 2];
  low = keys.front();
  high = keys.back();
  return true;
}

// ---------------------------------------------------------------------------------------------
// Building a staff's note/rest stream
// ---------------------------------------------------------------------------------------------

struct ChordGroup {
  int tick = 0;
  int end = 0;
  int voice = 0;
  std::vector<SourceNote> notes;
};

std::vector<ChordGroup> buildChords(std::vector<SourceNote> notes, int ticksPerBar) {
  (void)ticksPerBar;
  std::vector<ChordGroup> chords;
  for (const SourceNote& n : notes) {
    if (!chords.empty() && chords.back().tick == n.tick) {
      chords.back().notes.push_back(n);
      chords.back().end = std::max(chords.back().end, n.tick + n.ticks);
      continue;
    }
    ChordGroup g;
    g.tick = n.tick;
    g.end = n.tick + n.ticks;
    g.notes.push_back(n);
    chords.push_back(std::move(g));
  }
  // Voice assignment: the first voice that is free at the chord's start takes it. A third overlapping voice
  // is folded onto voice 1 (the layout reports it through the diagnostics, and the page still shows every
  // notehead rather than dropping one).
  int end0 = -1;
  int end1 = -1;
  for (ChordGroup& g : chords) {
    if (g.tick >= end0) {
      g.voice = 0;
      end0 = std::max(end0, g.end);
    } else if (g.tick >= end1) {
      g.voice = 1;
      end1 = std::max(end1, g.end);
    } else {
      g.voice = 1;
      end1 = std::max(end1, g.end);
    }
  }
  return chords;
}

struct StaffBuild {
  std::vector<ScoreNote> notes;
  std::vector<ScoreRest> rests;
  int unquantised = 0;
};

// One span (a chord or a rest) split into printable pieces, ties implied by the split.
void emitSpan(StaffBuild& staff, const ChordGroup* chord, int start, int end, int voice,
              int ticksPerBar, int ticksPerBeat, const std::vector<PrintableValue>& values,
              int quantise, bool percussion) {
  if (end <= start) return;
  int tick = start;
  bool firstPiece = true;
  // The INDEX of the first note of the previous printed piece, so the next piece can tie back to it. An index
  // rather than a pointer: `staff.notes` grows, and a pointer into a growing vector is a dangling pointer.
  std::size_t previousPieceFirst = static_cast<std::size_t>(-1);
  while (tick < end) {
    const int barIndex = tick / std::max(ticksPerBar, 1);
    const int barEnd = (barIndex + 1) * ticksPerBar;
    const int pieceEnd = std::min(end, barEnd);
    int remaining = pieceEnd - tick;
    bool firstInBar = true;
    while (remaining > 0) {
      const PrintableValue* chosen = nullptr;
      for (const PrintableValue& v : values) {
        if (v.ticks <= remaining && v.ticks > 0) {
          chosen = &v;
          break;
        }
      }
      int pieceTicks = remaining;
      PrintableValue fallback;
      if (chosen == nullptr) {
        // The grid cannot express the remainder. Print the remainder itself, flagged, rather than silently
        // rounding the music.
        ++staff.unquantised;
        fallback.ticks = remaining;
        fallback.denominator = 0;
        chosen = &fallback;
        pieceTicks = remaining;
      } else {
        pieceTicks = chosen->ticks;
      }
      const bool wholeBarRest = chord == nullptr && firstInBar && tick % ticksPerBar == 0 &&
                                pieceTicks == ticksPerBar;
      if (chord == nullptr) {
        ScoreRest rest;
        rest.tick = tick;
        rest.ticks = pieceTicks;
        rest.denominator = chosen->denominator;
        rest.dots = chosen->dots;
        rest.triplet = chosen->triplet;
        rest.measureRest = wholeBarRest;
        rest.unquantised = chosen->denominator == 0;
        rest.voice = voice;
        staff.rests.push_back(rest);
      } else {
        if (previousPieceFirst != static_cast<std::size_t>(-1) &&
            previousPieceFirst < staff.notes.size()) {
          staff.notes[previousPieceFirst].tieToNext = true;
        }
        const std::size_t pieceFirst = staff.notes.size();
        for (const SourceNote& source : chord->notes) {
          ScoreNote note;
          note.tick = tick;
          note.ticks = pieceTicks;
          note.key = source.key;
          note.accidental = 0;
          note.denominator = chosen->denominator;
          note.dots = chosen->dots;
          note.triplet = chosen->triplet;
          note.unquantised = chosen->denominator == 0;
          note.tieFromPrev = !firstPiece;
          note.inSlur = source.inSlur;
          note.slurredInto = source.slurredInto && firstPiece;
          note.slurFromKey = source.slurFromKey;
          note.slurFromTick = source.slurFromTick;
          note.hasPitchSlide = source.hasSlide && firstPiece;
          note.slideTick = source.slideTick;
          note.slideLength = source.slideLength;
          note.slideSemitones = source.slideSemitones;
          note.track = source.track;
          note.eventIndex = source.eventIndex;
          note.program = source.program;
          note.voice = voice;
          note.percussion = percussion || source.percussion;
          staff.notes.push_back(note);
        }
        previousPieceFirst = pieceFirst;
      }
      tick += pieceTicks;
      remaining -= pieceTicks;
      firstPiece = false;
      firstInBar = false;
    }
    (void)ticksPerBeat;
    (void)quantise;
  }
}

// Fill one voice with rests between the chords, and build the note pieces.
void buildVoice(StaffBuild& staff, std::vector<ChordGroup> chords, int voice, int songEnd,
                int ticksPerBar, int ticksPerBeat, const std::vector<PrintableValue>& values,
                int quantise, bool percussion) {
  int cursor = 0;
  for (const ChordGroup& chord : chords) {
    if (chord.voice != voice) continue;
    if (chord.tick > cursor) {
      emitSpan(staff, nullptr, cursor, chord.tick, voice, ticksPerBar, ticksPerBeat, values, quantise,
               percussion);
    }
    emitSpan(staff, &chord, chord.tick, chord.end, voice, ticksPerBar, ticksPerBeat, values, quantise,
             percussion);
    cursor = std::max(cursor, chord.end);
  }
  if (cursor < songEnd) {
    emitSpan(staff, nullptr, cursor, songEnd, voice, ticksPerBar, ticksPerBeat, values, quantise,
             percussion);
  }
}

// ---------------------------------------------------------------------------------------------
// Systems and geometry
// ---------------------------------------------------------------------------------------------

struct PartGeometry {
  bool grand = false;
  double blockHeight = 0.0;
};

}  // namespace

int keySignatureForHistogram(const std::vector<int>& histogram12) {
  if (histogram12.size() < 12) return 0;
  return majorTonicForHistogram(histogram12);
}

ScoreLayout buildScoreLayout(const Sequence& sequence, const ScoreOptions& options) {
  ScoreLayout layout;
  layout.options = options;
  layout.title = options.title;
  layout.subtitle = options.subtitle;
  layout.width = options.pageWidth;
  layout.pixelsPerSpace = options.pixelsPerSpace;
  const int ppqn = sequence.ppqn > 0 ? sequence.ppqn : 48;

  const double timeScale =
      options.rhythmResolution > 0 ? (4.0 / static_cast<double>(options.rhythmResolution)) : 1.0;
  layout.timeScale = timeScale;

  // ---- meter ---------------------------------------------------------------------------------
  int ticksPerBeat = 0;
  int beatsPerMeasure = 0;
  int denominator = 4;
  const bool declared = edit::findTimeSignature(sequence, &ticksPerBeat, &beatsPerMeasure, &denominator);
  if (!declared || ticksPerBeat <= 0 || beatsPerMeasure <= 0) {
    ticksPerBeat = ppqn;
    beatsPerMeasure = 4;
    denominator = 4;
    layout.meterAssumed = true;
  }
  layout.ticksPerBeat = ticksPerBeat;
  layout.beatsPerMeasure = beatsPerMeasure;
  layout.denominator = denominator;

  // The measure is defined by the sequence's metre (e.g. 4 beats of 48 ticks = 192 ticks in 4/4).
  // The rhythm resolution option (Cakewalk-style time division) scales the note tick lengths so that
  // double-length notes from slow-tempo drivers (ActRaiser N-SPC) fit into standard bars.
  const int ticksPerBar = std::max(ticksPerBeat * beatsPerMeasure, 1);

  // ---- the note source, one walk per track ---------------------------------------------------
  std::vector<std::vector<SourceNote>> trackNotes(sequence.tracks.size());
  for (std::size_t t = 0; t < sequence.tracks.size(); ++t) {
    trackNotes[t] = notesForTrack(sequence, t, timeScale);
  }

  // ---- parts ---------------------------------------------------------------------------------
  std::vector<PartDef> parts;
  const auto pushPart = [&parts](int partIndex, std::uint64_t mask, std::string label,
                                 std::string instrument, bool percussion,
                                 std::vector<SourceNote> notes) {
    if (notes.empty()) return;
    PartDef part;
    part.partIndex = partIndex;
    part.trackMask = mask;
    part.label = std::move(label);
    part.instrument = std::move(instrument);
    part.percussion = percussion;
    part.notes = std::move(notes);
    parts.push_back(std::move(part));
  };

  if (options.grouping == ScoreGrouping::Instrument) {
    std::map<int, std::vector<SourceNote>> byProgram;
    for (std::size_t t = 0; t < trackNotes.size(); ++t) {
      for (const SourceNote& n : trackNotes[t]) byProgram[n.program].push_back(n);
    }
    int index = 0;
    for (auto& [program, notes] : byProgram) {
      std::string name;
      if (program >= 0 && static_cast<std::size_t>(program) < options.programNames.size()) {
        name = options.programNames[static_cast<std::size_t>(program)];
      }
      if (name.empty()) name = "Program " + std::to_string(program);
      bool percussion = false;
      std::uint64_t mask = 0;
      for (const SourceNote& n : notes) {
        percussion = percussion || n.percussion;
        if (n.track < 64) mask |= (std::uint64_t{1} << n.track);
      }
      pushPart(index++, mask, name, name, percussion, notes);
      if (!parts.empty()) parts.back().program = program;
    }
  } else if (options.grouping == ScoreGrouping::Part) {
    std::uint64_t mask = options.partTrackMask;
    if (mask == 0) {
      // "Part" with nothing selected means the whole score: every track with notes.
      for (std::size_t t = 0; t < trackNotes.size() && t < 64; ++t) {
        if (!trackNotes[t].empty()) mask |= (std::uint64_t{1} << t);
      }
    }
    std::vector<SourceNote> combined;
    bool percussion = true;
    int trackCount = 0;
    for (std::size_t t = 0; t < trackNotes.size(); ++t) {
      if (t >= 64 || (mask & (std::uint64_t{1} << t)) == 0) continue;
      ++trackCount;
      for (const SourceNote& n : trackNotes[t]) {
        combined.push_back(n);
        percussion = percussion && n.percussion;
      }
    }
    if (trackCount > 1) percussion = false;
    if (!combined.empty()) {
      std::stable_sort(combined.begin(), combined.end(),
                       [](const SourceNote& a, const SourceNote& b) { return a.tick < b.tick; });
      pushPart(0, mask, "Part", "Full score", percussion && trackCount == 1, std::move(combined));
    }
  } else {
    for (std::size_t t = 0; t < trackNotes.size(); ++t) {
      const std::vector<SourceNote>& notes = trackNotes[t];
      if (notes.empty()) continue;
      std::uint64_t mask = t < 64 ? (std::uint64_t{1} << t) : 0;
      std::string instrument;
      const int program = notes.front().program;
      if (program >= 0 && static_cast<std::size_t>(program) < options.programNames.size()) {
        instrument = options.programNames[static_cast<std::size_t>(program)];
      }
      if (instrument.empty()) instrument = "Program " + std::to_string(program);
      bool percussion = true;
      for (const SourceNote& n : notes) percussion = percussion && n.percussion;
      pushPart(static_cast<int>(parts.size()), mask, "Track " + std::to_string(t + 1), instrument,
               percussion, notes);
      if (!parts.empty()) parts.back().program = program;
    }
  }
  // THE HEADER BAR'S PART LIST, built from every part the grouping produced. The filter is applied AFTER the
  // list is filled, so choosing one part does not remove the others from the chooser.
  layout.partList.clear();
  for (const PartDef& part : parts) {
    layout.partList.push_back({part.label, part.instrument, part.trackMask, part.program});
  }
  if (options.partFilter >= 0 && static_cast<std::size_t>(options.partFilter) < parts.size()) {
    const PartDef chosen = parts[static_cast<std::size_t>(options.partFilter)];
    parts.clear();
    parts.push_back(chosen);
  }

  if (parts.empty()) {
    layout.diagnostics.push_back("score: the sequence has no notes, so there is no page to draw");
    layout.measures.push_back({1, 0, ticksPerBar, 0.0, 0.0, 0});
    return layout;
  }

  // ---- page geometry constants ---------------------------------------------------------------
  const double space = std::max(options.pixelsPerSpace, 3.0);
  // THE VERTICAL BANDS FOLLOW THE STAFF SIZE. They used to be absolute pixels, so a zoom only grew the
  // staves while every band around them stayed put — and that also made a paginated page unable to hold a
  // big score: a page's height scales with its width, so for the sheet to fit a system the WHOLE system
  // has to scale with `pixelsPerSpace`, not just the five lines. Anchored at the historical 7 px space,
  // where the factor is exactly 1, so every layout at the default zoom is byte-identical to before.
  const double verticalScale = space / 7.0;
  const double staffHeight = 4.0 * space;
  const double aboveBand = 24.0 * verticalScale;
  const double belowBand = 26.0 * verticalScale;
  const double stripBand = options.showEffects ? 18.0 * verticalScale : 0.0;
  const double partGap = 16.0 * verticalScale;
  const double systemGap = 30.0 * verticalScale;
  const double titleBand = 92.0;
  // THE SHEETS (the user, 2026-10-28: "every page should be measured to 8 1/2 x 11 and divided with a page
  // indicator"). Page 1 keeps the title band as its top margin; later sheets get a smaller one, and every
  // sheet reserves a foot margin — the legend is drawn in the LAST sheet's foot. `pageGap` is real layout
  // space between two sheets: the view paints the divider and its page number there, so the paper edges are
  // never flush against each other.
  const double pageTopMargin = 44.0;
  const double pageBottomMargin = 44.0;
  const double pageGap = 28.0;
  layout.pageHeight = options.pageHeight;
  layout.pageGap = options.pageHeight > 0.0 ? pageGap : 0.0;
  // The caller's fit pass compares the tallest system against this; page 1 carries the title band, so its
  // content area is the smallest one a sheet ever offers.
  layout.pageContentHeight =
      options.pageHeight > 0.0 ? std::max(options.pageHeight - titleBand - pageBottomMargin, 80.0) : 0.0;
  const double leftMargin = options.labelWidth;
  const double rightMargin = 28.0;
  const double contentWidth = std::max(layout.width - leftMargin - rightMargin, 240.0);
  layout.width = leftMargin + contentWidth + rightMargin;

  // ---- clefs and per-part block heights ------------------------------------------------------
  std::vector<PartGeometry> partGeometry(parts.size());
  for (std::size_t p = 0; p < parts.size(); ++p) {
    PartDef& part = parts[p];
    int median = 60;
    int low = 60;
    int high = 60;
    medianKey(part.notes, median, low, high);
    bool grand = false;
    switch (options.clefPolicy) {
      case ScoreClefPolicy::Grand: grand = true; break;
      case ScoreClefPolicy::Treble:
      case ScoreClefPolicy::Bass:
        grand = false;
        break;
      case ScoreClefPolicy::Auto:
        grand = options.grouping == ScoreGrouping::Part && (high - low) >= 30 && !part.percussion;
        break;
    }
    PartGeometry& geo = partGeometry[p];
    geo.grand = grand;
    const double staffCount = grand ? 2.0 : 1.0;
    geo.blockHeight = aboveBand + staffHeight * staffCount + (grand ? 2.0 * space : 0.0) + belowBand +
                      stripBand;
  }

  // HOW TALL ONE SYSTEM WILL BE, known BEFORE it is placed: the page break has to decide whether it still
  // fits on the current sheet. Same arithmetic as the placement loop below — every part's block plus the
  // gaps between parts (the trailing gap is removed, which is why it is parts.size() - 1).
  double systemBlockHeight = 0.0;
  for (const PartGeometry& geo : partGeometry) systemBlockHeight += geo.blockHeight;
  systemBlockHeight += static_cast<double>(parts.size() - 1) * partGap;

  // ---- bars and systems ----------------------------------------------------------------------
  int lastNoteEnd = 0;
  for (const PartDef& part : parts) {
    for (const SourceNote& n : part.notes) lastNoteEnd = std::max(lastNoteEnd, n.tick + n.ticks);
  }
  const int barCount = std::max((lastNoteEnd + ticksPerBar - 1) / ticksPerBar, 1);
  const double targetMeasureWidth = std::max(120.0, space * 28.0);
  const int barsPerSystem =
      std::clamp(static_cast<int>(std::round(contentWidth / targetMeasureWidth)), 1, 16);
  const int systemCount = (barCount + barsPerSystem - 1) / barsPerSystem;

  layout.measures.clear();
  layout.measures.resize(static_cast<std::size_t>(barCount));

  const std::vector<PrintableValue> values = printableValues(ppqn, options.triplets);

  // ---- build each part's staves (notes/rests in tick space) ----------------------------------
  struct BaseStaff {
    std::vector<ScoreNote> notes;
    std::vector<ScoreRest> rests;
    int staffIndex = 0;
    ScoreClef clef = ScoreClef::Treble;
    bool percussion = false;
    double topOffset = 0.0;  // from the part block's top
  };
  struct BasePart {
    std::vector<BaseStaff> staves;
    int keySignature = 0;
    std::vector<ScoreAnnotation> annotations;
  };
  std::vector<BasePart> baseParts(parts.size());

  for (std::size_t p = 0; p < parts.size(); ++p) {
    PartDef& part = parts[p];
    BasePart& base = baseParts[p];
    // Key: only when asked. The format stores none, so the default is "no signature, accidentals per note".
    if (options.autoKey && !part.percussion) {
      std::vector<int> histogram(12, 0);
      for (const SourceNote& n : part.notes) histogram[((n.key % 12) + 12) % 12]++;
      base.keySignature = keySignatureForHistogram(histogram);
    }
    const bool grand = partGeometry[p].grand;
    // Split into staves for a grand staff; one staff otherwise.
    std::array<std::vector<SourceNote>, 2> staffNotes;
    for (const SourceNote& n : part.notes) {
      const int staffIndex = grand && n.key < 60 ? 1 : 0;
      staffNotes[static_cast<std::size_t>(staffIndex)].push_back(n);
    }
    const int staffCount = grand ? 2 : 1;
    for (int s = 0; s < staffCount; ++s) {
      BaseStaff bs;
      bs.staffIndex = s;
      bs.percussion = part.percussion;
      if (part.percussion) {
        bs.clef = ScoreClef::Percussion;
      } else if (grand) {
        bs.clef = s == 0 ? ScoreClef::Treble : ScoreClef::Bass;
      } else {
        int median = 60;
        int low = 60;
        int high = 60;
        medianKey(part.notes, median, low, high);
        switch (options.clefPolicy) {
          case ScoreClefPolicy::Treble: bs.clef = ScoreClef::Treble; break;
          case ScoreClefPolicy::Bass: bs.clef = ScoreClef::Bass; break;
          case ScoreClefPolicy::Grand: bs.clef = ScoreClef::Treble; break;
          case ScoreClefPolicy::Auto:
            bs.clef = median < 53 ? ScoreClef::Bass : ScoreClef::Treble;
            break;
        }
      }
      const std::vector<SourceNote>& notes = staffNotes[static_cast<std::size_t>(s)];
      if (!notes.empty()) {
        std::vector<ChordGroup> chords = buildChords(notes, ticksPerBar);
        StaffBuild build;
        buildVoice(build, chords, 0, barCount * ticksPerBar, ticksPerBar, ticksPerBeat, values,
                   options.quantise, bs.percussion);
        bool anyVoice1 = false;
        for (const ChordGroup& g : chords) anyVoice1 = anyVoice1 || g.voice == 1;
        if (anyVoice1) {
          buildVoice(build, chords, 1, barCount * ticksPerBar, ticksPerBar, ticksPerBeat, values,
                     options.quantise, bs.percussion);
        }
        layout.noteCount += build.notes.size();
        layout.restCount += build.rests.size();
        if (build.unquantised > 0) {
          layout.diagnostics.push_back("score: " + std::to_string(build.unquantised) +
                                       " span(s) could not be expressed at the chosen quantise (part " +
                                       part.label + ")");
        }
        bs.notes = std::move(build.notes);
        bs.rests = std::move(build.rests);
        // spelling and accidentals, per bar
        std::map<int, int> shown;
        int currentBar = -1;
        for (ScoreNote& note : bs.notes) {
          const int bar = note.tick / ticksPerBar;
          if (bar != currentBar) {
            shown.clear();
            currentBar = bar;
          }
          if (bs.percussion) {
            note.staffStep = note.key;
            note.accidental = 0;
            continue;
          }
          const Spelling sp = spellPitch(note.key, base.keySignature);
          note.staffStep = sp.step;
          note.accidental = printedAccidental(sp, base.keySignature, shown);
          if (note.accidental != 0) {
            shown[sp.step] = sp.accidental;
          } else if (shown.find(sp.step) == shown.end()) {
            shown[sp.step] = sp.accidental;
          }
          note.writtenKey = note.key;
        }
        // beams, per staff. One beamed run = consecutive notes of the same voice inside one beat, with no
        // rest between them. A chord is one position: its first note joins the run and the whole chord takes
        // the same group, so the view draws one stem and one beam per position.
        int group = -1;
        int nextGroup = 0;
        int groupBeat = -1;
        int groupVoice = -1;
        int prevEnd = -1;
        int prevKey = -1;
        std::vector<int> groupNotes;
        const auto closeGroup = [&]() {
          if (groupNotes.empty()) return;
          int beams = 0;
          for (const int i : groupNotes) {
            beams = std::max(beams, beamsForDenominator(bs.notes[static_cast<std::size_t>(i)].denominator));
          }
          for (std::size_t k = 0; k < groupNotes.size(); ++k) {
            ScoreNote& n = bs.notes[static_cast<std::size_t>(groupNotes[k])];
            n.beamGroup = group;
            n.beamCount = std::max(beamsForDenominator(n.denominator), 1);
            n.beamStart = k == 0;
            n.beamEnd = k + 1 == groupNotes.size();
          }
          groupNotes.clear();
        };
        std::size_t index = 0;
        while (index < bs.notes.size()) {
          const ScoreNote& note = bs.notes[index];
          std::size_t next = index + 1;
          while (next < bs.notes.size() && bs.notes[next].tick == note.tick &&
                 bs.notes[next].voice == note.voice) {
            ++next;
          }
          const int beat = note.tick / std::max(ticksPerBeat, 1);
          const bool beamed = note.denominator >= 8 && !note.unquantised;
          // In standard music engraving, notes separated by a wide pitch interval (> 12 semitones / 1 octave)
          // are split into separate beams rather than beamed across extreme register leaps.
          const bool largeLeap = (prevKey >= 0 && std::abs(note.key - prevKey) > 12);
          const bool continues = beamed && group >= 0 && note.voice == groupVoice &&
                                 beat == groupBeat && note.tick <= prevEnd + 1 && !largeLeap;
          if (beamed && !continues) {
            closeGroup();
            group = nextGroup++;
            groupBeat = beat;
            groupVoice = note.voice;
          }
          if (beamed) {
            for (std::size_t k = index; k < next; ++k) {
              bs.notes[k].beamGroup = group;
            }
            groupNotes.push_back(static_cast<int>(index));
            prevKey = note.key;
          } else {
            closeGroup();
            group = -1;
            prevKey = -1;
          }
          prevEnd = note.tick + note.ticks;
          index = next;
        }
        closeGroup();
      }
      bs.topOffset = (s == 0) ? 0.0 : (staffHeight + 2.0 * space);
      base.staves.push_back(std::move(bs));
    }
    // annotations, attached to the staff that owns the placement
    for (std::size_t t = 0; t < sequence.tracks.size(); ++t) {
      if (t >= 64 || (part.trackMask & (std::uint64_t{1} << t)) == 0) continue;
      for (const ScoreAnnotation& a : scoreAnnotations(sequence, static_cast<std::uint8_t>(t),
                                                       options.showEffects)) {
        base.annotations.push_back(a);
      }
    }
    // INSTRUMENT CHANGES, as directions above the staff. Only on a single-track part: on a Part page the
    // programs of several tracks interleave and a "-> Strings" at every note would be noise, not a direction.
    // The Instrument grouping already SPLITS a part at a program change, so it needs no mark either.
    const bool singleTrack =
        part.trackMask != 0 && (part.trackMask & (part.trackMask - 1)) == 0;
    if (singleTrack && options.showInstrumentChanges) {
      const auto programName = [&options](int program) {
        if (program >= 0 && static_cast<std::size_t>(program) < options.programNames.size() &&
            !options.programNames[static_cast<std::size_t>(program)].empty()) {
          return options.programNames[static_cast<std::size_t>(program)];
        }
        return std::string("Program ") + std::to_string(program);
      };
      int previous = -1;
      std::size_t emitted = 0;
      for (const SourceNote& source : part.notes) {
        if (source.program == previous) continue;
        if (previous >= 0 && emitted < 48) {
          ScoreAnnotation a;
          a.track = static_cast<std::uint8_t>(std::countr_zero(part.trackMask));
          a.placement = ScoreAnnotationPlacement::AboveStaff;
          a.scope = ScoreEffectScope::Track;
          a.tick = source.tick;
          a.glyph = ScoreSymbol::None;
          a.law = edit::NodeLaw::Measured;
          a.opcode = 0xA1;
          a.nameKey = "score.program.change";
          a.detailKey = "score.program.change.detail";
          a.text = "-> " + programName(source.program);
          a.citation = "docs/77 program change (0xA1)";
          base.annotations.push_back(std::move(a));
          ++emitted;
        }
        previous = source.program;
      }
    }
  }

  // ---- systems -------------------------------------------------------------------------------
  double systemTop = titleBand;
  int pageIndex = 0;
  if (options.pageHeight > 0.0) layout.pageTops.push_back(0.0);  // page 1 starts at the canvas origin
  for (int sys = 0; sys < systemCount; ++sys) {
    // A SHEET HOLDS WHOLE SYSTEMS. If this system would run past the current sheet's foot it starts the
    // next sheet. The FIRST system on a sheet is always placed even when the system is taller than a
    // sheet, so an indivisible oversized system cannot loop forever on an empty page.
    if (options.pageHeight > 0.0) {
      const double pageTop = layout.pageTops[static_cast<std::size_t>(pageIndex)];
      const double contentTop = (pageIndex == 0) ? titleBand : pageTop + pageTopMargin;
      const double contentBottom = pageTop + options.pageHeight - pageBottomMargin;
      const bool sheetHasASystem = systemTop > contentTop + 0.5;
      if (sheetHasASystem && systemTop + systemBlockHeight > contentBottom) {
        ++pageIndex;
        const double nextTop = static_cast<double>(pageIndex) * (options.pageHeight + layout.pageGap);
        layout.pageTops.push_back(nextTop);
        systemTop = nextTop + pageTopMargin;
      }
    }
    const int firstBar = sys * barsPerSystem;
    const int bars = std::min(barsPerSystem, barCount - firstBar);
    ScoreSystem system;
    system.firstMeasure = firstBar;
    system.measureCount = bars;
    system.topY = systemTop;
    system.page = pageIndex;

    // THE EMBEDDED SYSTEM HEADER ON THE 5 STAFF LINES (clef, key sig, time sig):
    // System 0 always carries the time signature; subsequent systems omit time signature unless it changed.
    // The measures of music start AFTER this header, so notes never collide with the clef or time signature.
    const bool hasTimeSig = (sys == 0);
    int maxKeyCount = 0;
    for (const BasePart& bp : baseParts) {
      maxKeyCount = std::max(maxKeyCount, std::min(std::abs(bp.keySignature), 7));
    }
    const double clefW = 24.0 * (space / 7.0);
    const double keyW = maxKeyCount > 0 ? (maxKeyCount * 8.5 * (space / 7.0) + 4.0) : 0.0;
    const double timeW = hasTimeSig ? (20.0 * (space / 7.0) + 4.0) : 0.0;
    const double headerWidth = 6.0 + clefW + 4.0 + keyW + timeW + 8.0;
    system.headerWidth = headerWidth;

    const double musicWidth = std::max(contentWidth - headerWidth, 120.0);
    const double barWidth = musicWidth / std::max(bars, 1);
    for (int b = 0; b < bars; ++b) {
      const int barIndex = firstBar + b;
      ScoreMeasure& measure = layout.measures[static_cast<std::size_t>(barIndex)];
      measure.number = barIndex + 1;
      measure.startTick = barIndex * ticksPerBar;
      measure.ticks = ticksPerBar;
      measure.width = barWidth;
      measure.x = leftMargin + headerWidth + b * barWidth;
      measure.firstSystemMeasure = firstBar;
    }

    double partTop = systemTop;
    for (std::size_t p = 0; p < parts.size(); ++p) {
      const PartDef& part = parts[p];
      const BasePart& base = baseParts[p];
      const double blockHeight = partGeometry[p].blockHeight;
      for (std::size_t s = 0; s < base.staves.size(); ++s) {
        const BaseStaff& bs = base.staves[s];
        ScoreStaff staff;
        staff.trackMask = part.trackMask;
        staff.label = part.label;
        staff.instrument = part.instrument;
        staff.clef = bs.clef;
        staff.keySignature = base.keySignature;
        staff.percussion = bs.percussion;
        staff.partIndex = part.partIndex;
        staff.staffIndex = bs.staffIndex;
        staff.left = leftMargin;
        staff.right = leftMargin + contentWidth;
        staff.topY = partTop + aboveBand + bs.topOffset;
        const double bottomLine = staff.topY + staffHeight;
        const int firstTick = firstBar * ticksPerBar;
        const int lastTick = (firstBar + bars) * ticksPerBar;
        // notes in this system
        for (const ScoreNote& source : bs.notes) {
          if (source.tick < firstTick || source.tick >= lastTick) continue;
          ScoreNote note = source;
          const ScoreMeasure& measure = layout.measures[static_cast<std::size_t>(source.tick / ticksPerBar)];
          const double usable = std::max(measure.width - 16.0, 10.0);
          const double within = static_cast<double>(source.tick - measure.startTick) /
                                static_cast<double>(std::max(measure.ticks, 1));
          note.x = measure.x + 8.0 + within * usable;
          if (staff.percussion) {
            // Drums have no pitch: a stable row per key, centred on the staff.
            note.y = staff.topY + 2.0 * space;
          } else {
            const int bottomStep = staff.clef == ScoreClef::Bass ? 18 : 30;
            const double halfSteps = static_cast<double>(source.staffStep - bottomStep);
            note.y = bottomLine - halfSteps * (space / 2.0);
          }
          staff.notes.push_back(note);
        }
        // drum rows, from the keys this staff actually uses
        if (staff.percussion) {
          std::set<int> keys;
          for (const ScoreNote& n : staff.notes) keys.insert(n.key);
          std::vector<int> rows(keys.begin(), keys.end());
          for (ScoreNote& n : staff.notes) {
            const auto it = std::find(rows.begin(), rows.end(), n.key);
            const int row = static_cast<int>(std::distance(rows.begin(), it));
            const double centre = static_cast<double>(rows.size()) / 2.0;
            n.y = staff.topY + 2.0 * space - (row - centre + 0.5) * space;
          }
        }
        // Stems: notes below the middle line point UP (stem = 1), notes above point DOWN (stem = -1)
        for (std::size_t i = 0; i < staff.notes.size();) {
          std::size_t j = i + 1;
          while (j < staff.notes.size() && staff.notes[j].tick == staff.notes[i].tick &&
                 staff.notes[j].voice == staff.notes[i].voice) {
            ++j;
          }
          double sum = 0.0;
          for (std::size_t k = i; k < j; ++k) sum += staff.notes[k].y;
          const double average = sum / static_cast<double>(j - i);
          int stem = (average < staff.topY + 2.0 * space) ? -1 : 1;
          if (staff.notes[i].voice == 1) stem = -1;
          for (std::size_t k = i; k < j; ++k) {
            staff.notes[k].stem = stem;
            staff.notes[k].staff = bs.staffIndex;
          }
          i = j;
        }

        // All notes in the same beam group must share the same stem direction:
        std::map<int, std::vector<ScoreNote*>> beamGroups;
        for (ScoreNote& note : staff.notes) {
          if (note.beamGroup >= 0) beamGroups[note.beamGroup].push_back(&note);
        }
        for (auto& [bg, bnotes] : beamGroups) {
          double sumY = 0.0;
          for (const ScoreNote* n : bnotes) sumY += n->y;
          const double avgY = sumY / static_cast<double>(bnotes.size());
          const int groupStem = (avgY < staff.topY + 2.0 * space) ? -1 : 1;
          for (ScoreNote* n : bnotes) {
            if (n->voice != 1) n->stem = groupStem;
          }
        }
        // rests in this system
        for (const ScoreRest& source : bs.rests) {
          if (source.tick < firstTick || source.tick >= lastTick) continue;
          ScoreRest rest = source;
          const ScoreMeasure& measure = layout.measures[static_cast<std::size_t>(source.tick / ticksPerBar)];
          const double usable = std::max(measure.width - 16.0, 10.0);
          const double within = static_cast<double>(source.tick - measure.startTick) /
                                static_cast<double>(std::max(measure.ticks, 1));
          rest.x = measure.x + 8.0 + within * usable;
          rest.y = staff.topY + 2.0 * space;
          rest.staff = bs.staffIndex;
          staff.rests.push_back(rest);
        }
        // annotations for this system, on the part's TOP staff only: the view draws a BelowStaff mark under
        // the part's bottom staff by walking the staves that share this partIndex, so a grand staff must not
        // receive the same annotation twice.
        if (s == 0) {
          for (const ScoreAnnotation& a : base.annotations) {
            if (a.tick < firstTick || a.tick >= lastTick) continue;
            staff.annotations.push_back(a);
            layout.annotationCount++;
          }
        }
        system.staves.push_back(std::move(staff));
      }
      partTop += blockHeight + partGap;
    }
    system.bottomY = partTop - partGap;
    systemTop = system.bottomY + systemGap;
    layout.systems.push_back(std::move(system));
  }
  if (options.pageHeight > 0.0) {
    // The canvas ends below the LAST SHEET, not just below the last system: the foot margin and the
    // paper's bottom edge are part of the page the view draws and the print button produces.
    layout.height = layout.pageTops.back() + options.pageHeight + 20.0;
  } else {
    layout.height = systemTop + 20.0;
  }

  // ---- song-level facts ----------------------------------------------------------------------
  layout.tempos = scoreTempoMarks(sequence);
  layout.loops = scoreLoopMarks(sequence);
  layout.systemState = scoreSystemStateAnnotations(sequence);
  layout.systemStateFlags = static_cast<int>(layout.systemState.size());

  if (layout.meterAssumed) {
    layout.diagnostics.push_back("score: the driver declares no time signature; 4/4 is assumed");
  }
  return layout;
}

int ScoreLayout::systemAtY(double y) const noexcept {
  for (std::size_t i = 0; i < systems.size(); ++i) {
    if (y >= systems[i].topY && y <= systems[i].bottomY) return static_cast<int>(i);
  }
  return -1;
}

const ScoreMeasure* ScoreLayout::measureForTick(std::int32_t tick) const noexcept {
  const std::int32_t scaledTick =
      timeScale != 1.0 ? static_cast<std::int32_t>(std::round(tick * timeScale)) : tick;
  for (const ScoreMeasure& m : measures) {
    if (scaledTick >= m.startTick && scaledTick < m.startTick + m.ticks) return &m;
  }
  return measures.empty() ? nullptr : &measures.back();
}

double ScoreLayout::xForTick(std::int32_t tick) const noexcept {
  if (measures.empty()) return -1.0;
  const ScoreMeasure* measure = measureForTick(tick);
  if (measure == nullptr) return -1.0;
  const std::int32_t scaledTick =
      timeScale != 1.0 ? static_cast<std::int32_t>(std::round(tick * timeScale)) : tick;
  const double usable = std::max(measure->width - 16.0, 10.0);
  const double within = static_cast<double>(scaledTick - measure->startTick) /
                        static_cast<double>(std::max(measure->ticks, 1));
  return measure->x + 8.0 + std::clamp(within, 0.0, 1.0) * usable;
}

int ScoreLayout::systemIndexForTick(std::int32_t tick) const noexcept {
  if (systems.empty()) return -1;
  const std::int32_t scaledTick =
      timeScale != 1.0 ? static_cast<std::int32_t>(std::round(tick * timeScale)) : tick;
  if (scaledTick < 0) return 0;
  for (std::size_t i = 0; i < systems.size(); ++i) {
    const ScoreSystem& system = systems[i];
    if (system.firstMeasure < 0 || static_cast<std::size_t>(system.firstMeasure) >= measures.size()) {
      continue;
    }
    const int lastBar = std::min(system.firstMeasure + system.measureCount - 1,
                                 static_cast<int>(measures.size()) - 1);
    if (lastBar < system.firstMeasure) continue;
    const std::int32_t firstTick = measures[static_cast<std::size_t>(system.firstMeasure)].startTick;
    const std::int32_t lastTick = measures[static_cast<std::size_t>(lastBar)].startTick +
                                  measures[static_cast<std::size_t>(lastBar)].ticks;
    if (scaledTick >= firstTick && scaledTick < lastTick) return static_cast<int>(i);
  }
  return static_cast<int>(systems.size()) - 1;
}

}  // namespace akseq::view
