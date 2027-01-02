#include "akseq/play/bank_instrument_model.h"

#include "akseq/codec/akao/akao_seq.h"
#include "akseq/config/instrument_model.h"

#include <algorithm>

namespace akseq::play {

void alignModelInstrumentsToBank(const AkaoBank& bank, config::InstrumentModel& model) {
  if (bank.instrumentLayout.empty() && !bank.programMap.empty()) {
    for (config::Instrument& instrument : model.instruments) {
      if (instrument.program < 0 || !instrument.regions.empty() || !instrument.drumRecords.empty()) {
        continue;
      }
      const std::size_t articulation = bank.articulationForProgram(instrument.program);
      if (articulation >= bank.articulationCount()) continue;
      instrument.samples.clear();
      instrument.samples.push_back(static_cast<int>(articulation));
    }
  }
}

void copyBankGenesisPatchesToModel(const AkaoBank& bank, config::InstrumentModel& model) {
  if (bank.genesisPatches.empty()) return;

  const auto patchForRow = [&bank](std::size_t row) -> const config::GenesisPatch* {
    if (row >= bank.articulationCount() || row >= bank.genesisPatches.size()) return nullptr;
    return &bank.genesisPatches[row];
  };

  for (config::Instrument& instrument : model.instruments) {
    const config::GenesisPatch* patch = nullptr;
    // A grouped instrument names its articulations directly; a 1:1 instrument's program is the
    // more authoritative join because the bank may map it to a different row.
    for (const int sample : instrument.samples) {
      if (sample < 0) continue;
      patch = patchForRow(static_cast<std::size_t>(sample));
      if (patch != nullptr) break;
    }
    if (patch == nullptr && instrument.program >= 0) {
      patch = patchForRow(bank.articulationForProgram(instrument.program));
    }
    if (patch == nullptr) continue;
    if (patch->kind == config::GenesisVoiceKind::Fm && patch->hasFm) {
      instrument.hasFm = true;
      instrument.fmPatch = patch->fm;
    } else {
      instrument.hasFm = false;
      instrument.fmPatch = {};
    }
  }
}

std::vector<int> programsUsedInSequence(const codec::akao::Sequence& sequence) {
  std::vector<int> programs;
  for (const codec::akao::Track& track : sequence.tracks) {
    int program = 0;
    for (const codec::akao::Event& event : track.events) {
      if (event.category == codec::akao::Category::Control && event.opcode == 0xA1 &&
          event.operandBytes >= 1) {
        program = static_cast<int>(event.raw[0]);
        continue;
      }
      if (event.category == codec::akao::Category::Note) programs.push_back(program);
    }
  }
  std::sort(programs.begin(), programs.end());
  programs.erase(std::unique(programs.begin(), programs.end()), programs.end());
  return programs;
}

std::vector<int> usedSampleRowsInSong(const AkaoBank& bank, const codec::akao::Sequence& sequence,
                                      std::uint16_t sequenceId) {
  std::vector<int> rows;
  if (bank.articulationCount() == 0) return rows;
  for (const int program : programsUsedInSequence(sequence)) {
    const std::size_t articulation = bank.articulationForProgram(program, sequenceId);
    if (articulation < bank.articulationCount()) rows.push_back(static_cast<int>(articulation));
  }
  std::sort(rows.begin(), rows.end());
  rows.erase(std::unique(rows.begin(), rows.end()), rows.end());
  return rows;
}

}  // namespace akseq::play
