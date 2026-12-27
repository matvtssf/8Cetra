#include "akseq/codec/genesis/sonic1_driver.h"

#include "akseq/codec/genesis/genesis_import.h"
#include "akseq/codec/genesis/vgm.h"
#include "m68k/m68k.h"
#include "m68k/m68k_interp.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

namespace akseq::codec::genesis {
namespace {

constexpr std::uint32_t kRomSize = 0x80000;
constexpr std::uint32_t kSoundRamBase = 0xFFFFF000;
constexpr std::uint32_t kSoundQueue0 = kSoundRamBase + 10;
constexpr std::uint32_t kStopAllSound = 0x7259E;
constexpr std::uint32_t kUpdateMusic = 0x71B4C;
constexpr std::uint32_t kSentinelAddress = 0x000F0000;
constexpr std::uint32_t kStackTop = 0xFFFFFE00;

// m68k::Bus gives us direct byte pointers for plain pages.  ROM pages are
// mapped read-only; work RAM page 0xFF is mapped read/write; a private page at
// 0x0F0000 holds our return sentinel; the Z80 RAM page is mapped read-zero
// (its DAC-status byte must read "ready"), while all writes go through the
// register callbacks.
class Sonic1DriverMachine {
 public:
  explicit Sonic1DriverMachine(std::span<const std::uint8_t> rom)
      : rom_(rom), ram_(0x10000, 0), z80_(0x10000, 0), sentinel_(0x10000, 0) {
    cpu_ = m68k::State{};
    cpu_.bus.user = this;
    cpu_.bus.read8 = &Sonic1DriverMachine::read8;
    cpu_.bus.read16 = &Sonic1DriverMachine::read16;
    cpu_.bus.write8 = &Sonic1DriverMachine::write8;
    cpu_.bus.write16 = &Sonic1DriverMachine::write16;
    for (std::uint32_t page = 0; page < 8; ++page) {
      cpu_.bus.rpage[page] = rom_.data() + page * 0x10000u;
    }
    cpu_.bus.rpage[0x0F] = sentinel_.data();
    cpu_.bus.rpage[0xA0] = z80_.data();
    cpu_.bus.rpage[0xFF] = ram_.data();
    cpu_.bus.wpage[0xFF] = ram_.data();
  }

  bool run(int soundId, int updates, Sonic1DriverRunReport* report);
  std::vector<VgmWrite> takeWrites() { return std::move(writes_); }
  const std::vector<VgmWrite>& writes() const { return writes_; }
  std::uint64_t currentSample() const { return currentSample_; }

 private:
  static Sonic1DriverMachine* self(void* user) {
    return static_cast<Sonic1DriverMachine*>(user);
  }
  static std::uint32_t read8(void* user, std::uint32_t addr) {
    (void)user;
    (void)addr;
    return 0;  // YM2612 status not busy; Z80 bus grant immediate; other IO reads zero.
  }
  static std::uint32_t read16(void* user, std::uint32_t addr) {
    (void)user;
    (void)addr;
    return 0;
  }
  static void write8(void* user, std::uint32_t addr, std::uint32_t value) {
    self(user)->hardwareWrite8(addr, static_cast<std::uint8_t>(value & 0xFFu));
  }
  static void write16(void* user, std::uint32_t addr, std::uint32_t value) {
    write8(user, addr, value >> 8);
    write8(user, addr + 1, value & 0xFFu);
  }
  void hardwareWrite8(std::uint32_t addr, std::uint8_t value);
  bool call(std::uint32_t entry, int blockLimit);

