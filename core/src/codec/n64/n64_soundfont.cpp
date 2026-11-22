// Akao Sequencer — Nintendo 64 Zelda64 AudioTables + Audiobank soundfont parser (implementation).
//
// Every rule implemented here is docs/166 §3 (tables) / §7 (soundfont records); the measured counts used by
// the manual probe in tests/n64_soundfont.cpp are docs/170 §8. The module is total: all reads are
// bounds-checked against the caller's span and every failure is a named base::Result error (see the header
// comments for the per-function refusal lists). No file I/O, no globals.

#include "akseq/codec/n64/n64_soundfont.h"

#include <bit>
#include <cstdio>
#include <cstring>
#include <string>
#include <utility>

namespace akseq::codec::n64 {

namespace {

constexpr std::uint64_t align16(std::uint64_t value) noexcept {
  return (value + 15u) & ~static_cast<std::uint64_t>(15u);
}

[[nodiscard]] constexpr bool fits(std::span<const std::uint8_t> bytes, std::uint64_t offset,
                                  std::uint64_t length) noexcept {
  return offset <= static_cast<std::uint64_t>(bytes.size()) &&
         length <= static_cast<std::uint64_t>(bytes.size()) - offset;
}

[[nodiscard]] constexpr std::uint16_t beU16(std::span<const std::uint8_t> bytes,
                                            std::uint64_t offset) noexcept {
  return static_cast<std::uint16_t>((static_cast<std::uint16_t>(bytes[static_cast<std::size_t>(offset)])
                                         << 8) |
                                    static_cast<std::uint16_t>(bytes[static_cast<std::size_t>(offset) + 1]));
}

[[nodiscard]] constexpr std::int16_t beS16(std::span<const std::uint8_t> bytes,
                                           std::uint64_t offset) noexcept {
  return static_cast<std::int16_t>(beU16(bytes, offset));
}

[[nodiscard]] constexpr std::uint32_t beU32(std::span<const std::uint8_t> bytes,
                                            std::uint64_t offset) noexcept {
  return (static_cast<std::uint32_t>(bytes[static_cast<std::size_t>(offset)]) << 24) |
         (static_cast<std::uint32_t>(bytes[static_cast<std::size_t>(offset) + 1]) << 16) |
         (static_cast<std::uint32_t>(bytes[static_cast<std::size_t>(offset) + 2]) << 8) |
         static_cast<std::uint32_t>(bytes[static_cast<std::size_t>(offset) + 3]);
}

[[nodiscard]] constexpr std::int32_t beS32(std::span<const std::uint8_t> bytes,
                                           std::uint64_t offset) noexcept {
  return static_cast<std::int32_t>(beU32(bytes, offset));
}

[[nodiscard]] float beF32(std::span<const std::uint8_t> bytes, std::uint64_t offset) noexcept {
  const std::uint32_t raw = beU32(bytes, offset);
  float value = 0.0f;
  std::memcpy(&value, &raw, sizeof(value));
  return value;
}

[[nodiscard]] std::string hexValue(std::uint64_t value) {
  char buffer[32];
  std::snprintf(buffer, sizeof(buffer), "0x%llX", static_cast<unsigned long long>(value));
  return buffer;
}

[[nodiscard]] Error makeError(Code code, std::string detail, std::uint64_t offset) {
  Error error;
  error.code = code;
  error.detail = std::move(detail);
  error.offset = offset;
  return error;
}

template <class T>
[[nodiscard]] Result<T> failure(Code code, std::string detail, std::uint64_t offset = 0) {
  Result<T> result;
  result.error = makeError(code, std::move(detail), offset);
  return result;
}

// Zero bytes in `[begin, end)` of `bytes`; false names the first non-zero byte in `error`.
[[nodiscard]] bool expectZeroPadding(std::span<const std::uint8_t> bytes, std::uint64_t begin,
                                     std::uint64_t end, const char* what, Error* error) {
  for (std::uint64_t offset = begin; offset < end; ++offset) {
    if (bytes[static_cast<std::size_t>(offset)] != 0) {
      *error = makeError(Code::CorruptHeader,
                         std::string(what) + ": non-zero pad byte at " + hexValue(offset), offset);
      return false;
    }
  }
  return true;
}

// ---- AudioTable ----------------------------------------------------------------------------

[[nodiscard]] Result<AudioTable> parseAudioTable(std::span<const std::uint8_t> code, std::uint32_t offset,
                                                 const char* name) {
  const std::string label(name);
  if (!fits(code, offset, kAudioTableHeaderBytes)) {
    return failure<AudioTable>(Code::TooSmall,
                               label + ": header at " + hexValue(offset) + " is past the code segment (" +
                                   hexValue(code.size()) + ")",
                               offset);
  }
  AudioTable table;
  table.codeOffset = offset;
  table.numEntries = beS16(code, offset);
  table.unkMediumParam = beS16(code, static_cast<std::uint64_t>(offset) + 2);
  table.romAddr = beU32(code, static_cast<std::uint64_t>(offset) + 4);

  Error padding;
  if (!expectZeroPadding(code, static_cast<std::uint64_t>(offset) + 8,
                         static_cast<std::uint64_t>(offset) + kAudioTableHeaderBytes, name, &padding)) {
    return failure<AudioTable>(padding.code, padding.detail, padding.offset);
  }
  if (table.numEntries < 0 || table.numEntries > kMaxAudioTableEntries) {
    return failure<AudioTable>(Code::CorruptHeader,
                               label + ": numEntries " + std::to_string(table.numEntries) +
                                   " is outside 0.." + std::to_string(kMaxAudioTableEntries),
                               offset);
  }
  const auto count = static_cast<std::uint64_t>(table.numEntries);
  const std::uint64_t entriesBytes = kAudioTableEntryBytes * count;
  if (!fits(code, static_cast<std::uint64_t>(offset) + kAudioTableHeaderBytes, entriesBytes)) {
    return failure<AudioTable>(Code::TooSmall,
                               label + ": " + std::to_string(table.numEntries) +
                                   " entries do not fit in the code segment",
                               offset);
  }

  table.entries.reserve(static_cast<std::size_t>(count));
  for (std::uint64_t i = 0; i < count; ++i) {
    const std::uint64_t at =
        static_cast<std::uint64_t>(offset) + kAudioTableHeaderBytes + kAudioTableEntryBytes * i;
    AudioTableEntry entry;
    entry.romAddr = beU32(code, at);
    entry.size = beU32(code, at + 4);
    entry.medium = static_cast<std::int8_t>(code[static_cast<std::size_t>(at + 8)]);
    entry.cachePolicy = static_cast<std::int8_t>(code[static_cast<std::size_t>(at + 9)]);
    entry.shortData1 = beS16(code, at + 10);
    entry.shortData2 = beS16(code, at + 12);
    entry.shortData3 = beS16(code, at + 14);

    if (entry.medium < static_cast<std::int8_t>(AudioStorageMedium::Ram) ||
        entry.medium > static_cast<std::int8_t>(AudioStorageMedium::DiskDrive)) {
      return failure<AudioTable>(Code::CorruptHeader,
                                 label + ": entry " + std::to_string(i) + " medium " +
                                     std::to_string(entry.medium) + " is not an AudioStorageMedium",
                                 at);
    }
    if (entry.cachePolicy < static_cast<std::int8_t>(AudioCachePolicy::LoadPermanent) ||
        entry.cachePolicy > static_cast<std::int8_t>(AudioCachePolicy::LoadEitherNoSync)) {
      return failure<AudioTable>(Code::CorruptHeader,
                                 label + ": entry " + std::to_string(i) + " cachePolicy " +
                                     std::to_string(entry.cachePolicy) + " is not an AudioCachePolicy",
                                 at);
    }
    if (entry.size != 0 && entry.romAddr > kMaxSegmentBytes - entry.size) {
      return failure<AudioTable>(Code::CorruptHeader,
                                 label + ": entry " + std::to_string(i) + " romAddr+size overflows 32 bits",
                                 at);
    }
    table.entries.push_back(entry);
  }

  // Pointer validation (docs/166 §3.3): a zero-size entry's romAddr is another entry's index.
  for (std::uint64_t i = 0; i < count; ++i) {
    if (!table.entries[static_cast<std::size_t>(i)].isPointer()) {
      continue;
    }
    if (static_cast<std::uint64_t>(table.entries[static_cast<std::size_t>(i)].romAddr) >= count) {
      return failure<AudioTable>(
          Code::CorruptHeader,
          label + ": entry " + std::to_string(i) + " is a pointer to entry " +
              std::to_string(table.entries[static_cast<std::size_t>(i)].romAddr) + " but the table has " +
              std::to_string(count) + " entries",
          static_cast<std::uint64_t>(offset) + kAudioTableHeaderBytes + kAudioTableEntryBytes * i);
    }
  }
  return Result<AudioTable>{std::move(table), {}};
}

// ---- soundfont -----------------------------------------------------------------------------

class SoundfontParser {
 public:
  SoundfontParser(std::span<const std::uint8_t> blob, const SoundfontDescriptor& descriptor)
      : blob_(blob), descriptor_(descriptor) {}

