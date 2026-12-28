#include "akseq/codec/genesis/sor_driver.h"

#include "driver_loop.h"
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
constexpr std::uint32_t kStopAllSound = 0x72F8A;
constexpr std::uint32_t kUpdateMusic = 0x72914;
constexpr std::uint32_t kSoundQueue0 = 0xFFF00A;
constexpr std::uint32_t kSentinelAddress = 0x000F0000;
constexpr std::uint32_t kStackTop = 0xFFFFFE00;
constexpr std::uint32_t kDacDriverCompressed = 0x795A2;
constexpr std::uint32_t kBankedSampleTable = 0x78000;
constexpr std::uint32_t kDacCommandAddress = 0xA01FFF;
constexpr std::uint32_t kDacInternalSampleTable = 0x019B;
constexpr std::uint32_t kDacInternalSampleStart = 0x01C8;
constexpr std::uint32_t kDacInternalSampleEnd = 0x1EC7;
constexpr int kDacInternalEntries = 9;
constexpr int kDacBankedEntries = 8;
constexpr int kDacTotalEntries = kDacInternalEntries + kDacBankedEntries;

std::vector<std::uint8_t> kosinskiDecompress(std::span<const std::uint8_t> src,
                                             std::size_t capacity) {
  std::vector<std::uint8_t> out;
  out.reserve(capacity);
  std::size_t p = 0;
  if (src.size() < 2 || capacity == 0) return {};
  std::uint16_t bits = static_cast<std::uint16_t>(src[p] | (static_cast<unsigned>(src[p + 1]) << 8));
  p += 2;
  int bit = 0;
  bool bitsValid = true;
  const auto nextBit = [&]() -> int {
    if (!bitsValid) return -1;
    const int value = (bits >> bit) & 1;
    ++bit;
    if (bit >= 16) {
      if (p + 2 > src.size()) {
        bitsValid = false;
      } else {
        bits = static_cast<std::uint16_t>(src[p] | (static_cast<unsigned>(src[p + 1]) << 8));
        p += 2;
        bit = 0;
      }
    }
    return value;
  };
  while (out.size() < capacity) {
    const int first = nextBit();
    if (first < 0) break;
    if (first != 0) {
      if (p >= src.size()) break;
      out.push_back(src[p++]);
      continue;
    }
    const int separate = nextBit();
    if (separate < 0) break;
    std::uint32_t count = 0;
    std::int32_t offset = 0;
    if (separate != 0) {
      if (p + 2 > src.size()) return {};
      const std::uint8_t low = src[p++];
      const std::uint8_t high = src[p++];
      count = high & 0x07u;
      if (count == 0) {
        if (p >= src.size()) return {};
        count = src[p++];
        if (count == 0) break;
        if (count == 1) continue;
      } else {
        ++count;
      }
      offset = static_cast<std::int32_t>(0xFFFFE000u | ((high & 0xF8u) << 5) | low);
    } else {
      const int low = nextBit();
      const int high = nextBit();
      if (low < 0 || high < 0) return {};
      count = static_cast<std::uint32_t>(low * 2 + high + 1);
      if (p >= src.size()) return {};
      offset = static_cast<int>(src[p++]) - 256;
    }
    if (offset >= 0 || out.size() < static_cast<std::size_t>(-offset)) return {};
    for (std::uint32_t i = 0; i <= count; ++i) {
      if (out.size() >= capacity) break;
      out.push_back(out[out.size() - static_cast<std::size_t>(-offset)]);
    }
  }
  return out;
}

std::vector<std::int16_t> decodeMucomDac(std::span<const std::uint8_t> blob) {
  std::vector<std::int16_t> pcm;
  if (blob.size() < 16) return pcm;
  pcm.reserve((blob.size() - 16) * 2);
  int value = 0x80;
  int delta = 0;
  for (std::size_t i = 16; i < blob.size(); ++i) {
    for (const int nibble : {static_cast<int>(blob[i] >> 4), static_cast<int>(blob[i] & 0x0F)}) {
      if (nibble != 0) delta = blob[static_cast<std::size_t>(nibble)];
      const int repeats = nibble == 0 ? (blob[0] != 0 ? blob[0] : 256) : 1;
      for (int n = 0; n < repeats; ++n) {
        value = (value + delta) & 0xFF;
        pcm.push_back(static_cast<std::int16_t>((value - 128) * 256));
      }
    }
  }
  return pcm;
}

