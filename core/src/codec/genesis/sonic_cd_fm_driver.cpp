#include "akseq/codec/genesis/sonic_cd_fm_driver.h"

#include "akseq/codec/genesis/genesis_import.h"
#include "akseq/codec/genesis/vgm.h"
#include "z80/z80.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <limits>
#include <span>
#include <utility>
#include <vector>

namespace akseq::codec::genesis {
namespace {

constexpr std::uint32_t kZ80RamSize = 0x2000;
constexpr int kZ80CyclesPerFrame = 3579545 / 60;
constexpr std::uint16_t kYmStatus = 0x4000;
constexpr std::uint16_t kYmAddress0 = 0x4000;
constexpr std::uint16_t kYmData0 = 0x4001;
constexpr std::uint16_t kYmAddress1 = 0x4002;
constexpr std::uint16_t kYmData1 = 0x4003;
constexpr std::uint32_t kSndPlay = 0x1C09;
constexpr std::uint32_t kSndQueues = 0x1C0A;
constexpr std::uint32_t kCurPriority = 0x1C18;
constexpr std::uint32_t kEndFlag = 0x1C15;
constexpr std::uint32_t kTrackBase = 0x1C40;
constexpr std::uint32_t kTrackSize = 0x31;
constexpr int kTrackCount = 6;
constexpr int kFirstFmId = 0x90;
constexpr int kFmIdCount = 80;

struct DriverLocation {
  std::size_t offset = 0;
  std::size_t size = 0;
};

std::uint16_t le16(std::span<const std::uint8_t> bytes, std::size_t at) noexcept {
  if (at + 2 > bytes.size()) return 0;
  return static_cast<std::uint16_t>(bytes[at] | (static_cast<unsigned>(bytes[at + 1]) << 8));
}

bool locateFmDriver(std::span<const std::uint8_t> mmd, DriverLocation* out) noexcept {
  if (mmd.size() < 20) return false;
  for (std::size_t i = 0; i + 20 <= mmd.size(); ++i) {
    // MOVE.L #x,d0 is unrelated; the driver load is the MDINIT sequence
    //   LEA driver(PC),A0; LEA $A00000,A1; MOVE.W #(size-1),D7;
    //   MOVE.B (A0)+,(A1)+; DBF D7,*-4
    if (mmd[i] != 0x41 || mmd[i + 1] != 0xFA) continue;
    if (mmd[i + 4] != 0x43 || mmd[i + 5] != 0xF9 || mmd[i + 6] != 0x00 ||
        mmd[i + 7] != 0xA0 || mmd[i + 8] != 0x00 || mmd[i + 9] != 0x00 ||
        mmd[i + 10] != 0x3E || mmd[i + 11] != 0x3C) {
      continue;
    }
    if (mmd[i + 14] != 0x12 || mmd[i + 15] != 0xD8 || mmd[i + 16] != 0x51 ||
        mmd[i + 17] != 0xCF || mmd[i + 18] != 0xFF || mmd[i + 19] != 0xFC) {
      continue;
    }
    const std::int16_t displacement =
        static_cast<std::int16_t>((static_cast<unsigned>(mmd[i + 2]) << 8) | mmd[i + 3]);
    const std::int64_t start =
        static_cast<std::int64_t>(i) + 2 + static_cast<std::int64_t>(displacement);
    const std::size_t size =
        static_cast<std::size_t>((static_cast<unsigned>(mmd[i + 12]) << 8) | mmd[i + 13]) + 1u;
    if (start < 0 || static_cast<std::uint64_t>(start) + size > mmd.size() ||
        size > kZ80RamSize) {
      continue;
    }
    const auto offset = static_cast<std::size_t>(start);
    if (offset + 5 > mmd.size() || mmd[offset] != 0xF3 || mmd[offset + 1] != 0xF3 ||
        mmd[offset + 2] != 0xED || mmd[offset + 3] != 0x56 || mmd[offset + 4] != 0x18) {
      continue;
    }
    if (out != nullptr) {
      out->offset = offset;
      out->size = size;
    }
    return true;
  }
  return false;
}

std::vector<std::uint8_t> extractDriver(std::span<const std::uint8_t> mmd) {
  DriverLocation location;
  if (!locateFmDriver(mmd, &location)) return {};
  return std::vector<std::uint8_t>(mmd.begin() + static_cast<std::ptrdiff_t>(location.offset),
                                   mmd.begin() + static_cast<std::ptrdiff_t>(location.offset +
                                                                             location.size));
}

struct SfxTable {
  std::size_t at = 0;
  bool valid = false;
};

SfxTable findSfxTable(std::span<const std::uint8_t> driver) {
  SfxTable table;
  // GetList: LD HL,DriverInfo; LD B,0; ADD HL,BC; EX AF,AF'; RST 20h;
  // EX AF,AF'; RET.  PlaySFX asks for DrvInfo_SFXIndex at DriverInfo+6.
  for (std::size_t i = 0; i + 10 <= driver.size(); ++i) {
    if (driver[i] != 0x21 || driver[i + 3] != 0x06 || driver[i + 4] != 0x00 ||
        driver[i + 5] != 0x09 || driver[i + 6] != 0x08 || driver[i + 7] != 0xE7 ||
        driver[i + 8] != 0x08 || driver[i + 9] != 0xC9) {
      continue;
    }
    const std::size_t info = le16(driver, i + 1);
    if (info + 8 > driver.size()) continue;
    const std::size_t sfx = le16(driver, info + 6);
    if (sfx + static_cast<std::size_t>(kFmIdCount) * 2 > driver.size()) continue;
    bool valid = true;
    for (int id = 0; id < kFmIdCount && valid; ++id) {
      const std::size_t header = le16(driver, sfx + static_cast<std::size_t>(id) * 2);
      if (header + 4 > driver.size()) {
        valid = false;
        break;
      }
      const int count = driver[header + 3];
      if (count <= 0 || count > 8 ||
          header + 4 + static_cast<std::size_t>(count) * 6 > driver.size()) {
        valid = false;
        break;
      }
    }
    if (!valid) continue;
    table.at = sfx;
    table.valid = true;
    return table;
  }
  return table;
}

bool sfxIsActive(std::span<const std::uint8_t> driver, const SfxTable& table, int index) {
  if (!table.valid || index < 0 || index >= kFmIdCount) return false;
  const std::size_t header =
      le16(driver, table.at + static_cast<std::size_t>(index) * 2);
  const int count = driver[header + 3];
  for (int track = 0; track < count; ++track) {
    const std::size_t entry = header + 4 + static_cast<std::size_t>(track) * 6;
    const std::size_t data = le16(driver, entry + 2);
    if (data >= driver.size()) continue;
    const std::uint8_t first = driver[data];
    // F2 is Stop (the blank rows) and FE is TrkCmd_Invalid ("Unknown").
    if (first != 0xF2 && first != 0xFE) return true;
  }
  return false;
}

class SonicCdFmMachine {
 public:
  explicit SonicCdFmMachine(std::span<const std::uint8_t> driver)
      : zram_(kZ80RamSize, 0) {
    std::copy(driver.begin(), driver.begin() + std::min<std::size_t>(driver.size(), kZ80RamSize),
              zram_.begin());
    state_.bus.user = this;
    state_.bus.read = &SonicCdFmMachine::read;
    state_.bus.write = &SonicCdFmMachine::write;
    state_.bus.in = &SonicCdFmMachine::in;
    state_.bus.out = &SonicCdFmMachine::out;
  }

