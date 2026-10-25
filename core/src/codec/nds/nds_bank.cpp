// Akao Sequencer — Nintendo DS "Nitro" sound: the SBNK instrument bank + SWAR/SWAV sample transcode.
//
// WHAT THIS IS. The implementation half of `nds_bank.h`: parse the DS instruments the song sounds out of
// SBNK banks and SWAR wave archives, decode each wave to PCM at its own rate, resample to the SPU's
// 44100 Hz, solve the loop onto the PSX 28-sample block grid, encode PSX ADPCM, and hand back one
// `play::AkaoBank` articulation per (program, key) use the importer will bake. PSG instruments are
// synthesised because they have no wave data at all.
//
// ============================================================================
// THE LAYOUT IS MEASURED, AND IT CORRECTS THE BRIEF THAT WROTE nds_bank.h
// ============================================================================
//
// nds_bank.h's header comment describes an "NK"/"WA" u16-magic form with a u8 instrument count and u16
// per-instrument records, and type-specific data widths that are not the DS's. That description is from
// the round brief and is wrong in almost every field; the measured layout below was re-derived from raw
// bytes for all three fixture sets by `scratch/nds/bankimpl/layout_probe.py` (saved output in the same
// directory), and agrees with GBATEK's SBNK/SWAR/SWAV sections and with VGMTrans's NDSInstrSet.cpp:
//
//   SBNK:  +0x00 "SBNK", +0x04 u16 0xFEFF, +0x06 u16 0x0100, +0x08 u32 fileSize,
//          +0x0C u16 headerSize 0x10, +0x0E u16 blockCount 1, +0x10 "DATA", +0x14 u32 size-0x10,
//          +0x18 0x20 reserved, +0x38 u32 numInstruments,
//          +0x3C numInstruments x 4 bytes { u8 type, u16 offsetAtRecordPlus1, u8 reserved }.
//          The offset is ABSOLUTE in the SBNK file. Read as a u32 record `raw`: type = raw & 0xFF,
//          offset = raw >> 8 (the two readings are the same bytes; VGMTrans reads a u32 and shifts).
//
//   Instrument record bodies (all widths re-measured; the `unknown` u16 in the 12-byte form is 1 in
//   the corpus):
//          type 0x00            empty, no body (785 CT / 70 FF3 / 0 FF4 slots in the corpus)
//          types 0x01..0x0F     10 bytes: u16 SWAV, u16 SWAR slot (0..3), u8 Note, u8 Attack,
//                               u8 Decay, u8 Sustain, u8 Release, u8 Pan  (type 0x02/0x03 are the
//                               PSG tone/noise forms and carry duty in byte 0 instead of a SWAV index)
//          type 0x10 drum set   2 + 12*n bytes: u8 lowKey, u8 highKey, then n = high-low+1 x
//                               12-byte region: u16 (unknown, 1), u16 SWAV, u16 SWAR slot, u8 Note,
//                               u8 Attack, u8 Decay, u8 Sustain, u8 Release, u8 Pan
//          type 0x11 key split  8 + 12*n bytes: 8 x u8 keyRangeEnd (0 ends the list), then n x the
//                               same 12-byte region as above
//
//   The Note byte is the region's UNITY KEY (the key that plays the sample at its recorded rate), not a
//   constant: the corpus has 28-69 distinct values per instrument form. VGMTrans sets it with
//   `rgn->addUnityKey(readByte(...))`. (nds_bank.h says "SBNK sample instruments have no base note";
//   that is wrong and the research doc bank.md section 5 records the same correction.)
//
//   SWAR:  the same 0x40-byte main header as SBNK, then +0x38 u32 numWaves, +0x3C numWaves x u32 wave
//          offsets (absolute in the SWAR; the first is 0x3C + 4*numWaves).
//
//   SWAV:  +0x00 u8 waveType (0 PCM8, 1 PCM16, 2 IMA-ADPCM), +0x01 u8 loopFlag (0 one-shot, 1 looped;
//          the corpus contains only these two), +0x02 u16 nominal rate Hz, +0x04 u16 timer,
//          +0x06 u16 loopOffset in 4-byte words, +0x08 u32 soundLength in 4-byte words, data at +0x0C.
//          For IMA the data starts with a 4-byte ADPCM header (initial PCM + step index), payload at
//          +0x10.
//
//          THE PNT/LEN LAW (GBATEK SOUNDxPNT/SOUNDxLEN; verified against every wave's capsule size by
//          layout_probe.py: 3,258/3,258 waves of the three sets match to the byte):
//            total words = loopOffset + soundLength   (uniform for PCM8/PCM16/IMA)
//            IMA:    capsule = 0x0C + 4*totalWords, samples = 1 + 8*(totalWords-1),
//                    loopSample = 8*loopOffset - 7
//            PCM8:   capsule = 0x0C + 4*totalWords, samples = 4*totalWords, loopSample = 4*loopOffset
//            PCM16:  capsule = 0x0C + 4*totalWords, samples = 2*totalWords, loopSample = 2*loopOffset
//          so the data region is [PNT words played once][LEN words repeated], and the u32 at +0x08 is the
//          LOOPED part's length, not a "non-loop length" (nds_bank.h's name is the reference's misleading
//          variable name; its reader arithmetic is the same). Every one-shot in the corpus has
//          loopOffset = 1: its "loop point" is the first payload word. The "bit 31 of soundLength" form
//          nds_bank.h mentions does not occur anywhere in the three fixture sets (0/3258 waves): this
//          reader masks bit 31 defensively and then REQUIRES the capsule check to prove the reading, so
//          an alternate form can only be accepted if its bytes agree.
//
//          THE RATE IS THE TIMER, NOT THE NOMINAL Hz FIELD. GBATEK SOUNDxTMR: rate = 16,756,991/timer.
//          The two agree to a few cents on this corpus except 7 CT waves whose nominal field is ~23.7
//          cents short of a factor of 3.92; the timer is the hardware law VGMTrans itself uses, so it
//          wins, and the disagreement is counted in the diagnostics rather than hidden (bank.md sec 2.5).
//
// ============================================================================
// THE TRANSCODE LAW
// ============================================================================
//
// Per used source: decode -> put the loop on the PSX 28-sample block grid EXACTLY by solving the storage
// rate (`solveLoopGrid`: R = sourceRate * 28k / (n*body), whole body copies, the seam's residual phase
// minimised over the k window) -> resample to that rate with loop-aware reads so the encoded loop's tail
// is the loop's own continuation, never encoder padding -> encode PSX ADPCM. The loop-length correction
// is zero by construction; the storage-rate fold (`play::rateTuningShift`) carries the pitch.
//
// THE LOOP START IS THE BLOCK-SNAPPED ONE. `encodeSpuAdpcm` rounds a loop start DOWN to a block; this
// module passes it the already-snapped block start so the articulation's `spuLoop` and the ADPCM data's
// Loop-Start flag cannot disagree, and asserts that the encoder returned the same block.
//
// THE PITCH. A wave stored at rate R plays at R for the region's Note byte on the DS; after resampling to
// 44100 the natural rate is preserved, so `unityKey = region.Note` and `storedRateHz = 44100`. The
// alternative (options.resampleTo44100 == false) stores the native PCM blocks instead and folds
// `12*log2(R/44100)` semitones into `unityKey`/`fineTuneCents` exactly as the FF5/FF6 builders do
// (`play::rateTuningShift`). The fold is reported per sample (`fineTuneCents`) and the PSG tone's -6-cent
// loop-body quantisation is folded the same way.
//
// PSG: a tone is a band-limited pulse of the measured duty (byte0 & 7 -> 12.5%..87.5%; the corpus uses
// 0/2/3/4/5) synthesised as ONE PERIOD of 168 samples = 6 PSX blocks, so the loop is exact; 168 samples
// at 44100 is 262.5 Hz, which is 5.8 cents sharp of middle C, so the row is tuned -6 cents at unity key
// 60 (bank.md sec 4.6's plan, implemented literally). The noise generator is the DS 15-bit LFSR of
// VGMTrans/nocash clocked at the DS mixer rate (32,768 Hz - the SBNK record carries no rate field; the
// measured raw 10 bytes of all 18 PSG records are `00 00 00 00 3c 7f 7f 7f 7f 40` / FF3 variants whose
// only varying bytes are duty and the four envelope bytes), synthesised into a 28-sample-multiple loop
// body at 44100 Hz, deterministically seeded.
//
// THE ENVELOPE. Every SBNK region carries Attack/Decay/Sustain/Release bytes (0..127; rate 127 is the
// FASTEST, Sustain is a LEVEL where 127 = hold). They are converted BY MEASURED TIME through
// `akseq/codec/nds/nds_envelope.h` - the same conversion `nds_import.cpp` uses for the sequence's own
// 0xD0..0xD3 commands, so a bank default and a sequence override cannot disagree. The header owns the law:
// the NitroSDK's interval-timer envelope step (5.2095 ms), its `CalcDecayCoeff` piecewise decay/release
// law, its exponential attack table, the DecibelSquare sustain-level law (amplitude = (level/127)^2), and
// this project's measured PS1 segment times. Attack and release are exponential (as the DS's are), the
// sustain segment is a HOLD (the DS has no sustain-rate command: the decay phase runs to the level and
// stays), and a DS decay slower than any PS1 decay field becomes a hold rather than a fade. Nothing is
// fabricated: the four bytes are read from the record's measured +4..+7.
//
// WHAT THE MODEL CANNOT EXPRESS (named rather than guessed): the region's Pan byte has no melodic
// articulation field (only CT percussion rows carry `percussionPan`), so it is reported as not carried;
// and a drum kit / key split has no key-range routing in the model, so the importer bakes one 0xA1
// program change per resolved (program, key) pair - this module returns the articulation index for every
// use and fills `programMap` 1:1 so that operand selects exactly that row.
//
// This module is a pure function of its bytes: no file I/O, no UI, no globals (docs/83 sec 2).

#include "akseq/codec/nds/nds_bank.h"

#include "akseq/chip/spu_adpcm.h"
#include "akseq/chip/spu_rate.h"
#include "akseq/codec/nds/nds_envelope.h"
#include "akseq/play/loop_alignment.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <limits>
#include <map>
#include <set>
#include <span>
#include <string>
#include <utility>
#include <vector>

