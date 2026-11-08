// Akao Sequencer — the SPU's reverb registers, as the FF7 driver ships them.
//
// The SPU's reverb is public hardware: an FIR/comb/all-pass network over a delayed copy of the main
// mix, controlled by 32 registers. What a game has to supply is the VALUES, and AKAO has no opcode
// that supplies them — `0xC2`/`0xC3` only turn reverb on and off and `0xEA` sets its depth. That is
// why this was recorded as blocked for several rounds.
//
// The conclusion was wrong, not the reasoning. The values are in two places, both readable:
//
//   * the PRESET NAME is in the sequence header. `Sequence::reverbType` is already parsed, and across
//     the 90 FF7 songs it is 1 (45 songs), 2 (3), 3 (33) and 4 (9).
//   * the REGISTER VALUES are in the driver image, in a table of seven standard PSX presets at
//     0x3B3F4..0x3B614 in the flattened Final Fantasy 7.psflib, each entry 0x44 bytes. The order is
//     the standard one, so `reverbType` indexes it directly.
//
// So type 1 is Studio Small, 2 is Studio Medium, 3 is Studio Large and 4 is Hall. Nothing here is
// inferred: docs/08 8.12 records how the table was located and quotes the algorithm.
//
// UNITS. The reference implementation (lv2-psx-reverb, Michael Panzlaff, ISC) converts a delay field
// to its buffer index with `value << 2` against a 4-byte buffer element, i.e. 8 bytes per unit — and
// that checks out against the preset table's own memory figures: Studio Large's largest offset is
// 0x0B59, and 0x0B59 * 8 = 0x5AC8, against the 0x6FE0 that entry declares.
//
// The hardware runs the reverb at 22050 Hz — one 44100 cycle on the left, the next on the right — so
// an implementation at 44100 processes ONE reverb step per stereo frame and needs no rate correction.

#ifndef AKSEQ_CHIP_SPU_REVERB_H
#define AKSEQ_CHIP_SPU_REVERB_H

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <utility>
#include <vector>

#include "akseq/chip/spu_sinc.h"

