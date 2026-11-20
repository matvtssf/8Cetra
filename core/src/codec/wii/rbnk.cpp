// Akao Sequencer — Wii JAudio2 sample side: implementation. Contract and measured evidence: rbnk.h.
//
// Every field offset below is BrawlLib's (BrawlLib/SSBB/Types/Audio/RBNK.cs, RWSD.cs, RWAV.cs, Common.cs) and
// is VALIDATED against scratch/mm9/brsar (the extracted MM9 BRSAR bodies) — see rbnk.h for the numbers and the
// oracle evidence.

#include "akseq/codec/wii/rbnk.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>

namespace akseq::codec::wii {
namespace {

constexpr std::uint16_t kBigEndianBom = 0xFEFFu;

[[nodiscard]] bool inRange(std::size_t offset, std::size_t length, std::size_t size) noexcept {
  return offset <= size && length <= size - offset;
}

[[nodiscard]] std::uint16_t be16(std::span<const std::uint8_t> bytes, std::size_t offset) noexcept {
  return static_cast<std::uint16_t>((static_cast<std::uint16_t>(bytes[offset]) << 8) | bytes[offset + 1]);
}

[[nodiscard]] std::uint32_t be32(std::span<const std::uint8_t> bytes, std::size_t offset) noexcept {
  return (static_cast<std::uint32_t>(bytes[offset]) << 24) |
         (static_cast<std::uint32_t>(bytes[offset + 1]) << 16) |
         (static_cast<std::uint32_t>(bytes[offset + 2]) << 8) | static_cast<std::uint32_t>(bytes[offset + 3]);
}

[[nodiscard]] std::int32_t bes32(std::span<const std::uint8_t> bytes, std::size_t offset) noexcept {
  return static_cast<std::int32_t>(be32(bytes, offset));
}

[[nodiscard]] std::int16_t bes16(std::span<const std::uint8_t> bytes, std::size_t offset) noexcept {
  return static_cast<std::int16_t>(be16(bytes, offset));
}

[[nodiscard]] float bef32(std::span<const std::uint8_t> bytes, std::size_t offset) noexcept {
  const std::uint32_t bits = be32(bytes, offset);
  float value = 0.0F;
  std::memcpy(&value, &bits, sizeof(value));
  return value;
}

[[nodiscard]] bool magicIs(std::span<const std::uint8_t> bytes, std::size_t offset, const char* magic) noexcept {
  if (!inRange(offset, 4, bytes.size())) return false;
  return bytes[offset] == static_cast<std::uint8_t>(magic[0]) &&
         bytes[offset + 1] == static_cast<std::uint8_t>(magic[1]) &&
         bytes[offset + 2] == static_cast<std::uint8_t>(magic[2]) &&
         bytes[offset + 3] == static_cast<std::uint8_t>(magic[3]);
}

[[nodiscard]] Error fail(Code code, std::string detail, std::uint64_t offset) {
  return Error{code, std::move(detail), offset};
}

// The JPAR/BRRES "ruint" reference: 8 bytes. refType 0 = an absolute file address, 1 = an offset from the
// LIST that owns the entry (not from the entry itself).
struct Ref {
  std::uint8_t refType = 0;
  std::uint8_t dataType = 0;
  std::uint16_t reserved = 0;
  std::int32_t offset = 0;
};

[[nodiscard]] Ref readRef(std::span<const std::uint8_t> bytes, std::size_t at) noexcept {
  return Ref{bytes[at], bytes[at + 1], be16(bytes, at + 2), bes32(bytes, at + 4)};
}

// Resolve a reference to an absolute file offset.
[[nodiscard]] std::size_t refTarget(const Ref& ref, std::size_t listBase) noexcept {
  if (ref.refType == 0) return static_cast<std::size_t>(static_cast<std::int64_t>(ref.offset) < 0
                                                            ? 0
                                                            : static_cast<std::uint64_t>(ref.offset));
  const std::int64_t target = static_cast<std::int64_t>(listBase) + ref.offset;
  return target < 0 ? 0 : static_cast<std::size_t>(target);
}

// ---------------------------------------------------------------- wave decoding helpers -------------------

// `nibbles` -> samples. PCM: the value already is a sample count. ADPCM: 16 nibbles (2 header + 14 data) carry
// 14 samples, so the whole 16-nibble groups contribute 14 each and a partial group contributes its data
// nibbles (the leading 2 are the block header). Validated by the loop-history check documented in rbnk.h.
[[nodiscard]] std::uint32_t sampleCountFrom(std::uint32_t nibbles, WaveEncoding encoding) noexcept {
  if (encoding != WaveEncoding::Adpcm4) return nibbles;
  const std::uint32_t whole = nibbles / 16u;
  const std::uint32_t rest = nibbles % 16u;
  return whole * 14u + (rest > 2u ? rest - 2u : 0u);
}

// The ADPCM nibble under the measured law: 8-byte block (1 header byte + 7 data bytes = 14 samples),
// header high nibble = predictor pair, low nibble = scale exponent, predictor rounded at 2^11.
constexpr std::size_t kAdpcmBlockBytes = 8;
constexpr std::size_t kAdpcmBlockSamples = 14;
constexpr std::size_t kAdpcmHeaderBytes = 1;
constexpr std::size_t kAdpcmDataBytes = kAdpcmBlockBytes - kAdpcmHeaderBytes;

[[nodiscard]] std::int16_t clamp16(std::int32_t value) noexcept {
  if (value < -32768) return -32768;
  if (value > 32767) return 32767;
  return static_cast<std::int16_t>(value);
}

}  // namespace

std::string_view waveEncodingName(WaveEncoding encoding) noexcept {
  switch (encoding) {
    case WaveEncoding::Pcm8: return "pcm_s8";
    case WaveEncoding::Pcm16: return "pcm_s16";
    case WaveEncoding::Adpcm4: return "adpcm4";
  }
  return "unknown";
}

// ---------------------------------------------------------------- RWAR -------------------------------------

Result<WaveArchive> parseWaveArchive(std::span<const std::uint8_t> bytes, const WaveArchiveOptions& options) {
  if (bytes.size() < 0x20) return {.error = fail(Code::TooSmall, "shorter than a RWAR header", 0)};
  if (!magicIs(bytes, 0, "RWAR")) return {.error = fail(Code::BadSignature, "not a RWAR wave archive", 0)};
  if (be16(bytes, 4) != kBigEndianBom) {
    return {.error = fail(Code::UnsupportedVersion, "not a big-endian RWAR (little-endian files are not measured)", 4)};
  }
  const std::uint16_t version = be16(bytes, 6);
  const std::uint16_t sectionCount = be16(bytes, 0x0E);
  if (version != 0x0100u) {
    return {.error = fail(Code::UnsupportedVersion, "RWAR version 0x" + std::to_string(version) + " is not measured", 6)};
  }
  if (sectionCount != 2 || !inRange(0x10, 16, bytes.size())) {
    return {.error = fail(Code::CorruptHeader, "an RWAR header must name the TABL and wave-data sections", 0x0E)};
  }

  // The two sections are named by four words at 0x10: (TABL offset, TABL size, data offset, data size).
  const std::size_t tableOffset = be32(bytes, 0x10);
  const std::size_t tableSize = be32(bytes, 0x14);
  const std::size_t dataOffset = be32(bytes, 0x18);
  const std::size_t dataSize = be32(bytes, 0x1C);
  if (!inRange(tableOffset, tableSize, bytes.size()) || !inRange(dataOffset, dataSize, bytes.size())) {
    return {.error = fail(Code::CorruptHeader, "an RWAR section leaves the file", 0x10)};
  }
  if (!magicIs(bytes, tableOffset, "TABL")) {
    return {.error = fail(Code::CorruptHeader, "no TABL tag", tableOffset)};
  }
  if (!magicIs(bytes, dataOffset, "DATA")) {
    return {.error = fail(Code::CorruptHeader, "no DATA section after the TABL table", dataOffset)};
  }
  if (tableSize < 12) {
    return {.error = fail(Code::CorruptHeader, "the TABL section is shorter than its header", tableOffset)};
  }
  const std::int32_t waveCount = bes32(bytes, tableOffset + 8);
  if (waveCount < 0) return {.error = fail(Code::CorruptHeader, "negative wave count", tableOffset + 8)};
  if (static_cast<std::uint32_t>(waveCount) > options.maxWaves) {
    return {.error = fail(Code::UnsupportedValue, "wave count " + std::to_string(waveCount) + " exceeds the budget",
                tableOffset + 8)};
  }
  const std::size_t entriesAt = tableOffset + 12;
  if (!inRange(entriesAt, static_cast<std::size_t>(waveCount) * 12, bytes.size())) {
    return {.error = fail(Code::CorruptHeader, "the wave table leaves the file", entriesAt)};
  }

  WaveArchive archive;
  archive.version = version;
  archive.waves.reserve(static_cast<std::size_t>(waveCount));
  for (std::int32_t i = 0; i < waveCount; ++i) {
    const std::size_t entry = entriesAt + static_cast<std::size_t>(i) * 12;
    const std::uint8_t present = bytes[entry];
    const std::size_t waveOffset = dataOffset + be32(bytes, entry + 4);
    const std::size_t waveSize = be32(bytes, entry + 8);
    if (present == 0) {
      archive.notProjected.push_back("wave " + std::to_string(i) + ": slot marked absent");
      continue;
    }
    if (!inRange(waveOffset, waveSize, bytes.size()) || waveSize < 0x20 ||
        !inRange(waveOffset - dataOffset, waveSize, dataSize) || !magicIs(bytes, waveOffset, "RWAV")) {
      archive.notProjected.push_back("wave " + std::to_string(i) + ": no RWAV header at 0x" +
                                     std::to_string(waveOffset));
      continue;
    }
    const std::uint16_t waveVersion = be16(bytes, waveOffset + 6);
    if (waveVersion != 0x0102u) {
      archive.notProjected.push_back("wave " + std::to_string(i) + ": BRWAV version 0x" +
                                     std::to_string(waveVersion) + " is not measured");
      continue;
    }
    const std::uint16_t waveSections = be16(bytes, waveOffset + 0x0E);
    if (waveSections < 2 || !inRange(waveOffset + 0x10, static_cast<std::size_t>(waveSections) * 8, bytes.size())) {
      archive.notProjected.push_back("wave " + std::to_string(i) + ": BRWAV section table leaves the file");
      continue;
    }
    std::size_t infoOffset = 0;
    std::size_t infoSize = 0;
    std::size_t payloadOffset = 0;
    std::size_t payloadBytes = 0;
    bool ok = true;
    for (std::uint16_t s = 0; s < waveSections; ++s) {
      const std::size_t at = waveOffset + 0x10 + static_cast<std::size_t>(s) * 8;
      const std::size_t offset = waveOffset + be32(bytes, at);
      const std::size_t length = be32(bytes, at + 4);
      if (!inRange(offset, length, waveOffset + waveSize)) {
        ok = false;
        break;
      }
      if (magicIs(bytes, offset, "INFO")) {
        infoOffset = offset;
        infoSize = length;
      } else if (magicIs(bytes, offset, "DATA")) {
        // The sample bytes begin right after the 8-byte DATA header (RWAVData.Data in BrawlLib).
        payloadOffset = offset + 8;
        payloadBytes = length >= 8 ? length - 8 : 0;
      }
    }
    if (!ok || infoOffset == 0 || infoSize < 8 + 0x1C) {
      archive.notProjected.push_back("wave " + std::to_string(i) + ": BRWAV INFO/DATA sections are unusable");
      continue;
    }
    if (payloadBytes > options.maxPayloadBytes) {
      return {.error = fail(Code::UnsupportedValue, "wave " + std::to_string(i) + " payload exceeds the budget",
                  payloadOffset)};
    }
    const std::size_t waveInfo = infoOffset + 8;
    Wave wave;
    wave.index = i;
    wave.encoding = static_cast<WaveEncoding>(bytes[waveInfo]);
    if (wave.encoding != WaveEncoding::Pcm8 && wave.encoding != WaveEncoding::Pcm16 &&
        wave.encoding != WaveEncoding::Adpcm4) {
      archive.notProjected.push_back("wave " + std::to_string(i) + ": encoding " +
                                     std::to_string(static_cast<int>(bytes[waveInfo])) + " is not measured");
      continue;
    }
    wave.loops = bytes[waveInfo + 1] != 0;
    wave.channels = bytes[waveInfo + 2];
    wave.sampleRate = (static_cast<std::uint32_t>(bytes[waveInfo + 3]) << 16) | be16(bytes, waveInfo + 4);
    wave.loopStartNibbles = static_cast<std::uint32_t>(bes32(bytes, waveInfo + 0x08));
    wave.nibbles = static_cast<std::uint32_t>(bes32(bytes, waveInfo + 0x0C));
    wave.dataLocation = be32(bytes, waveInfo + 0x14);
    wave.sampleCount = sampleCountFrom(wave.nibbles, wave.encoding);
    wave.loopStart = wave.loops ? sampleCountFrom(wave.loopStartNibbles, wave.encoding) : 0;
    // THE PCM16 LOOP START CARRIES A TWO-SAMPLE BIAS (docs/197 §197.14, measured 2026-11-14). RWAR_006's five
    // looped PCM16 waves store 756/4668/3243/10782/2853, but the wrap is only seamless two samples earlier
    // (754/4666/3241/10780/2851; the jump at the stored point is 15-29x a typical sample step, which is an audible
    // click every loop period - 18 ms for the shortest), and the user's SF2 conversion of the same bank stores
    // exactly those lower values. The stored field includes the PCM16 playback path's two-sample lookahead.
    if (wave.encoding == WaveEncoding::Pcm16 && wave.loops && wave.loopStart >= 2) wave.loopStart -= 2;
    if (wave.loopStart > wave.sampleCount) wave.loopStart = wave.sampleCount;
    wave.loopEnd = wave.loops ? wave.sampleCount : 0;
    wave.payloadOffset = static_cast<std::uint32_t>(payloadOffset);
    wave.payloadBytes = static_cast<std::uint32_t>(payloadBytes);

    if (wave.channels > 0) {
      const std::size_t channelTable = waveInfo + be32(bytes, waveInfo + 0x10);
      if (inRange(channelTable, 4, bytes.size())) {
        const std::size_t channelInfo = waveInfo + be32(bytes, channelTable);
        if (inRange(channelInfo, 0x1C, bytes.size())) {
          for (std::size_t v = 0; v < 4; ++v) {
            wave.channelVolumes[v] = be32(bytes, channelInfo + 8 + v * 4);
          }
          if (wave.encoding == WaveEncoding::Adpcm4) {
            const std::int32_t adpcmDelta = bes32(bytes, channelInfo + 4);
            const std::int64_t adpcmAt = static_cast<std::int64_t>(waveInfo) + adpcmDelta;
            if (adpcmAt >= 0 && inRange(static_cast<std::size_t>(adpcmAt), 0x30, bytes.size())) {
              const std::size_t ad = static_cast<std::size_t>(adpcmAt);
              for (std::size_t k = 0; k < 16; ++k) wave.coefficients[k] = bes16(bytes, ad + k * 2);
              wave.adpcmGain = be16(bytes, ad + 0x20);
              wave.adpcmStartState = be16(bytes, ad + 0x22);
              wave.adpcmStartYn1 = bes16(bytes, ad + 0x24);
              wave.adpcmStartYn2 = bes16(bytes, ad + 0x26);
              wave.adpcmLoopState = be16(bytes, ad + 0x28);
              wave.adpcmLoopYn1 = bes16(bytes, ad + 0x2A);
              wave.adpcmLoopYn2 = bes16(bytes, ad + 0x2C);
            } else {
              archive.notProjected.push_back("wave " + std::to_string(i) + ": ADPCM info offset leaves the file");
            }
          }
        }
      }
    }
    archive.waves.push_back(std::move(wave));
  }
  if (archive.waves.empty()) {
    return {.error = fail(Code::CorruptHeader, "the archive holds no decodable wave", 0)};
  }
  return {.value = std::move(archive)};
}

// ---------------------------------------------------------------- wave decoding ---------------------------

Result<WavePcm> decodeWave(std::span<const std::uint8_t> bytes, const Wave& wave) {
  if (wave.channels > 1) {
    return {.error = fail(Code::UnsupportedValue,
                "wave " + std::to_string(wave.index) + " has " + std::to_string(wave.channels) +
                    " channels; this decoder is mono (the corpus is mono)",
                wave.payloadOffset)};
  }
  if (!inRange(wave.payloadOffset, wave.payloadBytes, bytes.size())) {
    return {.error = fail(Code::CorruptHeader, "the wave's payload leaves the file", wave.payloadOffset)};
  }
  const std::span<const std::uint8_t> payload = bytes.subspan(wave.payloadOffset, wave.payloadBytes);
  WavePcm out;
  out.samples.resize(wave.sampleCount);
  out.loops = wave.loops;
  out.loopStart = wave.loopStart;
  out.loopEnd = wave.loopEnd;

  switch (wave.encoding) {
    case WaveEncoding::Pcm8: {
      if (payload.size() < wave.sampleCount) {
        return {.error = fail(Code::CorruptHeader, "the PCM8 payload is shorter than the sample count",
                    wave.payloadOffset)};
      }
      for (std::size_t i = 0; i < out.samples.size(); ++i) {
        const std::int32_t value = static_cast<std::int32_t>(static_cast<std::int8_t>(payload[i]));
        out.samples[i] = static_cast<std::int16_t>(value * 256);
      }
      break;
    }
    case WaveEncoding::Pcm16: {
      const std::size_t needed = out.samples.size() * 2;
      if (payload.size() < needed) {
        return {.error = fail(Code::CorruptHeader, "the PCM16 payload is shorter than the sample count",
                    wave.payloadOffset)};
      }
      for (std::size_t i = 0; i < out.samples.size(); ++i) out.samples[i] = bes16(payload, i * 2);
      break;
    }
    case WaveEncoding::Adpcm4: {
      const std::size_t blocks = (out.samples.size() + kAdpcmBlockSamples - 1) / kAdpcmBlockSamples;
      if (blocks * kAdpcmBlockBytes > payload.size()) {
        return {.error = fail(Code::CorruptHeader,
                    "the ADPCM payload holds " + std::to_string(payload.size()) + " byte(s), short of the " +
                        std::to_string(blocks * kAdpcmBlockBytes) + " its sample count needs",
                    wave.payloadOffset)};
      }
      std::int32_t yn1 = wave.adpcmStartYn1;
      std::int32_t yn2 = wave.adpcmStartYn2;
      std::size_t written = 0;
      for (std::size_t block = 0; block < blocks; ++block) {
        const std::uint8_t header = payload[block * kAdpcmBlockBytes];
        const std::size_t pair = static_cast<std::size_t>(header >> 4);
        if (pair >= wave.coefficients.size() / 2) {
          return {.error = fail(Code::UnsupportedValue,
                      "ADPCM block " + std::to_string(block) + " names predictor pair " +
                          std::to_string(pair) + ", outside the wave's " +
                          std::to_string(wave.coefficients.size() / 2) + " pairs",
                      wave.payloadOffset + block * kAdpcmBlockBytes)};
        }
        const std::int32_t c1 = wave.coefficients[pair * 2];
        const std::int32_t c2 = wave.coefficients[pair * 2 + 1];
        const std::int32_t scale = static_cast<std::int32_t>(1u) << (header & 0x0F);
        const std::uint8_t* data = payload.data() + block * kAdpcmBlockBytes + kAdpcmHeaderBytes;
        for (std::size_t k = 0; k < kAdpcmDataBytes; ++k) {
          const std::uint8_t byte = data[k];
          for (int half = 0; half < 2; ++half) {
            if (written >= out.samples.size()) break;
            const std::int32_t nibble = half == 0 ? (byte >> 4) : (byte & 0x0F);
            const std::int32_t delta = nibble >= 8 ? nibble - 16 : nibble;
            const std::int32_t predicted = (c1 * yn1 + c2 * yn2 + 1024) >> 11;
            const std::int32_t sample = clamp16(delta * scale + predicted);
            out.samples[written++] = static_cast<std::int16_t>(sample);
            yn2 = yn1;
            yn1 = sample;
          }
        }
      }
      break;
    }
    default: return {.error = fail(Code::UnsupportedValue, "unmeasured wave encoding", wave.payloadOffset)};
  }

  std::int32_t peak = 0;
  double sumSquares = 0.0;
  for (const std::int16_t sample : out.samples) {
    const std::int32_t magnitude = sample < 0 ? -static_cast<std::int32_t>(sample) : sample;
    if (magnitude > peak) peak = magnitude;
    sumSquares += static_cast<double>(sample) * static_cast<double>(sample);
  }
  out.peak = static_cast<std::int16_t>(peak > 32767 ? 32767 : peak);
  if (!out.samples.empty()) {
    out.rms = std::sqrt(sumSquares / static_cast<double>(out.samples.size()));
  }
  return {.value = std::move(out)};
}

std::vector<std::uint8_t> encodeWav16Mono(std::span<const std::int16_t> samples, std::uint32_t sampleRate) {
  const std::uint32_t dataBytes = static_cast<std::uint32_t>(samples.size() * 2);
  std::vector<std::uint8_t> out;
  out.reserve(44 + dataBytes);
  const auto put32 = [&out](std::uint32_t v) {
    out.push_back(static_cast<std::uint8_t>(v & 0xFF));
    out.push_back(static_cast<std::uint8_t>((v >> 8) & 0xFF));
    out.push_back(static_cast<std::uint8_t>((v >> 16) & 0xFF));
    out.push_back(static_cast<std::uint8_t>((v >> 24) & 0xFF));
  };
  const auto put16 = [&out](std::uint16_t v) {
    out.push_back(static_cast<std::uint8_t>(v & 0xFF));
    out.push_back(static_cast<std::uint8_t>((v >> 8) & 0xFF));
  };
  const auto putTag = [&out](const char* tag) {
    for (int i = 0; i < 4; ++i) out.push_back(static_cast<std::uint8_t>(tag[i]));
  };
  putTag("RIFF");
  put32(36 + dataBytes);
  putTag("WAVE");
  putTag("fmt ");
  put32(16);
  put16(1);  // PCM
  put16(1);  // mono
  put32(sampleRate);
  put32(sampleRate * 2);
  put16(2);
  put16(16);
  putTag("data");
  put32(dataBytes);
  for (const std::int16_t sample : samples) {
    put16(static_cast<std::uint16_t>(sample));
  }
  return out;
}

// ---------------------------------------------------------------- RBNK -------------------------------------

namespace {

// One decoded node of a bank table. `param` is valid only for InstParam; `children` only for a table.
struct Node {
  RbnkNodeKind kind = RbnkNodeKind::Invalid;
  RbnkInstParam param;
  std::vector<RbnkRegion> regions;
};

struct BankParser {
  std::span<const std::uint8_t> bytes;
  std::size_t listBase = 0;
  const RbnkOptions& options;

