#include "akseq/edit/slur_spans.h"

#include <algorithm>
#include <cstddef>

namespace akseq::edit {

using akseq::codec::akao::Event;

std::vector<SlurSpan> slurSpans(const Sequence& sequence) {
  std::vector<SlurSpan> spans;
  // A NEVERLAND (Lufia) DOCUMENT'S 0xCC/0xCD ARE SHORT NOTES, NOT SLUR COMMANDS. Short notes are stored
  // as `0x80 | note` and the decoder names them "short_note" with Category::Note; reading their byte as a
  // slur window (the AKAO vocabulary) drew slur arcs between unrelated notes on the piano roll — the same
  // misfiring-opcode class as the FF7 effect tabs (docs/182). The Neverland driver has no slur command at
  // all, so the honest answer is no spans. Other drivers are unchanged.
  if (sequence.driver == akseq::codec::akao::SourceDriver::LufiaSnes) return spans;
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
        // THE FIRST NOTE OF A WINDOW NEVER BENDS FROM BEFORE IT, so nothing may still be "sounding" when the
        // next window opens. Without this the walk could pair a note from a PREVIOUS figure with a note in
        // the next one whenever a tie had extended the earlier note's end: MEASURED on Awakening's flute,
        // whose eleven `$E4` figures are eleven `0xCC` pairs, this reported SEVENTEEN spans -- six arcs
        // joining one figure to the next, which is a slur the sequence does not have.
        haveSounding = false;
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
