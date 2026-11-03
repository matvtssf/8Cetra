// Akao Sequencer — MIDI structure helpers shared by analysis and conversion (docs/153 §153.6).
//
// The loop conventions of the MIDI world are not part of SMF: they are ordinary text/marker events
// ("loopStart"/"loopEnd", the Final Fantasy convention), or RPG Maker's CC 111, or EMIDI's CC 116/117
// pair. The analysis reports the loop point and the converter writes it; both must read the same
// conventions the same way, so the finder lives here (internal header, core/src).

#ifndef AKSEQ_MIDI_MIDI_STRUCTURE_H
#define AKSEQ_MIDI_MIDI_STRUCTURE_H

#include <cstdint>
#include <optional>
#include <string>

#include "midi_smf.h"

namespace akseq::midi::detail {

struct SongLoopPoint {
  std::int32_t startTick = 0;
  std::int32_t endTick = 0;
  std::string kind;  // "marker", "marker (open end)", "cc111", "cc116"
};

// The whole-song loop a file declares, or null. Preference order: the text/marker pair, then CC 111
// (RPG Maker: loop to the end of the song), then the EMIDI CC 116/117 pair.
[[nodiscard]] std::optional<SongLoopPoint> findSongLoop(const ParsedFile& parsed);

}  // namespace akseq::midi::detail

#endif  // AKSEQ_MIDI_MIDI_STRUCTURE_H
