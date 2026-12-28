#include "akseq/codec/genesis/sonic_chaotix_driver.h"

#include "akseq/codec/genesis/genesis_import.h"
#include "akseq/codec/genesis/vgm.h"
#include "driver_loop.h"
#include "z80/z80.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <map>
#include <string>
#include <vector>

namespace akseq::codec::genesis {
namespace {

constexpr std::uint32_t kChaotixSoundDriver = 0x75B6A;
constexpr std::uint32_t kChaotixSoundDriverSize = 0x1000;
constexpr std::uint32_t kChaotixSoundDriverData = 0x76AAE;
constexpr std::uint32_t kChaotixSoundDriverDataSize = 0x1000;
constexpr std::uint32_t kZ80RamSize = 0x2000;
constexpr std::uint32_t kZQueue = 0x1C0A;
constexpr std::uint32_t kZMusicTempo = 0x003F;
constexpr std::uint32_t kZPwmMailbox = 0x1BF7;
constexpr int kZ80CyclesPerFrame = 3579545 / 60;

class ChaotixDriverMachine {
 public:
  explicit ChaotixDriverMachine(std::span<const std::uint8_t> rom) : rom_(rom) {
    zram_.assign(kZ80RamSize, 0);
    state_.bus.user = this;
    state_.bus.read = &ChaotixDriverMachine::read;
    state_.bus.write = &ChaotixDriverMachine::write;
    state_.bus.in = &ChaotixDriverMachine::in;
    state_.bus.out = &ChaotixDriverMachine::out;
  }
  bool loadDriver();
  bool run(int soundId, int frames, bool detectLoop, Sonic1DriverRunReport* report);
  std::vector<VgmWrite> takeWrites() { return std::move(writes_); }
  const std::vector<std::array<std::uint16_t, 4>>& pwmFrames() const { return pwmFrames_; }

 private:
  static ChaotixDriverMachine* self(void* user) { return static_cast<ChaotixDriverMachine*>(user); }
  static std::uint8_t read(void* user, std::uint16_t addr) {
    ChaotixDriverMachine* m = self(user);
    if (addr < kZ80RamSize) return m->zram_[addr];
    if (addr >= 0x8000) {
      // The 32X does not leave the Z80 banked window as plain linear ROM. Chaotix's
      // driver selects the high half (bank value 0x100) for cart ROM at 0x880000,
      // where the first 512 KiB of the cartridge is visible; the low linear ROM map
      // at 0 is still used for other banks. Bank 0x108 selects 32X SDRAM at
      // 0x840000 (the driver's PWM-mailbox window), not cartridge memory.
      const std::uint32_t at = static_cast<std::uint32_t>(m->bank_) * 0x8000u + (addr & 0x7FFFu);
      if (at >= 0x880000u && at < 0x900000u) {
        const std::size_t romAt = at - 0x880000u;
        return romAt < m->rom_.size() ? m->rom_[romAt] : 0;
      }
      if (at < 0x400000u) return at < m->rom_.size() ? m->rom_[at] : 0;
      return 0;
    }
    return 0;
  }
  static void write(void* user, std::uint16_t addr, std::uint8_t value) {
    self(user)->writeByte(addr, value);
  }
  static std::uint8_t in(void* user, std::uint16_t port) {
    (void)user;
    (void)port;
    return 0;
  }
  static void out(void* user, std::uint16_t port, std::uint8_t value) {
    (void)user;
    (void)port;
    (void)value;
  }
  void writeByte(std::uint16_t addr, std::uint8_t value);
  void addYm(int port, int reg, int value);
  void addPsg(int value);

