// Akao Sequencer - the PSX (8Cetra) reverb chooser, SHARED BY EVERY SNES INPUT DRIVER.
//
// WHY THIS EXISTS AND WHY IT LIVES HERE. Every SNES AKAO driver configures the S-DSP's ECHO unit with its own
// delay, feedback and filter, and the PSX side has no equivalent registers: it has SIX fixed reverb PRESETS,
// each a network of comb and all-pass delay paths. Choosing between them is therefore a property of the two
// CHIPS, not of any one game's driver -- FF4 is the first driver that needed it, not the owner of it. This
// header is in `chip/` beside `spu_reverb.h` for that reason, and the names carry no driver name.
//
// WHO CALLS IT, AND WHERE EACH DRIVER'S DELAY COMES FROM:
//   * FF4 (`codec/snes/akao_snes_v1.cpp`) - the S-DSP ECHO DELAY from the song's own `D4` command, falling
//     back to the snapshot's `$7D` register; its conversion sets `Ff4ConvertOptions::echoDelayMs`.
//   * FF5 (`codec/snes/akao_snes_v3_convert.cpp`) - the SNAPSHOT's `$7D` (EDL, 16 ms units), read from the
//     DSP block at `0x10100`; measured 0x05 (80 ms) across the corpus but READ rather than assumed.
//   * FF6 - the same shape when its half lands; its driver's echo delay is a per-song register too.
//   * `tools/psfinfo --ff4-echo` - the reporting mode, which prints this table beside a source's registers.
//
// THE SEAM: the chooser takes the DELAY (and, where a caller has one, the echo VOLUME) as parameters and
// assumes nothing about which driver produced them. Nothing inside it names FF4, and nothing inside it reads
// a register.
#pragma once

#include "akseq/chip/spu_reverb.h"

#include <cmath>
#include <cstdint>
#include <span>

namespace akseq::chip {

// One reachable PSX reverb preset, with its delay paths measured from the preset table itself rather than
// typed in, so the reported extents cannot drift away from the presets the player runs.
struct PsxReverbPreset {
  unsigned type = 0;  // the `reverbType` value written to the sequence header
  const char* name = "";
  double shortestPathMs = 0.0;
  double longestPathMs = 0.0;  // the extent: the preset's longest delay path
};

// The reachable presets, types 1..6. Type 0 is Room and `reverbPresetForType(0)` returns nullptr, so Room is
// NOT reachable in this project and is deliberately not a candidate.
[[nodiscard]] std::span<const PsxReverbPreset> psxPresets() noexcept;

// One source echo setting as far as the PSX side can express it. `feedbackConverted` and `firConverted` are
// constants - false - and are fields rather than comments so a caller cannot forget that the source's
// feedback and filter have NO PSX equivalent.
struct PsxReverbChoice {
  unsigned reverbType = 4;             // the preset this project emits: Hall (see below)
  const char* presetName = "Hall";
  double presetLongestPathMs = 0.0;    // that preset's extent
  double delayErrorMs = 0.0;           // presetLongestPathMs - echoDelayMs; negative means a short tail
  // THE RULE THAT WAS REPLACED, KEPT AS A READING. A pure "match the delay" rule picks by nearest EXTENT, and
  // for an 80 ms echo that is Half Echo (79.9 ms). Reported so the difference between the two choices stays
  // visible in the diagnostics and in `psfinfo` rather than only in a comment.
  unsigned nearestExtentType = 4;
  const char* nearestExtentName = "Hall";
  double nearestExtentErrorMs = 0.0;   // that preset's extent minus the echo delay
  std::uint16_t depth = 0;             // the 0xEA depth, 0..kPsxReverbDepthFullWet
  bool feedbackConverted = false;
  bool firConverted = false;
};

// The 0xEA depth the player treats as full wet (`spu_reverb.h` setDepth), exposed so a test and the reporting
// modes do not have to re-type it.
inline constexpr std::uint16_t kPsxReverbDepthFullWet = 10240;

// Map a source echo volume (a 7-bit return level, 0..127) and echo delay (milliseconds) onto what the PSX
// reverb can express. Pure: no state and no side effects, so the table a tool prints is the table the
// converters use. `echoVolume` is accepted for every caller even when a driver does not need it (FF5 derives
// its own depth from the snapshot); pass 0 for "the volume is handled elsewhere".
[[nodiscard]] PsxReverbChoice psxReverbFromEchoDelay(int echoVolume, double echoDelayMs) noexcept;

// Just the preset choice, for a sequence header, which needs the type and not the depth. This project emits
// HALL for every delay (see `psxReverbFromEchoDelay`), so the delay is accepted and ignored; it is kept in the
// signature because callers have one and because the reading it would have decided is available as
// `PsxReverbChoice::nearestExtentType`.
[[nodiscard]] unsigned reverbTypeForDelay(double echoDelayMs) noexcept;

// The Hall preset's own delay path closest to the source echo delay, in ms - the number that answers "what
// does this echo tap best match inside Hall". Measured from the preset table, not described.
[[nodiscard]] double closestHallPathMs(double echoDelayMs) noexcept;

}  // namespace akseq::chip