  std::span<const std::uint8_t> rom_;
  std::vector<std::uint8_t> ram_;
  std::vector<std::uint8_t> z80_;
  std::vector<std::uint8_t> sentinel_;
  m68k::State cpu_{};
  std::vector<VgmWrite> writes_;
  std::array<std::uint8_t, 2> ymLatch_{{0, 0}};
  std::uint64_t currentSample_ = 0;
  int fmWrites_ = 0;
  int psgWrites_ = 0;
};

void Sonic1DriverMachine::hardwareWrite8(std::uint32_t addr, std::uint8_t value) {
  switch (addr) {
    case 0xA04000:
      ymLatch_[0] = value;
      return;
    case 0xA04002:
      ymLatch_[1] = value;
      return;
    case 0xA04001:
    case 0xA04003: {
      const int port = addr == 0xA04003 ? 1 : 0;
      VgmWrite write;
      write.sample = currentSample_;
      write.kind = VgmWriteKind::Ym2612;
      write.port = static_cast<std::uint8_t>(port);
      write.reg = ymLatch_[static_cast<std::size_t>(port)];
      write.value = value;
      writes_.push_back(write);
      ++fmWrites_;
      return;
    }
    case 0xC00011: {
      VgmWrite write;
      write.sample = currentSample_;
      write.kind = VgmWriteKind::Sn76489;
      write.value = value;
      writes_.push_back(write);
      ++psgWrites_;
      return;
    }
    default:
      // Z80 bus/reset and Z80 RAM requests are deliberately stubbed: reads
      // return ready, writes are ignored.  This first increment plays the
      // original driver's FM/PSG sequencer from the ROM itself; Z80 PCM/DAC
      // sample playback is not yet executed by this stub.
      return;
  }
}

bool Sonic1DriverMachine::call(std::uint32_t entry, int blockLimit) {
  std::uint32_t oldStack = cpu_.a[7];
  cpu_.a[7] = (cpu_.a[7] - 4) & 0xFFFFFFu;
  m68k::wr32(&cpu_, cpu_.a[7], kSentinelAddress);
  cpu_.pc = entry & 0xFFFFFFu;
  for (int blocks = 0; blocks < blockLimit; ++blocks) {
    if (cpu_.pc == kSentinelAddress) {
      cpu_.a[7] = oldStack;
      return true;
    }
    m68k::interp_block(&cpu_);
  }
  return false;
}

bool Sonic1DriverMachine::run(int soundId, int updates, Sonic1DriverRunReport* report) {
  cpu_.s = 1;
  cpu_.imask = 7;
  cpu_.a[7] = kStackTop;
  cpu_.a[6] = kSoundRamBase;
  cpu_.cycles = 1000000;
  // Initialise the original driver's own RAM with its own StopAllSound.
  if (!call(kStopAllSound, 2000000)) return false;
  ram_[kSoundQueue0 & 0xFFFFu] = static_cast<std::uint8_t>(soundId & 0xFF);
  for (int i = 0; i < updates; ++i) {
    currentSample_ = static_cast<std::uint64_t>(i) * 44100u / 60u;
    cpu_.a[7] = kStackTop;
    if (!call(kUpdateMusic, 2000000)) return false;
  }
  currentSample_ = static_cast<std::uint64_t>(updates) * 44100u / 60u;
  if (report != nullptr) {
    report->updates = updates;
    report->fmRegisterWrites = fmWrites_;
    report->psgRegisterWrites = psgWrites_;
    report->capturedSamples = static_cast<int>(currentSample_);
    report->completed = true;
  }
  return true;
}

}  // namespace

std::vector<int> sonic1DriverMusicIds() {
  return {0x81, 0x82, 0x83, 0x84, 0x85, 0x86, 0x87, 0x88, 0x89, 0x8A,
          0x8B, 0x8C, 0x8D, 0x8E, 0x8F, 0x90, 0x91, 0x92, 0x93};
}

std::vector<int> sonic1DriverSfxIds() {
  std::vector<int> ids;
  for (int id = 0xA0; id <= 0xCF; ++id) ids.push_back(id);
  ids.push_back(0xD0);
  return ids;
}

base::Result<driver::ImportedSong> importSonic1DriverSound(
    std::span<const std::uint8_t> rom, int soundId, double maxSeconds,
    Sonic1DriverRunReport* report) {
  if (rom.size() < kRomSize) {
    return {.value = {},
            .error = {base::Code::UnsupportedValue, "Sonic 1 original driver: ROM is shorter than 512 KiB"}};
  }
  // The sound driver code is part of Sonic 1's 512 KiB ROM image.  Its own
  // pointer tables (counts and offsets) are the identity check used elsewhere.
  const std::uint32_t sfxTable = (static_cast<std::uint32_t>(rom[0x7199C]) << 24) |
                                 (static_cast<std::uint32_t>(rom[0x7199D]) << 16) |
                                 (static_cast<std::uint32_t>(rom[0x7199E]) << 8) | rom[0x7199F];
  if (sfxTable == 0 || sfxTable + 48 * 4 > rom.size()) {
    return {.value = {},
            .error = {base::Code::CorruptHeader,
                      "Sonic 1 original driver: known sound pointer table is not present"}};
  }
  if (maxSeconds <= 0.0 || maxSeconds > 60.0) maxSeconds = 4.0;
  const int updates = std::max(1, static_cast<int>(std::lround(maxSeconds * 60.0)));
  Sonic1DriverMachine machine(rom);
  Sonic1DriverRunReport runReport;
  if (!machine.run(soundId, updates, &runReport)) {
    return {.value = {},
            .error = {base::Code::UnsupportedValue,
                      "Sonic 1 original driver: execution left its call/return boundary"}};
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
  GenesisImportReport importReport;
  auto imported = importGenesisVgmFile(file, options, &importReport);
  if (!imported.ok()) return imported;
  imported.value.versionText = "Sonic 1 SMPS 68k original driver";
  imported.value.report.push_back("Sonic 1 original driver: executed StopAllSound@0x7259E and " +
                                  std::to_string(runReport.updates) + " x UpdateMusic@0x71B4C in ROM; " +
                                  std::to_string(runReport.fmRegisterWrites) + " YM2612 / " +
                                  std::to_string(runReport.psgRegisterWrites) + " PSG writes captured");
  return imported;
}

}  // namespace akseq::codec::genesis
