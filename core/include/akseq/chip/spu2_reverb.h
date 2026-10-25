// Akao Sequencer — the SPU2's per-core reverb, as PCSX2 implements it and as the FFX driver
// configures it (docs/122 item 5; the user's "model PS2 reverb after PCSX2's implementation").
//
// THE ALGORITHM IS A PORT, not a reconstruction: `pcsx2/SPU2/Reverb.cpp` (fetched 2026-10-24,
// kept verbatim at scratch/ps2/pcsx2_reverb.cpp) plus `ReverbResample.cpp` — the same PSX
// network PCSX2 attributes to drhell's PS1 reverb, run per core with the SPU2 register set:
//
//   * one step per output frame, alternating channels (R = cycles & 1) — a 22.05k-style
//     half-rate network per channel;
//   * a 39-tap FIR downsample over a 64-deep ring (duplicated at +64 so a tap run can cross
//     the wrap without masking), the same shape up for the wet output;
//   * IN_COEF → same/diff IIR walls (IIR_VOL/WALL_VOL) → four COMBs → two APFs → clamp,
//     with the area window indexed modulo [start, (end|0xFFFF)] like RevbGetIndexer;
//   * wet output scaled by EVOLL/EVOLR (ApplyVolume: (v*x)>>15).
//
// THE CONFIGURATION IS MEASURED, not invented: `scratch/ps2/reverb_full_dump.txt` extracted
// from the 92-song oracle voice trace (109 Battle) every reverb-area write the FFX driver
// makes at startup. Two findings from that dump:
//
//   1. The COEFFICIENTS are byte-for-byte the standard "Studio Large" preset already shipped
//      in spu_reverb.h (vIIR 0x6F60, combs 0x4FA8/0xBCE0/0x4510/0xBEF0, wall 0xA680,
//      apf 0x5680/0x52C0, in 0x8000/0x8000) — the libsd preset table, same as PS1's.
//   2. The AREA WINDOW is the driver's own: core0 ESA=0x000FC810, EEA=0x000FFFFF halfwords,
//      a 14,320-halfword (28,640-byte) window at the top of the 2 MB, with SAME_L_DST =
//      0x37EC = span−4 the largest offset — every measured offset fits inside the span,
//      which is the consistency check that the pairing law is right.
//
// THE PAIRING LAW (the u32 address fields come from two u16 register writes, FIRST = HIGH
// halfword, SECOND = LOW — proven from PCSX2's own RegTable: PREVB_REG maps `&field+1` to
// the first register slot, and U16P is a little-endian u16 view of the u32). The EEA
// register carries only the upper halfword ("upper part of address only!", regs.h) with
// the low half staying 0xFFFF.
//
// PER-CORE SPLIT. A SPU2 runs one of these units per core and the wet send is per core too: the
// chip's `render` sums voices 0..23 into the first send bus and 24..47 into a second
// (`reverbSendCore1`), and the Player configures one unit from each entry of
// `kFfxSpu2ReverbConfigs` and feeds it that core's bus. The oracle evidence for the split
// (scratch/ps2/reverb_cores.py, 4 s traces of 109/110/221/412) is that on hardware the per-core
// EON-equivalent is VMIXEL/VMIXER, which the FFX driver writes per core: core 1's mask follows
// core 1's own keyed voices (110: bits 0..5 as its six voices key on), core 1's mask is cleared to
// zero in songs that never use it (109), and both cores' FxEnable bit (ATTR bit 7) is set at
// 0.145 s and their EVOLL/EVOLR settle at 0x2800.
//
// The PS1 `SpuReverb` stays the PS1 unit; these are selected for PS2/SPU2 sessions
// (PlayerOptions::useSpu2Reverb, set from the source driver id in playback.cpp).

#ifndef AKSEQ_CHIP_SPU2_REVERB_H
#define AKSEQ_CHIP_SPU2_REVERB_H

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <vector>

