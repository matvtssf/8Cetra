#pragma once

#include "akseq/base/error.h"
#include "akseq/config/instrument_model.h"
#include "akseq/play/akao_bank.h"
#include "akseq/play/hub_schedule.h"

#include <cstdint>
#include <string>
#include <vector>

namespace akseq::codec::genesis {

struct GenesisExportOptions {
  bool gzip = false;  // no gzip dependency in the writer; kept for the driver's filename contract
  std::string title;
};

struct GenesisExportResult {
  std::vector<std::uint8_t> bytes;
  std::vector<std::string> diagnostics;
  int fmNotes = 0;
  int psgNotes = 0;
  int rf5c164Notes = 0;
  int pwmNotes = 0;
  int dacNotes = 0;
  std::size_t dacPitchedSamples = 0;
  int skippedNotes = 0;
};

// Write a VGM 1.71 stream from the hub plan.  FM voices are written as real
// YM2612 operator setup + key-on/off register traffic, PSG voices as SN76489
// writes, RF5C164 PCM from its cache, 32X PWM from its stereo rows, and
// YM2612 DAC clips through the 0x2B enable / 0x2A sample registers.  CDA and
// generic Stream rows (sample-only kinds with no VGM encoding yet) are counted
// as skipped with a named diagnostic; playback of those is the native
// renderer's job.
[[nodiscard]] base::Result<GenesisExportResult> exportGenesisVgm(
    const play::HubSchedule& plan, const play::AkaoBank& bank,
    const config::InstrumentModel* model = nullptr, const GenesisExportOptions& options = {});

}  // namespace akseq::codec::genesis
