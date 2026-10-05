#include "akseq/view/piano_roll.h"

#include <algorithm>
#include <array>
#include <cstdio>
#include <string>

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
  };
  std::vector<Raw> raw;
  for (std::size_t t = 0; t < seq.tracks.size(); ++t) {
    const auto& events = seq.tracks[t].events;
    for (std::size_t i = 0; i < events.size(); ++i) {
      const Event& e = events[i];
      if (e.category != Category::Note || e.key < 0) continue;
      raw.push_back(Raw{static_cast<std::uint32_t>(std::max(e.tick, 0)),
                        static_cast<std::uint32_t>(std::max(e.duration, 0)), e.key, t, i});
    }
  }

  std::uint32_t lastTick = 0;
  int keyLow = 127;
  int keyHigh = 0;
  for (const Raw& n : raw) {
    lastTick = std::max(lastTick, n.tick + n.duration);
    keyLow = std::min(keyLow, n.key);
    keyHigh = std::max(keyHigh, n.key);
  }
  if (raw.empty()) {
    keyLow = 48;
    keyHigh = 72;
  }
  keyLow = clampInt(keyLow - 1, 0, 127);
  keyHigh = clampInt(keyHigh + 1, 0, 127);
  const int keySpan = keyHigh - keyLow + 1;

  const double rollWidth = std::max(options.targetWidth, 200.0);
  const double tickSpan = std::max<double>(lastTick, 1.0);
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
    layout.notes.push_back(NoteRect{xForTick(n.tick), yForKey(n.key) - layout.rowHeight + 1, w,
                                    std::max(layout.rowHeight - 1, 1), n.key, n.tick, n.track,
                                    n.eventIndex});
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
         "\" font-family=\"Segoe UI, Helvetica, Arial, sans-serif\">\n";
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
