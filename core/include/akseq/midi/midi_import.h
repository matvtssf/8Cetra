// Akao Sequencer — Standard MIDI File (SMF) import, the target-aware pipeline.
//
// docs/143. The parser is strict (Format 2 and SMPTE are rejected, truncation fails) and the
// conversion is driven by the target output driver: the Impulse Tracker and FF10 drivers keep
// per-note velocity, everything else merges it into the expression level and gets the ramp
// detector for volume/expression/pan controller streams.

#ifndef AKSEQ_MIDI_MIDI_IMPORT_H
#define AKSEQ_MIDI_MIDI_IMPORT_H

#include "akseq/codec/akao/akao_seq.h"
#include "akseq/config/instrument_model.h"
#include "akseq/edit/effect_lanes.h"

#include <string>
#include <vector>

namespace akseq::midi {

// Which output driver the imported song is aimed at. Empty means "unknown": the merged default
// (velocity baked into Expression, ramp detection on).
struct MidiImportOptions {
  std::string targetDriverId;
};

struct MidiImportResult {
  codec::akao::Sequence sequence;
  // Filled only when the target keeps per-note velocity (the Impulse Tracker writer's input).
  edit::NoteVelocities velocities;
  // Deterministic diagnostics, one line per decision class (docs/143 §9).
  std::vector<std::string> report;
  std::string songName;  // first track-name meta event, empty when the file has none
};

// Import a Standard MIDI File (.mid, Format 0 or 1, or a RIFF-wrapped .rmi) into the canonical
// model. Returns false and fills `error` on any structural problem — a partial import is never
// reported as success.
bool importMidiFile(const std::string& path,
                    const config::InstrumentModel& model,
                    const MidiImportOptions& options,
                    MidiImportResult& out,
                    std::string* error = nullptr);

}  // namespace akseq::midi

#endif  // AKSEQ_MIDI_MIDI_IMPORT_H
