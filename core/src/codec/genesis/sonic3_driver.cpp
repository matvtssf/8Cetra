#include "akseq/codec/genesis/sonic3_driver.h"

#include "akseq/codec/genesis/genesis_import.h"
#include "akseq/codec/genesis/vgm.h"
#include "z80/z80.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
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
  bool run(int soundId, int frames, Sonic1DriverRunReport* report);
  std::vector<VgmWrite> takeWrites() { return std::move(writes_); }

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

bool Sonic3DriverMachine::run(int soundId, int frames, Sonic1DriverRunReport* report) {
  state_.cycles += 3000000;
  while (state_.cycles > 0) state_.cycles -= z80::step(&state_);
  if (state_.pc == 0 || state_.iff1 == 0) return false;
  if (soundId >= 1 && soundId <= 0x32) {
    zram_[kZMusicNumber] = static_cast<std::uint8_t>(soundId);
  } else if (soundId >= 0x33 && soundId <= 0xDB) {
    if (zram_[kZSFXNumber0] == 0) zram_[kZSFXNumber0] = static_cast<std::uint8_t>(soundId);
    else zram_[kZSFXNumber1] = static_cast<std::uint8_t>(soundId);
  }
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
  }
  currentSample_ = static_cast<std::uint64_t>(frames) * 44100u / 60u;
  if (report != nullptr) {
    report->updates = frames;
    report->fmRegisterWrites = fmWrites_;
    report->psgRegisterWrites = psgWrites_;
    report->capturedSamples = static_cast<int>(currentSample_);
    report->completed = true;
  }
  return true;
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
  if (maxSeconds <= 0.0 || maxSeconds > 60.0) maxSeconds = 4.0;
  const int frames = std::max(1, static_cast<int>(std::lround(maxSeconds * 60.0)));
  Sonic3DriverMachine machine(rom);
  if (!machine.loadDriver()) {
    return {.value = {},
            .error = {base::Code::CorruptHeader,
                      "Sonic 3 original driver: the literal Z80 driver image could not be loaded"}};
  }
  Sonic1DriverRunReport runReport;
  if (!machine.run(soundId, frames, &runReport)) {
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
  if (report != nullptr) *report = runReport;
  GenesisImportOptions options;
  options.maxSeconds = maxSeconds;
  auto imported = importGenesisVgmFile(file, options, nullptr);
  if (!imported.ok()) return imported;
  imported.value.versionText = "Sonic 3 SMPS Z80 Type 2 original driver";
  imported.value.report.push_back("Sonic 3 original Z80 driver: loaded the literal 0x1BFF image from ROM 0xE6000; "
                                  "executed entry 0 + " + std::to_string(runReport.updates) +
                                  " VBlank IM1 handlers; " + std::to_string(runReport.fmRegisterWrites) +
                                  " YM2612 / " + std::to_string(runReport.psgRegisterWrites) + " PSG writes captured");
  return imported;
}

}  // namespace akseq::codec::genesis
