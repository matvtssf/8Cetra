// Akao Sequencer -- Neverland SNES (Lufia 1/2) -> AKAO-shaped playback bridge.

#pragma once

#include "akseq/codec/akao/akao_seq.h"
#include "akseq/codec/snes/lufia_spc.h"

#include <cstdint>
#include <string>
#include <vector>

namespace akseq::codec::snes {

struct LufiaTargetOptions {
  LufiaVersion version = LufiaVersion::Lufia1;
  const std::vector<std::int32_t>* programMap = nullptr;
  const std::vector<LufiaSong::PercEntry>* percussion = nullptr;
  const std::vector<std::int32_t>* percRow = nullptr;
  std::int32_t loopStartTick = -1;
  std::int32_t loopEndTick = -1;
  std::uint16_t headTempoPeriod = 0;
};

struct LufiaTargetSong {
  akao::Sequence sequence;  // driver = SourceDriver::Akao
  std::vector<std::string> tally;
};

[[nodiscard]] std::uint16_t lufiaTempoPeriodFor(std::uint8_t timer0Reload) noexcept;

[[nodiscard]] LufiaTargetSong lufiaToAkao(const akao::Sequence& landed,
                                          const LufiaTargetOptions& options);

}  // namespace akseq::codec::snes