  [[nodiscard]] Result<Soundfont> parse() {
    if (descriptor_.numInstruments < 0 || descriptor_.numDrums < 0 || descriptor_.numSfx < 0 ||
        descriptor_.numInstruments > kMaxSoundfontRecords || descriptor_.numDrums > kMaxSoundfontRecords ||
        descriptor_.numSfx > kMaxSoundfontRecords) {
      return failure<Soundfont>(Code::CorruptHeader,
                                "soundfont " + std::to_string(descriptor_.fontId) +
                                    ": descriptor counts are outside 0.." +
                                    std::to_string(kMaxSoundfontRecords));
    }
    if (!fits(blob_, 0, 8)) {
      return failure<Soundfont>(Code::TooSmall,
                                "soundfont " + std::to_string(descriptor_.fontId) +
                                    ": file header needs 8 bytes, blob has " + hexValue(blob_.size()));
    }
    const std::uint32_t drumsListBase = beU32(blob_, 0);
    const std::uint32_t sfxListBase = beU32(blob_, 4);

    if (!readInstrumentSlots()) {
      return failure<Soundfont>(error_.code, error_.detail, error_.offset);
    }
    if (!readDrumSlots(drumsListBase)) {
      return failure<Soundfont>(error_.code, error_.detail, error_.offset);
    }
    if (!readSfxList(sfxListBase)) {
      return failure<Soundfont>(error_.code, error_.detail, error_.offset);
    }
    if (!buildRecords()) {
      return failure<Soundfont>(error_.code, error_.detail, error_.offset);
    }
    soundfont_.descriptor = descriptor_;
    return Result<Soundfont>{std::move(soundfont_), {}};
  }

 private:
  struct RawTunedSample {
    std::uint32_t sample = 0;
    float tuning = 0.0F;
  };

  struct RawInstrument {
    int slot = 0;
    int normalLow = 0;
    int normalHigh = 127;
    int decayIndex = 0;
    std::uint32_t envelope = 0;
    RawTunedSample low;
    RawTunedSample normal;
    RawTunedSample high;
  };

