#include "akseq/codec/genesis/sonic2_driver.h"

#include "akseq/codec/genesis/genesis_import.h"
#include "akseq/codec/genesis/vgm.h"
#include "z80/z80.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

namespace akseq::codec::genesis {
namespace {

constexpr std::uint32_t kSaxLoader = 0xEC04A;
constexpr std::uint32_t kZ80RamSize = 0x2000;
constexpr std::uint32_t kZAbsVar = 0x1B80;
constexpr std::uint32_t kZQueueToPlay = kZAbsVar + 8;
constexpr std::uint32_t kZQueue0 = kZAbsVar + 9;
constexpr int kZ80CyclesPerFrame = 3579545 / 60;  // NTSC Z80 clock

std::uint16_t be16(std::span<const std::uint8_t> b, std::size_t at) noexcept {
  return static_cast<std::uint16_t>((static_cast<unsigned>(b[at]) << 8) | b[at + 1]);
}

// The sax ("Saxman") decompressor as documented/validated by the shared
// segagenesisrecomp S3 legacy reader (used there to unpack Sonic 2's driver).
std::vector<std::uint8_t> saxDecompress(std::span<const std::uint8_t> rom, std::size_t start,
                                        std::size_t bytes, std::size_t capacity) {
  std::vector<std::uint8_t> out;
  if (start > rom.size() || bytes > rom.size() - start) return out;
  const std::size_t end = start + bytes;
  std::size_t p = start;
  int bits = 0;
  int mask = 0;
  while (p < end) {
    if (mask == 0) {
      bits = rom[p++];
      mask = 1;
      if (p == end) break;
    }
    const bool literal = (bits & mask) != 0;
    mask = (mask << 1) & 0xFF;
    if (literal) {
      if (out.size() == capacity || p >= end) return {};
      out.push_back(rom[p++]);
    } else {
      if (end - p < 2) break;
      const unsigned lo = rom[p++];
      const unsigned hi = rom[p++];
      unsigned count = (hi & 15u) + 3u;
      int offset = static_cast<int>((((hi & 0xF0u) << 4) | lo) + 0x12u);
      offset = (offset & 0xFFF) | (static_cast<int>(out.size()) & ~0xFFF);
      if (offset >= static_cast<int>(out.size())) offset -= 0x1000;
      if (count > capacity - out.size()) return {};
      while (count-- != 0) {
        out.push_back(offset >= 0 ? out[static_cast<std::size_t>(offset)] : 0);
        ++offset;
      }
    }
  }
  return out;
}

class Sonic2DriverMachine {
 public:
  explicit Sonic2DriverMachine(std::span<const std::uint8_t> rom) : rom_(rom) {
    zram_.assign(kZ80RamSize, 0);
    state_ = z80::State{};
    state_.bus.user = this;
    state_.bus.read = &Sonic2DriverMachine::read;
    state_.bus.write = &Sonic2DriverMachine::write;
    state_.bus.in = &Sonic2DriverMachine::in;
    state_.bus.out = &Sonic2DriverMachine::out;
  }
  bool loadDriver();
  bool run(int soundId, int frames, Sonic1DriverRunReport* report);
  std::vector<VgmWrite> takeWrites() { return std::move(writes_); }
  std::string debugState() const {
    std::string trace = " last=";
    for (std::uint16_t pc : trace_) trace += std::to_string(pc) + ",";
    return "pc=" + std::to_string(state_.pc) + " iff1=" + std::to_string(state_.iff1) +
           " ei_pending=" + std::to_string(state_.ei_pending) + " sp=" + std::to_string(state_.sp) +
           " a=" + std::to_string(state_.a) + " f=" + std::to_string(state_.f) +
           " bank=" + std::to_string(bank_) + " writes=" + std::to_string(writes_.size()) +
           " steps=" + std::to_string(bootSteps_) + " pc8hits=" + std::to_string(pc8Hits_) +
           " busWrites=" + std::to_string(busWrites_) + " irqs=" + std::to_string(irqCount_) + trace;
  }