namespace akseq::chip::spu {

// One entry of the driver's table, field for field in the SPU's own register order, and EVERY field is
// a raw 16-bit register value held unsigned.
//
// Held unsigned deliberately. The `v` fields are signed 15-bit coefficients, and some of them - `0x9C00`
// in Studio Small, for instance - read as large positives that the signed interpretation is supposed to
// see as negatives. Declaring the fields int16_t therefore means the initialiser TRUNCATES, which the
// compiler warns about and which is a truncation rather than a value. Keeping every field as the
// register's own halfword makes this table a faithful copy of the driver's bytes, and puts the reading
// of the signs where it belongs: in the DSP that consumes them.
//
// `m` fields are buffer addresses in 8-byte units. `d` fields are the all-pass delays, same unit.
struct ReverbPreset {
  const char* name;
  std::uint16_t dAPF1;
  std::uint16_t dAPF2;
  std::uint16_t vIIR;
  std::uint16_t vCOMB1;
  std::uint16_t vCOMB2;
  std::uint16_t vCOMB3;
  std::uint16_t vCOMB4;
  std::uint16_t vWALL;
  std::uint16_t vAPF1;
  std::uint16_t vAPF2;
  std::uint16_t mLSAME;
  std::uint16_t mRSAME;
  std::uint16_t mLCOMB1;
  std::uint16_t mRCOMB1;
  std::uint16_t mLCOMB2;
  std::uint16_t mRCOMB2;
  std::uint16_t dLSAME;
  std::uint16_t dRSAME;
  std::uint16_t mLDIFF;
  std::uint16_t mRDIFF;
  std::uint16_t mLCOMB3;
  std::uint16_t mRCOMB3;
  std::uint16_t mLCOMB4;
  std::uint16_t mRCOMB4;
  std::uint16_t dLDIFF;
  std::uint16_t dRDIFF;
  std::uint16_t mLAPF1;
  std::uint16_t mRAPF1;
  std::uint16_t mLAPF2;
  std::uint16_t mRAPF2;
  // The last two are the reverb INPUT VOLUMES, and the standard table gives them as 0x8000. Held
  // unsigned because that value does not fit int16_t: the reference declares these two signed and its
  // initialiser therefore truncates to -32768, which is a truncation rather than a value. Keeping the
  // raw register halfword keeps this table a faithful copy of the driver's bytes, and the reading of
  // it belongs to the DSP that consumes it.
  std::uint16_t vLIN;
  std::uint16_t vRIN;
};

// The seven presets the driver carries, in the order it stores them. Index 0 is Room, which no FF7
// song uses; the four that appear are at indices 1..4.
//
// These are byte-for-byte the table found at 0x3B3F4 in the flattened library, which is itself the
// standard PSX set — the same values appear in the reference implementation above. Verified by
// searching the image for each entry's first four halfwords.
inline constexpr ReverbPreset kReverbPresets[] = {
    {"Room", 0x007D, 0x005B, 0x6D80, 0x54B8, 0xBED0, 0x0000, 0x0000, 0xBA80,
     0x5800, 0x5300, 0x04D6, 0x0333, 0x03F0, 0x0227, 0x0374, 0x01EF,
     0x0334, 0x01B5, 0x0000, 0x0000, 0x0000, 0x0000, 0x0000, 0x0000,
     0x0000, 0x0000, 0x01B4, 0x0136, 0x00B8, 0x005C, 0x8000, 0x8000},
    {"Studio Small", 0x0033, 0x0025, 0x70F0, 0x4FA8, 0xBCE0, 0x4410, 0xC0F0, 0x9C00,
     0x5280, 0x4EC0, 0x03E4, 0x031B, 0x03A4, 0x02AF, 0x0372, 0x0266,
     0x031C, 0x025D, 0x025C, 0x018E, 0x022F, 0x0135, 0x01D2, 0x00B7,
     0x018F, 0x00B5, 0x00B4, 0x0080, 0x004C, 0x0026, 0x8000, 0x8000},
    {"Studio Medium", 0x00B1, 0x007F, 0x70F0, 0x4FA8, 0xBCE0, 0x4510, 0xBEF0, 0xB4C0,
     0x5280, 0x4EC0, 0x0904, 0x076B, 0x0824, 0x065F, 0x07A2, 0x0616,
     0x076C, 0x05ED, 0x05EC, 0x042E, 0x050F, 0x0305, 0x0462, 0x02B7,
     0x042F, 0x0265, 0x0264, 0x01B2, 0x0100, 0x0080, 0x8000, 0x8000},
    {"Studio Large", 0x00E3, 0x00A9, 0x6F60, 0x4FA8, 0xBCE0, 0x4510, 0xBEF0, 0xA680,
     0x5680, 0x52C0, 0x0DFB, 0x0B58, 0x0D09, 0x0A3C, 0x0BD9, 0x0973,
     0x0B59, 0x08DA, 0x08D9, 0x05E9, 0x07EC, 0x04B0, 0x06EF, 0x03D2,
     0x05EA, 0x031D, 0x031C, 0x0238, 0x0154, 0x00AA, 0x8000, 0x8000},
    {"Hall", 0x01A5, 0x0139, 0x6000, 0x5000, 0x4C00, 0xB800, 0xBC00, 0xC000,
     0x6000, 0x5C00, 0x15BA, 0x11BB, 0x14C2, 0x10BD, 0x11BC, 0x0DC1,
     0x11C0, 0x0DC3, 0x0DC0, 0x09C1, 0x0BC4, 0x07C1, 0x0A00, 0x06CD,
     0x09C2, 0x05C1, 0x05C0, 0x041A, 0x0274, 0x013A, 0x8000, 0x8000},
    {"Space Echo", 0x033D, 0x0231, 0x7E00, 0x5000, 0xB400, 0xB000, 0x4C00, 0xB000,
     0x6000, 0x5400, 0x1ED6, 0x1A31, 0x1D14, 0x183B, 0x1BC2, 0x16B2,
     0x1A32, 0x15EF, 0x15EE, 0x1055, 0x1334, 0x0F2D, 0x11F6, 0x0C5D,
     0x1056, 0x0AE1, 0x0AE0, 0x07A2, 0x0464, 0x0232, 0x8000, 0x8000},
    {"Half Echo", 0x0017, 0x0013, 0x70F0, 0x4FA8, 0xBCE0, 0x4510, 0xBEF0, 0x8500,
     0x5F80, 0x54C0, 0x0371, 0x02AF, 0x02E5, 0x01DF, 0x02B0, 0x01D7,
     0x0358, 0x026A, 0x01D6, 0x011E, 0x012D, 0x00B1, 0x011F, 0x0059,
     0x01A0, 0x00E3, 0x0058, 0x0040, 0x0028, 0x0014, 0x8000, 0x8000},
};

inline constexpr std::size_t kReverbPresetCount = sizeof(kReverbPresets) / sizeof(kReverbPresets[0]);

// The preset a sequence's `reverbType` names, or nullptr when it names none this build carries.
//
// The driver stores its table in the standard order and the sequence header indexes it directly, so
// this is a lookup rather than a mapping. A type outside the table is reported as absent rather than
// clamped: playing the wrong reverb is worse than playing none, and silently substituting one hides
// that the song asked for something else.
[[nodiscard]] inline const ReverbPreset* reverbPresetForType(unsigned type) noexcept {
  if (type == 0 || type >= kReverbPresetCount) return nullptr;
  return &kReverbPresets[type];
}

// How many samples of SPU RAM a preset needs, in bytes. The `m` fields are 8-byte units and the
// largest one bounds the buffer. Used to size the delay line and to check a preset is self-consistent.
[[nodiscard]] inline std::size_t reverbBufferBytes(const ReverbPreset& p) noexcept {
  const std::uint16_t largest =
      std::max({p.mLSAME, p.mRSAME, p.mLCOMB1, p.mRCOMB1, p.mLCOMB2, p.mRCOMB2, p.mLCOMB3,
                p.mRCOMB3, p.mLCOMB4, p.mRCOMB4, p.mLDIFF, p.mRDIFF, p.mLAPF1, p.mRAPF1, p.mLAPF2,
                p.mRAPF2});
  return static_cast<std::size_t>(largest) * 8u;
}

// THE DSP, PORTED FROM A KNOWN-WORKING IMPLEMENTATION RATHER THAN RECONSTRUCTED.
//
// An earlier attempt produced exact silence for every preset and was abandoned with a note saying the
// comb addresses were never written. **That diagnosis was wrong.** They ARE written, by the MIX_DEST
// accumulators, and read back as the buffer address advances - which is why the wrap model is what
// makes the network work at all. docs/08 8.12.1 has the full account of the correction.
//
// This port follows Neill Corlett's PeOPS reverb, which is known to work, using the register names from
// psx-spx. Both lists are in register order, so a ReverbPreset field maps to a register by POSITION:
//
//   dAPF1, dAPF2          -> FB_SRC_A, FB_SRC_B
//   vIIR                  -> IIR_ALPHA
//   vCOMB1..vCOMB4        -> ACC_COEF_A..D
//   vWALL, vAPF1, vAPF2   -> IIR_COEF, FB_ALPHA, FB_X
//   mLSAME, mRSAME        -> IIR_DEST_A0, IIR_DEST_A1
//   mLCOMB1, mRCOMB1      -> ACC_SRC_A0, ACC_SRC_A1     (and B0/B1, C0/C1, D0/D1 for the rest)
//   dLSAME, dRSAME        -> IIR_SRC_A0, IIR_SRC_A1
//   mLDIFF, mRDIFF        -> IIR_DEST_B0, IIR_DEST_B1
//   dLDIFF, dRDIFF        -> IIR_SRC_B1, IIR_SRC_B0     (B1 BEFORE B0 - not a typo in the hardware)
//   mLAPF1/2, mRAPF1/2    -> MIX_DEST_A0, A1, B0, B1    <- the ones that get WRITTEN
//   vLIN, vRIN            -> IN_COEF_L, IN_COEF_R
//
// THE BUFFER is halfwords wrapping over [base, 0x3FFFF] - psx-spx's "end address is fixed at 7FFFEh" in
// bytes. An address field is in 8-byte units, so a field is `value * 4` halfwords. Two things about it
// are easy to get wrong and both are load-bearing: the data is ONE mono delay line, not a stereo pair,
// and the work address advances by two halfwords per 22050 Hz step while the output runs at twice that.
//
// THE DOWNSAMPLE FILTER IS A GUESS and is marked as one in docs/08: Corlett's own eight coefficients,
// which he states are his approximation because he could not derive the SPU's bandlimiting. Everything
// downstream of it is his algorithm, which is why this is a port and not a reconstruction.
//
// THE WET OUTPUT IS A ZERO-ORDER HOLD BY DEFAULT, and that is both what the hardware does and the
// likely cause of the harshness a listener hears on the tail. The unit produces one stereo value per
// 22050 Hz step; the hardware emits each value for two 44100 Hz samples, which images the tail at
// 22050-f for every component f - a bright, metallic ring that is *not* part of the room, and at full
// wet it is mixed into every note. `setHighQuality(true)` (the High render quality) replaces the hold
// with the windowed-sinc reconstruction in spu_sinc.h, evaluated at the exact fractional step
// position; the hardware behaviour remains the default so faithful renders stay bit-identical.
class SpuReverb {
 public:
  // `sampleRate` is the host rate; the reverb itself always runs at 22050.
  bool configure(const ReverbPreset* preset, double sampleRate) noexcept {
    if (preset == nullptr) {
      enabled_ = false;
      preset_ = nullptr;
      return false;
    }
    preset_ = preset;
    if (buffer_.size() != kBufferHalfwords) buffer_.assign(kBufferHalfwords, 0);
    else std::fill(buffer_.begin(), buffer_.end(), 0);
    addr_ = 0;
    downPos_ = 0;
    std::fill(std::begin(downL_), std::end(downL_), 0.0f);
    std::fill(std::begin(downR_), std::end(downR_), 0.0f);
    stepAccumulator_ = 0.0;
    stepIncrement_ = 22050.0 / (sampleRate > 0.0 ? sampleRate : 44100.0);
    outLeft_ = 0.0f;
    outRight_ = 0.0f;
    // STARTS DISABLED. The songs turn it on with 0xC2, which is what the driver does, so configuring
    // the unit must not switch the effect on by itself. Setting enabled_ = true here made the reverb
    // always on, which showed up as a test where turning it on with 0xC2 changed nothing - because it
    // was already on in both renders.
    enabled_ = false;
    return true;
  }

