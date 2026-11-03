// Akao Sequencer — MIDI import -> neutral hub projection (docs/156 increment 7).
//
// The H2c adapter. A MIDI file is imported in two stages already (analyse, then convert); this projects the
// CONVERTED canonical model plus the analysis facts and the optional SF2 sound library into the hub schema.
// The converted model's ticks are the hub's base: the import rebases the file's division onto the model's 48
// PPQN, and the hub stores the ticks the rest of the program uses, so the report names the rebase rather than
// pretending source ticks survived. The native MIDI import path is untouched by this adapter, so its
// byte-identical-defaults regression suite remains the check for conversion behaviour.
//
// The SF2 library's identity is projected as sample/instrument ids (PCM s16, preset -> instrument -> zone
// key ranges). No per-note program-to-preset routing is claimed: the converted sequence's Program Changes are
// what a writer uses, and this adapter does not resolve them.

#ifndef AKSEQ_HUB_MIDI_PROJECTION_H
#define AKSEQ_HUB_MIDI_PROJECTION_H

#include "akseq/hub/hub_score.h"

#include <string>
#include <vector>

namespace akseq::midi {
struct MidiAnalysis;
struct MidiImportResult;
}

namespace akseq::sf2 {
struct Sf2ImportResult;
}

namespace akseq::hub {

struct MidiProjectionOptions {
  std::string sourceName;       // overrides the analysis song name when non-empty
  std::string sourceContainer;  // the .mid path, for provenance only
  std::string decodedAt;        // caller-supplied so the projection stays deterministic
  const sf2::Sf2ImportResult* library = nullptr;  // optional sound library identity
};

struct MidiProjectionResult {
  HubScore score;
  std::vector<std::string> report;
};

[[nodiscard]] MidiProjectionResult projectMidiImport(const midi::MidiAnalysis& analysis,
                                                     const midi::MidiImportResult& imported,
                                                     const MidiProjectionOptions& options = {});

}  // namespace akseq::hub

#endif  // AKSEQ_HUB_MIDI_PROJECTION_H
