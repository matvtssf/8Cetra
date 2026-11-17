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

// ONE ALREADY-DECODED PCM SAMPLE for exportSf2FromSamples. This is the central format's sample
// description — name, PCM, loop, root key — with no console encoding in it: for a PS1 family the PCM
// comes from decoding the game's own SPU blocks (their source format), for a GameCube/Wii family from
// the hub's native ADPCM4 decode. The SF2 file itself is plain PCM either way.
struct Sf2PcmSample {
  std::string name;
  std::vector<std::int16_t> pcm;
  std::uint32_t loopStart = 0;   // in samples; end is exclusive
  std::uint32_t loopEnd = 0;
  bool loopRepeat = false;
  int unityKey = 60;
  int fineTuneCents = 0;
  int sampleRate = 44100;        // written per sample: the SF2 honours it for pitch
};

// THE GENERIC EXPORT'S WRITER: PCM + the instrument model in, a complete SF2 out. Model rows carry
// `program` (the document's own program space — for hub-first families that is the slot table) and
// per-key regions whose `sample` indexes `samples`. Melodic rows become presets with one zone per
// region; Drum rows become bank-128 kit presets with one zone per key region. No envelopes are emitted
// yet: the SF2 defaults (instant attack, full sustain) match the transparent shape the hub-first
// bake uses, and the hub's fitted ADSR lanes are a named follow-up.
bool exportSf2FromSamples(const std::string& path,
                          const std::vector<Sf2PcmSample>& samples,
                          const config::InstrumentModel& model,
                          std::string* error = nullptr);

}  // namespace akseq::sf2

#endif  // AKSEQ_SF2_SF2_EXPORT_H