double mucomDacRate(int pitch, bool banked) {
  const int p = pitch != 0 ? pitch : 256;
  const double cycles = 216.0 + 13.0 * static_cast<double>(p) + (banked ? 6.0 : 0.0);
  return 3579545.0 / cycles;
}

struct DacEntry {
  bool valid = false;
  bool banked = false;
  int pitch = 1;
  std::uint32_t start = 0;
  std::uint32_t length = 0;
  std::vector<std::int16_t> pcm;
  double rate = 0.0;
};

struct Sor1DacTrigger {
  std::uint64_t sample = 0;
  int index = -1;  // 0..16, the Z80 player's own table index
};

struct Sor1LfoObserved {
  bool active = false;
  bool emittedVibrato = false;
  int delay = 0;
  int speed = 0;
  int depth = 0;
  int step = 0;
};

class Sor1DriverMachine {
 public:
  explicit Sor1DriverMachine(std::span<const std::uint8_t> rom)
      : rom_(rom), ram_(0x10000, 0), z80_(0x10000, 0), sentinel_(0x10000, 0) {
    cpu_ = m68k::State{};
    cpu_.bus.user = this;
    cpu_.bus.read8 = &Sor1DriverMachine::read8;
    cpu_.bus.read16 = &Sor1DriverMachine::read16;
    cpu_.bus.write8 = &Sor1DriverMachine::write8;
    cpu_.bus.write16 = &Sor1DriverMachine::write16;
    for (std::uint32_t page = 0; page < 8; ++page) {
      cpu_.bus.rpage[page] = rom_.data() + page * 0x10000u;
    }
    cpu_.bus.rpage[0x0F] = sentinel_.data();
    cpu_.bus.rpage[0xA0] = z80_.data();
    cpu_.bus.rpage[0xFF] = ram_.data();
    cpu_.bus.wpage[0xFF] = ram_.data();
  }

  bool run(int soundId, int updates, bool detectLoop, SorDriverRunReport* report);
  std::vector<VgmWrite> takeWrites() { return std::move(writes_); }
  const std::vector<Sor1DacTrigger>& dacTriggers() const { return dacTriggers_; }
  const std::vector<GenesisSoftwareLfo>& softwareLfos() const { return softwareLfos_; }

