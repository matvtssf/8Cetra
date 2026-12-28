#include "akseq/codec/genesis/sonic2_driver.h"

#include "akseq/codec/genesis/genesis_import.h"
#include "akseq/codec/genesis/vgm.h"
#include "driver_loop.h"
#include "z80/z80.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <string>
#include <utility>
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
  bool run(int soundId, int frames, bool detectLoop, Sonic1DriverRunReport* report);
  std::vector<VgmWrite> takeWrites() { return std::move(writes_); }
  const std::vector<std::uint8_t>& driverImage() const { return driverImage_; }
  const std::vector<std::pair<std::uint64_t, int>>& dacTriggers() const { return dacTriggers_; }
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
  std::vector<std::uint8_t> driverImage_;
  std::vector<std::pair<std::uint64_t, int>> dacTriggers_;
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
  driverImage_ = z80;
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
    // zCurDAC is written with 80h+sample to queue a DAC hit; zDACUpdateTrack
    // has already stored the sequence's 81h-based DAC id in the DAC track's
    // SavedDAC byte (zSongDAC + zTrack.SavedDAC = 1BA5h).
    if (addr == 0x12FF && (value & 0x80u) != 0) {
      const int sequenceId = zram_[0x1BA5];
      if (sequenceId >= 0x81 && sequenceId <= 0x91) {
        dacTriggers_.emplace_back(currentSample_, sequenceId);
      }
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
    // Genesis Z80 bank register: nine serial writes, each shifting in the
    // written byte's LSB (the first write ends up as bank bit 0 / address
    // bit 15).  Any port in 6000..60FF is valid.
    bank_ = ((bank_ >> 1) & 0xFF) | ((value & 1) << 8);
    return;
  }
  // Everything else (Z80 RAM is separate; no DMA devices here) is ignored.
}

