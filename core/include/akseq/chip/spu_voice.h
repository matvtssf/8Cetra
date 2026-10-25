// Akao Sequencer — PlayStation SPU voice and 24-voice mixer.
//
// A Voice is the whole per-voice pipeline in the hardware's order: fetch a 16-byte block from sound
// RAM, decode it with the previous two samples as filter history, read the current decoded sample
// through the 4-point Gaussian interpolator, multiply by the envelope, multiply by the per-voice
// left/right volume, and move the pitch counter. The Spu owns 24 voices, a main volume pair, and the
// mixdown.
//
// Order of operations (established — it is what makes saturation behaviour testable):
//   1. level  = envelope level (0..7FFFh)
//   2. sample = gauss-interpolated decoded sample (or the chip's noise generator, when NON is set)
//   3. voice  = applyVolume(sample, level)                  -> clamped to int16
//   4. left   = applyVolume(voice, voiceVolumeLeft)         -> clamped to int16
//   5. sum    = sum of left/right over the 24 voices        -> clamped to int16
//   6. out    = applyVolume(sum, mainVolume)                -> clamped to int16
// Steps 3, 4, 5 and 6 all clamp rather than wrap; a test asserts the extremes rather than trusting
// that reading. Sources: [S1] SPU Overview / Volume and ADSR Generator, and the mix structure of
// hardware-tested emulators (applicability note in docs: M6 needs no cross-emulator bit equality,
// only a defensible, documented model).
//
// applyVolume is the hardware's 15-bit volume multiply, written as (sample * volume) >> 15. Two
// things about it could NOT be established from a primary source and are therefore recorded as
// uncertainties rather than asserted as fact — see `toVolume15` in spu_voice.cpp:
//   * [S1] describes the fixed-volume field as "Voice volume/2", implying a range of -8000h..+7FFEh
//     for the field while showing 15 bits, which contradict each other.
//   * The interpretation used here (sign-extend the 15 bits, keep the full int16 magnitude in the
//     internal level) is the one hardware-tested emulators agree on, and it makes +3FFFh unity
//     gain, but it is *our* reading of a self-inconsistent source.
//
// HARDWARE FEATURES IMPLEMENTED HERE, AND WHERE THEY LIVE
//   * Gaussian interpolation — spu_gauss.h, consumed by Voice::interpolated().
//   * Noise (NON) — spu_noise.h. The generator is chip-wide (it is SPUCNT's noise clock, not a
//     per-voice one); a voice opts in with `noise`.
//   * Pitch modulation (PMON) — Pitch::modulatedStep() in spu_pitch.h; a voice opts in with
//     `pitchModulation` and is modulated by the voice below it.
//   * Output rate and oversampling — spu_rate.h / spu_decimate.h, driven by ChipState::outputRate
//     and ChipState::oversample.
//   * Volume sweep mode, and the SPU's FM mode, are still not implemented and are documented as
//     such where the registers are decoded.

#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <vector>

#include "akseq/chip/spu_adpcm.h"
#include "akseq/chip/spu_adsr.h"
#include "akseq/chip/spu_decimate.h"
#include "akseq/chip/spu_gauss.h"
#include "akseq/chip/spu_noise.h"
#include "akseq/chip/spu_pitch.h"
#include "akseq/chip/spu_rate.h"
#include "akseq/chip/spu_sinc.h"

namespace akseq::chip::spu {

// 48 voices since the PS2/SPU2 profile (plan 122 / docs/123): two cores of 24, addressed as one
// 0..47 index space (core = index / kVoicesPerCore). A PS1 session keys only 0..23; voices 24..47
// stay `on == false` and contribute exactly zero, so PS1 output is unchanged.
inline constexpr std::size_t kVoicesPerCore = 24;
inline constexpr std::size_t kVoiceCount = 2 * kVoicesPerCore;
// 2 MB fits the SPU2 profile's sample RAM (the oracle provider uses the same constant); a PS1
// session's budget is still the driver's 512 KiB (config::DriverBudget::aramBytes), which sits
// inside this vector exactly as before.
inline constexpr std::size_t kRamBytes = 2u * 1024u * 1024u;

// HOW A VOICE RECONSTRUCTS ITS SIGNAL BETWEEN DECODED SAMPLES.
//
// `Hardware` is the SPU's own 4-point Gaussian (spu_gauss.h): bit-faithful, and the reason a high
// note has the gritty edge the original games have. It is the default, so every existing render and
// test is unchanged.
//
// `Sinc` is the reconstruction filter of spu_sinc.h: a 48-tap Blackman-windowed sinc, about 70 dB
// down in its stopband. It needs the samples BEFORE and AFTER the current position, which the voice
// keeps by holding the previous block's tail and decoding the next block one step ahead; a voice in
// this mode therefore costs one extra block decode per block. Requested by RenderQuality::High.
enum class Interpolation { Hardware = 0, Sinc = 1 };

// SPU RAM is not on the CPU bus; a caller loads sample data through this interface. The default
// implementation is a plain vector, which keeps every test fixture-free and deterministic.
struct Ram {
  std::vector<std::uint8_t> bytes = std::vector<std::uint8_t>(kRamBytes, 0);