  void setEnabled(bool on) noexcept { enabled_ = on; }
  [[nodiscard]] bool enabled() const noexcept { return enabled_ && preset_ != nullptr; }

  // Scale the wet output, as a percentage of whatever the driver's own depth asks for.
  //
  // The absolute level is an inference (docs/08 8.12): the FF7 driver configures the reverb when a
  // song starts and never inside the window the emulation can reach, so treating 0xEA's observed
  // 10240 as full wet is a guess. This exists so the guess can be corrected by ear rather than
  // defended. 0 silences the effect, which is also how a listener confirms what they are hearing
  // really is the reverb.
  void setWetPercent(int percent) noexcept {
    wetPercent_ = std::clamp(percent, 0, 400) / 100.0;
  }

  // The driver's 0xEA reverb depth, observed as 10240 in the FF7 set. Used as a wet scale; docs/08
  // 8.12.1 lists the mapping as an inference rather than a reading.
  void setDepth(std::uint16_t depth) noexcept {
    constexpr double kObservedFull = 10240.0;
    wet_ = std::clamp(static_cast<double>(depth) / kObservedFull, 0.0, 1.0);
  }

  // One stereo output sample. Writes the WET reverb to be ADDED to the dry signal.
  void process(float inLeft, float inRight, float* outLeft, float* outRight) noexcept {
    if (!enabled()) {
      *outLeft = 0.0f;
      *outRight = 0.0f;
      return;
    }
    downL_[downPos_] = inLeft * 32768.0f;
    downR_[downPos_] = inRight * 32768.0f;
    downPos_ = (downPos_ + 1) & 7;

    stepAccumulator_ += stepIncrement_;
    if (stepAccumulator_ >= 1.0) {
      stepAccumulator_ -= 1.0;
      step();
    }
    if (highQuality_) {
      interpolateWet(outLeft, outRight);
      return;
    }
    *outLeft = outLeft_ * static_cast<float>(wet_ * wetPercent_);
    *outRight = outRight_ * static_cast<float>(wet_ * wetPercent_);
  }

