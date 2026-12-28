#include "akseq/codec/genesis/cda_import.h"

#include "akseq/codec/n64/conker_mp3.h"
#include "akseq/config/fm_patch.h"
#include "akseq/play/akao_bank.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <span>
#include <string>
#include <utility>

namespace akseq::codec::genesis {
namespace {

constexpr double kFreqV1 = 0x43D1;
constexpr double kClockPer8 = 33868800.0 / 8.0;
constexpr double kPeriodUnits = 48.0 * 65536.0 * (kFreqV1 / kClockPer8);
constexpr std::uint16_t kTempoPeriod = 25801;  // ~120.0 BPM at 48 ppqn
constexpr double kTicksPerSecond = (static_cast<double>(kTempoPeriod) * 60.0 / kPeriodUnits) * 48.0 / 60.0;

bool isMp3Frame(std::span<const std::uint8_t> bytes) {
  return bytes.size() >= 4 && bytes[0] == 0xFF && (bytes[1] & 0xE0) == 0xE0;
}

}  // namespace

base::Result<driver::ImportedSong> importGenesisCda(std::span<const std::uint8_t> bytes,
                                                    const std::string& title, double maxSeconds,
                                                    GenesisCdaImportReport* report) {
  // ID3v2 is metadata before the first frame.  The shared MP3 walker starts at
  // a frame, so skip a well-formed ID3v2 tag here; an ID3v1 trailer is simply
  // left as trailing bytes and the walker ignores it.
  std::span<const std::uint8_t> stream = bytes;
  if (stream.size() >= 10 && stream[0] == 'I' && stream[1] == 'D' && stream[2] == '3') {
    const std::size_t tagSize = 10u + (static_cast<std::size_t>(stream[6] & 0x7Fu) << 21) +
                                (static_cast<std::size_t>(stream[7] & 0x7Fu) << 14) +
                                (static_cast<std::size_t>(stream[8] & 0x7Fu) << 7) +
                                static_cast<std::size_t>(stream[9] & 0x7Fu);
    if (tagSize < stream.size()) stream = stream.subspan(tagSize);
  }
  if (!isMp3Frame(stream)) {
    return {.value = {},
            .error = {base::Code::CorruptHeader,
                      "CD audio: no MPEG Layer III frame at the start of the sidecar"
                      " (after an optional ID3v2 tag)"}};
  }
  auto decoded = codec::n64::decodeConkerMp3Stream(stream);
  if (!decoded.ok()) return {.value = {}, .error = decoded.error};
  codec::n64::ConkerMp3Pcm& mp3 = decoded.value;
  if (mp3.sampleRate <= 0 || mp3.pcm.empty()) {
    return {.value = {},
            .error = {base::Code::CorruptHeader, "CD audio: the sidecar decoded no PCM"}};
  }
  std::size_t frames = mp3.pcm.size();
  if (maxSeconds > 0.0) {
    const std::size_t limit = static_cast<std::size_t>(
        std::max<std::uint64_t>(1, static_cast<std::uint64_t>(
                                        std::llround(maxSeconds * static_cast<double>(mp3.sampleRate)))));
    frames = std::min(frames, limit);
    mp3.pcm.resize(frames);
  }
  const std::int32_t durationTicks = std::max<std::int32_t>(
      1, static_cast<std::int32_t>(std::llround(static_cast<double>(frames) /
                                                static_cast<double>(mp3.sampleRate) * kTicksPerSecond)));

  driver::ImportedSong song;
  auto& sequence = song.sequence;
  sequence.driver = codec::akao::SourceDriver::Akao;
  sequence.ppqn = 48;
  sequence.id = 0x4344;  // "CD"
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
  articulation.storedRateHz = static_cast<std::uint32_t>(mp3.sampleRate);
  articulation.sourceDirSlot = 0xFFFF;
  bank.articulations.push_back(articulation);
  bank.articulationNames = {title};
  bank.articulationSources = {"Sega CD CD-DA"};
  bank.programMap = {0};
  config::GenesisPatch patch;
  patch.kind = config::GenesisVoiceKind::Cda;
  patch.sourceChannel = -1;
  bank.genesisPatches.push_back(patch);
  play::AkaoBank::SourcePcm pcm;
  pcm.pcm = std::move(mp3.pcm);
  pcm.sampleRate = static_cast<std::uint32_t>(mp3.sampleRate);
  pcm.rootKey = 69;
  pcm.looped = false;
  bank.sourcePcm.push_back(std::move(pcm));

  song.bank = std::move(bank);
  song.bankLabel = "Sega CD CD-DA sidecar";
  song.sourceDriverId = "segacd";
  song.versionText = "MPEG Layer III / CD-DA";
  song.songName = title;
  song.report.push_back("CDA: decoded " + std::to_string(frames) + " PCM frames at " +
                        std::to_string(mp3.sampleRate) + " Hz (" + std::to_string(mp3.sourceChannels) +
                        " source channel(s)) into one " + std::to_string(durationTicks) +
                        "-tick Cda track");
  song.report.push_back("CDA is handled as a streaming audio track, not as an RF5C164 instrument");
  if (report != nullptr) {
    report->sampleRate = mp3.sampleRate;
    report->frames = static_cast<int>(frames);
    report->channels = mp3.sourceChannels;
    report->durationTicks = durationTicks;
  }
  return {.value = std::move(song), .error = {}};
}

}  // namespace akseq::codec::genesis
