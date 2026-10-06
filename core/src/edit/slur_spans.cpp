#include "akseq/edit/slur_spans.h"

#include <algorithm>
#include <cstddef>

namespace akseq::edit {

using akseq::codec::akao::Event;

std::vector<SlurSpan> slurSpans(const Sequence& sequence) {
  std::vector<SlurSpan> spans;
  for (std::size_t t = 0; t < sequence.tracks.size(); ++t) {
    const auto& events = sequence.tracks[t].events;
    bool slur = false;
    // The note currently sounding, so a slur has something to bend FROM. `endTick` is when it stops;
    // a slur requires the new note to begin before that.
    bool haveSounding = false;
    std::int32_t soundingEnd = -1;
    std::int32_t soundingStart = 0;
    int soundingKey = 0;

    for (std::size_t i = 0; i < events.size(); ++i) {
      const Event& e = events[i];
      if (e.opcode == 0xCC) {
        slur = true;
        continue;
      }
      if (e.opcode == 0xCD) {
        slur = false;
        continue;
      }
      // A tie extends the note before it rather than starting one, so it moves the end of what is
      // sounding - and a slur INTO a tie would be a curve to nowhere.
      if (e.category == akseq::codec::akao::Category::Tie) {
        if (haveSounding) soundingEnd += std::max(e.deltaTime, 0);
        continue;
      }
      if (e.category != akseq::codec::akao::Category::Note || e.key < 0) continue;

      const std::int32_t end = e.tick + std::max(e.duration, 1);
      if (slur && haveSounding && soundingEnd >= e.tick) {
        SlurSpan span;
        span.track = static_cast<std::uint8_t>(t);
        span.fromTick = soundingStart;
        span.toTick = e.tick;
        span.fromKey = soundingKey;
        span.toKey = e.key;
        spans.push_back(span);
      }
      // Whether slurred or not, this note is now what a following slur would bend away from.
      haveSounding = true;
      soundingStart = e.tick;
      soundingEnd = end;
      soundingKey = e.key;
    }
  }
  return spans;
}

}  // namespace akseq::edit