  // THE HIGH-QUALITY WET PATH: replace the zero-order hold with a windowed-sinc reconstruction.
  //
  // The step that produced `outLeft_`/`outRight_` happened at the START of this output sample, so the
  // current output time is `stepAccumulator_` of the way from the PREVIOUS step to this one. A
  // one-step delay is therefore unavoidable (the interpolation needs samples on both sides), and it
  // is 45 microseconds - far below any audible latency.
  //
  // The 16-tap kernel (kReverbSincTaps) is evaluated at the fractional step position, which removes
  // the images the hold leaves: at 22050 Hz a hold puts an image of every component f at 22050-f, i.e.
  // right across the audible band for a bright tail. The kernel is centred eight steps behind the
  // newest value, which is where the 0.36 ms of latency comes from.
  void setHighQuality(bool on) noexcept {
    highQuality_ = on;
    resetWetHistory();
  }
  [[nodiscard]] bool highQuality() const noexcept { return highQuality_; }

  void reset() noexcept {
    std::fill(buffer_.begin(), buffer_.end(), 0);
    std::fill(std::begin(downL_), std::end(downL_), 0.0f);
    std::fill(std::begin(downR_), std::end(downR_), 0.0f);
    addr_ = 0;
    downPos_ = 0;
    stepAccumulator_ = 0.0;
  }

