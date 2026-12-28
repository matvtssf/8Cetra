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
#include <string>
#include <vector>

namespace akseq::codec::genesis {
namespace {

constexpr std::uint32_t kRomSize = 0x200000;
constexpr std::uint32_t kInitDriver = 0x4000C;
constexpr std::uint32_t kUpdateMusic = 0x40000;
constexpr std::uint32_t kUpdateSfx = 0x40004;
constexpr std::uint32_t kSoundCommand = 0x40008;
constexpr std::uint32_t kZ80Image = 0x559C2;
constexpr std::uint32_t kZ80ImageSize = 0x2000;
constexpr std::uint32_t kDacCommandAddress = 0xA01FFF;
constexpr std::uint32_t kSentinelAddress = 0x700000;
constexpr std::uint32_t kStackTop = 0xFFFFFE00;
constexpr int kInternalDacCount = 4;
constexpr int kBankDacTotal = 9 + 20 + 12 + 11 + 10;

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
  return 3579545.0 / (216.0 + 13.0 * static_cast<double>(p) + (banked ? 6.0 : 0.0));
}

struct DacEntry {
  bool valid = false;
  int pitch = 1;
  double rate = 0.0;
  std::vector<std::int16_t> pcm;
};

std::array<DacEntry, kBankDacTotal> readDacEntries(std::span<const std::uint8_t> rom) {
  std::array<DacEntry, kBankDacTotal> out{};
  if (rom.size() < kZ80Image + kZ80ImageSize) return out;
  const auto z80 = rom.subspan(kZ80Image, kZ80ImageSize);
  const auto word = [](std::span<const std::uint8_t> data, std::size_t at) {
    return static_cast<int>(data[at]) | (static_cast<int>(data[at + 1]) << 8);
  };
  for (int i = 0; i < kInternalDacCount; ++i) {
    const std::size_t at = 0x1BFu + static_cast<std::size_t>(i) * 5u;
    const int start = word(z80, at);
    const int length = word(z80, at + 2);
    const int pitch = z80[at + 4];
    if (start < 0 || length < 16 || static_cast<std::size_t>(start + length) > z80.size()) continue;
    DacEntry entry;
    entry.pitch = pitch;
    entry.rate = mucomDacRate(pitch, false);
    entry.pcm = decodeMucomDac(z80.subspan(static_cast<std::size_t>(start),
                                           static_cast<std::size_t>(length)));
    entry.valid = !entry.pcm.empty();
    out[static_cast<std::size_t>(i)] = std::move(entry);
  }
  static constexpr std::array<int, 4> kCounts{20, 12, 11, 10};
  int global = 9;
  for (int bankIndex = 0; bankIndex < static_cast<int>(kCounts.size()); ++bankIndex) {
    const std::uint32_t bankBase = static_cast<std::uint32_t>(12 + bankIndex) * 0x8000u;
    if (bankBase + 0x8000u > rom.size()) break;
    for (int j = 0; j < kCounts[static_cast<std::size_t>(bankIndex)] &&
                    global < kBankDacTotal;
         ++j, ++global) {
      const std::uint32_t at = bankBase + static_cast<std::uint32_t>(j) * 5u;
      const int start = word(rom, at);
      const int length = word(rom, at + 2);
      const int pitch = rom[at + 4];
      if (start < 0 || length < 16 || bankBase + static_cast<std::uint32_t>(start + length) > rom.size()) {
        continue;
      }
      DacEntry entry;
      entry.pitch = pitch;
      entry.rate = mucomDacRate(pitch, true);
      entry.pcm = decodeMucomDac(rom.subspan(bankBase + static_cast<std::uint32_t>(start),
                                             static_cast<std::size_t>(length)));
      entry.valid = !entry.pcm.empty();
      out[static_cast<std::size_t>(global)] = std::move(entry);
    }
  }
  return out;
}

struct Sor2DacTrigger {
  std::uint64_t sample = 0;
  int index = -1;
};

struct Sor2LfoChannel {
  std::uint32_t offset = 0;
  int channel = 0;
  bool psg = false;
};

struct Sor2LfoObserved {
  bool active = false;
  bool emittedVibrato = false;
  int delay = 0;
  int speed = 0;
  int depth = 0;
  int step = 0;
  int block = 0;
};

class Sor2DriverMachine {
 public:
  explicit Sor2DriverMachine(std::span<const std::uint8_t> rom)
      : rom_(rom), ram_(0x10000, 0), z80_(kZ80ImageSize, 0), sentinel_(0x10000, 0) {
    cpu_ = m68k::State{};
    cpu_.bus.user = this;
    cpu_.bus.read8 = &Sor2DriverMachine::read8;
    cpu_.bus.read16 = &Sor2DriverMachine::read16;
    cpu_.bus.write8 = &Sor2DriverMachine::write8;
    cpu_.bus.write16 = &Sor2DriverMachine::write16;
    for (std::uint32_t page = 0; page < 32; ++page) {
      cpu_.bus.rpage[page] = rom_.data() + page * 0x10000u;
    }
    cpu_.bus.rpage[0x70] = sentinel_.data();
    cpu_.bus.rpage[0xFF] = ram_.data();
    cpu_.bus.wpage[0xFF] = ram_.data();
  }

