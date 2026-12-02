// Akao Sequencer — GameCube JAudio audio archive (BAA) and wave-system implementation.
// The layouts are [C] from libJAudio and validated against the user's shells + TP (docs/194 §194.6);
// the ADPCM4 frame law is measured [V] (docs/194 §194.5).

#include "akseq/codec/gc/gc_audio_archive.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <utility>

namespace akseq::codec::gc {
namespace {

constexpr std::uint8_t kFormatGcAdpcm4 = 0;
constexpr std::size_t kMaxInstruments = 240;
constexpr std::size_t kMaxKeyRegions = 128;
constexpr std::size_t kMaxVelRegions = 128;
constexpr std::size_t kMaxWaves = 8192;

// The 16 coefficient pairs of the GameCube ADPCM4 predictor (libJAudio's table; the same values the
// PlayStation-side decoders use in this project's chip layer).
constexpr std::int16_t kCoefficients[16][2] = {
    {0, 0},       {2048, 0},     {0, 2048},    {1024, 1024},  {4096, -2048}, {3584, -1536},
    {3072, -1024}, {4608, -2560}, {4200, -2248}, {4800, -2300}, {5120, -3072}, {2048, -2048},
    {1024, -1024}, {-1024, 1024}, {-1024, 0},   {-2048, 0},
};

[[nodiscard]] bool inBounds(std::span<const std::uint8_t> data, std::uint64_t offset, std::uint64_t length) {
  return offset <= data.size() && length <= data.size() - offset;
}

[[nodiscard]] std::uint16_t readU16(std::span<const std::uint8_t> data, std::size_t at) {
  return static_cast<std::uint16_t>((static_cast<std::uint16_t>(data[at]) << 8) | data[at + 1]);
}

[[nodiscard]] std::int16_t readS16(std::span<const std::uint8_t> data, std::size_t at) {
  return static_cast<std::int16_t>(readU16(data, at));
}

[[nodiscard]] std::uint32_t readU32(std::span<const std::uint8_t> data, std::size_t at) {
  return (static_cast<std::uint32_t>(data[at]) << 24) | (static_cast<std::uint32_t>(data[at + 1]) << 16) |
         (static_cast<std::uint32_t>(data[at + 2]) << 8) | static_cast<std::uint32_t>(data[at + 3]);
}

[[nodiscard]] float readF32(std::span<const std::uint8_t> data, std::size_t at) {
  const std::uint32_t bits = readU32(data, at);
  const int sign = (bits >> 31) != 0 ? -1 : 1;
  const int exponent = static_cast<int>((bits >> 23) & 0xFFu) - 127;
  if ((bits & 0x7F800000u) == 0x7F800000u) return 0.0F;
  const double mantissa = 1.0 + static_cast<double>(bits & 0x7FFFFFu) / 8388608.0;
  return static_cast<float>(sign * mantissa * std::ldexp(1.0, exponent));
}

[[nodiscard]] std::string readName(std::span<const std::uint8_t> data, std::size_t at, std::size_t maxLength) {
  std::string text;
  for (std::size_t i = 0; i < maxLength && at + i < data.size(); ++i) {
    const auto ch = data[at + i];
    if (ch == 0 || ch == 0xFF) break;
    if (ch < 0x20 || ch > 0x7E) break;
    text.push_back(static_cast<char>(ch));
  }
  return text;
}

[[nodiscard]] Error fail(Code code, std::string detail, std::uint64_t offset) {
  return {.code = code, .detail = std::move(detail), .offset = offset};
}

// ONE JAS ENVELOPE TABLE (docs/194 §194.11): six-byte vectors {s16 mode, s16 time, s16 value} ended by a two-byte
// terminator mode (13 Loop / 14 Hold / 15 Stop). The vectors are stored out of time order (libJAudio sorts them),
// so the fit sorts a copy; the raw order is preserved here.
[[nodiscard]] GcEnvelope readEnvelope(std::span<const std::uint8_t> bytes, std::uint32_t at) {
  GcEnvelope envelope;
  for (int i = 0; i < 16; ++i) {
    if (!inBounds(bytes, at, 2)) break;
    const int mode = readS16(bytes, at);
    at += 2;
    if (mode >= 0xB) {
      envelope.terminator = mode;
      break;
    }
    if (!inBounds(bytes, at, 4)) break;
    GcEnvelopeVector vector;
    vector.mode = mode;
    vector.timeMs = readS16(bytes, at);
    vector.value = readS16(bytes, at + 2);
    at += 4;
    envelope.vectors.push_back(vector);
  }
  return envelope;
}

// ONE OSCILLATOR RECORD. The v2 table (OSCT) stores "Osci" + target u8 + 3 pad + rate f32 + AS offset u32 + RD
// offset u32 + width f32 + vertex f32 (0x1C bytes), with the two envelope offsets relative to ENVT + 8. The v1 form
// is the same 0x1C-byte record WITHOUT the "Osci" marker, its target is 1..5 (v2 uses 0..4), and its envelope
// offsets are relative to the IBNK base. `environmentBase` is where the envelope offsets are measured from.
bool readOscillatorInternal(std::span<const std::uint8_t> bytes, std::uint32_t at,
                                  std::uint32_t environmentBase, bool v2, bool zeroBasedTargets,
                                  std::uint32_t bankEnd, GcOscillator& oscillator) {
  if (!inBounds(bytes, at, 0x1C)) return false;
  std::uint32_t pos = at;
  if (v2) {
    if (std::memcmp(bytes.data() + pos, "Osci", 4) != 0) return false;
    pos += 4;
  }
  unsigned target = bytes[pos];
  // THE TARGET NUMBERING IS THE CALLER'S TO NAME: the Collector's Edition v1 banks count 1..5, while the
  // SMS JAI banks (and the v2 banks) count 0..4 - Super Mario Sunshine's volume oscillator has target 0.
  if (v2) {
    if (target > 4) return false;
    oscillator.target = static_cast<GcOscillatorTarget>(target);
  } else if (zeroBasedTargets) {
    if (target > 4) return false;
    oscillator.target = static_cast<GcOscillatorTarget>(target);
  } else {
    if (target < 1 || target > 5) return false;
    oscillator.target = static_cast<GcOscillatorTarget>(target - 1);
  }
  oscillator.rate = static_cast<double>(readF32(bytes, pos + 4));
  if (!std::isfinite(oscillator.rate) || oscillator.rate <= 0.0) oscillator.rate = 1.0;
  const std::uint32_t attackOffset = readU32(bytes, pos + 8);
  const std::uint32_t releaseOffset = readU32(bytes, pos + 12);
  oscillator.width = static_cast<double>(readF32(bytes, pos + 16));
  oscillator.vertex = static_cast<double>(readF32(bytes, pos + 20));
  if (!std::isfinite(oscillator.width)) oscillator.width = 1.0;
  if (!std::isfinite(oscillator.vertex)) oscillator.vertex = 0.0;
  if (attackOffset > 0 && attackOffset < bankEnd) {
    oscillator.attackSustain = readEnvelope(bytes, environmentBase + attackOffset);
  }
  if (releaseOffset > 0 && releaseOffset < bankEnd) {
    oscillator.releaseDecay = readEnvelope(bytes, environmentBase + releaseOffset);
  }
  return true;
}

// THE VOLUME ENVELOPE -> ADSR FIT. See the contract in gc_audio_archive.h: the attack is the time to the first
// maximum, the decay the time from it to the last vector, the sustain its level, and the release the RD table's
// total time. Levels go through the oscillator's own vertex + width law so a table whose top is not full scale
// keeps its level (the hub lane has no separate peak field; the difference is named in the report).
[[nodiscard]] GcAdsr fitEnvelope(const GcOscillator& oscillator) {
  GcAdsr adsr;
  if (oscillator.target != GcOscillatorTarget::Volume || oscillator.attackSustain.vectors.empty()) return adsr;
  std::vector<GcEnvelopeVector> vectors = oscillator.attackSustain.vectors;
  std::stable_sort(vectors.begin(), vectors.end(),
                   [](const GcEnvelopeVector& left, const GcEnvelopeVector& right) {
                     return left.timeMs < right.timeMs;
                   });
  const auto levelOf = [&oscillator](int value) {
    return std::clamp(oscillator.vertex + oscillator.width * static_cast<double>(value) / 32767.0, 0.0, 4.0);
  };
  std::vector<double> levels;
  std::vector<double> seconds;
  levels.reserve(vectors.size());
  seconds.reserve(vectors.size());
  for (const GcEnvelopeVector& vector : vectors) {
    levels.push_back(levelOf(vector.value));
    seconds.push_back(std::max(0, vector.timeMs) / 1000.0 / oscillator.rate);
  }
  std::size_t peak = 0;
  for (std::size_t i = 1; i < levels.size(); ++i) {
    if (levels[i] > levels[peak]) peak = i;
  }
  double attackSeconds = 0.0;
  for (std::size_t i = 0; i <= peak; ++i) attackSeconds += seconds[i];
  double decaySeconds = 0.0;
  for (std::size_t i = peak + 1; i < levels.size(); ++i) decaySeconds += seconds[i];
  adsr.valid = true;
  adsr.attackSeconds = std::clamp(attackSeconds, 0.0, 30.0);
  adsr.decaySeconds = std::clamp(decaySeconds, 0.0, 30.0);
  adsr.sustainLevel = std::clamp(levels.back(), 0.0, 1.0);
  // The release/decay table: its total time is the release. A table with no vectors falls back to the engine's
  // documented 0.1 s default rather than an instant cut the source never stated.
  double releaseSeconds = 0.0;
  for (const GcEnvelopeVector& vector : oscillator.releaseDecay.vectors) {
    releaseSeconds += std::max(0, vector.timeMs) / 1000.0 / oscillator.rate;
  }
  adsr.releaseSeconds = releaseSeconds > 0.0 ? std::clamp(releaseSeconds, 0.0, 30.0) : 0.1;
  return adsr;
}

struct BaaSection {
  std::string id;
  std::uint32_t start = 0;
  std::uint32_t end = 0;
  std::uint32_t number = 0;
};

// Reads the BAA chunk table. The chunk ids are the measured ones (docs/194 §194.6).
[[nodiscard]] Result<std::vector<BaaSection>> readBaaSections(std::span<const std::uint8_t> bytes) {
  if (bytes.size() < 8 || std::memcmp(bytes.data(), "AA_<", 4) != 0) {
    return {.error = fail(Code::BadSignature, "not a BAA (\"AA_<\" magic missing)", 0)};
  }
  std::vector<BaaSection> sections;
  std::size_t pos = 4;
  while (true) {
    if (!inBounds(bytes, pos, 4)) return {.error = fail(Code::CorruptHeader, "BAA chunk table ends without a footer", pos)};
    const std::string id(reinterpret_cast<const char*>(bytes.data() + pos), 4);
    pos += 4;
    if (id == ">_AA") break;
    BaaSection section;
    section.id = id;
    const auto need = [&](std::size_t count) { return inBounds(bytes, pos, count); };
    if (id == "bst " || id == "bstn" || id == "bsc " || id == "baac") {
      if (!need(8)) return {.error = fail(Code::CorruptHeader, "BAA \"" + id + "\" operands past the file", pos)};
      section.start = readU32(bytes, pos);
      section.end = readU32(bytes, pos + 4);
      pos += 8;
    } else if (id == "ws  ") {
      if (!need(12)) return {.error = fail(Code::CorruptHeader, "BAA \"ws  \" operands past the file", pos)};
      section.number = readU32(bytes, pos);
      section.start = readU32(bytes, pos + 4);
      pos += 12;
    } else if (id == "bnk ") {
      if (!need(8)) return {.error = fail(Code::CorruptHeader, "BAA \"bnk \" operands past the file", pos)};
      section.number = readU32(bytes, pos);
      section.start = readU32(bytes, pos + 4);
      pos += 8;
    } else if (id == "bms ") {
      if (!need(12)) return {.error = fail(Code::CorruptHeader, "BAA \"bms \" operands past the file", pos)};
      section.number = readU32(bytes, pos) & 0xFFFFu;
      section.start = readU32(bytes, pos + 4);
      section.end = readU32(bytes, pos + 8);
      pos += 12;
    } else if (id == "bfca" || id == "bsft") {
      if (!need(4)) return {.error = fail(Code::CorruptHeader, "BAA \"" + id + "\" operands past the file", pos)};
      section.start = readU32(bytes, pos);
      pos += 4;
    } else {
      return {.error = fail(Code::CorruptHeader, "unknown BAA chunk id \"" + id + "\"", pos - 4)};
    }
    if (section.start >= bytes.size()) {
      return {.error = fail(Code::CorruptHeader, "BAA \"" + id + "\" start offset is outside the file", pos)};
    }
    if (section.end != 0 && (section.end > bytes.size() || section.end < section.start)) {
      return {.error = fail(Code::CorruptHeader, "BAA \"" + id + "\" range is invalid", pos)};
    }
    sections.push_back(std::move(section));
  }
  return {.value = std::move(sections)};
}

// WSYS: waves and the archive name they belong to. The wave ids come from the parallel C-DF table.
[[nodiscard]] Result<std::vector<GcWave>> readWaveSystem(std::span<const std::uint8_t> bytes, std::uint32_t base,
                                                         int waveBankId, std::vector<std::string>& archives) {
  if (!inBounds(bytes, base, 0x18) || std::memcmp(bytes.data() + base, "WSYS", 4) != 0) {
    return {.error = fail(Code::CorruptHeader, "wave system has no WSYS header", base)};
  }
  // THE WAVE BANK ID COMES FROM THE `ws ` CHUNK, not this header: TP's header word at +8 is always 0 while the
  // two wave banks are 0 (sound effects) and 1 (music samples). Verified against the dusklight JAudio docs.
  const int wsysId = waveBankId;
  const std::uint32_t winf = readU32(bytes, base + 0x10);
  const std::uint32_t wbct = readU32(bytes, base + 0x14);
  if (!inBounds(bytes, base + static_cast<std::uint64_t>(winf), 8) ||
      !inBounds(bytes, base + static_cast<std::uint64_t>(wbct), 0x0C)) {
    return {.error = fail(Code::CorruptHeader, "wave system WINF/WBCT offsets are outside the file", base)};
  }
  const std::uint32_t winfCount = readU32(bytes, base + winf + 4);
  const std::uint32_t wbctCount = readU32(bytes, base + wbct + 8);
  if (winfCount > kMaxWaves || wbctCount > kMaxWaves || winfCount != wbctCount) {
    return {.error = fail(Code::CorruptHeader, "wave system group counts disagree or are implausible", base)};
  }
  if (!inBounds(bytes, base + static_cast<std::uint64_t>(winf) + 8, static_cast<std::uint64_t>(winfCount) * 4) ||
      !inBounds(bytes, base + static_cast<std::uint64_t>(wbct) + 0x0C, static_cast<std::uint64_t>(wbctCount) * 4)) {
    return {.error = fail(Code::CorruptHeader, "wave system group tables are outside the file", base)};
  }
  std::vector<GcWave> waves;
  for (std::uint32_t group = 0; group < winfCount; ++group) {
    const std::uint32_t groupOffset = base + readU32(bytes, base + winf + 8 + group * 4);
    if (!inBounds(bytes, groupOffset, 0x74)) return {.error = fail(Code::CorruptHeader, "wave group is outside the file", groupOffset)};
    const std::string archive = readName(bytes, groupOffset, 0x70);
    if (std::find(archives.begin(), archives.end(), archive) == archives.end()) archives.push_back(archive);
    const std::uint32_t waveCount = readU32(bytes, groupOffset + 0x70);
    if (waveCount > kMaxWaves) return {.error = fail(Code::CorruptHeader, "wave group count is implausible", groupOffset + 0x70)};
    if (!inBounds(bytes, groupOffset + 0x74, static_cast<std::uint64_t>(waveCount) * 4)) {
      return {.error = fail(Code::CorruptHeader, "wave group table is outside the file", groupOffset + 0x74)};
    }
    // The parallel C-DF table: entry i is the game's (awId, waveId) for wave i of the group.
    std::vector<std::pair<int, int>> ids;
    const std::uint32_t scene = base + readU32(bytes, base + wbct + 0x0C + group * 4);
    if (inBounds(bytes, scene, 0x18) && std::memcmp(bytes.data() + scene, "SCNE", 4) == 0) {
      const std::uint32_t cdf = base + readU32(bytes, scene + 0x0C);
      if (inBounds(bytes, cdf, 8) && std::memcmp(bytes.data() + cdf, "C-DF", 4) == 0) {
        const std::uint32_t idCount = readU32(bytes, cdf + 4);
        if (idCount <= kMaxWaves && inBounds(bytes, cdf + 8, static_cast<std::uint64_t>(idCount) * 4)) {
          for (std::uint32_t i = 0; i < idCount; ++i) {
            const std::uint32_t entry = base + readU32(bytes, cdf + 8 + i * 4);
            if (!inBounds(bytes, entry, 4)) break;
            ids.emplace_back(readS16(bytes, entry), readS16(bytes, entry + 2));
          }
        }
      }
    }
    for (std::uint32_t index = 0; index < waveCount; ++index) {
      const std::uint32_t waveOffset = base + readU32(bytes, groupOffset + 0x74 + index * 4);
      if (!inBounds(bytes, waveOffset, 0x20)) return {.error = fail(Code::CorruptHeader, "wave entry is outside the file", waveOffset)};
      GcWave wave;
      wave.archive = archive;
      wave.wsysId = wsysId;
      wave.waveIndex = static_cast<int>(index);
      wave.waveId = index < ids.size() ? ids[index].second : -1;
      wave.format = bytes[waveOffset + 1];
      wave.baseKey = bytes[waveOffset + 2];
      wave.sampleRate = readF32(bytes, waveOffset + 4);
      wave.start = readU32(bytes, waveOffset + 8);
      wave.length = readU32(bytes, waveOffset + 12);
      wave.loops = readU32(bytes, waveOffset + 16) == 0xFFFFFFFFu;
      wave.loopStart = readU32(bytes, waveOffset + 20);
      wave.loopEnd = readU32(bytes, waveOffset + 24);
      wave.sampleCount = readU32(bytes, waveOffset + 28);
      // THE WAVE'S OWN PREDICTOR TABLE sits at `start - 0x20` (JAS `AdpcmInfo`: 16 coefficient pairs, then gain and
      // the initial predictor scale). It is used only when it looks like a table rather than the tail of another
      // wave's data: every coefficient within +/-8192, and at least one pair with a non-zero second element.
      if (wave.start >= 0x20 && inBounds(bytes, wave.start - 0x20, 0x20)) {
        std::array<std::int16_t, 32> candidate{};
        bool plausible = false;
        for (int i = 0; i < 16; ++i) {
          const std::int16_t c0 = readS16(bytes, wave.start - 0x20 + static_cast<std::uint32_t>(i) * 4);
          const std::int16_t c1 = readS16(bytes, wave.start - 0x20 + static_cast<std::uint32_t>(i) * 4 + 2);
          candidate[static_cast<std::size_t>(i) * 2] = c0;
          candidate[static_cast<std::size_t>(i) * 2 + 1] = c1;
          if (c0 < -8192 || c0 > 8192 || c1 < -8192 || c1 > 8192) plausible = false;
          if (c1 != 0) plausible = true;
        }
        if (plausible && candidate != std::array<std::int16_t, 32>{}) {
          wave.coefficients = candidate;
          wave.hasCoefficients = true;
        }
      }
      waves.push_back(std::move(wave));
    }
  }
  return {.value = std::move(waves)};
}

// Reads an instrument's key regions in the v1 layout (pointers) or the v2 layout (inline).
template <class VelocityReader>
[[nodiscard]] Result<std::vector<GcKeyRegion>> readKeyRegionsV1(std::span<const std::uint8_t> bytes,
                                                               std::uint32_t base,
                                                               std::uint32_t firstPointerAt,
                                                               std::uint32_t keyRegionCount) {
  if (keyRegionCount > kMaxKeyRegions) return {.error = fail(Code::CorruptHeader, "key-region count is implausible", firstPointerAt)};
  if (!inBounds(bytes, firstPointerAt, static_cast<std::uint64_t>(keyRegionCount) * 4)) {
    return {.error = fail(Code::CorruptHeader, "key-region pointer table is outside the file", firstPointerAt)};
  }
  std::vector<GcKeyRegion> regions;
  for (std::uint32_t i = 0; i < keyRegionCount; ++i) {
    const std::uint32_t regionAt = base + readU32(bytes, firstPointerAt + i * 4);
    if (!inBounds(bytes, regionAt, 8)) return {.error = fail(Code::CorruptHeader, "key region is outside the file", regionAt)};
    GcKeyRegion region;
    region.baseKey = bytes[regionAt];
    const std::uint32_t velCount = readU32(bytes, regionAt + 4);
    if (velCount > kMaxVelRegions || !inBounds(bytes, regionAt + 8, static_cast<std::uint64_t>(velCount) * 4)) {
      return {.error = fail(Code::CorruptHeader, "velocity-region pointer table is outside the file", regionAt + 4)};
    }
    for (std::uint32_t v = 0; v < velCount; ++v) {
      const std::uint32_t velAt = base + readU32(bytes, regionAt + 8 + v * 4);
      if (!inBounds(bytes, velAt, 16)) return {.error = fail(Code::CorruptHeader, "velocity region is outside the file", velAt)};
      GcVelocityRegion velocity;
      velocity.baseVelocity = bytes[velAt];
      velocity.wsysId = readS16(bytes, velAt + 4);
      velocity.waveId = readS16(bytes, velAt + 6);
      velocity.volume = readF32(bytes, velAt + 8);
      velocity.pitch = readF32(bytes, velAt + 12);
      region.velocities.push_back(std::move(velocity));
    }
    regions.push_back(std::move(region));
  }
  return {.value = std::move(regions)};
}

// Reads inline velocity regions (v2): baseVel u8 + 3, wsysId s16, waveId s16, volume f32, pitch f32.
[[nodiscard]] Result<std::vector<GcVelocityRegion>> readVelocityRegionsInline(std::span<const std::uint8_t> bytes,
                                                                              std::size_t& pos,
                                                                              std::uint32_t count) {
  if (count > kMaxVelRegions) return {.error = fail(Code::CorruptHeader, "velocity-region count is implausible", pos)};
  if (!inBounds(bytes, pos, static_cast<std::uint64_t>(count) * 16)) {
    return {.error = fail(Code::CorruptHeader, "inline velocity regions are outside the file", pos)};
  }
  std::vector<GcVelocityRegion> regions;
  for (std::uint32_t i = 0; i < count; ++i) {
    GcVelocityRegion velocity;
    velocity.baseVelocity = bytes[pos];
    velocity.wsysId = readS16(bytes, pos + 4);
    velocity.waveId = readS16(bytes, pos + 6);
    velocity.volume = readF32(bytes, pos + 8);
    velocity.pitch = readF32(bytes, pos + 12);
    regions.push_back(std::move(velocity));
    pos += 16;
  }
  return {.value = std::move(regions)};
}

// IBNK v1: "BANK" + 0xF0 instrument pointers; INST records with pointer-based key/velocity regions;
// PER2 percussion records. Returns the bank's instruments.
[[nodiscard]] Result<GcBank> readBankV1(std::span<const std::uint8_t> bytes, std::uint32_t base,
                                        std::uint32_t bankId, int waveBankId) {
  GcBank bank;
  bank.id = static_cast<int>(bankId);
  bank.waveBankId = waveBankId;
  bank.layout = "v1";
  const std::uint32_t bankAt = base + 0x20;
  if (!inBounds(bytes, bankAt, 4 + 0xF0 * 4) || std::memcmp(bytes.data() + bankAt, "BANK", 4) != 0) {
    return {.error = fail(Code::CorruptHeader, "IBNK v1 has no BANK chunk at +0x20", bankAt)};
  }
  for (std::uint32_t program = 0; program < 0xF0; ++program) {
    const std::uint32_t pointer = readU32(bytes, bankAt + 4 + program * 4);
    if (pointer == 0) continue;
    const std::uint32_t at = base + pointer;
    if (!inBounds(bytes, at, 4)) return {.error = fail(Code::CorruptHeader, "instrument pointer is outside the file", at)};
    GcInstrument instrument;
    instrument.program = static_cast<int>(program);
    if (std::memcmp(bytes.data() + at, "INST", 4) == 0) {
      if (!inBounds(bytes, at, 0x30)) return {.error = fail(Code::CorruptHeader, "INST record is truncated", at)};
      instrument.pitch = readF32(bytes, at + 8);
      instrument.volume = readF32(bytes, at + 0x0C);
      // THE v1 OSCILLATORS (docs/194 §194.11): two optional pointers at +0x10/+0x14, each to a 0x1C-byte
      // oscillator record whose envelope offsets are relative to the IBNK base (libJAudio's v1 loader).
      const std::uint32_t bankEnd = 0xFFFFFFFFu;  // the offsets are bounded by the file, checked by readEnvelope
      for (const std::uint32_t pointerAt : {at + 0x10, at + 0x14}) {
        const std::uint32_t oscillatorOffset = readU32(bytes, pointerAt);
        if (oscillatorOffset == 0) continue;
        GcOscillator oscillator;
        // A v1 INST's two oscillator pointers are optional and are not present in every corpus; a record that does
        // not validate is skipped (the instrument keeps the engine default) rather than failing the whole bank.
        if (!readOscillatorInternal(bytes, base + oscillatorOffset, base, /*v2=*/false, /*zeroBased=*/false, bankEnd, oscillator)) continue;
        instrument.oscillators.push_back(std::move(oscillator));
      }
      for (const GcOscillator& oscillator : instrument.oscillators) {
        if (oscillator.target != GcOscillatorTarget::Volume) continue;
        instrument.envelope = fitEnvelope(oscillator);
        if (instrument.envelope.valid) break;
      }
      const std::uint32_t keyCount = readU32(bytes, at + 0x28);
      auto regions = readKeyRegionsV1<GcVelocityRegion>(bytes, base, at + 0x2C, keyCount);
      if (!regions.ok()) return {.error = regions.error};
      instrument.keyRegions = std::move(regions.value);
      bank.instruments.push_back(std::move(instrument));
    } else if (std::memcmp(bytes.data() + at, "PER2", 4) == 0) {
      instrument.percussion = true;
      // The percussion key map (100 entries) is a later increment; count the instrument only.
      bank.instruments.push_back(std::move(instrument));
    }
  }
  return {.value = std::move(bank)};
}

// IBNK v2 (Twilight Princess): a chunk table whose LIST chunk points at Inst/Perc instrument records.
[[nodiscard]] Result<GcBank> readBankV2(std::span<const std::uint8_t> bytes, std::uint32_t base,
                                        std::uint32_t bankId, int waveBankId) {
  GcBank bank;
  bank.id = static_cast<int>(bankId);
  bank.waveBankId = waveBankId;
  bank.layout = "v2";
  if (!inBounds(bytes, base, 12) || std::memcmp(bytes.data() + base, "IBNK", 4) != 0) {
    return {.error = fail(Code::CorruptHeader, "IBNK v2 has no IBNK header", base)};
  }
  const std::uint32_t size = readU32(bytes, base + 4);
  const std::uint32_t end = base + size + 8;
  const auto findChunk = [&](const char* id, std::uint32_t& out) -> bool {
    std::uint32_t pos = base + 0x10;
    while (pos + 4 <= std::min<std::uint32_t>(end, static_cast<std::uint32_t>(bytes.size()))) {
      if (std::memcmp(bytes.data() + pos, id, 4) == 0) {
        out = pos;
        return true;
      }
      pos += 4;
    }
    return false;
  };
  std::uint32_t listAt = 0;
  bool hasOscillators = false;
  std::uint32_t osctAt = 0;
  std::uint32_t envtAt = 0;
  if (findChunk("OSCT", osctAt)) hasOscillators = true;
  const bool hasEnvelopes = findChunk("ENVT", envtAt) && hasOscillators;
  // THE BANK'S OSCILLATOR TABLE (the JAS "Osci" records the instrument list indexes). libJAudio loads the ENVT
  // chunk first because an oscillator's two vector offsets are measured from ENVT + 8.
  std::vector<GcOscillator> bankOscillators;
  if (hasOscillators) {
    if (!inBounds(bytes, osctAt, 0x0C)) {
      return {.error = fail(Code::CorruptHeader, "IBNK v2 OSCT chunk is truncated", osctAt)};
    }
    const std::uint32_t oscillatorCount = readU32(bytes, osctAt + 8);
    if (oscillatorCount > kMaxInstruments || !inBounds(bytes, osctAt + 0x0C, oscillatorCount * 0x1C)) {
      return {.error = fail(Code::CorruptHeader, "IBNK v2 oscillator count is implausible", osctAt + 8)};
    }
    const std::uint32_t envelopeBase = hasEnvelopes ? envtAt + 8 : 0;
    for (std::uint32_t i = 0; i < oscillatorCount; ++i) {
      GcOscillator oscillator;
      const std::uint32_t at = osctAt + 0x0C + i * 0x1C;
      if (!hasEnvelopes ||
          !readOscillatorInternal(bytes, at, envelopeBase, /*v2=*/true, /*zeroBased=*/true, end - base,
                                oscillator)) {
        return {.error = fail(Code::CorruptHeader, "IBNK v2 oscillator record is invalid", at)};
      }
      bankOscillators.push_back(std::move(oscillator));
    }
  }
  if (findChunk("LIST", listAt)) {
    if (!inBounds(bytes, listAt, 0x0C)) return {.error = fail(Code::CorruptHeader, "IBNK v2 LIST chunk is truncated", listAt)};
    const std::uint32_t count = readU32(bytes, listAt + 8);
    if (count > kMaxInstruments || !inBounds(bytes, listAt + 0x0C, static_cast<std::uint64_t>(count) * 4)) {
      return {.error = fail(Code::CorruptHeader, "IBNK v2 instrument count is implausible", listAt + 8)};
    }
    for (std::uint32_t program = 0; program < count; ++program) {
      const std::uint32_t pointer = readU32(bytes, listAt + 0x0C + program * 4);
      if (pointer == 0) continue;
      const std::uint32_t at = base + pointer;
      if (!inBounds(bytes, at, 8)) return {.error = fail(Code::CorruptHeader, "IBNK v2 instrument pointer is outside the file", at)};
      GcInstrument instrument;
      instrument.program = static_cast<int>(program);
      if (std::memcmp(bytes.data() + at, "Inst", 4) == 0) {
        std::size_t pos = at + 4;
        const std::uint32_t oscillatorCount = readU32(bytes, pos);
        if (oscillatorCount > kMaxInstruments || !inBounds(bytes, pos + 4, static_cast<std::uint64_t>(oscillatorCount) * 4)) {
          return {.error = fail(Code::CorruptHeader, "IBNK v2 oscillator list is outside the file", pos)};
        }
        // THE INSTRUMENT'S OSCILLATORS (docs/194 §194.11): indices into the bank's OSCT table. The volume
        // oscillator's envelope becomes the hub ADSR lane; a pitch/pan/FX oscillator is carried and reported, not
        // guessed into the mix.
        for (std::uint32_t o = 0; o < oscillatorCount; ++o) {
          const std::uint32_t oscillatorIndex = readU32(bytes, pos + 4 + o * 4);
          if (oscillatorIndex >= bankOscillators.size()) {
            return {.error = fail(Code::CorruptHeader, "IBNK v2 oscillator index is outside the OSCT table",
                                  pos + 4 + o * 4)};
          }
          instrument.oscillators.push_back(bankOscillators[oscillatorIndex]);
        }
        for (const GcOscillator& oscillator : instrument.oscillators) {
          if (oscillator.target != GcOscillatorTarget::Volume) continue;
          instrument.envelope = fitEnvelope(oscillator);
          if (instrument.envelope.valid) break;
        }
        pos += 4 + static_cast<std::size_t>(oscillatorCount) * 4;
        if (!inBounds(bytes, pos, 4)) return {.error = fail(Code::CorruptHeader, "IBNK v2 instrument is truncated", pos)};
        const std::uint32_t extraCount = readU32(bytes, pos);
        if (!inBounds(bytes, pos + 4, static_cast<std::uint64_t>(extraCount) * 4)) {
          return {.error = fail(Code::CorruptHeader, "IBNK v2 unknown word array is outside the file", pos)};
        }
        pos += 4 + static_cast<std::size_t>(extraCount) * 4;
        if (!inBounds(bytes, pos, 4)) return {.error = fail(Code::CorruptHeader, "IBNK v2 instrument is truncated", pos)};
        const std::uint32_t keyCount = readU32(bytes, pos);
        pos += 4;
        if (keyCount > kMaxKeyRegions) return {.error = fail(Code::CorruptHeader, "IBNK v2 key-region count is implausible", pos - 4)};
        for (std::uint32_t k = 0; k < keyCount; ++k) {
          if (!inBounds(bytes, pos, 8)) return {.error = fail(Code::CorruptHeader, "IBNK v2 key region is truncated", pos)};
          GcKeyRegion region;
          region.baseKey = bytes[pos];
          const std::uint32_t velCount = readU32(bytes, pos + 4);
          pos += 8;
          auto velocities = readVelocityRegionsInline(bytes, pos, velCount);
          if (!velocities.ok()) return {.error = velocities.error};
          region.velocities = std::move(velocities.value);
          instrument.keyRegions.push_back(std::move(region));
        }
        if (!inBounds(bytes, pos, 8)) return {.error = fail(Code::CorruptHeader, "IBNK v2 instrument tail is truncated", pos)};
        instrument.volume = readF32(bytes, pos);
        instrument.pitch = readF32(bytes, pos + 4);
        bank.instruments.push_back(std::move(instrument));
      } else if (std::memcmp(bytes.data() + at, "Perc", 4) == 0) {
        instrument.percussion = true;
        // THE v2 PERCUSSION KEY TABLE (measured 2026-11-14 on TP bank 11): "Perc" + u32 keyCount + keyCount
        // u32 offsets (relative to the IBNK base, 0 = no entry), each pointing at a 0x28-byte "Pmap" record.
        // The Pmap's +0x1C word packs (waveSystemId << 8 | waveId); +0x4 is its volume scalar. Without this
        // table the drum kits vanished from the hub and every drum note played the engine's default sample.
        if (inBounds(bytes, at + 8, 4)) {
          const std::uint32_t keyCount = readU32(bytes, at + 4);
          if (keyCount <= 128 && inBounds(bytes, at + 8, static_cast<std::uint64_t>(keyCount) * 4)) {
            for (std::uint32_t key = 0; key < keyCount; ++key) {
              const std::uint32_t mapPointer = readU32(bytes, at + 8 + key * 4);
              if (mapPointer == 0) continue;
              const std::uint32_t pmap = base + mapPointer;
              if (!inBounds(bytes, pmap, 0x28) || std::memcmp(bytes.data() + pmap, "Pmap", 4) != 0) continue;
              const std::uint32_t packed = readU32(bytes, pmap + 0x1C);
              GcPercussionKey entry;
              entry.key = static_cast<int>(key);
              // JASDrumSet::TPerc::mWaveId is a u16 copied from the Pmap at +0x1C's LOW HALF (decompiled
              // JASBNKParser::Ver1); it is NOT an 8-bit wave index. The high half is not the wave system.
              entry.waveSystemId = 0;
              entry.waveId = static_cast<int>(packed & 0xFFFFu);
              const float volume = readF32(bytes, pmap + 4);
              entry.volume = std::isfinite(volume) ? std::clamp(static_cast<double>(volume), 0.0, 4.0) : 1.0;
              // THE PITCH MULTIPLIER (measured 2026-11-14 over all 3,859 TP Pmap records): a frequency ratio at
              // +0x08, typically 1.0 but 0.3536/0.7937/1.4983/1.6021 on 125 entries - an octave-and-a-fifth down,
              // four semitones down, seven up, and a minor sixth up. JAS plays the drum sample at that ratio; the
              // engine applies it to the step (HubRegion::pitchRatio) after the drum key has selected the wave.
              const float pitch = readF32(bytes, pmap + 8);
              entry.pitch = std::isfinite(pitch) ? std::clamp(static_cast<double>(pitch), 0.1, 8.0) : 1.0;
              // THE KEY'S PAN at +0x0C (the fork's JaiSeqScanner names it; measured over TP's corpus: 0..127 with
              // 64 the centre on 3,755 of 3,859 records).
              entry.pan = std::clamp((static_cast<double>(bytes[pmap + 0x0C]) - 64.0) / 64.0, -1.0, 1.0);
              if (entry.waveId != 0) instrument.drumKeys.push_back(entry);
            }
          }
        }
        bank.instruments.push_back(std::move(instrument));
      }
    }
  }
  return {.value = std::move(bank)};
}

}  // namespace

// THE PUBLIC RECORD READER (the JAI v1 bank reader needs the same oscillator for its instruments' envelopes).
bool readGcOscillator(std::span<const std::uint8_t> bytes, std::uint32_t offset, std::uint32_t environmentBase,
                      bool v2, bool zeroBasedTargets, std::uint32_t bankEnd, GcOscillator& oscillator) {
  return readOscillatorInternal(bytes, offset, environmentBase, v2, zeroBasedTargets, bankEnd, oscillator);
}

GcAdsr fitVolumeEnvelope(const GcOscillator& oscillator) noexcept { return fitEnvelope(oscillator); }

bool oscillatorIsUnity(const GcOscillator& oscillator) noexcept {
  // A TOLERANCE, because the files store a near-zero vertex as a denormal: TP's pitch oscillators read
  // vertex = 5.88e-39, which is 0 for every musical purpose and must not be called modulation.
  if (std::abs(oscillator.width - 1.0) > 1e-6 || std::abs(oscillator.vertex) > 1e-6) return false;
  for (const GcEnvelopeVector& vector : oscillator.attackSustain.vectors) {
    if (vector.value != 32767) return false;
  }
  for (const GcEnvelopeVector& vector : oscillator.releaseDecay.vectors) {
    if (vector.value != 0) return false;
  }
  // An oscillator with NO vectors states no envelope at all; treat it as not-unity so it keeps the named report
  // instead of being silently called harmless.
  return !oscillator.attackSustain.vectors.empty() || !oscillator.releaseDecay.vectors.empty();
}

namespace {
Result<std::vector<std::int16_t>> decodeAdpcm4With(std::span<const std::uint8_t> frames,
                                                  const std::int16_t (*coefficients)[2]) {
  if (frames.size() % 9 != 0) {
    return {.error = {.code = Code::CorruptHeader,
                      .detail = "GC ADPCM4 data is not a whole number of 9-byte frames",
                      .offset = frames.size() - frames.size() % 9}};
  }
  std::vector<std::int16_t> pcm;
  pcm.reserve(frames.size() / 9 * 16);
  std::int32_t history1 = 0;
  std::int32_t history2 = 0;
  for (std::size_t frame = 0; frame < frames.size(); frame += 9) {
    const std::uint8_t header = frames[frame];
    const std::int32_t scale = 1 << ((header >> 4) & 0x0Fu);
    const std::int16_t coefficient0 = coefficients[header & 0x0Fu][0];
    const std::int16_t coefficient1 = coefficients[header & 0x0Fu][1];
    for (std::size_t byte = 1; byte < 9; ++byte) {
      for (int half = 0; half < 2; ++half) {
        const std::uint8_t nibble = half == 0 ? static_cast<std::uint8_t>(frames[frame + byte] >> 4)
                                              : static_cast<std::uint8_t>(frames[frame + byte] & 0x0Fu);
        const std::int32_t sample = nibble >= 8 ? static_cast<std::int32_t>(nibble) - 16 : nibble;
        const std::int32_t value = ((sample * scale) << 11) + coefficient0 * history1 + coefficient1 * history2;
        std::int32_t decoded = value >> 11;
        decoded = std::clamp(decoded, -32768, 32767);
        pcm.push_back(static_cast<std::int16_t>(decoded));
        history2 = history1;
        history1 = decoded;
      }
    }
  }
  return {.value = std::move(pcm)};
}
}  // namespace

Result<std::vector<std::int16_t>> decodeAdpcm4(std::span<const std::uint8_t> frames) {
  return decodeAdpcm4With(frames, kCoefficients);
}

Result<std::vector<std::int16_t>> decodeWave(const GcWave& wave, std::span<const std::uint8_t> archiveBytes) {
  if (wave.format != kFormatGcAdpcm4) {
    return {.error = {.code = Code::UnsupportedValue,
                      .detail = "wave format " + std::to_string(wave.format) + " is not GC ADPCM4",
                      .offset = 0}};
  }
  if (!inBounds(archiveBytes, wave.start, wave.length)) {
    return {.error = {.code = Code::CorruptHeader,
                      .detail = "wave range is outside the .aw archive (" + wave.archive + ")",
                      .offset = wave.start}};
  }
  if (wave.hasCoefficients) {
    static_assert(sizeof(std::int16_t[32]) == sizeof(std::int16_t[16][2]));
    const auto* table = reinterpret_cast<const std::int16_t(*)[2]>(wave.coefficients.data());
    return decodeAdpcm4With(archiveBytes.subspan(wave.start, wave.length), table);
  }
  return decodeAdpcm4With(archiveBytes.subspan(wave.start, wave.length), kCoefficients);
}

const GcWave* resolveWave(const GcAudioArchive& archive, int wsysId, int waveId) {
  for (const GcWave& wave : archive.waves) {
    if (wave.wsysId == wsysId && wave.waveId == waveId) return &wave;
  }
  for (const GcWave& wave : archive.waves) {
    if (wave.wsysId == wsysId && wave.waveIndex == waveId) return &wave;
  }
  return nullptr;
}

Result<GcAudioArchive> parseAudioArchive(std::span<const std::uint8_t> bytes) {
  auto sectionsResult = readBaaSections(bytes);
  if (!sectionsResult.ok()) return {.error = sectionsResult.error};
  GcAudioArchive archive;
  bool hasSoundTable = false;
  bool hasSequenceCollection = false;
  for (const BaaSection& section : sectionsResult.value) {
    if (section.id == "bst " || section.id == "bstn") {
      hasSoundTable = true;
      continue;
    }
    if (section.id == "bsc ") {
      hasSequenceCollection = true;
      continue;
    }
    if (section.id == "ws  ") {
      auto waves = readWaveSystem(bytes, section.start, static_cast<int>(section.number), archive.waveArchives);
      if (!waves.ok()) return {.error = waves.error};
      archive.waves.insert(archive.waves.end(), waves.value.begin(), waves.value.end());
      continue;
    }
    if (section.id == "bnk ") {
      const std::uint32_t bankBase = section.start;
      if (!inBounds(bytes, bankBase, 4) || std::memcmp(bytes.data() + bankBase, "IBNK", 4) != 0) {
        return {.error = fail(Code::CorruptHeader, "bank chunk has no IBNK header", bankBase)};
      }
      const std::uint32_t bankId = readU32(bytes, bankBase + 8);
      if (inBounds(bytes, bankBase + 0x20, 4) && std::memcmp(bytes.data() + bankBase + 0x20, "BANK", 4) == 0) {
        auto bank = readBankV1(bytes, bankBase, bankId, static_cast<int>(section.number));
        if (!bank.ok()) return {.error = bank.error};
        archive.banks.push_back(std::move(bank.value));
      } else {
        auto bank = readBankV2(bytes, bankBase, bankId, static_cast<int>(section.number));
        if (!bank.ok()) return {.error = bank.error};
        archive.banks.push_back(std::move(bank.value));
      }
      continue;
    }
    // "bms ", "bsft", "bfca", "baac": known chunks this increment does not consume.
  }
  if (hasSoundTable) {
    archive.notProjected.push_back("sound-table rows (bst/bstn) are not projected in this increment");
  }
  if (hasSequenceCollection) {
    archive.notProjected.push_back("BSC sound-effect sequences are not projected in this increment");
  }
  // THE OSCILLATOR/ENVELOPE SUMMARY, once over the whole archive (docs/194 §194.11).
  std::size_t volumeOscillators = 0;
  std::size_t otherOscillators = 0;
  std::size_t fittedInstruments = 0;
  for (const GcBank& bank : archive.banks) {
    for (const GcInstrument& instrument : bank.instruments) {
      if (instrument.envelope.valid) ++fittedInstruments;
      for (const GcOscillator& oscillator : instrument.oscillators) {
        if (oscillator.target == GcOscillatorTarget::Volume) {
          ++volumeOscillators;
        } else {
          ++otherOscillators;
        }
      }
    }
  }
  if (fittedInstruments != 0) {
    archive.notProjected.push_back("JAS volume envelope(s) fitted to the hub ADSR lane: " +
                                   std::to_string(fittedInstruments) + " instrument(s), " +
                                   std::to_string(volumeOscillators) +
                                   " volume oscillator(s); the piecewise vector curve is approximated by the "
                                   "four-number lane (docs/194 §194.11)");
  }
  if (otherOscillators != 0) {
    archive.notProjected.push_back("JAS pitch/pan/FX oscillator(s) are carried but not sounded: " +
                                   std::to_string(otherOscillators) +
                                   " oscillator(s); the width/vertex unit for those targets is not measured");
  }
  return {.value = std::move(archive)};
}

}  // namespace akseq::codec::gc
