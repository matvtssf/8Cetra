#include "akseq/codec/genesis/sonic3_driver.h"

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

constexpr std::uint32_t kSonic3SoundDriver = 0xE6000;
constexpr std::uint32_t kSonic3SoundDriverSize = 0x1BFF;
constexpr std::uint32_t kZ80RamSize = 0x2000;
constexpr std::uint32_t kZMusicNumber = 0x1C0A;
constexpr std::uint32_t kZSFXNumber0 = 0x1C0B;
constexpr std::uint32_t kZSFXNumber1 = 0x1C0C;
constexpr std::uint32_t kZDacIndex = 0x1C30;
constexpr std::uint32_t kDacBanks = 0xE60DC;
constexpr std::uint32_t kDacDeltaTable = 0xE6000 + 0x10EE;
constexpr int kZ80CyclesPerFrame = 3579545 / 60;

class Sonic3DriverMachine {
 public:
  explicit Sonic3DriverMachine(std::span<const std::uint8_t> rom) : rom_(rom) {
    zram_.assign(kZ80RamSize, 0);
    state_.bus.user = this;
    state_.bus.read = &Sonic3DriverMachine::read;
    state_.bus.write = &Sonic3DriverMachine::write;
    state_.bus.in = &Sonic3DriverMachine::in;
    state_.bus.out = &Sonic3DriverMachine::out;
  }
  bool loadDriver();
  bool run(int soundId, int frames, bool detectLoop, Sonic1DriverRunReport* report);
  std::vector<VgmWrite> takeWrites() { return std::move(writes_); }
  const std::vector<std::pair<std::uint64_t, int>>& dacTriggers() const { return dacTriggers_; }