#include "akseq/chip/spu_reverb.h"  // the seven standard PSX presets the driver selects from

namespace akseq::chip::spu {

// One core's complete reverb configuration: the absolute area window (halfword indices into
// the 2 MB, 0..0xFFFFF), the window-relative address offsets exactly as the driver wrote
// them, and the signed coefficient registers.
struct Spu2ReverbConfig {
  const char* name = "";
  // Area window, ABSOLUTE halfwords. Indexer wraps over [esa, (eea | 0xFFFF)] per PCSX2's
  // RevbGetIndexer; eea carries only the upper halfword (low half is 0xFFFF by hardware).
  std::uint32_t esa = 0;
  std::uint32_t eea = 0;
  // Window-relative offsets / sizes (raw driver values; all < span, verified in the test).
  std::uint32_t apf1Size = 0;
  std::uint32_t apf2Size = 0;
  std::uint32_t sameLSrc = 0;
  std::uint32_t sameRSrc = 0;
  std::uint32_t diffLSrc = 0;
  std::uint32_t diffRSrc = 0;
  std::uint32_t sameLDst = 0;
  std::uint32_t sameRDst = 0;
  std::uint32_t diffLDst = 0;
  std::uint32_t diffRDst = 0;
  std::uint32_t comb1LSrc = 0;
  std::uint32_t comb1RSrc = 0;
  std::uint32_t comb2LSrc = 0;
  std::uint32_t comb2RSrc = 0;
  std::uint32_t comb3LSrc = 0;
  std::uint32_t comb3RSrc = 0;
  std::uint32_t comb4LSrc = 0;
  std::uint32_t comb4RSrc = 0;
  std::uint32_t apf1LDst = 0;
  std::uint32_t apf1RDst = 0;
  std::uint32_t apf2LDst = 0;
  std::uint32_t apf2RDst = 0;
  // Coefficient registers, signed (the raw u16 halves read as s16: 0x6F60 stays 0x6F60,
  // 0x8000 is −32768 — the inverting input coefficient the standard presets all use).
  std::int16_t iirVol = 0;
  std::int16_t comb1Vol = 0;
  std::int16_t comb2Vol = 0;
  std::int16_t comb3Vol = 0;
  std::int16_t comb4Vol = 0;
  std::int16_t wallVol = 0;
  std::int16_t apf1Vol = 0;
  std::int16_t apf2Vol = 0;
  std::int16_t inCoefL = 0;
  std::int16_t inCoefR = 0;
  // EVOLL/EVOLR — the per-core wet output volume the mix applies as (v*x)>>15. The FFX
  // driver settles these at 0x2800 = 10,240, the same number the FF7 driver's 0xEA depth
  // shows as "full wet" (spu_reverb.h's kObservedFull).
  std::int16_t evoll = 0;
  std::int16_t evolr = 0;
};

// FFX core 0 — every value measured from the oracle trace (scratch/ps2/reverb_full_dump.txt,
// 109 Battle startup writes; u32 = first<<16 | second). Coefficients = Studio Large.
inline constexpr Spu2ReverbConfig kFfxSpu2ReverbCore0 = {
    "FFX core0 (Studio Large coefficients, driver area window)",
    /* esa            */ 0x000FC810u,
    /* eea            */ 0x000FFFFFu,
    /* apf1Size       */ 0x038Cu,
    /* apf2Size       */ 0x02A4u,
    /* sameLSrc       */ 0x2D64u, /* sameRSrc */ 0x2368u,
    /* diffLSrc       */ 0x17A8u, /* diffRSrc */ 0x0C74u,
    /* sameLDst       */ 0x37ECu, /* sameRDst */ 0x2D60u,
    /* diffLDst       */ 0x2364u, /* diffRDst */ 0x17A4u,
    /* comb1LSrc      */ 0x3424u, /* comb1RSrc */ 0x28F0u,
    /* comb2LSrc      */ 0x2F64u, /* comb2RSrc */ 0x25CCu,
    /* comb3LSrc      */ 0x1FB0u, /* comb3RSrc */ 0x12C0u,
    /* comb4LSrc      */ 0x1BBCu, /* comb4RSrc */ 0x0F48u,
    /* apf1LDst       */ 0x0C70u, /* apf1RDst */ 0x08E0u,
    /* apf2LDst       */ 0x0550u, /* apf2RDst */ 0x02A8u,
    /* iirVol         */ static_cast<std::int16_t>(0x6F60),
    /* comb1Vol       */ static_cast<std::int16_t>(0x4FA8),
    /* comb2Vol       */ static_cast<std::int16_t>(0xBCE0),
    /* comb3Vol       */ static_cast<std::int16_t>(0x4510),
    /* comb4Vol       */ static_cast<std::int16_t>(0xBEF0),
    /* wallVol        */ static_cast<std::int16_t>(0xA680),
    /* apf1Vol        */ static_cast<std::int16_t>(0x5680),
    /* apf2Vol        */ static_cast<std::int16_t>(0x52C0),
    /* inCoefL        */ static_cast<std::int16_t>(0x8000),
    /* inCoefR        */ static_cast<std::int16_t>(0x8000),
    /* evoll          */ static_cast<std::int16_t>(0x2800),
    /* evolr          */ static_cast<std::int16_t>(0x2800),
};

// FFX core 1 — the driver writes the SAME offsets and coefficients but its own window
// (ESA 0x0000C810 after the second pass, EEA upper 0x0000 → 0x0000FFFF). Needed because 3 of 92
// songs key core-1 voices (census, docs/123 §123.6) and the chip's wet send is split per core
// (spu_voice.h's `render` second bus): voices 0..23 feed the core-0 unit, 24..47 the core-1 one.
inline constexpr Spu2ReverbConfig kFfxSpu2ReverbCore1 = {
    "FFX core1 (Studio Large coefficients, driver area window)",
    /* esa            */ 0x0000C810u,
    /* eea            */ 0x0000FFFFu,
    /* identical offsets and coefficients to core0 (measured) */
    0x038Cu, 0x02A4u,
    0x2D64u, 0x2368u, 0x17A8u, 0x0C74u,
    0x37ECu, 0x2D60u, 0x2364u, 0x17A4u,
    0x3424u, 0x28F0u, 0x2F64u, 0x25CCu,
    0x1FB0u, 0x12C0u, 0x1BBCu, 0x0F48u,
    0x0C70u, 0x08E0u, 0x0550u, 0x02A8u,
    static_cast<std::int16_t>(0x6F60), static_cast<std::int16_t>(0x4FA8),
    static_cast<std::int16_t>(0xBCE0), static_cast<std::int16_t>(0x4510),
    static_cast<std::int16_t>(0xBEF0), static_cast<std::int16_t>(0xA680),
    static_cast<std::int16_t>(0x5680), static_cast<std::int16_t>(0x52C0),
    static_cast<std::int16_t>(0x8000), static_cast<std::int16_t>(0x8000),
    static_cast<std::int16_t>(0x2800), static_cast<std::int16_t>(0x2800),
};

// A SPU2 runs ONE REVERB UNIT PER CORE. The per-core split is the chip's too: `render`'s
// `reverbSendCore1` out-parameter sums only voices `kVoicesPerCore..kVoiceCount` (24..47) into the
// second bus, so a session indexes these exactly as the chip numbers voices
// (`voice / chip::spu::kVoicesPerCore`).
inline constexpr std::size_t kSpu2ReverbCores = 2;

// The MEASURED configuration of each core, in core order. A caller configures/steps the units
// through this table rather than hard-coding which config belongs to which core, and the reverb
// dialog reads the same entries (through Player::spu2ReverbConfig) so the parameters it prints are
// the ones actually running.
inline constexpr const Spu2ReverbConfig* kFfxSpu2ReverbConfigs[kSpu2ReverbCores] = {
    &kFfxSpu2ReverbCore0, &kFfxSpu2ReverbCore1};

// THE WINDOW SPAN PCSX2's RevbGetIndexer uses: end = (eea & 0xFFFFF) | 0xFFFF.
[[nodiscard]] inline std::uint32_t spu2ReverbSpan(const Spu2ReverbConfig& c) noexcept {
  const std::uint32_t start = c.esa & 0xFFFFFu;
  const std::uint32_t end = (c.eea & 0xFFFFFu) | 0xFFFFu;
  return end >= start ? (end - start) + 1u : 0u;
}

// ---- THE SONG'S OWN ROOM: THE DRIVER CONFIGURES A PRESET PER SONG --------------------------------
//
// MEASURED (oracle traces of all 92 FFX fixtures; scratch/ps2/zan/songs.py classifies each one, and
// scratch/ps2/reverb_full_dump.txt / zan/102_4s.jsonl carry the register dumps): the driver does NOT
// use one fixed room. At startup it writes the standard PSX preset from libsd.irx, scaling every
// area offset by 4 (Studio Large's mLSAME 0x0DFB lands as 0x37EC) and sizing the area window from the
// largest offset: span = align16(4 * (largestOffsetUnit + 1)) halfwords, ESA = top of core 0's half.
// Two presets appear in the corpus:
//   * Studio Large (type 3, the driver's startup default): 109 Battle writes 0x6F60/0x4FA8/... and
//     ESA 0x000FC810 (core 1 0x0000C810) - the values kFfxSpu2ReverbCore0/1 carry;
//   * Hall (type 4): 102 In Zanarkand re-writes the whole area at 0.172 s with 0x6000/0x5000/...,
//     offsets 0x56E8 (mLSAME 0x15BA * 4) and ESA 0x000FA910 (core 1 0x0000A910) - a LONGER room
//     (0x56F0 halfwords vs 0x37F0), which is the reported "the reverb should be longer".
// Both cores' windows are the same span; core 1's ESA drops the 0xF0000 base and its EEA is the
// upper halfword 0xFFFF (PCSX2's per-core register block).
//
// This builds a core's configuration from the preset table by the law above. It reproduces the two
// measured constants FIELD FOR FIELD (tests/spu_reverb.cpp asserts it), so the measured tables stay
// the oracle and this is the generalisation. Preset types the FFX corpus never selects are computed
// by the same law but remain [U]: no fixture exercises them.
[[nodiscard]] inline Spu2ReverbConfig spu2ReverbConfigForPreset(int type, int core) noexcept {
  using std::max;
  Spu2ReverbConfig c{};
  const ReverbPreset* p = reverbPresetForType(static_cast<unsigned>(type));
  if (p == nullptr || core < 0 || core >= static_cast<int>(kSpu2ReverbCores)) return c;
  const std::uint16_t largest = max({p->mLSAME, p->mRSAME, p->mLCOMB1, p->mRCOMB1, p->mLCOMB2,
                                     p->mRCOMB2, p->mLCOMB3, p->mRCOMB3, p->mLCOMB4, p->mRCOMB4,
                                     p->mLDIFF, p->mRDIFF, p->mLAPF1, p->mRAPF1, p->mLAPF2,
                                     p->mRAPF2});
  const std::uint32_t span = (4u * (static_cast<std::uint32_t>(largest) + 1u) + 15u) & ~15u;
  c.name = "FFX SPU2 room";
  if (core == 0) {
    c.esa = 0x100000u - span;
    c.eea = 0x000FFFFFu;
  } else {
    c.esa = 0x010000u - span;
    c.eea = 0x0000FFFFu;
  }
  const auto x4 = [](std::uint16_t v) noexcept -> std::uint32_t {
    return static_cast<std::uint32_t>(v) * 4u;
  };
  // Register order and field names are the ones kFfxSpu2ReverbCore0/1 record from the trace; the
  // preset field each register came from is proven by comparing the two measured configs (Studio
  // Large and Hall) against the dumps - see the comment above.
  c.apf1Size = x4(p->dAPF1);
  c.apf2Size = x4(p->dAPF2);
  // The register each field sits in is proven by the two measured rooms (see above). The `m` fields are
  // the IIR/comb DESTINATIONS and the `d` fields the SOURCES; the preset struct's own declaration order
  // groups them differently from the driver's write order, so this mapping is by name.
  c.sameLSrc = x4(p->dLSAME);
  c.sameRSrc = x4(p->dRSAME);
  c.diffLSrc = x4(p->dLDIFF);
  c.diffRSrc = x4(p->dRDIFF);
  c.sameLDst = x4(p->mLSAME);
  c.sameRDst = x4(p->mRSAME);
  c.diffLDst = x4(p->mLDIFF);
  c.diffRDst = x4(p->mRDIFF);
  c.comb1LSrc = x4(p->mLCOMB1);
  c.comb1RSrc = x4(p->mRCOMB1);
  c.comb2LSrc = x4(p->mLCOMB2);
  c.comb2RSrc = x4(p->mRCOMB2);
  c.comb3LSrc = x4(p->mLCOMB3);
  c.comb3RSrc = x4(p->mRCOMB3);
  c.comb4LSrc = x4(p->mLCOMB4);
  c.comb4RSrc = x4(p->mRCOMB4);
  c.apf1LDst = x4(p->mLAPF1);
  c.apf1RDst = x4(p->mRAPF1);
  c.apf2LDst = x4(p->mLAPF2);
  c.apf2RDst = x4(p->mRAPF2);
  c.iirVol = static_cast<std::int16_t>(p->vIIR);
  c.comb1Vol = static_cast<std::int16_t>(p->vCOMB1);
  c.comb2Vol = static_cast<std::int16_t>(p->vCOMB2);
  c.comb3Vol = static_cast<std::int16_t>(p->vCOMB3);
  c.comb4Vol = static_cast<std::int16_t>(p->vCOMB4);
  c.wallVol = static_cast<std::int16_t>(p->vWALL);
  c.apf1Vol = static_cast<std::int16_t>(p->vAPF1);
  c.apf2Vol = static_cast<std::int16_t>(p->vAPF2);
  c.inCoefL = static_cast<std::int16_t>(p->vLIN);
  c.inCoefR = static_cast<std::int16_t>(p->vRIN);
  // The FFX driver settles EVOLL/EVOLR at 0x2800 on both cores (measured on 109 and 102).
  c.evoll = static_cast<std::int16_t>(0x2800);
  c.evolr = static_cast<std::int16_t>(0x2800);
  return c;
}

// THE UNIT. Interface mirrors SpuReverb so the Player's call sites are the same shape:
// configure once, enable/disable from the sequence's 0xC2/0xC3, process() returns the WET
// signal to add to the dry mix.
class Spu2Reverb {
 public:
  bool configure(const Spu2ReverbConfig* cfg, double sampleRate) noexcept {
    if (cfg == nullptr) {
      enabled_ = false;
      cfg_ = nullptr;
      return false;
    }
    cfg_ = cfg;
    span_ = spu2ReverbSpan(*cfg);
    // The buffer holds only the WINDOW: the indexer's absolute x maps to x − esa. The
    // window is ~14k halfwords (28 KB) for FFX — far smaller than the PS1 unit's full
    // 512 KiB region, because the SPU2 driver names a bounded area.
    buffer_.assign(span_, 0);
    down_[0].fill(0);
    down_[1].fill(0);
    up_[0].fill(0);
    up_[1].fill(0);
    pos_ = 0;
    cycles_ = 0;
    stepAccumulator_ = 0.0;
    stepIncrement_ = 1.0;  // one network step per process() frame, like PCSX2 per sample tick
    (void)sampleRate;
    outL_ = 0;
    outR_ = 0;
    wetEnergy_ = 0.0;
    enabled_ = false;  // the song turns it on with 0xC2 (spu_reverb.h's same contract)
    return true;
  }

