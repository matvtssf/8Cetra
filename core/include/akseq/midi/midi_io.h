// Akao Sequencer — Standard MIDI File (SMF) Import and Export.
//
// Open-source permissive implementation for reading and writing Standard MIDI Files (.mid),
// mapping General MIDI channels, programs, and banks 1-to-1 with Akao Sequencer tracks
// and instrument models.

#ifndef AKSEQ_MIDI_MIDI_IO_H
#define AKSEQ_MIDI_MIDI_IO_H

#include "akseq/codec/akao/akao_seq.h"
#include "akseq/config/instrument_model.h"
#include "akseq/midi/midi_import.h"

#include <cstdint>
#include <string>
#include <vector>

namespace akseq::edit {
class NoteVelocities;
}
namespace akseq::midi {

// Export an AKAO Sequence to a Standard MIDI File (.mid, Format 1).
// Emits 1:1 tracks for channels, Program Change with CC 0 (Bank Select) for bank variations,
// Note On/Off, Tempo, Volume, and Pan.
bool exportMidi(const std::string& path,
                const codec::akao::Sequence& seq,
                const config::InstrumentModel& model,
                const edit::NoteVelocities* velocities = nullptr,
                std::string* error = nullptr);

// Import a Standard MIDI File (.mid, Format 0 or 1) into an AKAO Sequence.
// Channels map 1:1 to sequence tracks.
// Program changes map GM bank + patch to instruments via the InstrumentModel.
// `velocities` optionally receives the per-note velocity table (the Impulse Tracker writer's
// input) and `report` the deterministic import diagnostics; both may be null. The conversion
// itself lives in midi_import.cpp (docs/143); this signature is the compatibility shim.
bool importMidi(const std::string& path,
                codec::akao::Sequence& outSeq,
                const config::InstrumentModel& model,
                std::string* error = nullptr,
                edit::NoteVelocities* velocities = nullptr,
                std::vector<std::string>* report = nullptr);

// The target-aware form (docs/153): the caller supplies the output target and the chosen policies. This
// is what the import modal uses; the overload above is the merged-default compatibility shim, so existing
// callers and their byte-for-byte regression tests keep working. `applied` optionally receives the lines
// describing what each chosen policy actually did.
bool importMidi(const std::string& path,
                codec::akao::Sequence& outSeq,
                const config::InstrumentModel& model,
                const MidiImportOptions& options,
                std::string* error = nullptr,
                edit::NoteVelocities* velocities = nullptr,
                std::vector<std::string>* report = nullptr,
                std::vector<std::string>* applied = nullptr);

}  // namespace akseq::midi

#endif  // AKSEQ_MIDI_MIDI_IO_H