  struct RawDrum {
    int slot = 0;
    int decayIndex = 0;
    int pan = 64;
    std::uint32_t envelope = 0;
    RawTunedSample tuned;
  };

  bool fail(Code code, std::string detail, std::uint64_t offset) {
    if (error_.ok()) {
      error_ = makeError(code, std::move(detail), offset);
    }
    return false;
  }

  [[nodiscard]] bool readInstrumentSlots() {
    const auto slots = static_cast<std::uint64_t>(descriptor_.numInstruments);
    const std::uint64_t arrayBegin = 8;
    const std::uint64_t arrayEnd = arrayBegin + 4 * slots;
    if (!fits(blob_, arrayBegin, 4 * slots)) {
      fail(Code::TooSmall,
           "soundfont " + std::to_string(descriptor_.fontId) + ": instrument pointer list (" +
               std::to_string(slots) + " slots) is past the blob",
           arrayBegin);
      return false;
    }
    const std::uint64_t padEnd = align16(arrayEnd);
    if (!fits(blob_, arrayEnd, padEnd - arrayEnd)) {
      fail(Code::CorruptHeader, "soundfont: instrument pointer-list padding is past the blob", arrayEnd);
      return false;
    }
    if (!expectZeroPadding(blob_, arrayEnd, padEnd, "instrument pointer list", &error_)) {
      return false;
    }
    instrumentOffsets_.reserve(static_cast<std::size_t>(slots));
    for (std::uint64_t i = 0; i < slots; ++i) {
      const std::uint32_t offset = beU32(blob_, arrayBegin + 4 * i);
      if (offset != 0 && offset % kAudioTableEntryBytes != 0) {
        fail(Code::CorruptHeader,
             "soundfont: instrument slot " + std::to_string(i) + " pointer " + hexValue(offset) +
                 " is not 16-byte aligned",
             arrayBegin + 4 * i);
        return false;
      }
      instrumentOffsets_.push_back(offset);
    }
    return true;
  }

  [[nodiscard]] bool readDrumSlots(std::uint32_t drumsListBase) {
    const auto slots = static_cast<std::uint64_t>(descriptor_.numDrums);
    if (slots == 0) {
      return true;  // the extractor reads the base pointer but never dereferences it for a zero count
    }
    if (drumsListBase == 0 || drumsListBase % kAudioTableEntryBytes != 0) {
      fail(Code::CorruptHeader,
           "soundfont: drum pointer-list base " + hexValue(drumsListBase) + " is zero or not 16-byte aligned",
           0);
      return false;
    }
    const std::uint64_t begin = drumsListBase;
    const std::uint64_t end = begin + 4 * slots;
    if (!fits(blob_, begin, 4 * slots)) {
      fail(Code::TooSmall, "soundfont: drum pointer list is past the blob", begin);
      return false;
    }
    const std::uint64_t padEnd = align16(end);
    if (!fits(blob_, end, padEnd - end)) {
      fail(Code::CorruptHeader, "soundfont: drum pointer-list padding is past the blob", end);
      return false;
    }
    if (!expectZeroPadding(blob_, end, padEnd, "drum pointer list", &error_)) {
      return false;
    }
    drumOffsets_.reserve(static_cast<std::size_t>(slots));
    for (std::uint64_t i = 0; i < slots; ++i) {
      const std::uint32_t offset = beU32(blob_, begin + 4 * i);
      if (offset != 0 && offset % kAudioTableEntryBytes != 0) {
        fail(Code::CorruptHeader,
             "soundfont: drum slot " + std::to_string(i) + " pointer " + hexValue(offset) +
                 " is not 16-byte aligned",
             begin + 4 * i);
        return false;
      }
      drumOffsets_.push_back(offset);
    }
    return true;
  }

  [[nodiscard]] bool readSfxList(std::uint32_t sfxListBase) {
    const auto count = static_cast<std::uint64_t>(descriptor_.numSfx);
    if (count == 0) {
      return true;
    }
    if (sfxListBase == 0 || sfxListBase % kAudioTableEntryBytes != 0) {
      fail(Code::CorruptHeader,
           "soundfont: SFX list base " + hexValue(sfxListBase) + " is zero or not 16-byte aligned", 0);
      return false;
    }
    if (!fits(blob_, sfxListBase, kSoundEffectBytes * count)) {
      fail(Code::TooSmall, "soundfont: SFX list is past the blob", sfxListBase);
      return false;
    }
    rawSfx_.reserve(static_cast<std::size_t>(count));
    for (std::uint64_t i = 0; i < count; ++i) {
      const std::uint64_t at = static_cast<std::uint64_t>(sfxListBase) + kSoundEffectBytes * i;
      RawTunedSample tuned;
      tuned.sample = beU32(blob_, at);
      tuned.tuning = beF32(blob_, at + 4);
      rawSfx_.push_back(tuned);
    }
    return true;
  }

