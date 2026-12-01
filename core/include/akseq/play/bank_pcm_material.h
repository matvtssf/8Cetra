// Akao Sequencer — the shared BANK -> PCM material builder for the software-sounding engines (docs/189 P5).
//
// WHY IT IS SHARED. The software-mixer engine (IT/NDS) and the SPU2 engine (FFX) both sound a session's PS1 sample bank:
// the PSX-ADPCM sections are decoded once by `play::decodeSpuAdpcm`, the loop comes from the ADPCM blocks' own FLAGS
// (Loop-Start 0x04, End|Repeat 0x02 - byte 1 of each 16-byte block; byte 0 is filter/shift), and the resulting PCM is
// handed to the seconds-based scheduler as `SdspSampleSource::pcm`. Both engines must do this identically or they would
// disagree about the same bank, so the builder lives here and neither engine owns a second copy.
//
// A row is left EMPTY (not fabricated) when its articulation cannot be located in its collection, and the engines count
// the notes that asked for it as missing.

#ifndef AKSEQ_PLAY_BANK_PCM_MATERIAL_H
#define AKSEQ_PLAY_BANK_PCM_MATERIAL_H

#include "akseq/play/akao_bank.h"
#include "akseq/play/sdsp_engine.h"

#include <cstddef>
#include <cstdint>
#include <vector>

namespace akseq::play {

struct BankPcmMaterial {
  // OWNER of the decoded PCM: `sources` holds spans into this vector and both live as long as the material.
  std::vector<std::vector<std::int16_t>> pcm;
  std::vector<SdspSampleSource> sources;
  std::size_t decodedSamples = 0;
  // Rows that sound the importer's OWN frames (`SourcePcm`), not a PSX-ADPCM decode. The software mixer skips its
  // click-repair fades/crossfade for these: the module's loop is already exact.
  std::size_t nativeSamples = 0;
};

// Decode every articulation row of the bank (the merged view) into PCM. Never throws; an unlocatable row stays empty.
[[nodiscard]] BankPcmMaterial buildBankPcmMaterial(const AkaoBank& bank);

}  // namespace akseq::play

#endif  // AKSEQ_PLAY_BANK_PCM_MATERIAL_H
