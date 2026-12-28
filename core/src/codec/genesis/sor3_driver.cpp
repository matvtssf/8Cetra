#include "akseq/codec/genesis/sor_driver.h"

#include "driver_loop.h"
#include "akseq/codec/genesis/genesis_import.h"
#include "akseq/codec/genesis/vgm.h"
#include "m68k/m68k.h"
#include "m68k/m68k_interp.h"
#include "z80/z80.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <string>
#include <vector>

namespace akseq::codec::genesis {
namespace {

constexpr std::uint32_t kRomSize = 0x300000;
constexpr std::uint32_t kInitDriver = 0x1A8008;
constexpr std::uint32_t kUpdateMusic = 0x1A8000;
constexpr std::uint32_t kSoundCommand = 0x1A8004;
constexpr std::uint32_t kSentinelAddress = 0x700000;
constexpr std::uint32_t kStackTop = 0xFFFFFE00;
constexpr int kUpdatesPerSecond = 60;  // 60 Hz NTSC (PAL compensates 6 updates per 5 50 Hz frames = 60 Hz)
constexpr int kZ80CyclesPerTick = 3579545 / kUpdatesPerSecond;
constexpr double kSor3DacRate = 10000.0;  // Z80 DPCM loop ~358 T-states @ 3.58 MHz (~10.0 kHz across reference VGMs)

struct Sor3DacTrigger {
  std::uint64_t sample = 0;
  int bank = 0;
  int start = 0;
  int length = 0;
};

std::vector<std::int16_t> decodeSor3Dac(std::span<const std::uint8_t> packed) {
  static constexpr std::array<std::uint8_t, 16> kHeader{
      3, 0x00, 0x01, 0x02, 0x06, 0x0C, 0x18, 0x30,
      0x60, 0xA0, 0xD0, 0xE8, 0xF4, 0xFA, 0xFE, 0xFF};
  std::vector<std::int16_t> pcm;
  pcm.reserve((packed.size() * 2 + 8) * 2);
  int value = 0x80;
  int delta = 0;
  for (const std::uint8_t byte : packed) {
    for (const int nibble : {static_cast<int>(byte >> 4), static_cast<int>(byte & 0x0F)}) {
      if (nibble != 0) delta = kHeader[static_cast<std::size_t>(nibble)];
      const int repeats = nibble == 0 ? (kHeader[0] != 0 ? kHeader[0] : 256) : 1;
      for (int n = 0; n < repeats; ++n) {
        value = (value + delta) & 0xFF;
        pcm.push_back(static_cast<std::int16_t>((value - 128) * 256));
      }
    }
  }
  return pcm;
}

struct Sor3LfoChannel {
  std::uint32_t offset = 0;
  int channel = 0;
  bool psg = false;
};

struct Sor3LfoObserved {
  bool active = false;
  bool emittedVibrato = false;
  int delay = 0;
  int speed = 0;
  int depth = 0;
  int step = 0;
  int block = 0;
};

class Sor3DriverMachine {
 public:
  explicit Sor3DriverMachine(std::span<const std::uint8_t> rom)
      : rom_(rom), ram_(0x10000, 0), z80_(0x2000, 0), sentinel_(0x10000, 0) {
    cpu_ = m68k::State{};
    cpu_.bus.user = this;
    cpu_.bus.read8 = &Sor3DriverMachine::read8;
    cpu_.bus.read16 = &Sor3DriverMachine::read16;
    cpu_.bus.write8 = &Sor3DriverMachine::write8;
    cpu_.bus.write16 = &Sor3DriverMachine::write16;
    for (std::uint32_t page = 0; page < 48; ++page) {
      cpu_.bus.rpage[page] = rom_.data() + page * 0x10000u;
    }
    cpu_.bus.rpage[0x70] = sentinel_.data();
    cpu_.bus.rpage[0xFF] = ram_.data();
    cpu_.bus.wpage[0xFF] = ram_.data();
    z80State_ = z80::State{};
    z80State_.bus.user = this;
    z80State_.bus.read = &Sor3DriverMachine::z80Read;
    z80State_.bus.write = &Sor3DriverMachine::z80Write;
    z80State_.bus.in = &Sor3DriverMachine::z80In;
    z80State_.bus.out = &Sor3DriverMachine::z80Out;
  }

  bool run(int soundId, int updates, bool music, bool detectLoop, SorDriverRunReport* report);
  std::vector<VgmWrite> takeWrites() { return std::move(writes_); }
  const std::vector<GenesisSoftwareLfo>& softwareLfos() const { return softwareLfos_; }
  const std::vector<Sor3DacTrigger>& dacTriggers() const { return dacTriggers_; }

