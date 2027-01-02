#pragma once

// Fast single-cycle YM2612 timbre fitter ported from BPS_Engine (mdfm_fastrender,
// mdfm_fit, mdfm_spec).  Uses the real YM2612 10-bit LOGSIN/EXP ROM tables,
// per-algorithm routing, 6-period feedback settle, per-step carrier clipping
// [-257, 256], and 9-bit DAC discontinuity (+4 / -3).

#include "akseq/config/fm_patch.h"

#include <array>
#include <atomic>
#include <cstdint>
#include <vector>

namespace akseq::codec::genesis {

struct CycleFitConfig {
  int algorithmMask = 0xFF;
  bool allowMul0 = true;
  bool fitFeedback = true;
  bool fitDetune = true;
  int screenPerAlgorithm = 600;
  int poolSize = 24;
  int ilsStarts = 48;
  int ilsSweeps = 2;
  int ilsTlStep = 4;
  int finalSweeps = 6;
  int points = 128;
  double harmonicWeight = 1.0;
  double waveformWeight = 0.55;
  double dbFloor = -55.0;
  double outOfBandFreeDb = -20.0;
  double outOfBandWeight = 0.50;
  double nullWeight = 0.35;
  double nullFloorDb = -60.0;
  std::uint32_t seed = 0x2612u;
};

struct CycleFitCandidate {
  std::uint8_t algorithm = 0;
  double loss = 1.0e9;
  double magnitudeDb = 100.0;
  double correlation = 0.0;
  double outOfBandDb = 0.0;
  config::FmPatch patch{};
  std::uint64_t evaluations = 0;
};

struct CycleFitResult {
  std::vector<CycleFitCandidate> perAlgorithm;  // sorted best (lowest loss) first
  std::uint64_t evaluations = 0;
};

// Score one steady-state patch against `targetCycle` using BPS_Engine's exact
// integer YM2612 renderer and log-dB spectral + OOB + null + correlation loss.
[[nodiscard]] CycleFitCandidate scoreCyclePatch(const std::vector<double>& targetCycle,
                                                const config::FmPatch& patch,
                                                const CycleFitConfig& config = {});

// Run the 4-stage single-cycle optimizer across every enabled algorithm.
// Returns the best steady-state candidate per algorithm sorted by lowest loss.
[[nodiscard]] CycleFitResult fitCycleToFm(const std::vector<double>& targetCycle,
                                          const CycleFitConfig& config,
                                          std::atomic<bool>* cancel = nullptr);

// Fit one fixed-algorithm morph keyframe anchored to `basePatch` (and gently
// regularized toward `prevTl` / `prevFeedback` so adjacent morph frames evolve
// smoothly without zipper jumps).
[[nodiscard]] config::FmMorphKeyframe fitMorphSlice(
    const std::vector<double>& targetCycle, const config::FmPatch& basePatch,
    const std::array<std::uint8_t, 4>& prevTl, const std::array<std::uint8_t, 4>& prevMul,
    std::uint8_t prevFeedback, bool allowMulChange, std::uint32_t offsetMs);

// Extract a noise-reduced single cycle of `cyclePoints` samples from `signal`
// starting at `startFrame`, folding multiple fundamental periods when available.
[[nodiscard]] std::vector<double> extractFoldedCycle(const std::vector<float>& signal,
                                                     std::size_t startFrame,
                                                     std::size_t maxFrames,
                                                     double periodSamples,
                                                     int cyclePoints = 64);

}  // namespace akseq::codec::genesis
