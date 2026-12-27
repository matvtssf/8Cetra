#pragma once

#include "akseq/base/error.h"
#include "akseq/driver/driver.h"

#include <cstdint>
#include <span>

namespace akseq::codec::genesis {

struct GenesisImportOptions {
  // The caller's "listen length" clamp.  Zero means the whole VGM timeline.
  double maxSeconds = 0.0;
  // Optional VGM SFX captures still keep their notes; these switches only
  // control the optional sample-bearing chips.  FM and PSG are always read.
  bool includeDacStreams = true;
  bool includePwm = true;
  bool includeRf5c164 = true;
};

struct GenesisImportReport {
  int fmTracks = 0;
  int fmPatches = 0;
  int psgTracks = 0;
  int dacClips = 0;
  int rf5c164Tracks = 0;
  int rf5c164Clips = 0;
  int pwmTracks = 0;
  int notes = 0;
  int loopStartTick = 0;
  int loopEndTick = 0;
  bool looped = false;
  std::string sourceFamily;  // "genesis", "segacd" or "genesis32x"
};

// Import a VGM / VGZ capture.  The result is a normal ImportedSong: the
// sequence is a compact AKAO-shaped display/edit projection, while the bank
// carries the Genesis voice rows (`genesisPatches`, `sourcePcm`) and an
// instrument model whose FM voices expose all four operators.
[[nodiscard]] base::Result<driver::ImportedSong> importGenesisVgm(
    std::span<const std::uint8_t> bytes, const GenesisImportOptions& options = {},
    GenesisImportReport* report = nullptr);

// The same importer over an already-flattened VgmFile.  Useful for the ROM
// extractors and for the tests.
[[nodiscard]] base::Result<driver::ImportedSong> importGenesisVgmFile(
    const struct VgmFile& file, const GenesisImportOptions& options = {},
    GenesisImportReport* report = nullptr);

}  // namespace akseq::codec::genesis
