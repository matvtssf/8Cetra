// Akao Sequencer — SNES AKAO Version 1 (Final Fantasy IV / FF2us) decoder and converter.

#include "akseq/codec/snes/akao_snes_v1.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <string>

namespace akseq::codec::snes {
namespace {

using base::Code;
using base::Error;
using base::Result;

template <class T>
Result<T> fail(Code code, std::string detail, std::uint64_t offset = 0) {
  Result<T> r{};
  r.error = Error{code, std::move(detail), offset};
  return r;
}

template <class T>
Result<T> ok(T value) {
  Result<T> r{};
  r.value = std::move(value);
  return r;
}

constexpr std::uint32_t kSoundDataBase = 0x024000;

// Standard SNES duration table (at 48 PPQN)
constexpr std::array<std::uint16_t, 15> kDurationTable = {
    192, 144, 96, 72, 64, 48, 36, 32, 24, 16, 12, 8, 6, 4, 3};

// Compute CRC32
std::uint32_t calcCrc32(std::span<const std::uint8_t> data) noexcept {
  std::uint32_t crc = 0xFFFFFFFFu;
  for (std::uint8_t b : data) {
    crc ^= b;
    for (int k = 0; k < 8; ++k) {
      crc = (crc >> 1) ^ (0xEDB88320u & static_cast<std::uint32_t>(-(static_cast<std::int32_t>(crc & 1))));
    }
  }
  return ~crc;
}

std::span<const std::uint8_t> cleanRom(std::span<const std::uint8_t> raw, bool* wasHeadered = nullptr) noexcept {
  if (raw.size() % 1024 == 512) {
    if (wasHeadered) *wasHeadered = true;
    return raw.subspan(512);
  }
  if (wasHeadered) *wasHeadered = false;
  return raw;
}

std::uint32_t read24(std::span<const std::uint8_t> rom, std::size_t offset) noexcept {
  if (offset + 3 > rom.size()) return 0;
  return static_cast<std::uint32_t>(rom[offset]) |
         (static_cast<std::uint32_t>(rom[offset + 1]) << 8) |
         (static_cast<std::uint32_t>(rom[offset + 2]) << 16);
}

std::uint16_t read16(std::span<const std::uint8_t> rom, std::size_t offset) noexcept {
  if (offset + 2 > rom.size()) return 0;
  return static_cast<std::uint16_t>(rom[offset]) |
         (static_cast<std::uint16_t>(rom[offset + 1]) << 8);
}

// Convert FF4 SNES 24-bit pointer via Bank $04 mapper function
std::uint32_t addPtrOffset(std::uint32_t val) noexcept {
  const std::uint32_t low = val & 0xFF;
  const std::uint32_t midHigh = (val >> 8) & 0xFFFF;
  std::uint32_t res = 0;
  if (midHigh < 0x0040) {
    res = midHigh + 0x04C0;
  } else if (midHigh < 0x00C0) {
    res = midHigh + 0x0540;
  } else if (midHigh < 0x0140) {
    res = midHigh + 0x05C0;
  } else if (midHigh < 0x01C0) {
    res = midHigh + 0x0640;
  } else {
    res = midHigh + 0x06C0;
  }
  res &= 0xFFFF;
  const std::uint32_t fullSnes = (res << 8) | low;
  const std::uint32_t bank = (fullSnes >> 16) & 0xFF;
  const std::uint32_t addr = fullSnes & 0xFFFF;
  if (addr < 0x8000) return 0;
  return (bank * 0x8000) + (addr - 0x8000);
}

}  // namespace

std::string defaultTitleForFf4Song(int songIndex) {
  static const char* const kTitles[70] = {
      "Empty / Unused",                       // 00
      "The Red Wings",                        // 01
      "Kingdom Baron",                        // 02
      "Theme of Love",                        // 03
      "Prologue",                             // 04
      "Welcome to Our Town!",                 // 05
      "Main Theme of Final Fantasy IV",       // 06
      "Fight 1 (Battle)",                     // 07
      "Fanfare",                              // 08
      "Hello! Big Chocobo!",                  // 09
      "Chocobo-Chocobo",                      // 10
      "Into the Darkness",                    // 11
      "Battle 2 (Boss Battle)",               // 12
      "Bomb Ring",                            // 13
      "Rydia",                                // 14
      "Damcyan Castle",                       // 15
      "Sorrow",                               // 16
      "Golbez, Clad in Darkness",             // 17
      "Fabul",                                // 18
      "Canon",                                // 19
      "Samba de Chocobo",                     // 20
      "The Prelude",                          // 21
      "Troian Beauty",                        // 22
      "Mount Ordeals",                        // 23
      "Fabula Nova / Suspicion",              // 24
      "Airship",                              // 25
      "Toroia Castle",                        // 26
      "Tower of Bab-il",                      // 27
      "Somewhere in the World",               // 28
      "Land of Dwarves",                      // 29
      "King Giott's Castle",                  // 30
      "Dancing Calbrena",                     // 31
      "Tower of Zot",                         // 32
      "The Airship Enter / Red Wings Reprise",// 33
      "Melody of Lute",                       // 34
      "Surprise!",                            // 35
      "Lunar Whale",                          // 36
      "The Lunar Path",                       // 37
      "Giant's Dungeon",                      // 38
      "Within the Giant",                     // 39
      "The Decisive Battle",                  // 40
      "Final Battle",                         // 41
      "Epilogue I",                           // 42
      "Epilogue II",                          // 43
      "Ending Theme",                         // 44
      "Palom & Porom",                        // 45
      "Battle with the Four Fiends",          // 46
      "Chocobo Forest",                       // 47
      "The Origin",                           // 48
      "Baron Assault",                        // 49
      "Mystic Quest / Ambient 1",             // 50
      "Ambient 2",                            // 51
      "Ambient 3",                            // 52
      "Ending Suite Part 1",                  // 53
      "Ending Suite Part 2",                  // 54
      "Ending Suite Part 3",                  // 55
      "Inn Fanfare",                          // 56
      "Victory Fanfare",                      // 57
      "Item Acquired",                        // 58
      "Short Jingle 1",                       // 59
      "Short Jingle 2",                       // 60
      "Short Jingle 3",                       // 61
      "Fanfare 4",                            // 62
      "Fanfare 5",                            // 63
      "Fanfare 6",                            // 64
      "Sound Cue 1",                          // 65
      "Sound Cue 2",                          // 66
      "Sound Cue 3",                          // 67
      "Sound Cue 4",                          // 68
      "Sound Cue 5",                          // 69
  };

  if (songIndex >= 0 && songIndex < 70) {
    return kTitles[songIndex];
  }
  return "FF4 Song " + std::to_string(songIndex);
}

SnesRomInfo probeSnesRom(std::span<const std::uint8_t> romBytes) {
  SnesRomInfo info{};
  bool wasHeadered = false;
  const auto clean = cleanRom(romBytes, &wasHeadered);
  info.isHeadered = wasHeadered;
  if (clean.size() < 0x80000) return info;

  info.crc32 = calcCrc32(clean);
  if (clean.size() >= 0x7FC0 + 21) {
    const std::string rawTitle(reinterpret_cast<const char*>(clean.data() + 0x7FC0), 21);
    info.title = rawTitle;
  }

  // Detect FF4 J / FF2 U
  if (info.crc32 == 0x21027C5D || info.crc32 == 0xCAA15E97 ||
      info.crc32 == 0x65D0A825 || info.crc32 == 0x23084FCD ||
      info.title.find("FINAL FANTASY 4") != std::string::npos ||
      info.title.find("FINAL FANTASY 2") != std::string::npos) {
    info.valid = true;
    info.songCount = 70;
    info.sampleCount = 22;
  }

  return info;
}

std::vector<SnesSongEntry> listSnesSongs(std::span<const std::uint8_t> romBytes) {
  std::vector<SnesSongEntry> out;
  const auto rom = cleanRom(romBytes);
  if (rom.size() < kSoundDataBase + 0x20) return out;

  const std::uint32_t songScriptPtrsRaw = read24(rom, kSoundDataBase);
  const std::uint32_t songSamplesRaw = read24(rom, kSoundDataBase + 6);
  if (songScriptPtrsRaw == 0) return out;

  const std::uint32_t songScriptPtrsRom = addPtrOffset(songScriptPtrsRaw);
  const std::uint32_t songSamplesRom = addPtrOffset(songSamplesRaw);

  for (int i = 0; i < 70; ++i) {
    const std::uint32_t ptrOff = songScriptPtrsRom + i * 3;
    if (ptrOff + 3 > rom.size()) break;
    const std::uint32_t rawPtr = read24(rom, ptrOff);
    if (rawPtr == 0) continue;
    const std::uint32_t scriptRom = addPtrOffset(rawPtr);
    if (scriptRom + 2 > rom.size()) continue;

    const std::uint16_t scriptLen = read16(rom, scriptRom);
    if (scriptLen == 0) continue;

    SnesSongEntry entry;
    entry.index = i;
    entry.title = defaultTitleForFf4Song(i);
    entry.romOffset = scriptRom + 2;
    entry.length = scriptLen;

    // Read sample list for this song
    const std::uint32_t sampChunkOff = songSamplesRom + i * 32;
    if (sampChunkOff + 32 <= rom.size()) {
      for (int s = 0; s < 16; ++s) {
        const std::uint16_t sid = read16(rom, sampChunkOff + s * 2);
        if (sid != 0) entry.sampleIds.push_back(sid);
      }
    }

    out.push_back(std::move(entry));
  }

  return out;
}

base::Result<akseq::codec::akao::Sequence> decodeSnesSongToFf7(
    std::span<const std::uint8_t> romBytes,
    int songIndex,
    const SnesConvertOptions& options) {
  using namespace akseq::codec::akao;

  const auto rom = cleanRom(romBytes);
  const auto songs = listSnesSongs(rom);
  const SnesSongEntry* entry = nullptr;
  for (const auto& s : songs) {
    if (s.index == songIndex) {
      entry = &s;
      break;
    }
  }
  if (!entry) {
    return fail<Sequence>(Code::CorruptHeader, "FF4 song index not found in ROM: " + std::to_string(songIndex));
  }

  if (entry->romOffset + entry->length > rom.size() || entry->length < 16) {
    return fail<Sequence>(Code::CorruptHeader, "Invalid song script data length in ROM");
  }

  const std::span<const std::uint8_t> script(rom.data() + entry->romOffset, entry->length);

  // Read 8 track pointers (ARAM addresses)
  std::array<std::uint16_t, 8> trackPointers{};
  for (int i = 0; i < 8; ++i) {
    trackPointers[i] = read16(script, i * 2);
  }

  Sequence seq;
  seq.ppqn = kPpqn;  // 48 PPQN
  seq.reverbType = static_cast<std::uint8_t>(options.reverbType);
  seq.tracks.resize(8);

  // Set default initial tempo and reverb
  auto& track0 = seq.tracks[0].events;
  Event initTempo;
  initTempo.tick = 0;
  initTempo.opcode = 0xE8;
  initTempo.category = Category::Tempo;
  initTempo.mnemonic = "Tempo";
  initTempo.operand = 25800;  // 120 bpm default
  initTempo.raw = {static_cast<std::uint8_t>(initTempo.operand & 0xFF),
                   static_cast<std::uint8_t>((initTempo.operand >> 8) & 0xFF), 0};
  track0.push_back(initTempo);

  Event initReverb;
  initReverb.tick = 0;
  initReverb.opcode = 0xC2;
  initReverb.category = Category::Control;
  initReverb.mnemonic = "ReverbOn";
  track0.push_back(initReverb);

  // Decode each active track
  for (int trackIdx = 0; trackIdx < 8; ++trackIdx) {
    const std::uint16_t aramAddr = trackPointers[trackIdx];
    if (aramAddr < 0x2010 || aramAddr >= 0x2000 + script.size()) {
      continue;
    }

    auto& outTrack = seq.tracks[trackIdx];
    std::size_t cur = aramAddr - 0x2000;
    std::int32_t tick = 0;
    int currentOctave = 4;
    int currentProgram = -1;
    int currentVolume = 100;

    while (cur < script.size()) {
      const std::uint8_t op = script[cur++];

      // 1. Notes & Rests / Ties: 0x00 .. 0xD1
      if (op < 0xD2) {
        const int durIdx = op / 14;
        const int noteIdx = op % 14;
        const std::uint16_t delta = kDurationTable[durIdx];
        const std::uint16_t duration = static_cast<std::uint16_t>(std::max<int>(delta - 2, 1));

        Event e;
        e.offset = static_cast<std::uint32_t>(cur - 1);
        e.tick = tick;
        e.deltaTime = delta;

        if (noteIdx == 12) {
          // Rest
          e.category = Category::Rest;
          e.opcode = 0x8F;
          e.mnemonic = "Rest";
        } else if (noteIdx == 13) {
          // Tie
          e.category = Category::Tie;
          e.opcode = 0x84;
          e.mnemonic = "Tie";
          e.duration = duration;
        } else {
          // Musical Note
          e.category = Category::Note;
          e.opcode = static_cast<std::uint8_t>(noteIdx * 11 + std::min(durIdx, 10));
          e.mnemonic = "Note";
          e.duration = duration;
          e.key = std::clamp((currentOctave + 1) * 12 + noteIdx, 0, 127);
        }

        outTrack.events.push_back(e);
        tick += delta;
        continue;
      }

      // 2. Control Opcodes
      switch (op) {
        case 0xD2: {
          // Tempo fade / set: 3 operand bytes
          if (cur + 3 <= script.size()) {
            cur += 2;
            const std::uint8_t tempoVal = script[cur++];
            const double bpm = std::clamp(static_cast<double>(tempoVal) * 1.5 + 40.0, 30.0, 280.0);
            const auto period = static_cast<std::uint16_t>(std::clamp(60000000.0 / (bpm * 48.0), 1000.0, 65535.0));

            Event e;
            e.offset = static_cast<std::uint32_t>(cur - 4);
            e.tick = tick;
            e.opcode = 0xE8;
            e.category = Category::Tempo;
            e.mnemonic = "Tempo";
            e.operand = period;
            e.raw = {static_cast<std::uint8_t>(period & 0xFF), static_cast<std::uint8_t>((period >> 8) & 0xFF), 0};
            outTrack.events.push_back(e);
          }
          break;
        }
        case 0xD4: {
          // Channel volume: 1 byte
          if (cur < script.size()) {
            currentVolume = std::clamp(static_cast<int>(script[cur++]) * 127 / 100, 0, 127);
            Event e;
            e.offset = static_cast<std::uint32_t>(cur - 2);
            e.tick = tick;
            e.opcode = 0xAA;
            e.category = Category::Control;
            e.mnemonic = "Volume";
            e.operand = currentVolume;
            e.raw = {static_cast<std::uint8_t>(currentVolume), 0, 0};
            outTrack.events.push_back(e);
          }
          break;
        }
        case 0xD5: {
          // Pan: 2 bytes
          if (cur + 2 <= script.size()) {
            const int p0 = script[cur++];
            const int p1 = script[cur++];
            int pan = 64;
            if (p0 + p1 > 0) {
              pan = std::clamp(p0 * 127 / (p0 + p1), 0, 127);
            }
            Event e;
            e.offset = static_cast<std::uint32_t>(cur - 3);
            e.tick = tick;
            e.opcode = 0xA4;
            e.category = Category::Control;
            e.mnemonic = "Pan";
            e.operand = pan;
            e.raw = {static_cast<std::uint8_t>(pan), 0, 0};
            outTrack.events.push_back(e);
          }
          break;
        }
        case 0xD7: {
          // Tremolo LFO: 3 bytes
          if (cur + 3 <= script.size()) {
            cur += 3;
            Event e;
            e.offset = static_cast<std::uint32_t>(cur - 4);
            e.tick = tick;
            e.opcode = 0xB8;
            e.category = Category::Control;
            e.mnemonic = "TremoloOn";
            outTrack.events.push_back(e);
          }
          break;
        }
        case 0xD8: {
          // Vibrato LFO: 3 bytes
          if (cur + 3 <= script.size()) {
            cur += 3;
            Event e;
            e.offset = static_cast<std::uint32_t>(cur - 4);
            e.tick = tick;
            e.opcode = 0xB0;
            e.category = Category::Control;
            e.mnemonic = "VibratoOn";
            outTrack.events.push_back(e);
          }
          break;
        }
        case 0xDA: {
          // Set Octave: 1 byte
          if (cur < script.size()) {
            currentOctave = std::clamp(static_cast<int>(script[cur++]), 0, 8);
          }
          break;
        }
        case 0xDB: {
          // Program Change: 1 byte
          if (cur < script.size()) {
            const std::uint8_t rawProg = script[cur++];
            const int snesInstId = (rawProg >= 0x40) ? (rawProg - 0x40 + 1) : (rawProg + 1);

            int ff7Program = snesInstId;
            const auto it = options.instrumentMapping.find(snesInstId);
            if (it != options.instrumentMapping.end()) {
              ff7Program = it->second;
            } else {
              // Default mapping fallback for key FF4 instruments
              switch (snesInstId) {
                case 1:  ff7Program = 42; break; // strings
                case 2:  ff7Program = 18; break; // guit
                case 3:  ff7Program = 52; break; // piano
                case 4:  ff7Program = 47; break; // harp
                case 5:  ff7Program = 29; break; // organ
                case 6:  ff7Program = 49; break; // trumpet
                case 7:  ff7Program = 46; break; // flute
                case 8:  ff7Program = 12; break; // marimba
                case 9:  ff7Program = 56; break; // dbass
                case 10: ff7Program = 45; break; // timpani
                case 11: ff7Program = 51; break; // bpianostr
                default:
                  if (snesInstId >= 12 && snesInstId <= 22) {
                    ff7Program = 0; // drum kit
                  } else {
                    ff7Program = snesInstId;
                  }
                  break;
              }
            }

            currentProgram = ff7Program;
            Event e;
            e.offset = static_cast<std::uint32_t>(cur - 2);
            e.tick = tick;
            e.opcode = 0xA1;
            e.category = Category::Control;
            e.mnemonic = "ProgramChange";
            e.operand = currentProgram;
            e.raw = {static_cast<std::uint8_t>(currentProgram), 0, 0};
            outTrack.events.push_back(e);
          }
          break;
        }
        case 0xDC: {
          // Volume envelope mode: 1 byte
          if (cur < script.size()) {
            const std::uint8_t envMode = script[cur++];
            if (options.convertSwellsToExpressionFade && envMode > 0) {
              // Emit dynamic expression fade-in
              Event e;
              e.offset = static_cast<std::uint32_t>(cur - 2);
              e.tick = tick;
              e.opcode = 0xA9;
              e.category = Category::Control;
              e.mnemonic = "ExpressionFade";
              e.raw = {24, 127, 0}; // 24 ticks ramp up to 127
              outTrack.events.push_back(e);
            }
          }
          break;
        }
        case 0xDD: {
          // GAIN Release rate: 1 byte
          if (cur < script.size()) {
            ++cur;
          }
          break;
        }
        case 0xDE: {
          // Duration rate: 1 byte
          if (cur < script.size()) {
            ++cur;
          }
          break;
        }
        case 0xDF: {
          // Fine tuning / noise: 1 byte
          if (cur < script.size()) {
            ++cur;
          }
          break;
        }
        case 0xE0: {
          // Counted loop start: 1 byte
          if (cur < script.size()) {
            const int count = script[cur++];
            Event e;
            e.offset = static_cast<std::uint32_t>(cur - 2);
            e.tick = tick;
            e.opcode = 0xC8;
            e.category = Category::Control;
            e.mnemonic = "Loop";
            e.operand = count;
            e.raw = {static_cast<std::uint8_t>(count), 0, 0};
            outTrack.events.push_back(e);
          }
          break;
        }
        case 0xE1: {
          // Octave up
          ++currentOctave;
          break;
        }
        case 0xE2: {
          // Octave down
          --currentOctave;
          break;
        }
        case 0xEA: {
          // Echo On -> ReverbOn
          Event e;
          e.offset = static_cast<std::uint32_t>(cur - 1);
          e.tick = tick;
          e.opcode = 0xC2;
          e.category = Category::Control;
          e.mnemonic = "ReverbOn";
          outTrack.events.push_back(e);
          break;
        }
        case 0xEB: {
          // Echo Off -> ReverbOff
          Event e;
          e.offset = static_cast<std::uint32_t>(cur - 1);
          e.tick = tick;
          e.opcode = 0xC3;
          e.category = Category::Control;
          e.mnemonic = "ReverbOff";
          outTrack.events.push_back(e);
          break;
        }
        case 0xF0: {
          // Counted loop end
          Event e;
          e.offset = static_cast<std::uint32_t>(cur - 1);
          e.tick = tick;
          e.opcode = 0xC9;
          e.category = Category::Control;
          e.mnemonic = "LoopEnd";
          outTrack.events.push_back(e);
          break;
        }
        case 0xF2: {
          // Volume fade: 3 bytes (length_ticks, target_vol)
          if (cur + 3 <= script.size()) {
            const int lenTicks = read16(script, cur);
            cur += 2;
            const int targetVol = std::clamp(static_cast<int>(script[cur++]) * 127 / 100, 0, 127);
            if (options.convertSwellsToExpressionFade) {
              Event e;
              e.offset = static_cast<std::uint32_t>(cur - 4);
              e.tick = tick;
              e.opcode = 0xA9;
              e.category = Category::Control;
              e.mnemonic = "ExpressionFade";
              e.raw = {static_cast<std::uint8_t>(std::clamp(lenTicks, 1, 255)),
                       static_cast<std::uint8_t>(targetVol), 0};
              outTrack.events.push_back(e);
            }
          }
          break;
        }
        case 0xF3: {
          // Pan fade: 3 bytes
          if (cur + 3 <= script.size()) {
            cur += 3;
          }
          break;
        }
        case 0xF1:
        case 0xF7:
        case 0xF8:
        case 0xF9:
        case 0xFA:
        case 0xFB:
        case 0xFC:
        case 0xFD:
        case 0xFE:
        case 0xFF: {
          // End of track
          cur = script.size();
          break;
        }
        default:
          // Skip unsupported opcodes
          break;
      }
    }
  }

  return ok(std::move(seq));
}

}  // namespace akseq::codec::snes