  // TAKE OVER ANOTHER UNIT'S TAIL, KEEPING THIS ONE'S PRESET.
  //
  // A rebuilt Player's reverb starts with an empty delay line, so passing the dry signal across a reload still
  // cuts the wet tail — an audible step in the reverberant part of the mix even when the music itself continues.
  // This moves the delay line and the fractional state that belongs to it, while the preset, the enable flag, the
  // depth and the wet scale stay THIS unit's: the outgoing tail rings out through the incoming configuration, and
  // an edited reverb setting is heard immediately instead of waiting for a second reload.
  //
  // THE BUFFER IS SWAPPED, NOT COPIED. It is the whole SPU reverb region (256 Ki halfwords), and swapping a
  // vector is O(1) with no allocation — which is what makes this callable from the device thread, where the
  // Player hands one rebuilt instance's tail to its successor.
  void adoptTailFrom(SpuReverb& donor) noexcept {
    if (buffer_.size() != donor.buffer_.size()) return;
    std::swap(buffer_, donor.buffer_);
    addr_ = donor.addr_;
    for (std::size_t i = 0; i < 8; ++i) {
      downL_[i] = donor.downL_[i];
      downR_[i] = donor.downR_[i];
    }
    downPos_ = donor.downPos_;
    stepAccumulator_ = donor.stepAccumulator_;
    outLeft_ = donor.outLeft_;
    outRight_ = donor.outRight_;
    wetHistoryL_ = donor.wetHistoryL_;
    wetHistoryR_ = donor.wetHistoryR_;
    wetWrite_ = donor.wetWrite_;
  }

