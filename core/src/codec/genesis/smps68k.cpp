#include "akseq/codec/genesis/smps68k.h"

#include "akseq/config/fm_patch.h"
#include "akseq/play/akao_bank.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <map>
#include <set>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

namespace akseq::codec::genesis {
namespace {

constexpr std::uint32_t kMusicIndexPointer = 0x71998;
constexpr std::uint32_t kSfxIndexPointer = 0x7199c;
constexpr std::uint32_t kSpecialIndexPointer = 0x71994;
constexpr int kSfxCount = 48;
constexpr int kMusicCount = 19;
constexpr double kSfxTicksPerSecond = 96.0;  // 48 ppqn at 120 BPM (kTempoPeriod = 25801)
constexpr std::uint16_t kTempoPeriod = 25801;

std::int32_t sfxTickFromFrame(std::int32_t frameTick) noexcept {
  return static_cast<std::int32_t>(
      std::llround(static_cast<double>(frameTick) * kSfxTicksPerSecond / 60.0));
}

// Original SMPS 68k Type 1b coordination command operand lengths (after opcode).
constexpr std::array<std::uint8_t, 26> kFlagLengths{{
    1, 1, 1, 0, 0, 1, 1, 0, 1, 1, 1, 1, 1, 0, 0, 1,
    4, 0, 0, 1, 0, 1, 2, 4, 2, 0}};  // E0..F9

std::uint16_t readBe16(std::span<const std::uint8_t> rom, std::uint32_t at) noexcept {
  if (at + 1 >= rom.size()) return 0;
  return static_cast<std::uint16_t>((static_cast<unsigned>(rom[at]) << 8) | rom[at + 1]);
}

std::uint32_t readBe32(std::span<const std::uint8_t> rom, std::uint32_t at) noexcept {
  if (at + 3 >= rom.size()) return 0;
  return (static_cast<std::uint32_t>(rom[at]) << 24) |
         (static_cast<std::uint32_t>(rom[at + 1]) << 16) |
         (static_cast<std::uint32_t>(rom[at + 2]) << 8) | static_cast<std::uint32_t>(rom[at + 3]);
}

std::uint32_t sfxAddress(std::span<const std::uint8_t> rom, int index) noexcept {
  if (index == kSfxCount) {
    const std::uint32_t specialList = readBe32(rom, kSpecialIndexPointer);
    return specialList < rom.size() ? readBe32(rom, specialList) : 0;
  }
  const std::uint32_t table = readBe32(rom, kSfxIndexPointer);
  if (index < 0 || index >= kSfxCount || table >= rom.size()) return 0;
  return readBe32(rom, table + static_cast<std::uint32_t>(index) * 4);
}

struct DecodedNote {
  std::int32_t tick = 0;
  std::int32_t duration = 1;
  int pitch = 60;
  int instrument = 0;
  bool psgNoise = false;
  int psgNoiseArg = 0;
};

struct DecodedTrack {
  bool psg = false;
  int pitchOffset = 0;
  int maxFmInstrument = 0;
  int endTick = 0;
  bool ok = false;
  std::vector<DecodedNote> notes;
};

int notePitch(int noteByte, int pitchOffset, int transpose) noexcept {
  return std::clamp(noteByte - 0x81 + pitchOffset + transpose, 0, 127);
}

DecodedTrack decodeTrack(std::span<const std::uint8_t> rom, std::uint32_t start, bool psg,
                         int pitchOffset) {
  DecodedTrack out;
  out.psg = psg;
  out.pitchOffset = pitchOffset;
  if (start >= rom.size()) return out;
  std::uint32_t pc = start;
  std::int32_t tick = 0;
  int div = 1;  // SFX have no header tempo divider; a duration byte is one frame.
  int transpose = 0;
  int instrument = 0;
  bool noise = false;
  int noiseArg = 0;
  bool haveNote = false;
  std::int32_t noteStart = 0;
  int notePitchValue = 0;
  std::array<std::uint8_t, 8> loops{};
  std::vector<std::uint32_t> returnStack;
  int steps = 0;
  auto closeNote = [&](std::int32_t endTick) {
    if (!haveNote) return;
    DecodedNote n;
    n.tick = noteStart;
    n.duration = std::max<std::int32_t>(1, endTick - noteStart);
    n.pitch = notePitchValue;
    n.instrument = instrument;
    n.psgNoise = psg && noise;
    n.psgNoiseArg = noiseArg;
    out.notes.push_back(n);
    haveNote = false;
  };
  // A generous but finite guard: real SFX streams are tiny even with loops.
  while (steps++ < 200000 && pc < rom.size()) {
    const std::uint8_t x = rom[pc++];
    if (x < 0x80) {
      tick += static_cast<std::int32_t>(x) * div;
      continue;
    }
    if (x == 0x80) {
      closeNote(tick);
      continue;
    }
    if (x < 0xE0) {
      closeNote(tick);
      haveNote = true;
      noteStart = tick;
      notePitchValue = notePitch(x, psg ? pitchOffset : 0, transpose);
      continue;
    }
    if (x > 0xF9) {
      closeNote(tick);
      out.ok = false;
      out.endTick = tick;
      return out;
    }
    const int length = kFlagLengths[x - 0xE0];
    if (pc + static_cast<std::uint32_t>(length) > rom.size()) {
      closeNote(tick);
      out.ok = false;
      out.endTick = tick;
      return out;
    }
    const std::uint32_t p = pc - 1;  // opcode address
    const std::uint8_t* arg = rom.data() + pc;
    switch (x) {
      case 0xE3:
        closeNote(tick);
        if (!returnStack.empty()) {
          pc = returnStack.back();
          returnStack.pop_back();
          continue;
        }
        out.ok = true;
        out.endTick = tick;
        return out;
      case 0xE4:
      case 0xEE:
      case 0xF2:
        closeNote(tick);
        out.ok = true;
        out.endTick = tick;
        return out;
      case 0xE5:
        div = arg[0];
        break;
      case 0xE9:
        transpose = static_cast<int>(static_cast<std::int8_t>(arg[0]));
        break;
      case 0xEF:
        instrument = arg[0];
        out.maxFmInstrument = std::max(out.maxFmInstrument, instrument);
        break;
      case 0xF3:
        noise = (arg[0] & 0xF0) == 0xE0;
        noiseArg = arg[0] & 0x07;
        break;
      case 0xF6:
        pc = p + 2 + static_cast<std::int16_t>(readBe16(rom, p + 1));
        continue;
      case 0xF8:
        returnStack.push_back(pc + static_cast<std::uint32_t>(length));
        pc = p + 2 + static_cast<std::int16_t>(readBe16(rom, p + 1));
        continue;
      case 0xF7: {
        const std::uint8_t loopId = arg[0] & 0x07u;
        if (loops[loopId] == 0) loops[loopId] = arg[1];
        loops[loopId] = static_cast<std::uint8_t>(loops[loopId] - 1);
        if (loops[loopId] != 0) {
          pc = p + 4 + static_cast<std::int16_t>(readBe16(rom, p + 3));
          continue;
        }
        break;
      }
      default:
        break;
    }
    pc += static_cast<std::uint32_t>(length);
  }
  closeNote(tick);
  out.endTick = tick;
  out.ok = steps < 200000;
  return out;
}

config::FmPatch voicePatch(std::span<const std::uint8_t> rom, std::uint32_t base, int voice) {
  config::FmPatch patch;
  const std::uint32_t at = base + static_cast<std::uint32_t>(voice) * 25u;
  if (at + 25 > rom.size()) return patch;
  const std::uint8_t* v = rom.data() + at;
  // The converter's operator order `{0,2,1,3}` maps SMPS 68k's operator
  // storage to the logical S1,S2,S3,S4 order our FmPatch uses.
  static constexpr std::array<unsigned, 4> kOrder{{0, 2, 1, 3}};
  patch.algorithm = v[0] & 7u;
  patch.feedback = (v[0] >> 3) & 7u;
  for (unsigned op = 0; op < 4; ++op) {
    const unsigned s = kOrder[op];
    config::FmOperator& o = patch.operators[op];
    o.mul = v[1 + s] & 0x0Fu;
    o.detune = (v[1 + s] >> 4) & 0x07u;
    o.rateScaling = (v[5 + s] >> 6) & 0x03u;
    o.attackRate = v[5 + s] & 0x1Fu;
    o.amplitudeModulation = (v[9 + s] & 0x80u) != 0;
    o.decayRate = v[9 + s] & 0x1Fu;
    o.sustainRate = v[13 + s] & 0x1Fu;
    o.sustainLevel = (v[17 + s] >> 4) & 0x0Fu;
    o.releaseRate = v[17 + s] & 0x0Fu;
    o.totalLevel = v[21 + s] & 0x7Fu;
    o.ssgEg = 0;
  }
  return patch;
}

struct DecodedSfx {
  std::uint32_t source = 0;
  int trackCount = 0;
  std::vector<DecodedTrack> tracks;
  bool valid = false;
};

DecodedSfx decodeSfx(std::span<const std::uint8_t> rom, int index) {
  DecodedSfx sfx;
  sfx.source = sfxAddress(rom, index);
  if (sfx.source + 64 >= rom.size()) return sfx;
  sfx.trackCount = rom[sfx.source + 3];
  if (sfx.trackCount < 1 || sfx.trackCount > 6) return sfx;
  bool allOk = true;
  for (int i = 0; i < sfx.trackCount; ++i) {
    const std::uint32_t header = sfx.source + 4 + static_cast<std::uint32_t>(i) * 6;
    if (header + 6 > rom.size()) return sfx;
    const std::uint8_t id = rom[header + 1];
    const bool psg = (id & 0x80u) != 0;
    const std::uint32_t trackStart = sfx.source + readBe16(rom, header + 2);
    const int offset = psg ? static_cast<int>(static_cast<std::int8_t>(rom[header + 4])) : 0;
    DecodedTrack track = decodeTrack(rom, trackStart, psg, offset);
    allOk = allOk && track.ok;
    sfx.tracks.push_back(std::move(track));
  }
  sfx.valid = allOk;
  return sfx;
}

Sonic1SfxEntry describeSfx(std::span<const std::uint8_t> rom, int index) {
  Sonic1SfxEntry entry;
  entry.index = index;
  entry.title = index == kSfxCount ? "Special SFX 49" : "Sonic 1 SFX " + std::to_string(index + 1);
  entry.address = sfxAddress(rom, index);
  const DecodedSfx sfx = decodeSfx(rom, index);
  entry.tracks = sfx.trackCount;
  entry.valid = sfx.valid;
  for (const DecodedTrack& track : sfx.tracks) {
    if (track.psg) ++entry.psgTracks;
    else ++entry.fmTracks;
    entry.notes += static_cast<int>(track.notes.size());
    entry.durationTicks = std::max(entry.durationTicks, track.endTick);
  }
  return entry;
}

}  // namespace

bool isSonic1Rom(std::span<const std::uint8_t> rom) noexcept {
  if (rom.size() < 0x80000) return false;
  const std::uint32_t music = readBe32(rom, kMusicIndexPointer);
  const std::uint32_t sfx = readBe32(rom, kSfxIndexPointer);
  if (music == 0 || sfx == 0) return false;
  if (music + static_cast<std::uint32_t>(kMusicCount) * 4 > rom.size()) return false;
  if (sfx + static_cast<std::uint32_t>(kSfxCount) * 4 > rom.size()) return false;
  for (int i = 0; i < kSfxCount; ++i) {
    const std::uint32_t p = readBe32(rom, sfx + static_cast<std::uint32_t>(i) * 4);
    if (p < 0x70000 || p + 16 >= rom.size()) return false;
    if (rom[p + 3] < 1 || rom[p + 3] > 6) return false;
  }
  return true;
}

std::vector<Sonic1SfxEntry> scanSonic1Sfx(std::span<const std::uint8_t> rom) {
  std::vector<Sonic1SfxEntry> rows;
  if (!isSonic1Rom(rom)) return rows;
  rows.reserve(kSfxCount + 1);
  for (int i = 0; i <= kSfxCount; ++i) rows.push_back(describeSfx(rom, i));
  return rows;
}

base::Result<driver::ImportedSong> importSonic1Sfx(std::span<const std::uint8_t> rom, int index) {
  if (!isSonic1Rom(rom) || index < 0 || index > kSfxCount) {
    return {.value = {},
            .error = {base::Code::UnsupportedValue,
                      "Sonic 1 SFX: index is not in the 49-entry SFX pointer table"}};
  }
  DecodedSfx sfx = decodeSfx(rom, index);
  if (!sfx.valid || sfx.tracks.empty()) {
    return {.value = {},
            .error = {base::Code::UnsupportedValue,
                      "Sonic 1 SFX: the stream did not end cleanly under the Type 1b decoder"}};
  }
  const Sonic1SfxEntry info = describeSfx(rom, index);
  const std::uint32_t voiceBase = static_cast<std::uint32_t>(
      static_cast<std::int64_t>(sfx.source) +
      static_cast<std::int16_t>(readBe16(rom, sfx.source)));

  driver::ImportedSong song;
  auto& sequence = song.sequence;
  sequence.driver = codec::akao::SourceDriver::Akao;
  sequence.ppqn = 48;
  sequence.id = 0x5346;  // "SF"
  int maxTick = 0;
  for (const DecodedTrack& track : sfx.tracks) maxTick = std::max(maxTick, track.endTick);
  const std::int32_t totalTick = std::max<std::int32_t>(1, sfxTickFromFrame(maxTick));
  // Image-less model: `length` is an AKAO byte length, not a tick count (see genesis_import.cpp).

  play::AkaoBank bank;
  config::InstrumentModel model;
  std::map<std::pair<int, bool>, int> fmRows;      // voice / noise => row
  std::map<int, int> toneRows;                     // source channel => row
  int psgChannel = 0;
  int fmChannel = 0;

  auto addRow = [&](const config::GenesisPatch& patch, const std::string& name) -> int {
    const int row = static_cast<int>(bank.articulations.size());
    play::AkaoArticulation articulation;
    articulation.unityKey = 69;
    articulation.storedRateHz = 44100;
    articulation.sourceDirSlot = 0xFFFF;
    bank.articulations.push_back(articulation);
    bank.articulationNames.push_back(name);
    bank.articulationSources.push_back("Sonic 1 SMPS 68k SFX");
    bank.genesisPatches.push_back(patch);
    bank.sourcePcm.emplace_back();
    bank.programMap.push_back(row);
    config::Sample sample;
    sample.id = row;
    sample.name = name;
    sample.source = "Sonic 1 SMPS 68k SFX";
    model.samples.push_back(std::move(sample));
    config::Instrument instrument;
    instrument.program = row;
    instrument.name = name;
    instrument.source = "Sonic 1 SMPS 68k SFX";
    instrument.samples.push_back(row);
    instrument.hasFm = patch.hasFm;
    instrument.fmPatch = patch.fm;
    model.instruments.push_back(std::move(instrument));
    return row;
  };

  int trackSerial = 0;
  for (std::size_t ti = 0; ti < sfx.tracks.size(); ++ti) {
    const DecodedTrack& decoded = sfx.tracks[ti];
    if (decoded.notes.empty()) continue;
    codec::akao::Track track;
    track.voiceKind = decoded.psg ? codec::akao::VoiceKind::Melodic : codec::akao::VoiceKind::Melodic;
    track.endTick = totalTick;
    std::vector<codec::akao::Event> events;
    int lastProgram = -1;
    for (const DecodedNote& note : decoded.notes) {
      const int row = [&]() -> int {
        if (decoded.psg) {
          if (note.psgNoise) {
            const int key = -1;
            auto it = fmRows.find({note.psgNoiseArg, true});
            if (it != fmRows.end()) return it->second;
            config::GenesisPatch p;
            p.kind = config::GenesisVoiceKind::PsgNoise;
            p.psgNoiseControl = static_cast<std::uint8_t>(note.psgNoiseArg & 7);
            p.sourceChannel = 3;
            const int made = addRow(p, "SFX PSG noise " + std::to_string(note.psgNoiseArg & 7));
            fmRows[{key, true}] = made;
            return made;
          }
          auto it = toneRows.find(psgChannel);
          if (it != toneRows.end()) return it->second;
          config::GenesisPatch p;
          p.kind = config::GenesisVoiceKind::PsgTone;
          p.sourceChannel = std::clamp(psgChannel, 0, 2);
          const int made = addRow(p, "SFX PSG tone " + std::to_string(psgChannel + 1));
          toneRows[psgChannel] = made;
          return made;
        }
        const int voice = std::clamp(note.instrument, 0, 255);
        auto it = fmRows.find({voice, false});
        if (it != fmRows.end()) return it->second;
        config::GenesisPatch p;
        p.kind = config::GenesisVoiceKind::Fm;
        p.hasFm = true;
        p.fm = voicePatch(rom, voiceBase, voice);
        p.sourceChannel = fmChannel % 3;
        const int made = addRow(p, "SFX voice " + std::to_string(voice + 1));
        fmRows[{voice, false}] = made;
        return made;
      }();
      const std::int32_t start = sfxTickFromFrame(note.tick);
      const std::int32_t end = sfxTickFromFrame(note.tick + note.duration);
      const std::int32_t duration = std::max(1, end - start);
      if (row != lastProgram) {
        codec::akao::Event program;
        program.tick = start;
        program.opcode = 0xA1;
        program.category = codec::akao::Category::Control;
        program.mnemonic = "ProgramChange";
        program.operandBytes = 1;
        program.raw = {static_cast<std::uint8_t>(row), 0, 0};
        program.operand = row;
        events.push_back(program);
        lastProgram = row;
      }
      codec::akao::Event ev;
      ev.tick = start;
      ev.opcode = 0x80;
      ev.category = codec::akao::Category::Note;
      ev.mnemonic = "Note";
      ev.key = std::clamp(decoded.psg && note.psgNoise ? 69 : note.pitch, 0, 127);
      ev.duration = duration;
      ev.deltaTime = duration;
      events.push_back(ev);
    }
    std::stable_sort(events.begin(), events.end(), [](const codec::akao::Event& a, const codec::akao::Event& b) {
      return a.tick < b.tick;
    });
    if (events.empty()) continue;
    if (trackSerial == 0) {
      codec::akao::Event tempo;
      tempo.tick = 0;
      tempo.opcode = 0xE8;
      tempo.category = codec::akao::Category::Tempo;
      tempo.mnemonic = "Tempo";
      tempo.operandBytes = 2;
      tempo.raw = {static_cast<std::uint8_t>(kTempoPeriod & 0xFF),
                   static_cast<std::uint8_t>((kTempoPeriod >> 8) & 0xFF), 0};
      tempo.operand = kTempoPeriod;
      events.insert(events.begin(), tempo);
    }
    codec::akao::Event end;
    end.tick = totalTick;
    end.opcode = 0xCE;
    end.category = codec::akao::Category::End;
    end.mnemonic = "End";
    events.push_back(end);
    track.events = std::move(events);
    sequence.tracks.push_back(std::move(track));
    ++trackSerial;
    if (decoded.psg) ++psgChannel;
    else ++fmChannel;
  }

  if (sequence.tracks.empty()) {
    return {.value = {},
            .error = {base::Code::NoSequence, "Sonic 1 SFX: stream produced no playable notes"}};
  }
  song.bank = std::move(bank);
  song.instrumentModel = std::move(model);
  song.bankLabel = "Sonic 1 SMPS 68k SFX bank";
  song.sourceDriverId = "genesis";
  song.versionText = "SMPS 68k Type 1b";
  song.songName = info.title;
  song.report.push_back("Sonic 1 SFX " + std::to_string(index + 1) + ": " +
                        std::to_string(info.tracks) + " track(s), " + std::to_string(info.notes) +
                        " note(s), " + std::to_string(info.durationTicks) + " source ticks");
  return {.value = std::move(song), .error = {}};
}

}  // namespace akseq::codec::genesis