  [[nodiscard]] std::size_t size() const noexcept { return bytes.size(); }
  void fill0(std::uint8_t value = 0) noexcept { std::fill(bytes.begin(), bytes.end(), value); }

  void writeBlock(std::uint32_t blockIndex, const std::uint8_t* data, std::size_t count) noexcept;
  // Write one complete 16-byte ADPCM block at `blockIndex` (16-byte units from the start of RAM).
  void writeFileBlock(std::uint32_t blockIndex, const std::uint8_t* sixteenBytes) noexcept {
    writeBlock(blockIndex, sixteenBytes, kBlockBytes);
  }
  [[nodiscard]] std::uint8_t read(std::uint32_t address) const noexcept;
};

// A 16-bit volume value as the mixer uses it: -8000h..+7FFFh, phase-inverted when negative.
[[nodiscard]] std::int32_t applyVolume(std::int32_t sample, std::int32_t volume) noexcept;
// Loudest sample the SPU can hold, used by tests and by callers that want a full-scale voice.
inline constexpr std::int32_t kMaxSample = 0x7FFF;

// Per-voice volume register (1F801C00h/1F801C02h). M6 implements fixed mode only; a sweep-mode
// register keeps its *initial* level and is otherwise treated as fixed, which is a documented
// simplification rather than an invented behaviour: sweep is a second envelope and is out of scope.
struct VoiceVolume {
  std::int32_t level = 0;  // -0x8000..+0x7FFF

  [[nodiscard]] static VoiceVolume fromRegister(std::uint16_t word) noexcept;
};

struct Voice {
  // --- configuration (mirrors the eight per-voice registers) ---
  std::uint16_t pitch = kPitchUnity;         // 1F801C04h
  // THE PHYSICAL STEP CEILING FOR THIS VOICE, in the same units as `pitch` (0x1000 = one source sample per
  // output sample). The chip clamps EVERY step - the raw pitch and a pitch-modulated pitch alike - to it
  // before the counter advances. Default 0x4000 is the PSX SPU's own limit (four source samples per output
  // sample), which keeps the PSX path byte-identical.
  //
  // A session rendered with the S-DSP pitch policy (PitchRange::WrapSnes) sets it per voice at note-on from the articulation's stored sample
  // rate: 0x4000 * storedRateHz / outputRate (see chip::spu::snesStepLimit in spu_pitch.h for the
  // derivation - Mesen's Step4 decodes one four-sample BRR group per 32 kHz DSP sample, so the ceiling is
  // four 32 kHz source samples per DSP sample, which is a per-SAMPLE property and therefore a per-VOICE
  // cap, not a per-note one). It survives every pitch the software LFO writes.
  //
  // WHY IT IS NOT IN THE PM LAW. The S-DSP PM formula is homogeneous in the pitch register and must be fed
  // the unclamped pitch; the ceiling is applied to its RESULT, exactly as the hardware's group-decode
  // cadence caps the advance after Step3c has added the modulation.
  std::uint16_t stepLimit = kPitchMax;
  std::uint16_t startBlock = 0;              // 1F801C06h, in 16-byte blocks
  EnvelopeRegister adsrRegister{};           // 1F801C08h/0Ah
  VoiceVolume volumeLeft{};
  VoiceVolume volumeRight{};
  // NON, 1F801D94h/96h: replace this voice's waveform with the chip's noise generator.
  bool noise = false;
  // PMON, 1F801D90h/92h: modulate this voice's step by the voice below it. Bit 0 is unused on
  // hardware (voice 0 has no predecessor) and is ignored by ChipState::setPitchModulationMask.
  bool pitchModulation = false;
  // EON, 1F801D98h/9Ah: does THIS voice's output feed the reverb input? One bit per voice, like NON
  // and PMON - the PSX's reverb is a global network but the SEND is per voice, which is the register
  // the FF7 driver's per-track `0xC2`/`0xC3` set. Defaults to false, matching a cleared EON at reset;
  // `keyOn` deliberately keeps it, because the register is a register and not note state. The Player
  // sets it from each track's `0xC2`/`0xC3` cues (a track = a voice in this model).
  bool reverbSend = false;