  [[nodiscard]] std::size_t bufferHalfwords() const noexcept { return buffer_.size(); }

 private:
  static constexpr std::size_t kBufferHalfwords = 0x40000;  // the whole SPU reverb region

  // An address field in 8-byte units, as a halfword offset.
  [[nodiscard]] static std::int32_t offset(std::uint16_t value) noexcept {
    return static_cast<std::int32_t>(value) * 4;
  }
  // A coefficient: a signed 15-bit register value.
  [[nodiscard]] static std::int32_t coefficient(std::uint16_t raw) noexcept {
    return (raw & 0x8000u) ? static_cast<std::int32_t>(raw) - 0x10000 : static_cast<std::int32_t>(raw);
  }
  [[nodiscard]] std::int32_t get(std::int32_t fromCursor) const noexcept {
    std::int32_t i = fromCursor + addr_;
    while (i < 0) i += static_cast<std::int32_t>(kBufferHalfwords);
    while (i > 0x3FFFF) i -= static_cast<std::int32_t>(kBufferHalfwords);
    return buffer_[static_cast<std::size_t>(i)];
  }  void set(std::int32_t fromCursor, std::int32_t value) noexcept {
    std::int32_t i = fromCursor + addr_;
    while (i < 0) i += static_cast<std::int32_t>(kBufferHalfwords);
    while (i > 0x3FFFF) i -= static_cast<std::int32_t>(kBufferHalfwords);
    buffer_[static_cast<std::size_t>(i)] = std::clamp(value, -32768, 32767);
  }

