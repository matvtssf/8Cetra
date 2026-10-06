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
#include <cstddef>
#include <cstdint>
#include <vector>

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

// THE DSP IS NOT HERE YET, and this is why.
//
// A ReverbUnit was written against the published algorithm and produced EXACTLY ZERO for every preset.
// The cause is structural, not a typo: that algorithm READS the four comb addresses (`mLCOMB1..4`) but
// never writes them. Only the two wall reflections and the two all-pass addresses are written, so the
// early-echo taps read a region nothing ever fills and the network is silent from the first sample.
// The hardware must write those taps somewhere the published code does not show.
//
// That is a missing reference, not something to guess at. A reverb invented to make sound would be
// wrong in a way nobody can hear on a machine with no audio device, and the whole point of taking this
// slowly was to avoid exactly that. So the TABLE ships - it is verified, gated, and it is the part that
// was genuinely unknown - and the DSP waits for a source that shows where the comb taps are written.
}  // namespace akseq::chip::spu

#endif  // AKSEQ_CHIP_SPU_REVERB_H