  // --- running state ---
  Envelope envelope{};
  Pitch pitchCounter{};
  History history{};
  LoopState loop{};
  Block block{};
  std::uint32_t currentBlock = 0;  // in 16-byte blocks
  std::size_t sampleIndex = 0;     // 0..27 within `block`
  bool hasSamples = false;         // `block` holds decoded data for currentBlock
  bool on = false;                 // keyed on and not yet off

  // The three decoded samples that PRECEDE `block`, for the interpolation's leading taps. The
  // hardware keeps a 31-sample window (3 history + 28 block) and the interpolator reads four
  // consecutive entries of it; without these three the first three samples of every block would
  // interpolate against a hard zero and click at every block boundary — 1563 times a second.
  std::array<std::int16_t, 3> preHistory{};
  std::array<std::int16_t, 3> blockTail{};  // last 3 decoded samples, becomes preHistory next block
  bool hasBlockTail = false;

  // --- WIDE RECONSTRUCTION WINDOW, for Interpolation::Sinc only -------------------------------
  //
  // The 48-tap sinc reads 24 samples before and 23 after the position. Three samples of history
  // (the Gaussian's window) are nowhere near enough, so a Sinc voice keeps more:
  //
  //   prior24_  the previous block's last 24 decoded samples (zeros before the first block, which
  //             is what the interpolation window should say at a note's start — the same rule that
  //             makes preHistory start at zero rather than at a stale note's tail)
  //   ahead24_  the FIRST 24 samples of the NEXT block, decoded one step early so the kernel has
  //             samples on the future side without delaying the voice
  //
  // The lookahead is the only extra cost, and only for a voice in this mode: one block decode per
  // 28 output samples. It changes no state of the voice itself — the decode uses a COPY of the
  // filter history and the repeat address is read, never advanced.
  std::array<std::int16_t, kSincHalfTaps> prior24_{};
  std::array<std::int16_t, kSincHalfTaps> ahead24_{};
  bool hasAhead = false;
  // THE STEP THAT MOVED THIS VOICE HERE, kept for the sinc bank's band choice: the kernel depends on
  // how fast the source is being read, not on where the read position happens to be. Set by
  // advanceTick (the register, or the register after pitch modulation).
  std::uint16_t lastStep_ = kPitchUnity;

  // The voice's post-envelope value at the most recent rendered tick. This is what PMON feeds to the
  // voice above: the hardware's VxOUTX, amplitude rather than a filtered sample. render() maintains
  // it; mixFrame() is a const snapshot and deliberately leaves it alone.
  std::int32_t lastVolume = 0;
  // Peak output audio amplitude across the most recent render chunk, 0..32767.
  std::int16_t peakLevel = 0;

  void configure(const EnvelopeRegister& reg_) noexcept { adsrRegister = reg_; envelope.configure(reg_); }
  void setVolume(std::uint16_t left, std::uint16_t right) noexcept {
    volumeLeft = VoiceVolume::fromRegister(left);
    volumeRight = VoiceVolume::fromRegister(right);
  }

  // Key on: reset decode state, restart the envelope at level 0, seek to the start address.
  void keyOn(const Ram& ram) noexcept;
  // Key off: begin release. The voice keeps decoding until the envelope reaches zero.
  void keyOff() noexcept { envelope.keyOff(); }

  // Advance to the next block, honouring the loop flags of the block that just finished.
  void nextBlock() noexcept;

  // Decode the block at currentBlock into `block`, advancing the filter history. `withLookahead`
  // also decodes the NEXT block into `ahead24_` (see the wide window above); only the Sinc mode asks
  // for that, because it is the only consumer of the future side of the kernel.
  void decodeCurrentBlock(const Ram& ram, bool withLookahead = false) noexcept;

