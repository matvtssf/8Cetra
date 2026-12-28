#include "akseq/codec/genesis/sonic1_driver.h"

#include "akseq/codec/genesis/genesis_import.h"
#include "akseq/codec/genesis/vgm.h"
#include "driver_loop.h"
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
constexpr std::uint32_t kDacDriverCompressed = 0x72E7C;
constexpr std::uint32_t kDacSampleAddress = 0xA01FFF;
constexpr std::uint32_t kDacTimpaniPitchAddress = 0xA000EA;

struct Sonic1DacTrigger {
  std::uint64_t sample = 0;
  int base = 0;       // 0 Kick, 1 Snare, 2 Timpani
  int rate = 0;       // 0 = use the base sample's own metadata pitch
};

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
    // The next descriptor word is fetched the moment the previous one is
    // exhausted, BEFORE the data pointer consumes any literal/offset bytes
    // belonging to those bits.  Deferring the fetch would read the next word
    // out of order and desynchronise the stream.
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
      // Inline offsets are "byte - 256": always negative.  A signed 8-bit
      // cast would turn 6Dh into +109 instead of -147.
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

std::vector<std::int16_t> decodeSonic1Dac(std::span<const std::uint8_t> packed,
                                          std::span<const std::uint8_t> delta) {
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

double sonic1DacRate(int counter) {
  const int c = counter != 0 ? counter : 1;
  return 3579545.0 / (150.5 + 13.0 * static_cast<double>(c - 1));
}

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

  bool run(int soundId, int updates, bool detectLoop, Sonic1DriverRunReport* report);
  std::vector<VgmWrite> takeWrites() { return std::move(writes_); }
  const std::vector<VgmWrite>& writes() const { return writes_; }
  std::uint64_t currentSample() const { return currentSample_; }
  const std::vector<Sonic1DacTrigger>& dacTriggers() const { return dacTriggers_; }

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
  std::vector<Sonic1DacTrigger> dacTriggers_;
  int pendingTimpaniPitch_ = 0;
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
    case kDacTimpaniPitchAddress:
      pendingTimpaniPitch_ = value;
      return;
    case kDacSampleAddress: {
      // The 68k driver writes the full 81h-based DAC id; the Z80 DECODER later
      // subtracts 81h.  88h..8Dh are translated by the 68k driver into a
      // timpani pitch write plus id 83h, so 83h carries the variant rate.
      const int id = value;
      if (id >= 0x81 && id <= 0x83) {
        Sonic1DacTrigger trigger;
        trigger.sample = currentSample_;
        trigger.base = id - 0x81;
        trigger.rate = trigger.base == 2 ? pendingTimpaniPitch_ : 0;
        dacTriggers_.push_back(trigger);
      }
      pendingTimpaniPitch_ = 0;
      return;
    }
    default:
      // Z80 bus/reset and other Z80 RAM writes (including the DAC status byte
      // the driver polls) are deliberately stubbed: reads return ready and
      // writes are ignored.  The Z80 sample DECODE is not executed here; the
      // importer instead triggers the true ROM sample rows from the driver's
      // own DAC id writes above.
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

bool Sonic1DriverMachine::run(int soundId, int updates, bool detectLoop, Sonic1DriverRunReport* report) {
  cpu_.s = 1;
  cpu_.imask = 7;
  cpu_.a[7] = kStackTop;
  cpu_.a[6] = kSoundRamBase;
  cpu_.cycles = 1000000;
  // Initialise the original driver's own RAM with its own StopAllSound.
  if (!call(kStopAllSound, 2000000)) return false;
  ram_[kSoundQueue0 & 0xFFFFu] = static_cast<std::uint8_t>(soundId & 0xFF);
  DriverLoopTracker tracker(detectLoop, 4u * 44100u);
  DriverLoopResult loopResult;
  bool stopped = false;
  int updatesRun = 0;
  for (int i = 0; i < updates; ++i) {
    currentSample_ = static_cast<std::uint64_t>(i) * 44100u / 60u;
    cpu_.a[7] = kStackTop;
    if (!call(kUpdateMusic, 2000000)) return false;
    updatesRun = i + 1;
    if (tracker.enabled()) {
      std::vector<std::uint32_t> state;
      state.reserve(18);
      bool anyPlaying = false;
      for (int t = 0; t < 9; ++t) {
        const std::uint32_t off = 0xF040u + static_cast<std::uint32_t>(t) * 0x30u;
        const std::uint32_t ptr = (static_cast<std::uint32_t>(ram_[off + 4]) << 24) |
                                  (static_cast<std::uint32_t>(ram_[off + 5]) << 16) |
                                  (static_cast<std::uint32_t>(ram_[off + 6]) << 8) |
                                  static_cast<std::uint32_t>(ram_[off + 7]);
        const bool playing = (ram_[off] & 0x80u) != 0;
        state.push_back(ptr);
        state.push_back(playing ? 1u : 0u);
        state.push_back(ram_[off + 13]);
        for (std::uint32_t b = 36; b < 48; ++b) state.push_back(ram_[off + b]);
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
    report->updates = updatesRun;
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
  if (maxSeconds <= 0.0 || maxSeconds > 600.0) maxSeconds = 4.0;
  const int updates = std::max(1, static_cast<int>(std::lround(maxSeconds * 60.0)));
  Sonic1DriverMachine machine(rom);
  Sonic1DriverRunReport runReport;
  const bool music = soundId >= 0x81 && soundId <= 0x93;
  if (!machine.run(soundId, updates, music, &runReport)) {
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
  if (runReport.looped && runReport.loopEndSample > runReport.loopStartSample) {
    file.header.loopOffset = 1;
    file.header.loopSamples =
        static_cast<std::uint32_t>(runReport.loopEndSample - runReport.loopStartSample);
  }
  if (report != nullptr) *report = runReport;
  GenesisImportOptions options;
  options.maxSeconds = maxSeconds;
  options.includeDacStreams = false;
  // SFX pitch bends are the driver's frequent detune/modulation register writes; keep them all as
  // slurred retunes. Music keeps the slow slur/vibrato filter (Green Hill's pads only).
  options.captureFastPitchChanges = !music;
  std::vector<GenesisPerformanceSample> dacSamples;
  std::vector<GenesisPerformanceNote> dacNotes;
  const auto driver = kosinskiDecompress(
      std::span<const std::uint8_t>(rom.data() + kDacDriverCompressed, rom.size() - kDacDriverCompressed),
      0x2000);
  if (!driver.empty()) {
    const auto word = [&](std::size_t at) -> int {
      return driver[at] | (static_cast<int>(driver[at + 1]) << 8);
    };
    std::size_t table = driver.size();
    for (std::size_t at = 0; at + 24 <= driver.size(); ++at) {
      const int start0 = word(at);
      const int size0 = word(at + 2);
      const int start1 = word(at + 8);
      const int size1 = word(at + 10);
      const int start2 = word(at + 16);
      const int size2 = word(at + 18);
      if (start0 >= static_cast<int>(at + 24) && start0 < start1 && start1 < start2 &&
          size0 > 0 && size1 > 0 && size2 > 0 && size0 < 0x2000 && size1 < 0x2000 &&
          size2 < 0x2000 && start1 == start0 + size0 && start2 == start1 + size1 &&
          start2 + size2 <= static_cast<int>(driver.size())) {
        table = at;
        break;
      }
    }
    static constexpr std::array<std::uint8_t, 16> kDelta{0, 1, 2, 4, 8, 0x10, 0x20, 0x40,
                                                         0x80, 0xFF, 0xFE, 0xFC, 0xF8, 0xF0, 0xE0, 0xC0};
    if (table < driver.size()) {
      struct Bank {
        std::vector<std::int16_t> pcm;
        int pitch = 1;
      };
      std::array<Bank, 3> banks;
      for (int i = 0; i < 3; ++i) {
        const std::size_t entry = table + static_cast<std::size_t>(i) * 8;
        const int start = word(entry);
        const int size = word(entry + 2);
        banks[static_cast<std::size_t>(i)].pitch = std::max(1, word(entry + 4));
        if (start >= 0 && size > 0 && start + size <= static_cast<int>(driver.size())) {
          banks[static_cast<std::size_t>(i)].pcm = decodeSonic1Dac(
              std::span<const std::uint8_t>(driver.data() + start, size), kDelta);
        }
      }
      static const char* const names[3] = {"Kick", "Snare", "Timpani"};
      std::array<int, 3> rows{{-1, -1, -1}};
      for (const Sonic1DacTrigger& trigger : machine.dacTriggers()) {
        if (trigger.base < 0 || trigger.base >= 3) continue;
        Bank& bank = banks[static_cast<std::size_t>(trigger.base)];
        if (bank.pcm.empty()) continue;
        if (rows[static_cast<std::size_t>(trigger.base)] < 0) {
          GenesisPerformanceSample sample;
          sample.pcm = bank.pcm;
          sample.sampleRate = static_cast<std::uint32_t>(std::lround(sonic1DacRate(bank.pitch)));
          sample.rootKey = 69;
          sample.drum = true;
          sample.name = names[trigger.base];
          rows[static_cast<std::size_t>(trigger.base)] = static_cast<int>(dacSamples.size());
          dacSamples.push_back(std::move(sample));
        }
        const int counter = trigger.rate != 0 ? trigger.rate : bank.pitch;
        const double rate = sonic1DacRate(counter);
        const double baseRate = sonic1DacRate(bank.pitch);
        const std::uint64_t duration =
            static_cast<std::uint64_t>(std::max(1.0, bank.pcm.size() / rate * 44100.0));
        GenesisPerformanceNote note;
        note.startSample = trigger.sample;
        note.endSample = trigger.sample + duration;
        note.channel = 5;
        note.program = rows[static_cast<std::size_t>(trigger.base)];
        note.pitch = 69.0 + 12.0 * std::log2(rate / baseRate);
        if (!dacNotes.empty() && dacNotes.back().channel == 5 && note.startSample < dacNotes.back().endSample) {
          dacNotes.back().endSample = std::max(dacNotes.back().startSample + 1, note.startSample);
        }
        dacNotes.push_back(note);
      }
    }
  }
  if (report != nullptr) {
    report->dacTriggers = static_cast<int>(machine.dacTriggers().size());
    report->dacSamples = static_cast<int>(dacSamples.size());
  }
  const std::size_t triggerCount = machine.dacTriggers().size();
  const std::size_t sampleCount = dacSamples.size();
  GenesisImportReport importReport;
  auto imported = importGenesisPerformance(&file, options, config::GenesisVoiceKind::Dac,
                                            std::move(dacSamples), std::move(dacNotes), {},
                                            &importReport);
  if (!imported.ok()) return imported;
  imported.value.versionText = "Sonic 1 SMPS 68k original driver";
  imported.value.report.push_back("Sonic 1 original driver: executed StopAllSound@0x7259E and " +
                                  std::to_string(runReport.updates) + " x UpdateMusic@0x71B4C in ROM; " +
                                  std::to_string(runReport.fmRegisterWrites) + " YM2612 / " +
                                  std::to_string(runReport.psgRegisterWrites) + " PSG writes captured; " +
                                  std::to_string(triggerCount) + " DAC trigger(s) mapped to " +
                                  std::to_string(sampleCount) + " game sample instrument(s)");
  return imported;
}

}  // namespace akseq::codec::genesis
