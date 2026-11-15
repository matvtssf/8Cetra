// Akao Sequencer — SoundFont 2 (SF2) Exporter.
//
// Permissive open-source SoundFont 2 (RIFF sfbk) export conforming to the SF2 2.04 specification.
// Decodes SPU-ADPCM sample articulations from AkaoBank to 16-bit PCM, builds sample headers (shdr)
// with loop flags and fine tuning, instruments (inst/ibag/igen), and presets (phdr/pbag/pgen)
// mapped to GM program and bank numbers from InstrumentModel.

#ifndef AKSEQ_SF2_SF2_EXPORT_H
#define AKSEQ_SF2_SF2_EXPORT_H

#include "akseq/codec/akao/akao_seq.h"
#include "akseq/config/instrument_model.h"
#include "akseq/play/akao_bank.h"

#include <string>

namespace akseq::sf2 {

// Export a complete SoundFont 2 (.sf2) file containing all sample articulations, instruments,
// and presets from the loaded bank and instrument model.
bool exportSf2(const std::string& path,
               const play::AkaoBank& bank,
               const config::InstrumentModel& model,
               std::string* error = nullptr);

// Overload that also reads sequence note occurrences to infer drum root keys when the bank
// itself stores no explicit drum unity key (e.g. PS1 FF7 AKAO drum programs).
bool exportSf2(const std::string& path,
               const play::AkaoBank& bank,
               const config::InstrumentModel& model,
               const codec::akao::Sequence* sequence,
               std::string* error = nullptr);

}  // namespace akseq::sf2

#endif  // AKSEQ_SF2_SF2_EXPORT_H