namespace akseq::codec::nds {
namespace {

// ---- the measured constants -----------------------------------------------------------------------
//
// 28 samples per PSX ADPCM block, 16 bytes per block (chip/spu_adpcm.h is the authority; restated here so
// the loop arithmetic reads as arithmetic).
constexpr std::size_t kBlockSamples = chip::spu::kSamplesPerBlock;
constexpr std::size_t kBlockBytes = chip::spu::kBlockBytes;
constexpr double kSpuRate = static_cast<double>(chip::spu::kSpuNativeRate);  // 44100
// Middle C, the key the PSG tone's one-period loop body is tuned to (44100/168 = 262.5 Hz is 5.79 cents
// sharp of this, which is where the -6 cents comes from).
constexpr double kMiddleCHz = 261.6255653005986;
// The DS sound driver's mixer rate, used as the PSG noise's clock when the record carries no rate (which
// it never does in this corpus: the PSG record's 10 bytes have no rate field).
constexpr double kDsMixRateHz = 32768.0;
// The DS PSG tone is composed of eight "samples" per cycle (GBATEK SOUNDxTMR), so the hardware timer rate
// is eight times the audible fundamental. One 28-sample-multiple body is chosen to be 168 samples = 6
// blocks = one cycle at 262.5 Hz.
constexpr std::size_t kPsgToneBodySamples = 6 * kBlockSamples;
// The PSG noise body: 28 * 1170 = 32,760 samples = 0.743 s, one LFSR period (32,767 clocks) at the DS
// mixer rate. A multiple of 28 so the PSX loop is exact; the seam is a noise discontinuity by
// construction and is inaudible as a click on noise material.
constexpr std::size_t kPsgNoiseBodySamples = 1170 * kBlockSamples;
// A hard bound on one bank's instrument table, so a corrupt u32 count cannot allocate unboundedly.
constexpr std::uint32_t kMaxInstrumentsPerBank = 4096;
// The DS ADPCM tables, verbatim from GBATEK's nocash description (the same table VGMTrans ships in
// NDSInstrSet.h). Exact integers, not a formula: the table's published approximation is != the hardware's
// first entries.
constexpr std::array<std::uint16_t, 89> kAdpcmTable = {
    0x0007, 0x0008, 0x0009, 0x000A, 0x000B, 0x000C, 0x000D, 0x000E, 0x0010, 0x0011, 0x0013, 0x0015,
    0x0017, 0x0019, 0x001C, 0x001F, 0x0022, 0x0025, 0x0029, 0x002D, 0x0032, 0x0037, 0x003C, 0x0042,
    0x0049, 0x0050, 0x0058, 0x0061, 0x006B, 0x0076, 0x0082, 0x008F, 0x009D, 0x00AD, 0x00BE, 0x00D1,
    0x00E6, 0x00FD, 0x0117, 0x0133, 0x0151, 0x0173, 0x0198, 0x01C1, 0x01EE, 0x0220, 0x0256, 0x0292,
    0x02D4, 0x031C, 0x036C, 0x03C3, 0x0424, 0x048E, 0x0502, 0x0583, 0x0610, 0x06AB, 0x0756, 0x0812,
    0x08E0, 0x09C3, 0x0ABD, 0x0BD0, 0x0CFF, 0x0E4C, 0x0FBA, 0x114C, 0x1307, 0x14EE, 0x1706, 0x1954,
    0x1BDC, 0x1EA5, 0x21B6, 0x2515, 0x28CA, 0x2CDF, 0x315B, 0x364B, 0x3BB9, 0x41B2, 0x4844, 0x4F7E,
    0x5771, 0x602F, 0x69CE, 0x7462, 0x7FFF};
constexpr std::array<int, 8> kAdpcmIndexTable = {-1, -1, -1, -1, 2, 4, 6, 8};

// ---- little-endian readers over a bounded span ----------------------------------------------------
[[nodiscard]] bool inRange(std::span<const std::uint8_t> bytes, std::size_t offset,
                           std::size_t count) noexcept {
  return offset <= bytes.size() && count <= bytes.size() - offset;
}
[[nodiscard]] std::uint8_t readU8(std::span<const std::uint8_t> bytes, std::size_t offset) noexcept {
  return bytes[offset];
}
[[nodiscard]] std::uint16_t readU16(std::span<const std::uint8_t> bytes,
                                    std::size_t offset) noexcept {
  return static_cast<std::uint16_t>(bytes[offset] |
                                    (static_cast<std::uint16_t>(bytes[offset + 1]) << 8));
}
[[nodiscard]] std::uint32_t readU32(std::span<const std::uint8_t> bytes,
                                    std::size_t offset) noexcept {
  return static_cast<std::uint32_t>(bytes[offset]) |
         (static_cast<std::uint32_t>(bytes[offset + 1]) << 8) |
         (static_cast<std::uint32_t>(bytes[offset + 2]) << 16) |
         (static_cast<std::uint32_t>(bytes[offset + 3]) << 24);
}
[[nodiscard]] bool hasMagic(std::span<const std::uint8_t> bytes, const char (&magic)[5]) noexcept {
  if (!inRange(bytes, 0, 4)) return false;
  for (std::size_t i = 0; i < 4; ++i) {
    if (bytes[i] != static_cast<std::uint8_t>(magic[i])) return false;
  }
  return true;
}
[[nodiscard]] std::string hexByte(uint64_t value) {
  const char* digits = "0123456789abcdef";
  std::string out = "0x";
  bool started = false;
  for (int shift = 60; shift >= 0; shift -= 4) {
    const auto nibble = static_cast<unsigned>((value >> shift) & 0xF);
    if (nibble != 0 || started || shift == 0) {
      out.push_back(digits[nibble]);
      started = true;
    }
  }
  return out;
}
[[nodiscard]] int clampInt(int value, int low, int high) noexcept {
  return std::min(std::max(value, low), high);
}

// ===================================================================================================
// THE BYTE-LEVEL MODEL (also reachable from a probe that includes this source: `namespace detail`)
// ===================================================================================================
//
// These are deliberately separated from the Sdat-facing API so the SBNK/SWAR/SWAV reading can be tested
// from raw byte spans, which is what the round's verification asks for: the formats are the risk, and a
// test that can only feed them through a container would not be testing them. The namespace is NOT
// anonymous on purpose: a probe under `scratch/nds/bankimpl/` includes this source and calls it directly.
}  // namespace

namespace detail {

// One instrument region, flattened. `waveArchiveSlot` indexes the BANK RECORD's four WAR ids (0..3), which
// is how the DS references a wave archive (GBATEK: "SWAR Number ... see Info Bank -> BANK Info Entry";
// VGMTrans: `sampCollWAList[waNum]`). It is NOT a WAR record id.
struct NdsRegion {
  int waveIndex = -1;       // SWAV index inside the region's wave archive; -1 for PSG forms
  int waveArchiveSlot = -1; // 0..3 inside the bank record's WAR ids; -1 for PSG forms
  int note = 60;            // the Note byte: the region's unity key
  int attack = 127;
  int decay = 127;
  int sustain = 127;
  int release = 127;
  int pan = 64;
  int keyLow = 0;   // the key range this region answers (0..127 for the key-independent forms)
  int keyHigh = 127;
};

struct NdsInstrument {
  int recordIndex = 0;
  int type = 0;
  bool empty = false;        // type 0x00: a record that names nothing
  bool implemented = false;  // false: a type this module refuses by name, or a body it could not read
  std::string error;         // why an implemented-looking record could not be read (empty when fine)
  int duty = -1;             // PSG tone: byte0 & 7, the 8-step duty code
  std::vector<NdsRegion> regions;
};

struct NdsSbnk {
  bool ok = false;
  std::string error;
  std::uint32_t numInstruments = 0;
  std::vector<NdsInstrument> instruments;
};

// One SWAV. The measured fields are kept as read; the derived ones are what the decoder uses.
struct NdsWave {
  bool ok = false;
  std::string error;
  int waveType = 0;
  int loopFlag = 0;
  int rateFieldHz = 0;
  int timer = 0;
  double rateHz = 0.0;
  std::uint32_t loopOffsetWords = 0;
  std::uint32_t soundLengthWords = 0;
  bool alternateLengthForm = false;  // bit 31 of the u32 sound length was set and masked off
  std::uint32_t dataOffset = 0;      // the 4-byte ADPCM header word for IMA
  std::uint32_t payloadOffset = 0;   // first decoded payload byte
  std::uint64_t payloadBytes = 0;
  std::uint64_t sampleCount = 0;
  std::uint64_t loopSample = 0;
  bool looped = false;
};

struct NdsSwar {
  bool ok = false;
  std::string error;
  std::vector<NdsWave> waves;
};

// Parse an SBNK blob. `bytes` is exactly the FAT file body. Total: a malformed bank reports the first
// failed check and an empty instrument table; it never reads out of bounds.
[[nodiscard]] NdsSbnk parseSbnk(std::span<const std::uint8_t> bytes) {
  NdsSbnk out;
  if (!inRange(bytes, 0, 0x3C)) {
    out.error = "SBNK is shorter than its 0x3C-byte header";
    return out;
  }
  if (!hasMagic(bytes, "SBNK")) {
    out.error = "no SBNK magic (the file's first four bytes are not 'SBNK')";
    return out;
  }
  const std::uint32_t sizeField = readU32(bytes, 0x08);
  if (sizeField < 0x3C || sizeField > bytes.size()) {
    out.error = "SBNK size field " + hexByte(sizeField) + " does not fit the file's " +
                std::to_string(bytes.size()) + " bytes";
    return out;
  }
  const std::uint32_t count = readU32(bytes, 0x38);
  if (count > kMaxInstrumentsPerBank) {
    out.error = "SBNK names " + std::to_string(count) + " instruments, above the " +
                std::to_string(kMaxInstrumentsPerBank) + "-instrument bound";
    return out;
  }
  if (!inRange(bytes, 0x3C, 4u * static_cast<std::size_t>(count))) {
    out.error = "SBNK instrument table overruns the file";
    return out;
  }
  out.numInstruments = count;
  out.instruments.resize(count);

  for (std::uint32_t i = 0; i < count; ++i) {
    NdsInstrument& instrument = out.instruments[i];
    instrument.recordIndex = static_cast<int>(i);
    const std::uint32_t raw = readU32(bytes, 0x3C + 4u * static_cast<std::size_t>(i));
    instrument.type = static_cast<int>(raw & 0xFFu);
    const std::size_t offset = static_cast<std::size_t>(raw >> 8);
    const auto fail = [&instrument](std::string message) {
      instrument.implemented = false;
      instrument.regions.clear();
      // The reason travels to the build's diagnostics and the census; the record's type is kept so a
      // report can still name it.
      instrument.error = std::move(message);
      instrument.empty = false;
    };
    if (instrument.type == 0) {
      instrument.empty = true;
      instrument.implemented = true;
      continue;
    }
    if (offset == 0 || offset >= sizeField) {
      fail("record offset is outside the bank");
      continue;
    }
    const auto readRegion = [&](std::size_t at, int keyLow, int keyHigh, bool psg) {
      NdsRegion region;
      if (!inRange(bytes, at, 10)) return false;
      if (!psg) {
        region.waveIndex = static_cast<int>(readU16(bytes, at));
        region.waveArchiveSlot = static_cast<int>(readU16(bytes, at + 2));
      }
      region.note = static_cast<int>(readU8(bytes, at + 4));
      region.attack = static_cast<int>(readU8(bytes, at + 5));
      region.decay = static_cast<int>(readU8(bytes, at + 6));
      region.sustain = static_cast<int>(readU8(bytes, at + 7));
      region.release = static_cast<int>(readU8(bytes, at + 8));
      region.pan = static_cast<int>(readU8(bytes, at + 9));
      region.keyLow = keyLow;
      region.keyHigh = keyHigh;
      instrument.regions.push_back(region);
      return true;
    };
    const auto readTwelveByteRegion = [&](std::size_t at, int keyLow, int keyHigh) {
      if (!inRange(bytes, at, 12)) return false;
      NdsRegion region;
      // +0 is a u16 the corpus always stores as 1 (GBATEK: "Unknown (usually 0001h)"), not a SWAV index.
      region.waveIndex = static_cast<int>(readU16(bytes, at + 2));
      region.waveArchiveSlot = static_cast<int>(readU16(bytes, at + 4));
      region.note = static_cast<int>(readU8(bytes, at + 6));
      region.attack = static_cast<int>(readU8(bytes, at + 7));
      region.decay = static_cast<int>(readU8(bytes, at + 8));
      region.sustain = static_cast<int>(readU8(bytes, at + 9));
      region.release = static_cast<int>(readU8(bytes, at + 10));
      region.pan = static_cast<int>(readU8(bytes, at + 11));
      region.keyLow = keyLow;
      region.keyHigh = keyHigh;
      instrument.regions.push_back(region);
      return true;
    };

    if (instrument.type == 0x02 || instrument.type == 0x03) {
      // PSG tone / noise: the same 10-byte body, byte 0 is the duty for a tone (VGMTrans case 0x02) and
      // meaningless for noise (measured 0 in all 9 corpus noise records).
      instrument.duty = instrument.type == 0x02 ? static_cast<int>(readU8(bytes, offset) & 7u) : -1;
      if (!readRegion(offset, 0, 127, true)) {
        fail("PSG record body is outside the bank");
        continue;
      }
      instrument.implemented = true;
      continue;
    }
    if (instrument.type == 0x10) {
      if (!inRange(bytes, offset, 2)) {
        fail("drum set header is outside the bank");
        continue;
      }
      const int low = static_cast<int>(readU8(bytes, offset));
      const int high = static_cast<int>(readU8(bytes, offset + 1));
      // A kit whose range is inverted is an empty kit rather than a parse failure: the record body is
      // still well-formed and the census counts the instrument, but no key can select a region.
      const int regions = high >= low ? high - low + 1 : 0;
      bool ok = true;
      for (int k = 0; k < regions; ++k) {
        if (!readTwelveByteRegion(offset + 2 + 12u * static_cast<std::size_t>(k), low + k, low + k)) {
          ok = false;
          break;
        }
      }
      if (!ok) {
        fail("drum set region overruns the bank");
        continue;
      }
      instrument.implemented = true;
      continue;
    }
    if (instrument.type == 0x11) {
      if (!inRange(bytes, offset, 8)) {
        fail("key-split range table is outside the bank");
        continue;
      }
      std::array<int, 8> ends{};
      int regions = 0;
      for (int k = 0; k < 8; ++k) {
        ends[static_cast<std::size_t>(k)] = static_cast<int>(readU8(bytes, offset + static_cast<std::size_t>(k)));
        if (regions == k && ends[static_cast<std::size_t>(k)] != 0) ++regions;
      }
      if (regions == 0) {
        fail("key split has no key ranges");
        continue;
      }
      bool ok = true;
      for (int k = 0; k < regions; ++k) {
        const int low = k == 0 ? 0 : ends[static_cast<std::size_t>(k - 1)] + 1;
        const int high = ends[static_cast<std::size_t>(k)];
        // THE CORPUS CONTAINS ONE NON-MONOTONIC END LIST: FF3 bank record 32 has ends
        // [58, 53, 127, 0...], so region 1 (keys 59..53) is empty and region 2 starts at 54, overlapping
        // region 0 from 54..58. VGMTrans builds the same inverted region and the first matching region
        // wins on a key lookup, so the record is kept verbatim: an inverted range is an EMPTY region, not
        // a corrupt record (refusing it would lose the whole instrument and could not invent a better
        // answer).
        if (!readTwelveByteRegion(offset + 8 + 12u * static_cast<std::size_t>(k), low, high)) {
          ok = false;
          break;
        }
      }
      if (!ok) {
        fail("key-split region overruns the bank");
        continue;
      }
      instrument.implemented = true;
      continue;
    }
    if (instrument.type >= 0x01 && instrument.type <= 0x0F) {
      // GBATEK: fRecord < 16 is one 10-byte note/wave definition; VGMTrans only implements 0x01/0x02/0x03
      // but the width is the same. The corpus uses 0x01 exclusively for this family, so the reading is
      // proven on real bytes and the other sub-types are accepted by the documented width.
      if (!readRegion(offset, 0, 127, false)) {
        fail("single-note record body is outside the bank");
        continue;
      }
      instrument.implemented = true;
      continue;
    }
    fail("instrument type " + hexByte(static_cast<uint64_t>(instrument.type)) +
         " is not implemented by this reader");
  }
  out.ok = true;
  return out;
}

// Parse a SWAR blob (`bytes` is exactly the FAT file body). Each wave's capsule size is CHECKED against
// its own PNT/LEN fields, so a wrong reading of the header cannot silently decode a wave.
[[nodiscard]] NdsSwar parseSwar(std::span<const std::uint8_t> bytes) {
  NdsSwar out;
  if (!inRange(bytes, 0, 0x3C)) {
    out.error = "SWAR is shorter than its 0x3C-byte header";
    return out;
  }
  if (!hasMagic(bytes, "SWAR")) {
    out.error = "no SWAR magic";
    return out;
  }
  const std::uint32_t sizeField = readU32(bytes, 0x08);
  if (sizeField < 0x3C || sizeField > bytes.size()) {
    out.error = "SWAR size field " + hexByte(sizeField) + " does not fit the file";
    return out;
  }
  const std::uint32_t count = readU32(bytes, 0x38);
  if (count > kMaxInstrumentsPerBank) {
    out.error = "SWAR names " + std::to_string(count) + " waves, above the bound";
    return out;
  }
  if (!inRange(bytes, 0x3C, 4u * static_cast<std::size_t>(count))) {
    out.error = "SWAR wave table overruns the file";
    return out;
  }
  const std::size_t logicalSize = sizeField;
  out.waves.resize(count);
  for (std::uint32_t i = 0; i < count; ++i) {
    NdsWave& wave = out.waves[i];
    const std::size_t start = readU32(bytes, 0x3C + 4u * static_cast<std::size_t>(i));
    const auto fail = [&wave](std::string message) {
      wave.ok = false;
      wave.error = std::move(message);
    };
    if (!inRange(bytes, start, 0x10) || start + 0x10 > logicalSize) {
      fail("wave offset " + hexByte(start) + " is outside the archive");
      continue;
    }
    wave.waveType = static_cast<int>(readU8(bytes, start));
    wave.loopFlag = static_cast<int>(readU8(bytes, start + 1));
    wave.rateFieldHz = static_cast<int>(readU16(bytes, start + 2));
    wave.timer = static_cast<int>(readU16(bytes, start + 4));
    wave.loopOffsetWords = static_cast<std::uint32_t>(readU16(bytes, start + 6));
    const std::uint32_t lengthWord = readU32(bytes, start + 8);
    // The u32 sound-length field's bit 31 does not occur in these three sets. If it ever does, the low
    // bits are used and the CAPSULE CHECK below has to confirm the reading; a file that fails that check
    // is refused rather than decoded on a guess.
    wave.alternateLengthForm = (lengthWord & 0x80000000u) != 0;
    wave.soundLengthWords = lengthWord & 0x7FFFFFFFu;
    wave.dataOffset = static_cast<std::uint32_t>(start) + 0x0Cu;
    const std::uint64_t regionWords =
        static_cast<std::uint64_t>(wave.loopOffsetWords) + wave.soundLengthWords;
    if (regionWords == 0) {
      fail("wave has a zero-length data region");
      continue;
    }
    // The capsule is the distance to the next wave offset (or the end of the archive). Its measured law
    // is 0x0C + 4*(loopOffset + soundLength) for all three wave types.
    std::size_t capsuleEnd = logicalSize;
    for (std::uint32_t j = i + 1; j < count; ++j) {
      const std::size_t next = readU32(bytes, 0x3C + 4u * static_cast<std::size_t>(j));
      if (next > start && next <= logicalSize) {
        capsuleEnd = next;
        break;
      }
    }
    const std::uint64_t expectedCapsule =
        0x0Cu + 4u * regionWords;
    if (static_cast<std::uint64_t>(capsuleEnd - start) != expectedCapsule) {
      fail("wave capsule is " + hexByte(capsuleEnd - start) + " bytes but its PNT/LEN fields imply " +
           hexByte(expectedCapsule) + " (loopOffset " + std::to_string(wave.loopOffsetWords) +
           ", soundLength " + std::to_string(wave.soundLengthWords) + ")");
      continue;
    }
    if (wave.waveType != 0 && wave.waveType != 1 && wave.waveType != 2) {
      fail("unknown wave type " + std::to_string(wave.waveType) +
           " (0 PCM8, 1 PCM16, 2 IMA-ADPCM are implemented)");
      continue;
    }
    wave.payloadBytes = 4u * regionWords - (wave.waveType == 2 ? 4u : 0u);
    if (wave.waveType == 2) {
      wave.payloadOffset = wave.dataOffset + 4u;
      wave.sampleCount = 1u + 8u * (regionWords - 1u);
      wave.loopSample = 8u * wave.loopOffsetWords - 7u;
    } else if (wave.waveType == 0) {
      wave.payloadOffset = wave.dataOffset;
      wave.sampleCount = 4u * regionWords;
      wave.loopSample = 4u * wave.loopOffsetWords;
    } else {
      wave.payloadOffset = wave.dataOffset;
      wave.sampleCount = 2u * regionWords;
      wave.loopSample = 2u * wave.loopOffsetWords;
    }
    if (!inRange(bytes, wave.payloadOffset, static_cast<std::size_t>(wave.payloadBytes))) {
      fail("wave payload overruns the archive");
      continue;
    }
    // The timer is the hardware rate law (GBATEK SOUNDxTMR: rate = 16,756,991/timer); the stored nominal
    // Hz field is only a fallback for a wave with no timer.
    if (wave.timer > 0) {
      wave.rateHz = 16756991.0 / static_cast<double>(wave.timer);
    } else if (wave.rateFieldHz > 0) {
      wave.rateHz = static_cast<double>(wave.rateFieldHz);
    }
    if (!(wave.rateHz > 0.0)) {
      fail("wave has no usable rate (timer 0 and nominal Hz field 0)");
      continue;
    }
    const bool loopFlagSet = wave.loopFlag != 0;
    if (loopFlagSet) {
      if (wave.loopSample >= wave.sampleCount) {
        fail("loop start " + std::to_string(wave.loopSample) + " is past the wave's " +
             std::to_string(wave.sampleCount) + " samples");
        continue;
      }
      wave.looped = true;
    }
    wave.ok = true;
  }
  out.ok = true;
  return out;
}

// Decode one SWAV to signed 16-bit PCM at the wave's own rate. Total: a wave whose fields disagree with
// its byte range produces an empty vector and an error string, never a partial read.
[[nodiscard]] std::vector<std::int16_t> decodeWave(std::span<const std::uint8_t> swarBytes,
                                                   const NdsWave& wave, std::string* error = nullptr) {
  std::vector<std::int16_t> pcm;
  const auto fail = [error](std::string message) {
    if (error != nullptr) *error = std::move(message);
    return std::vector<std::int16_t>{};
  };
  if (!wave.ok) return fail(wave.error.empty() ? "wave is not readable" : wave.error);
  if (wave.sampleCount == 0 || wave.sampleCount > 64u * 1024u * 1024u) {
    return fail("wave sample count is not decodable");
  }
  if (!inRange(swarBytes, wave.payloadOffset, static_cast<std::size_t>(wave.payloadBytes))) {
    return fail("wave payload is outside the archive");
  }
  const auto payload = swarBytes.subspan(wave.payloadOffset,
                                         static_cast<std::size_t>(wave.payloadBytes));
  pcm.reserve(static_cast<std::size_t>(wave.sampleCount));

  if (wave.waveType == 2) {
    // The DS/Nintendo IMA variant, verbatim from VGMTrans NDSSamp::decodeImaAdpcm / process_nibble
    // (itself nocash's description): a 32-bit header word holds the initial PCM16 and a 7-bit table
    // index; each payload byte is two nibbles, LOW FIRST; the difference is computed with shifts and
    // clamped to +/-0x7FFF (the DS does NOT reach -0x8000 through this path).
    if (wave.payloadOffset < 4 || !inRange(swarBytes, wave.payloadOffset - 4, 4)) {
      return fail("IMA wave has no ADPCM header word");
    }
    const std::uint32_t header = readU32(swarBytes, wave.payloadOffset - 4);
    std::int32_t sample = static_cast<std::int16_t>(header & 0xFFFFu);
    int index = static_cast<int>((header >> 16) & 0x7Fu);
    if (index > 88) index = 88;
    pcm.push_back(static_cast<std::int16_t>(sample));
    for (const std::uint8_t byte : payload) {
      for (const int nibble : {static_cast<int>(byte & 0x0F), static_cast<int>((byte >> 4) & 0x0F)}) {
        const std::int32_t step = kAdpcmTable[static_cast<std::size_t>(index)];
        std::int32_t diff = step >> 3;
        if ((nibble & 1) != 0) diff += step >> 2;
        if ((nibble & 2) != 0) diff += step >> 1;
        if ((nibble & 4) != 0) diff += step;
        if ((nibble & 8) != 0) {
          sample -= diff;
          if (sample < -0x7FFF) sample = -0x7FFF;
        } else {
          sample += diff;
          if (sample > 0x7FFF) sample = 0x7FFF;
        }
        index += kAdpcmIndexTable[static_cast<std::size_t>(nibble & 7)];
        index = clampInt(index, 0, 88);
        pcm.push_back(static_cast<std::int16_t>(sample));
        if (pcm.size() >= wave.sampleCount) break;
      }
      if (pcm.size() >= wave.sampleCount) break;
    }
  } else if (wave.waveType == 0) {
    // PCM8 is signed 8-bit; scale to the 16-bit domain by 256 so a full-scale byte is full-scale PCM.
    pcm.reserve(payload.size());
    for (const std::uint8_t byte : payload) {
      pcm.push_back(static_cast<std::int16_t>(static_cast<std::int16_t>(byte) * 256));
    }
  } else {
    // PCM16 is signed 16-bit little-endian.
    if (payload.size() % 2 != 0) return fail("PCM16 wave has an odd payload length");
    pcm.reserve(payload.size() / 2);
    for (std::size_t at = 0; at + 1 < payload.size(); at += 2) {
      pcm.push_back(static_cast<std::int16_t>(
          static_cast<std::uint16_t>(payload[at]) |
          (static_cast<std::uint16_t>(payload[at + 1]) << 8)));
    }
  }
  if (pcm.size() != static_cast<std::size_t>(wave.sampleCount)) {
    return fail("decoded " + std::to_string(pcm.size()) + " samples, expected " +
                std::to_string(wave.sampleCount));
  }
  if (wave.looped && wave.loopSample >= pcm.size()) {
    return fail("loop start is past the decoded wave");
  }
  return pcm;
}

// The region that answers `key`, or null. A key-independent (single-note) instrument answers every key;
// the drum and key-split forms are ranges over the key byte.
[[nodiscard]] const NdsRegion* regionForKey(const NdsInstrument& instrument, int key) noexcept {
  if (instrument.regions.empty()) return nullptr;
  if (instrument.type != 0x10 && instrument.type != 0x11) return &instrument.regions.front();
  for (const NdsRegion& region : instrument.regions) {
    // An inverted range (the FF3 bank-32 case) answers no key; a later region still can, in record order.
    if (region.keyLow > region.keyHigh) continue;
    if (key >= region.keyLow && key <= region.keyHigh) return &region;
  }
  return nullptr;
}

// The SBNK record's key range, for diagnostics ("key 200 outside the kit's 24..52").
[[nodiscard]] std::string keyRangeText(const NdsInstrument& instrument) {
  if (instrument.regions.empty()) return "no keys";
  int low = 127;
  int high = 0;
  for (const NdsRegion& region : instrument.regions) {
    low = std::min(low, region.keyLow);
    high = std::max(high, region.keyHigh);
  }
  return std::to_string(low) + ".." + std::to_string(high);
}

}  // namespace detail

// ===================================================================================================
// THE ADSR CONVERSION (one law, shared with nds_import.cpp's sequence-command conversion)
// ===================================================================================================
//
// The fields are converted BY MEASURED TIME through `akseq/codec/nds/nds_envelope.h`, which holds the
// NitroSDK's own envelope step law (read from the driver source in pret/pokediamond and the tables in the
// 2SF host ARM7 image) and this project's measured PS1 segment times. The nitty-gritty:
//
//   attack   exponential on both sides; the DS byte 127 is ONE step (5.2 ms), not an instant, and the
//            conversion picks the PS1 rate whose measured exponential attack time is closest;
//   decay    DS decay rate and sustain level are one PAIR: the PS1 decay time depends on the level it
//            stops at. A DS decay slower than the PS1's slowest field is the DS "hold" case (decay byte 0
//            is 0.2% per second) and is mapped to a HOLD at full level, which is what the DS sounds like;
//   sustain  a LEVEL, and its amplitude is the SQUARE of the level (the SDK's DecibelSquareTable), so the
//            PS1 nibble is chosen by amplitude, not by linear interpolation of the byte;
//   release  the `CalcDecayCoeff` piecewise law, by time: DS 110 is 1.0 s of tail and became a 5 ms click
//            under the old linear map (the user's "the release cuts a bit sharp" report).
//
// The eight model fields: [0] attack rate, [1] decay field, [2] sustain level, [3] sustain rate, [4]
// release shift, [5] attack mode, [6] sustain mode, [7] release mode; see `adsrFromFields`.
[[nodiscard]] std::array<std::uint8_t, 8> dsEnvelopeFields(const detail::NdsRegion& region) {
  std::array<std::uint8_t, 8> fields{};
  fields[0] = static_cast<std::uint8_t>(codec::nds::psxAttackRate(region.attack));
  const codec::nds::DecaySustain decay = codec::nds::decaySustain(region.decay, region.sustain);
  fields[1] = static_cast<std::uint8_t>(decay.decayField);
  fields[2] = static_cast<std::uint8_t>(decay.sustainLevel);
  // No sustain rate exists on the DS: the decay phase runs to the level and the level is held, so the
  // PSX sustain segment is a HOLD (rate 0x7F never ticks; mode bits clear).
  fields[3] = 0x7F;
  fields[4] = static_cast<std::uint8_t>(codec::nds::psxReleaseShift(region.release));
  fields[5] = 0x04;  // attack mode: exponential (the DS attack is exponential)
  fields[6] = 0x00;  // sustain mode: hold (neither exponential nor decreasing)
  fields[7] = 0x04;  // release mode: exponential
  return fields;
}

// ===================================================================================================
// THE TRANSCODE PIPELINE
// ===================================================================================================
namespace {

// THE EXACT LOOP GRID. A PSX repeat address is a 28-sample block and the SPU repeats between it and the
// sample's end, so two things must hold for a looped wave or the wrap is audible:
//
//   * the loop's LENGTH is a whole number of 28-sample blocks, AND a whole number of SOURCE body periods.
//     If it is not, the pitch is folded into `fineTuneCents` (the old law: median ~0.8, max 43 cents) and
//     the wrap lands out of phase once per loop - the "clicking" the loop_alignment.h header describes;
//   * the loop's TAIL must be material, not the encoder's zero padding. `encodeSpuAdpcm` zero-pads the
//     final block, and an NDS IMA wave's geometry (its total is 1 mod 8 samples: the predictor word
//     counts) means that padding is NEVER empty - 3..27 zeros played inside the loop on every wrap,
//     "falling off the value" in the SNES round's words.
//
// Both hold by construction when the storage rate is R = sourceRate * 28k / (n*B) for integers k >= 1 and
// n >= 1 (B = the source loop body): the stored loop is then exactly n whole body copies, 28k output
// samples in total, and the resampler pads with the loop's own continuation rather than silence. The
// rounding the grid cannot absorb lands in the ATTACK region before the loop, never inside the loop: with
// T_ext = T + (n-1)*B, outputLength = ceil(T_ext * rho) = rho*S + 28k exactly, so the loop start is
// L = pad28(ceil(rho*S)) and the seam's only residual is the phase error L - rho*S in [0, 28) output
// samples - a start the OLD law also had (its round() snapped by up to 14), but which the search below
// now minimises over the k window.
//
// THE NDS GEOMETRY MAKES A NATIVE-RATE SOLUTION IMPOSSIBLE, which is why the rate is solved rather than
// kept: the loop start is 8*PNT - 7 (odd) and the body is a multiple of 8, so no whole number of body
// copies ever lands on the 28 grid at rho = 1 (28 | n*B needs 7 | n*LEN; even then the odd loop start
// cannot be a block). The nearest in-band rho is |28k/(nB) - 1| <= 14/(nB) - under half a percent for the
// corpus's median ~11k-sample bodies - and a sinc resample of that size is transparent; the pitch is
// preserved exactly by the storage-rate fold (`rateTuningShift`), not by the old cents correction.
//
// WHY n > 1 EXISTS: a body too short for any k at n = 1 (28k/B overshoots the band) repeats the body
// first - 28k/(nB) comes into band from n = 2..8. n > 1 is otherwise REFUSED BY THE BYTE LEASH below:
// the k window already offers ~33 seam candidates at every n, so extra copies refine little and cost
// (n-1) whole bodies; only a body whose own bytes are small may spend them.
struct LoopGridPlan {
  bool solved = false;
  int copies = 1;                // n: whole body copies stored (1 = the source's own loop)
  int loopBlocks = 0;            // k: the WHOLE stored loop's length in 28-sample blocks (28k samples)
  double storageRateHz = 0.0;    // sourceRateHz * 28k / (n*B); the articulation is tuned for this
  double ratio = 1.0;            // storageRateHz / sourceRateHz, == 28k / (n*B) exactly
  std::size_t loopStartOut = 0;  // the planned loop start in output samples (a multiple of 28)
  std::size_t outputSamples = 0; // the planned total, in output samples (a multiple of 28)
  std::size_t startShiftSource = 0;  // q*p: the whole-period start shift the period menu chose
  double seamPhaseSamples = 0.0; // the wrap's residual phase in SOURCE samples mod the period (report)
  std::size_t bytes = 0;         // planned PSX-ADPCM bytes (one block of slack included, see below)
};

constexpr int kLoopKWindow = 16;       // k candidates each side of the target: the seam-phase search
constexpr int kLoopMaxCopies = 8;      // n cap: enough for an 8-sample body (8*8 = 64 -> k=2)
constexpr double kLoopBandMin = 0.70;  // the storage-rate band, RELATIVE TO THE TARGET: outside it the
constexpr double kLoopBandMax = 1.40;  // bandwidth or byte cost is worse than the defect it fixes
constexpr double kLoopByteLeashX = 1.5;      // n > 1 may cost this multiple of the smallest n's bytes ...
constexpr std::size_t kLoopByteLeashFlat = 2048;  // ... plus this many flat bytes (a small body's licence)
constexpr std::size_t kLoopPeriodWindow = 16384;  // how much of the body the period measurement reads
constexpr std::size_t kLoopPeriodMenuMax = 16;    // whole-period starts the menu offers per candidate

[[nodiscard]] LoopGridPlan solveLoopGrid(std::size_t sourceTotal, std::size_t sourceLoop,
                                         double sourceRateHz, double rateTargetHz,
                                         std::size_t periodSource) {
  LoopGridPlan plan;
  if (sourceLoop >= sourceTotal || !(sourceRateHz > 0.0) || !(rateTargetHz > 0.0)) return plan;
  const std::size_t body = sourceTotal - sourceLoop;  // B
  if (body == 0) return plan;
  const double target = rateTargetHz / sourceRateHz;
  const double bandMin = target * kLoopBandMin;
  const double bandMax = target * kLoopBandMax;
  // THE PERIOD MENU. The loop may start at S + q*p for any whole period p of the body - the sustained
  // material is phase-shifted, which is inaudible, and the extra freedom is what breaks the bad luck
  // below. Without it the k window alone can freeze: the residues pad28(ceil(rho*S)) - rho*S step by
  // 28S/B mod 28 as k moves, and when that step is near-commensurate with 28 (measured on the corpus:
  // 28*6385/19176 mod 28 = 9.32, three steps of which is 27.96) every candidate sits in one of three
  // clusters and the best seam is a third of a block however wide the window. With the menu, q moves the
  // start by whole periods and the residues re-scatter.
  const std::size_t periodsPerBody = periodSource > 0 ? body / periodSource : 1;
  const std::size_t menuMax =
      periodSource > 0 ? std::min(periodsPerBody, kLoopPeriodMenuMax) : 0;

  // Integer-exact loop-start arithmetic: rho*S' = (28k*S')/(nB), so q/r are exact and ceil never rounds a
  // whole number up. pad28(ceil(rho*S')) - rho*S' is the seam phase delta, in output samples.
  const auto startBlockOf = [&](std::int64_t k, std::int64_t n, std::int64_t startShifted) {
    const std::int64_t denom = n * static_cast<std::int64_t>(body);
    const std::int64_t scaled = k * startShifted * 28;
    const std::int64_t q = scaled / denom;
    const std::int64_t r = scaled % denom;
    const std::int64_t ceiled = q + (r > 0 ? 1 : 0);
    const std::int64_t blocks = (ceiled + 27) / 28;  // pad28(ceil(rho*S')) / 28
    return std::pair<std::int64_t, std::int64_t>{blocks, blocks * 28 * denom - scaled};
    // first: the loop start in BLOCKS; second: (L - rho*S') * (nB), exact
  };

  struct Candidate {
    int n = 1;
    std::int64_t k = 1;
    std::size_t startShift = 0;  // q*p: the whole-period start shift the menu chose
    double seam = 0.0;           // the wrap's phase error, in OUTPUT samples (menu-scored, see below)
    double drift = 0.0;
    std::uint64_t bytes = 0;
  };
  std::vector<Candidate> candidates;
  std::size_t smallestN = kLoopMaxCopies + 1;
  std::uint64_t smallestNBytes = ~0ull;
  for (std::int64_t n = 1; n <= kLoopMaxCopies; ++n) {
    const double nb = static_cast<double>(n) * static_cast<double>(body);
    const std::int64_t kNom =
        std::max<std::int64_t>(1, static_cast<std::int64_t>(std::llround(target * nb / 28.0)));
    for (std::int64_t k = std::max<std::int64_t>(1, kNom - kLoopKWindow);
         k <= kNom + kLoopKWindow; ++k) {
      const double ratio = 28.0 * static_cast<double>(k) / nb;
      if (ratio < bandMin || ratio > bandMax) continue;
      // Keep the solved rate near the caller's target: the ARAM budget is planned at the target, and a
      // drift bigger than the k grid's own granularity would silently unbalance it.
      const double granularity = 28.0 / nb;
      if (std::fabs(ratio - target) > 17.0 * granularity) continue;
      for (std::size_t menu = 0; menu <= menuMax; ++menu) {
        const std::int64_t startShifted = static_cast<std::int64_t>(sourceLoop) +
                                          static_cast<std::int64_t>(menu) *
                                              static_cast<std::int64_t>(periodSource);
        const auto [startBlocks, seamScaled] = startBlockOf(k, n, startShifted);
        if (startBlocks < 1) continue;  // no attack left: the loop would eat the whole sample
        const double seamOut =
            static_cast<double>(seamScaled) / nb;  // L - rho*S', in output samples, in [0, 28)
        // SCORE IN SOURCE SAMPLES MODULO THE PERIOD, which is what the ear hears: an error of exactly p
        // (or 2p, ...) is a whole period off and wraps seamlessly. With no measured period the output
        // sample error stands in for it.
        double seam = seamOut / ratio;
        if (periodSource > 0) {
          const double f = std::fmod(seam, static_cast<double>(periodSource));
          seam = std::min(f, static_cast<double>(periodSource) - f);
        }
        const std::uint64_t bytes =
            static_cast<std::uint64_t>(startBlocks + k) * kBlockBytes;  // pad28(ceil(rho*T_ext)) = L + 28k
        candidates.push_back({static_cast<int>(n), k, menu * periodSource, seam,
                              std::fabs(ratio - target), bytes});
        if (static_cast<std::size_t>(n) < smallestN) {
          smallestN = static_cast<std::size_t>(n);
          smallestNBytes = bytes;
          for (Candidate& seen : candidates) {
            if (seen.n == static_cast<int>(n)) smallestNBytes = std::min(smallestNBytes, seen.bytes);
          }
        }
        if (menuMax == 0) break;
      }
    }
  }
  // THE BYTE LEASH: candidates may spend at most smallestN's cheapest bytes x 1.5 + 2 KiB on refining
  // the seam with extra copies, so a long body never trades kilobytes for a phase residual while a tiny
  // body (a 56-sample wavetable loop) still may.
  const std::uint64_t leash = smallestNBytes == ~0ull
                                  ? ~0ull
                                  : static_cast<std::uint64_t>(
                                        static_cast<double>(smallestNBytes) * kLoopByteLeashX) +
                                        kLoopByteLeashFlat;
  double bestSeam = 1e30;
  double bestDrift = 1e30;
  std::uint64_t bestBytes = ~0ull;
  int bestN = kLoopMaxCopies + 1;
  std::int64_t bestK = 0;
  std::size_t bestShift = 0;
  std::int64_t bestStartBlocks = 0;
  for (const Candidate& candidate : candidates) {
    if (candidate.bytes > leash) continue;
    if (candidate.seam < bestSeam - 1e-9 ||
        (std::fabs(candidate.seam - bestSeam) <= 1e-9 &&
         (candidate.drift < bestDrift - 1e-12 ||
          (std::fabs(candidate.drift - bestDrift) <= 1e-12 &&
           (candidate.bytes < bestBytes ||
            (candidate.bytes == bestBytes && candidate.n < bestN)))))) {
      bestSeam = candidate.seam;
      bestDrift = candidate.drift;
      bestBytes = candidate.bytes;
      bestN = candidate.n;
      bestK = candidate.k;
      bestShift = candidate.startShift;
      bestStartBlocks = startBlockOf(candidate.k, candidate.n,
                                     static_cast<std::int64_t>(sourceLoop) +
                                         static_cast<std::int64_t>(candidate.startShift))
                           .first;
    }
  }
  if (bestN <= kLoopMaxCopies) {
    const double nb = static_cast<double>(bestN) * static_cast<double>(body);
    plan.solved = true;
    plan.copies = bestN;
    plan.loopBlocks = static_cast<int>(bestK);
    plan.ratio = 28.0 * static_cast<double>(bestK) / nb;
    plan.storageRateHz = sourceRateHz * plan.ratio;
    plan.loopStartOut = static_cast<std::size_t>(bestStartBlocks * 28);
    plan.outputSamples = static_cast<std::size_t>(bestStartBlocks + bestK) * kBlockSamples;
    plan.seamPhaseSamples = bestSeam;
    plan.startShiftSource = bestShift;
    // ONE BLOCK OF SLACK on the planned bytes: `resamplePcm`'s double ceil can round an exactly-whole
    // output length up by one sample where the integer-exact model says it is aligned, so the honest
    // ARAM accounting keeps a block in hand rather than trusting the last ulp.
    plan.bytes = static_cast<std::size_t>(bestBytes + kBlockBytes);
  }
  return plan;
}

// One transcoded sample, in the form the articulation and the report need.
struct EncodedRow {
  bool ok = false;
  std::string error;
  std::vector<std::uint8_t> blocks;
  std::size_t loopBlock = 0;
  bool looped = false;
  int loopRepeats = 1;
  int loopPitchCorrectionCents = 0;
  int sourceSeamStep = 0;   // |pcm[loop] - pcm[end-1]|: the wrap the DS itself plays (report/audit)
  int bodyMedianStep = 0;   // the source body's median sample step, the seam yardstick's denominator
  double snrDb = 100.0;
  std::uint32_t sourcePcmSamples = 0;
  int encodedRateHz = chip::spu::kSpuNativeRate;
  int unityKey = 60;
  int fineTuneCents = 0;
};

// Measure the encoder's round trip: decode the produced blocks back and compare with the PCM that went
// in (the same measurement and 100-dB silence convention as the FF4/FF5/FF6 builders).
[[nodiscard]] double measureSnr(std::span<const std::uint8_t> blocks,
                                std::span<const std::int16_t> reference) {
  const std::vector<std::int16_t> roundTrip = play::decodeSpuAdpcm(blocks);
  const std::size_t count = std::min(reference.size(), roundTrip.size());
  double signal = 0.0;
  double noise = 0.0;
  for (std::size_t i = 0; i < count; ++i) {
    const double x = static_cast<double>(reference[i]);
    const double e = static_cast<double>(roundTrip[i]) - x;
    signal += x * x;
    noise += e * e;
  }
  if (!(noise > 0.0)) return 100.0;                 // exact round trip (silence included)
  if (!(signal > 0.0)) return -100.0;               // non-silent error from a silent input: worst case
  return 10.0 * std::log10(signal / noise);
}

// Decode/transcode one source into PSX ADPCM.
//
// `pcm` is the decoded PCM at `sourceRateHz`. `sourceLoop` is the loop start in those samples (ignored
// for a one-shot). `nativeKey` is the region's Note byte, the key at which the wave plays at sourceRate.
// `storageRateTargetHz` is the rate POLICY the bytes are wanted at (the DS's own rate by default, the
// SPU's 44100 Hz under `resampleTo44100`, or a fraction of the native rate when the ARAM window forces
// it): for a looped source the EXACT-GRID SOLVER picks the storage rate nearest that target which puts
// the loop on the PSX block grid with whole body copies (`solveLoopGrid` above), so the loop's length is
// exact in time, its tail is the loop's own continuation rather than encoder zeros, and the pitch fold
// is zero. `periodSource` is the loop body's measured waveform period (0 when aperiodic): the solver's
// period menu may start the stored loop whole periods later than the source's own loop point - the same
// sustained material, phase-shifted inaudibly - to land the wrap's phase on the block grid.
// A one-shot is stored at the target rate itself.
[[nodiscard]] EncodedRow encodeSource(const std::vector<std::int16_t>& pcm, double sourceRateHz,
                                      std::size_t sourceLoop, bool looped, int nativeKey,
                                      double storageRateTargetHz, std::size_t periodSource) {
  EncodedRow out;
  if (pcm.empty()) {
    out.error = "the source decoded to no PCM";
    return out;
  }
  if (!(sourceRateHz > 0.0) || !(storageRateTargetHz > 0.0)) {
    out.error = "the source has no usable rate";
    return out;
  }
  if (looped && sourceLoop >= pcm.size()) {
    out.error = "loop start " + std::to_string(sourceLoop) + " is past the " +
                std::to_string(pcm.size()) + "-sample source";
    return out;
  }

  const LoopGridPlan grid =
      looped ? solveLoopGrid(pcm.size(), sourceLoop, sourceRateHz, storageRateTargetHz, periodSource)
             : LoopGridPlan{};
  if (looped && !grid.solved) {
    // No in-band grid solution (a body so short that even 8 copies cannot reach the band, at a target
    // rate the band excludes). Refuse rather than ship a loop that clicks: the corpus has none.
    out.error = "no exact-grid storage rate in [" +
                std::to_string(static_cast<int>(kLoopBandMin * 100)) + "%..+" +
                std::to_string(static_cast<int>(kLoopBandMax * 100)) + "% of the target rate for a " +
                std::to_string(pcm.size() - sourceLoop) + "-sample loop body at target rate " +
                std::to_string(static_cast<int>(storageRateTargetHz)) + " Hz";
    return out;
  }

  // 1. Build the stored material: the attack up to the (possibly period-shifted) loop start, then n
  //    whole body copies TILED with the shift - the stored loop replays the DS's own looping of the
  //    body, phase-shifted by whole periods, so the wrap seam is the source's own seam plus only the
  //    block-grid residue the solver minimised. A one-copy unshifted plan is the source itself.
  const std::size_t body = looped ? pcm.size() - sourceLoop : 0;
  const std::size_t storeLoop = looped ? sourceLoop + grid.startShiftSource : 0;
  std::vector<std::int16_t> extended;
  std::span<const std::int16_t> encodePcm(pcm);
  out.sourcePcmSamples = static_cast<std::uint32_t>(pcm.size());
  out.loopRepeats = grid.solved ? grid.copies : 1;
  if (looped && (grid.copies > 1 || grid.startShiftSource > 0)) {
    extended.assign(pcm.begin(), pcm.begin() + static_cast<std::ptrdiff_t>(storeLoop));
    const std::size_t loopSamples = body * static_cast<std::size_t>(grid.copies);
    extended.reserve(storeLoop + loopSamples);
    for (std::size_t i = 0; i < loopSamples; ++i) {
      const std::size_t phase = (grid.startShiftSource + i) % body;
      extended.push_back(pcm[sourceLoop + phase]);
    }
    encodePcm = extended;
  }

  // 2. Resample to the storage rate. `resamplePcm`'s reads wrap inside the loop and its tail padding is
  //    the loop's own continuation, never silence - that is what keeps the encoded loop's tail material.
  //    A one-shot at its own rate skips the filter (the encoder's zero pad sits after the end, where
  //    silence is what the release plays anyway).
  const double storageRateHz = grid.solved ? grid.storageRateHz : storageRateTargetHz;
  const double ratio = storageRateHz / sourceRateHz;
  const bool needsResample = std::fabs(ratio - 1.0) > 1e-9;
  std::vector<std::int16_t> resampled;
  std::span<const std::int16_t> encodedInput;
  if (needsResample || grid.solved) {
    resampled = play::resamplePcm(encodePcm, sourceRateHz, storageRateHz,
                                  looped ? static_cast<std::int64_t>(storeLoop) : -1, looped);
    if (resampled.empty()) {
      out.error = "the resampler produced no output";
      return out;
    }
    encodedInput = resampled;
  } else {
    resampled.assign(encodePcm.begin(), encodePcm.end());
    encodedInput = resampled;
  }
  out.encodedRateHz = static_cast<int>(std::lround(storageRateHz));

  // 3. The loop start: the solver's geometry puts it at `outputSamples - 28*k` (the WHOLE stored loop is
  //    28k samples - n copies of the body at ratio 28k/(nB)); take it from the ACTUAL resampled length
  //    (whose double ceil can differ from the integer-exact model by one block) and verify it is the
  //    planned block, on the grid, and not into the attack by more than the model says.
  const std::size_t paddedTotalSamples = resampled.size();  // resamplePcm pads to a whole block
  std::size_t loopBlock = 0;
  std::size_t actualBody = 0;
  double idealBody = 0.0;
  if (looped) {
    const std::size_t loopSamples = static_cast<std::size_t>(grid.loopBlocks) * kBlockSamples;
    if (paddedTotalSamples < loopSamples + kBlockSamples) {
      out.error = "the encoded input is shorter than its planned loop";
      return out;
    }
    const std::size_t loopStart = paddedTotalSamples - loopSamples;
    if (loopStart % kBlockSamples != 0 || loopStart + kBlockSamples > paddedTotalSamples) {
      out.error = "the resampler left the loop start off the block grid";
      return out;
    }
    if (loopStart > grid.loopStartOut + kBlockSamples) {
      out.error = "the resampler's output is " + std::to_string(loopStart - grid.loopStartOut) +
                  " samples longer than the exact-grid plan";
      return out;
    }
    loopBlock = loopStart / kBlockSamples;
    actualBody = paddedTotalSamples - loopStart;
    idealBody = static_cast<double>(body) * ratio * static_cast<double>(grid.copies);
  }

  const play::AdpcmStream encoded = play::encodeSpuAdpcm(
      encodedInput, looped ? static_cast<std::int64_t>(loopBlock * kBlockSamples) : -1);
  if (encoded.blocks.empty()) {
    out.error = "the PSX encoder produced no blocks";
    return out;
  }
  if (looped && encoded.loopBlock != loopBlock) {
    // The encoder moved the loop point: the articulation's loop address and the data's Loop-Start flag
    // would disagree, so this is refused rather than shipped.
    out.error = "the encoder put the loop start on block " + std::to_string(encoded.loopBlock) +
                " instead of the planned block " + std::to_string(loopBlock);
    return out;
  }

  out.ok = true;
  out.blocks = encoded.blocks;
  out.looped = looped;
  out.loopBlock = loopBlock;

  // 4. The residual loop-length error, folded into `fineTuneCents`. On the exact grid this is zero by
  //    construction (the loop is n whole body copies); the formula stays so a future plan shape that is
  //    not exact would report its pitch consequence instead of hiding it. The SOURCE's own wrap step and
  //    the body's median step are recorded beside it: a DS loop of an evolving texture wraps with a step
  //    many times the body's median, and the transcode must not be blamed (nor graded) against a
  //    yardstick the source itself fails - the audit compares the two.
  if (looped) {
    if (idealBody > 0.0) {
      const double cents = 1200.0 * std::log2(idealBody / static_cast<double>(actualBody));
      out.loopPitchCorrectionCents = -static_cast<int>(std::llround(cents));
    }
    out.sourceSeamStep = std::abs(static_cast<int>(pcm[sourceLoop]) -
                                  static_cast<int>(pcm[pcm.size() - 1]));
    std::vector<int> steps;
    steps.reserve(pcm.size() - sourceLoop - 1);
    for (std::size_t i = sourceLoop; i + 1 < pcm.size(); ++i) {
      steps.push_back(std::abs(static_cast<int>(pcm[i + 1]) - static_cast<int>(pcm[i])));
    }
    if (!steps.empty()) {
      std::nth_element(steps.begin(), steps.begin() + static_cast<std::ptrdiff_t>(steps.size() / 2),
                       steps.end());
      out.bodyMedianStep = steps[steps.size() / 2];
    }
  }

  // 5. THE STORAGE-RATE FOLD, for every rate the bytes are not stored at 44100 Hz: a row stored at S
  //    sounds 12*log2(S/44100) semitones away from where the SPU's 44100-Hz pitch register puts it, so the
  //    whole semitones move `unityKey` and the remainder joins `fineTuneCents`. This one law covers the
  //    native DS rate, the uniform 44.1 kHz option and the ARAM downshift (S = f*R) - the note's pitch is
  //    preserved in all three and only the stored bandwidth differs.
  const play::RateTuningShift shift = play::rateTuningShift(storageRateHz);
  out.unityKey = nativeKey - shift.semitones;
  out.fineTuneCents = shift.cents + out.loopPitchCorrectionCents;

  // 6. The encoder round trip, measured through the real decoder. The native path's input is padded with
  //    zeros exactly as `encodeSpuAdpcm` pads its target, so the reference is the encoder's own input.
  std::vector<std::int16_t> paddedInput(encodedInput.begin(), encodedInput.end());
  paddedInput.resize(encoded.codedSamples, 0);
  out.snrDb = measureSnr(out.blocks, paddedInput);
  return out;
}

}  // namespace

// ===================================================================================================
// THE PSG GENERATORS (in `detail` so a probe can test the exact LFSR / Fourier output)
// ===================================================================================================
//
// A band-limited pulse at `frequencyHz`, `samples` long: the Fourier series of the 8-step DS duty
// waveform, with `dutyCode` 0..7 mapping to 12.5%..87.5% high (code 7 is the 0% row: a constant low, as
// VGMTrans's case 7 generates). The amplitude is full scale; the DC term is kept (VGMTrans keeps it too)
// so the waveform is the hardware's rectangle, not a centred approximation.
namespace detail {
[[nodiscard]] std::vector<std::int16_t> synthPulse(int dutyCode, double frequencyHz,
                                                   std::size_t samples) {
  std::vector<std::int16_t> pcm;
  if (samples == 0 || !(frequencyHz > 0.0)) return pcm;
  const int code = clampInt(dutyCode, 0, 7);
  const double duty = code == 7 ? 0.0 : (static_cast<double>(code) + 1.0) / 8.0;
  const double period = kSpuRate / frequencyHz;  // samples per cycle
  const int harmonics = clampInt(static_cast<int>(std::floor(period / 2.0)), 1, 512);
  const double dc = 2.0 * duty - 1.0;
  pcm.reserve(samples);
  for (std::size_t i = 0; i < samples; ++i) {
    double value = dc;
    for (int h = 1; h <= harmonics; ++h) {
      const double amplitude = 4.0 * std::sin(static_cast<double>(h) * duty * 3.14159265358979323846) /
                               (static_cast<double>(h) * 3.14159265358979323846);
      value += amplitude *
               std::cos(2.0 * 3.14159265358979323846 * static_cast<double>(h) *
                        static_cast<double>(i) / period);
    }
    const double scaled = std::round(value * 32767.0);
    pcm.push_back(static_cast<std::int16_t>(
        clampInt(static_cast<int>(std::lround(scaled)), -32768, 32767)));
  }
  return pcm;
}

// The DS 15-bit LFSR (nocash/VGMTrans): value = 0x7FFF; carry = value & 1; value >>= 1; if carry the
// output is -0x7FFF and value ^= 0x6000, else +0x7FFF. `clockHz` is the rate the LFSR is clocked at; the
// function produces 44100-Hz samples of that generator (a held-sample downsample when the clock is below
// 44100, a point-sampled alias when above - which is what the DS mixer does with it). `seed` chooses the
// initial state (0 or 0x7FFF reproduces VGMTrans's own sequence exactly), so the output is deterministic.
[[nodiscard]] std::vector<std::int16_t> synthNoise(double clockHz, std::size_t samples,
                                                   std::uint32_t seed) {
  std::vector<std::int16_t> pcm;
  if (samples == 0 || !(clockHz > 0.0)) return pcm;
  int value = static_cast<int>(seed & 0x7FFFu);
  if (value == 0) value = 0x7FFF;
  pcm.reserve(samples);
  pcm.push_back(static_cast<std::int16_t>(value));
  double owed = 0.0;
  const double clocksPerSample = clockHz / kSpuRate;
  int output = static_cast<std::int16_t>(value);
  for (std::size_t i = 1; i < samples; ++i) {
    owed += clocksPerSample;
    while (owed >= 1.0) {
      const bool carry = (value & 1) != 0;
      value >>= 1;
      if (carry) {
        output = -0x7FFF;
        value ^= 0x6000;
      } else {
        output = 0x7FFF;
      }
      owed -= 1.0;
    }
    pcm.push_back(static_cast<std::int16_t>(output));
  }
  return pcm;
}

}  // namespace detail

// ===================================================================================================
// THE PUBLIC PSG SYNTHESISERS (exposed for the tests that assert their shape)
// ===================================================================================================
std::vector<std::int16_t> synthesiseNdsPsgTone(int duty, double frequencyHz, std::size_t samples) {
  return detail::synthPulse(duty, frequencyHz, samples);
}

std::vector<std::int16_t> synthesiseNdsPsgNoise(int rateCode, std::size_t samples,
                                                std::uint32_t seed) {
  // The SBNK PSG record carries no rate field (measured: the 10 bytes of all 18 corpus PSG records are
  // `00 00 00 00 3c 7f 7f 7f 7f 40` plus FF3's envelope variants, so byte 0..3 hold only the duty/pad).
  // The DS hardware clocks PSG noise at the channel's sample frequency (GBATEK: "For PSG Noise, the noise
  // frequency is equal to the sample frequency"). With no record rate, the synthesiser uses the DS mixer
  // rate at unity key 60; a positive `rateCode` is interpreted as the SOUNDxTMR timer value (the only rate
  // the hardware actually stores), so a caller that later finds a rate field can pass it through.
  const double clockHz = rateCode > 0 ? 16756991.0 / static_cast<double>(rateCode) : kDsMixRateHz;
  return detail::synthNoise(clockHz, samples, seed);
}

// ===================================================================================================
// THE BUILD
// ===================================================================================================
namespace {

// One resolved (program, key) use: everything the encoder and the report need, or the reason it cannot
// be resolved. Resolution is separate from encoding so duplicate uses share one articulation cheaply.
struct ResolvedUse {
  bool ok = false;
  bool silent = false;  // a drum/keysplit key with no matching region: the DS would sound nothing
  std::string error;
  int sourceType = 0;          // wave type 0/1/2, or 4 PSG tone / 5 PSG noise
  int sourceKind = 0;          // 0 sample, 1 drum, 2 key split, 3 PSG
  detail::NdsRegion region{};
  int waveArchiveRecord = -1;  // the WAR record id the region's slot names
  int waveIndex = -1;
  int bankFileId = -1;
  int instrumentRecord = -1;
  int regionIndex = -1;
  int sourceKey = -1;          // the use's key (-1 for a key-independent use)
  int duty = -1;               // PSG tone duty code
  bool haveWave = false;
  detail::NdsWave wave{};
};

// THE IDENTITY OF ONE ARTICULATION, BY THE SOUND IT IS. Two uses share one row when they need exactly the
// same PSX-ADPCM bytes, play at the same pitch and carry the same envelope: the same source wave (archive
// record + index), the region's Note byte (the unity key), the four envelope bytes, the loop flag/point,
// and for PSG the generator + duty. The instrument RECORD is deliberately not part of the identity: the CT
// fixture banks contain exact duplicate records (bank 63's program 1 and program 14 are byte-identical,
// and 1,848 slots name only ~1,100 distinct sounds), so keying by record would transcode the same wave two
// or three times and is what makes the stated "native-rate storage fits 512 KiB ARAM" claim fail on CT.
// Sharing is invisible to playback: every use's NdsBankBuild::modelProgram points at the one row.
struct SourceIdentity {
  std::array<std::int64_t, 8> fields{};
  bool operator<(const SourceIdentity& other) const noexcept { return fields < other.fields; }
};

// Build the identity for a resolved use. `f0` discriminates the three source families so a silent row, a
// wave row and a PSG row can never collide. The use's own KEY is deliberately absent: a key only selects
// a region, and two uses that selected the same region (or whose different regions name the same wave /
// generator with the same Note and envelope) are the same articulation.
[[nodiscard]] SourceIdentity sourceIdentity(const ResolvedUse& use) noexcept {
  SourceIdentity identity;
  const std::int64_t envelope =
      (static_cast<std::int64_t>(use.region.attack & 0xFF) << 24) |
      (static_cast<std::int64_t>(use.region.decay & 0xFF) << 16) |
      (static_cast<std::int64_t>(use.region.sustain & 0xFF) << 8) |
      static_cast<std::int64_t>(use.region.release & 0xFF);
  if (use.silent) {
    identity.fields = {3, 0, 0, 0, envelope, 0, 0, 0};
  } else if (use.sourceKind == 3) {
    identity.fields = {2, use.sourceType, use.duty, use.region.note, envelope, 0, 0, 0};
  } else {
    identity.fields = {0, use.waveArchiveRecord, use.waveIndex, use.region.note, envelope,
                       static_cast<std::int64_t>(use.wave.looped ? use.wave.loopSample : -1),
                       use.wave.looped ? 1 : 0, 0};
  }
  return identity;
}

// The role a use's instrument type plays in the report.
[[nodiscard]] int sourceKindForInstrumentType(int type, bool* isPsg) noexcept {
  *isPsg = type == 0x02 || type == 0x03;
  if (type == 0x10) return 1;
  if (type == 0x11) return 2;
  if (type == 0x02 || type == 0x03) return 3;
  return 0;
}

// The label a row or the instrument pane shows. Untranslated, like a format identifier.
[[nodiscard]] std::string useLabel(const ResolvedUse& use, int bankRecordId, int program) {
  if (!use.ok) return "bank " + std::to_string(bankRecordId) + " program " + std::to_string(program) +
                      " (unresolved: " + use.error + ")";
  if (use.silent) {
    return "silent (key " + std::to_string(use.sourceKey) + " outside the instrument's keys), bank " +
           std::to_string(bankRecordId) + " program " + std::to_string(program);
  }
  switch (use.sourceKind) {
    case 1:
      return "drum " + std::to_string(use.regionIndex) + " (key " +
             std::to_string(use.region.keyLow) + "), bank " + std::to_string(bankRecordId) +
             " program " + std::to_string(program);
    case 2:
      return "split " + std::to_string(use.regionIndex) + " (keys " +
             std::to_string(use.region.keyLow) + "-" + std::to_string(use.region.keyHigh) + "), bank " +
             std::to_string(bankRecordId) + " program " + std::to_string(program);
    case 3: {
      if (use.sourceType == 4) {
        // Duty code N is (N+1)/8 high; print it as the DS's own 8-step percentage with one decimal.
        const int tenths = (clampInt(use.duty, 0, 7) + 1) * 125 / 10;
        return "PSG tone " + std::to_string(tenths / 10) + "." + std::to_string(tenths % 10) +
               "%, bank " + std::to_string(bankRecordId) + " program " + std::to_string(program);
      }
      return "PSG noise, bank " + std::to_string(bankRecordId) + " program " +
             std::to_string(program);
    }
    default:
      return "bank " + std::to_string(bankRecordId) + " program " + std::to_string(program);
  }
}

// The report row for one articulation (copied per use into `NdsBankBuild::samples`).
struct ArticulationFacts {
  int modelProgram = -1;
  std::string label;
  int sourceKind = 0;
  bool silent = false;
  NdsTranscodedSample sample{};
};

// ===================================================================================================
// THE ARAM BUDGET PLAN, computed BEFORE anything is encoded
// ===================================================================================================
//
// The SPU's 512 KiB sample RAM must hold this song's bank plus its 0x2000-byte base, and four fixture
// songs' native-rate flat sizes came close enough to the window that a policy is needed. The policy works
// on ANALYTIC sizes so no sample is encoded twice:
//
//   * a looped wave slot's size is the EXACT-GRID solution's bytes (`solveLoopGrid` at the slot's rate
//     target, one block of slack in hand for the resampler's double ceil) - the same pure function
//     `encodeSource` runs, so plan and encode cannot disagree;
//   * every other slot's size is the pad-to-block law `ceil(ceil(total*storageRate/sourceRate)/28)*16`;
//   * if the FLAT total does not fit, the song's rate TARGET is downshifted by the largest factor from
//     {3/4, 1/2, 3/8, 1/4} whose total fits; the solver re-solves each loop at the new target, so the
//     grid stays exact at every step. The rate difference is folded into unityKey/fineTuneCents, so pitch
//     is preserved and only bandwidth drops.
//
// A caller that wants the exact transcription (and accepts an over-budget section) sets
// `NdsBankOptions::fitAram = false`; the policy is then skipped and `fitsAram` reports the truth.
enum class SlotKind : int { wave = 0, psgTone = 1, psgNoise = 2, silent = 3 };

struct SlotPlan {
  SourceIdentity key{};
  SlotKind kind = SlotKind::wave;
  detail::NdsWave wave{};
  int duty = -1;
  double sourceRateHz = 0.0;
  double baseStorageRateHz = 0.0;  // the storage rate target before any ARAM downshift
  double storageRateHz = 0.0;      // the CURRENT target (base x the downshift factor)
  std::size_t sourceSamples = 0;
  std::size_t loopStart = 0;
  std::size_t body = 0;  // sourceSamples - loopStart for a looped source
  bool looped = false;
  int nativeKey = 60;
  int sourceType = 0;
  std::size_t period = 0;     // the loop body's measured waveform period (0 = aperiodic/unknown)
  int order = 0;              // first-use index, deterministic tie-break
  std::size_t plannedBytes = 0;  // encoded bytes `encodeSource` will produce at the current target
};

// Re-solve a slot's plan at the CURRENT rate target: the exact-grid bytes for a looped wave (the solver
// and `encodeSource` are the same pure function of (total, loop, rates, period), so the plan and the
// encode cannot disagree), the pad-to-block law for everything else.
[[nodiscard]] std::size_t encodedBytesFor(const SlotPlan& plan) noexcept {
  if (plan.looped && plan.body > 0) {
    const LoopGridPlan grid = solveLoopGrid(plan.sourceSamples, plan.loopStart, plan.sourceRateHz,
                                            plan.storageRateHz, plan.period);
    if (grid.solved) return grid.bytes;
  }
  const double ratio = plan.sourceRateHz > 0.0 ? plan.storageRateHz / plan.sourceRateHz : 1.0;
  const double outputLength = std::ceil(static_cast<double>(plan.sourceSamples) * ratio);
  const double blocks = std::ceil(outputLength / static_cast<double>(kBlockSamples));
  return static_cast<std::size_t>(blocks) * kBlockBytes;
}

// The report row for one articulation (copied per use into `NdsBankBuild::samples`).

// One parsed/cached bank, keyed by its FAT file id.
struct CachedBank {
  detail::NdsSbnk parsed{};
  bool parsedOnce = false;
};

// One parsed/cached wave archive, keyed by its FAT file id.
struct CachedArchive {
  detail::NdsSwar parsed{};
  bool parsedOnce = false;
};

}  // namespace

Result<NdsBankBuild> buildNdsBank(const Sdat& sdat, std::span<const NdsProgramUse> uses,
                                  const NdsBankOptions& options) {
  Result<NdsBankBuild> result{};
  NdsBankBuild& build = result.value;
  build.bank.spuDest = options.spuBase;
  build.bank.sampleOffsetInImage = 0;
  build.bank.articulationTableOffsetInImage = 0;
  build.usesResolved = 0;
  build.usesUnresolved = 0;
  build.bankRecordsUsed = 0;
  build.waveArchivesUsed = 0;
  build.samplesTranscoded = 0;
  build.sourceSampleBytes = 0;
  build.encodedSampleBytes = 0;
  build.worstSnrDb = 0.0;
  build.worstLoopCents = 0;

  const auto fail = [&result](std::string message) -> Result<NdsBankBuild> {
    result.error = Error{Code::UnsupportedValue, std::move(message), 0};
    return result;
  };
  if (options.maxSampleBytes == 0) {
    return fail("NdsBankOptions::maxSampleBytes is zero: no source sample could be transcoded");
  }
  // The importer bakes a program change as a ONE-BYTE operand (0xA1 clamp 0..127), so more than 128
  // articulations could not be addressed. Refusing here is honest; silently wrapping would play the
  // wrong instrument.
  const auto artCap = static_cast<std::size_t>(
      std::min<int>(std::max<int>(options.maxArticulations, 0), 128));
  if (artCap == 0) {
    return fail("NdsBankOptions::maxArticulations is zero: no articulation could be built");
  }
  if (uses.empty()) {
    build.diagnostics.push_back("no (program, key) uses were requested; the bank is empty");
    return result;
  }
  if (!sdat.valid()) {
    return fail("the SDAT archive is not valid, so no bank can be resolved");
  }

  // ---- 1. resolve every use to a source ----------------------------------------------------------
  std::map<int, CachedBank> bankCache;         // keyed by SBNK FAT file id
  std::map<int, CachedArchive> archiveCache;   // keyed by SWAR FAT file id
  std::vector<ResolvedUse> resolved(uses.size());
  std::map<std::string, int> unresolvedReasons;
  // The distinct bank records / wave archives the uses actually name, for the report.
  std::set<int> bankRecordsUsed;
  std::set<int> waveArchivesUsed;
  std::size_t rateFieldDisagreements = 0;
  std::size_t alternateLengthWaves = 0;

  const auto noteRateDisagreement = [&](const detail::NdsWave& wave) {
    if (wave.alternateLengthForm) ++alternateLengthWaves;
    if (wave.rateFieldHz > 0 && wave.timer > 0) {
      const double timerRate = 16756991.0 / static_cast<double>(wave.timer);
      const double cents = 1200.0 * std::log2(timerRate / static_cast<double>(wave.rateFieldHz));
      if (std::fabs(cents) > 100.0) ++rateFieldDisagreements;
    }
  };
  const auto unresolved = [&resolved, &unresolvedReasons](std::size_t index, std::string reason) {
    resolved[index].ok = false;
    resolved[index].error = reason;
    ++unresolvedReasons[reason];
  };

  for (std::size_t u = 0; u < uses.size(); ++u) {
    const NdsProgramUse& use = uses[u];
    ResolvedUse& out = resolved[u];
    out.sourceKey = use.key;
    const SdatBankRecord* bankRecord = sdat.bank(use.bankRecordId);
    if (bankRecord == nullptr) {
      unresolved(u, "bank record " + std::to_string(use.bankRecordId) +
                        " is outside the SDAT's bank records");
      continue;
    }
    if (!bankRecord->hasFile()) {
      unresolved(u, "bank record " + std::to_string(use.bankRecordId) +
                        " is an empty record (fileId 0xFFFF)");
      continue;
    }
    const std::uint16_t bankFileId = bankRecord->fileId;
    const auto bankBytes = sdat.bankFile(use.bankRecordId);
    if (bankBytes.empty() || !hasMagic(bankBytes, "SBNK")) {
      unresolved(u, "bank record " + std::to_string(use.bankRecordId) +
                        " does not resolve to an SBNK file");
      continue;
    }
    CachedBank& cachedBank = bankCache[static_cast<int>(bankFileId)];
    if (!cachedBank.parsedOnce) {
      cachedBank.parsed = detail::parseSbnk(bankBytes);
      cachedBank.parsedOnce = true;
    }
    const detail::NdsSbnk& bank = cachedBank.parsed;
    if (!bank.ok) {
      unresolved(u, "bank record " + std::to_string(use.bankRecordId) + ": " + bank.error);
      continue;
    }
    if (use.program < 0 || static_cast<std::uint32_t>(use.program) >= bank.numInstruments) {
      unresolved(u, "program " + std::to_string(use.program) + " is outside bank record " +
                        std::to_string(use.bankRecordId) + "'s " +
                        std::to_string(bank.numInstruments) + " instrument slot(s)");
      continue;
    }
    const detail::NdsInstrument& instrument =
        bank.instruments[static_cast<std::size_t>(use.program)];
    if (instrument.empty) {
      unresolved(u, "instrument record " + std::to_string(use.program) +
                        " is empty (type 0x00), so it sounds nothing");
      continue;
    }
    if (!instrument.implemented) {
      unresolved(u, "instrument record " + std::to_string(use.program) + " (type " +
                        hexByte(static_cast<std::uint64_t>(instrument.type)) + ") " +
                        (instrument.error.empty() ? std::string("is not implemented by this reader")
                                                  : "could not be read: " + instrument.error));
      continue;
    }
    bool isPsg = false;
    out.sourceKind = sourceKindForInstrumentType(instrument.type, &isPsg);
    out.sourceType = isPsg ? (instrument.type == 0x02 ? 4 : 5) : 0;
    out.duty = instrument.duty;
    out.bankFileId = static_cast<int>(bankFileId);
    out.instrumentRecord = use.program;
    const int key = use.key;
    if (out.sourceKind != 0 && key < 0) {
      unresolved(u, std::string("instrument record ") + std::to_string(use.program) + " is a " +
                        (out.sourceKind == 1 ? "drum set" : "key split") +
                        " and the use carries no key, so no region can be chosen");
      continue;
    }
    const detail::NdsRegion* region = detail::regionForKey(instrument, key);
    if (region == nullptr) {
      if (out.sourceKind == 1 || out.sourceKind == 2) {
        // A DRUM KEY OUTSIDE THE KIT, or a key-split key beyond the last region's end: the DS region
        // lookup finds nothing, so the hardware sounds nothing for this note. It is resolved to the
        // SHARED SILENT ROW (one 28-sample block of zeros) rather than left unresolved, so the sequence's
        // note still has a program to select and the player reproduces the hardware's silence. Named and
        // counted in the diagnostics; nothing about an instrument is invented.
        out.ok = true;
        out.silent = true;
        continue;
      }
      unresolved(u, "key " + std::to_string(key) + " is outside instrument record " +
                        std::to_string(use.program) + "'s range (" + detail::keyRangeText(instrument) +
                        ")");
      continue;
    }
    const auto regionIndex = static_cast<int>(region - instrument.regions.data());
    out.region = *region;
    out.regionIndex = regionIndex;
    out.sourceKind = sourceKindForInstrumentType(instrument.type, &isPsg);
    if (isPsg) {
      // A PSG instrument has no wave. It is synthesised from its duty (tone) or the LFSR (noise).
      out.ok = true;
      out.haveWave = false;
      continue;
    }
    // A wave-backed region: slot -> WAR record -> SWAR file -> wave.
    const int slot = region->waveArchiveSlot;
    if (slot < 0 || slot > 3) {
      unresolved(u, "region names wave archive slot " + std::to_string(slot) +
                        ", outside the bank record's four slots");
      continue;
    }
    const std::uint16_t waveArchiveId = bankRecord->waveArchiveIds[static_cast<std::size_t>(slot)];
    if (waveArchiveId == kNoFile) {
      unresolved(u, "region names wave archive slot " + std::to_string(slot) +
                        ", which this bank record leaves unused (0xFFFF)");
      continue;
    }
    const SdatWaveArchiveRecord* archiveRecord = sdat.waveArchive(waveArchiveId);
    if (archiveRecord == nullptr || !archiveRecord->hasFile()) {
      unresolved(u, "wave archive record " + std::to_string(waveArchiveId) +
                        " does not exist or is empty");
      continue;
    }
    const std::uint16_t archiveFileId = archiveRecord->fileId;
    const auto archiveBytes = sdat.waveArchiveFile(waveArchiveId);
    if (archiveBytes.empty() || !hasMagic(archiveBytes, "SWAR")) {
      unresolved(u, "wave archive record " + std::to_string(waveArchiveId) +
                        " does not resolve to a SWAR file");
      continue;
    }
    CachedArchive& cachedArchive = archiveCache[static_cast<int>(archiveFileId)];
    if (!cachedArchive.parsedOnce) {
      cachedArchive.parsed = detail::parseSwar(archiveBytes);
      cachedArchive.parsedOnce = true;
    }
    const detail::NdsSwar& archive = cachedArchive.parsed;
    if (!archive.ok) {
      unresolved(u, "wave archive record " + std::to_string(waveArchiveId) + ": " + archive.error);
      continue;
    }
    if (region->waveIndex < 0 || static_cast<std::size_t>(region->waveIndex) >= archive.waves.size()) {
      unresolved(u, "wave index " + std::to_string(region->waveIndex) + " is outside wave archive " +
                        std::to_string(waveArchiveId) + "'s " +
                        std::to_string(archive.waves.size()) + " wave(s)");
      continue;
    }
    const detail::NdsWave& wave = archive.waves[static_cast<std::size_t>(region->waveIndex)];
    if (!wave.ok) {
      unresolved(u, "wave " + std::to_string(region->waveIndex) + " of wave archive " +
                        std::to_string(waveArchiveId) + ": " + wave.error);
      continue;
    }
    noteRateDisagreement(wave);
    if (wave.payloadBytes > options.maxSampleBytes) {
      unresolved(u, "wave " + std::to_string(region->waveIndex) + " of wave archive " +
                        std::to_string(waveArchiveId) + " is " +
                        std::to_string(wave.payloadBytes) + " bytes, above the " +
                        std::to_string(options.maxSampleBytes) + "-byte bound");
      continue;
    }
    out.wave = wave;
    out.haveWave = true;
    out.waveArchiveRecord = static_cast<int>(waveArchiveId);
    out.waveIndex = region->waveIndex;
    out.sourceType = wave.waveType;
    out.ok = true;
    bankRecordsUsed.insert(use.bankRecordId);
    waveArchivesUsed.insert(static_cast<int>(waveArchiveId));
  }
  build.bankRecordsUsed = static_cast<int>(bankRecordsUsed.size());
  build.waveArchivesUsed = static_cast<int>(waveArchivesUsed.size());

  // ---- 2. transcode the distinct SOURCES (in use order), then hand every use its articulation ------
  //
  // TWO CACHES, because the model separates the sample bytes from the articulation record:
  //   * a SAMPLE SLOT is keyed by the SAMPLE alone (wave archive record + wave index, or the PSG
  //     generator, or the silent block). Two articulations that differ only in envelope or Note point at
  //     the SAME PSX-ADPCM bytes at the same address - an ordinary AKAO bank shape (FF7's own bank has
  //     records sharing samples), and the shape the research's byte budget assumes (one encoded copy per
  //     used SWAV). It is also what keeps a song inside the SPU's 512 KiB: the CT banks contain many
  //     near-duplicate instrument records (the same waves with slightly different envelopes), and copying
  //     the sample once per record doubles or triples the bank.
  //   * an ARTICULATION is keyed by the SOUND (that sample + the region's Note + its four envelope bytes +
  //     the loop point), so two uses whose playback is byte-identical share one record too.
  struct SampleSlot {
    std::uint32_t spuStart = 0;
    std::uint32_t spuLoop = 0;
    std::uint32_t sourceLoop = 0;
    int sourceRateHz = 0;
    std::uint32_t sourceBytes = 0;
    bool looped = false;
    EncodedRow encoded{};
  };
  std::map<SourceIdentity, ArticulationFacts> articulationBySound;
  std::map<SourceIdentity, SampleSlot> slotBySample;
  std::vector<ArticulationFacts> articulations;
  std::vector<NdsTranscodedSample> perUse(uses.size());
  std::vector<int> modelProgram(uses.size(), -1);
  std::size_t duplicateUses = 0;
  int failedEncodes = 0;
  std::map<std::string, int> encodeFailures;
  int psgToneRows = 0;
  int psgNoiseRows = 0;
  int loopedSlots = 0;
  int repeatedSlots = 0;
  int silentRows = 0;
  std::uint32_t sourceBytesTotal = 0;
  double worstSnr = 101.0;
  int worstCents = 0;

  // The identity of the encoded SAMPLE BYTES only.
  const auto sampleIdentity = [](const ResolvedUse& use) {
    SourceIdentity identity;
    if (use.silent) {
      identity.fields = {1, 0, 0, 0, 0, 0, 0, 0};
    } else if (use.sourceKind == 3) {
      identity.fields = {2, use.sourceType, use.duty, 0, 0, 0, 0, 0};
    } else {
      identity.fields = {0, use.waveArchiveRecord, use.waveIndex, 0, 0, 0, 0, 0};
    }
    return identity;
  };

  // ---- 2a. THE ARAM BUDGET PLAN (analytic, before anything is encoded) --------------------------
  //
  // THE USABLE WINDOW. `encodedSampleBytes + spuBase <= aramBudget` is the hard bound (the Player uploads
  // the section at `spuBase`); the plan keeps one further page (0x2000) of headroom below it, which is the
  // round's stated target: 512 KiB budget - 0x2000 base - 0x2000 margin = 507,904 bytes of sample data
  // with the defaults.
  constexpr std::uint32_t kAramSafetyMargin = 0x2000u;
  const std::size_t aramHardLimit =
      options.aramBudget > options.spuBase ? options.aramBudget - options.spuBase : 0;
  const std::size_t aramUsableBytes =
      aramHardLimit > kAramSafetyMargin ? aramHardLimit - kAramSafetyMargin : aramHardLimit;
  constexpr std::array<double, 5> kAramDownshifts = {1.0, 0.75, 0.5, 0.375, 0.25};
  std::vector<SlotPlan> slotPlans;
  std::map<SourceIdentity, int> planIndexBySample;
  const auto planFromUse = [&options](const ResolvedUse& use) {
    SlotPlan plan;
    plan.nativeKey = use.region.note;
    plan.sourceType = use.silent ? -1 : use.sourceType;
    if (use.silent) {
      plan.kind = SlotKind::silent;
      plan.sourceRateHz = kSpuRate;
      plan.baseStorageRateHz = kSpuRate;
      plan.sourceSamples = kBlockSamples;
      plan.looped = false;
    } else if (use.sourceKind == 3) {
      plan.kind = use.sourceType == 4 ? SlotKind::psgTone : SlotKind::psgNoise;
      plan.duty = use.duty;
      plan.sourceRateHz = kSpuRate;
      plan.baseStorageRateHz = kSpuRate;
      if (use.sourceType == 4) {
        plan.sourceSamples = kPsgToneBodySamples;
        plan.loopStart = 0;
        plan.body = kPsgToneBodySamples;
        plan.looped = true;
      } else {
        plan.sourceSamples = kPsgNoiseBodySamples;
        plan.looped = false;
      }
    } else {
      plan.kind = SlotKind::wave;
      plan.wave = use.wave;
      plan.sourceRateHz = use.wave.rateHz;
      plan.baseStorageRateHz = options.resampleTo44100 ? kSpuRate : use.wave.rateHz;
      plan.sourceSamples = static_cast<std::size_t>(use.wave.sampleCount);
      plan.loopStart = static_cast<std::size_t>(use.wave.loopSample);
      plan.body = use.wave.looped ? plan.sourceSamples - plan.loopStart : 0;
      plan.looped = use.wave.looped;
    }
    return plan;
  };
  for (std::size_t u = 0; u < uses.size(); ++u) {
    if (!resolved[u].ok) continue;
    SlotPlan candidate = planFromUse(resolved[u]);
    candidate.key = sampleIdentity(resolved[u]);
    if (planIndexBySample.find(candidate.key) != planIndexBySample.end()) continue;
    // THE LOOP PERIOD, measured once per distinct sample: the exact-grid solver's period menu needs it,
    // and the encode re-runs the same solver with the same measured value, so plan and encode cannot
    // disagree. The measurement reads at most kLoopPeriodWindow samples of the body - the period is a
    // stationary property of the sustain, and the cap keeps the corpus test's runtime bounded.
    if (candidate.kind == SlotKind::wave && candidate.looped && candidate.body > 0) {
      const auto swarBytes = sdat.waveArchiveFile(resolved[u].waveArchiveRecord);
      const std::vector<std::int16_t> pcm = detail::decodeWave(swarBytes, candidate.wave);
      if (pcm.size() > candidate.loopStart) {
        const std::size_t window =
            std::min(candidate.body, kLoopPeriodWindow);
        candidate.period = play::measureLoopPeriodSource(
            std::span<const std::int16_t>(pcm.data() + candidate.loopStart, window));
      }
    }
    candidate.order = static_cast<int>(slotPlans.size());
    planIndexBySample.emplace(candidate.key, static_cast<int>(slotPlans.size()));
    slotPlans.push_back(candidate);
  }
  const auto sizeAllPlans = [&slotPlans](double scale) {
    std::size_t total = 0;
    for (SlotPlan& plan : slotPlans) {
      // The downshift applies to WAVE samples. PSG rows are generated at 44100 Hz and the silent row is one
      // block at 44100 Hz, so there is no DS rate to scale for them; they keep their construction.
      plan.storageRateHz = plan.kind == SlotKind::wave ? plan.baseStorageRateHz * scale
                                                       : plan.sourceRateHz;
      plan.plannedBytes = encodedBytesFor(plan);
      total += plan.plannedBytes;
    }
    return total;
  };
  double aramStorageScale = 1.0;
  std::size_t aramFlatBytes = sizeAllPlans(1.0);
  bool aramPolicyExhausted = false;
  if (options.fitAram && aramFlatBytes > aramUsableBytes) {
    bool fitted = false;
    for (const double scale : kAramDownshifts) {
      aramStorageScale = scale;
      aramFlatBytes = sizeAllPlans(scale);
      if (aramFlatBytes <= aramUsableBytes) {
        fitted = true;
        break;
      }
    }
    aramPolicyExhausted = !fitted;
  }
  // The loop's whole-grid law replaced the old headroom spending on body repeats: the exact-grid solver
  // already picks the smallest copy count whose rate lands in band, so the bytes the plan quotes are the
  // bytes the encode produces and there is nothing left to trade headroom for.
  const std::size_t aramPlannedBytes = aramFlatBytes;
  int aramDownshiftedPlans = 0;
  for (const SlotPlan& plan : slotPlans) {
    if (plan.kind == SlotKind::wave &&
        std::fabs(plan.storageRateHz - plan.sourceRateHz) > 1e-9) {
      ++aramDownshiftedPlans;
    }
  }

  // ARTICULATIONS WHOSE DS DECAY IS A HOLD (docs/121 §5.6): the DS decay byte 0 is 0.2%/s, slower than
  // any PS1 decay field, so the envelope is mapped to a hold at full level. Counted so the import report
  // can say how many instrument envelopes took that approximation instead of hiding it.
  int heldDecayArticulations = 0;

  for (std::size_t u = 0; u < uses.size(); ++u) {
    ResolvedUse& use = resolved[u];
    if (!use.ok) continue;
    const SourceIdentity soundIdentity = sourceIdentity(use);
    const auto existing = articulationBySound.find(soundIdentity);
    if (existing != articulationBySound.end()) {
      ++duplicateUses;
      modelProgram[u] = existing->second.modelProgram;
      perUse[u] = existing->second.sample;
      continue;
    }
    if (articulations.size() >= artCap) {
      return fail("this song's uses resolve to more than " +
                  std::to_string(artCap) +
                  " articulations, more than a one-byte program change can address (0xA1 operand)");
    }

    // ---- 2a. the sample bytes, encoded once per distinct source --------------------------------
    const SourceIdentity sampleKey = sampleIdentity(use);
    auto slotIt = slotBySample.find(sampleKey);
    if (slotIt == slotBySample.end()) {
      SampleSlot slot;
      EncodedRow encoded;
      std::uint32_t sourceBytes = 0;
      std::uint32_t sourceLoop = 0;
      int sourceRateHz = chip::spu::kSpuNativeRate;
      if (use.silent) {
        // The shared silent row: one 28-sample block of zeros, one-shot. A note the DS region lookup
        // cannot place still gets a program number, so the player sounds the same silence the hardware
        // does (the DS finds no sample for that key).
        std::vector<std::int16_t> silence(kBlockSamples, 0);
        const play::AdpcmStream blocks = play::encodeSpuAdpcm(silence, -1);
        encoded.ok = !blocks.blocks.empty();
        encoded.blocks = blocks.blocks;
        encoded.looped = false;
        encoded.unityKey = 60;
        encoded.fineTuneCents = 0;
        encoded.encodedRateHz = chip::spu::kSpuNativeRate;
        encoded.sourcePcmSamples = static_cast<std::uint32_t>(silence.size());
        encoded.snrDb = 100.0;
        if (!encoded.ok) {
          unresolved(u, "the silent-row encoder produced no block");
          ++failedEncodes;
          ++encodeFailures["the shared silent row could not be encoded"];
          continue;
        }
        ++silentRows;
      } else if (use.sourceKind == 3) {
        // PSG: synthesised at 44100.
        std::vector<std::int16_t> pcm;
        bool looped = false;
        if (use.sourceType == 4) {
          looped = true;
          pcm = detail::synthPulse(use.duty, kSpuRate / static_cast<double>(kPsgToneBodySamples),
                                   kPsgToneBodySamples);
        } else {
          // PSG noise is a ONE-SHOT burst: the loop policy is unresolved in the research ([U]) and
          // bank.md recommends one-shot, so a sustained note plays 0.743 s of the DS LFSR and then
          // silence rather than a loop seam whose period is not the hardware's (the LFSR's own period is
          // 32,767 clocks, not a multiple of the PSX's 28-sample block).
          pcm = detail::synthNoise(kDsMixRateHz, kPsgNoiseBodySamples, 0u);
        }
        if (pcm.empty()) {
          unresolved(u, "the PSG synthesiser produced no PCM");
          ++failedEncodes;
          ++encodeFailures["the PSG synthesiser produced no PCM"];
          continue;
        }
        const play::AdpcmStream blocks =
            play::encodeSpuAdpcm(pcm, looped ? static_cast<std::int64_t>(0) : -1);
        encoded.ok = !blocks.blocks.empty() && (!looped || blocks.loopBlock == 0);
        encoded.blocks = blocks.blocks;
        encoded.looped = looped;
        encoded.loopBlock = 0;
        encoded.loopRepeats = 1;
        encoded.encodedRateHz = chip::spu::kSpuNativeRate;
        encoded.unityKey = 60;
        encoded.sourcePcmSamples = static_cast<std::uint32_t>(pcm.size());
        if (use.sourceType == 4) {
          // The tone's target is middle C at unity key 60; the 168-sample body's own rate is 44100/168 =
          // 262.5 Hz, which is 5.79 cents sharp, so the row is tuned -6.
          const double bodyRate = kSpuRate / static_cast<double>(kPsgToneBodySamples);
          encoded.fineTuneCents =
              static_cast<int>(std::lround(1200.0 * std::log2(kMiddleCHz / bodyRate)));
        } else {
          encoded.fineTuneCents = 0;  // noise has no pitch to correct
        }
        std::vector<std::int16_t> padded(pcm.begin(), pcm.end());
        padded.resize(blocks.codedSamples, 0);
        encoded.snrDb = measureSnr(encoded.blocks, padded);
        if (!encoded.ok) {
          unresolved(u, "the PSG encoder could not place the loop at sample 0");
          ++failedEncodes;
          ++encodeFailures["the PSG loop could not be placed at sample 0"];
          continue;
        }
      } else {
        // A wave: decode at its own rate and run the common transcode pipeline, with the repeat count and
        // storage rate the ARAM budget assigned to this sample.
        const auto bytes = sdat.waveArchiveFile(static_cast<int>(use.waveArchiveRecord));
        std::string decodeError;
        const std::vector<std::int16_t> pcm = detail::decodeWave(bytes, use.wave, &decodeError);
        if (pcm.empty()) {
          unresolved(u, "wave could not be decoded: " + decodeError);
          ++failedEncodes;
          ++encodeFailures["wave could not be decoded"];
          continue;
        }
        const auto planIt = planIndexBySample.find(sampleKey);
        if (planIt == planIndexBySample.end()) {
          unresolved(u, "the ARAM budget plan lost this sample");
          ++failedEncodes;
          ++encodeFailures["the ARAM budget plan lost a sample"];
          continue;
        }
        const SlotPlan& plan = slotPlans[static_cast<std::size_t>(planIt->second)];
        encoded = encodeSource(pcm, plan.sourceRateHz, plan.loopStart, plan.looped,
                               plan.nativeKey, plan.storageRateHz, plan.period);
        if (!encoded.ok) {
          unresolved(u, "sample transcode failed: " + encoded.error);
          ++failedEncodes;
          ++encodeFailures[encoded.error];
          continue;
        }
        sourceBytes = static_cast<std::uint32_t>(use.wave.payloadBytes);
        sourceLoop = use.wave.looped ? static_cast<std::uint32_t>(use.wave.loopSample) : 0;
        sourceRateHz = static_cast<int>(std::lround(plan.sourceRateHz));
      }
      slot.spuStart = options.spuBase + static_cast<std::uint32_t>(build.bank.samples.size());
      slot.spuLoop = encoded.looped
                         ? slot.spuStart + static_cast<std::uint32_t>(encoded.loopBlock * kBlockBytes)
                         : slot.spuStart;
      slot.sourceLoop = sourceLoop;
      slot.sourceRateHz = sourceRateHz;
      slot.sourceBytes = sourceBytes;
      slot.looped = encoded.looped;
      slot.encoded = encoded;
      build.bank.samples.insert(build.bank.samples.end(), encoded.blocks.begin(), encoded.blocks.end());
      slotIt = slotBySample.emplace(sampleKey, std::move(slot)).first;
      // Per-SAMPLE aggregates (not per use: duplicate sounds are not extra bytes).
      sourceBytesTotal += sourceBytes;
      if (encoded.looped) ++loopedSlots;
      if (encoded.loopRepeats > 1) ++repeatedSlots;
      worstSnr = std::min(worstSnr, encoded.snrDb);
      worstCents = std::max(worstCents, std::abs(encoded.loopPitchCorrectionCents));
    }
    const SampleSlot& slot = slotIt->second;

    // ---- 2b. the articulation: its own envelope/unity key, the shared sample address -------------
    play::AkaoArticulation articulation;
    articulation.spuStart = slot.spuStart;
    articulation.spuLoop = slot.spuLoop;
    const std::array<std::uint8_t, 8> fields = dsEnvelopeFields(use.region);
    if (codec::nds::decaySustain(use.region.decay, use.region.sustain).saturated) {
      ++heldDecayArticulations;
    }
    articulation.adsrFields = fields;
    articulation.adsr = play::adsrFromFields(fields.data());
    articulation.unityKey = use.silent ? use.region.note : slot.encoded.unityKey;
    articulation.fineTuneCents = use.silent ? 0 : slot.encoded.fineTuneCents;
    articulation.storedRateHz = static_cast<std::uint32_t>(slot.encoded.encodedRateHz);
    articulation.sourceBrrBytes = 0;  // no BRR: the DS source is IMA/PCM, not the SNES codec
    articulation.percussionPan = -1;  // the DS region's Pan byte has no melodic articulation field

    NdsTranscodedSample sample;
    sample.bankRecordId = uses[u].bankRecordId;
    sample.program = uses[u].program;
    sample.key = uses[u].key;
    sample.keyLow = use.region.keyLow;
    sample.keyHigh = use.region.keyHigh;
    sample.modelProgram = static_cast<int>(articulations.size());
    // -1: the shared silent row has no source wave, so it is outside the 0/1/2/4/5 source-type vocabulary
    // of `NdsTranscodedSample`. Named here rather than reusing 0, which means PCM8.
    sample.sourceType = use.silent ? -1 : use.sourceType;
    // The instrument SHAPE the use resolved through (0 sample, 1 drum-set, 2 key-split, 3 PSG), so the
    // importer can count drum hits and key-split regions without re-parsing the bank.
    sample.sourceKind = use.sourceKind;
    sample.waveArchiveId = use.sourceKind == 3 ? -1 : use.waveArchiveRecord;
    sample.waveIndex = use.sourceKind == 3 ? -1 : use.waveIndex;
    sample.sourceRateHz = slot.sourceRateHz;
    sample.sourceBytes = slot.sourceBytes;
    sample.encodedBytes = slot.encoded.blocks.size();
    sample.pcmSamples = slot.encoded.sourcePcmSamples;
    sample.looped = slot.looped;
    sample.sourceLoopSample = slot.sourceLoop;
    sample.encodedRateHz = slot.encoded.encodedRateHz;
    sample.unityKey = articulation.unityKey;
    sample.fineTuneCents = articulation.fineTuneCents;
    sample.loopRepeats = slot.encoded.loopRepeats;
    sample.loopPitchCorrectionCents = slot.encoded.loopPitchCorrectionCents;
    sample.sourceSeamStep = slot.encoded.sourceSeamStep;
    sample.bodyMedianStep = slot.encoded.bodyMedianStep;
    sample.snrDb = slot.encoded.snrDb;
    sample.psgDuty = use.sourceType == 4 ? use.duty : -1;
    sample.label = useLabel(use, uses[u].bankRecordId, uses[u].program);

    ArticulationFacts facts;
    facts.modelProgram = sample.modelProgram;
    facts.label = sample.label;
    facts.sourceKind = use.sourceKind;
    facts.silent = use.silent;
    facts.sample = sample;
    articulationBySound.emplace(soundIdentity, facts);
    articulations.push_back(facts);
    modelProgram[u] = sample.modelProgram;
    perUse[u] = sample;
    build.bank.articulations.push_back(articulation);
    build.bank.articulationNames.push_back(sample.label);
    if (use.sourceType == 4) ++psgToneRows;
    if (use.sourceType == 5) ++psgNoiseRows;
  }

  // ---- 3. the per-use report and the bank's program map ------------------------------------------
  for (std::size_t u = 0; u < uses.size(); ++u) {
    if (modelProgram[u] >= 0) {
      perUse[u].modelProgram = modelProgram[u];
    } else {
      perUse[u].modelProgram = -1;
      perUse[u].bankRecordId = uses[u].bankRecordId;
      perUse[u].program = uses[u].program;
      perUse[u].key = uses[u].key;
      perUse[u].label = "bank " + std::to_string(uses[u].bankRecordId) + " program " +
                        std::to_string(uses[u].program) + " (unresolved)";
      // The unresolved reason is in the diagnostics; the row keeps the source type when it is known so a
      // report can still name the instrument family.
      perUse[u].sourceType = resolved[u].ok ? resolved[u].sourceType : 0;
    }
    build.samples.push_back(perUse[u]);
    NdsInstrumentRow row;
    row.id = static_cast<int>(u);
    row.modelProgram = perUse[u].modelProgram;
    row.bankRecordId = uses[u].bankRecordId;
    row.program = uses[u].program;
    row.label = perUse[u].label;
    if (perUse[u].modelProgram >= 0) build.rows.push_back(row);
  }
  // The final resolved/unresolved tally: a use counts as resolved only when it has a model program, so a
  // source that failed to encode is reported as unresolved rather than as a silently empty row.
  build.usesResolved = 0;
  for (const int program : modelProgram) {
    if (program >= 0) ++build.usesResolved;
  }
  build.usesUnresolved = static_cast<int>(uses.size()) - build.usesResolved;
  build.modelProgram = std::move(modelProgram);
  build.bank.programMap.clear();
  for (std::size_t i = 0; i < build.bank.articulations.size(); ++i) {
    build.bank.programMap.push_back(static_cast<std::int32_t>(i));
  }
  build.bank.programMapIsPerSong = true;
  build.bank.sampleSize = static_cast<std::uint32_t>(build.bank.samples.size());
  build.encodedSampleBytes = static_cast<std::uint32_t>(build.bank.samples.size());
  // THE SPU ARAM WINDOW. The Player uploads a hand-built bank as one section starting at `spuBase`, so the
  // bound is `encodedSampleBytes + spuBase <= aramBudget`; with the defaults that is 516,096 bytes of
  // sample data in the 512 KiB of SPU RAM. The budget policy above makes this true for every fixture song;
  // a pathological song that even the 1/4-rate storage does not fit is reported loudly and `fitsAram` is
  // false (the bank is still built so a caller can inspect/export it).
  build.fitsAram =
      static_cast<std::uint64_t>(build.encodedSampleBytes) + options.spuBase <= options.aramBudget;
  build.sourceSampleBytes = sourceBytesTotal;
  build.samplesTranscoded = static_cast<int>(slotBySample.size());
  build.loopedSamples = loopedSlots;
  build.loopRepeatedSamples = repeatedSlots;
  for (const ArticulationFacts& facts : articulations) {
    if (facts.silent) continue;  // a silent row is not an instrument of the song
    switch (facts.sourceKind) {
      case 1: ++build.drumInstruments; break;
      case 2: ++build.keySplitInstruments; break;
      case 3: ++build.psgInstruments; break;
      default: ++build.sampleInstruments; break;
    }
  }
  build.worstSnrDb = build.bank.articulations.empty() || worstSnr > 100.0 ? 0.0 : worstSnr;
  build.worstLoopCents = worstCents;

  // ---- 4. the diagnostics: one line per class of approximation or refusal -------------------------
  if (options.fitAram) {
    char scale[16];
    std::snprintf(scale, sizeof(scale), "%.2f", aramStorageScale);
    std::string line =
        "ARAM budget: " + std::to_string(build.encodedSampleBytes) + " B of sample data at base " +
        std::to_string(options.spuBase) + " B (0x2000 is the PSX importers' base) = " +
        std::to_string(static_cast<std::uint64_t>(build.encodedSampleBytes) + options.spuBase) +
        " of " + std::to_string(options.aramBudget) + " B (" + std::to_string(aramUsableBytes) +
        " B usable); flat plan " + std::to_string(aramPlannedBytes) + " B at storage scale x" + scale +
        ", " + std::to_string(build.loopRepeatedSamples) + " loop(s) extended";
    if (aramStorageScale < 1.0) {
      line += ", " + std::to_string(aramDownshiftedPlans) +
              " wave(s) downshifted to f=" + scale +
              " (rate folded into unity key/fine tune; bandwidth only, pitch preserved)";
    }
    build.diagnostics.push_back(line);
    if (!build.fitsAram || aramPolicyExhausted) {
      build.diagnostics.push_back(
          "EVEN THE 1/4-RATE STORAGE DOES NOT FIT THE ARAM WINDOW: " +
          std::to_string(static_cast<std::uint64_t>(build.encodedSampleBytes) + options.spuBase) +
          " B against " + std::to_string(options.aramBudget) +
          " B. The bank is built but cannot be uploaded as one section; the song has more sample data "
          "than the SPU holds even at a quarter of the DS's own rate.");
    }
  } else if (!build.fitsAram) {
    build.diagnostics.push_back(
        "the song's bank is " + std::to_string(build.encodedSampleBytes) +
        " PSX-ADPCM bytes at base " + std::to_string(options.spuBase) + ", over the " +
        std::to_string(options.aramBudget) +
        "-byte SPU ARAM window (fitsAram false: fitAram was turned off, so the exact transcription may "
        "not be uploadable; the bank is still built for inspection/export)");
  }
  if (build.usesResolved > 0) {
    std::string line = "resampled " + std::to_string(build.usesResolved) + " use(s) to " +
                       std::to_string(build.bank.articulations.size()) + " articulation(s), " +
                       std::to_string(build.samplesTranscoded) + " distinct sample body/bodies, " +
                       std::to_string(build.bank.samples.size()) + " PSX-ADPCM bytes";
    if (build.loopedSamples > 0) {
      line += "; " + std::to_string(build.loopedSamples) + " looped (" +
              std::to_string(build.loopRepeatedSamples) + " with a repeated loop body)";
    }
    build.diagnostics.push_back(line);
    if (duplicateUses > 0) {
      build.diagnostics.push_back("shared articulation(s): " + std::to_string(duplicateUses) +
                                  " duplicate use(s) resolved to a sample already transcoded for this "
                                  "song (drum-set/key-split keys and melodic keys share)");
    }
    if (build.loopedSamples > 0) {
      build.diagnostics.push_back(
          "loop grid: every loop stored on the PSX 28-sample block grid with whole body copies (the "
          "storage rate solved per sample, within " +
          std::to_string(static_cast<int>(kLoopBandMax * 100)) +
          "% of the target rate); worst loop-length correction " + std::to_string(build.worstLoopCents) +
          " cent(s)");
    }
    char snr[32];
    std::snprintf(snr, sizeof(snr), "%.1f", build.worstSnrDb);
    build.diagnostics.push_back(std::string("encoder round trip: worst SNR ") + snr +
                                " dB over " + std::to_string(build.samplesTranscoded) +
                                " sample(s) (decodeSpuAdpcm through the real decoder; 100 dB is the "
                                "silence convention)");
    if (build.psgInstruments > 0) {
      build.diagnostics.push_back(
          "PSG: " + std::to_string(psgToneRows) + " tone row(s) and " + std::to_string(psgNoiseRows) +
          " noise row(s) synthesised at 44100 Hz (the SBNK PSG record carries no wave; the tone is one "
          "168-sample band-limited period per duty, the noise is the DS 15-bit LFSR clocked at 32768 Hz, "
          "one-shot)");
    }
    if (silentRows > 0) {
      build.diagnostics.push_back(
          std::to_string(silentRows) +
          " silent row(s): use(s) whose drum/key-split key has no region share one 28-sample block of "
          "zeros (the DS region lookup finds no sample, so the hardware sounds nothing; a program number "
          "still exists so the importer can bake the note)");
    }
  }
  if (rateFieldDisagreements > 0) {
    build.diagnostics.push_back(std::to_string(rateFieldDisagreements) +
                                " wave(s) whose nominal Hz field disagrees with the timer rate law by "
                                "more than 100 cents; the timer (the hardware law) was used");
  }
  if (alternateLengthWaves > 0) {
    build.diagnostics.push_back(std::to_string(alternateLengthWaves) +
                                " wave(s) used the alternate (bit-31) sound-length form; the low bits "
                                "were used and the capsule check proved the reading");
  }
  if (build.usesUnresolved > 0) {
    build.diagnostics.push_back("unresolved: " + std::to_string(build.usesUnresolved) + " of " +
                                std::to_string(uses.size()) +
                                " use(s) could not be resolved (a use with no articulation is left at "
                                "model program -1)");
    for (const auto& [reason, count] : unresolvedReasons) {
      build.diagnostics.push_back("unresolved: " + std::to_string(count) + " use(s): " + reason);
    }
    for (const auto& [reason, count] : encodeFailures) {
      build.diagnostics.push_back("unresolved: " + std::to_string(count) + " use(s): " + reason);
    }
  }
  if (failedEncodes > 0) {
    build.diagnostics.push_back(std::to_string(failedEncodes) +
                                " use(s) resolved to a source that could not be encoded");
  }
  build.diagnostics.push_back("bank: " + std::to_string(build.bank.articulations.size()) +
                              " articulation(s) mapped 1:1 onto program numbers 0.." +
                              std::to_string(build.bank.articulations.size() == 0
                                                 ? 0
                                                 : build.bank.articulations.size() - 1) +
                              " (programMapIsPerSong; the importer bakes a 0xA1 per resolved "
                              "(program, key) pair)");
  if (heldDecayArticulations > 0) {
    build.diagnostics.push_back(
        "envelope: " + std::to_string(heldDecayArticulations) +
        " articulation(s) have a DS decay slower than any PS1 decay field (the DS decay byte 0 is a hold, "
        "0.2%/s) and are mapped to a hold at full level; the sequence's own 0xD1/0xD2 override them where "
        "it sets them (docs/121 §5.6)");
  }
  return result;
}

// ===================================================================================================
// THE CENSUS
// ===================================================================================================
Result<NdsBankCensus> censusNdsBanks(const Sdat& sdat) {
  Result<NdsBankCensus> result{};
  NdsBankCensus& census = result.value;
  if (!sdat.valid()) {
    result.error = Error{Code::BadSignature, "the SDAT archive is not valid, so it cannot be censused",
                         0};
    return result;
  }
  // Instrument types, counted PER BANK RECORD (the record is what a song's bank id addresses). CT reuses
  // 22 SBNK files under a second record, so the per-record count is the one the research doc reports
  // (1,848 slots); the distinct-file count is in the diagnostics, because the two differ.
  std::set<int> bankFileIds;
  std::set<int> bankRecordIds;
  int unreadableBankRecords = 0;  // names an SBNK-shaped file this parser refuses
  int dummyBankRecords = 0;       // names a placeholder (FF3's 72, FF4's 12 zero/garbage records)
  int emptySlots = 0;
  int unknownTypeSlots = 0;
  int singleNoteSubtypes = 0;
  std::map<int, int> unknownTypeCounts;
  std::map<int, CachedBank> bankCache;
  for (const SdatBankRecord& record : sdat.banks()) {
    if (!record.hasFile()) continue;
    const auto bytes = sdat.bankFile(record.index);
    if (bytes.empty() || !hasMagic(bytes, "SBNK")) {
      ++dummyBankRecords;
      continue;
    }
    const int fileId = static_cast<int>(record.fileId);
    CachedBank& cached = bankCache[fileId];
    if (!cached.parsedOnce) {
      cached.parsed = detail::parseSbnk(bytes);
      cached.parsedOnce = true;
    }
    if (!cached.parsed.ok) {
      ++unreadableBankRecords;
      census.diagnostics.push_back("bank record " + std::to_string(record.index) + " (file " +
                                   std::to_string(fileId) + "): " + cached.parsed.error);
      continue;
    }
    bankRecordIds.insert(record.index);
    bankFileIds.insert(fileId);
    const detail::NdsSbnk& bank = cached.parsed;
    census.instruments += static_cast<int>(bank.numInstruments);
    for (const detail::NdsInstrument& instrument : bank.instruments) {
      if (instrument.empty) {
        ++emptySlots;
        continue;
      }
    if (!instrument.implemented) {
      ++unknownTypeSlots;
      if (!instrument.error.empty()) {
        census.diagnostics.push_back("instrument type " + hexByte(static_cast<std::uint64_t>(instrument.type)) +
                                     " at slot " + std::to_string(instrument.recordIndex) +
                                     " could not be read: " + instrument.error);
      }
      ++unknownTypeCounts[instrument.type];
      continue;
    }
      switch (instrument.type) {
        case 0x02: ++census.psgToneInstruments; break;
        case 0x03: ++census.psgNoiseInstruments; break;
        case 0x10: ++census.drumInstruments; break;
        case 0x11: ++census.keySplitInstruments; break;
        default:
          // 0x01 and the rest of GBATEK's 1..15 family are single-note regions.
          ++census.sampleInstruments;
          if (instrument.type != 0x01) ++singleNoteSubtypes;
          break;
      }
    }
  }
  // `noiseInstruments` has no distinct population in this contract (types are 0x00..0x11, and PSG noise
  // is the only noise form), so it carries the same count as `psgNoiseInstruments` for a caller reading
  // either name. A build of the corpus has no unknown types, which is the interesting assertion.
  census.noiseInstruments = census.psgNoiseInstruments;
  census.otherInstruments = unknownTypeSlots;
  census.banks = static_cast<int>(bankRecordIds.size());
  census.unreadableBanks = unreadableBankRecords;

  // Wave archives, counted PER DISTINCT SWAR FILE: a WAR record that points at a zero-filled placeholder
  // (FF3 has 74, FF4 12) resolves to no SWAR and is not a wave archive. CT's WAR records reuse files, so
  // the distinct-file count is what the wave census is about.
  std::set<int> archiveFileIds;
  std::map<int, CachedArchive> archiveCache;
  int unreadableArchives = 0;   // a real SWAR shape that this parser refuses
  int unreadableWaves = 0;      // a wave record inside a parsed archive that is refused
  int dummyWarRecords = 0;      // names a placeholder (FF3's 74 zero-filled, FF4's 12)
  for (const SdatWaveArchiveRecord& record : sdat.waveArchives()) {
    if (!record.hasFile()) continue;
    const auto bytes = sdat.waveArchiveFile(record.index);
    if (bytes.empty() || !hasMagic(bytes, "SWAR")) {
      ++dummyWarRecords;
      continue;
    }
    const int fileId = static_cast<int>(record.fileId);
    if (!archiveFileIds.insert(fileId).second) continue;
    CachedArchive& cached = archiveCache[fileId];
    if (!cached.parsedOnce) {
      cached.parsed = detail::parseSwar(bytes);
      cached.parsedOnce = true;
    }
    if (!cached.parsed.ok) {
      ++unreadableArchives;
      census.diagnostics.push_back("wave archive record " + std::to_string(record.index) + " (file " +
                                   std::to_string(fileId) + "): " + cached.parsed.error);
      continue;
    }
    for (const detail::NdsWave& wave : cached.parsed.waves) {
      if (!wave.ok) {
        ++unreadableWaves;
        census.diagnostics.push_back("wave archive record " + std::to_string(record.index) +
                                     " wave " + std::to_string(&wave - cached.parsed.waves.data()) +
                                     ": " + wave.error);
        continue;
      }
      ++census.waves;
      switch (wave.waveType) {
        case 0: ++census.pcm8Waves; break;
        case 1: ++census.pcm16Waves; break;
        case 2: ++census.imaWaves; break;
        default: break;  // parseSwar already refuses an unknown type, so this cannot be reached
      }
      if (wave.looped) ++census.loopedWaves;
      census.sampleBytes += static_cast<std::uint32_t>(wave.payloadBytes);
    }
  }
  census.waveArchives = static_cast<int>(archiveFileIds.size());

  // ---- the audit lines: every population a table would otherwise leave unexplained -----------------
  census.diagnostics.push_back(
      "bank records: " + std::to_string(bankRecordIds.size()) + " real (" +
      std::to_string(bankFileIds.size()) + " distinct SBNK file(s)), " +
      std::to_string(dummyBankRecords) + " placeholder record(s) naming no SBNK, " +
      std::to_string(unreadableBankRecords) + " unreadable record(s)");
  census.diagnostics.push_back(
      "instrument slots: " + std::to_string(census.instruments) + " = " +
      std::to_string(census.sampleInstruments) + " single-note + " +
      std::to_string(census.drumInstruments) + " drum-set + " +
      std::to_string(census.keySplitInstruments) + " key-split + " +
      std::to_string(census.psgToneInstruments) + " PSG-tone + " +
      std::to_string(census.psgNoiseInstruments) + " PSG-noise + " +
      std::to_string(emptySlots) + " empty (type 0x00) + " + std::to_string(unknownTypeSlots) +
      " unknown");  // the unknown count is zero on the three fixture sets; it is named rather than dropped
  if (singleNoteSubtypes > 0) {
    census.diagnostics.push_back("single-note sub-types other than 0x01: " +
                                 std::to_string(singleNoteSubtypes) +
                                 " (accepted by GBATEK's fRecord<16 width)");
  }
  for (const auto& [type, count] : unknownTypeCounts) {
    census.diagnostics.push_back("unknown instrument type " + hexByte(static_cast<uint64_t>(type)) +
                                 ": " + std::to_string(count) + " slot(s), not counted as an "
                                 "implemented family");
  }
  census.diagnostics.push_back(
      "wave archives: " + std::to_string(census.waveArchives) + " distinct SWAR file(s), " +
      std::to_string(dummyWarRecords) + " placeholder record(s) naming no SWAR, " +
      std::to_string(unreadableArchives) + " unreadable archive(s), " + std::to_string(unreadableWaves) +
      " unreadable wave(s)");
  return result;
}

}  // namespace akseq::codec::nds
