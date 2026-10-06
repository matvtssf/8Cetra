// Akao Sequencer — the real FF7 sample bank.
//
// This closes dossier unknown U-5: how a `ProgramChange` number becomes a sample. The answer was in
// the psflib all along, and the format is documented by VGMTrans `Akao/AkaoInstr.cpp` (zlib), whose
// `AkaoSampColl` describes AKAO VERSION_1_0/1_1 exactly.
//
// Layout in the FF7 psflib image, found structurally rather than by hard-coded offsets:
//
//   instrAllOffset + 0x00  u32  SPU destination address      (0x1010 in FF7)
//   instrAllOffset + 0x04  u32  sample section size          (0x75F90 = 483,216 bytes)
//   instrAllOffset + 0x10       sample section, ADPCM, uploaded to SPU RAM at the destination
//   <after the samples>         93 articulation records, 0x40 bytes each
//
// An articulation record (VERSION_1_0 and 1_1 share this layout):
//
//   +0x00 u32  sample start address   (ABSOLUTE SPU address, not an offset)
//   +0x04 u32  loop start address     (ABSOLUTE SPU address)
//   +0x08 u8   ADSR attack rate       +0x09 u8  decay rate
//   +0x0A u8   sustain level          +0x0B u8  sustain rate
//   +0x0C u8   release rate           +0x0D u8  attack mode
//   +0x0E u8   sustain mode           +0x0F u8  release mode
//   +0x10 12 x u32 base pitch for C..B; the C entry gives the sample's natural rate
//
// Two things confirm this reading rather than it merely being plausible:
//   * `spuDest + sampleSize` lands exactly where the articulation table begins, so the two
//     independent halves of the structure agree on the same boundary;
//   * the first 16 bytes of the sample section are zero, which is what VGMTrans documents as the
//     marker that a sample begins there — and articulation 0's start address is exactly `spuDest`.
//
// The loop is NOT applied from the record: the ADPCM blocks in the sample data carry their own loop
// flags, and `applyLoopFlags` already honours them.

#pragma once

#include "akseq/chip/spu_voice.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <vector>

namespace akseq::play {

struct AkaoArticulation {
  std::uint32_t spuStart = 0;  // absolute SPU byte address
  std::uint32_t spuLoop = 0;   // absolute SPU byte address
  chip::spu::EnvelopeRegister adsr{};
  // The eight raw ADSR fields the register above was composed from:
  // attackRate, decayRate, sustainLevel, sustainRate, releaseRate, attackMode, sustainMode,
  // releaseMode. Kept because the SEQUENCE can override them one field at a time (0xAD..0xB2,
  // 0xB7, 0xBB, 0xBF), and a composed register cannot be edited field-wise without decomposing it.
  std::array<std::uint8_t, 8> adsrFields{};
  int unityKey = 72;           // the key that plays the sample at its natural rate
  int fineTuneCents = 0;       // residual tuning, in cents
};

// Compose the SPU's 32-bit ADSR register from the eight AKAO rate/mode bytes, as the reference
// implementation does. Public so the player can recompose a register after a sequence event has
// changed one field.
[[nodiscard]] chip::spu::EnvelopeRegister adsrFromFields(const std::uint8_t* fields) noexcept;

struct AkaoBank {
  std::uint32_t spuDest = 0;             // where the sample section belongs in SPU RAM
  std::uint32_t sampleOffsetInImage = 0; // why the image offset is kept: for reporting
  std::uint32_t sampleSize = 0;
  std::vector<std::uint8_t> samples;     // the sample section, copied
  std::vector<AkaoArticulation> articulations;

  [[nodiscard]] std::size_t articulationCount() const noexcept { return articulations.size(); }
  [[nodiscard]] bool empty() const noexcept { return articulations.empty() || samples.empty(); }

  // Locate the bank in a flattened PSF image. Structural, not offset-based: it looks for the
  // destination/size header whose sample section starts with the documented 16 zero bytes, then for
  // the run of articulation records that follows the samples. Returns nullopt when there is none,
  // so a caller can fall back rather than fail.
  [[nodiscard]] static std::optional<AkaoBank> find(std::span<const std::uint8_t> image);

  // Copy the sample section into sound RAM at `spuDest`.
  void upload(chip::spu::Ram& ram) const noexcept;

  // The SPU pitch register for `key` on an articulation, relative to its own natural rate.
  //
  // `outputRate` IS NOT DECORATION. VxPitch is a step in SOURCE SAMPLES PER OUTPUT SAMPLE
  // (spu_rate.h), and the bank's samples are 44100 Hz ADPCM, so 0x1000 means "the sample plays at its
  // recorded rate" only when the output rate IS the chip's 44100. At 48000 a register of 0x1000 makes
  // the voice consume 48000 source samples a second instead of 44100, which plays the music
  // 48000/44100 = 1.0884x fast - +147 cents, nearly a semitone and a half sharp. So the register is
  // scaled by kSpuNativeRate/outputRate and 0x1000 means 44100 Hz at any output rate.
  //
  // The default is the native rate, so a 44100 caller is unaffected and a caller that forgets cannot
  // silently detune: it gets the hardware's own answer rather than 48000/44100 of a semitone.
  [[nodiscard]] std::uint16_t pitchFor(int key, std::size_t articulation,
                                       unsigned outputRate = chip::spu::kSpuNativeRate) const noexcept;
};

}  // namespace akseq::play