  // One reverb step, at 22050 Hz.
  void step() noexcept {
    const ReverbPreset& p = *preset_;
    // Corlett's eight downsample coefficients. See the class comment: these are his approximation.
    static constexpr std::int32_t kDown[8] = {1283, 5344, 10895, 15243, 15243, 10895, 5344, 1283};
    std::int32_t inputL = 0;
    std::int32_t inputR = 0;
    for (int x = 0; x < 8; ++x) {
      const std::size_t i = static_cast<std::size_t>((downPos_ + x) & 7);
      inputL += (static_cast<std::int32_t>(downL_[i]) * kDown[x]) >> 8;
      inputR += (static_cast<std::int32_t>(downR_[i]) * kDown[x]) >> 8;
    }
    inputL >>= 8;
    inputR >>= 8;

    const std::int32_t iirAlpha = coefficient(p.vIIR);
    const std::int32_t iirCoef = coefficient(p.vWALL);
    const std::int32_t fbAlpha = coefficient(p.vAPF1);
    const std::int32_t fbX = coefficient(p.vAPF2);
    const std::int32_t inL = coefficient(p.vLIN);
    const std::int32_t inR = coefficient(p.vRIN);

    const std::int32_t iirDestA0 = offset(p.mLSAME);
    const std::int32_t iirDestA1 = offset(p.mRSAME);
    const std::int32_t iirDestB0 = offset(p.mLDIFF);
    const std::int32_t iirDestB1 = offset(p.mRDIFF);
    const std::int32_t iirSrcA0 = offset(p.dLSAME);
    const std::int32_t iirSrcA1 = offset(p.dRSAME);
    const std::int32_t iirSrcB1 = offset(p.dLDIFF);  // B1 before B0: the hardware really is like this
    const std::int32_t iirSrcB0 = offset(p.dRDIFF);
    const std::int32_t accSrcA0 = offset(p.mLCOMB1);
    const std::int32_t accSrcA1 = offset(p.mRCOMB1);
    const std::int32_t accSrcB0 = offset(p.mLCOMB2);
    const std::int32_t accSrcB1 = offset(p.mRCOMB2);
    const std::int32_t accSrcC0 = offset(p.mLCOMB3);
    const std::int32_t accSrcC1 = offset(p.mRCOMB3);
    const std::int32_t accSrcD0 = offset(p.mLCOMB4);
    const std::int32_t accSrcD1 = offset(p.mRCOMB4);
    const std::int32_t mixDestA0 = offset(p.mLAPF1);
    const std::int32_t mixDestA1 = offset(p.mRAPF1);
    const std::int32_t mixDestB0 = offset(p.mLAPF2);
    const std::int32_t mixDestB1 = offset(p.mRAPF2);
    const std::int32_t fbSrcA = offset(p.dAPF1);
    const std::int32_t fbSrcB = offset(p.dAPF2);

    const std::int32_t coefA = coefficient(p.vCOMB1);
    const std::int32_t coefB = coefficient(p.vCOMB2);
    const std::int32_t coefC = coefficient(p.vCOMB3);
    const std::int32_t coefD = coefficient(p.vCOMB4);

    const std::int32_t iirInA0 = ((get(iirSrcA0) * iirCoef) >> 15) + ((inputL * inL) >> 15);
    const std::int32_t iirInA1 = ((get(iirSrcA1) * iirCoef) >> 15) + ((inputR * inR) >> 15);
    const std::int32_t iirInB0 = ((get(iirSrcB0) * iirCoef) >> 15) + ((inputL * inL) >> 15);
    const std::int32_t iirInB1 = ((get(iirSrcB1) * iirCoef) >> 15) + ((inputR * inR) >> 15);

    const std::int32_t iirA0 =
        ((iirInA0 * iirAlpha) >> 15) + ((get(iirDestA0) * (32768 - iirAlpha)) >> 15);
    const std::int32_t iirA1 =
        ((iirInA1 * iirAlpha) >> 15) + ((get(iirDestA1) * (32768 - iirAlpha)) >> 15);
    const std::int32_t iirB0 =
        ((iirInB0 * iirAlpha) >> 15) + ((get(iirDestB0) * (32768 - iirAlpha)) >> 15);
    const std::int32_t iirB1 =
        ((iirInB1 * iirAlpha) >> 15) + ((get(iirDestB1) * (32768 - iirAlpha)) >> 15);

    // The IIR destinations are deposited one sample AHEAD, which is what the hardware does.
    set(iirDestA0 + 2, iirA0);
    set(iirDestA1 + 2, iirA1);
    set(iirDestB0 + 2, iirB0);
    set(iirDestB1 + 2, iirB1);

    const std::int32_t acc0 = ((get(accSrcA0) * coefA) >> 15) + ((get(accSrcB0) * coefB) >> 15) +
                              ((get(accSrcC0) * coefC) >> 15) + ((get(accSrcD0) * coefD) >> 15);
    const std::int32_t acc1 = ((get(accSrcA1) * coefA) >> 15) + ((get(accSrcB1) * coefB) >> 15) +
                              ((get(accSrcC1) * coefC) >> 15) + ((get(accSrcD1) * coefD) >> 15);

    const std::int32_t fbA0 = get(mixDestA0 - fbSrcA);
    const std::int32_t fbA1 = get(mixDestA1 - fbSrcA);
    const std::int32_t fbB0 = get(mixDestB0 - fbSrcB);
    const std::int32_t fbB1 = get(mixDestB1 - fbSrcB);

    set(mixDestA0, acc0 - ((fbA0 * fbAlpha) >> 15));
    set(mixDestA1, acc1 - ((fbA1 * fbAlpha) >> 15));
    // PeOPS writes `FB_ALPHA ^ 0xFFFF8000`, which flips the sign bit of the 16-bit register. That is
    // -FB_ALPHA as a signed coefficient, written out here so the intent is visible rather than encoded
    // in a magic constant.
    set(mixDestB0, ((fbAlpha * acc0) >> 15) - ((fbA0 * -fbAlpha) >> 15) - ((fbB0 * fbX) >> 15));
    set(mixDestB1, ((fbAlpha * acc1) >> 15) - ((fbA1 * -fbAlpha) >> 15) - ((fbB1 * fbX) >> 15));

    const std::int32_t wetL = (get(mixDestA0) + get(mixDestB0)) / 3;
    const std::int32_t wetR = (get(mixDestA1) + get(mixDestB1)) / 3;
    outLeft_ = static_cast<float>(wetL) / 32768.0f;
    outRight_ = static_cast<float>(wetR) / 32768.0f;
    // Keep the wet history the high-quality reconstruction reads, in the same units it reconstructs
    // (16-bit samples, exactly what the algorithm produced).
    wetHistoryL_[wetWrite_] = static_cast<std::int16_t>(std::clamp(wetL, -32768, 32767));
    wetHistoryR_[wetWrite_] = static_cast<std::int16_t>(std::clamp(wetR, -32768, 32767));
    wetWrite_ = (wetWrite_ + 1) % kReverbSincTaps;

    addr_ = (addr_ + 2) & 0x3FFFF;
  }

