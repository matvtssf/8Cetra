#include "akseq/view/piano_roll.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

namespace akseq::view {
namespace {

using codec::akao::Category;
using codec::akao::Event;
using codec::akao::Sequence;

// Distinct hues so an instrument stays identifiable across the whole roll.
constexpr std::array<const char*, 16> kTrackColours = {
    "#5ec8f2", "#f2a65e", "#8ef25e", "#f25e9e", "#c05ef2", "#f2e05e", "#5ef2c0", "#f27272",
    "#72a2f2", "#eff28e", "#9e5ef2", "#5ef28e", "#f25ec0", "#c0f25e", "#5ec0f2", "#f2be5e",
};

struct Note {
  std::uint32_t tick = 0;
  std::uint32_t duration = 0;
  int key = 0;
  std::size_t track = 0;
};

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

std::string renderPianoRollSvg(const Sequence& seq, const PianoRollOptions& options) {
  std::vector<Note> notes;
  for (std::size_t t = 0; t < seq.tracks.size(); ++t) {
    for (const Event& e : seq.tracks[t].events) {
      if (e.category != Category::Note || e.key < 0) continue;
      notes.push_back(Note{static_cast<std::uint32_t>(std::max(e.tick, 0)),
                           static_cast<std::uint32_t>(std::max(e.duration, 0)), e.key, t});
    }
  }

  std::uint32_t lastTick = 0;
  int keyLow = 127;
  int keyHigh = 0;
  for (const Note& n : notes) {
    lastTick = std::max(lastTick, n.tick + n.duration);
    keyLow = std::min(keyLow, n.key);
    keyHigh = std::max(keyHigh, n.key);
  }
  if (notes.empty()) {
    keyLow = 48;
    keyHigh = 72;
  }
  keyLow = clampInt(keyLow - 1, 0, 127);
  keyHigh = clampInt(keyHigh + 1, 0, 127);
  const int keySpan = keyHigh - keyLow + 1;

  const double rollWidth = std::max(options.targetWidth, 200.0);
  const double tickSpan = std::max<double>(lastTick, 1.0);
  const double ticksToPixels = rollWidth / tickSpan;

  const int rowHeight =
      clampInt(static_cast<int>(options.targetHeight / keySpan),
               static_cast<int>(options.minRowHeight), static_cast<int>(options.maxRowHeight));

  constexpr int kMarginLeft = 58;
  constexpr int kMarginTop = 54;
  constexpr int kMarginRight = 24;
  constexpr int kMarginBottom = 78;

  const int rollHeight = keySpan * rowHeight;
  const long long width = kMarginLeft + static_cast<long long>(rollWidth) + kMarginRight;
  const long long height = kMarginTop + rollHeight + kMarginBottom;

  auto xForTick = [&](std::uint32_t tick) -> long long {
    return kMarginLeft + static_cast<long long>(tick * ticksToPixels);
  };
  auto yForKey = [&](int key) -> int { return kMarginTop + (keyHigh - key) * rowHeight; };

  std::string svg;
  svg.reserve(64 * 1024);
  svg += "<svg xmlns=\"http://www.w3.org/2000/svg\" width=\"" + formatInt(width) + "\" height=\"" +
         formatInt(height) + "\" viewBox=\"0 0 " + formatInt(width) + " " + formatInt(height) +
         "\" font-family=\"Segoe UI, Helvetica, Arial, sans-serif\">\n";
  svg += "<rect width=\"100%\" height=\"100%\" fill=\"#12141a\"/>\n";

  // --- header ---------------------------------------------------------------
  const std::string title = options.title.empty() ? std::string("AKAO sequence") : options.title;
  svg += "<text x=\"16\" y=\"26\" fill=\"#f2f4f8\" font-size=\"17\" font-weight=\"600\">" +
         escapeXml(title) + "</text>\n";
  svg += "<text x=\"16\" y=\"44\" fill=\"#8b93a3\" font-size=\"11\">" +
         formatInt(static_cast<long long>(notes.size())) + " note(s) &#183; " +
         formatInt(static_cast<long long>(seq.tracks.size())) + " track(s) &#183; " +
         formatInt(static_cast<long long>(lastTick)) + " ticks &#183; ppqn " +
         formatInt(seq.ppqn) + "</text>\n";

  // --- pitch rows -----------------------------------------------------------
  for (int key = keyLow; key <= keyHigh; ++key) {
    const int y = yForKey(key);
    const bool isC = (key % 12) == 0;
    if (isC) {
      svg += "<rect x=\"" + formatInt(kMarginLeft) + "\" y=\"" + formatInt(y) + "\" width=\"" +
             formatInt(static_cast<long long>(rollWidth)) + "\" height=\"1\" fill=\"#2a3040\"/>\n";
      svg += "<text x=\"" + formatInt(kMarginLeft - 8) + "\" y=\"" + formatInt(y + 4) +
             "\" fill=\"#6f7788\" font-size=\"10\" text-anchor=\"end\">C" +
             formatInt(key / 12 - 1) + "</text>\n";
    } else {
      svg += "<text x=\"" + formatInt(kMarginLeft - 8) + "\" y=\"" + formatInt(y + 4) +
             "\" fill=\"#3d4453\" font-size=\"9\" text-anchor=\"end\">" +
             (key % 12 == 1 || key % 12 == 3 || key % 12 == 6 || key % 12 == 8 || key % 12 == 10
                  ? "&#9839;"
                  : "") +
             "</text>\n";
    }
  }

  // --- beat grid ------------------------------------------------------------
  if (options.showGrid && seq.ppqn > 0) {
    const int beatsPerBar = 4;
    const std::uint32_t step = static_cast<std::uint32_t>(seq.ppqn) * beatsPerBar;
    for (std::uint32_t tick = 0; tick <= lastTick; tick += step) {
      const long long x = xForTick(tick);
      svg += "<rect x=\"" + formatInt(x) + "\" y=\"" + formatInt(kMarginTop) + "\" width=\"1\" height=\"" +
             formatInt(rollHeight) + "\" fill=\"#1e2431\"/>\n";
    }
  }

  // --- notes ----------------------------------------------------------------
  for (const Note& n : notes) {
    const long long x = xForTick(n.tick);
    long long w = static_cast<long long>(n.duration * ticksToPixels);
    if (w < 2) w = 2;  // a zero-duration note is still shown, not dropped
    const int y = yForKey(n.key);
    const char* colour = kTrackColours[n.track % kTrackColours.size()];
    svg += "<rect x=\"" + formatInt(x) + "\" y=\"" + formatInt(y - rowHeight + 1) + "\" width=\"" +
           formatInt(w) + "\" height=\"" + formatInt(std::max(rowHeight - 1, 1)) + "\" fill=\"" +
           colour + "\" fill-opacity=\"0.92\"/>\n";
  }

  // --- legend ---------------------------------------------------------------
  if (options.showTrackLabels) {
    long long lx = kMarginLeft;
    const int ly = kMarginTop + rollHeight + 26;
    for (std::size_t t = 0; t < seq.tracks.size(); ++t) {
      std::size_t noteCount = 0;
      for (const Event& e : seq.tracks[t].events) {
        if (e.category == Category::Note) ++noteCount;
      }
      if (noteCount == 0) continue;  // an empty track is noise in a legend
      if (lx > kMarginLeft && lx > width - 190) {
        lx = kMarginLeft;
      }
      const char* colour = kTrackColours[t % kTrackColours.size()];
      svg += "<rect x=\"" + formatInt(lx) + "\" y=\"" + formatInt(ly - 9) +
             "\" width=\"10\" height=\"10\" fill=\"" + colour + "\"/>\n";
      svg += "<text x=\"" + formatInt(lx + 15) + "\" y=\"" + formatInt(ly) +
             "\" fill=\"#9aa3b2\" font-size=\"11\">trk " + formatInt(static_cast<long long>(t)) +
             " &#183; " + formatInt(static_cast<long long>(noteCount)) + "</text>\n";
      lx += 120;
    }
  }

  // A decoded model is not the whole image (see docs/02 sections 2.19). Say so on the artefact
  // itself, so a missing note is not mistaken for a note that is not there.
  svg += "<text x=\"16\" y=\"" + formatInt(height - 10) +
         "\" fill=\"#4a5262\" font-size=\"10\">Rendered from the decoded model only. The decoder's "
         "walk is single-path, so notes reachable only through a conditional branch may be absent "
         "(docs/02 &#167;2.19).</text>\n";
  svg += "</svg>\n";
  return svg;
}

}  // namespace akseq::view