  void setEnabled(bool on) noexcept { enabled_ = on; }
  [[nodiscard]] bool enabled() const noexcept { return enabled_ && cfg_ != nullptr && span_ > 0; }

  // THE CONFIGURATION THIS UNIT RUNS, or null before configure(). The per-core split has two
  // units whose rooms are byte-identical except for the area window, so "which config is this
  // core running" is a fact a caller (the reverb dialog, a test) must be able to read rather than
  // guess.
  [[nodiscard]] const Spu2ReverbConfig* config() const noexcept { return cfg_; }

  // CUMULATIVE WET ENERGY (sum of |L|+|R| of every wet sample this unit has emitted since
  // configure()/reset()). Verification access: the two rooms' transfer functions are numerically
  // identical, so the MIXED output cannot prove which core's room carried a given wet tail -
  // seeing which unit produced the energy can. Not used by the audio path's decisions.
  [[nodiscard]] double wetEnergy() const noexcept { return wetEnergy_; }

  // The user's wet scale on top of the driver's EVOLL/EVOLR, same control as SpuReverb
  // (the ReverbDialog slider keeps one meaning across both units).
  void setWetPercent(int percent) noexcept {
    wetPercent_ = std::clamp(percent, 0, 400) / 100.0;
  }

  // 0xEA depth, for API parity with the PS1 unit. FFX does not emit 0xEA; the measured
  // EVOLL already carries the driver's own level.
  void setDepth(std::uint16_t depth) noexcept {
    constexpr double kObservedFull = 10240.0;
    depth_ = std::clamp(static_cast<double>(depth) / kObservedFull, 0.0, 1.0);
  }

