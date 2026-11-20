// Akao Sequencer — JAI v1 (Wind Waker) bank/init parser. See gc_jai.h for the measured layout.
#include "akseq/codec/gc/gc_jai.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <map>

namespace akseq::codec::gc {
namespace {

constexpr std::size_t kMaxChunks = 4096;
constexpr std::size_t kMaxGroups = 512;
constexpr std::size_t kMaxWaves = 65536;
constexpr std::size_t kMaxInstruments = kJaiInstrumentCount;

std::uint16_t be16(std::span<const std::uint8_t> d, std::size_t at) {
  return static_cast<std::uint16_t>((static_cast<std::uint16_t>(d[at]) << 8) | d[at + 1]);
}
std::uint32_t be32(std::span<const std::uint8_t> d, std::size_t at) {
  return (static_cast<std::uint32_t>(d[at]) << 24) | (static_cast<std::uint32_t>(d[at + 1]) << 16) |
         (static_cast<std::uint32_t>(d[at + 2]) << 8) | d[at + 3];
}
float beFloat(std::span<const std::uint8_t> d, std::size_t at) {
  const std::uint32_t bits = be32(d, at);
  float value = 0.0F;
  std::memcpy(&value, &bits, sizeof(value));
  return value;
}
bool has(std::span<const std::uint8_t> d, std::size_t at, std::size_t len) {
  return at <= d.size() && len <= d.size() - at;
}
Error fail(Code code, std::string detail, std::size_t offset = 0) {
  return Error{.code = code, .detail = std::move(detail), .offset = offset};
}
std::string cString(std::span<const std::uint8_t> d, std::size_t at, std::size_t maxLen) {
  std::string out;
  for (std::size_t i = 0; i < maxLen && at + i < d.size(); ++i) {
    const char c = static_cast<char>(d[at + i]);
    if (c == '\0') break;
    out.push_back(c);
  }
  return out;
}

// The JAI wave ADPCM coefficient pairs (the same 16 pairs as AFC).
constexpr std::array<std::array<int, 2>, 16> kAfcCoefs = {{
    {0, 0},        {2048, 0},      {0, 2048},     {1024, 1024},  {4096, -2048}, {3584, -1536},
    {3072, -1024}, {4608, -2560},  {4200, -2248}, {4800, -2300}, {5120, -3072}, {2048, -2048},
    {1024, -1024}, {-1024, 1024},  {-1024, 0},    {-2048, 0},
}};

Result<std::vector<JaiWaveInfo>> parseWsys(std::span<const std::uint8_t> bytes, std::uint32_t off,
                                           std::uint32_t size, std::uint32_t systemIndex) {
  if (!has(bytes, off, size) || size < 0x20) return {.error = fail(Code::CorruptHeader, "WSYS chunk is out of bounds")};
  auto at = [&](std::size_t rel) { return static_cast<std::size_t>(off) + rel; };
  if (std::memcmp(bytes.data() + at(0), "WSYS", 4) != 0) {
    return {.error = fail(Code::BadSignature, "WSYS magic is missing", off)};
  }
  const std::uint32_t winfOffset = be32(bytes, at(0x10));
  const std::uint32_t wbctOffset = be32(bytes, at(0x14));
  const std::uint32_t wsysId = be32(bytes, at(0x08));
  if (!has(bytes, at(winfOffset), 8) || std::memcmp(bytes.data() + at(winfOffset), "WINF", 4) != 0) {
    return {.error = fail(Code::BadSignature, "WINF magic is missing", at(winfOffset))};
  }
  const std::uint32_t groups = be32(bytes, at(winfOffset + 4));
  if (groups > kMaxGroups) return {.error = fail(Code::CorruptHeader, "WSYS group count is implausible")};
  if (!has(bytes, at(winfOffset + 8), static_cast<std::size_t>(groups) * 4)) {
    return {.error = fail(Code::CorruptHeader, "WSYS group table is truncated")};
  }
  if (!has(bytes, at(wbctOffset), 12) || std::memcmp(bytes.data() + at(wbctOffset), "WBCT", 4) != 0) {
    return {.error = fail(Code::BadSignature, "WBCT magic is missing", at(wbctOffset))};
  }
  const std::uint32_t wbctGroups = be32(bytes, at(wbctOffset + 8));
  if (wbctGroups != groups) return {.error = fail(Code::CorruptHeader, "WSYS WBCT groups differ from WINF groups")};
  if (!has(bytes, at(wbctOffset + 12), static_cast<std::size_t>(groups) * 4)) {
    return {.error = fail(Code::CorruptHeader, "WSYS WBCT group table is truncated")};
  }

  std::vector<JaiWaveInfo> waves;
  std::size_t totalWaves = 0;
  for (std::uint32_t group = 0; group < groups; ++group) {
    const std::uint32_t groupOffset = be32(bytes, at(winfOffset + 8 + group * 4));
    if (!has(bytes, at(groupOffset), 0x70 + 4)) {
      return {.error = fail(Code::CorruptHeader, "WSYS WINF group is out of bounds")};
    }
    const std::string awFile = cString(bytes, at(groupOffset), 0x70);
    const std::uint32_t waveCount = be32(bytes, at(groupOffset + 0x70));
    if (waveCount > kMaxWaves || totalWaves + waveCount > kMaxWaves) {
      return {.error = fail(Code::CorruptHeader, "WSYS wave count is implausible")};
    }
    if (!has(bytes, at(groupOffset + 0x74), static_cast<std::size_t>(waveCount) * 4)) {
      return {.error = fail(Code::CorruptHeader, "WSYS wave offset table is truncated")};
    }
    const std::uint32_t wbctGroup = be32(bytes, at(wbctOffset + 12 + group * 4));
    if (!has(bytes, at(wbctGroup), 20) || std::memcmp(bytes.data() + at(wbctGroup), "SCNE", 4) != 0) {
      return {.error = fail(Code::BadSignature, "SCNE magic is missing", at(wbctGroup))};
    }
    const std::uint32_t cdfOffset = be32(bytes, at(wbctGroup + 12));
    if (!has(bytes, at(cdfOffset), 8) || std::memcmp(bytes.data() + at(cdfOffset), "C-DF", 4) != 0) {
      return {.error = fail(Code::BadSignature, "C-DF magic is missing", at(cdfOffset))};
    }
    const std::uint32_t cdfCount = be32(bytes, at(cdfOffset + 4));
    if (cdfCount != waveCount) {
      return {.error = fail(Code::CorruptHeader, "WSYS C-DF entries differ from WINF entries")};
    }
    if (!has(bytes, at(cdfOffset + 8), static_cast<std::size_t>(cdfCount) * 4)) {
      return {.error = fail(Code::CorruptHeader, "WSYS C-DF table is truncated")};
    }
    for (std::uint32_t i = 0; i < waveCount; ++i) {
      const std::uint32_t waveOffset = be32(bytes, at(groupOffset + 0x74 + i * 4));
      const std::uint32_t cdfEntry = be32(bytes, at(cdfOffset + 8 + i * 4));
      if (!has(bytes, at(waveOffset), 0x1D) || !has(bytes, at(cdfEntry), 4)) {
        return {.error = fail(Code::CorruptHeader, "WSYS wave entry is out of bounds")};
      }
      JaiWaveInfo wave;
      wave.wsysId = wsysId;
      wave.systemIndex = systemIndex;
      wave.groupIndex = group;
      wave.awFile = awFile;
      wave.format = bytes[at(waveOffset + 1)];
      wave.baseKey = bytes[at(waveOffset + 2)];
      wave.sampleRate = beFloat(bytes, at(waveOffset + 4));
      wave.dataOffset = be32(bytes, at(waveOffset + 8));
      wave.dataSize = be32(bytes, at(waveOffset + 12));
      wave.looped = be32(bytes, at(waveOffset + 16)) != 0;
      wave.loopStart = be32(bytes, at(waveOffset + 20));
      wave.loopEnd = be32(bytes, at(waveOffset + 24));
      wave.sampleCount = be32(bytes, at(waveOffset + 28));
      wave.awId = be16(bytes, at(cdfEntry));
      wave.waveId = be16(bytes, at(cdfEntry + 2));
      waves.push_back(std::move(wave));
      ++totalWaves;
    }
  }
  return {.value = std::move(waves)};
}

Result<JaiBank> parseIbnk(std::span<const std::uint8_t> bytes, std::uint32_t off, std::uint32_t size) {
  if (!has(bytes, off, size) || size < 0x24) return {.error = fail(Code::CorruptHeader, "IBNK chunk is out of bounds")};
  auto at = [&](std::size_t rel) { return static_cast<std::size_t>(off) + rel; };
  if (std::memcmp(bytes.data() + at(0), "IBNK", 4) != 0) {
    return {.error = fail(Code::BadSignature, "IBNK magic is missing", off)};
  }
  JaiBank bank;
  bank.wsysId = be32(bytes, at(8));
  const std::size_t bankAt = at(0x20);
  if (!has(bytes, bankAt, 8) || std::memcmp(bytes.data() + bankAt, "BANK", 4) != 0) {
    return {.error = fail(Code::BadSignature, "BANK magic is missing", bankAt)};
  }
  if (!has(bytes, bankAt + 4, kMaxInstruments * 4)) {
    return {.error = fail(Code::CorruptHeader, "IBNK instrument offset table is truncated")};
  }
  for (std::size_t instrument = 0; instrument < kMaxInstruments; ++instrument) {
    const std::uint32_t instrumentOffset = be32(bytes, bankAt + 4 + instrument * 4);
    if (instrumentOffset == 0) continue;
    const std::size_t instAt = at(instrumentOffset);
    if (!has(bytes, instAt, 0x18)) {
      return {.error = fail(Code::CorruptHeader, "IBNK instrument is out of bounds")};
    }
    JaiInstrument parsed;
    parsed.present = true;
    if (std::memcmp(bytes.data() + instAt, "INST", 4) == 0) {
      parsed.percussion = false;
      parsed.volume = beFloat(bytes, instAt + 8);
      parsed.pitch = beFloat(bytes, instAt + 12);
      const std::uint32_t osciOffset = be32(bytes, instAt + 16);
      // THE INSTRUMENT'S VOLUME ENVELOPE (2026-11-19, docs/194 §194.18): the INST record points at a JAS oscillator
      // (v1 layout, envelope tables relative to the IBNK base). The user's "the notes stop instantly" is exactly
      // the case where this record was ignored and every note took the engine's default release. A record that does
      // not validate leaves `envelope.valid = false`, and the report says how many did.
      if (osciOffset != 0) {
        GcOscillator oscillator;
        // The offset is relative to the IBNK base (the v1 loader's `base`, not the INST record): reading it from the
        // instruction record pointed into the middle of the bank and every instrument looked envelope-less.
        if (readGcOscillator(bytes, static_cast<std::uint32_t>(off) + osciOffset, static_cast<std::uint32_t>(off),
                             /*v2=*/false, /*zeroBasedTargets=*/true,
                             static_cast<std::uint32_t>(off) + size, oscillator)) {
          if (oscillator.target == GcOscillatorTarget::Volume) {
            parsed.envelope = fitVolumeEnvelope(oscillator);
          } else {
            ++parsed.otherOscillators;
            if (!oscillatorIsUnity(oscillator)) ++parsed.modulatedOscillators;
          }
        }
      }
      // THE KEY-REGION TABLE IS AT +0x28, NOT +0x34: the header is magic, pad, volume, pitch, osci offset
      // (+0x10), 0x14 zero bytes, then a u32 count at +0x28 and the region offsets at +0x2C (measured on bank 0
      // program 0: count 5, offsets 0x1070,0x1080,0x1090,0x10A0,0x10B0). Reading +0x34/+0x38 treats region
      // offsets as a count and shifts every region, which is how unrelated samples (laughter/drums) played.
      if (has(bytes, instAt, 0x30)) {
        const std::uint32_t regionCount = be32(bytes, instAt + 0x28);
        if (regionCount > 128) return {.error = fail(Code::CorruptHeader, "IBNK key-region count is implausible")};
        if (has(bytes, instAt + 0x2C, static_cast<std::size_t>(regionCount) * 4)) {
          for (std::uint32_t r = 0; r < regionCount; ++r) {
            const std::uint32_t regionOffset = be32(bytes, instAt + 0x2C + r * 4);
            const std::size_t rgnAt = at(regionOffset);
            if (!has(bytes, rgnAt, 8)) return {.error = fail(Code::CorruptHeader, "IBNK key region is out of bounds")};
            JaiKeyRegion region;
            region.maxKey = bytes[rgnAt];
            const std::uint32_t velocityCount = be32(bytes, rgnAt + 4);
            if (velocityCount > 128) {
              return {.error = fail(Code::CorruptHeader, "IBNK velocity-region count is implausible")};
            }
            if (!has(bytes, rgnAt + 8, static_cast<std::size_t>(velocityCount) * 4)) {
              return {.error = fail(Code::CorruptHeader, "IBNK velocity-region table is truncated")};
            }
            for (std::uint32_t v = 0; v < velocityCount; ++v) {
              const std::uint32_t velocityOffset = be32(bytes, rgnAt + 8 + v * 4);
              const std::size_t velAt = at(velocityOffset);
              if (!has(bytes, velAt, 16)) return {.error = fail(Code::CorruptHeader, "IBNK velocity region is out of bounds")};
              JaiVelocityRegion key;
              key.maxVel = bytes[velAt];
              key.awId = be16(bytes, velAt + 4);
              key.waveId = be16(bytes, velAt + 6);
              key.volume = beFloat(bytes, velAt + 8);
              key.pitch = beFloat(bytes, velAt + 12);
              region.keys.push_back(std::move(key));
            }
            parsed.regions.push_back(std::move(region));
          }
        }
      }
    } else if (std::memcmp(bytes.data() + instAt, "PER2", 4) == 0) {
      parsed.percussion = true;
      const std::size_t keyTable = instAt + 4 + 0x84;
      if (!has(bytes, keyTable, 128 * 4)) {
        return {.error = fail(Code::CorruptHeader, "IBNK percussion key table is truncated")};
      }
      for (std::uint32_t keyIndex = 0; keyIndex < 128; ++keyIndex) {
        const std::uint32_t keyOffset = be32(bytes, keyTable + keyIndex * 4);
        if (keyOffset == 0) continue;
        const std::size_t keyAt = at(keyOffset);
        if (!has(bytes, keyAt, 0x14)) return {.error = fail(Code::CorruptHeader, "IBNK percussion key is out of bounds")};
        JaiKeyRegion region;
        region.maxKey = static_cast<std::uint8_t>(keyIndex);
        region.volume = beFloat(bytes, keyAt);
        region.pitch = beFloat(bytes, keyAt + 4);
        const std::uint32_t velocityCount = be32(bytes, keyAt + 0x10);
        if (velocityCount > 128) {
          return {.error = fail(Code::CorruptHeader, "IBNK percussion velocity count is implausible")};
        }
        if (!has(bytes, keyAt + 0x14, static_cast<std::size_t>(velocityCount) * 4)) {
          return {.error = fail(Code::CorruptHeader, "IBNK percussion velocity table is truncated")};
        }
        for (std::uint32_t v = 0; v < velocityCount; ++v) {
          const std::uint32_t velocityOffset = be32(bytes, keyAt + 0x14 + v * 4);
          const std::size_t velAt = at(velocityOffset);
          if (!has(bytes, velAt, 16)) return {.error = fail(Code::CorruptHeader, "IBNK percussion velocity is out of bounds")};
          JaiVelocityRegion info;
          info.maxVel = bytes[velAt];
          info.awId = be16(bytes, velAt + 4);
          info.waveId = be16(bytes, velAt + 6);
          info.volume = beFloat(bytes, velAt + 8);
          info.pitch = beFloat(bytes, velAt + 12);
          region.keys.push_back(std::move(info));
        }
        parsed.regions.push_back(std::move(region));
      }
    } else {
      return {.error = fail(Code::BadSignature, "IBNK instrument is neither INST nor PER2", instAt)};
    }
    bank.instruments[instrument] = std::move(parsed);
  }
  return {.value = std::move(bank)};
}

// THE SEQUENCE ARCHIVE TABLE (AAF type 4). See gc_jai.h: a SeqBank's index, one 0x20-byte row per document.
Result<std::pair<std::string, std::vector<JaiSequenceEntry>>> parseBarc(std::span<const std::uint8_t> bytes,
                                                                        std::uint32_t off, std::uint32_t size) {
  if (!has(bytes, off, size) || size < 0x20) {
    return {.error = fail(Code::CorruptHeader, "sequence archive table is out of bounds")};
  }
  auto at = [&](std::size_t rel) { return static_cast<std::size_t>(off) + rel; };
  if (std::memcmp(bytes.data() + at(0), "BARC", 4) != 0) {
    return {.error = fail(Code::BadSignature, "BARC magic is missing", off)};
  }
  const std::uint32_t count = be32(bytes, at(0x0C));
  if (count > kMaxChunks) return {.error = fail(Code::CorruptHeader, "BARC entry count is implausible", off)};
  const std::uint64_t tableEnd = 0x20ull + static_cast<std::uint64_t>(count) * 0x20ull;
  if (tableEnd > size) return {.error = fail(Code::CorruptHeader, "BARC entry table is truncated", off)};
  std::vector<JaiSequenceEntry> entries;
  entries.reserve(count);
  for (std::uint32_t i = 0; i < count; ++i) {
    const std::size_t row = at(0x20 + i * 0x20);
    JaiSequenceEntry entry;
    entry.name = cString(bytes, row, 0x10);
    entry.offset = be32(bytes, row + 0x18);
    entry.size = be32(bytes, row + 0x1C);
    if (entry.name.empty()) return {.error = fail(Code::CorruptHeader, "BARC entry has no name", row)};
    entries.push_back(std::move(entry));
  }
  return {.value = {cString(bytes, at(0x10), 0x10), std::move(entries)}};
}

}  // namespace

Result<JaiAaf> parseJaiAaf(std::span<const std::uint8_t> bytes) {
  struct Chunk {
    std::uint32_t type = 0;
    std::uint32_t offset = 0;
    std::uint32_t size = 0;
    std::uint32_t id = 0xFFFFFFFF;
  };
  std::vector<Chunk> chunks;
  std::size_t pos = 0;
  bool ended = false;
  while (pos + 4 <= bytes.size()) {
    const std::uint32_t type = be32(bytes, pos);
    pos += 4;
    if (type == 0) {
      ended = true;
      break;
    }
    while (true) {
      if (pos + 4 > bytes.size()) return {.error = fail(Code::CorruptHeader, "AAF chunk table is truncated")};
      const std::uint32_t offset = be32(bytes, pos);
      pos += 4;
      if (offset == 0) break;
      if (pos + 4 > bytes.size()) return {.error = fail(Code::CorruptHeader, "AAF chunk record is truncated")};
      Chunk chunk;
      chunk.type = type;
      chunk.offset = offset;
      chunk.size = be32(bytes, pos);
      pos += 4;
      if (type == 2 || type == 3) {
        if (pos + 4 > bytes.size()) return {.error = fail(Code::CorruptHeader, "AAF chunk id is truncated")};
        chunk.id = be32(bytes, pos);
        pos += 4;
      }
      if (!has(bytes, chunk.offset, chunk.size)) {
        return {.error = fail(Code::CorruptHeader, "AAF chunk is out of bounds", chunk.offset)};
      }
      chunks.push_back(chunk);
      if (chunks.size() > kMaxChunks) return {.error = fail(Code::CorruptHeader, "AAF has too many chunks")};
    }
  }
  if (!ended) return {.error = fail(Code::CorruptHeader, "AAF has no end chunk")};

  JaiAaf aaf;
  std::uint32_t waveSystem = 0;
  for (const Chunk& chunk : chunks) {
    if (chunk.type == 3) {
      auto waves = parseWsys(bytes, chunk.offset, chunk.size, waveSystem++);
      if (!waves.ok()) return {.error = waves.error};
      aaf.waves.insert(aaf.waves.end(), waves.value.begin(), waves.value.end());
    } else if (chunk.type == 2) {
      auto bank = parseIbnk(bytes, chunk.offset, chunk.size);
      if (!bank.ok()) return {.error = bank.error};
      bank.value.aafId = chunk.id;
      aaf.banks.push_back(std::move(bank.value));
    } else if (chunk.type == 4) {
      // THE SEQUENCE ARCHIVE TABLE (Super Mario Sunshine's SeqBank index; docs/194 §194.16). A non-BARC type-4
      // chunk is not this table and is skipped by name rather than failing the whole AAF.
      if (has(bytes, chunk.offset, 4) && std::memcmp(bytes.data() + chunk.offset, "BARC", 4) != 0) continue;
      auto barc = parseBarc(bytes, chunk.offset, chunk.size);
      if (!barc.ok()) return {.error = barc.error};
      aaf.sequenceArchive = std::move(barc.value.first);
      aaf.sequences = std::move(barc.value.second);
    }
  }
  aaf.report.push_back("JAI v1 init: " + std::to_string(aaf.banks.size()) + " bank(s), " +
                       std::to_string(aaf.waves.size()) + " wave(s)");
  // ONE LINE PER WAVE SYSTEM: the early-JAI containers put several systems in ONE id, and the import resolves a
  // bank's samples inside a chosen one (gc_jai_song.cpp), so the report has to say which systems exist.
  {
    std::map<std::uint32_t, std::pair<std::string, std::size_t>> systems;
    for (const auto& wave : aaf.waves) {
      auto& entry = systems[wave.systemIndex];
      if (entry.first.empty()) {
        entry.first = wave.awFile;
      } else if (entry.first.find(wave.awFile) == std::string::npos) {
        entry.first += ", " + wave.awFile;
      }
      ++entry.second;
    }
    for (const auto& [index, entry] : systems) {
      aaf.report.push_back("wave system " + std::to_string(index) + ": " + std::to_string(entry.second) +
                           " wave(s) in " + entry.first);
    }
  }
  if (!aaf.sequences.empty()) {
    aaf.report.push_back("sequence archive table: " + std::to_string(aaf.sequences.size()) + " document(s) in \"" +
                         aaf.sequenceArchive + "\"");
  }
  return {.value = std::move(aaf)};
}

Result<std::vector<std::int16_t>> decodeJaiWave(const JaiWaveInfo& wave, std::span<const std::uint8_t> awBytes) {
  if (!has(awBytes, wave.dataOffset, wave.dataSize)) {
    return {.error = fail(Code::CorruptHeader, "JAI wave data is outside its .aw file: " + wave.awFile)};
  }
  const auto data = awBytes.subspan(wave.dataOffset, wave.dataSize);
  std::vector<std::int16_t> pcm;
  if (wave.format == 0) {
    std::int32_t hist1 = 0;
    std::int32_t hist2 = 0;
    for (std::size_t at = 0; at + 9 <= data.size(); at += 9) {
      const int scale = 1 << ((data[at] >> 4) & 0x0F);
      const auto [c0, c1] = kAfcCoefs[static_cast<std::size_t>(data[at] & 0x0F)];
      for (int n = 0; n < 16; ++n) {
        const std::uint8_t byte = data[at + 1 + n / 2];
        int nibble = (n % 2 == 0) ? (byte >> 4) : (byte & 0x0F);
        if (nibble >= 8) nibble -= 16;
        std::int32_t sample = scale * nibble + ((static_cast<std::int32_t>(c0) * hist1 +
                                                 static_cast<std::int32_t>(c1) * hist2) >>
                                                11);
        sample = std::clamp(sample, -32768, 32767);
        hist2 = hist1;
        hist1 = sample;
        pcm.push_back(static_cast<std::int16_t>(sample));
      }
    }
  } else if (wave.format == 2) {
    for (std::size_t i = 0; i < data.size(); ++i) {
      pcm.push_back(static_cast<std::int16_t>(static_cast<std::int8_t>(data[i]) * 256));
    }
  } else if (wave.format == 3) {
    for (std::size_t i = 0; i + 1 < data.size(); i += 2) {
      pcm.push_back(static_cast<std::int16_t>(be16(data, i)));
    }
  } else {
    return {.error = fail(Code::UnsupportedValue, "JAI wave format " + std::to_string(wave.format) + " is unknown")};
  }
  if (wave.sampleCount != 0 && pcm.size() > wave.sampleCount) pcm.resize(wave.sampleCount);
  return {.value = std::move(pcm)};
}

}  // namespace akseq::codec::gc
