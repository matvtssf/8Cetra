// Akao Sequencer — GameCube/Wii AST (STRM/BLCK) stream decoder. See gc_stream.h for the measured format.
#include "akseq/codec/gc/gc_stream.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <limits>

namespace akseq::codec::gc {
namespace {

std::uint16_t readBe16(std::span<const std::uint8_t> data, std::size_t at) {
  return static_cast<std::uint16_t>((static_cast<std::uint16_t>(data[at]) << 8) | data[at + 1]);
}
std::uint32_t readBe32(std::span<const std::uint8_t> data, std::size_t at) {
  return (static_cast<std::uint32_t>(data[at]) << 24) | (static_cast<std::uint32_t>(data[at + 1]) << 16) |
         (static_cast<std::uint32_t>(data[at + 2]) << 8) | data[at + 3];
}
std::int16_t readBeS16(std::span<const std::uint8_t> data, std::size_t at) {
  return static_cast<std::int16_t>(readBe16(data, at));
}

Error fail(Code code, std::string detail, std::size_t offset = 0) {
  return Error{.code = code, .detail = std::move(detail), .offset = offset};
}

// AFC (the GameCube's 9-byte-block ADPCM used by AST format 0), from the vgmstream reference decoder:
// header high nibble = scale exponent (1 << n), low nibble = coefficient index; 16 signed nibbles per frame,
// high nibble first. THE HISTORY IS THE DECODER'S OWN, carried continuously across BLCK blocks (initial 0): the
// AST block layout ignores the 0x18 bytes of per-channel values in each BLCK header, and re-seeding from them
// injects a discontinuity at every block boundary (measured as audible periodic distortion).
constexpr std::array<std::array<int, 2>, 16> kAfcCoefs = {{
    {0, 0},        {2048, 0},      {0, 2048},     {1024, 1024},  {4096, -2048}, {3584, -1536},
    {3072, -1024}, {4608, -2560},  {4200, -2248}, {4800, -2300}, {5120, -3072}, {2048, -2048},
    {1024, -1024}, {-1024, 1024},  {-1024, 0},    {-2048, 0},
}};

// ONE AFC FRAME (9 bytes: a header + 8 data bytes = 16 nibbles) decoded into 16 samples, carrying the channel's
// predictor history across frames. Shared by the AST block decoder and the bare `.afc` stream reader.
constexpr std::size_t kAfcFrameBytes = 9;

void decodeAfcFrame(const std::uint8_t* frame, std::int32_t& hist1, std::int32_t& hist2, float* out) {
  const std::uint8_t header = frame[0];
  const std::int32_t scale = 1 << ((header >> 4) & 0x0F);
  const auto& coefs = kAfcCoefs[header & 0x0F];
  for (int n = 0; n < 16; ++n) {
    const std::uint8_t byte = frame[1 + n / 2];
    int nibble = (n % 2 == 0) ? (byte >> 4) : (byte & 0x0F);
    if (nibble >= 8) nibble -= 16;
    std::int32_t sample = ((nibble * scale) << 11) + coefs[0] * hist1 + coefs[1] * hist2;
    sample >>= 11;
    sample = std::clamp(sample, -32768, 32767);
    hist2 = hist1;
    hist1 = sample;
    *out++ = static_cast<float>(sample) / 32768.0F;
  }
}

// THE BARE `.afc` STREAM (Super Mario Sunshine's `AudioRes/Streams/title.afc`). It has no "STRM" magic: a 0x20-byte
// header then the same 9-byte AFC frames, written as INTERLEAVED channel frames (L,R,L,R). Measured on the disc's
// title theme (1,600,160 bytes): the header's +0x08 u16 is 32000 Hz and its +0x04 u32 is the sample count
// (1,421,296); the body is 177,792 frames, i.e. 88,896 per channel, i.e. 1,422,336 samples per channel = 44.4 s.
// THE INTERLEAVE IS MEASURED, NOT ASSUMED: decoding frame pairs as L/R gives L/R correlation 0.75 with balanced
// levels (RMS 3152/2742), while splitting the body into two halves gives correlation ~0.02 and 7576/14746 - the
// wrong reading. Anything whose header does not look like this is refused by name rather than guessed.
bool looksLikeAfcStream(std::span<const std::uint8_t> bytes) {
  if (bytes.size() < 0x20 + 2 * kAfcFrameBytes) return false;
  const std::uint16_t rate = readBe16(bytes, 0x08);
  if (rate < 8000 || rate > 48000) return false;
  // THE BODY NEED NOT BE A WHOLE NUMBER OF FRAMES: Luigi's Mansion's TMansion.afc/TMOpen.afc carry the same
  // interleaved L,R 9-byte frames as Sunshine's title.afc but pad the end by a few bytes (2 and 4 on the US disc),
  // so a strict % 9 == 0 refused both streams of the disc's mansion music. A frame pair is what the decoder needs;
  // the remainder is padding and is dropped by the floor division below.
  return (bytes.size() - 0x20) / (2 * kAfcFrameBytes) >= 1;
}

Result<GcStream> decodeAfcStream(std::span<const std::uint8_t> bytes, std::size_t maxFrames) {
  const std::uint16_t rate = readBe16(bytes, 0x08);
  const std::size_t frames = (bytes.size() - 0x20) / kAfcFrameBytes;
  const std::size_t perChannelFrames = frames / 2;
  const std::size_t samplesPerChannel = perChannelFrames * 16;
  const std::size_t total = std::min(samplesPerChannel, maxFrames);
  if (total < 16) return {.error = fail(Code::CorruptHeader, "AFC stream holds no whole frame pair")};
  GcStream out;
  out.info.format = 0;  // the same 4-bit AFC ADPCM AST format 0 uses
  out.info.bitDepth = 4;
  out.info.channels = 2;
  out.info.sampleRate = rate;
  out.info.loops = false;  // the header's 0x10..0x1F table is zero on this disc (no loop points stated)
  out.pcm.assign(total * 2, 0.0F);
  std::int32_t hist1[2] = {0, 0};
  std::int32_t hist2[2] = {0, 0};
  for (std::size_t frame = 0; frame * 16 < total; ++frame) {
    float decoded[2][16] = {};
    for (int channel = 0; channel < 2; ++channel) {
      const std::size_t at = 0x20 + (frame * 2 + static_cast<std::size_t>(channel)) * kAfcFrameBytes;
      if (at + kAfcFrameBytes > bytes.size()) break;
      decodeAfcFrame(bytes.data() + at, hist1[channel], hist2[channel], decoded[channel]);
    }
    for (std::size_t n = 0; n < 16 && frame * 16 + n < total; ++n) {
      out.pcm[(frame * 16 + n) * 2] = decoded[0][n];
      out.pcm[(frame * 16 + n) * 2 + 1] = decoded[1][n];
    }
  }
  out.info.totalSamples = static_cast<std::uint32_t>(total);
  return {.value = std::move(out)};
}

}  // namespace

Result<GcStream> decodeGcStream(std::span<const std::uint8_t> bytes, std::size_t maxFrames) {
  // A BARE AFC STREAM carries no STRM magic: hand it to the header-less reader instead of refusing it.
  if (bytes.size() >= 4 && std::memcmp(bytes.data(), "STRM", 4) != 0 && looksLikeAfcStream(bytes)) {
    return decodeAfcStream(bytes, maxFrames);
  }
  if (bytes.size() < 0x40) return {.error = fail(Code::TooSmall, "AST is smaller than the STRM header")};
  if (std::memcmp(bytes.data(), "STRM", 4) != 0) {
    return {.error = fail(Code::BadSignature, "not an AST (the STRM magic is missing)")};
  }
  GcStream out;
  out.info.format = readBe16(bytes, 0x08);
  out.info.bitDepth = readBe16(bytes, 0x0A);
  out.info.channels = readBe16(bytes, 0x0C);
  out.info.loops = readBe16(bytes, 0x0E) == 0xFFFF;
  out.info.sampleRate = readBe32(bytes, 0x10);
  out.info.totalSamples = readBe32(bytes, 0x14);
  out.info.loopStart = readBe32(bytes, 0x18);
  out.info.loopEnd = readBe32(bytes, 0x1C);
  const std::uint32_t perChannelBytes = readBe32(bytes, 0x20);
  if (out.info.channels == 0 || out.info.channels > 6) {
    return {.error = fail(Code::UnsupportedValue, "AST channel count is out of range")};
  }
  if (out.info.sampleRate == 0) return {.error = fail(Code::CorruptHeader, "AST sample rate is zero")};
  if (out.info.format != 0 && out.info.format != 1) {
    return {.error = fail(Code::UnsupportedValue,
                          "AST format " + std::to_string(out.info.format) + " is not BRR ADPCM or PCM16")};
  }
  if (perChannelBytes == 0) return {.error = fail(Code::CorruptHeader, "AST block size is zero")};

  const std::size_t channels = out.info.channels;
  std::vector<std::vector<float>> channelPcm(channels);
  std::vector<std::int32_t> hist1(channels, 0);
  std::vector<std::int32_t> hist2(channels, 0);
  const std::size_t frameLimit = std::min<std::size_t>(maxFrames, out.info.totalSamples == 0
                                                                     ? maxFrames
                                                                     : out.info.totalSamples);
  std::size_t frames = 0;
  std::size_t pos = 0x40;
  while (frames < frameLimit) {
    if (pos + 0x20 > bytes.size()) break;
    if (std::memcmp(bytes.data() + pos, "BLCK", 4) != 0) {
      return {.error = fail(Code::CorruptHeader, "AST chunk is not BLCK", pos)};
    }
    const std::uint32_t declaredBlockSize = readBe32(bytes, pos + 4);
    if (declaredBlockSize == 0) {
      return {.error = fail(Code::CorruptHeader, "AST block declares no data", pos)};
    }
    // A FINAL BLOCK MAY BE SHORT, AND THAT IS NOT A CORRUPT FILE (measured 2026-11-19 on Super Mario Galaxy: 11 of
    // its 74 streams end mid-block because the encoder writes only the samples that exist). Refusing them lost the
    // whole track - 63 of 74 decoded - so a block that overruns the file is clamped to the bytes present, floored to
    // whole samples (PCM16: 2 bytes) or whole AFC frames (9 bytes), decoded, and the walk stops there.
    std::uint32_t blockSize = declaredBlockSize;
    bool truncatedFinalBlock = false;
    if (pos + 0x20 + static_cast<std::uint64_t>(blockSize) * channels > bytes.size()) {
      const std::uint64_t available = bytes.size() - (pos + 0x20);
      if (available < channels) {
        return {.error = fail(Code::CorruptHeader, "AST block data runs past the file", pos)};
      }
      const std::uint32_t perChannel = static_cast<std::uint32_t>(available / channels);
      blockSize = perChannel - (out.info.format == 1 ? (perChannel % 2u) : (perChannel % 9u));
      if (blockSize == 0) {
        return {.error = fail(Code::CorruptHeader, "AST final block holds no whole sample", pos)};
      }
      truncatedFinalBlock = true;
    }
    const std::uint64_t dataBytes = static_cast<std::uint64_t>(blockSize) * channels;
    // The BLCK header's 0x18 bytes are NOT our decode history (the reference AST layout ignores them); the AFC
    // decoder carries hist1/hist2 continuously from the previous block, which removes the block-boundary
    // discontinuity that was audible as periodic distortion on every stream.
    const std::size_t blockFrames = frameLimit - frames;
    std::size_t blockDecoded = std::numeric_limits<std::size_t>::max();
    for (std::size_t channel = 0; channel < channels; ++channel) {
      const std::size_t base = pos + 0x20 + channel * blockSize;
      std::vector<float>& pcm = channelPcm[channel];
      if (out.info.format == 1) {  // PCM16: s16 samples, big-endian
        if ((blockSize % 2) != 0) {
          return {.error = fail(Code::CorruptHeader, "AST PCM16 block has an odd size", base)};
        }
        const std::size_t count = std::min<std::size_t>(blockSize / 2, blockFrames);
        for (std::size_t i = 0; i < count; ++i) {
          pcm.push_back(static_cast<float>(readBeS16(bytes, base + i * 2)) / 32768.0F);
        }
        blockDecoded = std::min(blockDecoded, count);
        continue;
      }
      // AFC ADPCM: 9-byte frames of 16 samples. Header high nibble = scale exponent, low nibble = coefficient
      // index (the 16-entry AFC table); `((nibble*scale) << 11 + c1*h1 + c2*h2) >> 11`, high nibble first.
      std::size_t produced = 0;
      for (std::size_t at = 0; at + 9 <= blockSize && produced < blockFrames; at += 9) {
        const std::uint8_t header = bytes[base + at];
        const int scale = 1 << ((header >> 4) & 0x0F);
        const int index = header & 0x0F;
        const auto [c0, c1] = kAfcCoefs[static_cast<std::size_t>(index)];
        for (int nibbleIndex = 0; nibbleIndex < 16 && produced < blockFrames; ++nibbleIndex) {
          const std::uint8_t byte = bytes[base + at + 1 + nibbleIndex / 2];
          int nibble = (nibbleIndex % 2 == 0) ? (byte >> 4) : (byte & 0x0F);
          if (nibble >= 8) nibble -= 16;
          std::int64_t sample = (static_cast<std::int64_t>(nibble) * scale) << 11;
          sample = (sample + static_cast<std::int64_t>(c0) * hist1[channel] +
                    static_cast<std::int64_t>(c1) * hist2[channel]) >>
                   11;
          sample = std::clamp<std::int64_t>(sample, -32768, 32767);
          hist2[channel] = hist1[channel];
          hist1[channel] = static_cast<std::int32_t>(sample);
          pcm.push_back(static_cast<float>(sample) / 32768.0F);
          ++produced;
        }
      }
      if (produced == 0) {
        return {.error = fail(Code::CorruptHeader, "AST block is shorter than one BRR block", base)};
      }
      blockDecoded = std::min(blockDecoded, produced);
    }
    if (blockDecoded == 0 || blockDecoded == std::numeric_limits<std::size_t>::max()) break;
    frames += blockDecoded;
    pos += 0x20 + static_cast<std::size_t>(dataBytes);
    // A clamped block consumed the end of the file: there is nothing after it.
    if (truncatedFinalBlock) break;
  }
  // Interleave, up to the shortest decoded channel (a truncated final block can leave channels unequal).
  std::size_t total = channelPcm.empty() ? 0 : channelPcm.front().size();
  for (const auto& pcm : channelPcm) total = std::min(total, pcm.size());
  total = std::min(total, frameLimit);
  if (total == 0) return {.error = fail(Code::CorruptHeader, "AST decoded no samples")};
  out.pcm.resize(total * channels);
  for (std::size_t channel = 0; channel < channels; ++channel) {
    for (std::size_t i = 0; i < total; ++i) out.pcm[i * channels + channel] = channelPcm[channel][i];
  }
  out.info.totalSamples = static_cast<std::uint32_t>(std::min<std::size_t>(total, 0xFFFFFFFFu));
  if (out.info.loops) {
    out.info.loopStart = std::min(out.info.loopStart, out.info.totalSamples);
    out.info.loopEnd = std::min(out.info.loopEnd, out.info.totalSamples);
  }
  return {.value = std::move(out)};
}

Result<GcStreamInfo> probeGcStream(std::span<const std::uint8_t> bytes) {
  if (bytes.size() >= 4 && std::memcmp(bytes.data(), "STRM", 4) != 0 && looksLikeAfcStream(bytes)) {
    GcStreamInfo info;
    info.format = 0;
    info.bitDepth = 4;
    info.channels = 2;
    info.sampleRate = readBe16(bytes, 0x08);
    info.totalSamples = static_cast<std::uint32_t>(std::min<std::size_t>(
        ((bytes.size() - 0x20) / kAfcFrameBytes / 2) * 16, 0xFFFFFFFFu));
    return {.value = info};
  }
  if (bytes.size() < 0x40) return {.error = fail(Code::TooSmall, "AST is smaller than the STRM header")};
  if (std::memcmp(bytes.data(), "STRM", 4) != 0) {
    return {.error = fail(Code::BadSignature, "not an AST (the STRM magic is missing)")};
  }
  GcStreamInfo info;
  info.format = readBe16(bytes, 0x08);
  info.bitDepth = readBe16(bytes, 0x0A);
  info.channels = readBe16(bytes, 0x0C);
  info.loops = readBe16(bytes, 0x0E) == 0xFFFF;
  info.sampleRate = readBe32(bytes, 0x10);
  info.totalSamples = readBe32(bytes, 0x14);
  info.loopStart = readBe32(bytes, 0x18);
  info.loopEnd = readBe32(bytes, 0x1C);
  if (info.channels == 0 || info.channels > 6) {
    return {.error = fail(Code::UnsupportedValue, "AST channel count is out of range")};
  }
  if (info.sampleRate == 0) return {.error = fail(Code::CorruptHeader, "AST sample rate is zero")};
  return {.value = info};
}

Result<std::vector<GcStreamDocument>> listGcStreamsFromDirectory(const std::filesystem::path& root) {
  std::error_code ec;
  if (!std::filesystem::exists(root, ec)) {
    return {.error = fail(Code::Io, "stream directory does not exist: " + root.string())};
  }
  std::vector<GcStreamDocument> out;
  for (std::filesystem::recursive_directory_iterator it(root, ec), end; !ec && it != end; it.increment(ec)) {
    if (!it->is_regular_file(ec)) continue;
    std::string extension = it->path().extension().string();
    std::transform(extension.begin(), extension.end(), extension.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    if (extension != ".ast" && extension != ".afc") continue;
    std::ifstream in(it->path(), std::ios::binary);
    if (!in) continue;
    std::vector<std::uint8_t> bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    if (bytes.size() < 0x20) continue;
    out.push_back({.name = it->path().filename().string(), .bytes = std::move(bytes)});
  }
  std::sort(out.begin(), out.end(), [](const GcStreamDocument& a, const GcStreamDocument& b) {
    return a.name < b.name;
  });
  return {.value = std::move(out)};
}

}  // namespace akseq::codec::gc