  // One stereo frame: `in*` is the wet-gated voice sum (the chip's reverb-send buffer,
  // the analog of PCSX2's TW), `out*` receives the WET signal to add to the dry mix.
  void process(float inLeft, float inRight, float* outLeft, float* outRight) noexcept {
    if (!enabled()) {
      *outLeft = 0.0f;
      *outRight = 0.0f;
      return;
    }
    // Write the input into both halves of the 64-ring (pos and pos|64) exactly as
    // DoReverb does, so the 39-tap run starting at (pos − 39) & 63 never sees a hole.
    const std::int16_t inL =
        static_cast<std::int16_t>(std::clamp(static_cast<int>(inLeft * 32768.0f), -32768, 32767));
    const std::int16_t inR =
        static_cast<std::int16_t>(std::clamp(static_cast<int>(inRight * 32768.0f), -32768, 32767));
    down_[0][pos_] = inL;
    down_[1][pos_] = inR;
    down_[0][pos_ | 64] = inL;
    down_[1][pos_ | 64] = inR;

    step();
    // The up-rings follow DoReverb: the processed channel gets `out`, the other gets 0 —
    // a 50% duty per channel that the ×2 up coefficients reconstruct against.
    const bool r = (cycles_ & 1u) != 0;
    up_[r ? 1 : 0][pos_] = lastOut_;
    up_[r ? 0 : 1][pos_] = 0;
    up_[r ? 1 : 0][pos_ | 64] = lastOut_;
    up_[r ? 0 : 1][pos_ | 64] = 0;
    pos_ = (pos_ + 1u) & 63u;
    ++cycles_;

    const std::int32_t wetL = upSample(0);
    const std::int32_t wetR = upSample(1);
    const double scale = wetPercent_ * depth_;
    *outLeft = static_cast<float>((static_cast<std::int32_t>(cfg_->evoll) * wetL) >> 15) / 32768.0f *
               static_cast<float>(scale);
    *outRight = static_cast<float>((static_cast<std::int32_t>(cfg_->evolr) * wetR) >> 15) / 32768.0f *
                static_cast<float>(scale);
    wetEnergy_ += static_cast<double>(std::abs(*outLeft)) + static_cast<double>(std::abs(*outRight));
  }