 private:
  static Sor3DriverMachine* self(void* user) { return static_cast<Sor3DriverMachine*>(user); }
  static std::uint32_t read8(void* user, std::uint32_t addr) {
    Sor3DriverMachine* m = self(user);
    if (addr >= 0xA00000u && addr < 0xA02000u) return m->z80_[addr & 0x1FFFu];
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
  static std::uint8_t z80Read(void* user, std::uint16_t addr) {
    Sor3DriverMachine* m = self(user);
    if (addr < 0x2000) return m->z80_[addr];
    if (addr >= 0x8000) {
      const std::size_t at = static_cast<std::size_t>(m->z80Bank_) * 0x8000u + (addr & 0x7FFFu);
      return at < m->rom_.size() ? m->rom_[at] : 0;
    }
    return 0;
  }
  static void z80Write(void* user, std::uint16_t addr, std::uint8_t value) {
    self(user)->z80WriteByte(addr, value);
  }
  static std::uint8_t z80In(void* user, std::uint16_t port) {
    (void)user;
    (void)port;
    return 0;
  }
  static void z80Out(void* user, std::uint16_t port, std::uint8_t value) {
    (void)user;
    (void)port;
    (void)value;
  }
  void hardwareWrite8(std::uint32_t addr, std::uint8_t value);
  void z80WriteByte(std::uint16_t addr, std::uint8_t value);
  void runZ80(int cycles);
  bool call(std::uint32_t entry, int blockLimit, std::uint32_t d0 = 0, std::uint32_t d1 = 0);
  void observeLfos(std::uint64_t sample, bool music);

  std::span<const std::uint8_t> rom_;
  std::vector<std::uint8_t> ram_;
  std::vector<std::uint8_t> z80_;
  std::vector<std::uint8_t> sentinel_;
  m68k::State cpu_{};
  std::vector<VgmWrite> writes_;
  std::vector<GenesisSoftwareLfo> softwareLfos_;
  std::array<std::uint8_t, 2> ymLatch_{{0, 0}};
  z80::State z80State_{};
  int z80Bank_ = 0;
  std::vector<Sor3DacTrigger> dacTriggers_;
  std::uint64_t currentSample_ = 0;
  int fmWrites_ = 0;
  int psgWrites_ = 0;
  int dacRegisterWrites_ = 0;
  std::array<Sor3LfoObserved, 8> lfoObserved_{};
};

void Sor3DriverMachine::z80WriteByte(std::uint16_t addr, std::uint8_t value) {
  if (addr < 0x2000) {
    z80_[addr] = value;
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
    case 0x4003: {
      const int port = addr == 0x4003 ? 1 : 0;
      VgmWrite write;
      write.sample = currentSample_;
      write.kind = VgmWriteKind::Ym2612;
      write.port = static_cast<std::uint8_t>(port);
      write.reg = ymLatch_[static_cast<std::size_t>(port)];
      write.value = value;
      writes_.push_back(write);
      ++fmWrites_;
      if (write.reg == 0x2A) ++dacRegisterWrites_;
      return;
    }
    case 0x7F11: {
      VgmWrite write;
      write.sample = currentSample_;
      write.kind = VgmWriteKind::Sn76489;
      write.value = value;
      writes_.push_back(write);
      ++psgWrites_;
      return;
    }
    default:
      break;
  }
  if (addr >= 0x6000 && addr < 0x6100) {
    z80Bank_ = ((z80Bank_ >> 1) & 0xFF) | ((value & 1) << 8);
  }
}

void Sor3DriverMachine::runZ80(int cycles) {
  int budget = std::max(1, cycles);
  while (budget > 0) {
    const std::uint16_t pc = z80State_.pc;
    if (pc == 0x04C0 || pc == 0x0516) {
      const int start = (static_cast<int>(z80State_.d) << 8) | z80State_.e;
      const int length = (static_cast<int>(z80State_.b) << 8) | z80State_.c;
      if (length >= 16 && z80Bank_ >= 0 && z80Bank_ < 96) {
        Sor3DacTrigger trigger;
        trigger.sample = currentSample_;
        trigger.bank = z80Bank_;
        trigger.start = start;
        trigger.length = length;
        dacTriggers_.push_back(trigger);
      }
    }
    budget -= z80::step(&z80State_);
  }
}

void Sor3DriverMachine::hardwareWrite8(std::uint32_t addr, std::uint8_t value) {
  if (addr >= 0xA00000u && addr < 0xA02000u) {
    z80_[addr & 0x1FFFu] = value;
    return;
  }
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
      return;
  }
}

bool Sor3DriverMachine::call(std::uint32_t entry, int blockLimit, std::uint32_t d0, std::uint32_t d1) {
  std::uint32_t oldStack = cpu_.a[7];
  cpu_.a[7] = (cpu_.a[7] - 4) & 0xFFFFFFu;
  m68k::wr32(&cpu_, cpu_.a[7], kSentinelAddress);
  cpu_.d[0] = d0;
  cpu_.d[1] = d1;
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

void Sor3DriverMachine::observeLfos(std::uint64_t sample, bool music) {
  static constexpr std::array<Sor3LfoChannel, 5> kMusicFm{{
      {0xFF9F1E, 0, false}, {0xFF9FC2, 1, false}, {0xFFA066, 2, false},
      {0xFFA2F6, 3, false}, {0xFFA39A, 4, false}}};
  static constexpr std::array<Sor3LfoChannel, 3> kMusicPsg{{
      {0xFFA10A, 0, true}, {0xFFA1AE, 1, true}, {0xFFA252, 2, true}}};
  static constexpr std::array<Sor3LfoChannel, 1> kSfxFm{{{0xFFA4B8, 2, false}}};
  static constexpr std::array<Sor3LfoChannel, 1> kSfxPsg{{{0xFFA55C, 2, true}}};
  int observedIndex = 0;
  auto scan = [&](const Sor3LfoChannel& slot) {
    const std::uint32_t off = slot.offset & 0xFFFFu;
    const bool active = (ram_[off] & 0x40u) != 0;
    const int delay = ram_[off + 0x7E];
    const int speed = ram_[off + 0x7F];
    // 68k stores $80(a6) as a big-endian 16-bit word (move.w d0, $80(a6)).
    const int depth = (static_cast<int>(ram_[off + 0x80]) << 8) |
                      static_cast<int>(ram_[off + 0x81]);
    const int step = static_cast<std::int16_t>(
        (static_cast<unsigned>(ram_[off + 0x82]) << 8) | ram_[off + 0x83]);
    const int block = ram_[off + 0x75] & 0x1F;
    Sor3LfoObserved& old = lfoObserved_[static_cast<std::size_t>(observedIndex++)];
    const bool changed = active != old.active || delay != old.delay || speed != old.speed ||
                         depth != old.depth || step != old.step || block != old.block;
    if (changed) {
      const int effectiveSpeed = speed > 0 ? speed : 256;
      const double rateHz =
          depth > 0 ? static_cast<double>(kUpdatesPerSecond) /
                          (2.0 * static_cast<double>(depth) * static_cast<double>(effectiveSpeed))
                    : 0.0;
      const bool isVibrato = active && step != 0 && depth >= 2 && depth <= 32 &&
                             rateHz >= 2.0 && rateHz <= 25.0;
      if (slot.channel >= 0 && slot.channel < 9) {
        if (isVibrato) {
          GenesisSoftwareLfo event;
          event.sample = sample;
          event.channel = slot.channel;
          event.psg = slot.psg;
          event.delayTicks = 0;
          event.delaySeconds = static_cast<double>(delay) / static_cast<double>(kUpdatesPerSecond);
          event.shape = 9;
          event.action = GenesisSoftwareLfo::Action::Arm;
          const double effectiveStep = std::abs(step) * static_cast<double>(depth);
          event.depthFnumPeakToPeak = slot.psg ? std::ldexp(effectiveStep, -block)
                                               : effectiveStep;
          event.rateHz = rateHz;
          softwareLfos_.push_back(event);
        } else if (old.emittedVibrato) {
          GenesisSoftwareLfo event;
          event.sample = sample;
          event.channel = slot.channel;
          event.psg = slot.psg;
          event.shape = 9;
          event.action = GenesisSoftwareLfo::Action::Off;
          softwareLfos_.push_back(event);
        }
      }
      old = {active, isVibrato, delay, speed, depth, step, block};
    }
  };
  if (music) {
    for (const auto& s : kMusicFm) scan(s);
    for (const auto& s : kMusicPsg) scan(s);
  } else {
    for (const auto& s : kSfxFm) scan(s);
    for (const auto& s : kSfxPsg) scan(s);
  }
}

bool Sor3DriverMachine::run(int soundId, int updates, bool music, bool detectLoop,
                            SorDriverRunReport* report) {
  cpu_.s = 1;
  cpu_.imask = 7;
  cpu_.a[7] = kStackTop;
  cpu_.a[5] = 0xFFFF9F0C;
  cpu_.cycles = 1000000;
  if (!call(kInitDriver, 6000000)) return false;
  // The 68k init has uploaded the 8 KiB Z80 player.  Let it reach its idle
  // polling loop, then feed it the game's command blocks in step with VBlank.
  z80State_.pc = 0;
  z80State_.sp = 0;
  z80State_.cycles = 0;
  runZ80(200000);
  if (!call(kSoundCommand, 6000000, static_cast<std::uint32_t>(soundId), 0)) return false;
  // PlayMusic writes 0x83 to Z80 RAM 0x0003 (silence FM + reset LFO + clear 0x0004).
  // Let the Z80 finish that reset before UpdateMusic #0 writes frame 0's patches/notes/DAC
  // into 0x0017 and sets 0x0004 = 0xFF, otherwise Z80 0x02E8 wipes frame 0 completely.
  runZ80(200000);
  DriverLoopTracker tracker(detectLoop, 4u * 44100u);
  DriverLoopResult loopResult;
  bool stopped = false;
  static constexpr std::array<std::uint32_t, 9> kMusicChannels{
      0xFF9F1E, 0xFF9FC2, 0xFFA066, 0xFFA10A, 0xFFA1AE,
      0xFFA252, 0xFFA2F6, 0xFFA39A, 0xFFA43E};
  int updatesRun = 0;
  for (int i = 0; i < updates; ++i) {
    currentSample_ = static_cast<std::uint64_t>(i) * 44100u / kUpdatesPerSecond;
    cpu_.a[7] = kStackTop;
    if (!call(kUpdateMusic, 6000000)) return false;
    runZ80(kZ80CyclesPerTick);
    updatesRun = i + 1;
    observeLfos(currentSample_, music);
    if (tracker.enabled()) {
      std::vector<std::uint32_t> state;
      state.reserve(9 * 30);
      bool anyPlaying = false;
      for (const std::uint32_t address : kMusicChannels) {
        const std::uint32_t off = address & 0xFFFFu;
        const bool inactive = (ram_[off] & 0x10u) != 0;
        anyPlaying = anyPlaying || !inactive;
        const std::uint32_t ptr = (static_cast<std::uint32_t>(ram_[off + 2]) << 24) |
                                  (static_cast<std::uint32_t>(ram_[off + 3]) << 16) |
                                  (static_cast<std::uint32_t>(ram_[off + 4]) << 8) |
                                  static_cast<std::uint32_t>(ram_[off + 5]);
        state.push_back(ptr);
        for (const std::uint32_t b : {0u, 6u, 7u}) state.push_back(ram_[off + b]);
        for (std::uint32_t b = 0x27; b <= 0x2F; ++b) state.push_back(ram_[off + b]);
      }
      loopResult = tracker.observe(state,
                                   static_cast<std::uint64_t>(i + 1) * 44100u / kUpdatesPerSecond,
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
    currentSample_ = static_cast<std::uint64_t>(updates) * 44100u / kUpdatesPerSecond;
  }
  if (report != nullptr) {
    report->game = SorGame::Sor3;
    report->updates = updatesRun;
    report->fmRegisterWrites = fmWrites_;
    report->psgRegisterWrites = psgWrites_;
    report->capturedSamples = static_cast<int>(currentSample_);
    report->completed = true;
    report->lfoEvents = static_cast<int>(softwareLfos_.size());
    report->dacTriggers = static_cast<int>(dacTriggers_.size());
    report->dacRegisterWrites = dacRegisterWrites_;
    report->looped = stopped && loopResult.looped;
    report->ended = stopped && loopResult.ended;
    report->loopStartSample = static_cast<int>(loopResult.loopStartSample);
    report->loopEndSample = static_cast<int>(loopResult.loopEndSample);
  }
  return true;
}

}  // namespace

base::Result<driver::ImportedSong> importSor3DriverSound(
    std::span<const std::uint8_t> rom, int soundId, double maxSeconds,
    SorDriverRunReport* report) {
  if (!isSor3Rom(rom)) {
    return {.value = {},
            .error = {base::Code::UnsupportedValue,
                      "Streets of Rage 3 original driver: ROM signature not found"}};
  }
  const bool music = soundId >= 0x100 && soundId <= 0x123;
  const bool sfx300 = soundId >= 0x340 && soundId <= 0x395;
  const bool sfx400 = soundId >= 0x4A0 && soundId <= 0x4A5;
  const bool dacSfx = soundId >= 0x200 && soundId <= 0x251;
  if (!music && !sfx300 && !sfx400 && !dacSfx) {
    return {.value = {},
            .error = {base::Code::UnsupportedValue,
                      "Streets of Rage 3 original driver: sound id is not in the music/SFX catalogue"}};
  }
  if (maxSeconds <= 0.0 || maxSeconds > 600.0) maxSeconds = 4.0;
  const int updates = std::max(1, static_cast<int>(std::lround(maxSeconds * static_cast<double>(kUpdatesPerSecond))));
  Sor3DriverMachine machine(rom);
  SorDriverRunReport runReport;
  if (!machine.run(soundId, updates, music, music, &runReport)) {
    return {.value = {},
            .error = {base::Code::UnsupportedValue,
                      "Streets of Rage 3 original driver: execution left its call/return boundary"}};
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
  options.softwareLfos = machine.softwareLfos();
  options.pitchChangesAsSlides = true;
  std::vector<GenesisPerformanceSample> dacSamples;
  std::vector<GenesisPerformanceNote> dacNotes;
  std::vector<std::array<int, 3>> dacKeys;
  std::vector<int> dacRowIndex;
  for (const Sor3DacTrigger& trigger : machine.dacTriggers()) {
    if (trigger.bank < 0 || trigger.bank * 0x8000 + 0x8000 > static_cast<int>(rom.size())) continue;
    if (trigger.start < 0x8000 || trigger.length < 1) continue;
    const std::uint32_t offset = static_cast<std::uint32_t>(trigger.bank) * 0x8000u +
                                 static_cast<std::uint32_t>(trigger.start - 0x8000);
    if (offset + static_cast<std::uint32_t>(trigger.length) > rom.size()) continue;
    int row = -1;
    for (std::size_t i = 0; i < dacKeys.size(); ++i) {
      if (dacKeys[i][0] == trigger.bank && dacKeys[i][1] == trigger.start &&
          dacKeys[i][2] == trigger.length) {
        row = dacRowIndex[i];
        break;
      }
    }
    if (row < 0) {
      auto pcm = decodeSor3Dac(rom.subspan(offset, static_cast<std::size_t>(trigger.length)));
      if (pcm.empty()) continue;
      GenesisPerformanceSample sample;
      sample.pcm = std::move(pcm);
      sample.sampleRate = static_cast<std::uint32_t>(std::lround(kSor3DacRate));
      sample.rootKey = 69;
      sample.drum = true;
      sample.name = "SoR3 DAC " + std::to_string(trigger.bank) + "-" +
                    std::to_string(trigger.start);
      row = static_cast<int>(dacSamples.size());
      dacSamples.push_back(std::move(sample));
      dacKeys.push_back({trigger.bank, trigger.start, trigger.length});
      dacRowIndex.push_back(row);
    }
    GenesisPerformanceNote note;
    note.startSample = trigger.sample;
    note.endSample = trigger.sample + static_cast<std::uint64_t>(
        std::max(1.0, static_cast<double>(dacSamples[static_cast<std::size_t>(row)].pcm.size()) /
                          kSor3DacRate * 44100.0));
    note.channel = 5;
    note.program = row;
    note.pitch = 69.0;
    if (!dacNotes.empty() && dacNotes.back().channel == 5 &&
        note.startSample < dacNotes.back().endSample) {
      dacNotes.back().endSample = std::max(dacNotes.back().startSample + 1, note.startSample);
    }
    dacNotes.push_back(note);
  }
  GenesisImportReport importReport;
  auto imported = importGenesisPerformance(&file, options, config::GenesisVoiceKind::Dac,
                                            std::move(dacSamples), std::move(dacNotes), {},
                                            &importReport);
  if (!imported.ok()) return imported;
  if (report != nullptr) report->dacSamples = importReport.dacClips;
  imported.value.versionText = "Streets of Rage 3 Ancient Music Driver 1.00 original driver";
  imported.value.report.push_back(
      "Streets of Rage 3 original driver: executed Init@0x1A8008, SoundCommand@0x1A8004 and " +
      std::to_string(runReport.updates) + " x Update@0x1A8000 in ROM; " +
      std::to_string(runReport.fmRegisterWrites) + " YM2612 / " +
      std::to_string(runReport.psgRegisterWrites) + " PSG writes captured");
  return imported;
}

}  // namespace akseq::codec::genesis