  [[nodiscard]] bool buildRecords() {
    // Drums first, then the SFX list, then instruments: the same discovery order the decomp extractor uses
    // (docs/166 §7.2), so `Soundfont::samples` is the same first-reference order.
    for (std::size_t slot = 0; slot < drumOffsets_.size(); ++slot) {
      const std::uint32_t offset = drumOffsets_[slot];
      if (offset == 0) {
        continue;  // null drum slot
      }
      RawDrum raw;
      raw.slot = static_cast<int>(slot);
      if (!readDrum(offset, raw)) {
        return false;
      }
      rawDrums_.push_back(raw);
    }
    for (std::size_t slot = 0; slot < instrumentOffsets_.size(); ++slot) {
      const std::uint32_t offset = instrumentOffsets_[slot];
      if (offset == 0) {
        continue;  // program slot with no instrument (docs/170 §8 "slots" vs "real")
      }
      RawInstrument raw;
      raw.slot = static_cast<int>(slot);
      if (!readInstrument(offset, raw)) {
        return false;
      }
      rawInstruments_.push_back(raw);
    }
    for (const RawDrum& raw : rawDrums_) {
      SoundfontDrum drum;
      drum.semitone = raw.slot;
      drum.decayIndex = raw.decayIndex;
      drum.pan = raw.pan;
      drum.envelope = static_cast<int>(raw.envelope);
      if (!resolveTuned(raw.tuned, drum.sample)) {
        return false;
      }
      soundfont_.drums.push_back(drum);
    }
    for (const RawTunedSample& raw : rawSfx_) {
      TunedSample tuned;
      if (!resolveTuned(raw, tuned)) {
        return false;
      }
      soundfont_.soundEffects.push_back(tuned);
    }
    for (const RawInstrument& raw : rawInstruments_) {
      SoundfontInstrument instrument;
      instrument.normalLow = raw.normalLow;
      instrument.normalHigh = raw.normalHigh;
      instrument.decayIndex = raw.decayIndex;
      instrument.envelope = static_cast<int>(raw.envelope);
      if (!resolveTuned(raw.low, instrument.low) || !resolveTuned(raw.normal, instrument.normal) ||
          !resolveTuned(raw.high, instrument.high)) {
        return false;
      }
      soundfont_.instruments.push_back(instrument);
    }
    return true;
  }

  [[nodiscard]] bool readDrum(std::uint32_t offset, RawDrum& raw) {
    if (!fits(blob_, offset, kDrumBytes)) {
      fail(Code::TooSmall,
           "soundfont: drum struct at " + hexValue(offset) + " is past the blob (needs 16 bytes)", offset);
      return false;
    }
    raw.decayIndex = blob_[offset];
    raw.pan = blob_[static_cast<std::size_t>(offset) + 1];
    const int relocated = blob_[static_cast<std::size_t>(offset) + 2];
    raw.tuned.sample = beU32(blob_, static_cast<std::uint64_t>(offset) + 4);
    raw.tuned.tuning = beF32(blob_, static_cast<std::uint64_t>(offset) + 8);
    raw.envelope = beU32(blob_, static_cast<std::uint64_t>(offset) + 12);
    if (relocated != 0) {
      fail(Code::CorruptHeader, "soundfont: drum at " + hexValue(offset) + " is marked relocated", offset);
      return false;
    }
    if (raw.pan > 127) {
      fail(Code::CorruptHeader,
           "soundfont: drum at " + hexValue(offset) + " pan " + std::to_string(raw.pan) + " is outside 0..127",
           offset);
      return false;
    }
    return validateEnvelope(raw.envelope, "drum", offset);
  }

  [[nodiscard]] bool readInstrument(std::uint32_t offset, RawInstrument& raw) {
    if (!fits(blob_, offset, kInstrumentBytes)) {
      fail(Code::TooSmall,
           "soundfont: instrument struct at " + hexValue(offset) + " is past the blob (needs 32 bytes)",
           offset);
      return false;
    }
    const int relocated = blob_[offset];
    raw.normalLow = blob_[static_cast<std::size_t>(offset) + 1];
    raw.normalHigh = blob_[static_cast<std::size_t>(offset) + 2];
    raw.decayIndex = blob_[static_cast<std::size_t>(offset) + 3];
    raw.envelope = beU32(blob_, static_cast<std::uint64_t>(offset) + 4);
    raw.low.sample = beU32(blob_, static_cast<std::uint64_t>(offset) + 8);
    raw.low.tuning = beF32(blob_, static_cast<std::uint64_t>(offset) + 12);
    raw.normal.sample = beU32(blob_, static_cast<std::uint64_t>(offset) + 16);
    raw.normal.tuning = beF32(blob_, static_cast<std::uint64_t>(offset) + 20);
    raw.high.sample = beU32(blob_, static_cast<std::uint64_t>(offset) + 24);
    raw.high.tuning = beF32(blob_, static_cast<std::uint64_t>(offset) + 28);
    if (relocated != 0) {
      fail(Code::CorruptHeader, "soundfont: instrument at " + hexValue(offset) + " is marked relocated",
           offset);
      return false;
    }
    if (raw.normalLow > raw.normalHigh) {
      fail(Code::CorruptHeader,
           "soundfont: instrument at " + hexValue(offset) + " normalRangeLo " +
               std::to_string(raw.normalLow) + " > normalRangeHi " + std::to_string(raw.normalHigh),
           offset);
      return false;
    }
    return validateEnvelope(raw.envelope, "instrument", offset);
  }

  // An envelope offset is either 0 (default envelope) or a 16-byte-aligned offset whose first point is a
  // documented sentinel-or-positive delay (docs/166 §4.5; the decomp extractor asserts both, §7.2).
  [[nodiscard]] bool validateEnvelope(std::uint32_t envelope, const char* what, std::uint32_t owner) {
    if (envelope == 0) {
      return true;
    }
    if (envelope % 16 != 0) {
      fail(Code::CorruptHeader,
           std::string("soundfont: ") + what + " at " + hexValue(owner) + " envelope offset " +
               hexValue(envelope) + " is not 16-byte aligned",
           envelope);
      return false;
    }
    if (!fits(blob_, envelope, kEnvelopePointBytes)) {
      fail(Code::TooSmall,
           std::string("soundfont: ") + what + " envelope list at " + hexValue(envelope) +
               " is past the blob",
           envelope);
      return false;
    }
    if (beS16(blob_, envelope) < -3) {
      fail(Code::CorruptHeader,
           std::string("soundfont: ") + what + " envelope at " + hexValue(envelope) +
               " starts with a delay below the -3.. range (this is not an envelope list)",
           envelope);
      return false;
    }
    return true;
  }