  std::span<const std::uint8_t> rom_;
  std::vector<std::uint8_t> zram_;
  z80::State state_{};
  std::vector<VgmWrite> writes_;
  std::vector<std::array<std::uint16_t, 4>> pwmFrames_;
  std::array<std::uint8_t, 2> ymLatch_{{0, 0}};
  int bank_ = 0;
  std::uint64_t currentSample_ = 0;
  int fmWrites_ = 0;
  int psgWrites_ = 0;
};

bool ChaotixDriverMachine::loadDriver() {
  if (!isChaotixRom(rom_)) return false;
  std::copy_n(rom_.begin() + kChaotixSoundDriver, kChaotixSoundDriverSize, zram_.begin());
  std::copy_n(rom_.begin() + kChaotixSoundDriverData, kChaotixSoundDriverDataSize,
              zram_.begin() + kChaotixSoundDriverSize);
  return true;
}

void ChaotixDriverMachine::addYm(int port, int reg, int value) {
  VgmWrite write;
  write.sample = currentSample_;
  write.kind = VgmWriteKind::Ym2612;
  write.port = static_cast<std::uint8_t>(port & 1);
  write.reg = static_cast<std::uint8_t>(reg & 0xFF);
  write.value = static_cast<std::uint16_t>(value & 0xFF);
  writes_.push_back(write);
  ++fmWrites_;
}

void ChaotixDriverMachine::addPsg(int value) {
  VgmWrite write;
  write.sample = currentSample_;
  write.kind = VgmWriteKind::Sn76489;
  write.value = static_cast<std::uint16_t>(value & 0xFF);
  writes_.push_back(write);
  ++psgWrites_;
}

void ChaotixDriverMachine::writeByte(std::uint16_t addr, std::uint8_t value) {
  if (addr < kZ80RamSize) {
    zram_[addr] = value;
    return;
  }
  switch (addr) {
    case 0x4000:
      ymLatch_[0] = value;
      return;
    case 0x4002:
      ymLatch_[1] = value;
      return;
    case 0x4001:
      addYm(0, ymLatch_[0], value);
      return;
    case 0x4003:
      addYm(1, ymLatch_[1], value);
      return;
    case 0x7F11:
      addPsg(value);
      return;
    default:
      break;
  }
  if (addr >= 0x6000 && addr < 0x6100) {
    bank_ = ((bank_ >> 1) & 0xFF) | ((value & 1) << 8);
    return;
  }
}

bool ChaotixDriverMachine::run(int soundId, int frames, bool detectLoop, Sonic1DriverRunReport* report) {
  state_.cycles += 3000000;
  while (state_.cycles > 0) state_.cycles -= z80::step(&state_);
  if (state_.pc == 0 || state_.iff1 == 0) return false;
  // Mirrors the 68k request routine ($8F6E72): music fills all three request
  // slots and resets the driver's tempo byte; SFX take the first free slot.
  if (soundId >= 0x01 && soundId <= 0x29) {
    zram_[kZMusicTempo] = 0x80;
    for (std::uint32_t i = 0; i < 3; ++i) zram_[kZQueue + i] = static_cast<std::uint8_t>(soundId);
  } else if (soundId >= 0x2A && soundId <= 0x6E) {
    for (std::uint32_t i = 0; i < 3; ++i) {
      if (zram_[kZQueue + i] == 0) {
        zram_[kZQueue + i] = static_cast<std::uint8_t>(soundId);
        break;
      }
    }
  }
  DriverLoopTracker tracker(detectLoop, 4u * 44100u);
  DriverLoopResult loopResult;
  bool stopped = false;
  int framesRun = 0;
  for (int i = 0; i < frames; ++i) {
    currentSample_ = static_cast<std::uint64_t>(i) * 44100u / 60u;
    state_.irq_line = 1;
    int budget = kZ80CyclesPerFrame;
    while (budget > 0) {
      const bool willTakeInterrupt = state_.irq_line != 0 && state_.iff1 != 0 &&
                                     state_.ei_pending == 0;
      budget -= z80::step(&state_);
      if (willTakeInterrupt) {
        if (state_.pc != 0x0038) return false;
        state_.irq_line = 0;
      }
    }
    if (state_.pc == 0) return false;
    std::array<std::uint16_t, 4> pwm{};
    // The 68k VBlank routine copies 9 bytes from Z80 RAM 1BF7h (a pending
    // flag plus four big-endian voice commands) and immediately zeroes them
    // (ROM 7848h: MOVE.B (A0),D1 / MOVE.B D0,(A0)+).  Reproduce that
    // consumption so the Z80 sees the same mailbox the game does and every
    // surviving command is a genuinely new strike, not a stale held word.
    if (zram_[kZPwmMailbox] != 0) {
      for (int voice = 0; voice < 4; ++voice) {
        pwm[static_cast<std::size_t>(voice)] =
            static_cast<std::uint16_t>((static_cast<std::uint16_t>(zram_[0x1BF8 + voice * 2]) << 8) |
                                       zram_[0x1BF9 + voice * 2]);
      }
    }
    std::fill(zram_.begin() + kZPwmMailbox, zram_.begin() + kZPwmMailbox + 9, 0);
    pwmFrames_.push_back(pwm);
    framesRun = i + 1;
    if (tracker.enabled()) {
      std::vector<std::uint32_t> state;
      state.reserve(26);
      bool anyPlaying = false;
      for (int t = 0; t < 13; ++t) {
        const std::uint32_t off = 0x1C40u + static_cast<std::uint32_t>(t) * 0x30u;
        const std::uint32_t ptr = static_cast<std::uint32_t>(zram_[off + 3]) |
                                  (static_cast<std::uint32_t>(zram_[off + 4]) << 8);
        const bool playing = (zram_[off] & 0x80u) != 0;
        state.push_back(ptr);
        state.push_back(playing ? 1u : 0u);
        state.push_back(zram_[off + 9]);
        for (std::uint32_t b = 0x28; b < 0x30; ++b) state.push_back(zram_[off + b]);
        anyPlaying = anyPlaying || playing;
      }
      loopResult = tracker.observe(state, static_cast<std::uint64_t>(i + 1) * 44100u / 60u,
                                   anyPlaying);
      if (loopResult.stop) {
        stopped = true;
        break;
      }
    }
  }
  if (stopped && loopResult.looped) {
    currentSample_ = loopResult.loopEndSample;
  } else if (stopped && loopResult.ended) {
    currentSample_ = loopResult.endedSample + 11025u;
  } else {
    currentSample_ = static_cast<std::uint64_t>(frames) * 44100u / 60u;
  }
  if (report != nullptr) {
    report->updates = framesRun;
    report->fmRegisterWrites = fmWrites_;
    report->psgRegisterWrites = psgWrites_;
    report->capturedSamples = static_cast<int>(currentSample_);
    report->completed = true;
    report->looped = stopped && loopResult.looped;
    report->ended = stopped && loopResult.ended;
    report->loopStartSample = static_cast<int>(loopResult.loopStartSample);
    report->loopEndSample = static_cast<int>(loopResult.loopEndSample);
  }
  return true;
}

}  // namespace

namespace {

struct ChaotixPwmSample {
  std::uint32_t start = 0;
  std::uint32_t length = 0;
  std::uint32_t loop = 0;
  std::uint32_t step = 0;
  bool valid = false;
};

// The slave SH-2's PWM sample table lives at ROM 0x58000: 16-byte records of
// big-endian start address (in the 0x22000000 ROM window), length, loop and
// step (1/0x800 byte per PWM interrupt). The game's table ends where the
// first sample's bytes begin. Index 15h is the 64-byte silent sample.
std::vector<ChaotixPwmSample> readChaotixPwmTable(std::span<const std::uint8_t> rom) {
  constexpr std::uint32_t kTable = 0x58000;
  const auto be32 = [&](std::uint32_t at) -> std::uint32_t {
    if (static_cast<std::size_t>(at) + 4 > rom.size()) return 0;
    return (static_cast<std::uint32_t>(rom[at]) << 24) |
           (static_cast<std::uint32_t>(rom[at + 1]) << 16) |
           (static_cast<std::uint32_t>(rom[at + 2]) << 8) |
           static_cast<std::uint32_t>(rom[at + 3]);
  };
  std::vector<ChaotixPwmSample> table;
  for (std::uint32_t i = 0; i < 32; ++i) {
    const std::uint32_t at = kTable + i * 16;
    if (static_cast<std::size_t>(at) + 16 > rom.size()) break;
    ChaotixPwmSample sample;
    sample.start = be32(at) & 0x1FFFFFu;
    sample.length = be32(at + 4);
    sample.loop = be32(at + 8);
    sample.step = be32(at + 12);
    sample.valid = sample.length > 0 && sample.length < 0x100000u && sample.step > 0 &&
                   static_cast<std::size_t>(sample.start) + sample.length <= rom.size();
    if (!sample.valid) break;
    table.push_back(sample);
  }
  return table;
}

}  // namespace

bool isChaotixRom(std::span<const std::uint8_t> rom) noexcept {
  return rom.size() >= 0x300000 && rom[kChaotixSoundDriver] == 0xF3 &&
         rom[kChaotixSoundDriver + 1] == 0xF3 && rom[kChaotixSoundDriver + 2] == 0xED &&
         rom[kChaotixSoundDriver + 3] == 0x56 &&
         rom[kChaotixSoundDriver + 4] == 0xC3;
}

std::vector<int> chaotixDriverMusicIds() {
  std::vector<int> ids;
  for (int i = 0x01; i <= 0x29; ++i) ids.push_back(i);
  return ids;
}

std::vector<int> chaotixDriverSfxIds() {
  std::vector<int> ids;
  for (int i = 0x2A; i <= 0x6E; ++i) ids.push_back(i);
  return ids;
}

base::Result<driver::ImportedSong> importChaotixDriverSound(
    std::span<const std::uint8_t> rom, int soundId, double maxSeconds,
    Sonic1DriverRunReport* report) {
  if (!isChaotixRom(rom)) {
    return {.value = {},
            .error = {base::Code::CorruptHeader,
                      "Knuckles' Chaotix original driver: ROM or 0x75B6A Z80 driver signature was not recognised"}};
  }
  if (maxSeconds <= 0.0 || maxSeconds > 600.0) maxSeconds = 4.0;
  const int frames = std::max(1, static_cast<int>(std::lround(maxSeconds * 60.0)));
  ChaotixDriverMachine machine(rom);
  if (!machine.loadDriver()) {
    return {.value = {},
            .error = {base::Code::CorruptHeader,
                      "Knuckles' Chaotix original driver: the Z80 driver images could not be loaded"}};
  }
  Sonic1DriverRunReport runReport;
  const bool music = soundId >= 0x01 && soundId <= 0x29;
  if (!machine.run(soundId, frames, music, &runReport)) {
    return {.value = {},
            .error = {base::Code::UnsupportedValue,
                      "Knuckles' Chaotix original Z80 driver: execution left its VBlank/main-loop boundary"}};
  }
  VgmFile file;
  file.header.version = 0x171;
  file.header.totalSamples = static_cast<std::uint32_t>(runReport.capturedSamples);
  file.header.ym2612Clock = 7670453;
  file.header.sn76489Clock = 3579545;
  file.header.sn76489Feedback = 9;
  file.header.sn76489ShiftWidth = 16;
  // The original driver also writes the four 32X PWM-note commands at Z80
  // 0x1BF7 for the 68k to forward; declaring the 32X output family keeps the
  // target's VU profile correct. The SH-2 PWM sample player is captured from
  // the driver's command words separately from these YM/PSG writes.
  file.header.pwmClock = 23011361;
  file.writes = machine.takeWrites();
  if (runReport.looped && runReport.loopEndSample > runReport.loopStartSample) {
    file.header.loopOffset = 1;
    file.header.loopSamples =
        static_cast<std::uint32_t>(runReport.loopEndSample - runReport.loopStartSample);
  }
  const std::vector<ChaotixPwmSample> table = readChaotixPwmTable(rom);
  constexpr double kSh2Clock = 53693175.0 * 3.0 / 7.0;
  constexpr double kPwmCycle = 1047.0;  // the game's PWM cycle register at run time
  // The game sets the PWM timer to 1; the SH-2 driver waits for room in the
  // FIFO and so runs every other cycle: 11,000 interrupts a second.
  const double interrupts = kSh2Clock / (kPwmCycle - 1.0) / 2.0;
  const auto pwmRate = [&](const ChaotixPwmSample& s) {
    return interrupts * static_cast<double>(std::min<std::uint32_t>(s.step, 0x800u)) / 2048.0;
  };

  std::vector<GenesisPerformanceSample> pwmSamples;
  std::vector<GenesisPerformanceNote> pwmNotes;
  std::vector<GenesisPerformanceControl> pwmControls;
  std::map<std::uint32_t, int> rowForSample;
  std::array<int, 4> soundingNote{{-1, -1, -1, -1}};
  for (std::size_t frame = 0; frame < machine.pwmFrames().size(); ++frame) {
    const std::uint64_t at = static_cast<std::uint64_t>(frame) * 44100u / 60u;
    for (int voice = 0; voice < 4; ++voice) {
      const std::uint16_t command = machine.pwmFrames()[frame][static_cast<std::size_t>(voice)];
      if (command == 0) continue;  // the 68k mailbox had no new command this frame
      if (soundingNote[static_cast<std::size_t>(voice)] >= 0) {
        GenesisPerformanceNote& previous =
            pwmNotes[static_cast<std::size_t>(soundingNote[static_cast<std::size_t>(voice)])];
        previous.endSample = std::max<std::uint64_t>(
            previous.startSample + 1, std::min<std::uint64_t>(previous.endSample, at));
        soundingNote[static_cast<std::size_t>(voice)] = -1;
      }
      const int sampleId = command & 0xFF;
      if (sampleId == 0x15 || sampleId < 0 || sampleId >= static_cast<int>(table.size())) continue;
      const ChaotixPwmSample& entry = table[static_cast<std::size_t>(sampleId)];
      if (!entry.valid) continue;
      const double rate = pwmRate(entry);
      if (!(rate > 0.0)) continue;
      int program = -1;
      const auto found = rowForSample.find(static_cast<std::uint32_t>(sampleId));
      if (found == rowForSample.end()) {
        GenesisPerformanceSample sample;
        sample.pcm.reserve(entry.length);
        for (std::uint32_t i = 0; i < entry.length; ++i) {
          sample.pcm.push_back(static_cast<std::int16_t>(
              (static_cast<int>(rom[entry.start + i]) - 128) * 256));
        }
        sample.sampleRate = static_cast<std::uint32_t>(std::lround(rate));
        sample.rootKey = 69;
        sample.loopStart = 0;
        sample.loopEnd = static_cast<std::uint32_t>(sample.pcm.size());
        sample.looping = false;
        sample.drum = true;
        char name[32];
        std::snprintf(name, sizeof name, "Chaotix PWM %02X", sampleId);
        sample.name = name;
        program = static_cast<int>(pwmSamples.size());
        pwmSamples.push_back(std::move(sample));
        rowForSample.emplace(static_cast<std::uint32_t>(sampleId), program);
      } else {
        program = found->second;
      }
      GenesisPerformanceNote note;
      note.startSample = at;
      note.endSample = at + std::max<std::uint64_t>(
          1, static_cast<std::uint64_t>(std::llround(entry.length / rate * 44100.0)));
      note.channel = voice;
      note.program = program;
      note.pitch = 69.0;
      soundingNote[static_cast<std::size_t>(voice)] = static_cast<int>(pwmNotes.size());
      pwmNotes.push_back(note);

      // The command's high byte is the L/R volume: the top nibble is the
      // left gain and the bottom nibble the right, each (n * 2 + 2) / 32.
      const int high = (command >> 8) & 0xFF;
      const double left = static_cast<double>(((high >> 4) & 0x0F) * 2 + 2) / 32.0;
      const double right = static_cast<double>((high & 0x0F) * 2 + 2) / 32.0;
      constexpr double kPi = 3.14159265358979323846;
      GenesisPerformanceControl volume;
      volume.sample = at;
      volume.channel = voice;
      volume.pan = false;
      volume.value = std::min(1.0, std::sqrt(left * left + right * right));
      pwmControls.push_back(volume);
      GenesisPerformanceControl pan;
      pan.sample = at;
      pan.channel = voice;
      pan.pan = true;
      pan.value = 4.0 / kPi * std::atan2(right, left) - 1.0;
      pwmControls.push_back(pan);
    }
  }
  const int pwmTriggerCount = static_cast<int>(pwmNotes.size());
  const int pwmSampleCount = static_cast<int>(pwmSamples.size());
  runReport.pwmTriggers = pwmTriggerCount;
  runReport.pwmSamples = pwmSampleCount;
  if (report != nullptr) *report = runReport;
  GenesisImportOptions options;
  options.maxSeconds = maxSeconds;
  options.includeDacStreams = false;
  // SFX pitch bends are frequent detune/modulation writes; music keeps the slow slur/vibrato filter.
  options.captureFastPitchChanges = !music;
  auto imported = importGenesisPerformance(
      &file, options, config::GenesisVoiceKind::Pwm, std::move(pwmSamples),
      std::move(pwmNotes), std::move(pwmControls), nullptr);
  if (!imported.ok()) return imported;
  imported.value.versionText = "Knuckles' Chaotix SMPS Z80 Type 2 original driver";
  imported.value.report.push_back(
      "Knuckles' Chaotix original Z80 driver: loaded the literal driver at ROM 0x75B6A and its companion "
      "block at 0x76AAE; executed entry 0 + " +
      std::to_string(runReport.updates) + " VBlank IM1 handlers; " +
      std::to_string(runReport.fmRegisterWrites) + " YM2612 / " +
      std::to_string(runReport.psgRegisterWrites) + " PSG writes captured; " +
      std::to_string(pwmTriggerCount) + " PWM note(s) mapped to " +
      std::to_string(pwmSampleCount) + " game sample(s) at their ROM table rates");
  return imported;
}

}  // namespace akseq::codec::genesis
