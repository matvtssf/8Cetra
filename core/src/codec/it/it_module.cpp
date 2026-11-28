// Akao Sequencer — Impulse Tracker (.it) container reader: the file, decoded into plain data.
//
// WHAT THIS IS. `it_module.h` is the contract; this file is the whole byte-level parser: the 0xC0-byte
// module header, the order list, the offset tables, the packed S3M-style patterns, the (modern and
// pre-2.04) instrument headers with their three envelopes, the sample headers, and every sample's PCM
// decoded to canonical signed 16-bit (8/16-bit, signed/unsigned, delta, big-endian, mono/stereo, and BOTH
// IT sample-compression schemes). Mapping all of this onto the canonical song model belongs to
// `it_import`; turning a model back into bytes belongs to `it_write`. This file is a pure function of the
// buffer: no file I/O, no UI, no globals.
//
// THE AUTHORITY IS ITTECH.TXT (Jeffrey Lim, Impulse Tracker 2.14/2.15), not a re-derivation. The offsets
// below were cross-checked against two independent parsers: the user's `pyIT.py`/`pyitcompress.py`
// (I:\music work\spc\it2amk, read-only) and OpenMPT's `Load_it.cpp`/`ITTools.cpp`/`ITCompression.cpp`
// (the modern continuation of ModPlug's loader; the 1990s IT source itself is at
// https://github.com/herrnst/impulsetracker / https://github.com/jthlim/impulse-tracker). Where those
// disagree with ITTECH the corpus decides (see docs/139 for the measured census).
//
// =============================================================================
// THE FILE, TOP TO BOTTOM (ITTECH.TXT "Impulse Header Layout")
// =============================================================================
//
//   0x00  "IMPM"
//   0x04  song name, 26 bytes (NUL padded; the name may contain NULs)
//   0x1E  highlight minor (rows per beat)   0x1F highlight major (rows per measure)
//   0x20  u16 OrdNum (orders)  0x22 u16 InsNum  0x24 u16 SmpNum  0x26 u16 PatNum
//   0x28  u16 Cwtv ("created with": 0yxx = IT y.xx, 0x5xyy = OpenMPT ...)
//   0x2A  u16 Cmwt ("compatible with": the format generation the file actually uses)
//   0x2C  u16 Flags   0x2E u16 Special
//   0x30  u8 GV(global volume)  MV(mix volume)  IS(initial speed)  IT(initial tempo)
//         u8 Sep(stereo separation)  PWD(pitch-wheel depth)
//   0x36  u16 message length   0x38 u32 message offset   0x3C u32 reserved (edit timer / tracker id)
//   0x40  64 x u8 channel panning (bit 7 = disabled channel; 100 = surround; 0xFF = unconfigured)
//   0x80  64 x u8 channel volume
//   0xC0  OrdNum x u8 order entries (0..199 pattern, 254 "+++", 255 "---" = end)
//         InsNum x u32 instrument-header offsets
//         SmpNum x u32 sample-header offsets
//         PatNum x u32 pattern offsets (0 = empty 64-row pattern slot)
//         then, somewhere after that: the song message, patterns, instrument headers, sample headers and
//         sample data, each located by its own offset/pointer.
//
// PATTERN DATA (ITTECH "Impulse Pattern Format"): an 8-byte header {u16 packed length, u16 rows,
// u32 reserved} then a per-channel cell stream. Each channel byte: 0 = end of row, otherwise
// channel = (byte - 1) & 63 and bit 7 = "a new mask byte follows". The mask bits are 1 note, 2 instrument,
// 4 volume/pan column, 8 effect + parameter, and 16/32/64/128 = "reuse the last value written to this
// channel for note/instrument/volume/effect". The parser resolves the reuse into the effective cell
// (that is what `Cell` documents) and only the effective values leave this file.
//
// INSTRUMENT HEADER (ITTECH "Impulse Instrument Format", 554 bytes, Cmwt >= 0x200):
//   +0x000 "IMPI"  +0x004 filename[13]  +0x011 NNA  +0x012 DCT  +0x013 DCA  +0x014 u16 FadeOut
//   +0x016 PPS (signed)  +0x017 PPC  +0x018 GbV  +0x019 DfP  +0x01A RV  +0x01B RP
//   +0x01C u16 TrkVers  +0x01E u16 NoS  +0x020 name[26]  +0x03A IFC  +0x03B IFR  +0x03C MCh
//   +0x03D MPr  +0x03E u16 MIDIBank  +0x040 keyboard[120 x {note, sample}]
//   +0x130 volume envelope (82)  +0x182 panning envelope (82)  +0x1D4 pitch envelope (82)
//   +0x226 four bytes IT writes as padding (OpenMPT calls them dummy / uses them as its "XTPM" marker).
// An envelope is {u8 flags, u8 nodeCount, u8 loopBegin, u8 loopEnd, u8 sustainBegin, u8 sustainEnd,
// 25 x {i8 value, u16 tick}, u8 reserved}. Flags: 1 enabled, 2 loop, 4 sustain, 8 carry (values are
// signed deltas from the previous node) and, on the pitch envelope only, 0x80 = "use as filter
// envelope". The parser applies carry and stores absolute node values.
//
// OLD INSTRUMENT HEADER (Cmwt < 0x200, ITTECH "Old Impulse Instrument Format", also 554 bytes):
//   same id/filename, +0x011 envelope flags, +0x012..0x015 loop/sustain node numbers, +0x018 u16 FadeOut,
//   +0x01A NNA, +0x01B DNC, +0x020 name[26], +0x040 keyboard[120 x {note, sample}], +0x130 a 200-byte
//   pre-computed envelope image (not decoded), +0x1F8 25 x {u8 tick, u8 value} volume-envelope nodes
//   terminated by tick 0xFF.
//
// SAMPLE HEADER (ITTECH "Impulse Sample Format", 80 bytes):
//   +0x00 "IMPS"  +0x04 filename[13]  +0x11 GvL  +0x12 flags  +0x13 Vol  +0x14 name[26]
//   +0x2E Convert  +0x2F DfP  +0x30 u32 Length(frames)  +0x34 loopBegin  +0x38 loopEnd
//   +0x3C u32 C5Speed  +0x40 u32 sustainBegin  +0x44 u32 sustainEnd  +0x48 u32 data pointer
//   +0x4C ViS  +0x4D ViD  +0x4E ViR  +0x4F ViT.
// Flags: 1 sample associated, 2 16-bit, 4 stereo, 8 compressed, 16 loop, 32 sustain loop, 64 ping-pong
// loop, 128 ping-pong sustain loop. Convert: 1 signed samples (IT 2.02+), 2 big-endian 16-bit,
// 4 (uncompressed) delta PCM / (compressed) selects the IT 2.15 decompressor, 8 PTM 8-bit-to-16-bit
// delta, 16 TX-Wave 12-bit (unsupported, diagnosed), 32 left/right prompt (ignored). Loop lengths are in
// FRAMES and loopEnd is the frame AFTER the loop.
//
// COMPRESSED SAMPLES (ITTECH 2.14/2.15, Schism/Cubic Player's itsex.c): the data is a sequence of
// {u16 blockByteLength, blockByteLength bytes of LSB-first bits}; each block decodes up to 0x8000 8-bit
// samples (0x4000 16-bit samples) starting at a 9-bit (17-bit) width with per-value width changes
// (three methods), and two delta integrators — one for IT 2.14, two for IT 2.15. Stereo compressed
// samples are two independent streams, left channel first (XMPlay's de-facto reading).
//
// WHAT IS DIAGNOSED RATHER THAN FATAL. A 1990s module corpus contains files whose offsets are slightly
// off, whose order list points one past the last pattern, whose samples were deleted without clearing the
// flags, and whose envelopes have odd node counts. The user's requirement is that the music plays, so
// everything recoverable is written to `Module::diagnostics` with deterministic English text and the
// parser keeps walking; only a buffer that is not an IT module at all (TooSmall / BadSignature, or a
// header whose count/offset tables cannot fit: CorruptHeader) fails.
//
// Reference: docs/139-it-container.md (offsets, decisions, corpus census, verification record).

#include "akseq/codec/it/it_module.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <span>
#include <string>
#include <utility>
#include <vector>