  // THE WET RECONSTRUCTION. The kernel is centred on the sample eight steps behind the newest (see
  // the tap-count note in spu_sinc.h), and the fractional position is `stepAccumulator_`: the time
  // from the previous step to the one just taken.
  void interpolateWet(float* outLeft, float* outRight) noexcept {
    std::array<std::int16_t, kReverbSincTaps> windowL{};
    std::array<std::int16_t, kReverbSincTaps> windowR{};
    for (unsigned t = 0; t < kReverbSincTaps; ++t) {
      // Oldest first: `wetWrite_` is the slot the next step will overwrite, i.e. the oldest of the
      // sixteen retained steps.
      const std::size_t slot = (wetWrite_ + t) % kReverbSincTaps;
      windowL[t] = wetHistoryL_[slot];
      windowR[t] = wetHistoryR_[slot];
    }
    const double fraction = std::clamp(stepAccumulator_, 0.0, 1.0);
    const unsigned phase =
        static_cast<unsigned>(fraction * static_cast<double>(kReverbSincPhases)) & (kReverbSincPhases - 1);
    const SincTable<kReverbSincPhases, kReverbSincTaps, kReverbSincHalf>& bank = reverbSincBank();
    const std::int32_t left = bank.apply(phase, windowL.data());
    const std::int32_t right = bank.apply(phase, windowR.data());
    *outLeft = static_cast<float>(left) / 32768.0f * static_cast<float>(wet_ * wetPercent_);
    *outRight = static_cast<float>(right) / 32768.0f * static_cast<float>(wet_ * wetPercent_);
  }

  void resetWetHistory() noexcept {
    wetHistoryL_.fill(0);
    wetHistoryR_.fill(0);
    wetWrite_ = 0;
  }

  const ReverbPreset* preset_ = nullptr;
  std::vector<std::int32_t> buffer_;
  std::int32_t addr_ = 0;
  float downL_[8]{};
  float downR_[8]{};
  std::size_t downPos_ = 0;
  double stepAccumulator_ = 0.0;
  double stepIncrement_ = 0.5;
  float outLeft_ = 0.0f;
  float outRight_ = 0.0f;
  double wet_ = 1.0;
  // The user's scale on top of `wet_`. 1.0 is the shipped behaviour; see setWetPercent.
  double wetPercent_ = 1.0;
  bool enabled_ = false;

  // THE HIGH-QUALITY WET PATH. Off by default, so a faithful render is bit-identical to what the
  // hardware does (a two-sample hold per 22050 Hz step). When on, the last sixteen wet values are
  // kept and a windowed-sinc kernel reconstructs the output at the exact fractional step position.
  bool highQuality_ = false;
  std::array<std::int16_t, kReverbSincTaps> wetHistoryL_{};
  std::array<std::int16_t, kReverbSincTaps> wetHistoryR_{};
  std::size_t wetWrite_ = 0;
};
}  // namespace akseq::chip::spu

#endif  // AKSEQ_CHIP_SPU_REVERB_H
