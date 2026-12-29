// Akao Sequencer -- SNESMOD (Impulse Tracker -> SPC700) -> AKAO-shaped playback bridge.
#pragma once

#include "akseq/codec/akao/akao_seq.h"

#include <cstdint>
#include <string>
#include <vector>

namespace akseq::codec::snes {

struct SnesModTargetOptions {
  // Module instrument index (0..63) -> bank articulation row (-1 = none).
  std::vector<std::int32_t> programMap;
};

struct SnesModTargetSong {
  akao::Sequence sequence;  // driver = SourceDriver::Akao
  std::vector<std::string> tally;
};

[[nodiscard]] SnesModTargetSong snesModToAkao(const akao::Sequence& landed,
                                              const SnesModTargetOptions& options);

}  // namespace akseq::codec::snes