 private:
  static Sonic2DriverMachine* self(void* user) { return static_cast<Sonic2DriverMachine*>(user); }
  static std::uint8_t read(void* user, std::uint16_t addr) {
    Sonic2DriverMachine* m = self(user);
    if (addr < kZ80RamSize) return m->zram_[addr];
    if (addr >= 0x8000) {
      const std::size_t at = static_cast<std::size_t>(m->bank_) * 0x8000u + (addr & 0x7FFFu);
      return at < m->rom_.size() ? m->rom_[at] : 0;
    }
    // 0x4000 (YM status) returns ready; the driver's busy-wait path exits at
    // once.  PSG reads are unused.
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
  int bank_ = 0;  // 9-bit bank number from the Z80 bank register bits
  unsigned long long bootSteps_ = 0;
  unsigned long long pc8Hits_ = 0;
  unsigned long long busWrites_ = 0;
  unsigned long long irqCount_ = 0;
  std::array<std::uint16_t, 16> trace_{};
  unsigned traceAt_ = 0;
  std::uint64_t currentSample_ = 0;
  int fmWrites_ = 0;
  int psgWrites_ = 0;
};

bool Sonic2DriverMachine::loadDriver() {
  if (!isSonic2Rom(rom_)) {
    return false;
  }
  const std::uint32_t src = kSaxLoader + 2 + static_cast<std::int16_t>(be16(rom_, kSaxLoader + 2));
  const std::uint32_t bytes = be16(rom_, kSaxLoader + 6);
  auto z80 = saxDecompress(rom_, src, bytes, kZ80RamSize);
  if (z80.size() < 0x1000) return false;
  std::copy(z80.begin(), z80.end(), zram_.begin());
  return true;
}

void Sonic2DriverMachine::addYm(int port, int reg, int value) {
  VgmWrite write;
  write.sample = currentSample_;
  write.kind = VgmWriteKind::Ym2612;
  write.port = static_cast<std::uint8_t>(port & 1);
  write.reg = static_cast<std::uint8_t>(reg & 0xFF);
  write.value = static_cast<std::uint16_t>(value & 0xFF);
  writes_.push_back(write);
  ++fmWrites_;
}

void Sonic2DriverMachine::addPsg(int value) {
  VgmWrite write;
  write.sample = currentSample_;
  write.kind = VgmWriteKind::Sn76489;
  write.value = static_cast<std::uint16_t>(value & 0xFF);
  writes_.push_back(write);
  ++psgWrites_;
}

void Sonic2DriverMachine::writeByte(std::uint16_t addr, std::uint8_t value) {
  ++busWrites_;
  if (addr < kZ80RamSize) {
    zram_[addr] = value;  // stack, driver variables, self-modified DAC operands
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
    // Genesis Z80 bank register: nine serial writes, each shifting in the
    // written byte's LSB (the first write ends up as bank bit 0 / address
    // bit 15).  Any port in 6000..60FF is valid.
    bank_ = ((bank_ >> 1) & 0xFF) | ((value & 1) << 8);
    return;
  }
  // Everything else (Z80 RAM is separate; no DMA devices here) is ignored.
}

bool Sonic2DriverMachine::run(int soundId, int frames, Sonic1DriverRunReport* report) {
  // Let the driver's reset entry (0x0000: DI, LD SP,zStack, JP zStartDAC)
  // initialise its RAM and enter the idle DAC wait loop.
  state_.cycles += 3000000;
  while (state_.cycles > 0) {
    if (state_.pc == 8) ++pc8Hits_;
    trace_[traceAt_++ & 15u] = state_.pc;
    state_.cycles -= z80::step(&state_);
    ++bootSteps_;
  }
  if (state_.pc == 0 || state_.iff1 == 0) return false;
  zram_[kZQueueToPlay] = static_cast<std::uint8_t>(soundId & 0xFF);
  for (int i = 0; i < frames; ++i) {
    currentSample_ = static_cast<std::uint64_t>(i) * 44100u / 60u;
    state_.irq_line = 1;
    // The handler may take more than one frame (e.g. starting a song);
    // interrupts enabled after EI are taken whenever it has returned.  Always
    // spend the whole frame's T-states rather than assuming the CPU is idle at
    // the VBlank boundary.
    int budget = kZ80CyclesPerFrame;
    while (budget > 0) {
      const bool willTakeInterrupt = state_.irq_line != 0 && state_.iff1 != 0 &&
                                     state_.ei_pending == 0;
      budget -= z80::step(&state_);
      if (willTakeInterrupt) {
        if (state_.pc != 0x0038) return false;  // IM1 vector must have been entered
        ++irqCount_;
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

std::vector<int> sonic2DriverMusicIds() {
  std::vector<int> ids;
  for (int i = 0x81; i <= 0x9F; ++i) ids.push_back(i);
  return ids;
}

bool isSonic2Rom(std::span<const std::uint8_t> rom) noexcept {
  return rom.size() >= 0x100000 && be16(rom, kSaxLoader) == 0x4DFA &&
         be16(rom, kSaxLoader + 4) == 0x3E3C;
}

std::vector<int> sonic2DriverSfxIds() {
  std::vector<int> ids;
  for (int i = 0xA0; i <= 0xF0; ++i) ids.push_back(i);
  return ids;
}

base::Result<driver::ImportedSong> importSonic2DriverSound(
    std::span<const std::uint8_t> rom, int soundId, double maxSeconds,
    Sonic1DriverRunReport* report) {
  if (rom.size() < 0x100000) {
    return {.value = {},
            .error = {base::Code::UnsupportedValue, "Sonic 2 original driver: ROM is shorter than 1 MiB"}};
  }
  if (maxSeconds <= 0.0 || maxSeconds > 60.0) maxSeconds = 4.0;
  const int frames = std::max(1, static_cast<int>(std::lround(maxSeconds * 60.0)));
  Sonic2DriverMachine machine(rom);
  if (!machine.loadDriver()) {
    return {.value = {},
            .error = {base::Code::CorruptHeader,
                      "Sonic 2 original driver: sax-compressed Z80 driver was not found at 0xEC04A"}};
  }
  Sonic1DriverRunReport runReport;
  if (!machine.run(soundId, frames, &runReport)) {
    return {.value = {},
            .error = {base::Code::UnsupportedValue,
                      "Sonic 2 original Z80 driver: execution left its VBlank/main-loop boundary (" +
                          machine.debugState() + ")"}};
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
  imported.value.versionText = "Sonic 2 SMPS Z80 original driver";
  imported.value.report.push_back("Sonic 2 original Z80 driver: decompressed 0xEC04A sax driver to 8 KiB Z80 RAM; "
                                  "executed entry 0 + " + std::to_string(runReport.updates) +
                                  " VBlank IM1 handlers; " + std::to_string(runReport.fmRegisterWrites) +
                                  " YM2612 / " + std::to_string(runReport.psgRegisterWrites) + " PSG writes captured");
  return imported;
}

}  // namespace akseq::codec::genesis
