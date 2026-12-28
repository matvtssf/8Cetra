#include "akseq/view/piano_roll.h"

#include "akseq/edit/slur_spans.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <map>
#include <string>
#include <tuple>

namespace akseq::view {
namespace {

using codec::akao::Category;
using codec::akao::Event;
using codec::akao::Sequence;

constexpr std::array<const char*, 16> kTrackColours = {
    "#5ec8f2", "#f2a65e", "#8ef25e", "#f25e9e", "#c05ef2", "#f2e05e", "#5ef2c0", "#f27272",
    "#72a2f2", "#eff28e", "#9e5ef2", "#5ef28e", "#f25ec0", "#c0f25e", "#5ec0f2", "#f2be5e",
};

constexpr int kMarginLeft = 58;
constexpr int kMarginTop = 54;
constexpr int kMarginRight = 24;
constexpr int kMarginBottom = 78;

std::string formatInt(long long value) {
  char buffer[32];
  std::snprintf(buffer, sizeof(buffer), "%lld", value);
  return buffer;
}

std::string escapeXml(const std::string& text) {
  std::string out;
  out.reserve(text.size());
  for (const char c : text) {
    switch (c) {
      case '&': out += "&amp;"; break;
      case '<': out += "&lt;"; break;
      case '>': out += "&gt;"; break;
      case '"': out += "&quot;"; break;
      case '\'': out += "&apos;"; break;
      default: out += c; break;
    }
  }
  return out;
}

int clampInt(int value, int low, int high) {
  return value < low ? low : (value > high ? high : value);
}

}  // namespace

const char* trackColour(std::size_t track) noexcept {
  return kTrackColours[track % kTrackColours.size()];
}

PianoRollLayout buildPianoRollLayout(const Sequence& seq, const PianoRollOptions& options) {
  PianoRollLayout layout;
  layout.trackCount = seq.tracks.size();

  // --- gather notes ---------------------------------------------------------
  struct Raw {
    std::uint32_t tick;
    std::uint32_t duration;
    int key;
    std::size_t track;
    std::size_t eventIndex;
    int program = 0;
    // --- the slur figure, filled in below (see the note on NoteRect's own fields) ---------------
    bool inSlur = false;
    bool slurredInto = false;
    int slurFromKey = 0;
    std::uint32_t slurFromTick = 0;
    bool heldInto = false;
    std::uint32_t heldFromTick = 0;
    std::uint32_t heldToTick = 0;
    std::vector<NoteRect::PitchSlidePoint> slides;
    // THE VOICE'S SOUNDING SPAN, which is not the same as `tick + duration`: a tie holds the note past its
    // own written span, and the ties are collected as they are met (see `heldToTick`). The slides are
    // attached against THIS, below, because a slide is a statement about the sounding voice.
    [[nodiscard]] std::uint32_t soundEnd() const {
      const std::uint32_t ownEnd = tick + duration;
      return heldInto ? std::max(heldToTick, ownEnd) : ownEnd;
    }
  };
  std::vector<Raw> raw;
  // The slides, waiting for the walk to finish. A slide is met BEFORE the note it eventually lands on in
  // at least one real shape (`318`: note, `0xA4`, then its first tie), so attaching it during the walk
  // cannot work — the note's true end is not known until every tie has been seen.
  struct PendingSlide {
    std::size_t track;
    std::uint32_t tick;
    std::uint32_t length;
    int semitones;
  };
  std::vector<PendingSlide> slides;
  for (std::size_t t = 0; t < seq.tracks.size(); ++t) {
    const auto& events = seq.tracks[t].events;
    // THE PANE DRAWS ONE TRACK, SO THE WALK SKIPS THE REST. Every piece of state below — the tie
    // chain, the slide offset, the running program — is local to this track (declared inside the
    // loop), and a slide can only ever attach to a note of its own track, so skipping the others
    // cannot change the notes that come out. What it changes is the cost: the state machine, the
    // slide scan and the note emission are all O(selected track) instead of O(song), which is the
    // difference between a zoom step that rebuilds the layout in a few milliseconds and one that
    // walks every note of a 7800-note song per wheel notch. `lastTick` below keeps the SONG's span
    // so the geometry this layout reports does not move.
    const bool wanted = options.track < 0 || static_cast<int>(t) == options.track;
    if (!wanted) continue;
    // WHICH NOTE A TIE EXTENDS. A tie has no pitch of its own, so it can only lengthen the note before
    // it; a rest ends that, and a new note starts a new one. The commands in between do NOT end it — an
    // FF5 hold is literally written as `note, $D6 pitch slide, tie, $D6, tie, ...` (The Silent Beyond's
    // strings, track 4), so a tie that arrives after a control event still belongs to the last note.
    std::size_t lastNote = static_cast<std::size_t>(-1);
    // THE SLIDE OFFSET `0xA4`'s DELTAS HAVE ACCUMULATED TO, cleared at every note — the driver clears it
    // at a note-on, so the first slide on a note is measured from the note's own pitch.
    int slideOffset = 0;
    int currentProgram = 0;
    for (const Event& ev : events) {
      if (ev.opcode == 0xA1 || ev.opcode == 0xF2) {
        currentProgram = ev.operand;
        break;
      }
    }
    for (std::size_t i = 0; i < events.size(); ++i) {
      const Event& e = events[i];
      if (e.opcode == 0xA1 || e.opcode == 0xF2) {
        currentProgram = e.operand;
        continue;
      }
      if (e.opcode == 0xA4 || e.opcode == 0xD6) {
        // 0xA4 PitchSlide (FF7) and $D6 (its FF5 source) both carry (length, signed semitones). Recorded
        // and attached after the walk — see `PendingSlide`.
        //
        // `0xA4`'s SEMITONES ARE A DELTA, measured rather than assumed: docs/21 §17.1 traces the driver's
        // own siren (`318`: operands `+7 +5 -4`) and the pitch register lands at +7.00, +12.00 and +8.00
        // semitones, so each slide adds to the offset in force and a note-on clears it. Drawing the
        // operand as the note's target bent every slide after the first one to the wrong row — the siren
        // was drawn as a wobble around the note instead of the staircase the hardware plays. `$D6` is a
        // different driver's opcode and is left as its importer wrote it.
        PendingSlide slide;
        slide.track = t;
        slide.tick = static_cast<std::uint32_t>(std::max(e.tick, 0));
        slide.length = e.raw[0] == 0 ? 256u : static_cast<std::uint32_t>(e.raw[0]);
        const int operand = static_cast<int>(static_cast<std::int8_t>(e.raw[1]));
        if (e.opcode == 0xA4) {
          slideOffset += operand;
          slide.semitones = slideOffset;
        } else {
          slide.semitones = operand;
        }
        slides.push_back(slide);
        continue;
      }
      if (e.category == Category::Tie) {
        if (lastNote != static_cast<std::size_t>(-1)) {
          Raw& held = raw[lastNote];
          const std::uint32_t tieStart = static_cast<std::uint32_t>(std::max(e.tick, 0));
          const std::uint32_t tieEnd =
              tieStart + static_cast<std::uint32_t>(std::max(e.deltaTime, 0));
          if (!held.heldInto) {
            held.heldInto = true;
            held.heldFromTick = tieStart;
          }
          held.heldToTick = std::max(held.heldToTick, tieEnd);
        }
        continue;
      }
      if (e.category == Category::Rest) {
        lastNote = static_cast<std::size_t>(-1);
        slideOffset = 0;  // a rest ends the voice, and the driver clears its offset at the next note
        continue;
      }
      if (e.category != Category::Note || e.key < 0) continue;
      slideOffset = 0;
      // THE SPAN THE FILE WRITES, not the driver's cut. `Event::duration` has the driver's two-tick note-off
      // cut already applied, so drawing it put a notch between every pair of notes — the user's "notes stopping
      // short before the next note starts", and 889 of Barret's Theme's 1193 notes were affected. docs/10 §10.5:
      // "the duration encodes the full span, and the two-tick cut is the driver's, not the file's". Ties are
      // included, so a tied note is drawn through its whole written span.
      Raw noteRaw{static_cast<std::uint32_t>(std::max(e.tick, 0)),
                  static_cast<std::uint32_t>(writtenTicksOfNote(seq.tracks[t], i)), e.key, t, i};
      noteRaw.program = currentProgram;
      raw.push_back(std::move(noteRaw));
      lastNote = raw.size() - 1;
    }
  }

  // Source-driver absolute pitch bends (currently the Mega Drive SoR loaders) are not in the AKAO byte
  // stream. They carry the sounding pitch directly, so attach each point to the note sounding at its
  // tick and let the same bent-band painter/score renderer draw it. Zero-duration hardware register
  // steps use a one-tick vislen so the note still bends at the exact tick instead of disappearing.
  {
    std::vector<const akseq::codec::akao::SourcePitchSlide*> sourceSlides;
    for (const auto& slide : seq.sourcePitchSlides) {
      if (options.track < 0 || static_cast<int>(slide.track) == options.track) {
        sourceSlides.push_back(&slide);
      }
    }
    std::stable_sort(sourceSlides.begin(), sourceSlides.end(),
                     [](const auto* a, const auto* b) {
                       if (a->track != b->track) return a->track < b->track;
                       return a->tick < b->tick;
                     });
    for (const akseq::codec::akao::SourcePitchSlide* slide : sourceSlides) {
      Raw* owner = nullptr;
      const std::uint32_t slideTick =
          static_cast<std::uint32_t>(std::max(slide->tick, 0));
      for (Raw& n : raw) {
        if (n.track != static_cast<std::size_t>(slide->track)) continue;
        if (n.tick > slideTick) continue;
        if (slideTick >= n.soundEnd()) continue;
        owner = &n;
      }
      if (owner == nullptr) continue;
      PendingSlide point;
      point.track = owner->track;
      point.tick = slideTick;
      point.length = static_cast<std::uint32_t>(std::max(1, slide->durationTicks));
      point.semitones = static_cast<int>(
          std::llround(slide->endPitch - static_cast<double>(owner->key)));
      slides.push_back(point);
    }
  }

  // --- attach the pitch slides to the voices that are sounding when they arrive ----------------------
  //
  // A slide belongs to the note still SOUNDING at its tick, which is the note whose own span OR its ties
  // reach it (`Raw::soundEnd`). The LAST such note wins, because a later note is the one in possession of
  // the voice; ties are what make a single note own a long run of slides.
  //
  // MEASURED BEFORE THIS EXISTED: the first version attached a slide only if it fell strictly inside
  // `tick + duration`, and `318`'s note spans tick 0..24 while its first slide sits at tick 24 — so all 69
  // of that song's slides attached to NOTHING (`hasPitchSlide = 0` on every one of its 276 notes, the probe
  // in `scratch/bend_probe.cpp`), which is exactly why the notes never bent.
  for (const PendingSlide& slide : slides) {
    Raw* owner = nullptr;
    for (Raw& n : raw) {
      if (n.track != slide.track) continue;
      if (n.tick > slide.tick) continue;
      if (slide.tick >= n.soundEnd()) continue;
      owner = &n;  // keep scanning: a later note owns the voice if it also reaches the slide
    }
    if (owner == nullptr) continue;
    NoteRect::PitchSlidePoint point;
    point.tick = slide.tick;
    point.length = slide.length;
    point.semitones = slide.semitones;
    owner->slides.push_back(point);
  }

  // --- the slur figure, from the SAME rule the Player and the editor's span list use ----------------
  //
  // `akseq::edit::slurSpans` walks the `0xCC`/`0xCD` state and the sounding note, and returns one entry
  // per note a slur bends INTO. Both ends of every span are marked here, because a slur belongs to the
  // pair: the user's request is that ALL the notes in it change colour, and the curve is drawn between
  // them. Reading it from the editor's function rather than re-deriving the rule is deliberate — that is
  // the one place the three-part rule lives, and notation that disagreed with the Player is exactly the
  // defect this project has already recorded once (docs/11 §11.48-11.49).
  {
    std::map<std::tuple<std::size_t, std::uint32_t, int>, std::size_t> byNote;
    for (std::size_t i = 0; i < raw.size(); ++i) {
      byNote.emplace(std::make_tuple(raw[i].track, raw[i].tick, raw[i].key), i);
    }
    const auto find = [&byNote](std::size_t track, std::int32_t tick, int key) -> std::size_t {
      const auto it = byNote.find(std::make_tuple(
          track, static_cast<std::uint32_t>(std::max(tick, 0)), key));
      return it == byNote.end() ? static_cast<std::size_t>(-1) : it->second;
    };
    for (const akseq::edit::SlurSpan& span : akseq::edit::slurSpans(seq)) {
      const std::size_t from = find(span.track, span.fromTick, span.fromKey);
      const std::size_t to = find(span.track, span.toTick, span.toKey);
      if (from != static_cast<std::size_t>(-1)) raw[from].inSlur = true;
      if (to != static_cast<std::size_t>(-1)) {
        raw[to].inSlur = true;
        raw[to].slurredInto = true;
        raw[to].slurFromKey = span.fromKey;
        raw[to].slurFromTick = static_cast<std::uint32_t>(std::max(span.fromTick, 0));
      }
    }
    // A note a TIE extends is drawn in the same figure: FF5's tie IS its slur (there is no slur opcode in
    // V3 at all), so a held note here and a `0xCC` span there are the same statement about the voice.
    for (Raw& n : raw) {
      if (n.heldInto) n.inSlur = true;
    }
  }

  // THE SPAN STAYS THE SONG'S EVEN WHEN ONE TRACK IS DRAWN. `lastTick` feeds `tickSpan`, which sizes
  // `rollWidth` and `ticksToPixels` — the geometry every note's x is derived from and the fit fallback
  // the pane reads back. The track-filtered walk above no longer sees the other tracks, so the span is
  // measured here directly: same definition the unfiltered walk produced (every note-on's written span,
  // ties included), minus the state machine, which only the drawn track's notes need.
  std::uint32_t lastTickAll = 0;
  if (options.track >= 0) {
    for (const auto& track : seq.tracks) {
      for (std::size_t i = 0; i < track.events.size(); ++i) {
        const Event& e = track.events[i];
        if (e.category != Category::Note || e.key < 0) continue;
        lastTickAll = std::max(
            lastTickAll, static_cast<std::uint32_t>(std::max(e.tick, 0)) + writtenTicksOfNote(track, i));
      }
    }
  }

  std::uint32_t lastTick = lastTickAll;
  int keyLow = 127;
  int keyHigh = 0;
  for (const Raw& n : raw) {
    lastTick = std::max(lastTick, n.tick + n.duration);
    keyLow = std::min(keyLow, n.key);
    keyHigh = std::max(keyHigh, n.key);
  }
  // A TRACK WITH NO NOTES MUST NOT LEAVE THE RANGE INVERTED, which would make the row count negative.
  if (keyLow > keyHigh) {
    keyLow = 60;
    keyHigh = 72;
  }
  if (raw.empty()) {
    keyLow = 48;
    keyHigh = 72;
  }
  if (options.keyLowOverride >= 0 && options.keyHighOverride > options.keyLowOverride) {
    // A STATED RANGE IS USED EXACTLY, with no margin: a caller asking for a piano's A0..C8 means those 88
    // keys, and padding them by a semitone at each end would put the outermost keys half a row out of place.
    keyLow = clampInt(options.keyLowOverride, 0, 127);
    keyHigh = clampInt(options.keyHighOverride, 0, 127);
  } else {
    // A semitone of air at each end, so the extremes of the music are not drawn flush against the edge.
    keyLow = clampInt(keyLow - 1, 0, 127);
    keyHigh = clampInt(keyHigh + 1, 0, 127);
  }
  const int keySpan = keyHigh - keyLow + 1;

  const double tickSpan = std::max<double>(lastTick, 1.0);
  // AN EXPLICIT SCALE WINS. A caller that owns a shared timeline states its zoom and gets it exactly;
  // otherwise the roll fits itself to `targetWidth`, which is what a standalone render wants.
  const double rollWidth = options.pixelsPerTick > 0.0
                               ? std::max(options.pixelsPerTick * tickSpan, 200.0)
                               : std::max(options.targetWidth, 200.0);
  const double ticksToPixels = rollWidth / tickSpan;

  layout.keyLow = keyLow;
  layout.keyHigh = keyHigh;
  layout.lastTick = lastTick;
  layout.noteCount = raw.size();
  layout.rowHeight =
      clampInt(static_cast<int>(options.targetHeight / keySpan),
               static_cast<int>(options.minRowHeight), static_cast<int>(options.maxRowHeight));
  layout.rollWidth = static_cast<int>(rollWidth);
  layout.rollHeight = keySpan * layout.rowHeight;
  layout.marginLeft = kMarginLeft;
  layout.marginTop = kMarginTop;
  layout.width = kMarginLeft + layout.rollWidth + kMarginRight;
  layout.height = kMarginTop + layout.rollHeight + kMarginBottom;

  auto xForTick = [&](std::uint32_t tick) -> int {
    return kMarginLeft + static_cast<int>(tick * ticksToPixels);
  };
  auto yForKey = [&](int key) -> int { return kMarginTop + (keyHigh - key) * layout.rowHeight; };

  // --- rows -----------------------------------------------------------------
  for (int key = keyLow; key <= keyHigh; ++key) {
    layout.rows.push_back(PitchRow{yForKey(key), key, (key % 12) == 0});
  }

  // --- bar grid -------------------------------------------------------------
  if (options.showGrid && seq.ppqn > 0) {
    const std::uint32_t step = static_cast<std::uint32_t>(seq.ppqn) * 4u;  // 4/4 bars
    for (std::uint32_t tick = 0; tick <= lastTick; tick += step) {
      layout.grid.push_back(GridLine{xForTick(tick), tick});
    }
  }

  // --- notes ----------------------------------------------------------------
  layout.notes.reserve(raw.size());
  for (const Raw& n : raw) {
    int w = static_cast<int>(n.duration * ticksToPixels);
    if (w < 2) w = 2;  // a zero-duration note is shown, not dropped
    // A NOTE IS DRAWN IN THE ROW OF THE KEY IT PLAYS, which is the row `yForKey` puts that key's band at.
    //
    // This was `yForKey(n.key) - layout.rowHeight + 1`, which places the note one ROW HIGH: the rows are
    // bands `[row.y, row.y + rowHeight)`, so a note whose top is one row-height above its own band sits in
    // its neighbour's — every note came out a semitone above the key it names, in the SVG renderer and in
    // every front end that consumes this layout. The offset was invisible to the order check (a sequence of
    // notes a semitone high is still correctly SORTED) and was measured only when the notation began
    // comparing each note against the row the keyboard draws: `rows: 0/68 notes inside their row`.
    //
    // The height is deliberately `rowHeight - 1`, so the note fills its row without touching the seam.
    NoteRect rect;
    rect.x = xForTick(n.tick);
    rect.y = yForKey(n.key);
    rect.w = w;
    rect.h = std::max(layout.rowHeight - 1, 1);
    rect.key = n.key;
    rect.tick = n.tick;
    rect.ticks = n.duration;
    rect.track = n.track;
    rect.eventIndex = n.eventIndex;
    rect.inSlur = n.inSlur;
    rect.slurredInto = n.slurredInto;
    rect.slurFromKey = n.slurFromKey;
    rect.slurFromTick = n.slurFromTick;
    rect.heldInto = n.heldInto;
    rect.heldFromTick = n.heldFromTick;
    rect.heldToTick = n.heldToTick;
    rect.pitchSlides = n.slides;  // already in the order the slides were met, which is tick order
    rect.program = n.program;
    layout.notes.push_back(rect);
  }

  // --- legend ---------------------------------------------------------------
  if (options.showTrackLabels) {
    int lx = kMarginLeft;
    const int ly = kMarginTop + layout.rollHeight + 26;
    for (std::size_t t = 0; t < seq.tracks.size(); ++t) {
      std::size_t noteCount = 0;
      for (const Event& e : seq.tracks[t].events) {
        if (e.category == Category::Note) ++noteCount;
      }
      if (noteCount == 0) continue;  // an empty track is noise in a legend
      if (lx > kMarginLeft && lx > layout.width - 190) lx = kMarginLeft;
      layout.legend.push_back(TrackLegendEntry{t, noteCount, lx, ly});
      lx += 120;
    }
  }

  return layout;
}

std::string renderPianoRollSvg(const Sequence& seq, const PianoRollOptions& options) {
  const PianoRollLayout layout = buildPianoRollLayout(seq, options);

  std::string svg;
  svg.reserve(64 * 1024);
  svg += "<svg xmlns=\"http://www.w3.org/2000/svg\" width=\"" + formatInt(layout.width) +
         "\" height=\"" + formatInt(layout.height) + "\" viewBox=\"0 0 " + formatInt(layout.width) +
         " " + formatInt(layout.height) +
         "\" font-family=\"Inter, -apple-system, BlinkMacSystemFont, Segoe UI, Helvetica, Arial, sans-serif\">\n";
  svg += "<rect width=\"100%\" height=\"100%\" fill=\"#12141a\"/>\n";

  const std::string title = options.title.empty() ? std::string("AKAO sequence") : options.title;
  svg += "<text x=\"16\" y=\"26\" fill=\"#f2f4f8\" font-size=\"17\" font-weight=\"600\">" +
         escapeXml(title) + "</text>\n";
  svg += "<text x=\"16\" y=\"44\" fill=\"#8b93a3\" font-size=\"11\">" +
         formatInt(static_cast<long long>(layout.noteCount)) + " note(s) &#183; " +
         formatInt(static_cast<long long>(layout.trackCount)) + " track(s) &#183; " +
         formatInt(static_cast<long long>(layout.lastTick)) + " ticks &#183; ppqn " +
         formatInt(seq.ppqn) + "</text>\n";

  if (options.showGrid) {
    for (const GridLine& g : layout.grid) {
      svg += "<rect x=\"" + formatInt(g.x) + "\" y=\"" + formatInt(layout.marginTop) +
             "\" width=\"1\" height=\"" + formatInt(layout.rollHeight) +
             "\" fill=\"#1e2431\"/>\n";
    }
  }

  for (const PitchRow& row : layout.rows) {
    if (row.isOctave) {
      svg += "<rect x=\"" + formatInt(layout.marginLeft) + "\" y=\"" + formatInt(row.y) +
             "\" width=\"" + formatInt(layout.rollWidth) + "\" height=\"1\" fill=\"#2a3040\"/>\n";
      svg += "<text x=\"" + formatInt(layout.marginLeft - 8) + "\" y=\"" + formatInt(row.y + 4) +
             "\" fill=\"#6f7788\" font-size=\"10\" text-anchor=\"end\">C" +
             formatInt(row.key / 12 - 1) + "</text>\n";
    }
  }

  for (const NoteRect& n : layout.notes) {
    svg += "<rect x=\"" + formatInt(n.x) + "\" y=\"" + formatInt(n.y) + "\" width=\"" +
           formatInt(n.w) + "\" height=\"" + formatInt(n.h) + "\" fill=\"" +
           trackColour(n.track) + "\" fill-opacity=\"0.92\"/>\n";
  }

  for (const TrackLegendEntry& e : layout.legend) {
    svg += "<rect x=\"" + formatInt(e.x) + "\" y=\"" + formatInt(e.y - 9) +
           "\" width=\"10\" height=\"10\" fill=\"" + trackColour(e.track) + "\"/>\n";
    svg += "<text x=\"" + formatInt(e.x + 15) + "\" y=\"" + formatInt(e.y) +
           "\" fill=\"#9aa3b2\" font-size=\"11\">trk " + formatInt(static_cast<long long>(e.track)) +
           " &#183; " + formatInt(static_cast<long long>(e.noteCount)) + "</text>\n";
  }

  // A decoded model is not the whole image (docs/02 section 2.19). Say so on the artefact itself,
  // so a missing note is not mistaken for a note that is not there.
  svg += "<text x=\"16\" y=\"" + formatInt(layout.height - 10) +
         "\" fill=\"#4a5262\" font-size=\"10\">Rendered from the decoded model only. The decoder's "
         "walk is single-path, so notes reachable only through a conditional branch may be absent "
         "(docs/02 &#167;2.19).</text>\n";
  svg += "</svg>\n";
  return svg;
}

}  // namespace akseq::view
