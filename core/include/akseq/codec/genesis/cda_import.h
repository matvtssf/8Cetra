#pragma once

#include "akseq/base/error.h"
#include "akseq/driver/driver.h"

#include <cstdint>
#include <span>
#include <string>

namespace akseq::codec::genesis {

struct GenesisCdaImportReport {
  int sampleRate = 0;
  int frames = 0;
  int channels = 0;
  int durationTicks = 0;
};

// A Red Book / CD-DA sidecar capture (an MP3 track beside Sonic CD's data
// ISO).  This is the audio-only sibling of the VGM importer: one Cda bank
// row, one single-note track spanning the whole decoded PCM, played through
// the Genesis-family renderer's streaming-sample pool.  It is NOT a chip
// instrument and does not pretend to be RF5C164.
[[nodiscard]] base::Result<driver::ImportedSong> importGenesisCda(
    std::span<const std::uint8_t> bytes, const std::string& title = "CD audio",
    double maxSeconds = 0.0, GenesisCdaImportReport* report = nullptr);

}  // namespace akseq::codec::genesis
