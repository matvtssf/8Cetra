// Akao Sequencer -- Mega Man X2 (Capcom SNES "V3") -> AKAO-shaped playback bridge.

#pragma once

#include "akseq/codec/akao/akao_seq.h"
#include "akseq/codec/snes/mmx2_spc.h"

#include <cstdint>
#include <string>
#include <vector>

namespace akseq::codec::snes {

struct Mmx2TargetOptions {
  // program number -> articulation row the bank builder produced (-1 = no playable row);
  // the bridge emits `0xA1` with the ROW index, the same convention the other source bridges use.
  const std::vector<std::int32_t>* programMap = nullptr;
  std::int32_t loopStartTick = -1;
  std::int32_t loopEndTick = -1;
  // THE AKAO SNES TEMPO PERIOD for the head tempo (mmx2TempoPeriodFor of the song's first `$05`).
  std::uint16_t headTempoPeriod = 0;
};

struct Mmx2TargetSong {
  akao::Sequence sequence;  // driver = SourceDriver::Akao
  std::vector<std::string> tally;
};

// LAW: BPM = 78.125 * (tempo/256) -> the AKAO SNES tempo period, the same inverse
// `lufiaTempoPeriodFor` uses (`period = round(bpm / kBpmPerPeriod)`).
[[nodiscard]] std::uint16_t mmx2TempoPeriodFor(std::uint16_t tempoField) noexcept;

[[nodiscard]] Mmx2TargetSong mmx2ToAkao(const akao::Sequence& landed,
                                        const Mmx2TargetOptions& options);

}  // namespace akseq::codec::snes