  void reset() noexcept {
    std::fill(buffer_.begin(), buffer_.end(), static_cast<std::int16_t>(0));
    down_[0].fill(0);
    down_[1].fill(0);
    up_[0].fill(0);
    up_[1].fill(0);
    pos_ = 0;
    cycles_ = 0;
    stepAccumulator_ = 0.0;
    lastOut_ = 0;
    outL_ = 0;
    outR_ = 0;
    wetEnergy_ = 0.0;
  }

  [[nodiscard]] std::uint32_t windowSpan() const noexcept { return span_; }

 private:
  static constexpr std::int32_t kDown[39] = {
      -1, 0, 2, 0, -10, 0, 35, 0, -103, 0, 266, 0, -616, 0, 1332, 0, -2960, 0, 10246,
      16384, 10246, 0, -2960, 0, 1332, 0, -616, 0, 266, 0, -103, 0, 35, 0, -10, 0, 2, 0, -1};

  // PCSX2's MUL: (x * y) >> 15 on s32.
  [[nodiscard]] static std::int32_t mul(std::int32_t x, std::int32_t y) noexcept {
    return (x * y) >> 15;
  }
  [[nodiscard]] static std::int16_t clampMix(std::int32_t x) noexcept {
    return static_cast<std::int16_t>(std::clamp(x, -32768, 32767));
  }

