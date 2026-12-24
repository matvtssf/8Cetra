// Instrument-bank export: whole bank or one instrument, as SF2, split SFZ, or chipsynth SFC presets.
//
// This is deliberately separate from the song exporters.  The Instrument tab edits an InstrumentModel and
// its AkaoBank; the unit being written is an instrument (with its hard-coded envelope and oscillator), not
// the sequence that happens to be loaded.  The bank supplies decoded source PCM and envelope/vibrato facts;
// the model supplies the user's names, key maps, sample assignments and General MIDI metadata.
#pragma once

#include "akseq/config/instrument_model.h"
#include "akseq/play/akao_bank.h"

#include <string>
#include <vector>

namespace akseq::exporter {

enum class InstrumentExportFormat {
  Sf2,          // one SoundFont 2 file (whole bank or one instrument)
  Sfz,          // one .sfz per instrument, plus shared WAV samples
  ChipsynthSfc, // one Plogue chipsynth SFC .fermatax per instrument
};

struct InstrumentExportOptions {
  InstrumentExportFormat format = InstrumentExportFormat::Sf2;
  // -1 = every instrument in the bank.  Otherwise this is the 0-based row in model.instruments, i.e. the
  // row the Instrument tab is showing, not the Akao program number.
  int instrumentIndex = -1;
  // "Closest ADSR": quantize the instrument's own / per-zone envelope through the established SNES matrix.
  bool includeEnvelope = true;
  // "Vibrato/LFO": write the hard-coded instrument oscillator where the target can express it.
  bool includeVibrato = true;
  // chipsynth SFC only: include the full Poly-Timbral MIDI CC modulation matrix (CC7/CC11/CC10/CC72-93/CC110).
  // False (default) keeps only STEP0+CC1 -> Voice Detune so presets play immediately (native CC7/CC10 still work).
  bool includeChipsynthCcMatrix = false;
  // Optional path to the chipsynth SFC template.  Empty = discover library/samples/chipsynth_sfc_template.fermatax.
  std::string templatePath;
};

struct InstrumentExportResult {
  bool ok = false;
  std::vector<std::string> files;  // files actually written, absolute or as supplied
  std::vector<std::string> report; // deterministic English diagnostics (one per instrument / limit)
  std::string error;
};

// Where each model instrument lands in the exported bank.  Saved GM metadata is honoured.  A duplicate
// (bank, program) keeps its program and moves to the next unused melodic bank (0..127), never layering two
// instruments in one preset.  Drums use SF2's bank 128 with unique sequential kit programs.
struct InstrumentGmPlacement {
  int instrumentIndex = 0;
  int bank = 0;
  int program = 0;
  bool drum = false;
  bool explicitMetadata = false;
  bool movedForDuplicate = false;
};

[[nodiscard]] std::vector<InstrumentGmPlacement> instrumentGmPlacements(const config::InstrumentModel& model);

// Destination is a file for SF2, and for an individual SFZ or chipsynth export.  It is a directory for a
// bulk SFZ or chipsynth export.  Existing unrelated files are never deleted; same-named outputs are replaced.
[[nodiscard]] InstrumentExportResult exportInstruments(
    const std::string& destination, const config::InstrumentModel& model, const play::AkaoBank* bank,
    const InstrumentExportOptions& options = {});

}  // namespace akseq::exporter