  [[nodiscard]] bool resolveTuned(const RawTunedSample& raw, TunedSample& out) {
    out.tuning = static_cast<double>(raw.tuning);
    if (raw.sample == 0 || raw.tuning == 0.0F) {
      out.sample = -1;  // the decomp extractor only reads a header when sample != 0 and tuning != 0
      return true;
    }
    const int index = sampleIndex(raw.sample);
    if (index < 0) {
      return false;
    }
    out.sample = index;
    return true;
  }

  [[nodiscard]] int sampleIndex(std::uint32_t headerOffset) {
    for (std::size_t i = 0; i < sampleOffsets_.size(); ++i) {
      if (sampleOffsets_[i] == headerOffset) {
        return static_cast<int>(i);
      }
    }
    SoundfontSample sample;
    if (!readSample(headerOffset, sample)) {
      return -1;
    }
    sample.sampleBank = descriptor_.sampleBankIds[sample.medium == 0 ? 0 : 1];
    sampleOffsets_.push_back(headerOffset);
    soundfont_.samples.push_back(sample);
    return static_cast<int>(soundfont_.samples.size() - 1);
  }

  [[nodiscard]] bool readSample(std::uint32_t offset, SoundfontSample& sample) {
    if (offset % 16 != 0) {
      fail(Code::CorruptHeader,
           "soundfont: sample header at " + hexValue(offset) + " is not 16-byte aligned", offset);
      return false;
    }
    if (!fits(blob_, offset, kSampleRecordBytes)) {
      fail(Code::TooSmall, "soundfont: sample header at " + hexValue(offset) + " is past the blob", offset);
      return false;
    }
    const std::uint32_t bits = beU32(blob_, offset);
    sample.codec = static_cast<int>((bits >> 28) & 0xFu);
    sample.medium = static_cast<int>((bits >> 26) & 0x3u);
    const bool cached = ((bits >> 25) & 1u) != 0;
    const bool relocated = ((bits >> 24) & 1u) != 0;
    sample.size = bits & 0x00FF'FFFFu;
    sample.sampleOffset = beU32(blob_, static_cast<std::uint64_t>(offset) + 4);
    sample.loopOffset = beU32(blob_, static_cast<std::uint64_t>(offset) + 8);
    sample.bookOffset = beU32(blob_, static_cast<std::uint64_t>(offset) + 12);
    (void)cached;  // provenance only; the cache state is not needed to decode the payload

    if (relocated) {
      fail(Code::CorruptHeader,
           "soundfont: sample header at " + hexValue(offset) +
               " is marked relocated (a ROM file stores offsets, not pointers)",
           offset);
      return false;
    }
    if (sample.codec < 0 || sample.codec > static_cast<int>(SampleCodec::S16)) {
      fail(Code::UnsupportedValue,
           "soundfont: sample header at " + hexValue(offset) + " codec " + std::to_string(sample.codec) +
               " is not a documented SampleCodec (0..5)",
           offset);
      return false;
    }
    if (sample.bookOffset == 0) {
      fail(Code::CorruptHeader,
           "soundfont: sample header at " + hexValue(offset) + " has no AdpcmBook offset", offset);
      return false;
    }
    if (sample.loopOffset != 0 && !readLoop(sample.loopOffset, sample)) {
      return false;
    }
    return readBook(sample.bookOffset, sample);
  }

  [[nodiscard]] bool readLoop(std::uint32_t offset, SoundfontSample& sample) {
    if (!fits(blob_, offset, kAdpcmLoopHeaderBytes)) {
      fail(Code::TooSmall, "soundfont: AdpcmLoop at " + hexValue(offset) + " is past the blob", offset);
      return false;
    }
    sample.loop.start = beU32(blob_, offset);
    sample.loop.end = beU32(blob_, static_cast<std::uint64_t>(offset) + 4);
    sample.loop.count = beS32(blob_, static_cast<std::uint64_t>(offset) + 8);
    sample.loopNumFrames = beU32(blob_, static_cast<std::uint64_t>(offset) + 12);
    if (sample.loop.count != 0) {
      if (!fits(blob_, offset, kAdpcmLoopStateBytes)) {
        fail(Code::TooSmall,
             "soundfont: AdpcmLoop at " + hexValue(offset) + " has predictor count " +
                 std::to_string(sample.loop.count) + " but no 0x30-byte state block",
             offset);
        return false;
      }
      for (std::size_t i = 0; i < sample.loop.state.size(); ++i) {
        sample.loop.state[i] =
            beS16(blob_, static_cast<std::uint64_t>(offset) + kAdpcmLoopHeaderBytes + 2 * i);
      }
      sample.loop.hasState = true;
    }
    return true;
  }