  // RevbGetIndexer: ((cycles >> 1) + offset) % span + start, bounded to the window.
  [[nodiscard]] std::size_t indexer(std::uint32_t offset) const noexcept {
    const std::uint32_t start = cfg_->esa & 0xFFFFFu;
    const std::uint32_t x = (((cycles_ >> 1) + offset) % span_) + start;
    return static_cast<std::size_t>(x - start);  // absolute → window-relative
  }
  [[nodiscard]] std::int16_t at(std::size_t windowIndex) const noexcept {
    return buffer_[windowIndex];
  }
  void put(std::size_t windowIndex, std::int16_t value) noexcept {
    buffer_[windowIndex] = value;
  }

  // The 39-tap FIR down of one channel over the 64-ring (ReverbResample's reference path;
  // the SIMD variants compute the identical sum).
  [[nodiscard]] std::int32_t downSample(bool right) const noexcept {
    const int index = static_cast<int>((pos_ + 64u - 39u) & 63u);
    std::int32_t out = 0;
    for (std::uint32_t i = 0; i < 39u; ++i) {
      out += static_cast<std::int32_t>(down_[right ? 1 : 0][(index + static_cast<int>(i))]) *
             kDown[i];
    }
    out >>= 15;
    return std::clamp(out, -32768, 32767);
  }