 private:
  static Sor1DriverMachine* self(void* user) {
    return static_cast<Sor1DriverMachine*>(user);
  }
  static std::uint32_t read8(void* user, std::uint32_t addr) {
    Sor1DriverMachine* m = self(user);
    if (addr == 0xA01FF6u) return m->dacBusy_ ? 1u : 0u;
    if (addr == 0xA01FFDu) return m->dacBusy_ ? 0x80u : 0u;
    return 0;
  }
  static std::uint32_t read16(void* user, std::uint32_t addr) {
    return (read8(user, addr) << 8) | read8(user, addr + 1);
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
  void loadDacTable();

  std::span<const std::uint8_t> rom_;
  std::vector<std::uint8_t> ram_;
  std::vector<std::uint8_t> z80_;
  std::vector<std::uint8_t> sentinel_;
  m68k::State cpu_{};
  std::vector<VgmWrite> writes_;
  std::vector<Sor1DacTrigger> dacTriggers_;
  std::vector<GenesisSoftwareLfo> softwareLfos_;
  std::array<Sor1LfoObserved, 8> lfoObserved_{};
  std::array<std::uint8_t, 2> ymLatch_{{0, 0}};
  std::uint64_t currentSample_ = 0;
  int fmWrites_ = 0;
  int psgWrites_ = 0;
  bool dacBusy_ = false;
  std::uint64_t dacBusyUntilSample_ = 0;
  std::array<DacEntry, kDacTotalEntries> dac_{};
};

void Sor1DriverMachine::loadDacTable() {
  const auto z80 = kosinskiDecompress(
      std::span<const std::uint8_t>(rom_.data() + kDacDriverCompressed,
                                    rom_.size() - kDacDriverCompressed),
      0x1F00);
  const auto read16 = [](std::span<const std::uint8_t> data, std::uint32_t at) -> int {
    if (at + 2 > data.size()) return 0;
    return data[at] | (static_cast<int>(data[at + 1]) << 8);
  };
  const auto readBlob = [&](bool banked, std::uint32_t start, std::uint32_t length) {
    if (length == 0) return std::vector<std::int16_t>{};
    if (!banked) {
      if (start < kDacInternalSampleStart || start + length > kDacInternalSampleEnd ||
          start + length > z80.size()) {
        return std::vector<std::int16_t>{};
      }
      return decodeMucomDac(std::span<const std::uint8_t>(z80.data() + start, length));
    }
    const std::uint32_t end = kBankedSampleTable + start + length;
    if (start < 0x28u || end > kDacDriverCompressed) return std::vector<std::int16_t>{};
    return decodeMucomDac(
        std::span<const std::uint8_t>(rom_.data() + kBankedSampleTable + start, length));
  };
  for (int i = 0; i < kDacInternalEntries; ++i) {
    const std::uint32_t at = kDacInternalSampleTable + static_cast<std::uint32_t>(i) * 5u;
    DacEntry entry;
    entry.banked = false;
    entry.start = static_cast<std::uint32_t>(read16(z80, at));
    entry.length = static_cast<std::uint32_t>(read16(z80, at + 2));
    entry.pitch = z80.size() > at + 4 ? z80[at + 4] : 1;
    if (entry.length != 0) {
      entry.pcm = readBlob(false, entry.start, entry.length);
      entry.valid = !entry.pcm.empty();
      entry.rate = mucomDacRate(entry.pitch, false);
    }
    dac_[static_cast<std::size_t>(i)] = std::move(entry);
  }
  for (int i = 0; i < kDacBankedEntries; ++i) {
    const std::uint32_t at = kBankedSampleTable + static_cast<std::uint32_t>(i) * 5u;
    DacEntry entry;
    entry.banked = true;
    entry.start = static_cast<std::uint32_t>(rom_[at] | (static_cast<unsigned>(rom_[at + 1]) << 8));
    entry.length = static_cast<std::uint32_t>(rom_[at + 2] | (static_cast<unsigned>(rom_[at + 3]) << 8));
    entry.pitch = rom_[at + 4];
    if (entry.length != 0) {
      entry.pcm = readBlob(true, entry.start, entry.length);
      entry.valid = !entry.pcm.empty();
      entry.rate = mucomDacRate(entry.pitch, true);
    }
    dac_[static_cast<std::size_t>(kDacInternalEntries + i)] = std::move(entry);
  }
}

void Sor1DriverMachine::hardwareWrite8(std::uint32_t addr, std::uint8_t value) {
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
    case kDacCommandAddress: {
      dacBusy_ = false;
      if (value >= 0x81u && value <= 0x91u) {
        const int index = static_cast<int>(value) - 0x81;
        Sor1DacTrigger trigger;
        trigger.sample = currentSample_;
        trigger.index = index;
        dacTriggers_.push_back(trigger);
        if (index >= 0 && index < kDacTotalEntries) {
          const DacEntry& entry = dac_[static_cast<std::size_t>(index)];
          if (entry.valid && entry.rate > 0.0) {
            const std::uint64_t duration = static_cast<std::uint64_t>(
                std::max(1.0, static_cast<double>(entry.pcm.size()) / entry.rate * 44100.0));
            dacBusyUntilSample_ = currentSample_ + duration;
            dacBusy_ = true;
          }
        }
      }
      return;
    }
    default:
      return;
  }
}

