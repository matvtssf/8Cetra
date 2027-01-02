#pragma once

// BANK <-> INSTRUMENT MODEL ALIGNMENT
//
// The editable InstrumentModel is built from an AkaoBank's articulation count and names, but
// playback resolves a ProgramChange through the bank's programMap.  Those two number spaces are
// not always the same (FF4 maps sample ids 1..22 to rows 0..21, FF6's map is per song, a
// Genesis conversion maps a song program to a source sample row).  These helpers are the one
// place that makes the model describe the rows the Player will actually sound.

#include "akseq/play/akao_bank.h"

#include <cstdint>
#include <vector>

namespace akseq::config {
struct InstrumentModel;
}

namespace akseq::codec::akao {
struct Sequence;
}

namespace akseq::play {

// Align one-sample instrument assignments with `bank.articulationForProgram`.  Grouped banks
// (instrumentLayout) already carry their regions and are left alone.  Banks with no programMap
// keep the historical 1:1 shape from modelFromBank.
void alignModelInstrumentsToBank(const AkaoBank& bank, config::InstrumentModel& model);

// Copy each bank row's Genesis voice metadata into the instruments that resolve to that row.
// This is how the Instruments tab shows the exact FM patch a conversion committed, and how a
// DAC/PSG row stops claiming an old FM patch.
void copyBankGenesisPatchesToModel(const AkaoBank& bank, config::InstrumentModel& model);

// The distinct programs that have at least one note in `sequence`.  A track's implicit initial
// program is 0; a ProgramChange after the last note does not make that program used.
[[nodiscard]] std::vector<int> programsUsedInSequence(const codec::akao::Sequence& sequence);

// The distinct articulation rows the sequence's used programs select in `bank`.  The caller
// supplies the bank the sequence's program numbers refer to (for a bridged source, the wrapped
// bankForBridgedAkao view).
[[nodiscard]] std::vector<int> usedSampleRowsInSong(const AkaoBank& bank,
                                                    const codec::akao::Sequence& sequence,
                                                    std::uint16_t sequenceId = 0);

}  // namespace akseq::play
