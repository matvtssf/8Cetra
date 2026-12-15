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
  // the bridge emits `0xA1` with the ROW index, the same convention the other source bridges
  // use. HELD BY VALUE so the controller's stored options outlive the open route (the
  // N-SPC route stores session members for the same reason; MMX2's map is 42 entries).
  std::vector<std::int32_t> programMap;
  std::int32_t loopStartTick = -1;
  std::int32_t loopEndTick = -1;
  // PER-TRACK LOOP TICKS (parallel to the landed sequence's tracks; -1 = a track with no
  // loop). The V3 driver gives each voice its own `$16` back-edge, so tracks can close at
  // different ticks (docs/237: Panzer's track 3 closes at 4608 while the others close at
  // 3840). When a row is present the bridge places that track's 0xC8/0xC9 at ITS ticks;
  // when the vectors are empty it falls back to loopStartTick/loopEndTick for the tracks
  // that carry a Capcom `LoopPoint` event (the older callers' shape).
  std::vector<std::int32_t> trackLoopStartTicks;
  std::vector<std::int32_t> trackLoopEndTicks;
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

// THE DRIVER'S 17-POINT LOUDNESS CURVE (byte-verbatim at ARAM `$0C6C`, docs/237 §237.6):
// the `$07` volume byte's DSP VxVOL value 0..255. The hub projection uses it too, so the
// editor's volume lane and the bridge's 0xA3 operand cannot disagree about what `$40` means.
[[nodiscard]] int mmx2VolumeScalarFor(std::uint8_t sourceVolume) noexcept;

[[nodiscard]] Mmx2TargetSong mmx2ToAkao(const akao::Sequence& landed,
                                        const Mmx2TargetOptions& options);

}  // namespace akseq::codec::snes