  // The decoded sample at the current position, int16, with NO interpolation — what M6 played. Kept
  // because tests and diagnostics want the raw decoded stream; the audio path uses interpolated().
  [[nodiscard]] std::int32_t rawSample() const noexcept {
    return static_cast<std::int32_t>(block.samples[sampleIndex]);
  }

  // The hardware's 4-point Gaussian interpolation of the four most recent decoded samples. This is
  // what makes a note that is not at an integer pitch ratio sound like hardware instead of like a
  // stream of hard steps.
  [[nodiscard]] std::int32_t interpolated() const noexcept {
    const std::size_t k = sampleIndex;
    const std::int32_t a = k >= 3 ? static_cast<std::int32_t>(block.samples[k - 3])
                                 : static_cast<std::int32_t>(preHistory[k]);
    const std::int32_t b = k >= 2 ? static_cast<std::int32_t>(block.samples[k - 2])
                                 : static_cast<std::int32_t>(preHistory[k + 1]);
    const std::int32_t c = k >= 1 ? static_cast<std::int32_t>(block.samples[k - 1])
                                 : static_cast<std::int32_t>(preHistory[2]);
    const std::int32_t d = static_cast<std::int32_t>(block.samples[k]);
    return gaussInterpolate(a, b, c, d, pitchCounter.interpolationIndex());
  }

  // THE DECODED SAMPLE AT A SIGNED OFFSET from the current position, for the wide reconstruction
  // window. Offsets run from -24 (the previous block's tail) to +51 (23 samples into the next
  // block); beyond that the window is clamped, so a voice that has not decoded a neighbour yet
  // reconstructs against its own edge rather than against uninitialised memory.
  [[nodiscard]] std::int16_t sampleForOffset(int offset) const noexcept {
    if (offset < 0) {
      const int index = static_cast<int>(kSincHalfTaps) + offset;
      if (index < 0) return prior24_.empty() ? 0 : prior24_[0];
      return prior24_[static_cast<std::size_t>(index)];
    }
    if (offset < static_cast<int>(kSamplesPerBlock)) {
      return block.samples[static_cast<std::size_t>(offset)];
    }
    const int ahead = offset - static_cast<int>(kSamplesPerBlock);
    if (hasAhead && ahead < static_cast<int>(kSincHalfTaps)) {
      return ahead24_[static_cast<std::size_t>(ahead)];
    }
    // No lookahead (the last block of a one-shot, or a voice whose next block would end it): the
    // last decoded sample is the best statement of the future the voice has.
    return block.samples[kSamplesPerBlock - 1];
  }

  // THE HIGH-QUALITY RECONSTRUCTION (spu_sinc.h): a 49-tap windowed sinc over the wide window.
  //
  // The fractional position comes from the pitch counter's 12-bit fraction, quantised to the table's
  // 256 phases (one 1/256-sample step, which at 20 kHz is under a degree of phase error). The window
  // array is half-before/half-after the current sample, matching the kernel's tap order, and the
  // BAND is chosen from the step in force: at 2x and above, the kernel is stretched so the source is
  // low-passed at Nyquist/ratio before it is read faster. That stretch is what prevents the fold the
  // hardware leaves on a high note (see spu_sinc.h).
  [[nodiscard]] std::int32_t interpolatedSinc() const noexcept {
    std::array<std::int16_t, kSincTaps> window{};
    const int base = static_cast<int>(sampleIndex) - static_cast<int>(kSincHalfTaps);
    for (unsigned tap = 0; tap < kSincTaps; ++tap) {
      window[tap] = sampleForOffset(base + static_cast<int>(tap));
    }
    const unsigned phase = (pitchCounter.fraction12() * kSincPhases) >> 12;
    return sincBank().apply(SincBank::bandForStep(lastStep_), phase, window.data());
  }

  // Advance the pitch counter by one output sample, decoding further blocks as it crosses them.
  // Leaves the voice positioned on the sample that the *next* output sample will read.
  void advancePitch(const Ram& ram) noexcept { advanceTick(ram, pitch, 1, Interpolation::Hardware); }

  // One tick of an internal clock `oversample` times faster than the output clock, stepping by
  // `step` (the register, or the register after pitch modulation). The interpolation mode decides
  // whether the next block is decoded early (Sinc needs the future side of its kernel) and whether
  // the previous block's tail is retained at full width. `stepCeiling` is the voice's physical ceiling in
  // the same units - 0x4000 for the PSX law, `Voice::stepLimit` (0x4000 * storedRateHz / outputRate) for
  // an S-DSP target - and is applied AFTER the PM law has produced its unclamped result.
  void advanceTick(const Ram& ram, std::uint16_t step, unsigned oversample,
                   Interpolation interpolation, std::uint16_t stepCeiling = spu::kPitchMax) noexcept;

