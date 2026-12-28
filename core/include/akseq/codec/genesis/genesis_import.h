#pragma once

#include "akseq/base/error.h"
#include "akseq/config/fm_patch.h"
#include "akseq/driver/driver.h"

#include <cstdint>
#include <span>
#include <string>
#include <vector>

namespace akseq::codec::genesis {

// A driver-side software pitch LFO observed while executing a ROM driver.
// Its depth is stated in the driver's own frequency-register (F-number) units,
// not cents, because that is what a MUCOM-style driver accumulates; the
// importer turns it into the hub's cents lane at each note's own pitch.
struct GenesisSoftwareLfo {
  enum class Action : std::uint8_t { Arm, Depth, Off };
  std::uint64_t sample = 0;
  int channel = 0;  // native YM2612 channel 0..5
  bool psg = false; // channel is an SN76489 tone/noise channel instead of a YM2612 channel
  Action action = Action::Off;
  int delayTicks = 0;              // per-note delay, legacy 240 Hz import ticks
  double delaySeconds = 0.0;       // per-note delay in real seconds (preferred when > 0)
  double rateHz = 0.0;
  double depthFnumPeakToPeak = 0.0;  // peak-to-peak excursion in F-number units
  int shape = 9;                   // AKAO form: 9 is a triangle starting at zero
};

struct GenesisImportOptions {
  // The caller's "listen length" clamp.  Zero means the whole VGM timeline.
  double maxSeconds = 0.0;
  // Optional VGM SFX captures still keep their notes; these switches only
  // control the optional sample-bearing chips.  FM and PSG are always read.
  bool includeDacStreams = true;
  bool includePwm = true;
  bool includeRf5c164 = true;
  // A sound effect's pitch bends are often faster than the music vibrato the slur filter ignores
  // (Sonic 1's detune/modulation updates every 60 Hz frame, i.e. every 4 canonical ticks). Keep every
  // sustained pitch write as a slurred retune for an SFX capture; music keeps the 32-tick stability filter
  // that stops Green Hill's lead vibrato from becoming thousands of notes.
  bool captureFastPitchChanges = false;
  // Original-driver software LFO commands (SoR1's MUCOM $F4), sorted by
  // sample.  Empty for raw VGM and for drivers with no software LFO.
  std::vector<GenesisSoftwareLfo> softwareLfos;
  // Keep every pitch-register change as an absolute, fractional hub pitch-slide point instead of
  // turning sustained changes into slurred notes. SoR's drivers express both portamento and bend
  // as pitch-register writes while a key is held, so this preserves the trajectory without
  // mistaking the already-separated software LFO for bends.
  bool pitchChangesAsSlides = false;
  // Explicit BPM override; 0 means estimate from note/drum onsets (fallback 120.0 BPM).
  double tempoBpm = 0.0;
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

// A sampled-chip performance, for an original ROM driver that schedules its
// own samples rather than producing a static PCM-RAM image.  The sample rows
// are the real instruments (sign-magnitude RF5C164 bytes converted to signed
// PCM); the notes and controls are the driver's own scheduled events.
struct GenesisPerformanceSample {
  std::vector<std::int16_t> pcm;
  std::uint32_t sampleRate = 32552;
  int rootKey = 69;
  std::uint32_t loopStart = 0;
  std::uint32_t loopEnd = 0;
  bool looping = false;
  bool drum = false;
  std::string name;
};

struct GenesisPerformanceNote {
  std::uint64_t startSample = 0;
  std::uint64_t endSample = 0;
  int channel = 0;
  int program = 0;
  double pitch = 69.0;
};

struct GenesisPerformanceControl {
  std::uint64_t sample = 0;
  int channel = 0;
  bool pan = false;
  double value = 0.0;
};

// Build one ImportedSong from an optional register-capture base (FM/PSG) plus a
// sampled-chip performance whose sample rows come from the game's own sample
// bank.  `sampledKind` selects DAC, RF5C164 or 32X PWM tracks.
[[nodiscard]] base::Result<driver::ImportedSong> importGenesisPerformance(
    const struct VgmFile* baseFile, const GenesisImportOptions& options,
    config::GenesisVoiceKind sampledKind, std::vector<GenesisPerformanceSample> samples,
    std::vector<GenesisPerformanceNote> notes, std::vector<GenesisPerformanceControl> controls,
    GenesisImportReport* report = nullptr);

}  // namespace akseq::codec::genesis