  [[nodiscard]] bool readBook(std::uint32_t offset, SoundfontSample& sample) {
    if (offset % 16 != 0) {
      fail(Code::CorruptHeader,
           "soundfont: AdpcmBook at " + hexValue(offset) + " is not 16-byte aligned", offset);
      return false;
    }
    if (!fits(blob_, offset, kAdpcmBookHeaderBytes)) {
      fail(Code::TooSmall, "soundfont: AdpcmBook header at " + hexValue(offset) + " is past the blob",
           offset);
      return false;
    }
    const std::int32_t order = beS32(blob_, offset);
    const std::int32_t predictors = beS32(blob_, static_cast<std::uint64_t>(offset) + 4);
    if (order < 1 || order > kMaxBookOrder) {
      fail(Code::CorruptHeader,
           "soundfont: AdpcmBook at " + hexValue(offset) + " order " + std::to_string(order) +
               " is outside 1.." + std::to_string(kMaxBookOrder),
           offset);
      return false;
    }
    if (predictors < 1 || predictors > kMaxBookPredictors) {
      fail(Code::CorruptHeader,
           "soundfont: AdpcmBook at " + hexValue(offset) + " npredictors " + std::to_string(predictors) +
               " is outside 1.." + std::to_string(kMaxBookPredictors),
           offset);
      return false;
    }
    const std::uint64_t coefficients = 8 * static_cast<std::uint64_t>(order) *
                                       static_cast<std::uint64_t>(predictors);
    const std::uint64_t bookBytes = kAdpcmBookHeaderBytes + 2 * coefficients;
    if (!fits(blob_, offset, bookBytes)) {
      fail(Code::TooSmall, "soundfont: AdpcmBook at " + hexValue(offset) + " extends past the blob", offset);
      return false;
    }
    const std::uint64_t bookEnd = static_cast<std::uint64_t>(offset) + bookBytes;
    if (!fits(blob_, bookEnd, 8)) {
      fail(Code::CorruptHeader,
           "soundfont: AdpcmBook at " + hexValue(offset) + " has no 8-byte tail padding", bookEnd);
      return false;
    }
    if (!expectZeroPadding(blob_, bookEnd, bookEnd + 8, "AdpcmBook tail", &error_)) {
      return false;
    }
    sample.book.order = order;
    sample.book.predictors = predictors;
    sample.book.coefficients.reserve(static_cast<std::size_t>(coefficients));
    for (std::uint64_t i = 0; i < coefficients; ++i) {
      sample.book.coefficients.push_back(
          beS16(blob_, static_cast<std::uint64_t>(offset) + kAdpcmBookHeaderBytes + 2 * i));
    }
    return true;
  }