 private:
  static Sonic3DriverMachine* self(void* user) { return static_cast<Sonic3DriverMachine*>(user); }
  static std::uint8_t read(void* user, std::uint16_t addr) {
    Sonic3DriverMachine* m = self(user);
    if (addr < kZ80RamSize) return m->zram_[addr];
    if (addr >= 0x8000) {
      const std::size_t at = static_cast<std::size_t>(m->bank_) * 0x8000u + (addr & 0x7FFFu);
      return at < m->rom_.size() ? m->rom_[at] : 0;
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
  std::vector<std::pair<std::uint64_t, int>> dacTriggers_;
  std::array<std::uint8_t, 2> ymLatch_{{0, 0}};
  int bank_ = 0;
  std::uint64_t currentSample_ = 0;
  int fmWrites_ = 0;
  int psgWrites_ = 0;
};

bool Sonic3DriverMachine::loadDriver() {
  if (!isSonic3Rom(rom_)) return false;
  std::copy_n(rom_.begin() + kSonic3SoundDriver, kSonic3SoundDriverSize, zram_.begin());
  return true;
}

void Sonic3DriverMachine::addYm(int port, int reg, int value) {
  VgmWrite write;
  write.sample = currentSample_;
  write.kind = VgmWriteKind::Ym2612;
  write.port = static_cast<std::uint8_t>(port & 1);
  write.reg = static_cast<std::uint8_t>(reg & 0xFF);
  write.value = static_cast<std::uint16_t>(value & 0xFF);
  writes_.push_back(write);
  ++fmWrites_;
}

void Sonic3DriverMachine::addPsg(int value) {
  VgmWrite write;
  write.sample = currentSample_;
  write.kind = VgmWriteKind::Sn76489;
  write.value = static_cast<std::uint16_t>(value & 0xFF);
  writes_.push_back(write);
  ++psgWrites_;
}

void Sonic3DriverMachine::writeByte(std::uint16_t addr, std::uint8_t value) {
  if (addr < kZ80RamSize) {
    zram_[addr] = value;
    if (addr == kZDacIndex && value >= 0x01 && value <= 0x44) {
      dacTriggers_.emplace_back(currentSample_, 0x80 + value);
    }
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

bool Sonic3DriverMachine::run(int soundId, int frames, bool detectLoop, Sonic1DriverRunReport* report) {
  state_.cycles += 3000000;
  while (state_.cycles > 0) state_.cycles -= z80::step(&state_);
  if (state_.pc == 0 || state_.iff1 == 0) return false;
  if (soundId >= 1 && soundId <= 0x32) {
    zram_[kZMusicNumber] = static_cast<std::uint8_t>(soundId);
  } else if (soundId >= 0x33 && soundId <= 0xDB) {
    if (zram_[kZSFXNumber0] == 0) zram_[kZSFXNumber0] = static_cast<std::uint8_t>(soundId);
    else zram_[kZSFXNumber1] = static_cast<std::uint8_t>(soundId);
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
    framesRun = i + 1;
    if (tracker.enabled()) {
      std::vector<std::uint32_t> state;
      state.reserve(18);
      bool anyPlaying = false;
      for (int t = 0; t < 9; ++t) {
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
    report->dacTriggers = static_cast<int>(dacTriggers_.size());
    report->looped = stopped && loopResult.looped;
    report->ended = stopped && loopResult.ended;
    report->loopStartSample = static_cast<int>(loopResult.loopStartSample);
    report->loopEndSample = static_cast<int>(loopResult.loopEndSample);
  }
  return true;
}

std::vector<std::int16_t> decodeSonic3Dac(std::span<const std::uint8_t> packed,
                                          const std::array<std::uint8_t, 16>& delta) {
  std::vector<std::int16_t> pcm;
  pcm.reserve(packed.size() * 2);
  int accumulator = 0x80;
  for (const std::uint8_t byte : packed) {
    for (const int nibble : {static_cast<int>(byte >> 4), static_cast<int>(byte & 0x0F)}) {
      accumulator = (accumulator + delta[static_cast<std::size_t>(nibble)]) & 0xFF;
      pcm.push_back(static_cast<std::int16_t>((accumulator - 128) * 256));
    }
  }
  return pcm;
}

double sonic3DacRate(std::uint8_t delay) {
  const int counter = delay != 0 ? delay : 256;
  return 3579545.0 / (151.5 + 13.0 * static_cast<double>(counter - 1));
}

}  // namespace

bool isSonic3Rom(std::span<const std::uint8_t> rom) noexcept {
  return rom.size() >= 0x200000 && rom[kSonic3SoundDriver] == 0xF3 &&
         rom[kSonic3SoundDriver + 1] == 0xF3 && rom[kSonic3SoundDriver + 2] == 0xED &&
         rom[kSonic3SoundDriver + 3] == 0x56;
}

std::vector<int> sonic3DriverMusicIds() {
  std::vector<int> ids;
  for (int i = 0x01; i <= 0x32; ++i) ids.push_back(i);
  return ids;
}

std::vector<int> sonic3DriverSfxIds() {
  std::vector<int> ids;
  for (int i = 0x33; i <= 0xDB; ++i) ids.push_back(i);
  return ids;
}

base::Result<driver::ImportedSong> importSonic3DriverSound(
    std::span<const std::uint8_t> rom, int soundId, double maxSeconds,
    Sonic1DriverRunReport* report) {
  if (!isSonic3Rom(rom)) {
    return {.value = {},
            .error = {base::Code::CorruptHeader,
                      "Sonic 3 original driver: ROM or 0xE6000 Z80 driver signature was not recognised"}};
  }
  if (maxSeconds <= 0.0 || maxSeconds > 600.0) maxSeconds = 4.0;
  const int frames = std::max(1, static_cast<int>(std::lround(maxSeconds * 60.0)));
  Sonic3DriverMachine machine(rom);
  if (!machine.loadDriver()) {
    return {.value = {},
            .error = {base::Code::CorruptHeader,
                      "Sonic 3 original driver: the literal Z80 driver image could not be loaded"}};
  }
  Sonic1DriverRunReport runReport;
  const bool music = soundId >= 0x01 && soundId <= 0x32;
  if (!machine.run(soundId, frames, music, &runReport)) {
    return {.value = {},
            .error = {base::Code::UnsupportedValue,
                      "Sonic 3 original Z80 driver: execution left its VBlank/main-loop boundary"}};
  }
  VgmFile file;
  file.header.version = 0x171;
  file.header.totalSamples = static_cast<std::uint32_t>(runReport.capturedSamples);
  file.header.ym2612Clock = 7670453;
  file.header.sn76489Clock = 3579545;
  file.header.sn76489Feedback = 9;
  file.header.sn76489ShiftWidth = 16;
  file.writes = machine.takeWrites();
  if (runReport.looped && runReport.loopEndSample > runReport.loopStartSample) {
    file.header.loopOffset = 1;
    file.header.loopSamples =
        static_cast<std::uint32_t>(runReport.loopEndSample - runReport.loopStartSample);
  }
  if (report != nullptr) *report = runReport;
  GenesisImportOptions options;
  options.maxSeconds = maxSeconds;
  // The YM2612 2Ah traffic is the driver's playback log. The actual DAC
  // instruments live in the three game DAC banks; use those sample blocks and
  // the driver's zDACIndex triggers instead of building hundreds of clips
  // from register-timed sample bytes.
  options.includeDacStreams = false;
  // SFX pitch bends are frequent detune/modulation writes; music keeps the slow slur/vibrato filter.
  options.captureFastPitchChanges = !music;
  std::array<std::uint8_t, 16> delta{};
  const std::size_t deltaAt = kDacDeltaTable - kSonic3SoundDriver;
  if (deltaAt + 16 <= rom.size() - kSonic3SoundDriver) {
    std::copy_n(rom.begin() + kDacDeltaTable, 16, delta.begin());
  }
  struct DacData {
    std::uint32_t offset = 0;
    std::uint32_t length = 0;
    std::uint8_t rate = 0;
    bool valid = false;
  };
  std::vector<DacData> dacMetadata(0x44);
  for (int index = 0; index < 0x44; ++index) {
    const int id = 0x81 + index;
    const std::size_t bankAt = kDacBanks + static_cast<std::size_t>(id - 0x80);
    if (bankAt >= rom.size()) break;
    const std::uint32_t bankBase = static_cast<std::uint32_t>(rom[bankAt]) * 0x8000u;
    const std::size_t tableAt = bankBase + static_cast<std::size_t>(index) * 2u;
    if (tableAt + 2 > rom.size()) continue;
    const std::uint16_t pointer = static_cast<std::uint16_t>(
        rom[tableAt] | (static_cast<unsigned>(rom[tableAt + 1]) << 8));
    const std::size_t setupAt = bankBase + (pointer & 0x7FFFu);
    if (setupAt + 5 > rom.size()) continue;
    DacData data;
    data.rate = rom[setupAt];
    data.length = static_cast<std::uint32_t>(rom[setupAt + 1] |
                                             (static_cast<unsigned>(rom[setupAt + 2]) << 8));
    const std::uint16_t samplePointer = static_cast<std::uint16_t>(
        rom[setupAt + 3] | (static_cast<unsigned>(rom[setupAt + 4]) << 8));
    data.offset = bankBase + (samplePointer & 0x7FFFu);
    data.valid = data.rate != 0 && data.length != 0 && data.offset < rom.size() &&
                 data.offset + data.length <= rom.size();
    dacMetadata[static_cast<std::size_t>(index)] = data;
  }
  std::map<std::pair<std::uint32_t, std::uint32_t>, int> rowForDac;
  std::map<std::pair<std::uint32_t, std::uint32_t>, double> baseRateForDac;
  std::vector<GenesisPerformanceSample> dacSamples;
  std::vector<GenesisPerformanceNote> dacNotes;
  for (const auto& [at, id] : machine.dacTriggers()) {
    const std::size_t index = static_cast<std::size_t>(id - 0x81);
    if (index >= dacMetadata.size() || !dacMetadata[index].valid) continue;
    const DacData& data = dacMetadata[index];
    const std::pair<std::uint32_t, std::uint32_t> key{data.offset, data.length};
    const double rate = sonic3DacRate(data.rate);
    if (!rowForDac.count(key)) {
      GenesisPerformanceSample sample;
      sample.pcm = decodeSonic3Dac(rom.subspan(data.offset, data.length), delta);
      sample.sampleRate = static_cast<std::uint32_t>(std::lround(rate));
      sample.rootKey = 69;
      sample.drum = true;
      char name[64];
      std::snprintf(name, sizeof(name), "Sonic 3 DAC %02X", id);
      sample.name = name;
      rowForDac[key] = static_cast<int>(dacSamples.size());
      baseRateForDac[key] = rate;
      dacSamples.push_back(std::move(sample));
    }
    const double baseRate = baseRateForDac[key];
    const std::uint64_t duration =
        static_cast<std::uint64_t>(std::max(1.0, data.length * 2.0 / rate * 44100.0));
    GenesisPerformanceNote note;
    note.startSample = at;
    note.endSample = at + duration;
    note.channel = 5;
    note.program = rowForDac[key];
    note.pitch = 69.0 + 12.0 * std::log2(rate / baseRate);
    if (!dacNotes.empty() && dacNotes.back().channel == 5 && note.startSample < dacNotes.back().endSample) {
      dacNotes.back().endSample = std::max(dacNotes.back().startSample + 1, note.startSample);
    }
    dacNotes.push_back(note);
  }
  if (report != nullptr) {
    report->dacTriggers = static_cast<int>(machine.dacTriggers().size());
    report->dacSamples = static_cast<int>(dacSamples.size());
  }
  const std::size_t dacSampleCount = dacSamples.size();
  const std::size_t dacTriggerCount = machine.dacTriggers().size();
  auto imported = importGenesisPerformance(&file, options, config::GenesisVoiceKind::Dac,
                                            std::move(dacSamples), std::move(dacNotes), {}, nullptr);
  if (!imported.ok()) return imported;
  imported.value.versionText = "Sonic 3 SMPS Z80 Type 2 original driver";
  imported.value.report.push_back("Sonic 3 original Z80 driver: loaded the literal 0x1BFF image from ROM 0xE6000; "
                                  "executed entry 0 + " + std::to_string(runReport.updates) +
                                  " VBlank IM1 handlers; " + std::to_string(runReport.fmRegisterWrites) +
                                  " YM2612 / " + std::to_string(runReport.psgRegisterWrites) + " PSG writes captured; " +
                                  std::to_string(dacTriggerCount) + " DAC trigger(s) mapped to " +
                                  std::to_string(dacSampleCount) + " game sample instrument(s)");
  return imported;
}

}  // namespace akseq::codec::genesis