  bool boot(int cycles);
  bool runQueued(int soundId, int frames, bool* ended, bool* activity, int* updatesRun,
                 std::uint64_t* capturedSamples);
  std::vector<VgmWrite> takeWrites() { return std::move(writes_); }

 private:
  static SonicCdFmMachine* self(void* user) { return static_cast<SonicCdFmMachine*>(user); }
  static std::uint8_t read(void* user, std::uint16_t addr) {
    return self(user)->readByte(addr);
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

  std::uint8_t readByte(std::uint16_t addr) {
    if (addr < kZ80RamSize) return zram_[addr];
    if (addr == kYmStatus) {
      advanceTimer();
      return timerOverflow_ ? 0x02 : 0x00;
    }
    return 0;
  }
  void writeByte(std::uint16_t addr, std::uint8_t value);
  void addYm(int port, int reg, int value);
  void writeYmRegister(int reg, int value);
  void advanceTimer();
  bool runCycles(int budget);

  std::vector<std::uint8_t> zram_;
  z80::State state_{};
  std::array<std::uint8_t, 2> ymLatch_{{0, 0}};
  std::vector<VgmWrite> writes_;
  std::uint64_t currentSample_ = 0;
  std::uint64_t cycles_ = 0;
  double timerStep_ = 1075.2 * 256.0;
  double nextOverflow_ = std::numeric_limits<double>::infinity();
  bool timerRunning_ = false;
  bool timerOverflow_ = false;
};

void SonicCdFmMachine::addYm(int port, int reg, int value) {
  VgmWrite write;
  write.sample = currentSample_;
  write.kind = VgmWriteKind::Ym2612;
  write.port = static_cast<std::uint8_t>(port & 1);
  write.reg = static_cast<std::uint8_t>(reg & 0xFF);
  write.value = static_cast<std::uint16_t>(value & 0xFF);
  writes_.push_back(write);
}

void SonicCdFmMachine::writeYmRegister(int reg, int value) {
  if (reg == 0x26) {
    // One YM2612 timer-B increment (16 prescaler ticks) is 1075.2 Z80 cycles
    // at 3.579545 MHz.  The driver's C8h reload (256-200 = 56 increments) thus
    // overflows at ~59.5 Hz, matching the game's 60 Hz sound-effect update.
    const int reload = 256 - (value & 0xFF);
    timerStep_ = 1075.2 * static_cast<double>(reload);
    return;
  }
  if (reg != 0x27) return;
  const bool reset = (value & 0x20) != 0;
  if (reset) timerOverflow_ = false;
  const bool running = (value & 0x0A) == 0x0A;  // load B (bit 1) + enable B (bit 3)
  if (running && (!timerRunning_ || reset)) {
    nextOverflow_ = static_cast<double>(cycles_) + timerStep_;
  } else if (!running) {
    nextOverflow_ = std::numeric_limits<double>::infinity();
    timerOverflow_ = false;
  }
  timerRunning_ = running;
}

void SonicCdFmMachine::advanceTimer() {
  if (!timerRunning_) return;
  const double now = static_cast<double>(cycles_);
  if (now >= nextOverflow_) {
    timerOverflow_ = true;
    while (nextOverflow_ <= now) nextOverflow_ += timerStep_;
  }
}

void SonicCdFmMachine::writeByte(std::uint16_t addr, std::uint8_t value) {
  if (addr < kZ80RamSize) {
    zram_[addr] = value;
    return;
  }
  switch (addr) {
    case kYmAddress0:
      ymLatch_[0] = value;
      return;
    case kYmData0:
      addYm(0, ymLatch_[0], value);
      writeYmRegister(ymLatch_[0], value);
      return;
    case kYmAddress1:
      ymLatch_[1] = value;
      return;
    case kYmData1:
      addYm(1, ymLatch_[1], value);
      writeYmRegister(ymLatch_[1], value);
      return;
    default:
      return;
  }
}

bool SonicCdFmMachine::runCycles(int budget) {
  while (budget > 0) {
    const int used = z80::step(&state_);
    if (used <= 0) return false;
    budget -= used;
    cycles_ += static_cast<std::uint64_t>(used);
    advanceTimer();
  }
  return true;
}

bool SonicCdFmMachine::boot(int cycles) {
  state_ = z80::State{};
  state_.bus.user = this;
  state_.bus.read = &SonicCdFmMachine::read;
  state_.bus.write = &SonicCdFmMachine::write;
  state_.bus.in = &SonicCdFmMachine::in;
  state_.bus.out = &SonicCdFmMachine::out;
  return runCycles(cycles);
}

bool SonicCdFmMachine::runQueued(int soundId, int frames, bool* ended, bool* activity,
                                 int* updatesRun, std::uint64_t* capturedSamples) {
  zram_[kSndPlay] = static_cast<std::uint8_t>(soundId & 0xFF);
  zram_[kSndQueues] = 0;
  zram_[kSndQueues + 1] = 0;
  zram_[kSndQueues + 2] = 0;
  zram_[kCurPriority] = 0;
  zram_[kEndFlag] = 0;
  bool sawPlaying = false;
  *ended = false;
  for (int i = 0; i < frames; ++i) {
    currentSample_ = static_cast<std::uint64_t>(i) * 44100u / 60u;
    if (!runCycles(kZ80CyclesPerFrame)) return false;
    bool anyPlaying = false;
    for (int track = 0; track < kTrackCount; ++track) {
      const std::uint32_t at = kTrackBase + static_cast<std::uint32_t>(track) * kTrackSize;
      if ((zram_[at] & 0x80u) != 0) {
        anyPlaying = true;
        sawPlaying = true;
      }
    }
    const bool queuesEmpty = zram_[kSndQueues] == 0 && zram_[kSndQueues + 1] == 0 &&
                             zram_[kSndQueues + 2] == 0;
    if (sawPlaying && !anyPlaying && queuesEmpty) {
      *ended = true;
      *activity = true;
      *updatesRun = i + 1;
      *capturedSamples = static_cast<std::uint64_t>(i + 1) * 44100u / 60u + 11025u;
      return true;
    }
  }
  *activity = sawPlaying;
  *updatesRun = frames;
  *capturedSamples = static_cast<std::uint64_t>(frames) * 44100u / 60u;
  return true;
}

}  // namespace

bool isSonicCdFmMmd(std::span<const std::uint8_t> mmd) noexcept {
  return locateFmDriver(mmd, nullptr);
}

std::vector<int> sonicCdFmSfxIds(std::span<const std::uint8_t> mmd) {
  std::vector<int> ids;
  const std::vector<std::uint8_t> driver = extractDriver(mmd);
  if (driver.empty()) return ids;
  const SfxTable table = findSfxTable(driver);
  if (!table.valid) return ids;
  for (int index = 0; index < kFmIdCount; ++index) {
    if (sfxIsActive(driver, table, index)) ids.push_back(kFirstFmId + index);
  }
  return ids;
}

base::Result<driver::ImportedSong> importSonicCdFmSound(
    std::span<const std::uint8_t> mmd, int soundId, double maxSeconds,
    SonicCdFmRunReport* report) {
  const std::vector<std::uint8_t> driver = extractDriver(mmd);
  if (driver.empty()) {
    return {.value = {},
            .error = {base::Code::CorruptHeader,
                      "Sonic CD SMPS FM driver: MDINIT.MMD does not contain the original Z80 driver"}};
  }
  const SfxTable table = findSfxTable(driver);
  if (!table.valid) {
    return {.value = {},
            .error = {base::Code::CorruptHeader,
                      "Sonic CD SMPS FM driver: the SFX index table could not be located"}};
  }
  if (soundId < kFirstFmId || soundId >= kFirstFmId + kFmIdCount ||
      !sfxIsActive(driver, table, soundId - kFirstFmId)) {
    return {.value = {},
            .error = {base::Code::UnsupportedValue,
                      "Sonic CD SMPS FM driver: that sound id is blank or outside 90h..DFh"}};
  }
  if (maxSeconds <= 0.0 || maxSeconds > 600.0) maxSeconds = 4.0;
  const int frames = std::max(1, static_cast<int>(std::lround(maxSeconds * 60.0)));
  SonicCdFmMachine machine(driver);
  if (!machine.boot(3000000)) {
    return {.value = {},
            .error = {base::Code::UnsupportedValue,
                      "Sonic CD SMPS FM driver: the original Z80 init loop did not settle"}};
  }
  bool ended = false;
  bool activity = false;
  int updatesRun = 0;
  std::uint64_t capturedSamples = 0;
  if (!machine.runQueued(soundId, frames, &ended, &activity, &updatesRun, &capturedSamples)) {
    return {.value = {},
            .error = {base::Code::UnsupportedValue,
                      "Sonic CD SMPS FM driver: execution left the driver's polling loop"}};
  }
  VgmFile file;
  file.header.version = 0x171;
  file.header.ym2612Clock = 7670453;
  file.header.totalSamples = static_cast<std::uint32_t>(std::max<std::uint64_t>(1u, capturedSamples));
  file.writes = machine.takeWrites();
  GenesisImportOptions options;
  options.maxSeconds = maxSeconds;
  options.includeDacStreams = false;
  options.captureFastPitchChanges = true;
  GenesisImportReport importReport;
  auto imported = importGenesisVgmFile(file, options, &importReport);
  if (report != nullptr) {
    report->updates = updatesRun;
    report->ymRegisterWrites = static_cast<int>(file.writes.size());
    report->tracks = importReport.fmTracks;
    report->patches = importReport.fmPatches;
    report->notes = importReport.notes;
    report->completed = true;
    report->activity = activity;
    report->ended = ended;
    report->capturedSamples = static_cast<int>(file.header.totalSamples);
  }
  if (!imported.ok()) return imported;
  imported.value.sourceDriverId = "segacd";
  imported.value.bankLabel = "Sega CD YM2612 FM bank";
  imported.value.versionText = "Sega CD SMPS FM sound-effect original Z80 driver";
  imported.value.report.push_back(
      "Sonic CD SMPS FM original driver: executed the literal Z80 image embedded in MDINIT.MMD; " +
      std::to_string(file.writes.size()) + " YM2612 writes captured; " +
      std::to_string(importReport.fmTracks) + " FM track(s), " +
      std::to_string(importReport.notes) + " note(s)");
  return imported;
}

}  // namespace akseq::codec::genesis
