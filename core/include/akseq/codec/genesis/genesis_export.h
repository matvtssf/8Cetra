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
  int skippedNotes = 0;
};

// Write a VGM 1.71 stream from the hub plan.  FM voices are written as real
// YM2612 operator setup + key-on/off register traffic, PSG voices as
// SN76489 tone/noise writes.  A note whose material is a sample-only chip
// (DAC / RF5C164 / PWM / CDA / Stream) is counted as skipped with a named
// diagnostic in this first writer increment; playback of those chips is the
// native renderer's job.
[[nodiscard]] base::Result<GenesisExportResult> exportGenesisVgm(
    const play::HubSchedule& plan, const play::AkaoBank& bank,
    const config::InstrumentModel* model = nullptr, const GenesisExportOptions& options = {});

}  // namespace akseq::codec::genesis