  // Envelope * source sample, clamped to int16. Returns 0 when the voice is off or the envelope
  // level is 0, matching the hardware's "no contribution" case exactly. `noiseSample` is the chip's
  // noise generator output (spu_noise.h), used instead of the ADPCM sample when `noise` is set.
  [[nodiscard]] std::int32_t rendered(std::int32_t noiseSample) const noexcept {
    return rendered(noiseSample, Interpolation::Hardware);
  }
  [[nodiscard]] std::int32_t rendered(std::int32_t noiseSample, Interpolation interpolation) const noexcept {
    if (!on || envelope.level == 0) return 0;
    if (noise) return applyVolume(noiseSample, envelope.level);
    return applyVolume(interpolation == Interpolation::Sinc ? interpolatedSinc() : interpolated(),
                       envelope.level);
  }

  // A voice contributes nothing unless it is on and its envelope is non-zero — the mixer's silent
  // case, spelled out so a test can assert it and the mixer can short-circuit it.
  [[nodiscard]] bool audible() const noexcept { return on && envelope.level != 0; }
};

// Stereo output frame for the whole chip.
struct Frame {
  std::int16_t left = 0;
  std::int16_t right = 0;
};

struct ChipState {
  std::array<Voice, kVoiceCount> voices{};
  Ram ram{};
  std::int32_t mainVolumeLeft = 0;
  std::int32_t mainVolumeRight = 0;

  // --- output configuration (spu_rate.h explains why the chip has a clock of its own) ---
  unsigned outputRate = kDefaultOutputRate;
  unsigned oversample = kDefaultOversample;
  // HOW EVERY VOICE RECONSTRUCTS BETWEEN DECODED SAMPLES. Hardware by default, so every existing
  // render is bit-identical; the Player sets Sinc when the user asks for High render quality.
  Interpolation interpolation = Interpolation::Hardware;
  // WHICH CHIP'S PITCH-MODULATION LAW THE PMON BITS USE. False = the PSX SPU's (`modulatedStep`, clipped
  // at 0x4000), the only law this chip had before SNES sources were played through it. True = the S-DSP's
  // own (`snesModulatedStep`, Mesen's formula, unclamped up to the interpolation position's 0x7FFF
  // saturation). The Player turns it on for every S-DSP-family SOURCE (FF4/FF5/FF6/CT), which is the one
  // "pitch modulation tuning" the user asked be shared by all SNES drivers; a non-SNES source keeps the
  // PSX law byte-identically. `snesPitchModulationScalePercent` is the shared depth trim for that law.
  //
  // THE PHYSICAL CEILING IS NOT THIS FLAG. Every voice carries `Voice::stepLimit`; the Player, for a session with the S-DSP pitch policy,
  // is the S-DSP sets it to 0x4000*storedRateHz/outputRate at note-on (see snesStepLimit in spu_pitch.h).
  bool snesPitchModulation = false;
  int snesPitchModulationScalePercent = 100;

  // --- chip-wide units the voices share ---
  NoiseGenerator noise{};
  std::uint64_t noiseMask = 0;      // NON: one bit per voice (low 48 used), 1F801D94h/96h per core
  std::uint64_t pitchModMask = 0;   // PMON: one bit per voice, 1F801D90h/92h per core
  std::uint64_t reverbSendMask = 0; // EON: one bit per voice, 1F801D98h/9Ah per core
  NativeClock nativeClock{};
  Decimator decimator{};
  // THE WET SEND BUS HAS ITS OWN DECIMATOR, for the same reason the dry path has one: the send is
  // accumulated at the internal (oversampled) rate and must come out at the output rate. It is pushed
  // in lockstep with `decimator`, so when every voice sends (EON = all) the send bus is sample-for-
  // sample the dry mix and the reverb input is exactly what it was before EON was modelled.
  Decimator reverbSendDecimator;
  // AND ON THE TWO-CORE PROFILE A SECOND, SEPARATE WET SEND BUS FOR CORE 1. The SPU2 has two
  // independent reverb units with independent wet inputs (the driver writes a wet mix mask per
  // core: VMIXEL/VMIXER, measured per-voice in scratch/ps2/reverb_cores.py), so voices 24..47
  // must sum into their own bus and voices 0..23 into `reverbSendDecimator`'s. The P3 follow-up
  // defect this fixes was a single global send bus: core-1 voices fed core 0's room.
  //
  // IT COSTS NOTHING WHEN UNUSED: render() only configures/pushes this decimator when its
  // `reverbSendCore1` out-parameter is non-null. A PS1 session (and every existing call site that
  // passes four arguments) never touches it, so its output is bit-identical to before.
  Decimator reverbSendCore1Decimator;