bool Sonic2DriverMachine::run(int soundId, int frames, bool detectLoop, Sonic1DriverRunReport* report) {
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
  DriverLoopTracker tracker(detectLoop, 4u * 44100u);
  DriverLoopResult loopResult;
  bool stopped = false;
  int framesRun = 0;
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
    framesRun = i + 1;
    if (tracker.enabled()) {
      std::vector<std::uint32_t> state;
      state.reserve(20);
      bool anyPlaying = false;
      for (int t = 0; t < 10; ++t) {
        const std::uint32_t off = 0x1B98u + static_cast<std::uint32_t>(t) * 0x2Au;
        const std::uint32_t ptr = static_cast<std::uint32_t>(zram_[off + 3]) |
                                  (static_cast<std::uint32_t>(zram_[off + 4]) << 8);
        const bool playing = (zram_[off] & 0x80u) != 0;
        state.push_back(ptr);
        state.push_back(playing ? 1u : 0u);
        state.push_back(zram_[off + 10]);
        for (std::uint32_t b = 32; b < 42; ++b) state.push_back(zram_[off + b]);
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

std::vector<std::int16_t> decodeSonic2Dac(std::span<const std::uint8_t> packed,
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

double sonic2DacRate(std::uint8_t delay) {
  const int counter = delay != 0 ? delay : 256;
  return 2.0 * 3579545.0 / (295.0 + 26.0 * static_cast<double>(counter - 1));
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
  if (maxSeconds <= 0.0 || maxSeconds > 600.0) maxSeconds = 4.0;
  const int frames = std::max(1, static_cast<int>(std::lround(maxSeconds * 60.0)));
  Sonic2DriverMachine machine(rom);
  if (!machine.loadDriver()) {
    return {.value = {},
            .error = {base::Code::CorruptHeader,
                      "Sonic 2 original driver: sax-compressed Z80 driver was not found at 0xEC04A"}};
  }
  Sonic1DriverRunReport runReport;
  const bool music = soundId >= 0x81 && soundId <= 0x9F;
  if (!machine.run(soundId, frames, music, &runReport)) {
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
  if (runReport.looped && runReport.loopEndSample > runReport.loopStartSample) {
    file.header.loopOffset = 1;
    file.header.loopSamples =
        static_cast<std::uint32_t>(runReport.loopEndSample - runReport.loopStartSample);
  }
  if (report != nullptr) *report = runReport;
  GenesisImportOptions options;
  options.maxSeconds = maxSeconds;
  // The driver's YM2612 2Ah traffic is a playback log, not the instrument
  // definition. Use the game's seven DAC sample blocks and its zCurDAC
  // trigger positions instead of splitting that traffic into jittered clips.
  options.includeDacStreams = false;
  // SFX pitch bends are frequent detune/modulation writes; music keeps the slow slur/vibrato filter.
  options.captureFastPitchChanges = !music;
  std::vector<GenesisPerformanceSample> dacSamples;
  std::vector<GenesisPerformanceNote> dacNotes;
  const auto& image = machine.driverImage();
  if (image.size() > 0x124F + 0x22) {
    std::array<std::uint8_t, 16> delta{};
    std::copy_n(image.begin() + 0x1B3, 16, delta.begin());
    static const char* const names[7] = {"Kick", "Snare", "Clap", "Scratch",
                                         "Timpani", "Tom", "Bongo"};
    std::array<std::vector<std::int16_t>, 7> basePcm;
    std::array<bool, 7> baseReady{};
    std::array<int, 7> rowForBase{{-1, -1, -1, -1, -1, -1, -1}};
    for (int i = 0; i < 7; ++i) {
      const std::size_t at = 0x1233u + static_cast<std::size_t>(i) * 4u;
      const std::uint16_t pointer = static_cast<std::uint16_t>(image[at] | (image[at + 1] << 8));
      const std::uint16_t size = static_cast<std::uint16_t>(image[at + 2] | (image[at + 3] << 8));
      const std::size_t romAt = 0xE8000u + (pointer & 0x7FFFu);
      if (size != 0 && romAt + size <= rom.size()) {
        basePcm[static_cast<std::size_t>(i)] =
            decodeSonic2Dac(rom.subspan(romAt, size), delta);
        baseReady[static_cast<std::size_t>(i)] = true;
      }
    }
    for (const auto& [at, sequenceId] : machine.dacTriggers()) {
      const std::size_t playlist = 0x124Fu + static_cast<std::size_t>(sequenceId - 0x81) * 2u;
      if (playlist + 1 >= image.size()) continue;
      const int base = static_cast<int>(image[playlist]) - 0x81;
      if (base < 0 || base >= 7 || !baseReady[static_cast<std::size_t>(base)]) continue;
      if (rowForBase[static_cast<std::size_t>(base)] < 0) {
        const std::uint8_t baseDelay =
            image[0x1250u + static_cast<std::size_t>(base) * 2u];
        GenesisPerformanceSample sample;
        sample.pcm = basePcm[static_cast<std::size_t>(base)];
        sample.sampleRate = static_cast<std::uint32_t>(std::lround(sonic2DacRate(baseDelay)));
        sample.rootKey = 69;
        sample.drum = true;
        sample.name = names[base];
        rowForBase[static_cast<std::size_t>(base)] = static_cast<int>(dacSamples.size());
        dacSamples.push_back(std::move(sample));
      }
      const std::uint8_t delay = image[playlist + 1];
      const std::uint8_t baseDelay =
          image[0x1250u + static_cast<std::size_t>(base) * 2u];
      const double rate = sonic2DacRate(delay);
      const double baseRate = sonic2DacRate(baseDelay);
      const double durationSamples =
          static_cast<double>(basePcm[static_cast<std::size_t>(base)].size()) / rate * 44100.0;
      GenesisPerformanceNote note;
      note.startSample = at;
      note.endSample = at + static_cast<std::uint64_t>(std::max(1.0, durationSamples));
      note.channel = 5;
      note.program = rowForBase[static_cast<std::size_t>(base)];
      note.pitch = 69.0 + 12.0 * std::log2(rate / baseRate);
      if (!dacNotes.empty() && dacNotes.back().channel == 5 && note.startSample < dacNotes.back().endSample) {
        dacNotes.back().endSample = std::max(dacNotes.back().startSample + 1, note.startSample);
      }
      dacNotes.push_back(note);
    }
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
  imported.value.versionText = "Sonic 2 SMPS Z80 original driver";
  imported.value.report.push_back("Sonic 2 original Z80 driver: decompressed 0xEC04A sax driver to 8 KiB Z80 RAM; "
                                  "executed entry 0 + " + std::to_string(runReport.updates) +
                                  " VBlank IM1 handlers; " + std::to_string(runReport.fmRegisterWrites) +
                                  " YM2612 / " + std::to_string(runReport.psgRegisterWrites) + " PSG writes captured; " +
                                  std::to_string(dacTriggerCount) + " DAC trigger(s) mapped to " +
                                  std::to_string(dacSampleCount) + " game sample instrument(s)");
  return imported;
}

}  // namespace akseq::codec::genesis