  // The matching up (coefficients = down × 2), one channel.
  [[nodiscard]] std::int32_t upSample(int channel) const noexcept {
    const int index = static_cast<int>((pos_ + 64u - 39u) & 63u);
    std::int32_t l = 0;
    for (std::uint32_t i = 0; i < 39u; ++i) {
      l += static_cast<std::int32_t>(up_[channel][(index + static_cast<int>(i))]) * (kDown[i] * 2);
    }
    l >>= 15;
    return std::clamp(l, -32768, 32767);
  }

  // ONE NETWORK STEP — the port of V_Core::DoReverb's arithmetic (pcsx2/SPU2/Reverb.cpp,
  // fetched copy at scratch/ps2/pcsx2_reverb.cpp lines 126-158).
  void step() noexcept {
    const Spu2ReverbConfig& c = *cfg_;
    const bool r = (cycles_ & 1u) != 0;

    const std::size_t sameSrc = indexer(r ? c.sameRSrc : c.sameLSrc);
    const std::size_t sameDst = indexer(r ? c.sameRDst : c.sameLDst);
    const std::size_t samePrv = indexer((r ? c.sameRDst : c.sameLDst) - 1u);
    const std::size_t diffSrc = indexer(r ? c.diffLSrc : c.diffRSrc);  // L/R swap as PCSX2 does
    const std::size_t diffDst = indexer(r ? c.diffRDst : c.diffLDst);
    const std::size_t diffPrv = indexer((r ? c.diffRDst : c.diffLDst) - 1u);
    const std::size_t comb1 = indexer(r ? c.comb1RSrc : c.comb1LSrc);
    const std::size_t comb2 = indexer(r ? c.comb2RSrc : c.comb2LSrc);
    const std::size_t comb3 = indexer(r ? c.comb3RSrc : c.comb3LSrc);
    const std::size_t comb4 = indexer(r ? c.comb4RSrc : c.comb4LSrc);
    const std::size_t apf1Src = indexer((r ? c.apf1RDst : c.apf1LDst) - c.apf1Size);
    const std::size_t apf1Dst = indexer(r ? c.apf1RDst : c.apf1LDst);
    const std::size_t apf2Src = indexer((r ? c.apf2RDst : c.apf2LDst) - c.apf2Size);
    const std::size_t apf2Dst = indexer(r ? c.apf2RDst : c.apf2LDst);

    const std::int32_t in = mul(r ? c.inCoefR : c.inCoefL, downSample(r));

    const std::int32_t same =
        mul(c.iirVol, in + mul(c.wallVol, at(sameSrc)) - at(samePrv)) + at(samePrv);
    const std::int32_t diff =
        mul(c.iirVol, in + mul(c.wallVol, at(diffSrc)) - at(diffPrv)) + at(diffPrv);

    std::int32_t out = mul(c.comb1Vol, at(comb1)) + mul(c.comb2Vol, at(comb2)) +
                       mul(c.comb3Vol, at(comb3)) + mul(c.comb4Vol, at(comb4));

    std::int32_t apf1 = out - mul(c.apf1Vol, at(apf1Src));
    out = at(apf1Src) + mul(c.apf1Vol, apf1);
    std::int32_t apf2 = out - mul(c.apf2Vol, at(apf2Src));
    out = at(apf2Src) + mul(c.apf2Vol, apf2);

    put(sameDst, clampMix(same));
    put(diffDst, clampMix(diff));
    put(apf1Dst, clampMix(apf1));
    put(apf2Dst, clampMix(apf2));

    lastOut_ = clampMix(out);
    outL_ = r ? 0 : lastOut_;  // informational; the up-rings carry the interleaved channels
    outR_ = r ? lastOut_ : 0;
  }

  const Spu2ReverbConfig* cfg_ = nullptr;
  std::uint32_t span_ = 0;
  std::vector<std::int16_t> buffer_;  // the area window, absolute → (x − esa)
  std::array<std::int16_t, 128> down_[2]{};  // RevbDownBuf[2][64*2], duplicated halves
  std::array<std::int16_t, 128> up_[2]{};    // RevbUpBuf[2][64*2]
  std::uint32_t pos_ = 0;                    // RevbSampleBufPos & 63
  std::uint32_t cycles_ = 0;                 // the sample counter R = cycles & 1 comes from
  double stepAccumulator_ = 0.0;
  double stepIncrement_ = 1.0;
  std::int16_t lastOut_ = 0;
  std::int16_t outL_ = 0;
  std::int16_t outR_ = 0;
  double wetPercent_ = 1.0;
  double depth_ = 1.0;
  // sum of |wet L|+|wet R| emitted since configure()/reset(); see wetEnergy().
  double wetEnergy_ = 0.0;
  bool enabled_ = false;
};

}  // namespace akseq::chip::spu

#endif  // AKSEQ_CHIP_SPU2_REVERB_H