namespace akseq::codec::it {
namespace {

// --- field sizes from ITTECH.TXT -------------------------------------------
constexpr std::size_t kHeaderBytes = 0xC0;
constexpr std::size_t kInstrumentHeaderBytes = 554;
constexpr std::size_t kSampleHeaderBytes = 80;
constexpr std::size_t kPatternHeaderBytes = 8;
constexpr std::size_t kEnvelopeBytes = 82;
constexpr std::size_t kEnvelopeNodeSlots = 25;
constexpr std::size_t kKeyboardEntries = 120;
constexpr std::size_t kChannelCount = 64;
constexpr std::size_t kTableWordCount = 4;  // u32 per instrument/sample/pattern offset table entry

// A pattern's row count is a u16 in the file; IT's editor range is 32..200. This is a defensive ceiling
// for malformed files only: it bounds the one allocation a pattern can force before the byte stream runs
// out. A pattern that claims more rows than this is clamped and diagnosed.
constexpr int kMaxPlausibleRows = 1024;

// Compressed-sample blocks decode at most 0x8000 8-bit samples / 0x4000 16-bit samples (ITTECH, and
// itsex.c's "blocks of 0x8000 bytes").
constexpr std::size_t kCompressedBlockSamples8 = 0x8000;
constexpr std::size_t kCompressedBlockSamples16 = 0x4000;

constexpr std::uint8_t kFlagStereo = 0x01;
constexpr std::uint8_t kFlagVol0 = 0x02;
constexpr std::uint8_t kFlagInstruments = 0x04;
constexpr std::uint8_t kFlagLinearSlides = 0x08;
constexpr std::uint8_t kFlagOldEffects = 0x10;
constexpr std::uint8_t kFlagLinkGxx = 0x20;
constexpr std::uint8_t kFlagMidiPitch = 0x40;

constexpr std::uint16_t kSpecialMessage = 0x0001;
constexpr std::uint16_t kSpecialEditHistory = 0x0002;
constexpr std::uint16_t kSpecialMidiConfig = 0x0008;
// The embedded MIDI macro block: 9 global + 16 parametered + 128 fixed fields x 32 bytes (SwiftIT §3.4;
// ITTECH "MIDI Macro Configuration"). IT writes this only when Special bit 3 is set.
constexpr int kMidiMacroGlobalCount = 9;
constexpr int kMidiMacroParameteredCount = 16;
constexpr int kMidiMacroFixedCount = 128;
constexpr int kMidiMacroFieldBytes = 32;
constexpr int kMidiMacroFieldCount =
    kMidiMacroGlobalCount + kMidiMacroParameteredCount + kMidiMacroFixedCount;
constexpr std::size_t kMidiMacroBlockBytes =
    static_cast<std::size_t>(kMidiMacroFieldCount) * kMidiMacroFieldBytes;  // 4896

// IT'S DEFAULT CONFIGURATION (SwiftIT §3.4): SF0 sets the resonant filter's cutoff from the Zxx parameter;
// Z80-Z8F set resonance in 16 steps from the fixed macro's own number; every other field is empty.
// (Defined after the anonymous namespace: a member function cannot be defined inside it.)



constexpr std::uint8_t kEnvelopeEnabled = 0x01;
constexpr std::uint8_t kEnvelopeLoop = 0x02;
constexpr std::uint8_t kEnvelopeSustain = 0x04;
constexpr std::uint8_t kEnvelopeCarry = 0x08;
constexpr std::uint8_t kEnvelopeFilter = 0x80;  // pitch envelope only

constexpr std::uint8_t kSampleAssociated = 0x01;
constexpr std::uint8_t kSample16Bit = 0x02;
constexpr std::uint8_t kSampleStereo = 0x04;
constexpr std::uint8_t kSampleCompressed = 0x08;
constexpr std::uint8_t kSampleLoop = 0x10;
constexpr std::uint8_t kSampleSustain = 0x20;
constexpr std::uint8_t kSamplePingPongLoop = 0x40;
constexpr std::uint8_t kSamplePingPongSustain = 0x80;

constexpr std::uint8_t kConvertSigned = 0x01;
constexpr std::uint8_t kConvertBigEndian = 0x02;
constexpr std::uint8_t kConvertDelta = 0x04;    // uncompressed: delta PCM; compressed: IT 2.15 scheme
constexpr std::uint8_t kConvertPtm8to16 = 0x08;  // 8-bit deltas expanded to 16-bit (PTM loader only)
constexpr std::uint8_t kConvertTxWave = 0x10;    // 12-bit TX-Wave (not decoded)

// The Cmwt value that separates the old instrument format from the modern one (ITTECH: "cmwt < 200h").
constexpr int kOldInstrumentFormatCeiling = 0x200;
// IT 2.14 added real stereo samples; older files that set the stereo flag never cleared it (OpenMPT
// documents the same workaround in ITSample::GetSampleFormat).
constexpr int kStereoFormatGeneration = 0x214;

// =============================================================================
// SMALL BOUNDED READERS
// =============================================================================

[[nodiscard]] bool rangeOk(std::span<const std::uint8_t> bytes, std::size_t offset,
                           std::size_t length) noexcept {
  return offset <= bytes.size() && length <= bytes.size() - offset;
}

[[nodiscard]] std::uint8_t readU8(std::span<const std::uint8_t> bytes, std::size_t offset) noexcept {
  return offset < bytes.size() ? bytes[offset] : std::uint8_t{0};
}

[[nodiscard]] std::uint16_t readU16(std::span<const std::uint8_t> bytes, std::size_t offset) noexcept {
  const std::uint32_t low = readU8(bytes, offset);
  const std::uint32_t high = readU8(bytes, offset + 1);
  return static_cast<std::uint16_t>(low | (high << 8));
}

[[nodiscard]] std::uint32_t readU32(std::span<const std::uint8_t> bytes, std::size_t offset) noexcept {
  const std::uint32_t b0 = readU8(bytes, offset);
  const std::uint32_t b1 = readU8(bytes, offset + 1);
  const std::uint32_t b2 = readU8(bytes, offset + 2);
  const std::uint32_t b3 = readU8(bytes, offset + 3);
  return b0 | (b1 << 8) | (b2 << 16) | (b3 << 24);
}

// A signed byte as IT stores envelope node values and PPS.
[[nodiscard]] int readI8(std::span<const std::uint8_t> bytes, std::size_t offset) noexcept {
  return static_cast<int>(static_cast<std::int8_t>(readU8(bytes, offset)));
}

[[nodiscard]] bool magicAt(std::span<const std::uint8_t> bytes, std::size_t offset,
                           const char (&magic)[5]) noexcept {
  if (!rangeOk(bytes, offset, 4)) return false;
  return bytes[offset] == static_cast<std::uint8_t>(magic[0]) &&
         bytes[offset + 1] == static_cast<std::uint8_t>(magic[1]) &&
         bytes[offset + 2] == static_cast<std::uint8_t>(magic[2]) &&
         bytes[offset + 3] == static_cast<std::uint8_t>(magic[3]);
}

// A fixed-size character field, read up to its first NUL and with trailing spaces trimmed (IT and the
// trackers that write IT pad these fields with spaces). The bytes are kept verbatim otherwise — the
// format is a DOS/CP437 byte string, not text.
[[nodiscard]] std::string readFixedString(std::span<const std::uint8_t> bytes, std::size_t offset,
                                          std::size_t length) {
  std::string text;
  text.reserve(length);
  for (std::size_t i = 0; i < length; ++i) {
    const std::uint8_t code = readU8(bytes, offset + i);
    if (code == 0) break;
    text.push_back(static_cast<char>(code));
  }
  while (!text.empty() && text.back() == ' ') text.pop_back();
  return text;
}

// The song message: ITTECH terminates it with a NUL and uses CR (0Dh) for newlines; ChibiTracker writes
// LF instead. Both are normalised to LF here and trailing NUL padding is dropped.
[[nodiscard]] std::string readMessage(std::span<const std::uint8_t> bytes, std::size_t offset,
                                      std::size_t length) {
  std::string raw;
  raw.reserve(length);
  for (std::size_t i = 0; i < length; ++i) raw.push_back(static_cast<char>(readU8(bytes, offset + i)));
  while (!raw.empty() && raw.back() == '\0') raw.pop_back();
  std::string text;
  text.reserve(raw.size());
  for (std::size_t i = 0; i < raw.size(); ++i) {
    const char c = raw[i];
    if (c == '\r') {
      text.push_back('\n');
      if (i + 1 < raw.size() && raw[i + 1] == '\n') ++i;
    } else {
      text.push_back(c);
    }
  }
  return text;
}

// --- diagnostic / report formatting (deterministic, English, no locale) -----

[[nodiscard]] std::string hexByte(std::uint8_t value) {
  char text[8] = {};
  (void)std::snprintf(text, sizeof(text), "0x%02X", static_cast<unsigned>(value));
  return std::string(text);
}

[[nodiscard]] std::string hexWord(int value) {
  char text[8] = {};
  (void)std::snprintf(text, sizeof(text), "0x%04X", static_cast<unsigned>(value & 0xFFFF));
  return std::string(text);
}

[[nodiscard]] std::string hexDword(std::uint32_t value) {
  char text[12] = {};
  (void)std::snprintf(text, sizeof(text), "0x%08X", static_cast<unsigned>(value));
  return std::string(text);
}

[[nodiscard]] std::string dec(std::size_t value) { return std::to_string(value); }

// The two-byte form used inside itVersionText ("2.15", "1.29").
[[nodiscard]] std::string versionDigits(int major, int minorByte) {
  char minor[4] = {};
  (void)std::snprintf(minor, sizeof(minor), "%02X", static_cast<unsigned>(minorByte & 0xFF));
  return std::to_string(major) + "." + std::string(minor);
}

[[nodiscard]] Error makeError(Code code, std::string detail, std::uint64_t offset) {
  Error error;
  error.code = code;
  error.detail = std::move(detail);
  error.offset = offset;
  return error;
}

template <class T>
[[nodiscard]] Result<T> failWith(Code code, std::string detail, std::uint64_t offset) {
  Result<T> result;
  result.error = makeError(code, detail, offset);
  return result;
}

void diagnose(Module& module, std::string text) { module.diagnostics.push_back(std::move(text)); }

// Counters collected while parsing sections and emitted, in this order, after the line-oriented section
// diagnostics so the report is deterministic. These are the "many small malformed files" aggregates that
// would otherwise flood the list with one line per cell.
struct ParseStats {
  int weirdPanValues = 0;
  int firstWeirdPanChannel = -1;
  std::uint8_t firstWeirdPanValue = 0;
  int clampedChannelVolumes = 0;
  int ordersPastPatternList = 0;
  int firstPastPatternOrderIndex = -1;
  int firstPastPatternValue = 0;
  int invalidOrderValues = 0;
  int firstInvalidOrderIndex = -1;
  std::uint8_t firstInvalidOrderValue = 0;
  int highNoteCells = 0;   // note bytes 120..127: real pitches above B-9, preserved
  int badEffectCells = 0;  // effect bytes above 26 (A..Z), preserved raw and ignored by the importer
};

// =============================================================================
// BIT READER AND THE TWO IT SAMPLE DECOMPRESSORS
// =============================================================================
//
// IT compressed-sample data is a sequence of self-contained blocks. Every block is
//   u16 byteLength, then byteLength bytes of a LSB-first bit stream.
// The decoder starts at a bit width of 9 (8-bit samples) or 17 (16-bit samples) and changes width when a
// value matches a marker; the value is then sign-extended and integrated (once for IT 2.14, twice for
// IT 2.15). This is the algorithm from ITTECH 2.14/2.15 as implemented by Cubic Player's itsex.c and
// re-checked against pyitcompress.py, not a re-invention.

class BitReader {
 public:
  explicit BitReader(std::span<const std::uint8_t> data) noexcept : data_(data) {}

  // Reads `bits` (1..17 in this format) LSB-first. Past the end of the block the stream reads as zero
  // bits, which is what the reference decoders' calloc'd buffer does; the caller bounds the number of
  // samples so that only a malformed block ever reaches the padding.
  [[nodiscard]] std::uint32_t read(int bits) noexcept {
    if (bits <= 0) return 0;
    while (bitCount_ < bits) {
      std::uint32_t byte = 0;
      if (position_ < data_.size()) byte = data_[position_];
      ++position_;
      buffer_ |= byte << bitCount_;
      bitCount_ += 8;
    }
    const std::uint32_t value = buffer_ & ((std::uint32_t{1} << bits) - 1);
    buffer_ >>= bits;
    bitCount_ -= bits;
    return value;
  }

