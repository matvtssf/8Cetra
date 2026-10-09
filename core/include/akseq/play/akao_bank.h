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

// =============================================================================
// ONE SAMPLE SECTION, AND WHY THERE IS MORE THAN ONE
// =============================================================================
//
// The FF7 image holds two of these, and until now we read only the first. The reference says so
// outright - `AkaoScanner.cpp`, the hard-coded FF7 loader:
//
//   const AkaoInstrDatLocation instrLocation (0xe0000, 0x156000,  0, 128);
//   const AkaoInstrDatLocation instr2Location(0x158000, 0x196000, 53,  75); // One-Winged Angel
//   // Add choir samples for One-Winged Angel.
//
// (the field order is `(instrAllOffset, instrDatOffset, startingArticulationId, numArticulations)`),
// and `AkaoColl::mapSampleCollections` states how two collections combine:
//
//   * order them by `starting_art_id`, ascending;
//   * an articulation's id is `sampcoll->starting_art_id + i`;
//   * `artIdToSampleNumMap[artId] = akArts[i].sample_num + cumulativeSamples`.
//
// ITS SECOND LINE IS COMMENTED OUT IN THE REFERENCE, and its guard tests an address that does not
// hold that value - so the reference never loads collection 2 either, and one song in this whole
// collection is short of its choir because of it. That song is One-Winged Angel, and the choir is
// what the user asked for.
//
// WHY IT MATTERS SO MUCH MORE THAN IT LOOKS. Both collections upload into SPU RAM, and they
// OVERLAP: collection 1 occupies 0x1010..0x76FA0 and collection 2 occupies 0x38560..0x75A40. So the
// SAME articulation address (art 53's `spuStart`, 0x38560) means DIFFERENT SAMPLE BYTES depending on
// which collection was uploaded last. Uploading collection 2 second - which is the reference's
// order, and which a captured real SPU RAM confirms byte for byte - is therefore the whole
// mechanism. Measured on a real capture: reading its RAM at 0x38560 gives collection 2's bytes, not
// collection 1's.
//
// AND THAT IS WHY ARTS 53..58 HAD TO BE OVERRIDDEN. Collection 1's art 54 names 0x3BD40 and its art
// 55 names 0x3DF40; collection 2's name 0x46350 and 0x4BED0. Reading `program % 93` from collection 1
// alone cannot reach the choir, because the samples the choir lives in are the ones collection 2
// brings with it.
//
// ONLY COLLECTION 1'S FIELDS ARE MIRRORED IN `AkaoBank` ITSELF, so every existing consumer - the
// player's upload, the app's sample panel, `psfinfo --bank` - keeps working unchanged; the second
// collection lives in `collections`.
struct AkaoSampleCollection {
  std::uint32_t spuDest = 0;             // where this section belongs in SPU RAM
  std::uint32_t sampleOffsetInImage = 0; // the section's first byte in the flattened image
  std::uint32_t sampleSize = 0;
  std::vector<std::uint8_t> samples;
  // The id of this collection's FIRST record. 0 for the primary; the reference hard-codes 53 for the
  // One-Winged Angel collection, and `find` DERIVES it instead - see `startingArtId` below.
  std::uint32_t startingArtId = 0;
  std::vector<AkaoArticulation> articulations;  // index 0 is art `startingArtId`

  [[nodiscard]] std::size_t articulationCount() const noexcept { return articulations.size(); }
};

struct AkaoBank {
  // ---- collection 1, the primary: unchanged fields, so nothing else had to change ----
  std::uint32_t spuDest = 0;             // where the sample section belongs in SPU RAM
  std::uint32_t sampleOffsetInImage = 0; // why the image offset is kept: for reporting
  std::uint32_t sampleSize = 0;
  std::vector<std::uint8_t> samples;     // the sample section, copied

  // EVERY collection, primary first. Its `articulations` are this collection's own; `AkaoBank::
  // articulations` below is the MERGED view the player reads.
  std::vector<AkaoSampleCollection> collections;

  // THE MERGED ARTICULATION LIST, indexed by absolute articulation id - so `articulations[53]` is the
  // one the sequence reaches with a `ProgramChange 53`, whatever collection it came from. A later
  // collection overrides an earlier one for the ids it actually defines.
  std::vector<AkaoArticulation> articulations;

  [[nodiscard]] std::size_t articulationCount() const noexcept { return articulations.size(); }
  [[nodiscard]] bool empty() const noexcept { return articulations.empty() || samples.empty(); }

  // Locate the bank in a flattened PSF image. STRUCTURAL, NOT OFFSET-BASED, and that is now load
  // bearing rather than a preference: the reference's offsets and this project's own measurement of
  // them disagreed by exactly 0x800 for a whole round (the PSF frame offset), and a reader that finds
  // its sections by shape is immune to that. It looks for the destination/size header whose sample
  // section starts with the documented 16 zero bytes, then for the run of articulation records that
  // follows the samples; then, for each further section, identifies it by anchor record matching.
  // Primary articulations (0..92) are preserved without being overwritten; additional collections (such
  // as the 6 choir articulations) are assigned their own sample numbers (93..98) and mapped to
  // non-overlapping SPU RAM.
  [[nodiscard]] static std::optional<AkaoBank> find(std::span<const std::uint8_t> image);

  // Return the collection that owns the given articulation index.
  [[nodiscard]] const AkaoSampleCollection* collectionForArticulation(std::size_t index) const noexcept;

  // Copy EVERY collection's sample section into sound RAM at its own destination.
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
