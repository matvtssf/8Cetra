#include "akseq/codec/genesis/stream_import.h"

#include "akseq/config/fm_patch.h"
#include "akseq/play/akao_bank.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <string>
#include <string_view>
#include <utility>

namespace akseq::codec::genesis {
namespace {

constexpr double kFreqV1 = 0x43D1;
constexpr double kClockPer8 = 33868800.0 / 8.0;
constexpr double kPeriodUnits = 48.0 * 65536.0 * (kFreqV1 / kClockPer8);
constexpr std::uint16_t kTempoPeriod = 25801;  // ~120.0 BPM at 48 ppqn
constexpr double kTicksPerSecond = (static_cast<double>(kTempoPeriod) * 60.0 / kPeriodUnits) * 48.0 / 60.0;

std::uint16_t le16(std::span<const std::uint8_t> b, std::size_t at) noexcept {
  return static_cast<std::uint16_t>(b[at]) |
         static_cast<std::uint16_t>(static_cast<unsigned>(b[at + 1]) << 8);
}

std::uint32_t le32(std::span<const std::uint8_t> b, std::size_t at) noexcept {
  return static_cast<std::uint32_t>(b[at]) |
         (static_cast<std::uint32_t>(b[at + 1]) << 8) |
         (static_cast<std::uint32_t>(b[at + 2]) << 16) |
         (static_cast<std::uint32_t>(b[at + 3]) << 24);
}

}  // namespace

base::Result<std::vector<std::int16_t>> decodePcmWavForStream(
    std::span<const std::uint8_t> bytes, std::uint32_t* sampleRate, int* channelsOut) {
  if (bytes.size() < 44 || std::string_view(reinterpret_cast<const char*>(bytes.data()), 4) != "RIFF" ||
      std::string_view(reinterpret_cast<const char*>(bytes.data() + 8), 4) != "WAVE") {
    return {.value = {}, .error = {base::Code::CorruptHeader, "streamed PCM: not a RIFF/WAVE file"}};
  }
  int format = 0;
  int channels = 0;
  int bits = 0;
  std::uint32_t rate = 0;
  std::size_t dataAt = 0;
  std::size_t dataLen = 0;
  bool haveData = false;
  std::size_t pos = 12;
  while (pos + 8 <= bytes.size()) {
    const std::string_view id(reinterpret_cast<const char*>(bytes.data() + pos), 4);
    const std::uint32_t size = le32(bytes, pos + 4);
    const std::size_t body = pos + 8;
    if (id == "fmt " && size >= 16 && body + 16 <= bytes.size()) {
      format = le16(bytes, body);
      channels = le16(bytes, body + 2);
      rate = le32(bytes, body + 4);
      bits = le16(bytes, body + 14);
    } else if (id == "data") {
      dataAt = body;
      dataLen = std::min<std::size_t>(size, bytes.size() - body);
      haveData = true;
    }
    pos = body + static_cast<std::size_t>(size) + (size & 1u);
  }
  if (format != 1 || channels < 1 || channels > 8 || (bits != 8 && bits != 16) || !haveData ||
      dataLen == 0 || rate < 1000 || rate > 192000) {
    return {.value = {},
            .error = {base::Code::UnsupportedValue,
                      "streamed PCM: WAV must be 8/16-bit RIFF PCM with a valid rate and data chunk"}};
  }
  const std::size_t bytesPerFrame = static_cast<std::size_t>(bits / 8) * static_cast<std::size_t>(channels);
  const std::size_t frames = dataLen / bytesPerFrame;
  std::vector<std::int16_t> pcm;
  pcm.reserve(frames);
  for (std::size_t i = 0; i < frames; ++i) {
    int sum = 0;
    for (int channel = 0; channel < channels; ++channel) {
      const std::size_t at = dataAt + i * bytesPerFrame + static_cast<std::size_t>(channel * (bits / 8));
      sum += bits == 8 ? (static_cast<int>(bytes[at]) - 128) * 256
                       : static_cast<std::int16_t>(le16(bytes, at));
    }
    pcm.push_back(static_cast<std::int16_t>(sum / channels));
  }
  if (sampleRate != nullptr) *sampleRate = rate;
  if (channelsOut != nullptr) *channelsOut = channels;
  return {.value = std::move(pcm), .error = {}};
}

base::Result<driver::ImportedSong> importGenesisStreamedWav(
    std::span<const std::uint8_t> bytes, const std::string& title, double maxSeconds,
    GenesisStreamImportReport* report) {
  std::uint32_t rate = 0;
  int channels = 1;
  auto decoded = decodePcmWavForStream(bytes, &rate, &channels);
  if (!decoded.ok()) return {.value = {}, .error = decoded.error};
  auto imported = importGenesisStreamedPcm(std::move(decoded.value), rate, title, maxSeconds, report);
  if (imported.ok() && report != nullptr) report->channels = channels;
  return imported;
}

base::Result<driver::ImportedSong> importGenesisStreamedPcm(
    std::vector<std::int16_t> pcm, std::uint32_t sampleRate, const std::string& title,
    double maxSeconds, GenesisStreamImportReport* report) {
  if (sampleRate < 1000 || sampleRate > 192000) {
    return {.value = {},
            .error = {base::Code::UnsupportedValue, "streamed PCM: sample rate is outside 1..192 kHz"}};
  }
  if (pcm.empty()) {
    return {.value = {}, .error = {base::Code::CorruptHeader, "streamed PCM: no source samples"}};
  }
  if (maxSeconds > 0.0) {
    const std::size_t limit = static_cast<std::size_t>(
        std::max<std::uint64_t>(1, static_cast<std::uint64_t>(
                                        std::llround(maxSeconds * static_cast<double>(sampleRate)))));
    if (pcm.size() > limit) pcm.resize(limit);
  }
  const std::int32_t durationTicks = std::max<std::int32_t>(
      1, static_cast<std::int32_t>(std::llround(static_cast<double>(pcm.size()) /
                                                static_cast<double>(sampleRate) * kTicksPerSecond)));

  driver::ImportedSong song;
  auto& sequence = song.sequence;
  sequence.driver = codec::akao::SourceDriver::Akao;
  sequence.ppqn = 48;
  sequence.id = 0x5354;  // "ST"
  // Image-less model: `length` is an AKAO byte length, not a tick count (see genesis_import.cpp).
  sequence.tracks.resize(1);
  auto& track = sequence.tracks[0];
  track.voiceKind = codec::akao::VoiceKind::Melodic;
  track.endTick = durationTicks;
  codec::akao::Event tempo;
  tempo.tick = 0;
  tempo.opcode = 0xE8;
  tempo.category = codec::akao::Category::Tempo;
  tempo.mnemonic = "Tempo";
  tempo.operandBytes = 2;
  tempo.raw = {static_cast<std::uint8_t>(kTempoPeriod & 0xFF),
               static_cast<std::uint8_t>((kTempoPeriod >> 8) & 0xFF), 0};
  tempo.operand = kTempoPeriod;
  track.events.push_back(tempo);
  codec::akao::Event program;
  program.tick = 0;
  program.opcode = 0xA1;
  program.category = codec::akao::Category::Control;
  program.mnemonic = "ProgramChange";
  program.operandBytes = 1;
  program.raw = {0, 0, 0};
  program.operand = 0;
  track.events.push_back(program);
  codec::akao::Event note;
  note.tick = 0;
  note.opcode = 0x80;
  note.category = codec::akao::Category::Note;
  note.mnemonic = "Note";
  note.key = 69;
  note.duration = durationTicks;
  note.deltaTime = durationTicks;
  track.events.push_back(note);
  codec::akao::Event end;
  end.tick = durationTicks;
  end.opcode = 0xCE;
  end.category = codec::akao::Category::End;
  end.mnemonic = "End";
  track.events.push_back(end);

  play::AkaoBank bank;
  play::AkaoArticulation articulation;
  articulation.unityKey = 69;
  articulation.storedRateHz = sampleRate;
  articulation.sourceDirSlot = 0xFFFF;
  bank.articulations.push_back(articulation);
  bank.articulationNames = {title};
  bank.articulationSources = {"Streamed PCM audio"};
  bank.programMap = {0};
  config::GenesisPatch patch;
  patch.kind = config::GenesisVoiceKind::Stream;
  patch.sourceChannel = -1;
  bank.genesisPatches.push_back(patch);
  play::AkaoBank::SourcePcm sourcePcm;
  sourcePcm.pcm = std::move(pcm);
  sourcePcm.sampleRate = sampleRate;
  sourcePcm.rootKey = 69;
  sourcePcm.looped = false;
  const std::uint64_t frames = sourcePcm.pcm.size();
  bank.sourcePcm.push_back(std::move(sourcePcm));

  song.bank = std::move(bank);
  song.bankLabel = "Streamed PCM audio";
  song.sourceDriverId = "segacd";
  song.versionText = "Streamed PCM (RIFF/WAVE)";
  song.songName = title;
  song.report.push_back("Stream: decoded " + std::to_string(frames) + " mono PCM frames at " +
                        std::to_string(sampleRate) + " Hz into one " +
                        std::to_string(durationTicks) + "-tick Stream track");
  song.report.push_back("Streamed audio is a separate Stream row, not an RF5C164 instrument or a CD-DA Cda row");
  if (report != nullptr) {
    report->sampleRate = sampleRate;
    report->frames = frames;
    report->channels = 1;
    report->durationTicks = durationTicks;
  }
  return {.value = std::move(song), .error = {}};
}

}  // namespace akseq::codec::genesis
