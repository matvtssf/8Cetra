// Akao Sequencer — Conker's streamed MP3 voices (see `conker_mp3.h`).

#include "akseq/codec/n64/conker_mp3.h"

#include <algorithm>
#include <array>
#include <cstring>
#include <string>

// dr_mp3 is vendored under third_party/dr_mp3 (public domain / MIT-0). Its implementation is compiled
// exactly once, here. Push the warning level down for the third-party header only.
#if defined(_MSC_VER)
#pragma warning(push, 0)
#elif defined(__GNUC__) || defined(__clang__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wall"
#endif
#define DR_MP3_IMPLEMENTATION
#define DR_MP3_NO_STDIO
#include "dr_mp3.h"
#if defined(_MSC_VER)
#pragma warning(pop)
#elif defined(__GNUC__) || defined(__clang__)
#pragma GCC diagnostic pop
#endif

namespace akseq::codec::n64 {
namespace {

struct Mp3Frame {
  int sampleRate = 0;
  int channels = 0;
  int samples = 0;
  int length = 0;
  bool copyright = false;
};

[[nodiscard]] bool parseMp3Frame(const std::uint8_t* b, std::size_t available, Mp3Frame* out) {
  if (available < 4 || b[0] != 0xFF || (b[1] & 0xE0) != 0xE0) return false;
  const int versionBits = (b[1] >> 3) & 3;
  const int layerBits = (b[1] >> 1) & 3;
  if (versionBits == 1 || layerBits != 1) return false;  // MPEG 1/2/2.5 Layer III only
  const int bitrateIndex = b[2] >> 4;
  const int rateIndex = (b[2] >> 2) & 3;
  const int padding = (b[2] >> 1) & 1;
  if (bitrateIndex == 0 || bitrateIndex == 15 || rateIndex == 3) return false;
  static constexpr int kBitrateV1[16] = {0,   32,  40,  48,  56,  64,  80, 96,
                                         112, 128, 160, 192, 224, 256, 320, -1};
  static constexpr int kBitrateV2[16] = {0, 8,  16, 24, 32, 40, 48, 56,
                                         64, 80, 96, 112, 128, 144, 160, -1};
  static constexpr int kRateV1[4] = {44100, 48000, 32000, -1};
  static constexpr int kRateV2[4] = {22050, 24000, 16000, -1};
  static constexpr int kRateV25[4] = {11025, 12000, 8000, -1};
  const bool v1 = versionBits == 3;
  const int bitrate = v1 ? kBitrateV1[bitrateIndex] : kBitrateV2[bitrateIndex];
  const int rate = v1 ? kRateV1[rateIndex]
                      : (versionBits == 2 ? kRateV2[rateIndex] : kRateV25[rateIndex]);
  if (bitrate <= 0 || rate <= 0) return false;
  out->sampleRate = rate;
  out->channels = ((b[3] >> 6) & 3) == 3 ? 1 : 2;
  out->samples = v1 ? 1152 : 576;
  out->length = (v1 ? 144 : 72) * bitrate * 1000 / rate + padding;
  out->copyright = ((b[3] >> 3) & 1) != 0;
  return out->length > 4;
}

[[nodiscard]] Error fail(Code code, std::string detail) { return Error{code, std::move(detail), 0}; }

}  // namespace

std::vector<ConkerMp3Trigger> conkerMp3Triggers(const ConkerSequence& sequence) {
  struct Site {
    std::int32_t tick = 0;
    int track = 0;
    int order = 0;
    int cc = 0;
    int value = 0;
  };
  std::vector<Site> sites;
  for (const ConkerTrack& track : sequence.tracks) {
    for (std::size_t i = 0; i < track.events.size(); ++i) {
      const ConkerEvent& event = track.events[i];
      if (event.kind != ConkerEventKind::ControlChange) continue;
      if (event.data1 != 26 && event.data1 != 27) continue;
      Site site;
      site.tick = event.tick;
      site.track = track.index;
      site.order = static_cast<int>(i);
      site.cc = event.data1;
      site.value = event.data2;
      sites.push_back(site);
    }
  }
  std::stable_sort(sites.begin(), sites.end(), [](const Site& a, const Site& b) {
    if (a.tick != b.tick) return a.tick < b.tick;
    if (a.track != b.track) return a.track < b.track;
    return a.order < b.order;
  });
  std::vector<ConkerMp3Trigger> triggers;
  int major = 0;
  for (const Site& site : sites) {
    if (site.cc == 27) {
      major = site.value;
      continue;
    }
    ConkerMp3Trigger trigger;
    trigger.sourceTick = site.tick;
    trigger.major = major;
    trigger.minor = site.value;
    trigger.resource = major * 100 + site.value;
    triggers.push_back(trigger);
  }
  return triggers;
}

Result<ConkerMp3Pcm> decodeConkerMp3Stream(std::span<const std::uint8_t> bytes) {
  Result<ConkerMp3Pcm> result;
  const auto refuse = [&result](Code code, std::string detail) {
    result.error = fail(code, std::move(detail));
    return result;
  };
  if (bytes.size() < 4) return refuse(Code::TooSmall, "MP3 stream is shorter than a frame header");
  // Rebuild the pure frame stream: the game's reader skips a NUL-terminated record after every frame
  // whose copyright bit is set, and dr_mp3 cannot know that convention.
  std::vector<std::uint8_t> clean;
  clean.reserve(bytes.size());
  std::size_t pos = 0;
  int framesWalked = 0;
  int cueRecords = 0;
  while (pos + 4 <= bytes.size()) {
    Mp3Frame frame;
    if (!parseMp3Frame(bytes.data() + pos, bytes.size() - pos, &frame)) break;
    if (pos + static_cast<std::size_t>(frame.length) > bytes.size()) break;
    clean.insert(clean.end(), bytes.begin() + static_cast<std::ptrdiff_t>(pos),
                 bytes.begin() + static_cast<std::ptrdiff_t>(pos + frame.length));
    pos += static_cast<std::size_t>(frame.length);
    ++framesWalked;
    if (frame.copyright) {
      const std::size_t limit = std::min<std::size_t>(bytes.size(), pos + 256);
      std::size_t end = pos;
      while (end < limit && bytes[end] != 0) ++end;
      if (end >= limit) break;  // malformed record: keep the frames read so far, count the rest trailing
      pos = end + 1;
      ++cueRecords;
    }
  }
  if (framesWalked == 0 || clean.empty()) {
    return refuse(Code::CorruptHeader, "MP3 stream has no MPEG Layer III frame");
  }
  drmp3 mp3;
  if (!drmp3_init_memory(&mp3, clean.data(), clean.size(), nullptr)) {
    return refuse(Code::CorruptHeader, "dr_mp3 refused the " + std::to_string(framesWalked) + " frame(s)");
  }
  const int channels = static_cast<int>(mp3.channels);
  const int rate = static_cast<int>(mp3.sampleRate);
  if (channels < 1 || channels > 2 || rate <= 0) {
    drmp3_uninit(&mp3);
    return refuse(Code::UnsupportedValue, "MP3 stream reports " + std::to_string(channels) +
                                              " channel(s) at " + std::to_string(rate) + " Hz");
  }
  drmp3_uint64 totalFrames = drmp3_get_pcm_frame_count(&mp3);
  if (totalFrames == 0) {
    // The frame count can be unavailable; read in chunks until the decoder is exhausted.
    std::vector<std::int16_t> interleaved;
    std::array<std::int16_t, 4096> chunk{};
    for (;;) {
      const drmp3_uint64 got =
          drmp3_read_pcm_frames_s16(&mp3, chunk.size() / static_cast<std::size_t>(channels), chunk.data());
      if (got == 0) break;
      interleaved.insert(interleaved.end(), chunk.begin(),
                         chunk.begin() + static_cast<std::ptrdiff_t>(got * static_cast<drmp3_uint64>(channels)));
      if (got < chunk.size() / static_cast<std::size_t>(channels)) break;
    }
    drmp3_uninit(&mp3);
    if (interleaved.empty()) return refuse(Code::CorruptHeader, "MP3 stream decoded no PCM frames");
    result.value.sourceChannels = channels;
    result.value.sampleRate = rate;
    result.value.frames = static_cast<int>(interleaved.size() / static_cast<std::size_t>(channels));
    result.value.pcm.resize(static_cast<std::size_t>(result.value.frames));
    if (channels == 1) {
      result.value.pcm = std::move(interleaved);
    } else {
      for (int i = 0; i < result.value.frames; ++i) {
        const int sum = static_cast<int>(interleaved[static_cast<std::size_t>(i) * 2u]) +
                        static_cast<int>(interleaved[static_cast<std::size_t>(i) * 2u + 1u]);
        result.value.pcm[static_cast<std::size_t>(i)] = static_cast<std::int16_t>(sum / 2);
      }
    }
    result.value.framesWalked = framesWalked;
    result.value.cueRecords = cueRecords;
    result.value.trailingBytes = static_cast<int>(bytes.size() - pos);
    return result;
  }
  std::vector<std::int16_t> interleaved(static_cast<std::size_t>(totalFrames) *
                                        static_cast<std::size_t>(channels));
  const drmp3_uint64 got =
      drmp3_read_pcm_frames_s16(&mp3, totalFrames, interleaved.data());
  drmp3_uninit(&mp3);
  if (got == 0) return refuse(Code::CorruptHeader, "MP3 stream decoded no PCM frames");
  result.value.sourceChannels = channels;
  result.value.sampleRate = rate;
  result.value.frames = static_cast<int>(got);
  result.value.pcm.resize(static_cast<std::size_t>(got));
  if (channels == 1) {
    interleaved.resize(static_cast<std::size_t>(got));
    result.value.pcm = std::move(interleaved);
  } else {
    for (drmp3_uint64 i = 0; i < got; ++i) {
      const int sum = static_cast<int>(interleaved[static_cast<std::size_t>(i) * 2u]) +
                      static_cast<int>(interleaved[static_cast<std::size_t>(i) * 2u + 1u]);
      result.value.pcm[static_cast<std::size_t>(i)] = static_cast<std::int16_t>(sum / 2);
    }
  }
  result.value.framesWalked = framesWalked;
  result.value.cueRecords = cueRecords;
  result.value.trailingBytes = static_cast<int>(bytes.size() - pos);
  return result;
}

Result<ConkerMp3Blob> parseConkerMp3Blob(std::span<const std::uint8_t> blob) {
  Result<ConkerMp3Blob> result;
  if (blob.size() < 5) {
    result.error = fail(Code::TooSmall, "Conker MP3 blob is shorter than its 4-byte resource id");
    return result;
  }
  const std::uint32_t resource = (static_cast<std::uint32_t>(blob[0]) << 24) |
                                 (static_cast<std::uint32_t>(blob[1]) << 16) |
                                 (static_cast<std::uint32_t>(blob[2]) << 8) |
                                 static_cast<std::uint32_t>(blob[3]);
  result.value.resource = static_cast<int>(resource);
  result.value.bytes = blob.subspan(4);
  return result;
}

std::vector<std::uint8_t> makeConkerMp3Blob(int resource, std::span<const std::uint8_t> bytes) {
  std::vector<std::uint8_t> blob(4 + bytes.size());
  blob[0] = static_cast<std::uint8_t>((resource >> 24) & 0xFF);
  blob[1] = static_cast<std::uint8_t>((resource >> 16) & 0xFF);
  blob[2] = static_cast<std::uint8_t>((resource >> 8) & 0xFF);
  blob[3] = static_cast<std::uint8_t>(resource & 0xFF);
  std::copy(bytes.begin(), bytes.end(), blob.begin() + 4);
  return blob;
}

}  // namespace akseq::codec::n64