  std::span<const std::uint8_t> blob_;
  const SoundfontDescriptor& descriptor_;
  Error error_{};
  Soundfont soundfont_;
  std::vector<std::uint32_t> instrumentOffsets_;
  std::vector<std::uint32_t> drumOffsets_;
  std::vector<RawTunedSample> rawSfx_;
  std::vector<RawDrum> rawDrums_;
  std::vector<RawInstrument> rawInstruments_;
  std::vector<std::uint32_t> sampleOffsets_;
};

}  // namespace

const char* sampleCodecName(int codec) noexcept {
  switch (codec) {
    case static_cast<int>(SampleCodec::Adpcm): return "ADPCM";
    case static_cast<int>(SampleCodec::S8): return "S8";
    case static_cast<int>(SampleCodec::S16InMemory): return "S16_INMEMORY";
    case static_cast<int>(SampleCodec::SmallAdpcm): return "SMALL_ADPCM";
    case static_cast<int>(SampleCodec::Reverb): return "REVERB";
    case static_cast<int>(SampleCodec::S16): return "S16";
    default: return "Invalid";
  }
}

std::int32_t sampleFrameBytes(int codec) noexcept {
  switch (codec) {
    case static_cast<int>(SampleCodec::Adpcm): return 9;
    case static_cast<int>(SampleCodec::S8): return 1;
    case static_cast<int>(SampleCodec::S16InMemory): return 2;
    case static_cast<int>(SampleCodec::SmallAdpcm): return 5;
    case static_cast<int>(SampleCodec::Reverb): return -1;  // docs/166 §7.3 does not state its geometry
    case static_cast<int>(SampleCodec::S16): return 2;
    default: return -1;
  }
}

Result<int> resolveAudioTableEntry(const AudioTable& table, int index) {
  if (index < 0 || static_cast<std::size_t>(index) >= table.entries.size()) {
    return failure<int>(Code::CorruptHeader,
                        "AudioTable entry index " + std::to_string(index) + " is outside 0.." +
                            std::to_string(table.entries.size()),
                        table.codeOffset);
  }
  int current = index;
  for (int hop = 0; hop < 8; ++hop) {
    const AudioTableEntry& entry = table.entries[static_cast<std::size_t>(current)];
    if (!entry.isPointer()) {
      return Result<int>{current, {}};
    }
    const std::uint32_t target = entry.romAddr;
    if (static_cast<std::size_t>(target) >= table.entries.size()) {
      return failure<int>(Code::CorruptHeader,
                          "AudioTable pointer entry " + std::to_string(current) + " -> " +
                              std::to_string(target) + " is outside 0.." +
                              std::to_string(table.entries.size()),
                          table.codeOffset);
    }
    current = static_cast<int>(target);
  }
  return failure<int>(Code::CorruptHeader,
                      "AudioTable pointer chain starting at entry " + std::to_string(index) +
                          " exceeds 8 hops (cycle?)",
                      table.codeOffset);
}

Result<AudioTables> parseAudioTables(std::span<const std::uint8_t> codeSegment,
                                     const AudioTableAddresses& addresses) {
  AudioTables tables;
  auto soundFonts = parseAudioTable(codeSegment, addresses.soundFontTable, "gSoundFontTable");
  if (!soundFonts.ok()) {
    return failure<AudioTables>(soundFonts.error.code, soundFonts.error.detail, soundFonts.error.offset);
  }
  tables.soundFontTable = std::move(*soundFonts);

  auto sequenceTable = parseAudioTable(codeSegment, addresses.sequenceTable, "gSequenceTable");
  if (!sequenceTable.ok()) {
    return failure<AudioTables>(sequenceTable.error.code, sequenceTable.error.detail,
                                sequenceTable.error.offset);
  }
  tables.sequenceTable = std::move(*sequenceTable);

  auto sampleBankTable = parseAudioTable(codeSegment, addresses.sampleBankTable, "gSampleBankTable");
  if (!sampleBankTable.ok()) {
    return failure<AudioTables>(sampleBankTable.error.code, sampleBankTable.error.detail,
                                sampleBankTable.error.offset);
  }
  tables.sampleBankTable = std::move(*sampleBankTable);

  std::uint32_t fontBytes = addresses.sequenceFontTableLength;
  if (fontBytes == 0) {
    if (addresses.sequenceTable <= addresses.sequenceFontTable) {
      return failure<AudioTables>(Code::CorruptHeader,
                                  "gSequenceFontTable length not supplied and gSequenceTable (" +
                                      hexValue(addresses.sequenceTable) +
                                      ") does not follow gSequenceFontTable (" +
                                      hexValue(addresses.sequenceFontTable) + ")",
                                  addresses.sequenceFontTable);
    }
    fontBytes = addresses.sequenceTable - addresses.sequenceFontTable;
  }
  if (!fits(codeSegment, addresses.sequenceFontTable, fontBytes)) {
    return failure<AudioTables>(Code::TooSmall,
                                "gSequenceFontTable at " + hexValue(addresses.sequenceFontTable) + " with " +
                                    std::to_string(fontBytes) + " bytes is past the code segment",
                                addresses.sequenceFontTable);
  }
  tables.sequenceFontTableOffset = addresses.sequenceFontTable;
  tables.sequenceFontTableBytes = fontBytes;

  const std::span<const std::uint8_t> fontTable =
      codeSegment.subspan(addresses.sequenceFontTable, fontBytes);
  const auto sequenceCount = static_cast<std::uint64_t>(tables.sequenceTable.entries.size());
  if (2 * sequenceCount > static_cast<std::uint64_t>(fontBytes)) {
    return failure<AudioTables>(Code::CorruptHeader,
                                "gSequenceFontTable has " + std::to_string(fontBytes) +
                                    " bytes but the sequence table has " + std::to_string(sequenceCount) +
                                    " entries (needs " + std::to_string(2 * sequenceCount) + ")",
                                addresses.sequenceFontTable);
  }
  tables.sequenceFonts.reserve(static_cast<std::size_t>(sequenceCount));
  for (std::uint64_t sequence = 0; sequence < sequenceCount; ++sequence) {
    SequenceFontList list;
    list.offset = beU16(fontTable, 2 * sequence);
    if (static_cast<std::uint64_t>(list.offset) >= static_cast<std::uint64_t>(fontBytes)) {
      return failure<AudioTables>(Code::CorruptHeader,
                                  "gSequenceFontTable: sequence " + std::to_string(sequence) +
                                      " font-list offset " + hexValue(list.offset) +
                                      " is past the font table",
                                  addresses.sequenceFontTable + 2 * sequence);
    }
    const std::uint8_t numFonts = fontTable[list.offset];
    if (static_cast<std::uint64_t>(list.offset) + 1 + numFonts > static_cast<std::uint64_t>(fontBytes)) {
      return failure<AudioTables>(Code::CorruptHeader,
                                  "gSequenceFontTable: sequence " + std::to_string(sequence) + " lists " +
                                      std::to_string(numFonts) +
                                      " fonts but the list extends past the font table",
                                  addresses.sequenceFontTable + list.offset);
    }
    list.fontIds.reserve(numFonts);
    for (std::uint8_t i = 0; i < numFonts; ++i) {
      const std::uint8_t fontId =
          fontTable[static_cast<std::size_t>(list.offset) + 1 + static_cast<std::size_t>(i)];
      if (static_cast<std::uint64_t>(fontId) >=
          static_cast<std::uint64_t>(tables.soundFontTable.entries.size())) {
        return failure<AudioTables>(Code::CorruptHeader,
                                    "gSequenceFontTable: sequence " + std::to_string(sequence) +
                                        " font id " + std::to_string(fontId) +
                                        " is outside gSoundFontTable (0.." +
                                        std::to_string(tables.soundFontTable.entries.size()) + ")",
                                    addresses.sequenceFontTable + list.offset + 1 + i);
      }
      list.fontIds.push_back(fontId);
    }
    tables.sequenceFonts.push_back(std::move(list));
  }
  return Result<AudioTables>{std::move(tables), {}};
}

int SequenceFontList::resolveFontOperand(int operand) const noexcept {
  if (operand < 1 || static_cast<std::size_t>(operand) > fontIds.size()) {
    return -1;
  }
  return fontIds[fontIds.size() - static_cast<std::size_t>(operand)];
}

SoundfontDescriptor describeSoundfont(const AudioTableEntry& entry, int fontId) {
  SoundfontDescriptor descriptor;
  descriptor.fontId = fontId;
  descriptor.numInstruments = entry.numInstruments();
  descriptor.numDrums = entry.numDrums();
  descriptor.numSfx = entry.numSfx();
  descriptor.sampleBankIds[0] = entry.normalSampleBankId();
  descriptor.sampleBankIds[1] = entry.ddSampleBankId();
  descriptor.medium = entry.medium;
  descriptor.cachePolicy = entry.cachePolicy;
  descriptor.segmentOffset = entry.romAddr;
  descriptor.segmentSize = entry.size;
  return descriptor;
}

Result<Soundfont> parseSoundfont(std::span<const std::uint8_t> blob,
                                 const SoundfontDescriptor& descriptor) {
  SoundfontParser parser(blob, descriptor);
  return parser.parse();
}

Result<SampleSpan> resolveSampleSpan(const SoundfontSample& sample,
                                     std::span<const std::uint8_t> sampleBank1,
                                     std::span<const std::uint8_t> sampleBank2) {
  const std::span<const std::uint8_t> bank = sample.medium == 0 ? sampleBank1 : sampleBank2;
  const std::string label =
      "sample (codec " + std::to_string(sample.codec) + ", medium " + std::to_string(sample.medium) + ")";
  const std::int32_t frameBytes = sampleFrameBytes(sample.codec);
  if (frameBytes <= 0) {
    return failure<SampleSpan>(Code::UnsupportedValue,
                               label + ": codec " + std::to_string(sample.codec) + " (" +
                                   sampleCodecName(sample.codec) +
                                   ") has no documented payload geometry in docs/166 §7.3 and is not guessed");
  }
  if (bank.empty()) {
    return failure<SampleSpan>(Code::CorruptHeader,
                               label + ": medium selects a sample bank that is not loaded");
  }
  const auto unit = static_cast<std::uint32_t>(frameBytes);
  const bool vadpcm = sample.codec == static_cast<int>(SampleCodec::Adpcm) ||
                      sample.codec == static_cast<int>(SampleCodec::SmallAdpcm);
  if (!vadpcm && sample.size % unit != 0) {
    return failure<SampleSpan>(Code::CorruptHeader,
                               label + ": size " + hexValue(sample.size) +
                                   " is not a whole number of uncompressed samples (" +
                                   std::to_string(unit) + " bytes each)");
  }
  if (!fits(bank, sample.sampleOffset, sample.size)) {
    return failure<SampleSpan>(Code::CorruptHeader,
                               label + ": payload " + hexValue(sample.sampleOffset) + "+" +
                                   hexValue(sample.size) + " is past the bank (" + hexValue(bank.size()) +
                                   ")");
  }
  SampleSpan span;
  span.codec = sample.codec;
  span.sampleBank = sample.sampleBank;
  span.bankOffset = sample.sampleOffset;
  span.bytes = sample.size;
  if (sample.codec == static_cast<int>(SampleCodec::Adpcm) ||
      sample.codec == static_cast<int>(SampleCodec::SmallAdpcm)) {
    // Whole frames only: the decomp decoder ignores a ragged tail (see the header's ragged-payload law).
    span.vadpcmFrames = sample.size / unit;
    span.remainderBytes = sample.size % unit;
    span.pcmSamples = span.vadpcmFrames * 16;  // docs/166 §8.2
  } else if (sample.codec == static_cast<int>(SampleCodec::S8)) {
    span.pcmSamples = sample.size;
  } else {
    span.pcmSamples = sample.size / 2;  // S16_INMEMORY / S16
  }
  return Result<SampleSpan>{span, {}};
}

Result<SampleSpan> resolveSampleSpan(const SoundfontSample& sample,
                                     const SoundfontDescriptor& descriptor, const AudioTables& tables,
                                     std::span<const std::uint8_t> audiotableSegment) {
  const int bankSlot = sample.medium == 0 ? 0 : 1;
  const int bankId = descriptor.sampleBankIds[bankSlot];
  const std::string label = "soundfont " + std::to_string(descriptor.fontId) + " sample";
  if (bankId < 0) {
    return failure<SampleSpan>(Code::CorruptHeader,
                               label + ": descriptor selects no sample bank for medium " +
                                   std::to_string(sample.medium));
  }
  auto resolved = resolveAudioTableEntry(tables.sampleBankTable, bankId);
  if (!resolved.ok()) {
    return failure<SampleSpan>(Code::CorruptHeader,
                               label + ": sample bank id " + std::to_string(bankId) + ": " +
                                   resolved.error.detail,
                               resolved.error.offset);
  }
  const AudioTableEntry& bankEntry =
      tables.sampleBankTable.entries[static_cast<std::size_t>(*resolved)];
  const std::uint64_t base =
      static_cast<std::uint64_t>(tables.sampleBankTable.romAddr) + bankEntry.romAddr;
  if (!fits(audiotableSegment, base, bankEntry.size)) {
    return failure<SampleSpan>(Code::CorruptHeader,
                               label + ": sample bank " + std::to_string(bankId) + " span " +
                                   hexValue(base) + "+" + hexValue(bankEntry.size) +
                                   " is past the Audiotable segment (" +
                                   hexValue(audiotableSegment.size()) + ")",
                               static_cast<std::uint64_t>(tables.sampleBankTable.codeOffset));
  }
  const std::span<const std::uint8_t> bank =
      audiotableSegment.subspan(static_cast<std::size_t>(base), bankEntry.size);
  auto span = sample.medium == 0 ? resolveSampleSpan(sample, bank, {})
                                 : resolveSampleSpan(sample, {}, bank);
  if (span.ok()) {
    span->sampleBank = bankId;
    // THE BANK'S PLACE IN THE SEGMENT (2026-11-14): the slicing offset above is bank-RELATIVE, and a caller that
    // slices the whole Audiotable has to add this base or it reads another bank's bytes. OoT fonts name banks
    // 0..6; only entries 0 and its alias 1 sit at offset 0, so this is not a no-op for the majority of fonts.
    span->bankBase = base;
  }
  return span;
}

}  // namespace akseq::codec::n64
