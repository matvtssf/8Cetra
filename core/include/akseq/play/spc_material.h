// Akao Sequencer — the S-DSP SAMPLE MATERIAL a .spc snapshot supplies, and the S-DSP's own register lanes.
//
// WHY IT IS SHARED. The sequencer's native S-DSP engine is fed the session snapshot's ARAM through the DIR page, joined
// to the hub's sample identities by `AkaoArticulation::sourceDirSlot` (docs/189 P4). The Song List preview must hear the
// SAME material through the SAME engine, so the join lives here and both callers use it. `SpcSdspMaterial` also carries
// the snapshot's PMON/NON/FLG facts, which are engine configuration, not a caller's guess.
//
// A row whose articulation names no DIR slot falls back to its own ordinal only when that ordinal is a valid DIR entry
// (the Suzuki/N-SPC builds); anything unknown stays empty so the engine counts it missing instead of sounding a guess.

#ifndef AKSEQ_PLAY_SPC_MATERIAL_H
#define AKSEQ_PLAY_SPC_MATERIAL_H

#include "akseq/play/akao_bank.h"
#include "akseq/play/sdsp_engine.h"

#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

namespace akseq::play {

struct SpcSdspMaterial {
  std::vector<SdspSampleSource> samples;
  std::size_t rows = 0;
  std::size_t resolved = 0;
  // The S-DSP's own routing/clock lanes, read from the snapshot's DSP registers (0x2D PMON, 0x3D NON, 0x6C FLG).
  std::uint8_t pitchModulationMask = 0;
  std::uint8_t noiseMask = 0;
  int noiseRate = 0;
  // Hardware S-DSP MVOL ($0C MVOLL, $1C MVOLR), signed 8-bit normalized by / 127.0.
  bool hasMasterVolume = false;
  double masterVolumeLeft = 0.5;
  double masterVolumeRight = 0.5;
  // BSGAME/CT global song gain at ARAM DP[$4D] (0..255 -> / 255.0), 1.0 when zero or absent.
  double songMasterGain = 1.0;
};

// `bank` may be null: then the caller is the Suzuki/N-SPC legacy-ordinal case and 256 rows are attempted.
[[nodiscard]] SpcSdspMaterial buildSpcSdspMaterial(std::span<const std::uint8_t> aram, int directoryPage,
                                                   const AkaoBank* bank,
                                                   std::span<const std::uint8_t> dspRegisters);

}  // namespace akseq::play

#endif  // AKSEQ_PLAY_SPC_MATERIAL_H
