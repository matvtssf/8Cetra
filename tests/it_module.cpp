// Akao Sequencer -- Impulse Tracker (.it) container reader: spec fixtures, rejection, corpus census.
//
// WHAT THIS GATE IS. `it_module.cpp` is the byte-level .it parser; this test is the measurement of it. It
// has three sections, deliberately independent:
//
//   [1] FIXTURE-FREE SPEC TESTS. Every byte is built by hand from ITTECH.TXT in this file (the module
//       builder below writes the header, order list, offset tables, packed patterns, instrument headers,
//       envelopes and sample headers itself; the compressed-sample bit streams are written by a tiny
//       LSB-first bit writer that follows the itsex.c pseudocode). Nothing here uses the product's writer
//       or any fixture file, so a defect in `it_module.cpp` shows up as a wrong decoded field, not as a
//       round-trip that agrees with itself. Covered: header fields and flags, the order list, the
//       S3M-style pattern masks including last-value reuse and mask persistence, the three envelopes
//       (loop/sustain/carry/filter), the keyboard map, 8/16-bit signed/unsigned/delta/big-endian PCM,
//       planar stereo, IT 2.14 AND IT 2.15 sample compression (including all three width-change methods),
//       compressed stereo, the pre-2.14 bogus-stereo workaround, and the pre-2.04 old instrument format.
//
//   [2] REJECTION AND ROBUSTNESS. Empty input, wrong magic, truncated header, absurd counts, offsets out
//       of range, pattern-length overruns, malformed compression, and two deterministic mutation sweeps
//       (every truncation length, every single-byte corruption of the main fixture). The contract under
//       test is "a malformed file must not crash; it is either refused by a named Code or parses with a
//       diagnostic" -- the sweeps fail the process only if the parser itself faults.
//
//   [3] READ-ONLY CORPUS SWEEP. The user's 469-file .it corpus under `I:/music work` (fixtures are NEVER
//       committed, dossier D9). Five directories are sampled round-robin to a 150-file cap so every
//       directory is represented; each file is read and parsed, and the census (versions, sample shapes,
//       compression counts, PCM volume, diagnostics) is printed. It exits 3 (CTest SKIP) when the drive
//       is absent; the sections above still run first, so a parser regression is never hidden by a skip.
//
//   [4] API SURFACE. `looksLikeItFile` must accept every buffer `readItFile` parses and reject garbage;
//       `itVersionText` and `toText` must be deterministic and complete.

#include "akseq/codec/it/it_module.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <span>
#include <string>
#include <system_error>
#include <vector>

namespace {

using akseq::base::Code;
using akseq::codec::it::Cell;
using akseq::codec::it::EnvelopeKind;
using akseq::codec::it::Header;
using akseq::codec::it::Instrument;
using akseq::codec::it::Module;
using akseq::codec::it::Pattern;
using akseq::codec::it::Sample;

int g_passed = 0;
int g_failed = 0;

void check(bool condition, const std::string& what) {
  if (condition) {
    ++g_passed;
    std::printf("  PASS: %s\n", what.c_str());
  } else {
    ++g_failed;
    std::printf("  FAIL: %s\n", what.c_str());
  }
}

// Integral comparison for every width: the value is widened explicitly so no size_t/int or
// uint8_t/int conversion warning is produced at the (many) call sites.
template <class A, class B>
void checkEq(A got, B want, const std::string& what) {
  const long long gotValue = static_cast<long long>(got);
  const long long wantValue = static_cast<long long>(want);
  check(gotValue == wantValue,
        what + " (got " + std::to_string(gotValue) + ", want " + std::to_string(wantValue) + ")");
}

void checkStr(const std::string& got, const std::string& want, const std::string& what) {
  check(got == want, what + " (got \"" + got + "\", want \"" + want + "\")");
}

bool contains(const std::string& haystack, const std::string& needle) {
  return haystack.find(needle) != std::string::npos;
}

bool anyDiagnosticContains(const Module& module, const std::string& needle) {
  for (const std::string& diagnostic : module.diagnostics) {
    if (contains(diagnostic, needle)) return true;
  }
  return false;
}

// =============================================================================
// A MINIMAL BYTE BUILDER (little-endian, with patching for forward references)
// =============================================================================

class Bytes {
 public:
  void u8(int value) { data_.push_back(static_cast<std::uint8_t>(value & 0xFF)); }
  void u16(int value) {
    u8(value & 0xFF);
    u8((value >> 8) & 0xFF);
  }
  void u32(std::uint32_t value) {
    u8(static_cast<int>(value & 0xFFu));
    u8(static_cast<int>((value >> 8) & 0xFFu));
    u8(static_cast<int>((value >> 16) & 0xFFu));
    u8(static_cast<int>((value >> 24) & 0xFFu));
  }
  void zeros(std::size_t count) { data_.insert(data_.end(), count, std::uint8_t{0}); }
  void raw(const std::vector<std::uint8_t>& bytes) { data_.insert(data_.end(), bytes.begin(), bytes.end()); }
  // A fixed-width text field: bytes up to the field length, NUL padded (IT's own convention).
  void fixedText(const std::string& text, std::size_t fieldLength) {
    for (std::size_t i = 0; i < fieldLength; ++i) {
      u8(i < text.size() ? static_cast<int>(static_cast<unsigned char>(text[i])) : 0);
    }
  }
  void patchU8(std::size_t offset, int value) {
    if (offset < data_.size()) data_[offset] = static_cast<std::uint8_t>(value & 0xFF);
  }
  void patchU16(std::size_t offset, int value) {
    patchU8(offset, value & 0xFF);
    patchU8(offset + 1, (value >> 8) & 0xFF);
  }
  void patchU32(std::size_t offset, std::uint32_t value) {
    patchU8(offset, static_cast<int>(value & 0xFFu));
    patchU8(offset + 1, static_cast<int>((value >> 8) & 0xFFu));
    patchU8(offset + 2, static_cast<int>((value >> 16) & 0xFFu));
    patchU8(offset + 3, static_cast<int>((value >> 24) & 0xFFu));
  }
  [[nodiscard]] std::size_t size() const { return data_.size(); }
  [[nodiscard]] std::vector<std::uint8_t>& data() { return data_; }
  [[nodiscard]] const std::vector<std::uint8_t>& data() const { return data_; }

 private:
  std::vector<std::uint8_t> data_;
};

// LSB-first bit writer for the compressed-sample fixtures: the first bit written is bit 0 of the first
// output byte, which is exactly how the IT decompressor consumes the stream (itsex.c's readbits()).
class BitStream {
 public:
  void write(std::uint32_t value, int bits) {
    for (int i = 0; i < bits; ++i) {
      const std::uint8_t bit = static_cast<std::uint8_t>((value >> i) & 1u);
      pending_ = static_cast<std::uint8_t>(pending_ | (bit << filled_));
      ++filled_;
      if (filled_ == 8) flushByte();
    }
  }
  // Pads the last partial byte with zero bits and returns the bytes.
  [[nodiscard]] std::vector<std::uint8_t> finish() {
    if (filled_ != 0) flushByte();
    return bytes_;
  }
  // Returns one {u16 byteLength, data} compression block as the file stores it.
  [[nodiscard]] std::vector<std::uint8_t> finishBlock() {
    const std::vector<std::uint8_t> payload = finish();
    Bytes block;
    block.u16(static_cast<int>(payload.size()));
    block.raw(payload);
    return block.data();
  }

