#pragma once

#include "akseq/base/error.h"
#include "akseq/driver/driver.h"

#include <cstdint>
#include <span>
#include <string>
#include <vector>

namespace akseq::codec::genesis {

// PCM streamed audio (as distinct from the RF5C164 sample chip and from
// CD-DA sidecars).  The renderer already routes Stream and Cda through the
// same hidden streaming pair; this importer sets the separate Stream kind so
// the source/instrument metadata and VU accounting do not misname it CDA.
struct GenesisStreamImportReport {
  std::uint32_t sampleRate = 0;
  std::uint64_t frames = 0;
  int channels = 1;
  int durationTicks = 0;
};

// Decode a PCM16/8-bit RIFF/WAVE into mono samples (multi-channel is averaged
// like the Samples-tab WAV import).  Exposed so both the file-open route and
// tests use one decoder.
[[nodiscard]] base::Result<std::vector<std::int16_t>> decodePcmWavForStream(
    std::span<const std::uint8_t> bytes, std::uint32_t* sampleRate = nullptr,
    int* channels = nullptr);

[[nodiscard]] base::Result<driver::ImportedSong> importGenesisStreamedPcm(
    std::vector<std::int16_t> pcm, std::uint32_t sampleRate, const std::string& title,
    double maxSeconds = 0.0, GenesisStreamImportReport* report = nullptr);

[[nodiscard]] base::Result<driver::ImportedSong> importGenesisStreamedWav(
    std::span<const std::uint8_t> bytes, const std::string& title, double maxSeconds = 0.0,
    GenesisStreamImportReport* report = nullptr);

}  // namespace akseq::codec::genesis
