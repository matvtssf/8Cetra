// Akao Sequencer — stream (AST) to hub pseudo-song adapter. See gc_stream_song.h.
#include "akseq/play/gc_stream_song.h"

#include <algorithm>
#include <cmath>
#include <cstdint>

namespace akseq::play {
namespace {

constexpr int kTicksPerQuarter = 120;
constexpr double kBpm = 120.0;  // 240 ticks per second

}  // namespace

GcStreamSong buildGcStreamSong(const codec::gc::GcStream& stream, std::string name) {
  GcStreamSong song;
  const std::size_t channels = std::max<std::size_t>(1, stream.info.channels);
  const std::size_t frames = stream.pcm.size() / channels;
  const double sampleRate = stream.info.sampleRate > 0 ? static_cast<double>(stream.info.sampleRate) : 44100.0;
  const int root = 60;
  const int64_t lengthTicks = static_cast<int64_t>(std::llround(static_cast<double>(frames) / sampleRate * 240.0));

  // Two PCM samples: the left and right channels, loop points kept in frames.
  for (int channel = 0; channel < 2; ++channel) {
    GcNativeSample sample;
    sample.id = channel == 0 ? "gc:stream:L" : "gc:stream:R";
    sample.pcm.resize(frames);
    for (std::size_t i = 0; i < frames; ++i) {
      const std::size_t index = i * channels + static_cast<std::size_t>(channel < static_cast<int>(channels) ? channel : 0);
      const float value = stream.pcm[index];
      sample.pcm[i] = static_cast<std::int16_t>(std::clamp(value, -1.0F, 1.0F) * 32767.0F);
    }
    sample.looped = stream.info.loops && stream.info.loopEnd > stream.info.loopStart;
    sample.loopStart = std::min<std::size_t>(stream.info.loopStart, frames);
    sample.loopEnd = std::min<std::size_t>(stream.info.loopEnd, frames);
    sample.sampleRate = static_cast<std::uint32_t>(std::lround(sampleRate));
    sample.rootKey = root;
    song.material.samples.push_back(std::move(sample));

    hub::HubInstrument instrument;
    instrument.id = channel == 0 ? "gc:stream:L" : "gc:stream:R";
    instrument.name = name + (channel == 0 ? " L" : " R");
    instrument.regions.push_back({.lowKey = 0,
                                  .highKey = 127,
                                  .sample = song.material.samples.back().id,
                                  .volume = 1.0,
                                  .pitchRatio = 1.0,
                                  .pan = channel == 0 ? -1.0 : 1.0});
    song.schedule.instruments.push_back(std::move(instrument));

    hub::HubSample hubSample;
    hubSample.id = song.material.samples.back().id;
    hubSample.name = name;
    hubSample.encoding = "pcm_s16";
    hubSample.sampleRate = static_cast<std::uint32_t>(std::lround(sampleRate));
    hubSample.rootKey = root;
    hubSample.loop.start = static_cast<std::uint32_t>(sample.loopStart);
    hubSample.loop.end = static_cast<std::uint32_t>(sample.loopEnd);
    hubSample.loop.repeat = sample.looped;
    song.schedule.samples.push_back(std::move(hubSample));

    ScheduleTrack track;
    track.id = channel;
    track.name = name + (channel == 0 ? " L" : " R");
    ScheduleNote note;
    note.track = channel;
    note.startTick = 0;
    note.durationTicks = static_cast<std::int32_t>(std::min<int64_t>(lengthTicks, 0x7FFFFFFF));
    note.pitch = root;
    note.velocity = 1.0;
    note.program = 0;
    note.instrumentId = channel == 0 ? "gc:stream:L" : "gc:stream:R";
    track.notes.push_back(std::move(note));
    track.controls.push_back({.tick = 0,
                              .param = hub::HubLevelParam::Pan,
                              .value = channel == 0 ? -1.0 : 1.0,
                              .fadeTicks = 0});
    track.endTick = static_cast<std::int32_t>(std::min<int64_t>(lengthTicks, 0x7FFFFFFF));
    song.schedule.tracks.push_back(std::move(track));
  }
  song.schedule.ticksPerQuarter = kTicksPerQuarter;
  song.schedule.lengthTicks = static_cast<std::int32_t>(std::min<int64_t>(lengthTicks, 0x7FFFFFFF));
  song.schedule.tempoMap.push_back({.tick = 0, .bpm = kBpm});
  song.schedule.meterMap.push_back({.tick = 0, .numerator = 4, .denominator = 4});
  if (stream.info.loops && stream.info.loopEnd > stream.info.loopStart) {
    song.schedule.loop.kind = hub::HubLoopKind::Infinite;
    song.schedule.loop.startTick =
        static_cast<std::int32_t>(static_cast<double>(stream.info.loopStart) / sampleRate * 240.0);
    song.schedule.loop.endTick =
        static_cast<std::int32_t>(static_cast<double>(stream.info.loopEnd) / sampleRate * 240.0);
  }
  song.schedule.report.push_back("stream " + name + ": " + std::to_string(frames) + " frames at " +
                                 std::to_string(stream.info.sampleRate) + " Hz, " + std::to_string(channels) +
                                 " channel(s), two mono samples L/R with the stream's loop");
  return song;
}

}  // namespace akseq::play