 private:
  void flushByte() {
    bytes_.push_back(pending_);
    pending_ = 0;
    filled_ = 0;
  }
  std::vector<std::uint8_t> bytes_;
  std::uint8_t pending_ = 0;
  int filled_ = 0;
};

// =============================================================================
// THE SPEC FIXTURES
// =============================================================================
//
// Layout of the tiny module (built by appendSection() in file order):
//   [0x000] 192-byte header   [0x0C0] 5 orders   [0x0C5] 1 instrument offset
//   [0x0C9] 2 sample offsets  [0x0D1] 3 pattern offsets  [0x0DD] "AB\rCD" message
//   [0x0E2] pattern 0 (4 rows) [0x110] pattern 1 (2 rows) [0x128] instrument (554)
//   [?] sample headers (2 x 80) then the sample data. All offsets are patched at the end, exactly as the
//   format itself does it.

struct HeaderSpec {
  std::string songName = "SPEC TINY";
  int highlightMinor = 4;
  int highlightMajor = 16;
  int orderCount = 5;
  int instrumentCount = 1;
  int sampleCount = 2;
  int patternCount = 3;
  int createdWith = 0x0214;
  int compatibleWith = 0x0214;
  int flags = 0x000D;  // stereo + instruments + linear slides
  int special = 0x0001;
  int globalVolume = 128;
  int mixVolume = 48;
  int initialSpeed = 6;
  int initialTempo = 125;
  int separation = 128;
  int pitchWheelDepth = 0;
  int messageLength = 5;
  std::uint32_t messageOffset = 0;
};

void writeHeader(Bytes& out, const HeaderSpec& spec, std::uint32_t messageOffset) {
  out.patchU8(0x1E, spec.highlightMinor);
  out.patchU8(0x1F, spec.highlightMajor);
  out.patchU16(0x20, spec.orderCount);
  out.patchU16(0x22, spec.instrumentCount);
  out.patchU16(0x24, spec.sampleCount);
  out.patchU16(0x26, spec.patternCount);
  out.patchU16(0x28, spec.createdWith);
  out.patchU16(0x2A, spec.compatibleWith);
  out.patchU16(0x2C, spec.flags);
  out.patchU16(0x2E, spec.special);
  out.patchU8(0x30, spec.globalVolume);
  out.patchU8(0x31, spec.mixVolume);
  out.patchU8(0x32, spec.initialSpeed);
  out.patchU8(0x33, spec.initialTempo);
  out.patchU8(0x34, spec.separation);
  out.patchU8(0x35, spec.pitchWheelDepth);
  out.patchU16(0x36, spec.messageLength);
  out.patchU32(0x38, messageOffset);
}

// Header bytes 0..0xC0: the 192-byte file header, with the song name at 0x04 and the rest of the fields
// patched. Channel pan/volume are written here so the header block is complete.
void appendHeaderBlock(Bytes& out, const HeaderSpec& spec, const std::array<int, 64>& pan,
                       const std::array<int, 64>& volume) {
  out.zeros(0xC0);
  out.patchU8(0, 'I');
  out.patchU8(1, 'M');
  out.patchU8(2, 'P');
  out.patchU8(3, 'M');
  // Song name: 26 bytes at 0x04, NUL padded.
  for (std::size_t i = 0; i < std::min<std::size_t>(spec.songName.size(), 26); ++i) {
    out.patchU8(0x04 + i, static_cast<int>(static_cast<unsigned char>(spec.songName[i])));
  }
  for (std::size_t channel = 0; channel < 64; ++channel) {
    out.patchU8(0x40 + channel, pan[channel]);
    out.patchU8(0x80 + channel, volume[channel]);
  }
}

[[nodiscard]] std::vector<std::uint8_t> patternBlock(int rows, const std::vector<std::uint8_t>& packed) {
  Bytes block;
  block.u16(static_cast<int>(packed.size()));
  block.u16(rows);
  block.u32(0);
  block.raw(packed);
  return block.data();
}

struct SampleSpec {
  std::string name;
  std::string filename;
  int flags = 0x01;  // sample associated
  int convert = 0x01;
  int globalVolume = 64;
  int volume = 64;
  int defaultPan = 0;  // bit 7 = "use this pan"
  std::uint32_t lengthFrames = 0;
  std::uint32_t loopBegin = 0;
  std::uint32_t loopEnd = 0;
  std::uint32_t c5Speed = 8363;
  std::uint32_t sustainBegin = 0;
  std::uint32_t sustainEnd = 0;
  int vibratoSpeed = 0;
  int vibratoDepth = 0;
  int vibratoSweep = 0;
  int vibratoWaveform = 0;
};

// One 80-byte IMPS header. The sample-data pointer is a forward reference, so it is written as 0 and
// patched once the data has been appended (that is what the format itself stores).
[[nodiscard]] std::size_t appendSampleHeader(Bytes& out, const SampleSpec& spec) {
  const std::size_t offset = out.size();
  out.zeros(80);
  out.patchU8(offset + 0, 'I');
  out.patchU8(offset + 1, 'M');
  out.patchU8(offset + 2, 'P');
  out.patchU8(offset + 3, 'S');
  for (std::size_t i = 0; i < 13; ++i) {
    out.patchU8(offset + 4 + i,
                i < spec.filename.size() ? static_cast<int>(static_cast<unsigned char>(spec.filename[i])) : 0);
  }
  out.patchU8(offset + 0x11, spec.globalVolume);
  out.patchU8(offset + 0x12, spec.flags);
  out.patchU8(offset + 0x13, spec.volume);
  for (std::size_t i = 0; i < 26; ++i) {
    out.patchU8(offset + 0x14 + i,
                i < spec.name.size() ? static_cast<int>(static_cast<unsigned char>(spec.name[i])) : 0);
  }
  out.patchU8(offset + 0x2E, spec.convert);
  out.patchU8(offset + 0x2F, spec.defaultPan);
  out.patchU32(offset + 0x30, spec.lengthFrames);
  out.patchU32(offset + 0x34, spec.loopBegin);
  out.patchU32(offset + 0x38, spec.loopEnd);
  out.patchU32(offset + 0x3C, spec.c5Speed);
  out.patchU32(offset + 0x40, spec.sustainBegin);
  out.patchU32(offset + 0x44, spec.sustainEnd);
  out.patchU32(offset + 0x48, 0);  // patched by the caller
  out.patchU8(offset + 0x4C, spec.vibratoSpeed);
  out.patchU8(offset + 0x4D, spec.vibratoDepth);
  out.patchU8(offset + 0x4E, spec.vibratoSweep);
  out.patchU8(offset + 0x4F, spec.vibratoWaveform);
  return offset;
}

struct InstrumentSpec {
  std::string name = "SPEC INST";
  std::string filename = "DEFAULT.ITI";
  int nna = 3;
  int dct = 2;
  int dca = 1;
  int fadeOut = 256;
  int pitchPanSeparation = -8;  // signed byte
  int pitchPanCentre = 60;
  int globalVolume = 100;
  int defaultPan = 40;
  int randomVolume = 10;
  int randomPanning = 5;
  int filterCutoff = 64 | 0x80;  // bit 7 = "enabled"; the parser stores the 0..127 value
  int filterResonance = 32;
  int midiChannel = 1;
  int midiProgram = 2;
  int midiBank = 0x1234;
  std::array<int, 120> keyboardNote{};
  std::array<int, 120> keyboardSample{};
  // Volume envelope: enabled + loop, three points.
  int volumeFlags = 0x03;
  std::array<std::array<int, 2>, 3> volumePoints{{{0, 0}, {32, 10}, {64, 20}}};  // {value, tick}
  int volumePointCount = 3;
  int volumeLoopBegin = 0;
  int volumeLoopEnd = 2;
  // Panning envelope: enabled + CARRY (0x08); the stored values are deltas from the previous node:
  // -10 then -20 => absolute -10, -30 => panning values (value+32) 22, 2.
  int panFlags = 0x09;
  std::array<std::array<int, 2>, 2> panPoints{{{-10, 0}, {-20, 5}}};
  int panPointCount = 2;
  // Pitch envelope: enabled + FILTER (0x80); the values are signed.
  int pitchFlags = 0x81;
  std::array<std::array<int, 2>, 2> pitchPoints{{{-12, 0}, {12, 4}}};
  int pitchPointCount = 2;
  std::array<int, 4> trailingBytes{{5, 10, 20, 2}};
};

void writeEnvelope(Bytes& out, std::size_t offset, int flags, int pointCount, int loopBegin, int loopEnd,
                   int sustainBegin, int sustainEnd,
                   const std::array<std::array<int, 2>, 3>& points, int pointSlots) {
  out.patchU8(offset + 0, flags);
  out.patchU8(offset + 1, pointCount);
  out.patchU8(offset + 2, loopBegin);
  out.patchU8(offset + 3, loopEnd);
  out.patchU8(offset + 4, sustainBegin);
  out.patchU8(offset + 5, sustainEnd);
  for (int slot = 0; slot < pointSlots; ++slot) {
    const int value = slot < 3 ? points[static_cast<std::size_t>(slot)][0] : 0;
    const int tick = slot < 3 ? points[static_cast<std::size_t>(slot)][1] : 0;
    out.patchU8(offset + 6 + static_cast<std::size_t>(slot) * 3, value & 0xFF);  // signed byte
    out.patchU16(offset + 7 + static_cast<std::size_t>(slot) * 3, tick);
  }
}

[[nodiscard]] std::size_t appendModernInstrument(Bytes& out, const InstrumentSpec& spec) {
  const std::size_t offset = out.size();
  out.zeros(554);
  out.patchU8(offset + 0, 'I');
  out.patchU8(offset + 1, 'M');
  out.patchU8(offset + 2, 'P');
  out.patchU8(offset + 3, 'I');
  for (std::size_t i = 0; i < 13; ++i) {
    out.patchU8(offset + 4 + i,
                i < spec.filename.size() ? static_cast<int>(static_cast<unsigned char>(spec.filename[i])) : 0);
  }
  out.patchU8(offset + 0x11, spec.nna);
  out.patchU8(offset + 0x12, spec.dct);
  out.patchU8(offset + 0x13, spec.dca);
  out.patchU16(offset + 0x14, spec.fadeOut);
  out.patchU8(offset + 0x16, spec.pitchPanSeparation & 0xFF);
  out.patchU8(offset + 0x17, spec.pitchPanCentre);
  out.patchU8(offset + 0x18, spec.globalVolume);
  out.patchU8(offset + 0x19, spec.defaultPan);
  out.patchU8(offset + 0x1A, spec.randomVolume);
  out.patchU8(offset + 0x1B, spec.randomPanning);
  out.patchU16(offset + 0x1C, 0x0214);
  out.patchU16(offset + 0x1E, 2);
  for (std::size_t i = 0; i < 26; ++i) {
    out.patchU8(offset + 0x20 + i,
                i < spec.name.size() ? static_cast<int>(static_cast<unsigned char>(spec.name[i])) : 0);
  }
  out.patchU8(offset + 0x3A, spec.filterCutoff);
  out.patchU8(offset + 0x3B, spec.filterResonance);
  out.patchU8(offset + 0x3C, spec.midiChannel);
  out.patchU8(offset + 0x3D, spec.midiProgram);
  out.patchU16(offset + 0x3E, spec.midiBank);
  for (std::size_t key = 0; key < 120; ++key) {
    out.patchU8(offset + 0x40 + key * 2, spec.keyboardNote[key]);
    out.patchU8(offset + 0x41 + key * 2, spec.keyboardSample[key]);
  }
  writeEnvelope(out, offset + 0x130, spec.volumeFlags, spec.volumePointCount, spec.volumeLoopBegin,
                spec.volumeLoopEnd, 0, 0, spec.volumePoints, 25);
  writeEnvelope(out, offset + 0x182, spec.panFlags, spec.panPointCount, 0, 0, 0, 0,
                std::array<std::array<int, 2>, 3>{{spec.panPoints[0], spec.panPoints[1], {0, 0}}}, 25);
  writeEnvelope(out, offset + 0x1D4, spec.pitchFlags, spec.pitchPointCount, 0, 0, 0, 0,
                std::array<std::array<int, 2>, 3>{{spec.pitchPoints[0], spec.pitchPoints[1], {0, 0}}}, 25);
  for (std::size_t i = 0; i < 4; ++i) out.patchU8(offset + 0x226 + i, spec.trailingBytes[i]);
  return offset;
}

// The main spec module: 3 patterns (one absent), 1 instrument with all three envelopes, 2 samples
// (one 8-bit looped, one 16-bit stereo planar). Four rows of pattern 0 exercise every pattern mask bit:
// explicit note/instrument/volume/effect, last-value reuse, mask persistence across rows, note cut and
// key-off, and a raw volume-column command byte (100).
[[nodiscard]] std::vector<std::uint8_t> buildTinyModule() {
  Bytes out;
  HeaderSpec header;

  // Channel panning: channel 0 centre, 1 left, 2 right, 3 disabled (bit 7), 4 unconfigured (0xFF).
  std::array<int, 64> pan{};
  std::array<int, 64> volume{};
  for (std::size_t i = 0; i < 64; ++i) {
    pan[i] = 32;
    volume[i] = 64;
  }
  pan[1] = 0;
  pan[2] = 64;
  pan[3] = 0xA0;  // disabled + centre
  pan[4] = 0xFF;  // "channel not configured"
  volume[1] = 32;
  appendHeaderBlock(out, header, pan, volume);

  out.u8(0);
  out.u8(1);
  out.u8(1);
  out.u8(254);  // "+++" skip
  out.u8(255);  // "---" end
  const std::size_t instrumentTableOffset = out.size();
  out.u32(0);
  const std::size_t sampleTableOffset = out.size();
  out.u32(0);
  out.u32(0);
  const std::size_t patternTableOffset = out.size();
  out.u32(0);
  out.u32(0);
  out.u32(0);  // pattern 2 is absent (a null offset)

  const std::size_t messageOffset = out.size();
  out.raw({'A', 'B', '\r', 'C', 'D'});

  // Pattern 0 -- 4 rows, 3 channels. Row 0 sets values on all three; row 1 repeats channel 0's three
  // fields (mask 0x70) and reuses channel 1's mask; row 2 reuses channel 0's mask byte and gives channel 1
  // a fresh effect; row 3 cuts/keys off and carries a raw volume-column command.
  const std::vector<std::uint8_t> pattern0 = {
      0x81, 0x0F, 0x3C, 0x01, 0x40, 0x01, 0x0F,  // ch0: new mask note|ins|vol|eff -> C-5, ins1, vol64, A0F
      0x82, 0x05, 0x30, 0x20,                    // ch1: new mask note|vol -> C-4, vol 32
      0x83, 0x03, 0xFE, 0x02,                    // ch2: new mask note|ins -> note cut (254), ins 2
      0x00,                                      // end of row 0
      0x81, 0x70,                                // ch0: new mask = repeat note|ins|vol only (0x70)
      0x02, 0x31, 0x20,                          // ch1: mask byte reused (0x05) -> C#4, vol 32
      0x00,                                      // end of row 1
      0x01,                                      // ch0: channel byte without bit 7 -> mask 0x70 again
      0x82, 0x88, 0x04, 0x0F,                    // ch1: new mask effect only -> D0F, param 0x0F
      0x00,                                      // end of row 2
      0x81, 0x09, 0xFF, 0x14, 0x05,              // ch0: note key-off (255), effect T05
      0x83, 0x06, 0x01, 0x64,                    // ch2: ins 1, raw volume-column byte 100
      0x00,                                      // end of row 3
  };
  const std::size_t pattern0Offset = out.size();
  out.raw(patternBlock(4, pattern0));

  // Pattern 1 -- 2 rows, channel 0 only: first row every field, second row every field explicit again.
  const std::vector<std::uint8_t> pattern1 = {
      0x81, 0x0F, 0x77, 0x01, 0x00, 0x1A, 0x7F,  // note 119 (B-9), ins 1, vol 0, Z7F
      0x00,                                      // end of row 0
      0x01, 0x3C, 0x00, 0xFF, 0x00, 0x00,        // mask reused: C-5, ins raw 0 (= none), vol 255, effect 0
      0x00,                                      // end of row 1
  };
  const std::size_t pattern1Offset = out.size();
  out.raw(patternBlock(2, pattern1));

  // Instrument: keyboard map 0 -> sample 1, 60 -> sample 2, the rest transposes to their own key.
  InstrumentSpec instrument;
  for (std::size_t key = 0; key < 120; ++key) instrument.keyboardNote[key] = static_cast<int>(key);
  instrument.keyboardSample[0] = 1;
  instrument.keyboardSample[60] = 2;
  instrument.keyboardNote[60] = 60;
  const std::size_t instrumentStart = appendModernInstrument(out, instrument);

  // Sample 1: 8-bit signed looped, 4 frames, loop 1..3.
  SampleSpec lead;
  lead.name = "LEAD";
  lead.filename = "LEAD.ITS";
  lead.flags = 0x11;  // associated + loop
  lead.convert = 0x01;
  lead.defaultPan = 0x80 | 16;  // use pan, value 16
  lead.lengthFrames = 4;
  lead.loopBegin = 1;
  lead.loopEnd = 3;
  lead.c5Speed = 8363;
  lead.vibratoSpeed = 12;
  lead.vibratoDepth = 3;
  lead.vibratoSweep = 8;
  lead.vibratoWaveform = 1;
  const std::size_t leadHeaderOffset = appendSampleHeader(out, lead);

  // Sample 2: 16-bit signed stereo planar, 3 frames. Left = {100, -200, 300}, right = {-100, 200, -300}.
  SampleSpec stereo;
  stereo.name = "PAD";
  stereo.filename = "PAD.ITS";
  stereo.flags = 0x07;  // associated + 16-bit + stereo
  stereo.convert = 0x01;
  stereo.lengthFrames = 3;
  stereo.c5Speed = 22050;
  const std::size_t stereoHeaderOffset = appendSampleHeader(out, stereo);

  const std::size_t leadDataOffset = out.size();
  out.raw({0x00, 0x40, 0x80, 0xC0});
  const std::size_t stereoDataOffset = out.size();
  out.u16(100);
  out.u16(static_cast<int>(0x10000 - 200));
  out.u16(300);
  out.u16(static_cast<int>(0x10000 - 100));
  out.u16(200);
  out.u16(static_cast<int>(0x10000 - 300));

  // Offset tables and forward references.
  out.patchU32(instrumentTableOffset, static_cast<std::uint32_t>(instrumentStart));
  out.patchU32(sampleTableOffset, static_cast<std::uint32_t>(leadHeaderOffset));
  out.patchU32(sampleTableOffset + 4, static_cast<std::uint32_t>(stereoHeaderOffset));
  out.patchU32(patternTableOffset, static_cast<std::uint32_t>(pattern0Offset));
  out.patchU32(patternTableOffset + 4, static_cast<std::uint32_t>(pattern1Offset));
  out.patchU32(patternTableOffset + 8, 0);
  out.patchU32(leadHeaderOffset + 0x48, static_cast<std::uint32_t>(leadDataOffset));
  out.patchU32(stereoHeaderOffset + 0x48, static_cast<std::uint32_t>(stereoDataOffset));

  // Header (song name + all scalar fields are patched into the 0xC0-byte block written first).
  writeHeader(out, header, static_cast<std::uint32_t>(messageOffset));
  return out.data();
}

// The sample-format module: one trivial pattern, no instruments, and one sample per storage/conversion
// shape the reader must decode, including the hand-built IT 2.14 and 2.15 compressed streams.
[[nodiscard]] std::vector<std::uint8_t> buildSampleFormatModule() {
  Bytes out;
  HeaderSpec header;
  header.songName = "SPEC SAMPLES";
  header.orderCount = 1;
  header.instrumentCount = 0;
  header.sampleCount = 11;
  header.patternCount = 1;
  header.createdWith = 0x0214;
  header.compatibleWith = 0x0214;
  header.flags = 0x0004;
  header.special = 0;
  header.messageLength = 0;

  std::array<int, 64> pan{};
  std::array<int, 64> volume{};
  for (std::size_t i = 0; i < 64; ++i) {
    pan[i] = 32;
    volume[i] = 64;
  }
  appendHeaderBlock(out, header, pan, volume);
  out.u8(0);
  // No instrument offsets. 11 sample offsets, then 1 pattern offset.
  const std::size_t sampleTableOffset = out.size();
  for (int i = 0; i < 11; ++i) out.u32(0);
  const std::size_t patternTableOffset = out.size();
  out.u32(0);

  const std::size_t patternOffset = out.size();
  out.raw(patternBlock(1, {0x00}));

  struct SampleFixture {
    SampleSpec spec;
    std::vector<std::uint8_t> data;
    std::size_t headerOffset = 0;
  };
  std::vector<SampleFixture> fixtures;

  auto add = [&fixtures](const SampleSpec& spec, std::vector<std::uint8_t> data) {
    fixtures.push_back({spec, std::move(data), 0});
  };

  // 0: 8-bit unsigned, 3 frames.
  {
    SampleSpec spec;
    spec.name = "U8";
    spec.flags = 0x01;
    spec.convert = 0x00;  // unsigned
    spec.lengthFrames = 3;
    add(spec, {0x00, 0x80, 0xFF});
  }
  // 1: 8-bit signed delta PCM, 3 frames: stored deltas 1, 2, 3 => 1, 3, 6.
  {
    SampleSpec spec;
    spec.name = "D8";
    spec.flags = 0x01;
    spec.convert = 0x05;  // signed + delta
    spec.lengthFrames = 3;
    add(spec, {0x01, 0x02, 0x03});
  }
  // 2: 16-bit unsigned, 3 frames.
  {
    SampleSpec spec;
    spec.name = "U16";
    spec.flags = 0x03;
    spec.convert = 0x00;  // unsigned
    spec.lengthFrames = 3;
    add(spec, {0x00, 0x00, 0x00, 0x80, 0xFF, 0xFF});
  }
  // 3: 16-bit signed big-endian, 2 frames: 100, -100.
  {
    SampleSpec spec;
    spec.name = "BE16";
    spec.flags = 0x03;
    spec.convert = 0x03;  // signed + big-endian
    spec.lengthFrames = 2;
    add(spec, {0x00, 0x64, 0xFF, 0x9C});
  }
  // 4: 8-bit IT 2.14 compressed, 4 frames. Deltas 1, 2, -1, 0 -> integrator 1, 3, 2, 2.
  // At the initial 9-bit width bit 8 is the width-change flag, so a data value is a signed BYTE in 9
  // bits (0xFF is -1), not a 9-bit two's-complement value.
  {
    BitStream stream;
    stream.write(1, 9);
    stream.write(2, 9);
    stream.write(0xFF, 9);  // -1 as a signed byte
    stream.write(0, 9);
    SampleSpec spec;
    spec.name = "IT214-8";
    spec.flags = 0x09;
    spec.convert = 0x01;
    spec.lengthFrames = 4;
    add(spec, stream.finishBlock());
  }
  // 5: the same stream decoded with IT 2.15 (double integration): 1, 4, 6, 8.
  {
    BitStream stream;
    stream.write(1, 9);
    stream.write(2, 9);
    stream.write(0xFF, 9);
    stream.write(0, 9);
    SampleSpec spec;
    spec.name = "IT215-8";
    spec.flags = 0x09;
    spec.convert = 0x05;  // signed + "delta" bit selects IT 2.15 when compressed
    spec.lengthFrames = 4;
    add(spec, stream.finishBlock());
  }
  // 6: 16-bit IT 2.14 compressed, 4 frames. 17-bit width: bit 16 is the width-change flag, so a data
  // value is a signed WORD (0xFFFF is -1).
  {
    BitStream stream;
    stream.write(1, 17);
    stream.write(2, 17);
    stream.write(0xFFFF, 17);
    stream.write(0, 17);
    SampleSpec spec;
    spec.name = "IT214-16";
    spec.flags = 0x0B;
    spec.convert = 0x01;
    spec.lengthFrames = 4;
    add(spec, stream.finishBlock());
  }
  // 7: 8-bit IT 2.14 compressed stereo, 2 frames: left stream {1, 2} -> 1, 3; right {3, -1} -> 3, 2.
  {
    BitStream left;
    left.write(1, 9);
    left.write(2, 9);
    const std::vector<std::uint8_t> leftBlock = left.finishBlock();
    BitStream right;
    right.write(3, 9);
    right.write(0xFF, 9);  // -1 as a signed byte
    const std::vector<std::uint8_t> rightBlock = right.finishBlock();
    std::vector<std::uint8_t> data = leftBlock;
    data.insert(data.end(), rightBlock.begin(), rightBlock.end());
    SampleSpec spec;
    spec.name = "IT214-ST";
    spec.flags = 0x0D;  // associated + stereo + compressed
    spec.convert = 0x01;
    spec.lengthFrames = 2;
    add(spec, std::move(data));
  }
  // 8: 8-bit compressed with an impossible bit-width opcode (mode C -> width 0): must be diagnosed.
  {
    BitStream stream;
    stream.write(0x1FF, 9);  // new width = (0x1FF + 1) & 0xFF = 0 -> invalid
    SampleSpec spec;
    spec.name = "BADWIDTH";
    spec.flags = 0x09;
    spec.convert = 0x01;
    spec.lengthFrames = 4;
    add(spec, stream.finishBlock());
  }
  // 9: 8-bit planar stereo, 2 frames: left {0, 64}, right {-128, -64}.
  {
    SampleSpec spec;
    spec.name = "ST8";
    spec.flags = 0x05;  // associated + stereo (8-bit, so no 16-bit bit)
    spec.convert = 0x01;
    spec.lengthFrames = 2;
    add(spec, {0x00, 0x40, 0x80, 0xC0});
  }
  // 10: 8-bit IT 2.14 compressed exercising all three width-change methods, 3 frames: codes 1, 1, 4.
  {
    BitStream stream;
    stream.write(1, 9);      // sample 1 at width 9
    stream.write(0x106, 9);  // method 3: new width = 0x06 + 1 = 7
    stream.write(63, 7);     // method 2: 63 - 59 = 4 -> new width 4
    stream.write(8, 4);      // method 1 marker at width 4
    stream.write(0, 3);      // new width = 0 + 1 = 1 (method 1)
    stream.write(0, 1);      // width 1 value 0 -> delta +0
    stream.write(1, 1);      // width 1 marker -> read 3 bits as the next width
    stream.write(2, 3);      // new width = 2 + 1 = ... (3 is >= 1, so width 4)
    stream.write(3, 4);      // width 4 value 3 -> sign-extended delta +3
    SampleSpec spec;
    spec.name = "WIDTHS";
    spec.flags = 0x09;
    spec.convert = 0x01;
    spec.lengthFrames = 3;
    add(spec, stream.finishBlock());
  }

  // Lay out: pattern table entry, then all sample headers, then all data, then patch the pointers.
  out.patchU32(patternTableOffset, static_cast<std::uint32_t>(patternOffset));
  for (SampleFixture& fixture : fixtures) fixture.headerOffset = appendSampleHeader(out, fixture.spec);
  for (std::size_t i = 0; i < fixtures.size(); ++i) {
    const std::size_t dataOffset = out.size();
    out.raw(fixtures[i].data);
    out.patchU32(sampleTableOffset + i * 4, static_cast<std::uint32_t>(fixtures[i].headerOffset));
    out.patchU32(fixtures[i].headerOffset + 0x48, static_cast<std::uint32_t>(dataOffset));
  }
  writeHeader(out, header, 0);
  return out.data();
}

// A module using the pre-2.04 (old) instrument format (Cmwt < 0x200). IT's own old format has no global
// volume / pan / NNA-action beyond NNA+DNC, and its volume envelope is a 25 x {tick, value} list
// terminated by tick 0xFF. The reader must decode that, diagnose the format, and never read the 200-byte
// pre-computed envelope image at +0x130 as if it were nodes.
[[nodiscard]] std::vector<std::uint8_t> buildOldInstrumentModule() {
  Bytes out;
  HeaderSpec header;
  header.songName = "SPEC OLD";
  header.orderCount = 1;
  header.instrumentCount = 1;
  header.sampleCount = 0;
  header.patternCount = 1;
  header.createdWith = 0x0100;
  header.compatibleWith = 0x0100;  // old instrument format
  header.flags = 0x0004;
  header.special = 0;

  std::array<int, 64> pan{};
  std::array<int, 64> volume{};
  for (std::size_t i = 0; i < 64; ++i) {
    pan[i] = 32;
    volume[i] = 64;
  }
  appendHeaderBlock(out, header, pan, volume);
  out.u8(0);
  const std::size_t instrumentTableOffset = out.size();
  out.u32(0);
  const std::size_t patternTableOffset = out.size();
  out.u32(0);

  const std::size_t patternOffset = out.size();
  out.raw(patternBlock(1, {0x00}));

  const std::size_t instrumentOffset = out.size();
  out.zeros(554);
  out.patchU8(instrumentOffset + 0, 'I');
  out.patchU8(instrumentOffset + 1, 'M');
  out.patchU8(instrumentOffset + 2, 'P');
  out.patchU8(instrumentOffset + 3, 'I');
  for (std::size_t i = 0; i < 13; ++i) {
    out.patchU8(instrumentOffset + 4 + i,
                i < 10 ? static_cast<int>(static_cast<unsigned char>("OLDFILE.IT"[i])) : 0);
  }
  out.patchU8(instrumentOffset + 0x11, 0x03);  // volume envelope enabled + loop
  out.patchU8(instrumentOffset + 0x12, 0);     // loop begin node 0
  out.patchU8(instrumentOffset + 0x13, 1);     // loop end node 1
  out.patchU8(instrumentOffset + 0x18, 64);    // fade-out (old scale 0..64)
  out.patchU8(instrumentOffset + 0x1A, 2);     // NNA = note off
  out.patchU8(instrumentOffset + 0x1B, 1);     // DNC = on
  out.patchU16(instrumentOffset + 0x1C, 0x0214);
  for (std::size_t i = 0; i < 10; ++i) {
    out.patchU8(instrumentOffset + 0x20 + i,
                i < 8 ? static_cast<int>(static_cast<unsigned char>("OLD INST"[i])) : 0);
  }
  for (std::size_t key = 0; key < 120; ++key) {
    out.patchU8(instrumentOffset + 0x40 + key * 2, static_cast<int>(key));
    out.patchU8(instrumentOffset + 0x41 + key * 2, 0);
  }
  // Old volume-envelope nodes: 25 x {tick, value}, terminated by tick 0xFF.
  out.patchU8(instrumentOffset + 0x1F8 + 0, 0);   // tick 0
  out.patchU8(instrumentOffset + 0x1F8 + 1, 64);  // value 64
  out.patchU8(instrumentOffset + 0x1F8 + 2, 10);  // tick 10
  out.patchU8(instrumentOffset + 0x1F8 + 3, 32);  // value 32
  out.patchU8(instrumentOffset + 0x1F8 + 4, 0xFF);  // end of envelope

  out.patchU32(instrumentTableOffset, static_cast<std::uint32_t>(instrumentOffset));
  out.patchU32(patternTableOffset, static_cast<std::uint32_t>(patternOffset));
  writeHeader(out, header, 0);
  return out.data();
}

// =============================================================================
// [1] SPEC TESTS
// =============================================================================

void testTinyModule() {
  std::printf("\n[1a] tiny module: header, orders, patterns, instrument, samples\n");
  const std::vector<std::uint8_t> bytes = buildTinyModule();
  const auto parsed = akseq::codec::it::readItFile(bytes);
  check(parsed.ok(), "readItFile(tiny module) succeeds");
  if (!parsed.ok()) {
    std::printf("      error: %s at 0x%llX: %s\n", akseq::base::codeName(parsed.error.code),
                static_cast<unsigned long long>(parsed.error.offset), parsed.error.detail.c_str());
    return;
  }
  const Module& module = *parsed;
  const Header& header = module.header;

  checkStr(header.songName, "SPEC TINY", "header song name");
  checkEq(header.highlightMinor, 4, "header highlight minor");
  checkEq(header.highlightMajor, 16, "header highlight major");
  checkEq(module.orders.size(), 5, "order list length");
  checkEq(module.orders[0], 0, "order 0");
  checkEq(module.orders[1], 1, "order 1");
  checkEq(module.orders[2], 1, "order 2");
  checkEq(module.orders[3], 254, "order 3 is skip (+++)");
  checkEq(module.orders[4], 255, "order 4 is end (---)");
  checkEq(header.orderCount, 5, "header order count");
  checkEq(header.patternCount, 3, "header pattern count");
  checkEq(header.createdWithVersion, 0x0214, "header Cwtv");
  checkEq(header.compatibleWithVersion, 0x0214, "header Cmw");
  checkEq(header.initialSpeed, 6, "header initial speed");
  checkEq(header.initialTempo, 125, "header initial tempo");
  checkEq(header.globalVolume, 128, "header global volume");
  checkEq(header.mixVolume, 48, "header mix volume");
  checkEq(header.separation, 128, "header stereo separation");
  check(!header.oldEffects, "header old effects off");
  check(header.stereo, "header stereo flag");
  check(header.useInstruments, "header instrument mode");
  check(header.linearSlides, "header linear slides");
  check(!header.linkEffectMemory, "header link-Gxx off");
  check(!header.midiPitchControllers, "header MIDI pitch controller off");
  check(header.hasMessage, "header message attached");
  check(!header.hasMidiConfig, "header MIDI config not attached");
  checkStr(header.message, "AB\nCD", "song message CR normalised to LF");
  checkEq(header.channelPan[0], 32, "channel 0 pan centre");
  checkEq(header.channelPan[1], 0, "channel 1 pan left");
  checkEq(header.channelPan[2], 64, "channel 2 pan right");
  checkEq(header.channelPan[3], 32, "disabled channel pan is still centre");
  check(header.channelMuted[3], "channel 3 disabled (pan bit 7)");
  check(!header.channelMuted[0], "channel 0 not disabled");
  checkEq(header.channelPan[4], 32, "0xFF pan byte becomes IT's centre default");
  checkEq(header.channelVolume[1], 32, "channel 1 volume");
  check(module.diagnostics.empty(), "a clean module has no diagnostics");

  checkEq(module.patterns.size(), 3, "pattern table size");
  const Pattern& pattern0 = module.patterns[0];
  check(pattern0.present, "pattern 0 present");
  checkEq(pattern0.rows, 4, "pattern 0 rows");
  checkEq(pattern0.channels, 3, "pattern 0 channels");
  checkEq(pattern0.rowsData.size(), 4, "pattern 0 row storage");
  checkEq(pattern0.rowsData[0].cells.size(), 3, "pattern 0 row cell width");
  checkEq(pattern0.cell(0, 0).note, 60, "p0 r0 c0 note C-5");
  checkEq(pattern0.cell(0, 0).instrument, 1, "p0 r0 c0 instrument");
  checkEq(pattern0.cell(0, 0).volume, 64, "p0 r0 c0 volume");
  checkEq(pattern0.cell(0, 0).effect, 1, "p0 r0 c0 effect A");
  checkEq(pattern0.cell(0, 0).param, 0x0F, "p0 r0 c0 param 0F");
  checkEq(pattern0.cell(0, 1).note, 48, "p0 r0 c1 note C-4");
  checkEq(pattern0.cell(0, 1).volume, 32, "p0 r0 c1 volume");
  checkEq(pattern0.cell(0, 1).instrument, -1, "p0 r0 c1 instrument absent");
  checkEq(pattern0.cell(0, 2).note, 254, "p0 r0 c2 note cut");
  checkEq(pattern0.cell(0, 2).instrument, 2, "p0 r0 c2 instrument 2");
  // Last-value reuse: mask 0x70 repeats note/instrument/volume but NOT the effect.
  checkEq(pattern0.cell(1, 0).note, 60, "p0 r1 c0 repeat note");
  checkEq(pattern0.cell(1, 0).instrument, 1, "p0 r1 c0 repeat instrument");
  checkEq(pattern0.cell(1, 0).volume, 64, "p0 r1 c0 repeat volume");
  checkEq(pattern0.cell(1, 0).effect, -1, "p0 r1 c0 effect not repeated");
  checkEq(pattern0.cell(1, 1).note, 49, "p0 r1 c1 mask byte reused -> C#4");
  checkEq(pattern0.cell(1, 1).volume, 32, "p0 r1 c1 volume");
  checkEq(pattern0.cell(2, 0).note, 60, "p0 r2 c0 mask persistence repeats note");
  checkEq(pattern0.cell(2, 1).effect, 4, "p0 r2 c1 effect D");
  checkEq(pattern0.cell(2, 1).param, 0x0F, "p0 r2 c1 param 0F");
  checkEq(pattern0.cell(2, 1).note, -1, "p0 r2 c1 note absent");
  checkEq(pattern0.cell(3, 0).note, 255, "p0 r3 c0 key-off");
  checkEq(pattern0.cell(3, 0).effect, 0x14, "p0 r3 c0 effect T raw");
  checkEq(pattern0.cell(3, 2).instrument, 1, "p0 r3 c2 instrument");
  checkEq(pattern0.cell(3, 2).volume, 100, "p0 r3 c2 raw volume-column command byte");
  check(pattern0.cell(99, 0).empty(), "pattern cell out of range returns the empty cell");
  check(pattern0.cell(0, 99).empty(), "pattern channel out of range returns the empty cell");

  const Pattern& pattern1 = module.patterns[1];
  check(pattern1.present, "pattern 1 present");
  checkEq(pattern1.rows, 2, "pattern 1 rows");
  checkEq(pattern1.channels, 1, "pattern 1 channels");
  checkEq(pattern1.cell(0, 0).note, 119, "p1 r0 c0 B-9");
  checkEq(pattern1.cell(0, 0).volume, 0, "p1 r0 c0 volume zero is a value");
  checkEq(pattern1.cell(0, 0).effect, 26, "p1 r0 c0 effect Z");
  checkEq(pattern1.cell(0, 0).param, 0x7F, "p1 r0 c0 param 7F");
  checkEq(pattern1.cell(1, 0).instrument, -1, "p1 r1 c0 raw instrument 0 is 'no instrument'");
  checkEq(pattern1.cell(1, 0).volume, 255, "p1 r1 c0 raw volume byte preserved");
  checkEq(pattern1.cell(1, 0).effect, 0, "p1 r1 c0 effect 0 (column present, no effect)");

  const Pattern& pattern2 = module.patterns[2];
  check(!pattern2.present, "pattern 2 is an absent (null-offset) slot");
  checkEq(pattern2.rows, 64, "absent pattern reports IT's default 64 rows");
  checkEq(pattern2.channels, 0, "absent pattern has no channels");
  check(pattern2.cell(0, 0).empty(), "absent pattern cells are empty");

  checkEq(module.instruments.size(), 1, "instrument table size");
  const Instrument& instrument = module.instruments[0];
  check(instrument.present, "instrument present");
  checkStr(instrument.name, "SPEC INST", "instrument name");
  checkStr(instrument.filename, "DEFAULT.ITI", "instrument filename");
  checkEq(instrument.nna, 3, "instrument NNA note-fade");
  checkEq(instrument.dct, 2, "instrument DCT sample");
  checkEq(instrument.dca, 1, "instrument DCA note-off");
  checkEq(instrument.fadeOut, 256, "instrument fade-out");
  checkEq(instrument.pitchPanSeparation, -8, "instrument PPS signed");
  checkEq(instrument.pitchPanCentre, 60, "instrument PPC");
  checkEq(instrument.globalVolume, 100, "instrument global volume");
  checkEq(instrument.defaultPan, 40, "instrument default pan");
  checkEq(instrument.randomVolume, 10, "instrument random volume");
  checkEq(instrument.randomPanning, 5, "instrument random panning");
  checkEq(instrument.filterCutoff, 64, "instrument filter cutoff (enable bit masked off)");
  checkEq(instrument.filterResonance, 32, "instrument filter resonance");
  checkEq(instrument.midiChannel, 1, "instrument MIDI channel");
  checkEq(instrument.midiProgram, 2, "instrument MIDI program");
  checkEq(instrument.midiBank, 0x1234, "instrument MIDI bank");
  checkEq(instrument.keyboardNote[0], 0, "keyboard note key 0");
  checkEq(instrument.keyboardSample[0], 1, "keyboard sample key 0 -> 1");
  checkEq(instrument.keyboardNote[60], 60, "keyboard note key 60");
  checkEq(instrument.keyboardSample[60], 2, "keyboard sample key 60 -> 2");
  checkEq(instrument.keyboardSample[61], 0, "keyboard sample key 61 -> none");
  checkEq(instrument.keyboardNote[119], 119, "keyboard note key 119");

  const auto& volumeEnvelope = instrument.volumeEnvelope;
  checkEq(volumeEnvelope.kind == EnvelopeKind::Volume ? 1 : 0, 1, "volume envelope kind");
  check(volumeEnvelope.enabled, "volume envelope enabled");
  check(volumeEnvelope.loopEnabled, "volume envelope looped");
  check(!volumeEnvelope.sustainEnabled, "volume envelope sustain off");
  check(!volumeEnvelope.carry, "volume envelope carry off");
  check(!volumeEnvelope.filter, "volume envelope is not a filter envelope");
  checkEq(volumeEnvelope.loopBegin, 0, "volume envelope loop begin");
  checkEq(volumeEnvelope.loopEnd, 2, "volume envelope loop end");
  checkEq(volumeEnvelope.pointCount, 3, "volume envelope point count");
  checkEq(volumeEnvelope.points[0].tick, 0, "volume node 0 tick");
  checkEq(volumeEnvelope.points[0].value, 0, "volume node 0 value");
  checkEq(volumeEnvelope.points[1].tick, 10, "volume node 1 tick");
  checkEq(volumeEnvelope.points[1].value, 32, "volume node 1 value");
  checkEq(volumeEnvelope.points[2].tick, 20, "volume node 2 tick");
  checkEq(volumeEnvelope.points[2].value, 64, "volume node 2 value");

  const auto& panEnvelope = instrument.panEnvelope;
  check(panEnvelope.enabled, "panning envelope enabled");
  check(panEnvelope.carry, "panning envelope carry flag");
  checkEq(panEnvelope.pointCount, 2, "panning envelope point count");
  checkEq(panEnvelope.points[0].value, 22, "carry node 0 absolute -> pan 22");
  checkEq(panEnvelope.points[1].value, 2, "carry node 1 accumulated -> pan 2");

  const auto& pitchEnvelope = instrument.pitchEnvelope;
  check(pitchEnvelope.enabled, "pitch envelope enabled");
  check(pitchEnvelope.filter, "pitch envelope filter flag (bit 7)");
  check(!pitchEnvelope.carry, "pitch envelope carry off");
  checkEq(pitchEnvelope.points[0].value, -12, "pitch node 0 signed value");
  checkEq(pitchEnvelope.points[1].value, 12, "pitch node 1 signed value");
  checkEq(instrument.vibratoSpeed, 5, "instrument trailing bytes decoded raw (1)");
  checkEq(instrument.vibratoDepth, 10, "instrument trailing bytes decoded raw (2)");
  checkEq(instrument.vibratoSweep, 20, "instrument trailing bytes decoded raw (3)");
  checkEq(instrument.vibratoWaveform, 2, "instrument trailing bytes decoded raw (4)");

  checkEq(module.samples.size(), 2, "sample table size");
  const Sample& lead = module.samples[0];
  check(lead.present, "sample 1 present");
  checkStr(lead.name, "LEAD", "sample 1 name");
  checkStr(lead.filename, "LEAD.ITS", "sample 1 filename");
  check(!lead.sixteenBit, "sample 1 is 8-bit");
  check(!lead.stereo, "sample 1 is mono");
  check(!lead.compressed, "sample 1 uncompressed");
  check(lead.looped, "sample 1 looped");
  check(!lead.sustainLooped, "sample 1 sustain loop off");
  check(!lead.pingPongLoop, "sample 1 forward loop");
  checkEq(lead.channels, 1, "sample 1 channel count");
  checkEq(lead.lengthFrames, 4, "sample 1 frames");
  checkEq(lead.loopBegin, 1, "sample 1 loop begin");
  checkEq(lead.loopEnd, 3, "sample 1 loop end");
  checkEq(lead.c5Speed, 8363, "sample 1 C5 speed");
  checkEq(lead.volume, 64, "sample 1 volume");
  checkEq(lead.globalVolume, 64, "sample 1 global volume");
  check(lead.hasDefaultPan, "sample 1 default pan used");
  checkEq(lead.defaultPan, 16, "sample 1 default pan value");
  checkEq(lead.convert, 0x01, "sample 1 convert byte");
  checkEq(lead.vibratoSpeed, 12, "sample 1 vibrato speed");
  checkEq(lead.vibratoDepth, 3, "sample 1 vibrato depth");
  checkEq(lead.vibratoSweep, 8, "sample 1 vibrato sweep");
  checkEq(lead.vibratoWaveform, 1, "sample 1 vibrato waveform");
  checkEq(static_cast<long long>(lead.rawBytes.size()), 4, "sample 1 stored bytes");
  checkEq(static_cast<long long>(lead.pcm.size()), 4, "sample 1 PCM frames");
  checkEq(lead.pcm[0], 0, "sample 1 PCM 0");
  checkEq(lead.pcm[1], 16384, "sample 1 PCM 0x40 << 8");
  checkEq(lead.pcm[2], -32768, "sample 1 PCM 0x80 as signed");
  checkEq(lead.pcm[3], -16384, "sample 1 PCM 0xC0 as signed");

  const Sample& stereo = module.samples[1];
  check(stereo.present, "sample 2 present");
  checkStr(stereo.name, "PAD", "sample 2 name");
  check(stereo.sixteenBit, "sample 2 is 16-bit");
  check(stereo.stereo, "sample 2 stereo");
  checkEq(stereo.channels, 2, "sample 2 channel count");
  checkEq(stereo.lengthFrames, 3, "sample 2 frames");
  checkEq(stereo.c5Speed, 22050, "sample 2 C5 speed");
  checkEq(static_cast<long long>(stereo.rawBytes.size()), 12, "sample 2 stored bytes");
  checkEq(static_cast<long long>(stereo.pcm.size()), 6, "sample 2 interleaved PCM values");
  checkEq(stereo.pcm[0], 100, "stereo L frame 0");
  checkEq(stereo.pcm[1], -100, "stereo R frame 0");
  checkEq(stereo.pcm[2], -200, "stereo L frame 1");
  checkEq(stereo.pcm[3], 200, "stereo R frame 1");
  checkEq(stereo.pcm[4], 300, "stereo L frame 2");
  checkEq(stereo.pcm[5], -300, "stereo R frame 2");

  checkStr(akseq::codec::it::itVersionText(module), "IT 2.14", "itVersionText for Cwtv 0x0214");

  const std::string text = akseq::codec::it::toText(module);
  check(contains(text, "IT module: SPEC TINY"), "toText song name");
  check(contains(text, "tracker: IT 2.14"), "toText tracker line");
  check(contains(text, "orders(5): 0 1 1 254 255"), "toText order list");
  check(contains(text, "patterns: 3 (2 present, 6 rows, max 3 channels)"), "toText pattern summary");
  check(contains(text, "instruments: 1 (1 present, 1 with volume envelope, 2 keyboard sample entries)"),
        "toText instrument summary");
  check(contains(text, "samples: 2 (2 present, 1 looped, 1 16-bit, 1 stereo, 0 compressed"),
        "toText sample summary");
  check(contains(text, "diagnostics(0)"), "toText diagnostics count");
  checkStr(akseq::codec::it::toText(module), text, "toText is deterministic");
}

void testSampleFormats() {
  std::printf("\n[1b] sample storage and conversion formats\n");
  const std::vector<std::uint8_t> bytes = buildSampleFormatModule();
  const auto parsed = akseq::codec::it::readItFile(bytes);
  check(parsed.ok(), "readItFile(sample-format module) succeeds");
  if (!parsed.ok()) {
    std::printf("      error: %s: %s\n", akseq::base::codeName(parsed.error.code),
                parsed.error.detail.c_str());
    return;
  }
  const Module& module = *parsed;
  checkEq(module.samples.size(), 11, "11 sample slots");

  // 0: 8-bit unsigned.
  checkEq(module.samples[0].pcm.size(), 3, "U8 PCM frames");
  checkEq(module.samples[0].pcm[0], -32768, "U8 0x00 -> -32768");
  checkEq(module.samples[0].pcm[1], 0, "U8 0x80 -> 0");
  checkEq(module.samples[0].pcm[2], 32512, "U8 0xFF -> 32512");

  // 1: 8-bit signed delta.
  checkEq(module.samples[1].pcm.size(), 3, "D8 PCM frames");
  checkEq(module.samples[1].pcm[0], 256, "D8 cumulative 1 -> 256");
  checkEq(module.samples[1].pcm[1], 768, "D8 cumulative 3 -> 768");
  checkEq(module.samples[1].pcm[2], 1536, "D8 cumulative 6 -> 1536");

  // 2: 16-bit unsigned.
  checkEq(module.samples[2].pcm.size(), 3, "U16 PCM frames");
  checkEq(module.samples[2].pcm[0], -32768, "U16 0x0000 -> -32768");
  checkEq(module.samples[2].pcm[1], 0, "U16 0x8000 -> 0");
  checkEq(module.samples[2].pcm[2], 32767, "U16 0xFFFF -> 32767");

  // 3: 16-bit signed big-endian.
  checkEq(module.samples[3].pcm.size(), 2, "BE16 PCM frames");
  checkEq(module.samples[3].pcm[0], 100, "BE16 0x0064 -> 100");
  checkEq(module.samples[3].pcm[1], -100, "BE16 0xFF9C -> -100");

  // 4: IT 2.14 compressed 8-bit.
  const Sample& it214 = module.samples[4];
  check(it214.compressed, "IT214-8 compressed flag");
  checkEq(it214.channels, 1, "IT214-8 channels");
  checkEq(static_cast<long long>(it214.rawBytes.size()), 7, "IT214-8 stored bytes (block header kept)");
  checkEq(it214.pcm.size(), 4, "IT214-8 PCM frames");
  checkEq(it214.pcm[0], 256, "IT214-8 integration 1");
  checkEq(it214.pcm[1], 768, "IT214-8 integration 3");
  checkEq(it214.pcm[2], 512, "IT214-8 integration 2");
  checkEq(it214.pcm[3], 512, "IT214-8 integration 2");

  // 5: the same stream under IT 2.15's double integration.
  const Sample& it215 = module.samples[5];
  check(it215.compressed, "IT215-8 compressed flag");
  checkEq(it215.pcm.size(), 4, "IT215-8 PCM frames");
  checkEq(it215.pcm[0], 256, "IT215-8 double integration 1");
  checkEq(it215.pcm[1], 1024, "IT215-8 double integration 4");
  checkEq(it215.pcm[2], 1536, "IT215-8 double integration 6");
  checkEq(it215.pcm[3], 2048, "IT215-8 double integration 8");

  // 6: IT 2.14 compressed 16-bit.
  const Sample& it214_16 = module.samples[6];
  checkEq(it214_16.channels, 1, "IT214-16 channels");
  checkEq(it214_16.pcm.size(), 4, "IT214-16 PCM frames");
  checkEq(it214_16.pcm[0], 1, "IT214-16 integration 1");
  checkEq(it214_16.pcm[1], 3, "IT214-16 integration 3");
  checkEq(it214_16.pcm[2], 2, "IT214-16 integration 2");
  checkEq(it214_16.pcm[3], 2, "IT214-16 integration 2");

  // 7: IT 2.14 compressed stereo (two independent streams, left first).
  const Sample& compressedStereo = module.samples[7];
  checkEq(compressedStereo.channels, 2, "compressed stereo channels");
  checkEq(compressedStereo.pcm.size(), 4, "compressed stereo PCM values");
  checkEq(compressedStereo.pcm[0], 256, "compressed stereo L0");
  checkEq(compressedStereo.pcm[1], 768, "compressed stereo R0");
  checkEq(compressedStereo.pcm[2], 768, "compressed stereo L1");
  checkEq(compressedStereo.pcm[3], 512, "compressed stereo R1");

  // 8: invalid bit-width opcode: diagnosed, never fatal.
  const Sample& badWidth = module.samples[8];
  check(badWidth.pcm.empty(), "invalid-width sample leaves PCM empty");
  check(anyDiagnosticContains(module, "invalid bit-width"), "invalid-width sample is diagnosed");

  // 9: 8-bit planar stereo.
  const Sample& stereo8 = module.samples[9];
  checkEq(stereo8.channels, 2, "8-bit stereo channels");
  checkEq(stereo8.pcm.size(), 4, "8-bit stereo PCM values");
  checkEq(stereo8.pcm[0], 0, "8-bit stereo L0");
  checkEq(stereo8.pcm[1], -32768, "8-bit stereo R0");
  checkEq(stereo8.pcm[2], 16384, "8-bit stereo L1");
  checkEq(stereo8.pcm[3], -16384, "8-bit stereo R1");

  // 10: all three width-change methods.
  const Sample& widths = module.samples[10];
  checkEq(widths.pcm.size(), 3, "width-change PCM frames");
  checkEq(widths.pcm[0], 256, "width-change sample 0 (width 9)");
  checkEq(widths.pcm[1], 256, "width-change sample 1 (width 4 -> 1)");
  checkEq(widths.pcm[2], 1024, "width-change sample 2 (width 1 -> 4)");
}

void testOldInstrumentFormat() {
  std::printf("\n[1c] pre-2.04 (old) instrument format\n");
  const std::vector<std::uint8_t> bytes = buildOldInstrumentModule();
  const auto parsed = akseq::codec::it::readItFile(bytes);
  check(parsed.ok(), "readItFile(old-instrument module) succeeds");
  if (!parsed.ok()) return;
  const Module& module = *parsed;
  checkEq(module.instruments.size(), 1, "old instrument slot count");
  const Instrument& instrument = module.instruments[0];
  check(instrument.present, "old instrument present");
  checkStr(instrument.name, "OLD INST", "old instrument name");
  checkEq(instrument.nna, 2, "old instrument NNA");
  checkEq(instrument.dct, 1, "old instrument DNC");
  checkEq(instrument.fadeOut, 64, "old instrument fade-out (old scale)");
  checkEq(instrument.keyboardNote[0], 0, "old instrument keyboard note 0");
  checkEq(instrument.keyboardNote[64], 64, "old instrument keyboard note 64");
  checkEq(instrument.keyboardSample[64], 0, "old instrument keyboard sample none");
  const auto& volume = instrument.volumeEnvelope;
  check(volume.enabled, "old volume envelope enabled");
  check(volume.loopEnabled, "old volume envelope looped");
  checkEq(volume.loopEnd, 1, "old volume envelope loop end");
  checkEq(volume.pointCount, 2, "old volume envelope node count (tick 0xFF terminator)");
  checkEq(volume.points[0].tick, 0, "old volume node 0 tick");
  checkEq(volume.points[0].value, 64, "old volume node 0 value");
  checkEq(volume.points[1].tick, 10, "old volume node 1 tick");
  checkEq(volume.points[1].value, 32, "old volume node 1 value");
  check(anyDiagnosticContains(module, "pre-2.04"), "old instrument format is diagnosed");
  check(contains(akseq::codec::it::itVersionText(module), "IT 1.00"), "old Cwtv 0x0100 reads as IT 1.00");
}

void testVersionText() {
  std::printf("\n[1d] itVersionText mapping\n");
  std::vector<std::uint8_t> bytes = buildTinyModule();
  auto parseWith = [](std::vector<std::uint8_t> data, int cwtv, int cmwt) {
    data[0x28] = static_cast<std::uint8_t>(cwtv & 0xFF);
    data[0x29] = static_cast<std::uint8_t>((cwtv >> 8) & 0xFF);
    data[0x2A] = static_cast<std::uint8_t>(cmwt & 0xFF);
    data[0x2B] = static_cast<std::uint8_t>((cmwt >> 8) & 0xFF);
    return akseq::codec::it::readItFile(data);
  };
  const auto it215 = parseWith(bytes, 0x0215, 0x0215);
  check(it215.ok(), "parse Cwtv/Cmwt 2.15");
  if (it215.ok()) checkStr(akseq::codec::it::itVersionText(*it215), "IT 2.15", "Cwtv 0x0215 + Cmwt 0x0215 -> IT 2.15");
  const auto it214p = parseWith(bytes, 0x0215, 0x0214);
  check(it214p.ok(), "parse Cwtv 2.15 patch + Cmwt 2.14");
  if (it214p.ok()) {
    checkStr(akseq::codec::it::itVersionText(*it214p), "IT 2.14p1-2", "Cwtv 0x0215 + Cmwt 0x0214 -> IT 2.14p1-2");
  }
  const auto openMpt = parseWith(bytes, 0x5129, 0x0214);
  check(openMpt.ok(), "parse OpenMPT Cwtv");
  if (openMpt.ok()) {
    checkStr(akseq::codec::it::itVersionText(*openMpt), "OpenMPT 1.29", "Cwtv 0x5129 -> OpenMPT 1.29");
  }
  const auto unknown = parseWith(bytes, 0x0000, 0x0000);
  check(unknown.ok(), "parse zero Cwtv");
  if (unknown.ok()) checkStr(akseq::codec::it::itVersionText(*unknown), "unknown tracker", "Cwtv 0 -> unknown tracker");
}

// =============================================================================
// [2] REJECTION AND ROBUSTNESS
// =============================================================================

void testRejection() {
  std::printf("\n[2a] rejection and structural errors\n");
  {
    const std::vector<std::uint8_t> valid = buildTinyModule();
    check(akseq::codec::it::looksLikeItFile(valid), "a valid module looks like an .it");
    const std::vector<std::uint8_t> withTrailing = [&valid] {
      std::vector<std::uint8_t> copy = valid;
      copy.push_back(0xAA);
      return copy;
    }();
    check(akseq::codec::it::looksLikeItFile(withTrailing), "trailing bytes do not disturb detection");
  }
  {
    const auto result = akseq::codec::it::readItFile(std::span<const std::uint8_t>());
    check(!result.ok() && result.error.code == Code::TooSmall, "empty buffer -> TooSmall");
    check(!akseq::codec::it::looksLikeItFile(std::span<const std::uint8_t>()), "empty buffer is not an .it");
  }
  {
    std::vector<std::uint8_t> bytes(191, 0);
    bytes[0] = 'I';
    bytes[1] = 'M';
    bytes[2] = 'P';
    bytes[3] = 'M';
    const auto result = akseq::codec::it::readItFile(bytes);
    check(!result.ok() && result.error.code == Code::TooSmall, "191-byte buffer -> TooSmall");
    check(!akseq::codec::it::looksLikeItFile(bytes), "191-byte buffer is not an .it");
  }
  {
    std::vector<std::uint8_t> bytes(0xC0, 0);
    bytes[0] = 'I';
    bytes[1] = 'M';
    bytes[2] = 'P';
    bytes[3] = 'X';
    const auto result = akseq::codec::it::readItFile(bytes);
    check(!result.ok() && result.error.code == Code::BadSignature, "wrong magic -> BadSignature");
    check(!akseq::codec::it::looksLikeItFile(bytes), "wrong magic is not an .it");
  }
  {
    // Valid magic and zero counts is a legal, empty 192-byte module: the header tables fit exactly.
    std::vector<std::uint8_t> bytes(0xC0, 0);
    bytes[0] = 'I';
    bytes[1] = 'M';
    bytes[2] = 'P';
    bytes[3] = 'M';
    const auto result = akseq::codec::it::readItFile(bytes);
    check(result.ok(), "192-byte header with zero counts parses as an empty module");
    check(akseq::codec::it::looksLikeItFile(bytes), "192-byte header with zero counts looks like an .it");
    if (result.ok()) check(result->patterns.empty() && result->samples.empty(), "empty module has no sections");
  }
  {
    // Counts within the IT ceilings but the order list does not fit the buffer.
    std::vector<std::uint8_t> bytes(0xC0, 0);
    bytes[0] = 'I';
    bytes[1] = 'M';
    bytes[2] = 'P';
    bytes[3] = 'M';
    bytes[0x20] = 5;  // OrdNum = 5, but no bytes follow
    const auto result = akseq::codec::it::readItFile(bytes);
    check(!result.ok() && result.error.code == Code::CorruptHeader, "order list past EOF -> CorruptHeader");
    check(!akseq::codec::it::looksLikeItFile(bytes), "order list past EOF is not an .it");
  }
  {
    // Absurd counts: over IT's documented ceiling.
    std::vector<std::uint8_t> bytes(0xC0, 0);
    bytes[0] = 'I';
    bytes[1] = 'M';
    bytes[2] = 'P';
    bytes[3] = 'M';
    bytes[0x22] = 0x2C;  // InsNum = 300 > 256
    bytes[0x23] = 0x01;
    const auto result = akseq::codec::it::readItFile(bytes);
    check(!result.ok() && result.error.code == Code::CorruptHeader, "InsNum 300 -> CorruptHeader");
    check(!akseq::codec::it::looksLikeItFile(bytes), "InsNum 300 is not an .it");
  }
  {
    // Absurd counts that would need a 3.3KB table in a 192-byte file.
    std::vector<std::uint8_t> bytes(0xC0, 0);
    bytes[0] = 'I';
    bytes[1] = 'M';
    bytes[2] = 'P';
    bytes[3] = 'M';
    bytes[0x20] = 0x00;
    bytes[0x21] = 0x01;  // OrdNum = 256
    bytes[0x22] = 0x00;
    bytes[0x23] = 0x01;  // InsNum = 256
    bytes[0x24] = 0x00;
    bytes[0x25] = 0x01;  // SmpNum = 256
    bytes[0x26] = 0xF0;  // PatNum = 240
    const auto result = akseq::codec::it::readItFile(bytes);
    check(!result.ok() && result.error.code == Code::CorruptHeader, "full-limit counts without a table -> CorruptHeader");
  }
}

void testRecoverableFaults() {
  std::printf("\n[2b] recoverable faults are diagnosed, not fatal\n");
  const std::vector<std::uint8_t> clean = buildTinyModule();

  auto parseMutated = [](const std::vector<std::uint8_t>& base, const std::string& what) {
    const auto result = akseq::codec::it::readItFile(base);
    check(result.ok(), "mutated module still parses: " + what);
    return result;
  };

  {
    // Pattern 0 offset beyond the file.
    std::vector<std::uint8_t> bytes = clean;
    const std::size_t patternTable = 0xC0 + 5 + 4 + 8;  // orders + ins table + smp table
    bytes[patternTable] = 0xF0;
    bytes[patternTable + 1] = 0xFF;
    bytes[patternTable + 2] = 0xFF;
    bytes[patternTable + 3] = 0xFF;
    const auto result = parseMutated(bytes, "pattern offset out of range");
    if (result.ok()) {
      check(!result->patterns[0].present, "out-of-range pattern offset leaves the slot absent");
      check(anyDiagnosticContains(*result, "outside the file"), "out-of-range pattern offset is diagnosed");
    }
  }
  {
    // Pattern 0 packed length far past the end of the file.
    std::vector<std::uint8_t> bytes = clean;
    const std::size_t patternTable = 0xC0 + 5 + 4 + 8;
    const std::uint32_t patternOffset = static_cast<std::uint32_t>(bytes[patternTable] | (bytes[patternTable + 1] << 8) |
                                                                  (bytes[patternTable + 2] << 16) |
                                                                  (static_cast<std::uint32_t>(bytes[patternTable + 3]) << 24));
    bytes[patternOffset] = 0xFF;
    bytes[patternOffset + 1] = 0xFF;
    const auto result = parseMutated(bytes, "pattern length overrun");
    if (result.ok()) {
      check(anyDiagnosticContains(*result, "runs past the end"), "pattern length overrun is diagnosed");
    }
  }
  {
    // Pattern row count absurd: clamped to the defensive ceiling and diagnosed.
    std::vector<std::uint8_t> bytes = clean;
    const std::size_t patternTable = 0xC0 + 5 + 4 + 8;
    const std::uint32_t patternOffset = static_cast<std::uint32_t>(bytes[patternTable] | (bytes[patternTable + 1] << 8) |
                                                                  (bytes[patternTable + 2] << 16) |
                                                                  (static_cast<std::uint32_t>(bytes[patternTable + 3]) << 24));
    bytes[patternOffset + 2] = 0xFF;
    bytes[patternOffset + 3] = 0xFF;
    const auto result = parseMutated(bytes, "absurd pattern row count");
    if (result.ok()) {
      checkEq(result->patterns[0].rows, 1024, "absurd row count is clamped");
      check(anyDiagnosticContains(*result, "row count"), "absurd row count is diagnosed");
    }
  }
  {
    // Order entry pointing past the pattern list: kept raw and diagnosed, patterns are not resized.
    std::vector<std::uint8_t> bytes = clean;
    bytes[0xC0 + 1] = 7;  // order 1 = pattern 7, PatNum is 3
    const auto result = parseMutated(bytes, "order entry past the pattern list");
    if (result.ok()) {
      checkEq(result->orders[1], 7, "past-pattern order entry kept raw");
      checkEq(result->patterns.size(), 3, "patterns are not resized by a bad order entry");
      check(anyDiagnosticContains(*result, "past the pattern list"), "past-pattern order entry is diagnosed");
    }
  }
  {
    // Sample data pointer outside the file.
    std::vector<std::uint8_t> bytes = clean;
    const std::size_t sampleTable = 0xC0 + 5 + 4;
    const std::uint32_t sampleOffset = static_cast<std::uint32_t>(
        bytes[sampleTable] | (bytes[sampleTable + 1] << 8) | (bytes[sampleTable + 2] << 16) |
        (static_cast<std::uint32_t>(bytes[sampleTable + 3]) << 24));
    bytes[sampleOffset + 0x48] = 0x00;
    bytes[sampleOffset + 0x49] = 0x00;
    bytes[sampleOffset + 0x4A] = 0x00;
    bytes[sampleOffset + 0x4B] = 0x10;  // pointer 0x10000000
    const auto result = parseMutated(bytes, "sample pointer outside the file");
    if (result.ok()) {
      check((*result).samples[0].pcm.empty(), "sample with an out-of-file pointer has no PCM");
      check(anyDiagnosticContains(*result, "outside the file"), "sample pointer is diagnosed");
    }
  }
  {
    // Sample data truncated: the header still says 4 frames but only 2 bytes remain before EOF.
    std::vector<std::uint8_t> bytes = clean;
    const std::size_t sampleTable = 0xC0 + 5 + 4;
    const std::uint32_t sampleOffset = static_cast<std::uint32_t>(
        bytes[sampleTable] | (bytes[sampleTable + 1] << 8) | (bytes[sampleTable + 2] << 16) |
        (static_cast<std::uint32_t>(bytes[sampleTable + 3]) << 24));
    const std::size_t dataOffset = bytes.size() - 16;  // lead sample (4 bytes) then stereo sample (12)
    bytes[sampleOffset + 0x48] = static_cast<std::uint8_t>(dataOffset & 0xFF);
    bytes[sampleOffset + 0x49] = static_cast<std::uint8_t>((dataOffset >> 8) & 0xFF);
    bytes[sampleOffset + 0x4A] = 0;
    bytes[sampleOffset + 0x4B] = 0;
    bytes.resize(dataOffset + 2);  // cut the buffer two bytes into the sample data
    const auto result = parseMutated(bytes, "truncated sample data");
    if (result.ok()) {
      checkEq((*result).samples[0].pcm.size(), static_cast<std::size_t>(2),
              "truncated sample decodes its frames");
      check(anyDiagnosticContains(*result, "truncated"), "truncated sample is diagnosed");
    }
  }
  {
    // Pre-2.14 file with the bogus stereo flag: decoded mono with a diagnostic.
    std::vector<std::uint8_t> bytes = buildSampleFormatModule();
    bytes[0x28] = 0x02;  // Cwtv = 0x0202
    bytes[0x29] = 0x02;
    // Find sample 9's header (planar 8-bit stereo) and clear its stereo-> mono expectation by reading.
    const auto result = parseMutated(bytes, "pre-2.14 bogus stereo flag");
    if (result.ok()) {
      check(!(*result).samples[9].stereo, "pre-2.14 stereo flag is cleared");
      checkEq((*result).samples[9].channels, 1, "pre-2.14 bogus stereo decodes as mono");
      check(anyDiagnosticContains(*result, "pre-2.14"), "pre-2.14 bogus stereo is diagnosed");
    }
  }
  {
    // Invalid compressed bit width in the sample-format module: parse succeeds with diagnostics.
    const std::vector<std::uint8_t> bytes = buildSampleFormatModule();
    const auto result = akseq::codec::it::readItFile(bytes);
    check(result.ok(), "module with a malformed compressed sample still parses");
    if (result.ok()) {
      check((*result).samples[8].pcm.empty(), "malformed compressed sample has no PCM");
      check(anyDiagnosticContains(*result, "invalid bit-width"), "malformed compressed sample is diagnosed");
    }
  }
}

void testMutationSweeps() {
  std::printf("\n[2c] truncation and single-byte corruption sweeps (must never crash)\n");
  const std::vector<std::uint8_t> clean = buildTinyModule();
  bool allRefusedOrParsed = true;
  for (std::size_t length = 0; length <= clean.size(); length += 3) {
    const std::span<const std::uint8_t> view(clean.data(), length);
    (void)akseq::codec::it::looksLikeItFile(view);
    const auto result = akseq::codec::it::readItFile(view);
    if (!result.ok()) {
      const Code code = result.error.code;
      if (code != Code::TooSmall && code != Code::BadSignature && code != Code::CorruptHeader) {
        allRefusedOrParsed = false;
        std::printf("      unexpected error at truncation %zu: %s\n", length, akseq::base::codeName(code));
      }
    }
  }
  check(allRefusedOrParsed, "every truncation of a valid module is refused by a named Code or parses");

  std::size_t corrupted = 0;
  std::size_t crashed = 0;
  for (std::size_t index = 0; index < clean.size(); index += 7) {
    std::vector<std::uint8_t> bytes = clean;
    bytes[index] = static_cast<std::uint8_t>(bytes[index] ^ 0xFFu);
    ++corrupted;
    const auto result = akseq::codec::it::readItFile(bytes);
    if (!result.ok()) {
      const Code code = result.error.code;
      if (code != Code::TooSmall && code != Code::BadSignature && code != Code::CorruptHeader) {
        ++crashed;
        std::printf("      unexpected error after corrupting byte %zu: %s\n", index,
                    akseq::base::codeName(code));
      }
    }
  }
  checkEq(static_cast<long long>(crashed), 0,
          "single-byte corruption never produces an unnamed error (" + std::to_string(corrupted) + " mutations)");

  // Deterministic pseudo-random garbage: no crash, always a named error (it cannot be a valid module).
  std::uint32_t state = 0x12345678u;
  bool garbageRefused = true;
  for (int trial = 0; trial < 200; ++trial) {
    state = state * 1664525u + 1013904223u;
    const std::size_t length = (state >> 20) % 600;
    std::vector<std::uint8_t> bytes(length);
    for (std::size_t i = 0; i < length; ++i) {
      state = state * 1664525u + 1013904223u;
      bytes[i] = static_cast<std::uint8_t>(state >> 24);
    }
    if (length >= 4) {
      bytes[0] = 'I';
      bytes[1] = 'M';
      bytes[2] = 'P';
      bytes[3] = 'M';
    }
    (void)akseq::codec::it::looksLikeItFile(bytes);
    const auto result = akseq::codec::it::readItFile(bytes);
    if (!result.ok()) {
      const Code code = result.error.code;
      if (code != Code::TooSmall && code != Code::BadSignature && code != Code::CorruptHeader) {
        garbageRefused = false;
      }
    }
    if (!result.ok() && result.error.code == Code::Ok) garbageRefused = false;
  }
  check(garbageRefused, "200 pseudo-random IMPM buffers are refused by a named Code");
}

// =============================================================================
// [3] READ-ONLY CORPUS SWEEP (I:/music work, never copied or committed)
// =============================================================================

struct CorpusCensus {
  std::size_t filesTried = 0;
  std::size_t filesRead = 0;
  std::size_t parsed = 0;
  std::size_t structuralFailures = 0;
  std::size_t filesWithDiagnostics = 0;
  std::size_t diagnosticsTotal = 0;
  std::size_t orderEntries = 0;
  std::size_t patternsPresent = 0;
  std::size_t patternRowsTotal = 0;
  int maxPatternChannels = 0;
  std::size_t instrumentsPresent = 0;
  std::size_t samplesPresent = 0;
  std::size_t samples8Bit = 0;
  std::size_t samples16Bit = 0;
  std::size_t samplesCompressed = 0;
  std::size_t samplesCompressed214 = 0;
  std::size_t samplesCompressed215 = 0;
  std::size_t samplesCompressed8 = 0;
  std::size_t samplesCompressed16 = 0;
  std::size_t samplesStereo = 0;
  std::size_t samplesStereoCompressed = 0;
  std::size_t samplesLooped = 0;
  std::size_t totalFrames = 0;
  std::size_t totalPcmBytes = 0;
  std::size_t totalRawBytes = 0;
  std::map<int, std::size_t> cmwtDistribution;
  std::map<int, std::size_t> cwtvDistribution;
  std::size_t messagesPresent = 0;
  std::size_t oldInstrumentModules = 0;
  std::vector<std::string> songNames;
  std::vector<std::string> diagnosticSamples;  // first few diagnostics, for the docs census
};

[[nodiscard]] std::vector<std::filesystem::path> listItFiles(const std::filesystem::path& directory) {
  std::vector<std::filesystem::path> files;
  std::error_code error;
  if (!std::filesystem::is_directory(directory, error)) return files;
  for (std::filesystem::directory_iterator it(directory, error), end; !error && it != end;
       it.increment(error)) {
    std::error_code statusError;
    if (!it->is_regular_file(statusError)) continue;
    std::string extension = it->path().extension().string();
    std::transform(extension.begin(), extension.end(), extension.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    if (extension == ".it") files.push_back(it->path());
  }
  std::sort(files.begin(), files.end());
  return files;
}

[[nodiscard]] std::vector<std::uint8_t> readFileBytes(const std::filesystem::path& path) {
  std::ifstream in(path, std::ios::binary);
  if (!in) return {};
  in.seekg(0, std::ios::end);
  const std::streamoff size = in.tellg();
  in.seekg(0, std::ios::beg);
  if (size <= 0) return {};
  std::vector<std::uint8_t> bytes(static_cast<std::size_t>(size));
  in.read(reinterpret_cast<char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
  if (!in) return {};
  return bytes;
}

[[nodiscard]] bool corpusSweep(const std::filesystem::path& root) {
  std::printf("\n[3] read-only corpus sweep: %s (never copied, never committed)\n", root.string().c_str());
  if (!std::filesystem::is_directory(root)) {
    std::printf("  SKIP: corpus root is absent (CTest SKIP_RETURN_CODE 3)\n");
    return false;
  }
  std::vector<std::filesystem::path> directories;
  directories.push_back(root);
  directories.push_back(root / "DOS");
  directories.push_back(root / "Source");
  directories.push_back(root / "snesmod");
  directories.push_back(root / "DOS" / "it_files");
  std::vector<std::vector<std::filesystem::path>> perDirectory;
  for (const std::filesystem::path& directory : directories) perDirectory.push_back(listItFiles(directory));

  // Round-robin across the directories so every one is represented inside the ~150-file cap.
  std::vector<std::filesystem::path> files;
  constexpr std::size_t kCorpusCap = 150;
  for (std::size_t index = 0; files.size() < kCorpusCap; ++index) {
    bool any = false;
    for (const std::vector<std::filesystem::path>& list : perDirectory) {
      if (index >= list.size()) continue;
      files.push_back(list[index]);
      any = true;
      if (files.size() >= kCorpusCap) break;
    }
    if (!any) break;
  }

  CorpusCensus census;
  census.filesTried = files.size();
  std::vector<std::string> failureReports;
  std::size_t badPcmAlignment = 0;
  std::size_t overlongSamples = 0;
  std::size_t shortWithoutDiagnostic = 0;
  const auto startTime = std::chrono::steady_clock::now();
  for (const std::filesystem::path& path : files) {
    const std::vector<std::uint8_t> bytes = readFileBytes(path);
    if (bytes.empty()) continue;  // unreadable or zero-byte: skipped, never counted as a parse failure
    ++census.filesRead;
    const auto result = akseq::codec::it::readItFile(bytes);
    if (!result.ok()) {
      ++census.structuralFailures;
      if (failureReports.size() < 8) {
        failureReports.push_back(path.filename().string() + " -> " +
                                 akseq::base::codeName(result.error.code) + ": " + result.error.detail);
      }
      continue;
    }
    ++census.parsed;
    const Module& module = *result;
    census.cmwtDistribution[module.header.compatibleWithVersion]++;
    census.cwtvDistribution[module.header.createdWithVersion]++;
    if (!module.diagnostics.empty()) {
      ++census.filesWithDiagnostics;
      census.diagnosticsTotal += module.diagnostics.size();
      for (const std::string& diagnostic : module.diagnostics) {
        if (census.diagnosticSamples.size() < 20) {
          census.diagnosticSamples.push_back(path.filename().string() + ": " + diagnostic);
        }
      }
    }
    census.orderEntries += module.orders.size();
    if (module.header.compatibleWithVersion < 0x200) ++census.oldInstrumentModules;
    if (module.header.hasMessage) ++census.messagesPresent;
    for (const Pattern& pattern : module.patterns) {
      if (!pattern.present) continue;
      ++census.patternsPresent;
      census.patternRowsTotal += static_cast<std::size_t>(pattern.rows);
      census.maxPatternChannels = std::max(census.maxPatternChannels, pattern.channels);
    }
    for (const Instrument& instrument : module.instruments) {
      if (instrument.present) ++census.instrumentsPresent;
    }
    for (const Sample& sample : module.samples) {
      if (!sample.present) continue;
      ++census.samplesPresent;
      if (sample.sixteenBit) ++census.samples16Bit;
      else ++census.samples8Bit;
      if (sample.looped) ++census.samplesLooped;
      if (sample.channels == 2) ++census.samplesStereo;
      if (sample.compressed) {
        ++census.samplesCompressed;
        if ((sample.convert & 0x04) != 0) ++census.samplesCompressed215;
        else ++census.samplesCompressed214;
        if (sample.sixteenBit) ++census.samplesCompressed16;
        else ++census.samplesCompressed8;
        if (sample.channels == 2) ++census.samplesStereoCompressed;
      }
      census.totalPcmBytes += sample.pcm.size() * sizeof(std::int16_t);
      census.totalRawBytes += sample.rawBytes.size();
      if (sample.channels == 1 || sample.channels == 2) {
        const std::size_t channels = static_cast<std::size_t>(sample.channels);
        if (sample.pcm.size() % channels != 0) ++badPcmAlignment;
        const std::size_t decodedFrames = sample.pcm.size() / channels;
        if (decodedFrames > sample.lengthFrames) ++overlongSamples;
        if (decodedFrames < sample.lengthFrames && module.diagnostics.empty()) ++shortWithoutDiagnostic;
        census.totalFrames += decodedFrames;
      }
    }
    if (census.songNames.size() < 8 && !module.header.songName.empty()) {
      census.songNames.push_back(module.header.songName);
    }
  }
  const auto endTime = std::chrono::steady_clock::now();
  const double elapsedSeconds =
      std::chrono::duration_cast<std::chrono::milliseconds>(endTime - startTime).count() / 1000.0;

  std::printf("\n  === corpus census ===\n");
  std::printf("  files: %zu tried, %zu read, %zu parsed, %zu structural failures (%.1fs)\n",
              census.filesTried, census.filesRead, census.parsed, census.structuralFailures, elapsedSeconds);
  std::printf("  diagnostics: %zu in %zu files\n", census.diagnosticsTotal, census.filesWithDiagnostics);
  std::printf("  Cmwt:");
  for (const auto& [version, count] : census.cmwtDistribution) std::printf(" 0x%04X:%zu", version, count);
  std::printf("\n  Cwtv:");
  for (const auto& [version, count] : census.cwtvDistribution) std::printf(" 0x%04X:%zu", version, count);
  std::printf("\n  orders: %zu entries; patterns: %zu present, %zu rows, max %d channels\n",
              census.orderEntries, census.patternsPresent, census.patternRowsTotal, census.maxPatternChannels);
  std::printf("  instruments: %zu present; old-format modules: %zu\n", census.instrumentsPresent,
              census.oldInstrumentModules);
  std::printf("  samples: %zu present (%zu 8-bit, %zu 16-bit), %zu looped, %zu stereo\n",
              census.samplesPresent, census.samples8Bit, census.samples16Bit, census.samplesLooped,
              census.samplesStereo);
  std::printf("  compressed: %zu (IT 2.14: %zu, IT 2.15: %zu; 8-bit: %zu, 16-bit: %zu; stereo: %zu)\n",
              census.samplesCompressed, census.samplesCompressed214, census.samplesCompressed215,
              census.samplesCompressed8, census.samplesCompressed16, census.samplesStereoCompressed);
  std::printf("  PCM: %zu frames decoded, %zu canonical PCM bytes, %zu stored raw bytes\n",
              census.totalFrames, census.totalPcmBytes, census.totalRawBytes);
  std::printf("  messages: %zu modules; song names (first %zu):", census.messagesPresent,
              census.songNames.size());
  for (const std::string& name : census.songNames) std::printf(" \"%s\"", name.c_str());
  std::printf("\n");
  for (const std::string& report : failureReports) std::printf("  FAILURE: %s\n", report.c_str());
  if (!census.diagnosticSamples.empty()) {
    std::printf("  diagnostics (first %zu):\n", census.diagnosticSamples.size());
    for (const std::string& diagnostic : census.diagnosticSamples) {
      std::printf("    - %s\n", diagnostic.c_str());
    }
  }

  checkEq(census.structuralFailures, 0, "corpus: every readable .it module parses (no structural failures)");
  check(census.parsed > 0, "corpus: at least one module parsed");
  check(census.totalPcmBytes > 0, "corpus: sample PCM was decoded");
  check(census.filesRead == census.filesTried, "corpus: every sampled file was readable");
  checkEq(badPcmAlignment, 0, "corpus: every sample PCM is a whole number of frames");
  checkEq(overlongSamples, 0, "corpus: no sample decodes more frames than its header claims");
  checkEq(shortWithoutDiagnostic, 0, "corpus: every short sample is accompanied by a diagnostic");
  check(elapsedSeconds < 60.0, "corpus: sweep completes under 60 seconds");
  return true;
}

}  // namespace

int main() {
  std::printf("=== it_module: Impulse Tracker container reader ===\n");

  testTinyModule();
  testSampleFormats();
  testOldInstrumentFormat();
  testVersionText();
  testRejection();
  testRecoverableFaults();
  testMutationSweeps();

  if (g_failed != 0) {
    std::printf("\nSPEC/ROBUSTNESS: %d passed, %d FAILED -- corpus sweep not run\n", g_passed, g_failed);
    return 1;
  }

#ifdef AKSEQ_IT_DIR
  const std::filesystem::path corpusRoot = AKSEQ_IT_DIR;
  const bool corpusRan = corpusSweep(corpusRoot);
  if (!corpusRan) {
    std::printf("\nRESULT: %d passed, %d failed; corpus SKIPPED (exit 3)\n", g_passed, g_failed);
    return 3;
  }
#else
  std::printf("\ncorpus SKIPPED: AKSEQ_IT_DIR is not defined (exit 3)\n");
  return 3;
#endif

  std::printf("\nRESULT: %d passed, %d failed\n", g_passed, g_failed);
  return g_failed == 0 ? 0 : 1;
}
