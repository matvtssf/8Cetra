// Akao Sequencer -- Konami SNES (V1-V6) -> AKAO-shaped playback bridge & curve tables.

#pragma once

#include "akseq/codec/akao/akao_seq.h"
#include "akseq/codec/snes/konami_spc.h"

#include <cstdint>
#include <string>
#include <vector>

namespace akseq::codec::snes {

struct KonamiSnesTargetOptions {
  // Logical program index -> bank articulation row (-1 = none).
  std::vector<std::int32_t> programMap;
  // Percussion note (0..0x5F) -> bank articulation row (-1 = none).
  std::vector<std::int32_t> percMap;
  // Percussion note (0..0x5F) -> MIDI pan 0..127 (-1 = keep track pan).
  std::vector<std::int16_t> percPan;
  KonamiSnesVersion version = KonamiSnesVersion::V1;
  std::int32_t loopStartTick = -1;
  std::int32_t loopEndTick = -1;
  std::vector<std::int32_t> trackLoopStartTicks;
  std::vector<std::int32_t> trackLoopEndTicks;
  std::uint16_t headTempoPeriod = 0;
};

struct KonamiSnesTargetSong {
  akao::Sequence sequence;  // driver = SourceDriver::Akao
  std::vector<std::string> tally;
};

[[nodiscard]] std::uint16_t konamiSnesTempoPeriodFor(KonamiSnesVersion version,
                                                     std::uint8_t tempo) noexcept;

// VGMTrans VOL_TABLE (V2-V6) or linear identity (V1). Returns 1..127.
[[nodiscard]] std::uint8_t konamiSnesVolumeScalar(KonamiSnesVersion version,
                                                   std::uint8_t vel7) noexcept;

// VGMTrans PAN_VOLUME_LEFT/RIGHT_V1/V2 or PAN_TABLE (V3-V6). Returns 0..1 normalized gains.
void konamiSnesPanGains(KonamiSnesVersion version, std::uint8_t pan,
                        double* leftOut, double* rightOut) noexcept;

// Returns 0..127 MIDI/AKAO pan derived from the version's pan table.
[[nodiscard]] std::uint8_t konamiSnesMidiPan(KonamiSnesVersion version,
                                             std::uint8_t pan) noexcept;

[[nodiscard]] KonamiSnesTargetSong konamiSnesToAkao(const akao::Sequence& landed,
                                                    const KonamiSnesTargetOptions& options);

}  // namespace akseq::codec::snes