bool Sor1DriverMachine::call(std::uint32_t entry, int blockLimit) {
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

bool Sor1DriverMachine::run(int soundId, int updates, bool detectLoop, SorDriverRunReport* report) {
  loadDacTable();
  cpu_.s = 1;
  cpu_.imask = 7;
  cpu_.a[7] = kStackTop;
  cpu_.a[6] = 0xFFFFF000;
  cpu_.cycles = 1000000;
  if (!call(kStopAllSound, 2000000)) return false;
  ram_[kSoundQueue0 & 0xFFFFu] = static_cast<std::uint8_t>(soundId & 0xFF);
  DriverLoopTracker tracker(detectLoop, 4u * 44100u);
  DriverLoopResult loopResult;
  bool stopped = false;
  int updatesRun = 0;
  static constexpr std::array<std::uint32_t, 9> kChannelSlots{
      0xFFF040, 0xFFF070, 0xFFF0A0, 0xFFF0D0, 0xFFF100,
      0xFFF130, 0xFFF160, 0xFFF190, 0xFFF1C0};
  for (int i = 0; i < updates; ++i) {
    currentSample_ = static_cast<std::uint64_t>(i) * 44100u / 60u;
    if (dacBusy_ && currentSample_ >= dacBusyUntilSample_) dacBusy_ = false;
    cpu_.a[7] = kStackTop;
    if (!call(kUpdateMusic, 2000000)) return false;
    updatesRun = i + 1;
    dacBusy_ = currentSample_ + 44100u / 60u < dacBusyUntilSample_;
    auto observeSlot = [&](int slot, std::uint32_t off, int fixedChannel, bool psg) {
      const bool active = (ram_[off] & 0x08u) != 0;
      const int delay = ram_[off + 0x16];
      const int speed = ram_[off + 0x17];
      const int depth = ram_[off + 0x1A];
      const int step = static_cast<std::int16_t>(
          (static_cast<unsigned>(ram_[off + 0x18]) << 8) | ram_[off + 0x19]);
      Sor1LfoObserved& observed = lfoObserved_[static_cast<std::size_t>(slot)];
      const bool changed = active != observed.active || delay != observed.delay ||
                           speed != observed.speed || depth != observed.depth || step != observed.step;
      if (changed) {
        const int rawChannel = ram_[off + 1];
        // Driver channel ids use the YM2612 0x28 encoding (0,1,2,4,5,6);
        // the capture mixer indexes the six hardware channels 0..5.
        const int channel = psg ? fixedChannel : (rawChannel < 3 ? rawChannel : rawChannel - 1);
        const int effectiveSpeed = speed > 0 ? speed : 256;
        const int effectiveDepth = depth > 0 ? depth : 256;
        const double rateHz =
            60.0 / (2.0 * static_cast<double>(effectiveDepth) * static_cast<double>(effectiveSpeed));
        // Only fast, bounded oscillations are periodic vibrato. Slower, larger-depth, or one-way
        // sweeps are pitch bends/dives and must flow through the YM2612/PSG register capture as
        // exact SourcePitchSlide points instead of being folded into clamped 0..127 cent vibrato.
        const bool isVibrato = active && step != 0 && effectiveDepth >= 2 &&
                               effectiveDepth <= 32 && rateHz >= 2.0 && rateHz <= 25.0;
        if (channel >= 0 && channel < 6) {
          if (isVibrato) {
            GenesisSoftwareLfo event;
            event.sample = currentSample_;
            event.channel = channel;
            event.psg = psg;
            event.shape = 9;
            event.delayTicks = 0;
            event.delaySeconds = static_cast<double>(delay) / 60.0;
            event.action = GenesisSoftwareLfo::Action::Arm;
            const double depthUnits = std::abs(step) * static_cast<double>(effectiveDepth);
            event.depthFnumPeakToPeak = psg ? depthUnits / 16.0 : depthUnits;
            event.rateHz = rateHz;
            softwareLfos_.push_back(event);
          } else if (observed.emittedVibrato) {
            GenesisSoftwareLfo event;
            event.sample = currentSample_;
            event.channel = channel;
            event.psg = psg;
            event.shape = 9;
            event.action = GenesisSoftwareLfo::Action::Off;
            event.depthFnumPeakToPeak = 0.0;
            event.rateHz = 0.0;
            softwareLfos_.push_back(event);
          }
        }
        observed = {active, isVibrato, delay, speed, depth, step};
      }
    };
    for (int slot = 0; slot < 5; ++slot) {
      observeSlot(slot, 0xF040u + static_cast<std::uint32_t>(slot) * 0x30u, 0, false);
    }
    for (int slot = 0; slot < 3; ++slot) {
      observeSlot(5 + slot, 0xF160u + static_cast<std::uint32_t>(slot) * 0x30u, slot, true);
    }
    if (tracker.enabled()) {
      std::vector<std::uint32_t> state;
      state.reserve(9 * 22);
      bool anyPlaying = false;
      for (const std::uint32_t slot : kChannelSlots) {
        const std::uint32_t off = slot & 0xFFFFu;
        const std::uint32_t ptr = (static_cast<std::uint32_t>(ram_[off + 4]) << 24) |
                                  (static_cast<std::uint32_t>(ram_[off + 5]) << 16) |
                                  (static_cast<std::uint32_t>(ram_[off + 6]) << 8) |
                                  static_cast<std::uint32_t>(ram_[off + 7]);
        const bool playing = (ram_[off] & 0x80u) != 0;
        state.push_back(ptr);
        state.push_back(playing ? 1u : 0u);
        state.push_back(ram_[off + 13]);
        for (std::uint32_t b = 0; b < 16; ++b) state.push_back(ram_[off + b]);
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
    currentSample_ = static_cast<std::uint64_t>(updates) * 44100u / 60u;
  }
  if (report != nullptr) {
    report->game = SorGame::Sor1;
    report->updates = updatesRun;
    report->fmRegisterWrites = fmWrites_;
    report->psgRegisterWrites = psgWrites_;
    report->capturedSamples = static_cast<int>(currentSample_);
    report->completed = true;
    report->dacTriggers = static_cast<int>(dacTriggers_.size());
    report->lfoEvents = static_cast<int>(softwareLfos_.size());
    report->looped = stopped && loopResult.looped;
    report->ended = stopped && loopResult.ended;
    report->loopStartSample = static_cast<int>(loopResult.loopStartSample);
    report->loopEndSample = static_cast<int>(loopResult.loopEndSample);
  }
  return true;
}

}  // namespace

bool isSor1Rom(std::span<const std::uint8_t> rom) {
  if (rom.size() != kRomSize) return false;
  // The MUCOM 68000 driver's command dispatcher is unique in the image.
  static constexpr std::uint8_t kSignature[] = {
      0x04, 0x05, 0x00, 0xF0, 0x02, 0x45, 0x00, 0xFF, 0xE5, 0x4D, 0x4A,
      0x2B, 0x00, 0x01, 0x6B, 0x04, 0x4E, 0xFB, 0x50, 0x06, 0x4E, 0xFB, 0x50, 0x42};
  return std::search(rom.begin(), rom.end(), std::begin(kSignature), std::end(kSignature)) !=
         rom.end();
}

bool isSor2Rom(std::span<const std::uint8_t> rom) {
  if (rom.size() < 0x40000 + 0x60) return false;
  static constexpr char kMarker[] = "MUSIC DRIVER  Mucom-MD";
  return std::search(rom.begin() + 0x40000, rom.begin() + 0x40060, std::begin(kMarker),
                     std::end(kMarker) - 1) != rom.begin() + 0x40060;
}

bool isSor3Rom(std::span<const std::uint8_t> rom) {
  if (rom.size() < 0x1A8080) return false;
  static constexpr char kMarker[] = "Ancient Music   Driver -MD-";
  return std::search(rom.begin() + 0x1A8000, rom.begin() + 0x1A8080, std::begin(kMarker),
                     std::end(kMarker) - 1) != rom.begin() + 0x1A8080;
}

std::optional<SorGame> detectSorGame(std::span<const std::uint8_t> rom) {
  if (isSor1Rom(rom)) return SorGame::Sor1;
  if (isSor2Rom(rom)) return SorGame::Sor2;
  if (isSor3Rom(rom)) return SorGame::Sor3;
  return std::nullopt;
}

std::vector<int> sorDriverMusicIds(SorGame game) {
  if (game == SorGame::Sor1) {
    std::vector<int> ids;
    for (int id = 0x81; id <= 0x91; ++id) ids.push_back(id);
    return ids;
  }
  if (game == SorGame::Sor2) {
    std::vector<int> ids;
    for (int id = 0x100; id <= 0x11B; ++id) {
      if (id == 0x10C || id == 0x110) continue;  // the game's sound test skips these empty blocks
      ids.push_back(id);
    }
    return ids;
  }
  if (game == SorGame::Sor3) {
    std::vector<int> ids;
    for (int id = 0x100; id <= 0x123; ++id) ids.push_back(id);
    return ids;
  }
  return {};
}

std::vector<int> sorDriverSfxIds(SorGame game) {
  if (game == SorGame::Sor1) {
    std::vector<int> ids;
    for (int id = 0xA0; id <= 0xCF; ++id) ids.push_back(id);
    for (int id = 0xD0; id <= 0xDB; ++id) ids.push_back(id);
    return ids;
  }
  if (game == SorGame::Sor2) {
    std::vector<int> ids;
    for (int id = 0x200; id <= 0x234; ++id) ids.push_back(id);
    for (int id = 0x420; id <= 0x44B; ++id) ids.push_back(id);
    for (int id = 0x450; id <= 0x454; ++id) ids.push_back(id);
    ids.push_back(0x456);
    for (int id = 0x74C; id <= 0x74F; ++id) ids.push_back(id);
    return ids;
  }
  if (game == SorGame::Sor3) {
    std::vector<int> ids;
    for (int id = 0; id <= 8; ++id) ids.push_back(0x200 + id);
    for (int id = 16; id <= 25; ++id) ids.push_back(0x200 + id);
    for (int id = 32; id <= 38; ++id) ids.push_back(0x200 + id);
    for (int id = 48; id <= 54; ++id) ids.push_back(0x200 + id);
    for (int id = 64; id <= 72; ++id) ids.push_back(0x200 + id);
    ids.push_back(0x250);
    ids.push_back(0x251);
    for (int id = 0x340; id <= 0x395; ++id) ids.push_back(id);
    for (int id = 0x4A0; id <= 0x4A5; ++id) ids.push_back(id);
    return ids;
  }
  return {};
}

base::Result<driver::ImportedSong> importSor1DriverSound(
    std::span<const std::uint8_t> rom, int soundId, double maxSeconds,
    SorDriverRunReport* report) {
  if (!isSor1Rom(rom)) {
    return {.value = {},
            .error = {base::Code::UnsupportedValue,
                      "Streets of Rage 1 original driver: ROM signature not found"}};
  }
  if (maxSeconds <= 0.0 || maxSeconds > 600.0) maxSeconds = 4.0;
  const int updates = std::max(1, static_cast<int>(std::lround(maxSeconds * 60.0)));
  const bool music = soundId >= 0x81 && soundId <= 0x91;
  Sor1DriverMachine machine(rom);
  SorDriverRunReport runReport;
  if (!machine.run(soundId, updates, music, &runReport)) {
    return {.value = {},
            .error = {base::Code::UnsupportedValue,
                      "Streets of Rage 1 original driver: execution left its call/return boundary"}};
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

  // Decode the Z80 player's two sample tables (9 internal entries and 8 in
  // the banked ROM window) and turn each trigger into a whole sample note.
  const auto z80 = kosinskiDecompress(
      std::span<const std::uint8_t>(rom.data() + kDacDriverCompressed,
                                    rom.size() - kDacDriverCompressed),
      0x1F00);
  const auto read16 = [](std::span<const std::uint8_t> data, std::uint32_t at) -> int {
    if (at + 2 > data.size()) return 0;
    return data[at] | (static_cast<int>(data[at + 1]) << 8);
  };
  std::array<DacEntry, kDacTotalEntries> entries{};
  for (int i = 0; i < kDacInternalEntries; ++i) {
    const std::uint32_t at = kDacInternalSampleTable + static_cast<std::uint32_t>(i) * 5u;
    DacEntry entry;
    entry.start = static_cast<std::uint32_t>(read16(z80, at));
    entry.length = static_cast<std::uint32_t>(read16(z80, at + 2));
    entry.pitch = z80.size() > at + 4 ? z80[at + 4] : 1;
    if (entry.length >= 16 && entry.start + entry.length <= z80.size()) {
      entry.pcm = decodeMucomDac(
          std::span<const std::uint8_t>(z80.data() + entry.start, entry.length));
      entry.valid = !entry.pcm.empty();
      entry.rate = mucomDacRate(entry.pitch, false);
    }
    entries[static_cast<std::size_t>(i)] = std::move(entry);
  }
  for (int i = 0; i < kDacBankedEntries; ++i) {
    const std::uint32_t at = kBankedSampleTable + static_cast<std::uint32_t>(i) * 5u;
    DacEntry entry;
    entry.banked = true;
    entry.start = static_cast<std::uint32_t>(rom[at] | (static_cast<unsigned>(rom[at + 1]) << 8));
    entry.length = static_cast<std::uint32_t>(rom[at + 2] | (static_cast<unsigned>(rom[at + 3]) << 8));
    entry.pitch = rom[at + 4];
    if (entry.length >= 16 && entry.start >= 0x28u && entry.start + entry.length <=
                                                        kDacDriverCompressed - kBankedSampleTable) {
      entry.pcm = decodeMucomDac(std::span<const std::uint8_t>(
          rom.data() + kBankedSampleTable + entry.start, entry.length));
      entry.valid = !entry.pcm.empty();
      entry.rate = mucomDacRate(entry.pitch, true);
    }
    entries[static_cast<std::size_t>(kDacInternalEntries + i)] = std::move(entry);
  }

  std::vector<GenesisPerformanceSample> samples;
  std::array<int, kDacTotalEntries> rows{};
  rows.fill(-1);
  std::vector<GenesisPerformanceNote> notes;
  for (const Sor1DacTrigger& trigger : machine.dacTriggers()) {
    if (trigger.index < 0 || trigger.index >= kDacTotalEntries) continue;
    DacEntry& entry = entries[static_cast<std::size_t>(trigger.index)];
    if (!entry.valid || entry.rate <= 0.0) continue;
    if (rows[static_cast<std::size_t>(trigger.index)] < 0) {
      GenesisPerformanceSample sample;
      sample.pcm = entry.pcm;
      sample.sampleRate = static_cast<std::uint32_t>(std::lround(entry.rate));
      sample.rootKey = 69;
      sample.drum = true;
      sample.name = "SoR1 DAC " + std::to_string(trigger.index);
      rows[static_cast<std::size_t>(trigger.index)] = static_cast<int>(samples.size());
      samples.push_back(std::move(sample));
    }
    GenesisPerformanceNote note;
    note.startSample = trigger.sample;
    note.endSample = trigger.sample + static_cast<std::uint64_t>(
        std::max(1.0, static_cast<double>(entry.pcm.size()) / entry.rate * 44100.0));
    note.channel = 5;
    note.program = rows[static_cast<std::size_t>(trigger.index)];
    note.pitch = 69.0;
    if (!notes.empty() && notes.back().channel == 5 && note.startSample < notes.back().endSample) {
      notes.back().endSample = std::max(notes.back().startSample + 1, note.startSample);
    }
    notes.push_back(note);
  }

  GenesisImportOptions options;
  options.maxSeconds = maxSeconds;
  options.includeDacStreams = false;
  options.softwareLfos = machine.softwareLfos();
  options.pitchChangesAsSlides = true;
  GenesisImportReport importReport;
  auto imported = importGenesisPerformance(&file, options, config::GenesisVoiceKind::Dac,
                                            std::move(samples), std::move(notes), {},
                                            &importReport);
  if (!imported.ok()) return imported;
  if (report != nullptr) {
    report->dacSamples = importReport.dacClips;
  }
  imported.value.versionText = "Streets of Rage 1 MUCOM 68000 original driver";
  imported.value.report.push_back(
      "Streets of Rage 1 original driver: executed StopAllSound@0x72F8A and " +
      std::to_string(runReport.updates) + " x UpdateMusic@0x72914 in ROM; " +
      std::to_string(runReport.fmRegisterWrites) + " YM2612 / " +
      std::to_string(runReport.psgRegisterWrites) + " PSG writes captured; " +
      std::to_string(runReport.dacTriggers) + " Z80 DAC trigger(s) mapped to " +
      std::to_string(importReport.dacClips) + " game sample row(s)");
  return imported;
}

}  // namespace akseq::codec::genesis
