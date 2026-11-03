// Akao Sequencer — MIDI loop-point conventions (docs/153 §153.6).

#include "midi_structure.h"

#include <algorithm>
#include <cctype>
#include <string>
#include <string_view>

namespace akseq::midi::detail {
namespace {

std::string normalizedText(std::string_view text) {
  std::string out;
  out.reserve(text.size());
  for (const char c : text) {
    const auto uc = static_cast<unsigned char>(c);
    if (std::isalnum(uc) != 0) out.push_back(static_cast<char>(std::tolower(uc)));
  }
  return out;
}

bool isLoopStartText(std::string_view text) {
  const std::string normalized = normalizedText(text);
  return normalized == "loopstart" || normalized == "loopbegin" || normalized == "loopstartpoint";
}

bool isLoopEndText(std::string_view text) {
  const std::string normalized = normalizedText(text);
  return normalized == "loopend" || normalized == "loopfinish" || normalized == "loopendpoint";
}

}  // namespace

std::optional<SongLoopPoint> findSongLoop(const ParsedFile& parsed) {
  std::int32_t lastTick = 0;
  for (const RawEvent& event : parsed.events) lastTick = std::max(lastTick, event.tick);

  // 1. The Final Fantasy text/marker convention.
  {
    bool foundStart = false;
    bool foundEnd = false;
    std::int32_t startTick = 0;
    std::int32_t endTick = 0;
    for (const MidiMetaText& text : parsed.texts) {
      if (isLoopStartText(text.text)) {
        foundStart = true;
        startTick = text.tick;
      } else if (isLoopEndText(text.text)) {
        foundEnd = true;
        endTick = text.tick;
      }
    }
    if (foundStart) {
      SongLoopPoint loop;
      loop.startTick = startTick;
      loop.endTick = foundEnd ? endTick : lastTick;
      loop.kind = foundEnd ? "marker" : "marker (open end)";
      return loop;
    }
  }

  // 2. RPG Maker CC 111: the loop starts there and runs to the end of the song.
  {
    std::int32_t startTick = 0;
    bool found = false;
    for (const RawEvent& event : parsed.events) {
      if (event.kind != EvKind::Control || event.a != 111) continue;
      if (!found) startTick = event.tick;
      found = true;
    }
    if (found) {
      SongLoopPoint loop;
      loop.startTick = startTick;
      loop.endTick = lastTick;
      loop.kind = "cc111";
      return loop;
    }
  }

  // 3. EMIDI CC 116 (start) / CC 117 (end).
  {
    bool foundStart = false;
    bool foundEnd = false;
    std::int32_t startTick = 0;
    std::int32_t endTick = 0;
    for (const RawEvent& event : parsed.events) {
      if (event.kind != EvKind::Control) continue;
      if (event.a == 116) {
        if (!foundStart) startTick = event.tick;
        foundStart = true;
      } else if (event.a == 117) {
        if (!foundEnd) endTick = event.tick;
        foundEnd = true;
      }
    }
    if (foundStart) {
      SongLoopPoint loop;
      loop.startTick = startTick;
      loop.endTick = foundEnd ? endTick : lastTick;
      loop.kind = "cc116";
      return loop;
    }
  }
  return std::nullopt;
}

}  // namespace akseq::midi::detail