 private:
  std::span<const std::uint8_t> data_;
  std::size_t position_ = 0;
  std::uint32_t buffer_ = 0;
  int bitCount_ = 0;
};

// 8-bit block: returns false when the stream reaches an impossible bit width (malformed data).
[[nodiscard]] bool decompressBlock8(std::span<const std::uint8_t> block, std::uint16_t* out,
                                    std::size_t count, bool it215) {
  BitReader bits(block);
  int width = 9;
  int d1 = 0;
  int d2 = 0;
  for (std::size_t produced = 0; produced < count;) {
    if (width < 1 || width > 9) return false;
    const std::uint32_t raw = bits.read(width);
    if (width < 7) {
      // Method 1 (1-6 bits): a "1000..." value signals a width change; 3 more bits + 1 are the width.
      if (raw == (std::uint32_t{1} << (width - 1))) {
        const int newWidth = static_cast<int>(bits.read(3)) + 1;
        width = newWidth < width ? newWidth : newWidth + 1;
        continue;
      }
    } else if (width < 9) {
      // Method 2 (7-8 bits): values just below/above the sign bit encode a width change.
      const int border = (0xFF >> (9 - width)) - 4;
      const int value = static_cast<int>(raw);
      if (value > border && value <= border + 8) {
        const int newWidth = value - border;
        width = newWidth < width ? newWidth : newWidth + 1;
        continue;
      }
    } else {
      // Method 3 (9 bits): bit 8 set means the low 8 bits + 1 are the new width. Unlike methods 1/2 this
      // can name any width, so an invalid one is a real error rather than an out-of-range read.
      if ((raw & 0x100u) != 0) {
        width = static_cast<int>((raw + 1u) & 0xFFu);
        if (width < 1 || width > 9) return false;
        continue;
      }
    }
    int value = 0;
    if (width < 8) {
      const int shift = 8 - width;
      value = static_cast<int>(static_cast<std::int8_t>(static_cast<std::uint8_t>((raw << shift) & 0xFFu)));
      value >>= shift;
    } else {
      value = static_cast<int>(static_cast<std::int8_t>(static_cast<std::uint8_t>(raw & 0xFFu)));
    }
    d1 = (d1 + value) & 0xFF;
    d2 = (d2 + d1) & 0xFF;
    out[produced++] = static_cast<std::uint16_t>(it215 ? d2 : d1);
  }
  return true;
}

// 16-bit block: same state machine with a 17-bit start, 4-bit width-change fetches and 16-bit integrators.
[[nodiscard]] bool decompressBlock16(std::span<const std::uint8_t> block, std::uint16_t* out,
                                     std::size_t count, bool it215) {
  BitReader bits(block);
  int width = 17;
  int d1 = 0;
  int d2 = 0;
  for (std::size_t produced = 0; produced < count;) {
    if (width < 1 || width > 17) return false;
    const std::uint32_t raw = bits.read(width);
    if (width < 7) {
      if (raw == (std::uint32_t{1} << (width - 1))) {
        const int newWidth = static_cast<int>(bits.read(4)) + 1;
        width = newWidth < width ? newWidth : newWidth + 1;
        continue;
      }
    } else if (width < 17) {
      const int border = (0xFFFF >> (17 - width)) - 8;
      const int value = static_cast<int>(raw);
      if (value > border && value <= border + 16) {
        const int newWidth = value - border;
        width = newWidth < width ? newWidth : newWidth + 1;
        continue;
      }
    } else {
      if ((raw & 0x10000u) != 0) {
        width = static_cast<int>((raw + 1u) & 0xFFu);
        if (width < 1 || width > 17) return false;
        continue;
      }
    }
    int value = 0;
    if (width < 16) {
      const int shift = 16 - width;
      value = static_cast<int>(
          static_cast<std::int16_t>(static_cast<std::uint16_t>((raw << shift) & 0xFFFFu)));
      value >>= shift;
    } else {
      value = static_cast<int>(static_cast<std::int16_t>(static_cast<std::uint16_t>(raw & 0xFFFFu)));
    }
    d1 = (d1 + value) & 0xFFFF;
    d2 = (d2 + d1) & 0xFFFF;
    out[produced++] = static_cast<std::uint16_t>(it215 ? d2 : d1);
  }
  return true;
}

// =============================================================================
// SAMPLE PCM
// =============================================================================
//
// Decoding is two steps so that uncompressed and compressed samples share everything after the bit
// stream: first the STORED CODES (one per frame per channel, channel-planar, exactly as the conversion
// byte describes them), then canonical signed 16-bit interleaved PCM. `SampleLayout` is the effective
// shape after the two documented workarounds (pre-2.14 bogus stereo, 16-bit planar stereo).

struct SampleLayout {
  std::uint32_t frames = 0;
  int channels = 1;
  bool sixteenBit = false;
  bool signedSamples = true;
  bool bigEndian = false;
  bool delta = false;      // uncompressed PCM stored as deltas (compressed samples integrate internally)
  bool ptm8to16 = false;   // 16-bit PTM-style sample stored as 8-bit deltas
  bool compressed = false;
  bool it215 = false;
};

// Converts channel-planar stored codes to canonical signed 16-bit interleaved PCM for `framesDecoded`
// frames. `codeStride` is the per-channel stride in `codes` (equal to framesDecoded for a complete sample,
// larger when a compressed stereo sample was cut short by truncation). Works on the file's stored code
// domain first (delta integration is modulo the sample width), then applies the signed/unsigned
// conversion, so 8-bit unsigned, 16-bit unsigned and delta all land on the same canonical scale.
void canonicalisePcm(std::span<const std::uint16_t> codes, const SampleLayout& layout,
                     std::size_t framesDecoded, std::size_t codeStride,
                     std::vector<std::int16_t>& pcm) {
  const std::size_t channels = static_cast<std::size_t>(layout.channels);
  pcm.assign(framesDecoded * channels, 0);
  if (channels == 0 || framesDecoded == 0 || codeStride < framesDecoded) return;
  const std::uint32_t mask = layout.sixteenBit ? 0xFFFFu : 0xFFu;
  for (std::size_t channel = 0; channel < channels; ++channel) {
    std::uint32_t previous = 0;
    for (std::size_t frame = 0; frame < framesDecoded; ++frame) {
      std::uint32_t code = codes[channel * codeStride + frame];
      if (layout.ptm8to16) code <<= 8;
      if (layout.delta && !layout.compressed) {
        code = (previous + code) & mask;
        previous = code;
      } else {
        code &= mask;
      }
      int value = 0;
      if (!layout.sixteenBit) {
        const std::uint32_t unsignedByte = code & 0xFFu;
        if (layout.signedSamples) {
          value = static_cast<int>(static_cast<std::int8_t>(static_cast<std::uint8_t>(unsignedByte))) << 8;
        } else {
          value = (static_cast<int>(unsignedByte) - 128) << 8;
        }
      } else if (layout.signedSamples) {
        value = static_cast<int>(static_cast<std::int16_t>(static_cast<std::uint16_t>(code)));
      } else {
        value = static_cast<int>(code) - 32768;
      }
      pcm[frame * channels + channel] = static_cast<std::int16_t>(value);
    }
  }
}

// Reads the stored codes of an UNCOMPRESSED sample. Returns the number of frames actually available
// (everything from the sample pointer to the end of the file); `truncated` says the header claims more.
[[nodiscard]] std::size_t readUncompressedCodes(std::span<const std::uint8_t> bytes,
                                                std::uint32_t samplePointer,
                                                const SampleLayout& layout,
                                                std::vector<std::uint16_t>& codes,
                                                bool& truncated) {
  const std::size_t bytesPerCode = layout.ptm8to16 ? 1 : (layout.sixteenBit ? 2 : 1);
  const std::size_t channels = static_cast<std::size_t>(layout.channels);
  const std::size_t bytesPerFrame = bytesPerCode * channels;
  const std::size_t available =
      samplePointer < bytes.size() ? bytes.size() - static_cast<std::size_t>(samplePointer) : 0;
  const std::size_t framesAvailable = bytesPerFrame == 0 ? 0 : available / bytesPerFrame;
  const std::size_t frames = std::min<std::size_t>(static_cast<std::size_t>(layout.frames),
                                                   framesAvailable);
  truncated = frames < static_cast<std::size_t>(layout.frames);
  codes.assign(frames * channels, 0);
  for (std::size_t channel = 0; channel < channels; ++channel) {
    for (std::size_t frame = 0; frame < frames; ++frame) {
      const std::size_t offset = static_cast<std::size_t>(samplePointer) +
                                 channel * static_cast<std::size_t>(layout.frames) * bytesPerCode +
                                 frame * bytesPerCode;
      std::uint16_t code = 0;
      if (bytesPerCode == 2) {
        code = readU16(bytes, offset);
        if (layout.bigEndian) {
          code = static_cast<std::uint16_t>((code >> 8) | (code << 8));
        }
      } else {
        code = readU8(bytes, offset);
      }
      codes[channel * frames + frame] = code;
    }
  }
  return frames;
}

// Decodes a COMPRESSED sample (IT 2.14 or 2.15, mono or stereo). The stored data is block-framed;
// `consumedEnd` is the file offset just past the last block read, so the caller can keep the stored bytes
// for a writer. On malformed data the function decodes what it can, reports `truncated` (the header claims
// more frames than the data carries) and/or `badWidth` (a block contains an impossible bit-width opcode),
// and leaves the rest of the PCM at zero.
[[nodiscard]] std::size_t readCompressedCodes(std::span<const std::uint8_t> bytes,
                                              std::uint32_t samplePointer,
                                              const SampleLayout& layout,
                                              std::vector<std::uint16_t>& codes, bool& truncated,
                                              bool& badWidth, std::size_t& consumedEnd) {
  const std::size_t channels = static_cast<std::size_t>(layout.channels);
  const std::size_t start = static_cast<std::size_t>(samplePointer);
  const std::size_t available = start < bytes.size() ? bytes.size() - start : 0;
  // Each compressed byte can carry at most 8 one-bit values, so the whole sample cannot decode to more
  // than 8 * available codes. That caps the one allocation a lying header can force.
  const std::size_t codeCap = available * 8 + 16;
  const std::size_t targetFrames = std::min<std::size_t>(
      static_cast<std::size_t>(layout.frames), codeCap / (channels == 0 ? 1 : channels));
  codes.assign(targetFrames * channels, 0);
  std::size_t position = start;
  std::size_t framesDecoded = targetFrames;
  bool ranOut = false;
  truncated = false;
  badWidth = false;
  for (std::size_t channel = 0; channel < channels; ++channel) {
    std::size_t written = 0;
    while (written < targetFrames) {
      if (!rangeOk(bytes, position, 2)) {
        ranOut = true;
        break;
      }
      const std::size_t blockBytes = readU16(bytes, position);
      position += 2;
      if (blockBytes == 0) continue;  // malformed zero-length block: skip (OpenMPT does the same)
      const std::size_t blockAvailable = position < bytes.size() ? bytes.size() - position : 0;
      const std::size_t blockTake = std::min<std::size_t>(blockBytes, blockAvailable);
      const bool blockShort = blockTake < blockBytes;
      const std::size_t blockSampleLimit =
          layout.sixteenBit ? kCompressedBlockSamples16 : kCompressedBlockSamples8;
      std::size_t blockSamples = std::min<std::size_t>(targetFrames - written, blockSampleLimit);
      // A legit block cannot hold more than 8 samples per byte (width 1 is the minimum), so clamping to
      // that bound never truncates valid data and stops a tiny block from claiming 0x8000 samples of
      // zero-padding.
      blockSamples = std::min<std::size_t>(blockSamples, blockTake * 8 + 8);
      const std::span<const std::uint8_t> block(bytes.data() + position, blockTake);
      std::uint16_t* target = codes.data() + channel * targetFrames + written;
      const bool ok = layout.sixteenBit
                          ? decompressBlock16(block, target, blockSamples, layout.it215)
                          : decompressBlock8(block, target, blockSamples, layout.it215);
      position += blockTake;
      if (!ok) {
        // The block's values are not trustworthy; only frames from earlier complete blocks count.
        badWidth = true;
        ranOut = true;
        break;
      }
      written += blockSamples;
      if (blockShort) {
        ranOut = true;
        break;
      }
    }
    if (channel == 0) {
      framesDecoded = written;
    } else if (written < framesDecoded) {
      framesDecoded = written;
    }
    if (ranOut) {
      // A truncated file cannot contain the next channel's stream either; the remaining channels stay
      // silent and the caller emits one diagnostic.
      break;
    }
  }
  consumedEnd = std::min<std::size_t>(position, bytes.size());
  truncated = framesDecoded < static_cast<std::size_t>(layout.frames);
  return framesDecoded;
}

// =============================================================================
// PATTERNS
// =============================================================================

// The effective value a channel currently remembers for the "reuse last value" mask bits (bits 16..128).
struct ChannelMemory {
  std::int16_t note = kNone;
  std::int16_t instrument = kNone;
  std::int16_t volume = kNone;
  std::int16_t effect = kNone;
  std::uint8_t param = 0;
};

// Normalises a raw note byte the way IT's player reads it: 0..127 are pitches (120..127 are above the
// editor's B-9 but playable), 254 is note cut, 255 is key-off, and every other byte >= 128 is a note
// fade (ITTECH: "Others = note fade"). Returns the value for Cell::note.
[[nodiscard]] std::int16_t normaliseNote(std::uint8_t rawNote, ParseStats& stats) {
  if (rawNote < 128) {
    if (rawNote > kNoteMax) ++stats.highNoteCells;
    return static_cast<std::int16_t>(rawNote);
  }
  if (rawNote == kNoteCut) return kNoteCut;
  if (rawNote == kNoteOff) return kNoteOff;
  return kNoteFade;
}

void parsePattern(Module& module, std::span<const std::uint8_t> bytes, int patternIndex,
                  std::uint32_t offset, ParseStats& stats) {
  Pattern& pattern = module.patterns[static_cast<std::size_t>(patternIndex)];
  const std::string label = "pattern " + std::to_string(patternIndex);
  if (offset == 0) {
    // ITTECH: a null pattern offset is a real empty 64-row pattern slot, not a missing entry.
    pattern.present = false;
    pattern.rows = kDefaultRows;
    pattern.channels = 0;
    return;
  }
  if (!rangeOk(bytes, offset, kPatternHeaderBytes)) {
    diagnose(module, label + ": pattern header offset " + hexDword(offset) + " is outside the file (" +
                          dec(bytes.size()) + " bytes); treated as an empty slot");
    return;
  }
  const std::size_t patternOffset = static_cast<std::size_t>(offset);
  const std::size_t packedLength = readU16(bytes, patternOffset);
  int rows = readU16(bytes, patternOffset + 2);
  const std::size_t dataOffset = patternOffset + kPatternHeaderBytes;
  const std::size_t available = dataOffset < bytes.size() ? bytes.size() - dataOffset : 0;

  pattern.present = true;
  if (rows > kMaxPlausibleRows) {
    diagnose(module, label + ": row count " + dec(static_cast<std::size_t>(rows)) +
                          " exceeds the IT ceiling of 1024; clamped");
    rows = kMaxPlausibleRows;
  }
  pattern.rows = rows;

  std::size_t length = packedLength;
  if (length > available) {
    diagnose(module, label + ": packed data length " + dec(packedLength) + " runs past the end of the " +
                          "file (" + dec(available) + " bytes available); reading what is there");
    length = available;
  }
  const std::span<const std::uint8_t> data(bytes.data() + dataOffset, length);

  std::vector<std::array<Cell, kChannelCount>> grid(static_cast<std::size_t>(rows));
  std::array<std::uint8_t, kChannelCount> masks{};
  std::array<ChannelMemory, kChannelCount> memory{};
  std::size_t position = 0;
  int row = 0;
  int channels = 0;
  bool truncatedCell = false;

  while (row < rows && position < length) {
    const std::uint8_t channelByte = data[position++];
    if (channelByte == 0) {
      ++row;
      continue;
    }
    // ITTECH: Channel = (channelvariable-1) & 63. The channel byte is never 0 here (that ended the row),
    // so the subtraction is safe in unsigned arithmetic before the mask.
    const std::size_t channel = static_cast<std::size_t>((static_cast<int>(channelByte) - 1) & 63);
    if (channelByte & 0x80) {
      if (position >= length) {
        truncatedCell = true;
        break;
      }
      masks[channel] = data[position++];
    }
    if (static_cast<int>(channel) + 1 > channels) channels = static_cast<int>(channel) + 1;

    Cell& cell = grid[static_cast<std::size_t>(row)][channel];
    ChannelMemory& memoryOfChannel = memory[channel];
    const std::uint8_t mask = masks[channel];

    // Explicit values first (mask bits 1/2/4/8)...
    if ((mask & 0x01) != 0) {
      if (position >= length) {
        truncatedCell = true;
        break;
      }
      cell.note = normaliseNote(data[position++], stats);
      memoryOfChannel.note = cell.note;
    }
    if ((mask & 0x02) != 0) {
      if (position >= length) {
        truncatedCell = true;
        break;
      }
      const std::uint8_t rawInstrument = data[position++];
      // The file stores the instrument/sample number 1-based; 0 is "no instrument".
      cell.instrument = rawInstrument == 0 ? static_cast<std::int16_t>(kNone)
                                           : static_cast<std::int16_t>(rawInstrument);
      memoryOfChannel.instrument = cell.instrument;
    }
    if ((mask & 0x04) != 0) {
      if (position >= length) {
        truncatedCell = true;
        break;
      }
      cell.volume = static_cast<std::int16_t>(data[position++]);
      memoryOfChannel.volume = cell.volume;
    }
    if ((mask & 0x08) != 0) {
      if (position + 2 > length) {
        truncatedCell = true;
        break;
      }
      const std::uint8_t rawEffect = data[position];
      const std::uint8_t rawParam = data[position + 1];
      position += 2;
      if (rawEffect > 26) ++stats.badEffectCells;
      cell.effect = static_cast<std::int16_t>(rawEffect);
      cell.param = rawParam;
      memoryOfChannel.effect = cell.effect;
      memoryOfChannel.param = cell.param;
    }
    // ...then the reuse bits (16/32/64/128) copy this channel's memory, exactly as the file asks. A
    // channel with no value yet has kNone memory, so the cell stays empty (that is a malformed repeat,
    // not a crash and not a fake zero).
    if ((mask & 0x10) != 0) cell.note = memoryOfChannel.note;
    if ((mask & 0x20) != 0) cell.instrument = memoryOfChannel.instrument;
    if ((mask & 0x40) != 0) cell.volume = memoryOfChannel.volume;
    if ((mask & 0x80) != 0) {
      cell.effect = memoryOfChannel.effect;
      cell.param = memoryOfChannel.param;
    }
  }

  if (truncatedCell) {
    diagnose(module, label + ": packed data ends in the middle of a cell at byte " + dec(position) + " of " +
                          dec(length) + "; later cells and rows are silent");
  } else if (row < rows) {
    diagnose(module, label + ": packed data ends after row " + dec(static_cast<std::size_t>(row)) + " of " +
                          dec(static_cast<std::size_t>(rows)) + "; remaining rows are silent");
  }

  pattern.channels = channels;
  pattern.rowsData.resize(static_cast<std::size_t>(rows));
  if (channels > 0) {
    const std::size_t channelCount = static_cast<std::size_t>(channels);
    for (std::size_t rowIndex = 0; rowIndex < static_cast<std::size_t>(rows); ++rowIndex) {
      Row& rowOut = pattern.rowsData[rowIndex];
      rowOut.cells.assign(grid[rowIndex].begin(), grid[rowIndex].begin() + channelCount);
    }
  }
}

// =============================================================================
// INSTRUMENTS
// =============================================================================

// Envelope node values arrive in the file's own signed byte space. ITTECH gives the ranges per kind and
// the parser stores them in the units `EnvelopePoint` documents: volume 0..64, panning 0..64 with 32 as
// centre (file values are signed around 0), pitch -32..+32 (already signed). Carry (stored deltas) is
// applied first, on the raw signed values.
[[nodiscard]] int envelopeValueForKind(EnvelopeKind kind, int rawValue) {
  switch (kind) {
    case EnvelopeKind::Volume:
      return std::clamp(rawValue, 0, 64);
    case EnvelopeKind::Panning:
      return std::clamp(rawValue + 32, 0, 64);
    case EnvelopeKind::Pitch:
      return std::clamp(rawValue, -32, 32);
  }
  return 0;
}

[[nodiscard]] Envelope parseEnvelope(std::span<const std::uint8_t> bytes, std::size_t offset,
                                     EnvelopeKind kind, int instrumentIndex, Module& module) {
  Envelope envelope;
  envelope.kind = kind;
  const std::uint8_t flags = readU8(bytes, offset);
  envelope.enabled = (flags & kEnvelopeEnabled) != 0;
  envelope.loopEnabled = (flags & kEnvelopeLoop) != 0;
  envelope.sustainEnabled = (flags & kEnvelopeSustain) != 0;
  envelope.carry = (flags & kEnvelopeCarry) != 0;
  if (kind == EnvelopeKind::Pitch) {
    envelope.filter = (flags & kEnvelopeFilter) != 0;
  }
  const std::uint8_t nodeCount = readU8(bytes, offset + 1);
  envelope.loopBegin = readU8(bytes, offset + 2);
  envelope.loopEnd = readU8(bytes, offset + 3);
  envelope.sustainBegin = readU8(bytes, offset + 4);
  envelope.sustainEnd = readU8(bytes, offset + 5);

  int count = static_cast<int>(nodeCount);
  if (count > static_cast<int>(kEnvelopeNodeSlots)) {
    diagnose(module, "instrument " + std::to_string(instrumentIndex) + ": envelope declares " +
                          dec(static_cast<std::size_t>(count)) + " node points; IT has 25 slots, extras " +
                          "ignored");
    count = static_cast<int>(kEnvelopeNodeSlots);
  }
  envelope.pointCount = count;
  int carried = 0;
  for (std::size_t slot = 0; slot < kEnvelopeNodeSlots; ++slot) {
    const int stored = readI8(bytes, offset + 6 + slot * 3);
    const int tick = static_cast<int>(readU16(bytes, offset + 7 + slot * 3));
    carried += stored;
    const int absolute = envelope.carry ? carried : stored;
    envelope.points[slot].tick = tick;
    envelope.points[slot].value = envelopeValueForKind(kind, absolute);
  }
  if (envelope.enabled && count < 1) {
    diagnose(module, "instrument " + std::to_string(instrumentIndex) +
                          ": envelope is enabled but has no node points; left empty");
  }
  return envelope;
}

// The keyboard table is 120 {note, sample} pairs: `note` is the pitch the sample is transposed to (0..119,
// C-0..B-9) and `sample` is the 1-based sample number (0 = no sample). A transposition byte above B-9 is
// not a pitch; IT and OpenMPT fall back to the pressed key, so the parser does the same.
void parseKeyboard(std::span<const std::uint8_t> bytes, std::size_t offset, Instrument& instrument) {
  for (std::size_t key = 0; key < kKeyboardEntries; ++key) {
    const int note = readU8(bytes, offset + key * 2);
    const int sample = readU8(bytes, offset + key * 2 + 1);
    instrument.keyboardNote[key] = note <= kNoteMax ? note : static_cast<int>(key);
    instrument.keyboardSample[key] = sample;
  }
}

// The pre-2.04 instrument format (ITTECH "Old Impulse Instrument Format"). Only the fields the old format
// actually carries are decoded; the 200-byte "pre-computed envelope" image at +0x130 is NOT decoded (it is
// an interpolation cache), the real node list is the 25 {tick, value} pairs at +0x1F8 whose tick 0xFF
// terminates the envelope (OpenMPT's ITOldInstrument::ConvertToMPT reads it the same way).
void parseOldInstrument(std::span<const std::uint8_t> bytes, std::size_t offset, Instrument& instrument,
                        int instrumentIndex, Module& module) {
  instrument.filename = readFixedString(bytes, offset + 4, 13);
  const std::uint8_t flags = readU8(bytes, offset + 0x11);
  instrument.name = readFixedString(bytes, offset + 0x20, 26);
  instrument.fadeOut = readU16(bytes, offset + 0x18);
  instrument.nna = readU8(bytes, offset + 0x1A);
  instrument.dct = readU8(bytes, offset + 0x1B);  // old format's DNC: 0 = off, 1 = note
  instrument.dca = 0;
  parseKeyboard(bytes, offset + 0x40, instrument);

  Envelope& volume = instrument.volumeEnvelope;
  volume.enabled = (flags & kEnvelopeEnabled) != 0;
  volume.loopEnabled = (flags & kEnvelopeLoop) != 0;
  volume.sustainEnabled = (flags & kEnvelopeSustain) != 0;
  volume.loopBegin = readU8(bytes, offset + 0x12);
  volume.loopEnd = readU8(bytes, offset + 0x13);
  volume.sustainBegin = readU8(bytes, offset + 0x14);
  volume.sustainEnd = readU8(bytes, offset + 0x15);
  int points = 0;
  for (std::size_t node = 0; node < kEnvelopeNodeSlots; ++node) {
    const int tick = readU8(bytes, offset + 0x1F8 + node * 2);
    if (tick == 0xFF) break;
    const int value = readU8(bytes, offset + 0x1F9 + node * 2);
    volume.points[node].tick = tick;
    volume.points[node].value = std::clamp(value, 0, 64);
    ++points;
  }
  volume.pointCount = points;
  // The old format's loop numbers are node indices; a loop that points past the real node count is
  // disabled, as OpenMPT does (the bit would otherwise loop over garbage).
  if (std::max(volume.loopBegin, volume.loopEnd) >= points) volume.loopEnabled = false;
  if (std::max(volume.sustainBegin, volume.sustainEnd) >= points) volume.sustainEnabled = false;
  instrument.globalVolume = 128;  // the old format has no global volume; full scale is the IT default
  instrument.defaultPan = 128;    // ... and no default pan either
  instrument.pitchPanCentre = 60;
  diagnose(module, "instrument " + std::to_string(instrumentIndex) +
                        ": pre-2.04 (old) instrument format; decoded name, keyboard map and volume " +
                        "envelope only");
}

void parseModernInstrument(std::span<const std::uint8_t> bytes, std::size_t offset, Instrument& instrument,
                           int instrumentIndex, Module& module) {
  instrument.filename = readFixedString(bytes, offset + 4, 13);
  instrument.nna = readU8(bytes, offset + 0x11);
  instrument.dct = readU8(bytes, offset + 0x12);
  instrument.dca = readU8(bytes, offset + 0x13);
  instrument.fadeOut = readU16(bytes, offset + 0x14);
  instrument.pitchPanSeparation = std::clamp(readI8(bytes, offset + 0x16), -32, 32);
  instrument.pitchPanCentre = std::min<int>(readU8(bytes, offset + 0x17), 119);
  instrument.globalVolume = std::min<int>(readU8(bytes, offset + 0x18), 128);
  const std::uint8_t defaultPan = readU8(bytes, offset + 0x19);
  // ITTECH: DfP bit 7 set means "do not use the instrument's pan" (the opposite of the sample header).
  instrument.defaultPan =
      (defaultPan & 0x80) != 0 ? 128 : std::min<int>(defaultPan & 0x7F, 64);
  instrument.randomVolume = std::min<int>(readU8(bytes, offset + 0x1A), 100);
  instrument.randomPanning = std::min<int>(readU8(bytes, offset + 0x1B), 64);
  // +0x1C TrkVers and +0x1E NoS are only meaningful in standalone .iti instrument files.
  instrument.name = readFixedString(bytes, offset + 0x20, 26);
  instrument.filterCutoff = readU8(bytes, offset + 0x3A) & 0x7F;
  instrument.filterResonance = readU8(bytes, offset + 0x3B) & 0x7F;
  // BIT 7 IS "USE THIS VALUE" (SwiftIT §3.6/§3.8 errata; OpenMPT stores the enable flag there). Keeping it
  // apart from the value is what lets the writer put the file back as it was: 0x7F with the bit clear is
  // "no initial filter", not "cutoff 127".
  instrument.filterCutoffSet = (readU8(bytes, offset + 0x3A) & 0x80) != 0;
  instrument.filterResonanceSet = (readU8(bytes, offset + 0x3B) & 0x80) != 0;
  instrument.midiChannel = readU8(bytes, offset + 0x3C);
  instrument.midiProgram = readU8(bytes, offset + 0x3D);
  instrument.midiBank = static_cast<int>(readU16(bytes, offset + 0x3E));
  parseKeyboard(bytes, offset + 0x40, instrument);
  instrument.volumeEnvelope = parseEnvelope(bytes, offset + 0x130, EnvelopeKind::Volume, instrumentIndex, module);
  instrument.panEnvelope = parseEnvelope(bytes, offset + 0x182, EnvelopeKind::Panning, instrumentIndex, module);
  instrument.pitchEnvelope = parseEnvelope(bytes, offset + 0x1D4, EnvelopeKind::Pitch, instrumentIndex, module);

  // The four bytes after the pitch envelope. IT writes padding here; OpenMPT puts its extended
  // instrument marker ("XTPM" forward, "MPTX" in a few OpenMPT versions) in the same slot. Decoded raw so
  // a writer can reproduce them, but they are not musical vibrato (that is a sample property).
  const std::uint8_t pad0 = readU8(bytes, offset + 0x226);
  const std::uint8_t pad1 = readU8(bytes, offset + 0x227);
  const std::uint8_t pad2 = readU8(bytes, offset + 0x228);
  const std::uint8_t pad3 = readU8(bytes, offset + 0x229);
  const bool openMptExtended = (pad0 == 'X' && pad1 == 'T' && pad2 == 'P' && pad3 == 'M') ||
                               (pad0 == 'M' && pad1 == 'P' && pad2 == 'T' && pad3 == 'X');
  if (openMptExtended) {
    diagnose(module, "instrument " + std::to_string(instrumentIndex) +
                          ": OpenMPT extended instrument (XTPM sample map); the 16-bit sample-number " +
                          "high bytes are ignored");
  } else {
    instrument.vibratoSpeed = pad0;
    instrument.vibratoDepth = pad1;
    instrument.vibratoSweep = pad2;
    instrument.vibratoWaveform = pad3;
  }
}

void parseInstrument(Module& module, std::span<const std::uint8_t> bytes, int instrumentIndex,
                     std::uint32_t offset, int compatibleVersion) {
  Instrument& instrument = module.instruments[static_cast<std::size_t>(instrumentIndex)];
  const std::string label = "instrument " + std::to_string(instrumentIndex + 1);  // IT numbers from 1
  if (offset == 0) return;  // an empty instrument slot (the offset table's null pointer)
  if (!rangeOk(bytes, offset, kInstrumentHeaderBytes)) {
    diagnose(module, label + ": header offset " + hexDword(offset) + " is outside the file (" +
                          dec(bytes.size()) + " bytes); slot left empty");
    return;
  }
  const std::size_t headerOffset = static_cast<std::size_t>(offset);
  if (!magicAt(bytes, headerOffset, "IMPI")) {
    diagnose(module, label + ": no IMPI magic at offset " + hexDword(offset) + "; slot left empty");
    return;
  }
  instrument.present = true;
  if (compatibleVersion < kOldInstrumentFormatCeiling) {
    parseOldInstrument(bytes, headerOffset, instrument, instrumentIndex + 1, module);
  } else {
    parseModernInstrument(bytes, headerOffset, instrument, instrumentIndex + 1, module);
  }
}

// =============================================================================
// SAMPLES
// =============================================================================

void parseSample(Module& module, std::span<const std::uint8_t> bytes, int sampleIndex,
                 std::uint32_t offset, int createdVersion) {
  Sample& sample = module.samples[static_cast<std::size_t>(sampleIndex)];
  const std::string label = "sample " + std::to_string(sampleIndex + 1);  // IT numbers from 1
  if (offset == 0) return;  // an empty sample slot
  if (!rangeOk(bytes, offset, kSampleHeaderBytes)) {
    diagnose(module, label + ": header offset " + hexDword(offset) + " is outside the file (" +
                          dec(bytes.size()) + " bytes); slot left empty");
    return;
  }
  const std::size_t headerOffset = static_cast<std::size_t>(offset);
  if (!magicAt(bytes, headerOffset, "IMPS")) {
    diagnose(module, label + ": no IMPS magic at offset " + hexDword(offset) + "; slot left empty");
    return;
  }
  const std::uint8_t flags = readU8(bytes, headerOffset + 0x12);
  sample.present = (flags & kSampleAssociated) != 0;
  sample.filename = readFixedString(bytes, headerOffset + 4, 13);
  sample.globalVolume = std::min<int>(readU8(bytes, headerOffset + 0x11), 64);
  sample.volume = std::min<int>(readU8(bytes, headerOffset + 0x13), 64);
  sample.name = readFixedString(bytes, headerOffset + 0x14, 26);
  sample.sixteenBit = (flags & kSample16Bit) != 0;
  sample.compressed = (flags & kSampleCompressed) != 0;
  sample.looped = (flags & kSampleLoop) != 0;
  sample.sustainLooped = (flags & kSampleSustain) != 0;
  sample.pingPongLoop = (flags & kSamplePingPongLoop) != 0;
  sample.pingPongSustain = (flags & kSamplePingPongSustain) != 0;
  sample.convert = readU8(bytes, headerOffset + 0x2E);
  const std::uint8_t defaultPan = readU8(bytes, headerOffset + 0x2F);
  sample.hasDefaultPan = (defaultPan & 0x80) != 0;
  sample.defaultPan = sample.hasDefaultPan ? std::min<int>(defaultPan & 0x7F, 64) : 32;
  sample.lengthFrames = readU32(bytes, headerOffset + 0x30);
  sample.loopBegin = readU32(bytes, headerOffset + 0x34);
  sample.loopEnd = readU32(bytes, headerOffset + 0x38);
  sample.c5Speed = readU32(bytes, headerOffset + 0x3C);
  sample.sustainBegin = readU32(bytes, headerOffset + 0x40);
  sample.sustainEnd = readU32(bytes, headerOffset + 0x44);
  const std::uint32_t samplePointer = readU32(bytes, headerOffset + 0x48);
  sample.vibratoSpeed = readU8(bytes, headerOffset + 0x4C);
  sample.vibratoDepth = readU8(bytes, headerOffset + 0x4D);
  sample.vibratoSweep = readU8(bytes, headerOffset + 0x4E);
  sample.vibratoWaveform = readU8(bytes, headerOffset + 0x4F);

  if (sample.c5Speed == 0) sample.c5Speed = 8363;  // ITTECH: C5Speed 0 is invalid; 8363 is the IT default
  if (sample.looped && sample.loopEnd > sample.lengthFrames) {
    diagnose(module, label + ": loop end " + dec(sample.loopEnd) + " is past the sample length " +
                          dec(sample.lengthFrames) + "; loop points kept as stored");
  }
  if (sample.sustainLooped && sample.sustainEnd > sample.lengthFrames) {
    diagnose(module, label + ": sustain loop end " + dec(sample.sustainEnd) + " is past the sample length " +
                          dec(sample.lengthFrames) + "; loop points kept as stored");
  }
  if (!sample.present || sample.lengthFrames == 0) return;

  // --- effective shape -----------------------------------------------------
  SampleLayout layout;
  layout.frames = sample.lengthFrames;
  layout.sixteenBit = sample.sixteenBit;
  layout.signedSamples = (sample.convert & kConvertSigned) != 0;
  layout.bigEndian = (sample.convert & kConvertBigEndian) != 0;
  layout.ptm8to16 = sample.sixteenBit && (sample.convert & kConvertPtm8to16) != 0;
  layout.compressed = sample.compressed;
  layout.it215 = sample.compressed && (sample.convert & kConvertDelta) != 0;
  layout.delta = !sample.compressed && (sample.convert & kConvertDelta) != 0;
  sample.stereo = (flags & kSampleStereo) != 0;
  if (sample.stereo && createdVersion < kStereoFormatGeneration) {
    // Old IT versions never cleared the stereo flag on samples they imported; stereo samples only exist
    // from IT 2.14 on, so this flag is bogus and the file's data is mono (OpenMPT's workaround).
    diagnose(module, label + ": stereo flag set in a pre-2.14 file; decoded as mono");
    sample.stereo = false;
  }
  layout.channels = sample.stereo ? 2 : 1;
  sample.channels = layout.channels;

  if ((sample.convert & kConvertTxWave) != 0) {
    diagnose(module, label + ": TX-Wave 12-bit convert flag (0x10) is not decoded; PCM left empty");
    return;
  }

  const std::size_t dataPointer = static_cast<std::size_t>(samplePointer);
  if (dataPointer >= bytes.size() && layout.frames > 0) {
    diagnose(module, label + ": data pointer " + hexDword(samplePointer) + " is outside the file (" +
                          dec(bytes.size()) + " bytes); PCM left silent");
    return;
  }

  std::vector<std::uint16_t> codes;
  bool truncated = false;
  bool badWidth = false;
  std::size_t framesDecoded = 0;
  std::size_t codeStride = 0;
  std::size_t consumedEnd = dataPointer;
  if (layout.compressed) {
    framesDecoded = readCompressedCodes(bytes, samplePointer, layout, codes, truncated, badWidth, consumedEnd);
    codeStride = codes.size() / static_cast<std::size_t>(layout.channels);
    // Keep the compressed byte stream (block headers included) for a writer that wants to re-emit it.
    sample.rawBytes.assign(bytes.begin() + static_cast<std::ptrdiff_t>(dataPointer),
                           bytes.begin() + static_cast<std::ptrdiff_t>(consumedEnd));
  } else {
    framesDecoded = readUncompressedCodes(bytes, samplePointer, layout, codes, truncated);
    codeStride = framesDecoded;
    const std::size_t bytesPerCode = layout.ptm8to16 ? 1 : (layout.sixteenBit ? 2 : 1);
    const std::size_t wanted =
        static_cast<std::size_t>(layout.frames) * bytesPerCode * static_cast<std::size_t>(layout.channels);
    const std::size_t available = dataPointer < bytes.size() ? bytes.size() - dataPointer : 0;
    const std::size_t take = std::min<std::size_t>(wanted, available);
    sample.rawBytes.assign(bytes.begin() + static_cast<std::ptrdiff_t>(dataPointer),
                           bytes.begin() + static_cast<std::ptrdiff_t>(dataPointer + take));
  }

  canonicalisePcm(codes, layout, framesDecoded, codeStride, sample.pcm);
  if (badWidth) {
    diagnose(module, label + ": compressed data contains an invalid bit-width opcode; the rest of the " +
                          "sample is silent");
  }
  if (truncated) {
    diagnose(module, label + ": sample data is truncated; decoded " + dec(framesDecoded) + " of " +
                          dec(static_cast<std::size_t>(layout.frames)) + " frames (the missing part is " +
                          "silent)");
  }
}

// =============================================================================
// THE PARSE
// =============================================================================

[[nodiscard]] Result<Module> parseModule(std::span<const std::uint8_t> bytes) {
  if (bytes.size() < kHeaderBytes) {
    return failWith<Module>(Code::TooSmall,
                            "an .it header is 192 bytes; the buffer has " + dec(bytes.size()),
                            static_cast<std::uint64_t>(bytes.size()));
  }
  if (!magicAt(bytes, 0, "IMPM")) {
    return failWith<Module>(Code::BadSignature, "IMPM signature not found at offset 0", 0);
  }

  const int orderCount = readU16(bytes, 0x20);
  const int instrumentCount = readU16(bytes, 0x22);
  const int sampleCount = readU16(bytes, 0x24);
  const int patternCount = readU16(bytes, 0x26);
  if (orderCount > kMaxOrders) {
    return failWith<Module>(Code::CorruptHeader,
                            "order count " + dec(static_cast<std::size_t>(orderCount)) +
                                " exceeds IT's limit of " + dec(static_cast<std::size_t>(kMaxOrders)),
                            0x20);
  }
  if (instrumentCount > kMaxInstruments) {
    return failWith<Module>(Code::CorruptHeader,
                            "instrument count " + dec(static_cast<std::size_t>(instrumentCount)) +
                                " exceeds IT's limit of " + dec(static_cast<std::size_t>(kMaxInstruments)),
                            0x22);
  }
  if (sampleCount > kMaxSamples) {
    return failWith<Module>(Code::CorruptHeader,
                            "sample count " + dec(static_cast<std::size_t>(sampleCount)) +
                                " exceeds IT's limit of " + dec(static_cast<std::size_t>(kMaxSamples)),
                            0x24);
  }
  if (patternCount > kMaxPatterns) {
    return failWith<Module>(Code::CorruptHeader,
                            "pattern count " + dec(static_cast<std::size_t>(patternCount)) +
                                " exceeds IT's limit of " + dec(static_cast<std::size_t>(kMaxPatterns)),
                            0x26);
  }
  const std::size_t offsetTableBytes =
      static_cast<std::size_t>(orderCount) +
      kTableWordCount * (static_cast<std::size_t>(instrumentCount) +
                         static_cast<std::size_t>(sampleCount) +
                         static_cast<std::size_t>(patternCount));
  if (!rangeOk(bytes, kHeaderBytes, offsetTableBytes)) {
    return failWith<Module>(Code::CorruptHeader,
                            "the order list and offset tables need " + dec(kHeaderBytes + offsetTableBytes) +
                                " bytes but the file is " + dec(bytes.size()) + " bytes",
                            kHeaderBytes);
  }

  Module module;
  Header& header = module.header;
  header.orderCount = orderCount;
  header.instrumentCount = instrumentCount;
  header.sampleCount = sampleCount;
  header.patternCount = patternCount;
  header.songName = readFixedString(bytes, 4, 26);
  header.highlightMinor = readU8(bytes, 0x1E);
  header.highlightMajor = readU8(bytes, 0x1F);
  header.createdWithVersion = readU16(bytes, 0x28);
  header.compatibleWithVersion = readU16(bytes, 0x2A);
  header.flags = readU16(bytes, 0x2C);
  header.special = readU16(bytes, 0x2E);
  header.stereo = (header.flags & kFlagStereo) != 0;
  header.useInstruments = (header.flags & kFlagInstruments) != 0;
  header.linearSlides = (header.flags & kFlagLinearSlides) != 0;
  header.oldEffects = (header.flags & kFlagOldEffects) != 0;
  header.linkEffectMemory = (header.flags & kFlagLinkGxx) != 0;
  header.midiPitchControllers = (header.flags & kFlagMidiPitch) != 0;
  header.hasMessage = (header.special & kSpecialMessage) != 0;
  header.hasMidiConfig = (header.special & kSpecialMidiConfig) != 0;
  header.globalVolume = readU8(bytes, 0x30);
  header.mixVolume = readU8(bytes, 0x31);
  header.initialSpeed = readU8(bytes, 0x32);
  header.initialTempo = readU8(bytes, 0x33);
  header.separation = readU8(bytes, 0x34);
  header.pitchWheelDepth = readU8(bytes, 0x35);
  const int messageLength = readU16(bytes, 0x36);
  const std::uint32_t messageOffset = readU32(bytes, 0x38);

  ParseStats stats;

  // --- channel panning and volume -----------------------------------------
  for (std::size_t channel = 0; channel < kChannelCount; ++channel) {
    const std::uint8_t rawPan = readU8(bytes, 0x40 + channel);
    if (rawPan == 0xFF) {
      // OpenMPT: 0xFF means the channel was never configured; leave IT's centre default.
      header.channelPan[channel] = 32;
      header.channelMuted[channel] = false;
    } else {
      header.channelMuted[channel] = (rawPan & 0x80) != 0;
      const std::uint8_t pan = static_cast<std::uint8_t>(rawPan & 0x7F);
      if (pan <= 64 || pan == 100 || pan == 101) {
        header.channelPan[channel] = pan;
      } else {
        ++stats.weirdPanValues;
        if (stats.firstWeirdPanChannel < 0) {
          stats.firstWeirdPanChannel = static_cast<int>(channel);
          stats.firstWeirdPanValue = rawPan;
        }
        header.channelPan[channel] = 32;
      }
    }
    const std::uint8_t volume = readU8(bytes, 0x80 + channel);
    if (volume > 64) {
      ++stats.clampedChannelVolumes;
      header.channelVolume[channel] = 64;
    } else {
      header.channelVolume[channel] = volume;
    }
  }
  if (stats.weirdPanValues > 0) {
    diagnose(module, "module: " + dec(static_cast<std::size_t>(stats.weirdPanValues)) +
                          " channel panning byte(s) are not valid IT panning values (first: channel " +
                          std::to_string(stats.firstWeirdPanChannel + 1) + " = " +
                          hexByte(stats.firstWeirdPanValue) + "); stored as centre");
  }
  if (stats.clampedChannelVolumes > 0) {
    diagnose(module, "module: " + dec(static_cast<std::size_t>(stats.clampedChannelVolumes)) +
                          " channel volume byte(s) above 64 were clamped");
  }

  // --- song message --------------------------------------------------------
  if (header.hasMessage && messageLength > 0) {
    if (!rangeOk(bytes, messageOffset, static_cast<std::size_t>(messageLength))) {
      diagnose(module, "module: song message (" + dec(static_cast<std::size_t>(messageLength)) +
                            " bytes at " + hexDword(messageOffset) + ") is outside the file; not decoded");
    } else {
      header.message = readMessage(bytes, messageOffset, static_cast<std::size_t>(messageLength));
    }
  }

  // --- order list and offset tables ---------------------------------------
  std::size_t tableOffset = kHeaderBytes;
  const std::size_t orderOffset = tableOffset;
  tableOffset += static_cast<std::size_t>(orderCount);
  const std::size_t instrumentTableOffset = tableOffset;
  tableOffset += kTableWordCount * static_cast<std::size_t>(instrumentCount);
  const std::size_t sampleTableOffset = tableOffset;
  tableOffset += kTableWordCount * static_cast<std::size_t>(sampleCount);
  const std::size_t patternTableOffset = tableOffset;

  module.orders.resize(static_cast<std::size_t>(orderCount));
  for (std::size_t i = 0; i < static_cast<std::size_t>(orderCount); ++i) {
    const std::uint8_t order = readU8(bytes, orderOffset + i);
    module.orders[i] = order;
    if (order < 254 && order >= static_cast<std::uint8_t>(patternCount)) {
      ++stats.ordersPastPatternList;
      if (stats.firstPastPatternOrderIndex < 0) {
        stats.firstPastPatternOrderIndex = static_cast<int>(i);
        stats.firstPastPatternValue = order;
      }
    } else if (order >= 200 && order < 254) {
      ++stats.invalidOrderValues;
      if (stats.firstInvalidOrderIndex < 0) {
        stats.firstInvalidOrderIndex = static_cast<int>(i);
        stats.firstInvalidOrderValue = order;
      }
    }
  }
  if (stats.ordersPastPatternList > 0) {
    diagnose(module, "module: " + dec(static_cast<std::size_t>(stats.ordersPastPatternList)) +
                          " order entry/entries point past the pattern list (first: order " +
                          std::to_string(stats.firstPastPatternOrderIndex) + " = pattern " +
                          std::to_string(stats.firstPastPatternValue) + ", but PatNum is " +
                          std::to_string(patternCount) + "); kept raw");
  }
  if (stats.invalidOrderValues > 0) {
    diagnose(module, "module: " + dec(static_cast<std::size_t>(stats.invalidOrderValues)) +
                          " order entry/entries in 200..253 are not valid pattern numbers (first: order " +
                          std::to_string(stats.firstInvalidOrderIndex) + " = " +
                          dec(static_cast<std::size_t>(stats.firstInvalidOrderValue)) + "); kept raw");
  }

  std::vector<std::uint32_t> instrumentOffsets(static_cast<std::size_t>(instrumentCount));
  for (std::size_t i = 0; i < instrumentOffsets.size(); ++i) {
    instrumentOffsets[i] = readU32(bytes, instrumentTableOffset + i * kTableWordCount);
  }
  std::vector<std::uint32_t> sampleOffsets(static_cast<std::size_t>(sampleCount));
  for (std::size_t i = 0; i < sampleOffsets.size(); ++i) {
    sampleOffsets[i] = readU32(bytes, sampleTableOffset + i * kTableWordCount);
  }
  std::vector<std::uint32_t> patternOffsets(static_cast<std::size_t>(patternCount));
  for (std::size_t i = 0; i < patternOffsets.size(); ++i) {
    patternOffsets[i] = readU32(bytes, patternTableOffset + i * kTableWordCount);
  }

  // --- embedded MIDI macro configuration (docs/221) -----------------------------------------
  //
  // It follows the offset tables (or the edit history, when Special bit 1 is set): 4896 bytes = 153
  // fields of 32, in the order global (9), parametered SF0-SFF (16), fixed Z80-ZFF (128). ITTECH calls
  // this the "MIDI configuration"; a Zxx command means nothing without it, because the strings define
  // which commands a Zxx runs. `module.midiMacros` already holds IT's defaults, so a file with no block
  // (or an unreadable one) still answers every command the way IT itself would.
  if (header.hasMidiConfig) {
    std::size_t macroOffset =
        patternTableOffset + kTableWordCount * static_cast<std::size_t>(patternCount);
    bool historyRead = false;
    if ((header.special & kSpecialEditHistory) != 0) {
      if (rangeOk(bytes, macroOffset, 2)) {
        const int historyCount = readU16(bytes, macroOffset);
        const std::size_t historyBytes = 2 + static_cast<std::size_t>(historyCount) * 8;
        if (historyBytes <= bytes.size() - macroOffset) {
          macroOffset += historyBytes;
          historyRead = true;
        }
      }
      if (!historyRead) {
        diagnose(module, "module: the edit-history flag is set but its entries do not fit the file; the "
                         "MIDI macro configuration was read from the end of the offset tables");
      }
    }
    if (!rangeOk(bytes, macroOffset, kMidiMacroBlockBytes)) {
      diagnose(module, "module: the MIDI macro configuration flag is set but its 4896-byte block at " +
                            hexDword(static_cast<std::uint32_t>(macroOffset)) +
                            " is outside the file; IT's default macros are used");
    } else {
      const auto fieldAt = [&bytes, macroOffset](int index) {
        const std::size_t start = macroOffset + static_cast<std::size_t>(index) * kMidiMacroFieldBytes;
        std::size_t length = 0;
        while (length < static_cast<std::size_t>(kMidiMacroFieldBytes) &&
               readU8(bytes, start + length) != 0) {
          ++length;
        }
        while (length > 0 && readU8(bytes, start + length - 1) == ' ') --length;
        std::string text;
        text.reserve(length);
        for (std::size_t i = 0; i < length; ++i) {
          const std::uint8_t value = readU8(bytes, start + i);
          text.push_back(value >= 0x20 && value < 0x7F ? static_cast<char>(value) : '?');
        }
        return text;
      };
      for (int i = 0; i < kMidiMacroGlobalCount; ++i) {
        module.midiMacros.global[static_cast<std::size_t>(i)] = fieldAt(i);
      }
      for (int i = 0; i < kMidiMacroParameteredCount; ++i) {
        module.midiMacros.parametered[static_cast<std::size_t>(i)] =
            fieldAt(kMidiMacroGlobalCount + i);
      }
      for (int i = 0; i < kMidiMacroFixedCount; ++i) {
        module.midiMacros.fixed[static_cast<std::size_t>(i)] =
            fieldAt(kMidiMacroGlobalCount + kMidiMacroParameteredCount + i);
      }
      module.midiMacros.embedded = true;
      int customFixed = 0;
      for (int i = 0; i < kMidiMacroFixedCount; ++i) {
        const std::string expected = [&] {
          if (i >= 16) return std::string();
          char text[9];
          std::snprintf(text, sizeof(text), "F0F001%02X", i * 8);
          return std::string(text);
        }();
        if (module.midiMacros.fixed[static_cast<std::size_t>(i)] != expected) ++customFixed;
      }
      const bool defaultParametered =
          module.midiMacros.parametered[0] == "F0F000z" &&
          std::all_of(module.midiMacros.parametered.begin() + 1, module.midiMacros.parametered.end(),
                      [](const std::string& text) { return text.empty(); });
      diagnose(module, "module: embedded MIDI macro configuration decoded (" +
                            std::to_string(module.midiMacros.parametered[0].empty() ? 0 : 1) +
                            " SF0 cutoff macro, " + std::to_string(customFixed) +
                            " non-default fixed macro(s)" +
                            (defaultParametered ? ", IT default parametered set" : ", custom parametered set") +
                            "); Zxx/SFx resolve through it");
    }
  }

  // --- patterns, instruments, samples (each block located by its own offset) ---
  module.patterns.resize(static_cast<std::size_t>(patternCount));
  for (std::size_t i = 0; i < module.patterns.size(); ++i) {
    parsePattern(module, bytes, static_cast<int>(i), patternOffsets[i], stats);
  }

  if (!header.useInstruments && instrumentCount > 0) {
    diagnose(module, "module: " + std::to_string(instrumentCount) +
                          " instrument header(s) present but the file is in SAMPLE mode (flags bit 2 " +
                          "clear); pattern instrument-column bytes are sample numbers");
  }
  module.instruments.resize(static_cast<std::size_t>(instrumentCount));
  for (std::size_t i = 0; i < module.instruments.size(); ++i) {
    parseInstrument(module, bytes, static_cast<int>(i), instrumentOffsets[i], header.compatibleWithVersion);
  }

  module.samples.resize(static_cast<std::size_t>(sampleCount));
  for (std::size_t i = 0; i < module.samples.size(); ++i) {
    parseSample(module, bytes, static_cast<int>(i), sampleOffsets[i], header.createdWithVersion);
  }

  // --- aggregate diagnostics ----------------------------------------------
  if (stats.highNoteCells > 0) {
    diagnose(module, "module: " + dec(static_cast<std::size_t>(stats.highNoteCells)) +
                          " note byte(s) in 120..127 (pitches above B-9, which IT's editor does not " +
                          "offer but its player accepts) were preserved as pitches");
  }
  if (stats.badEffectCells > 0) {
    diagnose(module, "module: " + dec(static_cast<std::size_t>(stats.badEffectCells)) +
                          " effect byte(s) above 26 (the A..Z range) were kept raw; the importer ignores them");
  }
  return {.value = std::move(module), .error = {}};
}

}  // namespace

MidiMacroConfig::MidiMacroConfig() {
  global[0] = "FF";       // start
  global[1] = "FC";       // stop
  global[3] = "9cnv";     // note on
  global[4] = "9cn0";     // note off
  global[7] = "Bc0a20b";  // bank select
  global[8] = "Ccp";      // program change
  parametered[0] = "F0F000z";
  for (int i = 0; i < 16; ++i) {
    char text[9];
    std::snprintf(text, sizeof(text), "F0F001%02X", i * 8);
    fixed[static_cast<std::size_t>(i)] = text;
  }
}

// =============================================================================
// API
// =============================================================================

bool looksLikeItFile(std::span<const std::uint8_t> bytes) noexcept {
  if (bytes.size() < kHeaderBytes) return false;
  if (!magicAt(bytes, 0, "IMPM")) return false;
  const int orderCount = readU16(bytes, 0x20);
  const int instrumentCount = readU16(bytes, 0x22);
  const int sampleCount = readU16(bytes, 0x24);
  const int patternCount = readU16(bytes, 0x26);
  if (orderCount > kMaxOrders || instrumentCount > kMaxInstruments || sampleCount > kMaxSamples ||
      patternCount > kMaxPatterns) {
    return false;
  }
  const std::size_t offsetTableBytes =
      static_cast<std::size_t>(orderCount) +
      kTableWordCount * (static_cast<std::size_t>(instrumentCount) +
                         static_cast<std::size_t>(sampleCount) +
                         static_cast<std::size_t>(patternCount));
  return rangeOk(bytes, kHeaderBytes, offsetTableBytes);
}

Result<Module> readItFile(std::span<const std::uint8_t> bytes) { return parseModule(bytes); }

std::string itVersionText(const Module& module) {
  // ITTECH/OpenMPT: the Cwtv field's high nibble names the tracker family, and for Impulse Tracker itself
  // the value is 0yxx = version y.xx. Cmwt distinguishes IT 2.15 (which sets Cmwt > 0x0214) from the
  // 2.14 patch releases (which kept Cmwt at 0x0214 but wrote 0x0215..0x0217 in Cwtv).
  const int createdWith = module.header.createdWithVersion & 0xFFFF;
  if (createdWith == 0) return "unknown tracker";
  const int compatibleWith = module.header.compatibleWithVersion & 0xFFFF;
  const int family = (createdWith >> 12) & 0xF;
  switch (family) {
    case 0x0:
      if (compatibleWith > 0x0214) return "IT 2.15";
      if (createdWith >= 0x0215 && createdWith <= 0x0217) {
        static constexpr const char* kPatch[] = {"1-2", "3", "4-5"};
        return std::string("IT 2.14p") + kPatch[createdWith - 0x0215];
      }
      return "IT " + versionDigits((createdWith >> 8) & 0xF, createdWith & 0xFF);
    case 0x1:
      return "Schism Tracker";  // exact version (and date) lives in the reserved field, not modelled here
    case 0x4:
      return "pyIT " + versionDigits((createdWith >> 8) & 0xF, createdWith & 0xFF);
    case 0x5:
      return "OpenMPT " + versionDigits((createdWith >> 8) & 0xF, createdWith & 0xFF);
    case 0x6:
      return "BeRoTracker " + versionDigits((createdWith >> 8) & 0xF, createdWith & 0xFF);
    case 0x7:
      if (createdWith == 0x7FFF) return "munch.py";
      return "ITMCK " + std::to_string((createdWith >> 8) & 0xF) + "." +
             std::to_string((createdWith >> 4) & 0xF) + "." + std::to_string(createdWith & 0xF);
    case 0x8:
      return "Tralala " + versionDigits((createdWith >> 8) & 0xF, createdWith & 0xFF);
    case 0xC:
      return "ChickDune ChipTune Tracker " + versionDigits((createdWith >> 8) & 0xF, createdWith & 0xFF);
    case 0xD:
      if (createdWith == 0xDAEB) return "spc2it";
      if (createdWith == 0xD1CE) return "itwriter";
      return "IT-compatible tool " + hexWord(createdWith);
    case 0xE:
      return "Rosetracker " + versionDigits((createdWith >> 8) & 0xF, createdWith & 0xFF);
    default:
      break;
  }
  return "IT-compatible tracker " + hexWord(createdWith);
}

std::string toText(const Module& module) {
  const Header& header = module.header;
  std::string text;
  text.reserve(512);

  text += "IT module: ";
  text += header.songName.empty() ? std::string("(untitled)") : header.songName;
  text += "\n  tracker: " + itVersionText(module) + " (Cwtv " + hexWord(header.createdWithVersion) +
          ", Cmwt " + hexWord(header.compatibleWithVersion) + ")\n";

  text += "  header: " + std::to_string(header.orderCount) + " orders, " +
          std::to_string(header.instrumentCount) + " instruments, " +
          std::to_string(header.sampleCount) + " samples, " + std::to_string(header.patternCount) +
          " patterns; " + std::to_string(header.initialSpeed) + " ticks/row, " +
          std::to_string(header.initialTempo) + " BPM\n";

  text += "  flags:";
  if (header.stereo) text += " stereo";
  if (header.useInstruments) text += " instruments";
  if (header.linearSlides) text += " linear-slides";
  if (header.oldEffects) text += " old-effects";
  if (header.linkEffectMemory) text += " linked-Gxx";
  if (header.midiPitchControllers) text += " midi-pitch";
  if (header.hasMessage) text += " message";
  if (header.hasMidiConfig) text += " midi-config";
  if (!header.stereo && !header.useInstruments && !header.linearSlides && !header.oldEffects &&
      !header.linkEffectMemory && !header.midiPitchControllers && !header.hasMessage &&
      !header.hasMidiConfig) {
    text += " none";
  }
  text += "\n";

  text += "  midi macros: ";
  text += module.midiMacros.embedded ? "embedded" : "IT default";
  text += " (SF0 \"" + module.midiMacros.parametered[0] + "\", Z80 \"" +
          module.midiMacros.fixed[0] + "\")\n";

  text += "  orders(" + std::to_string(module.orders.size()) + "):";
  for (const std::uint8_t order : module.orders) text += " " + std::to_string(order);
  text += "\n";

  std::size_t presentPatterns = 0;
  std::size_t totalRows = 0;
  int maxChannels = 0;
  for (const Pattern& pattern : module.patterns) {
    if (!pattern.present) continue;
    ++presentPatterns;
    totalRows += static_cast<std::size_t>(pattern.rows);
    maxChannels = std::max(maxChannels, pattern.channels);
  }
  text += "  patterns: " + std::to_string(module.patterns.size()) + " (" +
          std::to_string(presentPatterns) + " present, " + std::to_string(totalRows) + " rows, max " +
          std::to_string(maxChannels) + " channels)\n";

  std::size_t presentInstruments = 0;
  std::size_t instrumentsWithVolumeEnvelope = 0;
  std::size_t keyboardSampleEntries = 0;
  for (const Instrument& instrument : module.instruments) {
    if (!instrument.present) continue;
    ++presentInstruments;
    if (instrument.volumeEnvelope.enabled) ++instrumentsWithVolumeEnvelope;
    for (const int sample : instrument.keyboardSample) {
      if (sample != 0) ++keyboardSampleEntries;
    }
  }
  text += "  instruments: " + std::to_string(module.instruments.size()) + " (" +
          std::to_string(presentInstruments) + " present, " +
          std::to_string(instrumentsWithVolumeEnvelope) + " with volume envelope, " +
          std::to_string(keyboardSampleEntries) + " keyboard sample entries)\n";

  std::size_t presentSamples = 0;
  std::size_t looped = 0;
  std::size_t sixteenBit = 0;
  std::size_t stereo = 0;
  std::size_t compressed = 0;
  std::size_t totalFrames = 0;
  std::size_t totalPcmBytes = 0;
  for (const Sample& sample : module.samples) {
    if (!sample.present) continue;
    ++presentSamples;
    if (sample.looped) ++looped;
    if (sample.sixteenBit) ++sixteenBit;
    if (sample.channels == 2) ++stereo;
    if (sample.compressed) ++compressed;
    totalFrames += sample.pcm.size() / static_cast<std::size_t>(sample.channels == 2 ? 2 : 1);
    totalPcmBytes += sample.pcm.size() * sizeof(std::int16_t);
  }
  text += "  samples: " + std::to_string(module.samples.size()) + " (" +
          std::to_string(presentSamples) + " present, " + std::to_string(looped) + " looped, " +
          std::to_string(sixteenBit) + " 16-bit, " + std::to_string(stereo) + " stereo, " +
          std::to_string(compressed) + " compressed; " + std::to_string(totalFrames) + " frames, " +
          std::to_string(totalPcmBytes) + " PCM bytes)\n";

  text += "  diagnostics(" + std::to_string(module.diagnostics.size()) + ")";
  if (module.diagnostics.empty()) {
    text += "\n";
  } else {
    text += ":\n";
    for (const std::string& diagnostic : module.diagnostics) {
      text += "    - " + diagnostic + "\n";
    }
  }
  return text;
}

}  // namespace akseq::codec::it