  void setMainVolume(std::uint16_t left, std::uint16_t right) noexcept {
    mainVolumeLeft = VoiceVolume::fromRegister(left).level;
    mainVolumeRight = VoiceVolume::fromRegister(right).level;
  }

  // NON: which voices take the noise generator instead of their sample. Bit 0 exists on hardware.
  // 64 bits since the 48-voice profile (only the low 48 matter).
  void setNoiseMask(std::uint64_t mask) noexcept {
    noiseMask = mask;
    for (std::size_t i = 0; i < voices.size(); ++i) voices[i].noise = ((mask >> i) & 1u) != 0;
  }
  // PMON: which voices are modulated by the one below. The first voice of EACH CORE has no
  // predecessor (voice 0 on PS1; voices 0 and 24 on the two-core profile), which the hardware
  // expresses by masking those bits off the register.
  void setPitchModulationMask(std::uint64_t mask) noexcept {
    const std::uint64_t effective = mask & ~((std::uint64_t{1} << 0) |
                                             (std::uint64_t{1} << kVoicesPerCore));
    pitchModMask = effective;
    for (std::size_t i = 0; i < voices.size(); ++i)
      voices[i].pitchModulation = ((effective >> i) & 1u) != 0;
  }
  // EON: which voices feed the reverb input. This is the per-voice reverb SEND, the register the FF7
  // driver's per-track `0xC2`/`0xC3` set; it is not the reverb's global enable.
  void setReverbSendMask(std::uint64_t mask) noexcept {
    reverbSendMask = mask;
    for (std::size_t i = 0; i < voices.size(); ++i) voices[i].reverbSend = ((mask >> i) & 1u) != 0;
  }
  // SPUCNT bits 8..13 (1F801DAAh). Chip-wide, and shared by every noise voice.
  void setNoiseClock(std::uint32_t value) noexcept { noise.setClock(value); }
  // THE S-DSP NOISE RATE, EXACT (see `snes_noise.h`): a converted SNES model carries the APU's own NCK, so
  // the Player can ask for the generator's real rate instead of the nearest PSX clock.
  void setSnesNoiseRate(double hz) noexcept { noise.setExactRate(hz); }
  [[nodiscard]] std::uint64_t noiseSteps() const noexcept { return noise.steps; }
  // One step of the noise generator, exposed for callers that drive the chip a frame at a time.
  void tickNoise() noexcept { noise.tick(); }