  bool run(int soundId, int updates, bool music, bool detectLoop, SorDriverRunReport* report);
  std::vector<VgmWrite> takeWrites() { return std::move(writes_); }
  const std::vector<Sor2DacTrigger>& dacTriggers() const { return dacTriggers_; }
  const std::vector<GenesisSoftwareLfo>& softwareLfos() const { return softwareLfos_; }

 private:
  static Sor2DriverMachine* self(void* user) { return static_cast<Sor2DriverMachine*>(user); }
  static std::uint32_t read8(void* user, std::uint32_t addr) {
    (void)user;
    (void)addr;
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
  bool call(std::uint32_t entry, int blockLimit, std::uint32_t d0 = 0, std::uint32_t d1 = 0);
  void observeLfos(std::uint64_t sample, bool music);

  std::span<const std::uint8_t> rom_;
  std::vector<std::uint8_t> ram_;
  std::vector<std::uint8_t> z80_;
  std::vector<std::uint8_t> sentinel_;
  m68k::State cpu_{};
  std::vector<VgmWrite> writes_;
  std::vector<Sor2DacTrigger> dacTriggers_;
  std::vector<GenesisSoftwareLfo> softwareLfos_;
  std::array<std::uint8_t, 2> ymLatch_{{0, 0}};
  std::uint64_t currentSample_ = 0;
  int fmWrites_ = 0;
  int psgWrites_ = 0;
  std::array<Sor2LfoObserved, 9> lfoObserved_{};
};

void Sor2DriverMachine::hardwareWrite8(std::uint32_t addr, std::uint8_t value) {
  if (addr >= 0xA00000u && addr < 0xA02000u) {
    z80_[addr & 0x1FFFu] = value;
    if (addr == kDacCommandAddress && value >= 0x81u) {
      Sor2DacTrigger trigger;
      trigger.sample = currentSample_;
      trigger.index = static_cast<int>(value) - 0x81;
      if (trigger.index >= 0 && trigger.index < kBankDacTotal) dacTriggers_.push_back(trigger);
    }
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

bool Sor2DriverMachine::call(std::uint32_t entry, int blockLimit, std::uint32_t d0, std::uint32_t d1) {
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

void Sor2DriverMachine::observeLfos(std::uint64_t sample, bool music) {
  static constexpr std::array<Sor2LfoChannel, 6> kMusicFm{{
      {0xFFA014, 0, false}, {0xFFA0B4, 1, false}, {0xFFA154, 2, false},
      {0xFFA3D4, 3, false}, {0xFFA474, 4, false}, {0xFFA514, 5, false}}};
  static constexpr std::array<Sor2LfoChannel, 3> kMusicPsg{{
      {0xFFA1F4, 0, true}, {0xFFA294, 1, true}, {0xFFA334, 2, true}}};
  static constexpr std::array<Sor2LfoChannel, 2> kSfxFm{{
      {0xFFA5B4, 1, false}, {0xFFA654, 2, false}}};
  static constexpr std::array<Sor2LfoChannel, 2> kSfxPsg{{
      {0xFFA6F4, 1, true}, {0xFFA794, 2, true}}};
  int observedIndex = 0;
  auto scan = [&](const Sor2LfoChannel& slot) {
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
    Sor2LfoObserved& old = lfoObserved_[static_cast<std::size_t>(observedIndex++)];
    const bool changed = active != old.active || delay != old.delay || speed != old.speed ||
                         depth != old.depth || step != old.step || block != old.block;
    if (changed) {
      const int effectiveSpeed = speed > 0 ? speed : 256;
      const double rateHz =
          depth > 0 ? 60.0 / (2.0 * static_cast<double>(depth) * static_cast<double>(effectiveSpeed))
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
          event.delaySeconds = static_cast<double>(delay) / 60.0;
          event.shape = 9;
          event.action = GenesisSoftwareLfo::Action::Arm;
          const double effectiveStep = std::abs(step) * static_cast<double>(depth);
          // FM adds the accumulator directly to the F-number; PSG shifts it
          // by the note's octave before adding it to the tone period.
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

bool Sor2DriverMachine::run(int soundId, int updates, bool music, bool detectLoop,
                            SorDriverRunReport* report) {
  cpu_.s = 1;
  cpu_.imask = 7;
  cpu_.a[7] = kStackTop;
  cpu_.a[5] = 0xFFFFA000;
  cpu_.cycles = 1000000;
  if (!call(kInitDriver, 4000000)) return false;
  if (!call(kSoundCommand, 4000000, static_cast<std::uint32_t>(soundId), 0)) return false;
  DriverLoopTracker tracker(detectLoop, 4u * 44100u);
  DriverLoopResult loopResult;
  bool stopped = false;
  int updatesRun = 0;
  static constexpr std::array<std::uint32_t, 6> kMusicFm{
      0xFFA014, 0xFFA0B4, 0xFFA154, 0xFFA3D4, 0xFFA474, 0xFFA514};
  static constexpr std::array<std::uint32_t, 3> kMusicPsg{0xFFA1F4, 0xFFA294, 0xFFA334};
  for (int i = 0; i < updates; ++i) {
    currentSample_ = static_cast<std::uint64_t>(i) * 44100u / 60u;
    cpu_.a[7] = kStackTop;
    if (!call(kUpdateMusic, 4000000)) return false;
    cpu_.a[7] = kStackTop;
    if (!call(kUpdateSfx, 4000000)) return false;
    updatesRun = i + 1;
    observeLfos(currentSample_, music);
    if (tracker.enabled()) {
      std::vector<std::uint32_t> state;
      state.reserve(9 * 60);
      bool anyPlaying = false;
      auto appendChannel = [&](std::uint32_t address) {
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
      };
      for (const std::uint32_t slot : kMusicFm) appendChannel(slot);
      for (const std::uint32_t slot : kMusicPsg) appendChannel(slot);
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
    report->game = SorGame::Sor2;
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

base::Result<driver::ImportedSong> importSor2DriverSound(
    std::span<const std::uint8_t> rom, int soundId, double maxSeconds,
    SorDriverRunReport* report) {
  if (!isSor2Rom(rom)) {
    return {.value = {},
            .error = {base::Code::UnsupportedValue,
                      "Streets of Rage 2 original driver: ROM signature not found"}};
  }
  const bool music = soundId >= 0x100 && soundId <= 0x11B && soundId != 0x10C && soundId != 0x110;
  const bool dacSfx = soundId >= 0x200 && soundId <= 0x234;
  const bool fmSfx = (soundId >= 0x420 && soundId <= 0x44B) ||
                     (soundId >= 0x450 && soundId <= 0x454) || soundId == 0x456;
  const bool psgSfx = soundId >= 0x74C && soundId <= 0x74F;
  if (!music && !dacSfx && !fmSfx && !psgSfx) {
    return {.value = {},
            .error = {base::Code::UnsupportedValue,
                      "Streets of Rage 2 original driver: sound id is not in the music/SFX catalogue"}};
  }
  if (maxSeconds <= 0.0 || maxSeconds > 600.0) maxSeconds = 4.0;
  const int updates = std::max(1, static_cast<int>(std::lround(maxSeconds * 60.0)));
  Sor2DriverMachine machine(rom);
  SorDriverRunReport runReport;
  if (!machine.run(soundId, updates, music, music, &runReport)) {
    return {.value = {},
            .error = {base::Code::UnsupportedValue,
                      "Streets of Rage 2 original driver: execution left its call/return boundary"}};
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

  const auto entries = readDacEntries(rom);
  std::vector<GenesisPerformanceSample> samples;
  std::vector<GenesisPerformanceNote> notes;
  std::array<int, kBankDacTotal> rows{};
  rows.fill(-1);
  for (const Sor2DacTrigger& trigger : machine.dacTriggers()) {
    if (trigger.index < 0 || trigger.index >= kBankDacTotal) continue;
    const DacEntry& entry = entries[static_cast<std::size_t>(trigger.index)];
    if (!entry.valid || entry.rate <= 0.0) continue;
    if (rows[static_cast<std::size_t>(trigger.index)] < 0) {
      GenesisPerformanceSample sample;
      sample.pcm = entry.pcm;
      sample.sampleRate = static_cast<std::uint32_t>(std::lround(entry.rate));
      sample.rootKey = 69;
      sample.drum = true;
      sample.name = "SoR2 DAC " + std::to_string(trigger.index);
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
                                            std::move(samples), std::move(notes), {}, &importReport);
  if (!imported.ok()) return imported;
  if (report != nullptr) report->dacSamples = importReport.dacClips;
  imported.value.versionText = "Streets of Rage 2 Mucom-MD 0.85 original driver";
  imported.value.report.push_back(
      "Streets of Rage 2 original driver: executed Init@0x4000C, SoundCommand@0x40008 and " +
      std::to_string(runReport.updates) + " x Update@0x40000/0x40004 in ROM; " +
      std::to_string(runReport.fmRegisterWrites) + " YM2612 / " +
      std::to_string(runReport.psgRegisterWrites) + " PSG writes captured; " +
      std::to_string(runReport.dacTriggers) + " Z80 DAC trigger(s) mapped to " +
      std::to_string(importReport.dacClips) + " game sample row(s)");
  return imported;
}

base::Result<driver::ImportedSong> importSorDriverSound(
    std::span<const std::uint8_t> rom, SorGame game, int soundId, double maxSeconds,
    SorDriverRunReport* report) {
  if (game == SorGame::Sor1) return importSor1DriverSound(rom, soundId, maxSeconds, report);
  if (game == SorGame::Sor2) return importSor2DriverSound(rom, soundId, maxSeconds, report);
  if (game == SorGame::Sor3) return importSor3DriverSound(rom, soundId, maxSeconds, report);
  return {.value = {},
          .error = {base::Code::UnsupportedValue,
                    "Streets of Rage original driver: this game loader is not implemented yet"}};
}

}  // namespace akseq::codec::genesis