  int nodes = 0;

  [[nodiscard]] Result<Node> resolve(const Ref& ref, int depth) {
    if (depth > options.maxDepth) {
      return {.error = fail(Code::UnsupportedValue, "bank table nesting exceeds the depth budget", 0)};
    }
    if (++nodes > options.maxNodes) {
      return {.error = fail(Code::UnsupportedValue, "the bank tree exceeds the node budget", 0)};
    }
    const std::size_t at = refTarget(ref, listBase);
    Node node;
    switch (ref.dataType) {
      case 0: node.kind = RbnkNodeKind::Invalid; return {.value = std::move(node)};
      case 4: node.kind = RbnkNodeKind::Null; return {.value = std::move(node)};
      case 1: {
        if (!inRange(at, 0x30, bytes.size())) {
          return {.error = fail(Code::CorruptHeader, "an instrument parameter block leaves the file", at)};
        }
        node.kind = RbnkNodeKind::InstParam;
        RbnkInstParam& p = node.param;
        p.offset = static_cast<std::uint32_t>(at);
        p.waveIndex = bes32(bytes, at);
        p.attack = bytes[at + 4];
        p.decay = bytes[at + 5];
        p.sustain = bytes[at + 6];
        p.release = bytes[at + 7];
        p.hold = bytes[at + 8];
        p.waveDataLocationType = bytes[at + 9];
        p.noteOffType = bytes[at + 0x0A];
        p.alternateAssign = bytes[at + 0x0B];
        p.originalKey = bytes[at + 0x0C];
        p.volume = bytes[at + 0x0D];
        p.pan = bytes[at + 0x0E];
        p.surroundPan = bytes[at + 0x0F];
        p.pitch = bef32(bytes, at + 0x10);
        return {.value = std::move(node)};
      }
      case 2: {
        // RangeTable: u8 count, the key bytes, then the reference collection aligned to 4.
        if (!inRange(at, 1, bytes.size())) {
          return {.error = fail(Code::CorruptHeader, "a key-range table leaves the file", at)};
        }
        const std::size_t count = bytes[at];
        if (count > 128) {
          return {.error = fail(Code::CorruptHeader, "a key-range table claims " + std::to_string(count) + " entries", at)};
        }
        const std::size_t keysAt = at + 1;
        const std::size_t collectionAt = at + ((1 + count + 3) & ~static_cast<std::size_t>(3));
        if (!inRange(keysAt, count, bytes.size()) || !inRange(collectionAt, count * 8, bytes.size())) {
          return {.error = fail(Code::CorruptHeader, "a key-range table's entries leave the file", at)};
        }
        node.kind = RbnkNodeKind::RangeTable;
        node.regions.reserve(count);
        for (std::size_t i = 0; i < count; ++i) {
          const Ref child = readRef(bytes, collectionAt + i * 8);
          const std::uint8_t childKey = bytes[keysAt + i];
          auto resolved = resolve(child, depth + 1);
          if (!resolved.ok()) return {.error = resolved.error};
          RbnkRegion region;
          region.keyHigh = childKey;
          region.kind = resolved->kind;
          region.param = resolved->param;
          region.children = std::move(resolved->regions);
          node.regions.push_back(std::move(region));
        }
        return {.value = std::move(node)};
      }
      case 3: {
        // IndexTable: u8 min, u8 max, u16 reserved, then the reference collection (max - min + 1 ruints).
        if (!inRange(at, 4, bytes.size())) {
          return {.error = fail(Code::CorruptHeader, "an index table leaves the file", at)};
        }
        const std::size_t lo = bytes[at];
        const std::size_t hi = bytes[at + 1];
        if (hi < lo) {
          return {.error = fail(Code::CorruptHeader, "an index table's range is inverted", at)};
        }
        const std::size_t count = hi - lo + 1;
        if (!inRange(at + 4, count * 8, bytes.size())) {
          return {.error = fail(Code::CorruptHeader, "an index table's entries leave the file", at)};
        }
        node.kind = RbnkNodeKind::IndexTable;
        node.regions.reserve(count);
        for (std::size_t i = 0; i < count; ++i) {
          const Ref child = readRef(bytes, at + 4 + i * 8);
          const std::uint8_t childKey = static_cast<std::uint8_t>(lo + i);
          auto resolved = resolve(child, depth + 1);
          if (!resolved.ok()) return {.error = resolved.error};
          RbnkRegion region;
          region.keyHigh = childKey;
          region.kind = resolved->kind;
          region.param = resolved->param;
          region.children = std::move(resolved->regions);
          node.regions.push_back(std::move(region));
        }
        return {.value = std::move(node)};
      }
      default:
        return {.error = fail(Code::UnsupportedValue,
                    "bank node data type " + std::to_string(static_cast<int>(ref.dataType)) + " is not measured",
                    at)};
    }
  }
};

void collectWaves(const std::vector<RbnkRegion>& regions, std::vector<int>& used) {
  for (const RbnkRegion& region : regions) {
    if (region.kind == RbnkNodeKind::InstParam) {
      if (std::find(used.begin(), used.end(), region.param.waveIndex) == used.end()) {
        used.push_back(region.param.waveIndex);
      }
    } else {
      collectWaves(region.children, used);
    }
  }
}

}  // namespace

Result<RbnkBank> parseBank(std::span<const std::uint8_t> bytes, const RbnkOptions& options) {
  if (bytes.size() < 0x20) return {.error = fail(Code::TooSmall, "shorter than a RBNK header", 0)};
  if (!magicIs(bytes, 0, "RBNK")) return {.error = fail(Code::BadSignature, "not a RBNK bank", 0)};
  if (be16(bytes, 4) != kBigEndianBom) {
    return {.error = fail(Code::UnsupportedVersion, "not a big-endian RBNK", 4)};
  }
  RbnkBank bank;
  bank.version = be16(bytes, 6);
  bank.declaredEntries = be16(bytes, 0x0E);
  const std::size_t dataOffset = be32(bytes, 0x10);
  if (bank.version != 0x0102u) {
    return {.error = fail(Code::UnsupportedVersion, "RBNK version 0x" + std::to_string(bank.version) + " is not measured",
                6)};
  }
  if (!inRange(dataOffset, 12, bytes.size()) || !magicIs(bytes, dataOffset, "DATA")) {
    return {.error = fail(Code::CorruptHeader, "the bank has no DATA section at its declared offset", dataOffset)};
  }
  const std::size_t listBase = dataOffset + 8;
  const std::int32_t count = bes32(bytes, listBase);
  if (count < 0) return {.error = fail(Code::CorruptHeader, "negative bank list count", listBase)};
  if (static_cast<std::uint32_t>(count) > static_cast<std::uint32_t>(options.maxNodes)) {
    return {.error = fail(Code::UnsupportedValue, "bank list count " + std::to_string(count) + " exceeds the budget",
                listBase)};
  }
  if (!inRange(listBase + 4, static_cast<std::size_t>(count) * 8, bytes.size())) {
    return {.error = fail(Code::CorruptHeader, "the bank list leaves the file", listBase)};
  }
  bank.listCount = count;

  BankParser parser{bytes, listBase, options};
  bank.programs.reserve(static_cast<std::size_t>(count));
  for (std::int32_t i = 0; i < count; ++i) {
    const Ref ref = readRef(bytes, listBase + 4 + static_cast<std::size_t>(i) * 8);
    if (ref.dataType == 0) continue;  // the slot exists but names nothing: not a program with an instrument
    auto resolved = parser.resolve(ref, 0);
    if (!resolved.ok()) {
      // A broken slot is a named skip; only a file-level fault (no list) refuses the whole bank.
      bank.notProjected.push_back("program " + std::to_string(i) + ": " + resolved.error.detail);
      continue;
    }
    if (resolved->kind == RbnkNodeKind::Null) continue;
    RbnkProgram program;
    program.program = i;
    program.kind = resolved->kind;
    program.param = resolved->param;
    program.regions = std::move(resolved->regions);
    if (program.kind == RbnkNodeKind::IndexTable && bank.drumProgram < 0) bank.drumProgram = i;
    if (program.kind == RbnkNodeKind::InstParam) {
      if (std::find(bank.usedWaveIndices.begin(), bank.usedWaveIndices.end(), program.param.waveIndex) ==
          bank.usedWaveIndices.end()) {
        bank.usedWaveIndices.push_back(program.param.waveIndex);
      }
    } else {
      collectWaves(program.regions, bank.usedWaveIndices);
    }
    bank.programs.push_back(std::move(program));
  }
  std::sort(bank.usedWaveIndices.begin(), bank.usedWaveIndices.end());
  bank.notProjected.push_back(
      "the LFO, graph-envelope and randomizer references are carried in the bytes but not interpreted");
  bank.notProjected.push_back(
      "velocity layers are walked but only the first InstParam layer per key range is projected");
  return {.value = std::move(bank)};
}

const RbnkInstParam* instrumentForProgramKey(const RbnkBank& bank, int program, int key) {
  const RbnkProgram* found = nullptr;
  for (const RbnkProgram& candidate : bank.programs) {
    if (candidate.program == program) {
      found = &candidate;
      break;
    }
  }
  if (found == nullptr) return nullptr;
  if (found->kind == RbnkNodeKind::InstParam) return &found->param;
  const std::vector<RbnkRegion>* level = &found->regions;
  // Descend: a key range either plays an InstParam or splits again. A key outside every range is clamped to
  // the nearest (last) one, JAudio's rule (the GC engine measured the same law).
  while (true) {
    if (level->empty()) return nullptr;
    std::size_t chosen = level->size() - 1;
    for (std::size_t i = 0; i < level->size(); ++i) {
      if (static_cast<int>((*level)[i].keyHigh) >= key) {
        chosen = i;
        break;
      }
    }
    const RbnkRegion& region = (*level)[chosen];
    if (region.kind == RbnkNodeKind::InstParam) return &region.param;
    if (region.kind != RbnkNodeKind::RangeTable && region.kind != RbnkNodeKind::IndexTable) return nullptr;
    level = &region.children;
  }
}

// ---------------------------------------------------------------- hub material ----------------------------

namespace {

[[nodiscard]] int firstKeyOf(const std::vector<RbnkRegion>& regions, std::size_t index) {
  if (index == 0) return 0;
  return static_cast<int>(regions[index - 1].keyHigh) + 1;
}

}  // namespace

Result<WiiHubMaterial> buildHubMaterial(const RbnkBank& bank, const WaveArchive& archive,
                                        std::span<const std::uint8_t> archiveBytes, int bankId,
                                        std::string_view archiveName) {
  WiiHubMaterial material;
  const std::string prefix = "wii:" + std::to_string(bankId) + ":";
  const std::string archiveLabel(archiveName);

  const auto findWave = [&archive](int waveIndex) -> const Wave* {
    for (const Wave& wave : archive.waves) {
      if (wave.index == waveIndex) return &wave;
    }
    return nullptr;
  };
  const auto sampleFor = [&](int waveIndex, int rootKey) -> std::string {
    const std::string id = prefix + archiveLabel + "#" + std::to_string(waveIndex);
    for (const WiiHubSample& existing : material.samples) {
      if (existing.id == id) return id;
    }
    const Wave* wave = findWave(waveIndex);
    if (wave == nullptr) return std::string();
    if (!inRange(wave->payloadOffset, wave->payloadBytes, archiveBytes.size())) return std::string();
    WiiHubSample sample;
    sample.id = id;
    sample.name = archiveLabel + "#" + std::to_string(waveIndex);
    sample.encoding = std::string(waveEncodingName(wave->encoding));
    sample.sampleRate = wave->sampleRate;
    sample.rootKey = rootKey;
    sample.loops = wave->loops;
    sample.loopStart = wave->loopStart;
    sample.loopEnd = wave->loopEnd;
    sample.sampleCount = wave->sampleCount;
    sample.encodedBytes = wave->payloadBytes;
    const auto first = archiveBytes.begin() + static_cast<std::ptrdiff_t>(wave->payloadOffset);
    sample.frames.assign(first, first + static_cast<std::ptrdiff_t>(wave->payloadBytes));
    material.samples.push_back(std::move(sample));
    return id;
  };

  for (const RbnkProgram& program : bank.programs) {
    WiiHubInstrument instrument;
    instrument.id = prefix + "program" + std::to_string(program.program);
    instrument.program = program.program;
    instrument.percussion = program.program == bank.drumProgram;
    const auto appendRegion = [&](const std::vector<RbnkRegion>& regions) {
      for (std::size_t i = 0; i < regions.size(); ++i) {
        const RbnkRegion& region = regions[i];
        if (region.kind != RbnkNodeKind::InstParam) continue;
        const std::string sampleId = sampleFor(region.param.waveIndex, region.param.originalKey);
        if (sampleId.empty()) {
          material.notProjected.push_back("program " + std::to_string(program.program) + " region key<=" +
                                          std::to_string(region.keyHigh) + ": wave " +
                                          std::to_string(region.param.waveIndex) +
                                          " is not in the supplied archive");
          continue;
        }
        WiiHubRegion hubRegion;
        hubRegion.lowKey = firstKeyOf(regions, i);
        hubRegion.highKey = region.keyHigh;
        hubRegion.sample = sampleId;
        hubRegion.volume = static_cast<double>(region.param.volume) / 127.0;
        hubRegion.pitchRatio =
            (region.param.pitch >= 0.25F && region.param.pitch <= 4.0F)
                ? static_cast<double>(region.param.pitch)
                : 1.0;
        hubRegion.originalKey = region.param.originalKey;
        hubRegion.waveIndex = region.param.waveIndex;
        instrument.regions.push_back(std::move(hubRegion));
      }
    };
    if (program.kind == RbnkNodeKind::InstParam) {
      WiiHubRegion hubRegion;
      const std::string sampleId = sampleFor(program.param.waveIndex, program.param.originalKey);
      if (!sampleId.empty()) {
        hubRegion.lowKey = 0;
        hubRegion.highKey = 127;
        hubRegion.sample = sampleId;
        hubRegion.volume = static_cast<double>(program.param.volume) / 127.0;
        hubRegion.pitchRatio =
            (program.param.pitch >= 0.25F && program.param.pitch <= 4.0F)
                ? static_cast<double>(program.param.pitch)
                : 1.0;
        hubRegion.originalKey = program.param.originalKey;
        hubRegion.waveIndex = program.param.waveIndex;
        instrument.regions.push_back(std::move(hubRegion));
      }
    } else {
      appendRegion(program.regions);
    }
    if (!instrument.regions.empty()) material.instruments.push_back(std::move(instrument));
  }
  if (material.samples.empty()) {
    return {.error = fail(Code::UnsupportedValue, "no bank program resolved to a wave of the supplied archive", 0)};
  }
  for (const std::string& line : bank.notProjected) material.notProjected.push_back(line);
  for (const std::string& line : archive.notProjected) material.notProjected.push_back(line);
  return {.value = std::move(material)};
}

}  // namespace akseq::codec::wii