  // Reset the OUTPUT STAGE: the decimation filter's delay line, the chip clock's carried remainder,
  // and the noise generator's shift register. Nothing else — see below.
  //
  // WHY THIS HAS TO EXIST. Before oversampling, the only cross-frame state in the chip was the voices,
  // so a caller could rewind by resetting the 24 voices and nothing else — and Player::resetToFrame
  // does exactly that. The decimation filter broke that: it holds tapCount internal samples, so a
  // rewind that does not come through here replays the previous pass's last 0.33 ms on top of the new
  // one. Measured: 58 output samples of the first pass survive into a replay in
  // tests/playback_window.cpp ("rewinding restores the modulation, so a replay is identical"), and
  // test_spu_rate reproduces the same 58 without needing the player at all.
  //
  // WHY THE VOICES ARE NOT TOUCHED, which is not obvious and was learnt by measuring. An earlier
  // version cleared each voice's interpolation window (preHistory/blockTail/hasBlockTail) and its
  // pitch-modulation cache here, on the theory that they were "render state" too. That made a replay
  // WORSE, not better: 232 samples differed instead of 58. Those three fields are derived from the
  // voice's own decode position, so a caller that restores its voices has them consistent already, and
  // `Voice::keyOn` clears them for a voice that is re-keyed. Clearing them behind the caller's back
  // throws away the three samples in front of a block that is already decoded.
  //
  // The caller is still responsible for the voices' own state (on, envelope, pitchCounter, history,
  // loop, hasSamples). Nothing here touches a register: the noise clock, the NON/PMON/EON masks and the
  // output configuration all persist.
  void resetRenderState() noexcept {
    nativeClock.reset();
    decimator.configure(oversample);
    reverbSendDecimator.configure(oversample);
    reverbSendCore1Decimator.configure(oversample);
    noise.resetState();
  }
};

// The hardware-clamped chain described at the top of this file.
[[nodiscard]] std::int32_t mixVoiceLeft(const Voice& voice, std::int32_t noiseSample = 0) noexcept;
[[nodiscard]] std::int32_t mixVoiceRight(const Voice& voice, std::int32_t noiseSample = 0) noexcept;
// The same two, with the reconstruction mode spelled out: a High-quality render mixes the sinc
// signal the voices actually produced, while the two-argument forms above keep meaning "hardware".
[[nodiscard]] std::int32_t mixVoiceLeft(const Voice& voice, std::int32_t noiseSample,
                                        Interpolation interpolation) noexcept;
[[nodiscard]] std::int32_t mixVoiceRight(const Voice& voice, std::int32_t noiseSample,
                                         Interpolation interpolation) noexcept;

// Mix all voices (kVoiceCount: 24 on PS1's half, 48 on the two-core profile) into one stereo frame
// with the documented saturating chain. A snapshot: it reads
// where the voices are and does not move them, so it does not update `lastVolume` and therefore does
// not advance pitch modulation. render() does.
[[nodiscard]] Frame mixFrame(const ChipState& state) noexcept;

// Render `frames` output frames at `state.outputRate`, oversampled by `state.oversample` and
// decimated with the filter in spu_decimate.h.
//
// Each output frame is `oversample` internal ticks. On every internal tick the voices are sampled
// and mixed, then each voice steps its pitch counter by step/oversample (exactly, with a carried
// remainder), then the envelope is ticked on the chip's own 44100 Hz clock. The final internal tick
// of the frame completes one decimated output sample.
//
// `out` holds `frames` interleaved L/R int16 pairs.
//
// `reverbSend`, when non-null, receives the WET SEND BUS at the same output rate: the same mix, but
// summed only over the voices whose EON bit is set (`Voice::reverbSend`), with the main volume applied
// so that an all-voices-send bus is sample-for-sample the dry output. That equality is what keeps the
// reverb's input exactly what it was before the send became per-voice. Pass nullptr to skip the work.
//
// `reverbSendCore1`, when non-null, receives the SECOND CORE's wet send bus: the same sum over voices
// 24..47 only (`kVoicesPerCore`..`kVoiceCount`), decimated by its own filter. The PS2's two cores have
// independent reverb units, so a caller running the two-core profile passes both pointers; a caller
// that leaves this null (every PS1 session, every existing test) gets output and a first send bus
// bit-identical to before this parameter existed.
//
// The reconstruction mode is `state.interpolation`: Hardware reproduces the chip, Sinc is the High
// render quality (spu_sinc.h) and makes each voice decode one block ahead so its kernel has samples
// on both sides of the read position.
void render(ChipState& state, std::int16_t* out, std::size_t frames,
            std::int16_t* reverbSend = nullptr,
            std::int16_t* reverbSendCore1 = nullptr) noexcept;

// Pure-DSP channel mixer: sum already-rendered voice samples with per-voice and main volume, with
// saturation. Kept separate from Voice so the mixing rules are testable without any decoding.
struct ChannelMixer {
  struct Input {
    std::int32_t left = 0;
    std::int32_t right = 0;
    std::int32_t volumeLeft = 0;
    std::int32_t volumeRight = 0;
  };

  std::vector<Input> inputs;
  std::int32_t mainVolumeLeft = 0;
  std::int32_t mainVolumeRight = 0;

  [[nodiscard]] Frame mix() const noexcept;
};

// Saturating conversion helpers — the whole point of the mixing tests. These clamp; they never
// wrap, and a test asserts exactly that at both extremes.
[[nodiscard]] inline std::int16_t saturate16(std::int32_t value) noexcept {
  if (value > 0x7FFF) return 0x7FFF;
  if (value < -0x8000) return static_cast<std::int16_t>(-0x8000);
  return static_cast<std::int16_t>(value);
}

}  // namespace akseq::chip::spu

