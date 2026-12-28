#include "akseq/codec/genesis/sonic_cd_pcm_driver.h"

#include "driver_loop.h"
#include "akseq/codec/genesis/vgm.h"
#include "m68k/m68k.h"
#include "m68k/m68k_interp.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <map>
#include <string>
#include <tuple>
#include <vector>

namespace akseq::codec::genesis {
namespace {

constexpr std::uint32_t kProgramRamSize = 0x80000;
constexpr std::uint32_t kPcmBankBase = 0x40000;
constexpr std::uint32_t kPcmDriver = 0x40010;       // PCMDrvRun (JMP UpdateDriver)
constexpr std::uint32_t kPcmVariables = 0x40018;    // DriverOrigin + 8
// Variables layout (_Variables.inc): pdrvSndPlay at +09h, pdrvQueue at +0Ah
// (four slots), pdrvSFXMode at +0Eh.
constexpr std::uint32_t kPcmQueue = kPcmVariables + 10;
constexpr std::uint32_t kPcmSfxMode = kPcmVariables + 14;
constexpr std::uint32_t kTrackSongBase = kPcmVariables + 0x80;
constexpr std::uint32_t kTrackSfxBase = kPcmVariables + 0x500;
constexpr std::uint32_t kTrackSize = 0x80;
constexpr int kSongTrackCount = 9;  // rhythm + PCM1..8
constexpr int kSfxTrackCount = 8;
constexpr std::uint32_t kSentinelAddress = 0x07F000;
constexpr std::uint32_t kStackTop = 0x07FF00;

// The Sega CD sub-CPU timer: 12.5 MHz / 384, reload 255, and RunPCMDriver
// toggles its flag so the driver runs on every second interrupt.
constexpr double kPcmDriverRate = (12500000.0 / 384.0) / (255.0 + 1.0) / 2.0;

int be16(const std::vector<std::uint8_t>& bytes, std::size_t at) {
  if (at + 2 > bytes.size()) return 0;
  return (static_cast<int>(bytes[at]) << 8) | bytes[at + 1];
}

std::uint32_t be32(const std::vector<std::uint8_t>& bytes, std::size_t at) {
  if (at + 4 > bytes.size()) return 0;
  return (static_cast<std::uint32_t>(bytes[at]) << 24) |
         (static_cast<std::uint32_t>(bytes[at + 1]) << 16) |
         (static_cast<std::uint32_t>(bytes[at + 2]) << 8) | bytes[at + 3];
}

class SonicCdPcmMachine {
 public:
  explicit SonicCdPcmMachine(std::span<const std::uint8_t> bank)
      : bank_(bank), ram_(kProgramRamSize, 0) {
    std::copy_n(bank_.begin(), std::min<std::size_t>(bank_.size(), kProgramRamSize - kPcmBankBase),
                ram_.begin() + kPcmBankBase);
    cpu_ = m68k::State{};
    cpu_.bus.user = this;
    cpu_.bus.read8 = &SonicCdPcmMachine::read8;
    cpu_.bus.read16 = &SonicCdPcmMachine::read16;
    cpu_.bus.write8 = &SonicCdPcmMachine::write8;
    cpu_.bus.write16 = &SonicCdPcmMachine::write16;
    for (std::uint32_t page = 0; page < 8; ++page) {
      cpu_.bus.rpage[page] = ram_.data() + page * 0x10000u;
      cpu_.bus.wpage[page] = ram_.data() + page * 0x10000u;
    }
  }

  bool run(int soundId, int updates, bool detectLoop, SonicCdPcmRunReport* report);
  std::vector<GenesisPerformanceSample> takeSamples() { return std::move(samples_); }
  std::vector<GenesisPerformanceNote> takeNotes() { return std::move(notes_); }
  std::vector<GenesisPerformanceControl> takeControls() { return std::move(controls_); }

 private:
  struct ActiveNote {
    bool active = false;
    std::size_t note = 0;
  };
  struct NoteKey {
    std::uint32_t start = 0;
    std::uint32_t size = 0;
    std::uint32_t loop = 0;
    bool operator<(const NoteKey& other) const noexcept {
      return std::tie(start, size, loop) < std::tie(other.start, other.size, other.loop);
    }
  };

  static SonicCdPcmMachine* self(void* user) { return static_cast<SonicCdPcmMachine*>(user); }
  static std::uint32_t read8(void* user, std::uint32_t addr) {
    (void)user;
    // PCM channel current-address reads are only used by the streaming
    // scheduler.  Returning zero makes it stream conservatively; the audible
    // model comes from the driver's own note schedule and full sample data.
    (void)addr;
    return 0;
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
  bool call(std::uint32_t entry, int blockLimit);
  void hardwareWrite8(std::uint32_t addr, std::uint8_t value);
  void startNote(int channel);
  void closeNote(int channel, std::uint64_t atSample);
  [[nodiscard]] std::uint32_t trackForChannel(int channel) const;

  std::span<const std::uint8_t> bank_;
  std::vector<std::uint8_t> ram_;
  m68k::State cpu_{};
  std::uint64_t currentSample_ = 0;
  int pcmChannel_ = 0;
  std::array<std::uint16_t, 8> pcmFreq_{};
  std::array<std::uint8_t, 8> pcmVolume_{};
  std::array<std::uint8_t, 8> pcmPan_{};
  std::array<ActiveNote, 8> active_{};
  std::map<NoteKey, int> sampleIndex_;
  std::vector<GenesisPerformanceSample> samples_;
  std::vector<GenesisPerformanceNote> notes_;
  std::vector<GenesisPerformanceControl> controls_;
  int pcmWrites_ = 0;
};

std::uint32_t SonicCdPcmMachine::trackForChannel(int channel) const {
  const bool sfx = (ram_[kPcmSfxMode] & 0x80u) != 0;
  const std::uint32_t base = sfx ? kTrackSfxBase : kTrackSongBase;
  const int count = sfx ? kSfxTrackCount : kSongTrackCount;
  for (int i = 0; i < count; ++i) {
    const std::uint32_t track = base + static_cast<std::uint32_t>(i) * kTrackSize;
    const std::uint8_t channelByte = ram_[track + 1];
    const std::uint8_t flags = ram_[track];
    if (static_cast<int>(channelByte) == channel && (flags & 0x80u) != 0 &&
        (flags & 0x02u) == 0) {
      return track;
    }
  }
  return 0;
}

void SonicCdPcmMachine::closeNote(int channel, std::uint64_t atSample) {
  if (channel < 0 || channel >= 8) return;
  ActiveNote& active = active_[static_cast<std::size_t>(channel)];
  if (!active.active) return;
  GenesisPerformanceNote& note = notes_[active.note];
  note.endSample = std::max(note.startSample + 1, atSample);
  active.active = false;
}

void SonicCdPcmMachine::startNote(int channel) {
  if (channel < 0 || channel >= 8) return;
  const std::uint32_t track = trackForChannel(channel);
  if (track == 0) return;
  const std::uint16_t step = pcmFreq_[static_cast<std::size_t>(channel)];
  if (step == 0) return;
  const std::uint32_t start = be32(ram_, track + 40);
  const std::uint32_t size = be32(ram_, track + 28);
  const std::uint32_t loop = be32(ram_, track + 44);
  if (size == 0 || start < kPcmBankBase ||
      static_cast<std::uint64_t>(start - kPcmBankBase) + size > bank_.size()) {
    return;
  }
  closeNote(channel, currentSample_);
  const NoteKey key{start, size, loop};
  int row = -1;
  const auto found = sampleIndex_.find(key);
  if (found != sampleIndex_.end()) {
    row = found->second;
  } else {
    GenesisPerformanceSample sample;
    sample.sampleRate = 32552;  // RF5C164 chip rate 12.5 MHz / 384
    sample.rootKey = 69;
    sample.loopStart = std::min(loop, size);
    sample.loopEnd = size;
    sample.looping = loop < size;
    sample.pcm.reserve(size);
    for (std::uint32_t i = 0; i < size; ++i) {
      const std::uint8_t byte = bank_[start - kPcmBankBase + i];
      const int magnitude = static_cast<int>(byte & 0x7Fu) * 256;
      sample.pcm.push_back(static_cast<std::int16_t>((byte & 0x80u) != 0 ? magnitude : -magnitude));
    }
    char name[64];
    std::snprintf(name, sizeof(name), "Sonic CD PCM %02zu", samples_.size() + 1);
    sample.name = name;
    row = static_cast<int>(samples_.size());
    samples_.push_back(std::move(sample));
    sampleIndex_.emplace(key, row);
  }
  GenesisPerformanceNote note;
  note.startSample = currentSample_;
  note.endSample = currentSample_ + 1;
  note.channel = channel;
  note.program = row;
  note.pitch = 69.0 + 12.0 * std::log2(static_cast<double>(step) / 2048.0);
  active_[static_cast<std::size_t>(channel)] = {true, notes_.size()};
  notes_.push_back(note);
}

void SonicCdPcmMachine::hardwareWrite8(std::uint32_t addr, std::uint8_t value) {
  if (addr < 0xFF0001 || addr > 0xFF0011 || (addr & 1u) == 0) return;
  const int reg = static_cast<int>((addr - 0xFF0001u) / 2u);
  ++pcmWrites_;
  switch (reg) {
    case 0:
      if (pcmChannel_ >= 0 && pcmChannel_ < 8) {
        pcmVolume_[static_cast<std::size_t>(pcmChannel_)] = value;
        controls_.push_back({currentSample_, pcmChannel_, false,
                             static_cast<double>(value) / 255.0});
      }
      return;
    case 1:
      if (pcmChannel_ >= 0 && pcmChannel_ < 8) {
        pcmPan_[static_cast<std::size_t>(pcmChannel_)] = value;
        controls_.push_back({currentSample_, pcmChannel_, true,
                             std::clamp((static_cast<double>(value >> 4) -
                                         static_cast<double>(value & 0x0Fu)) /
                                            15.0,
                                        -1.0, 1.0)});
      }
      return;
    case 2: {
      const int c = pcmChannel_;
      if (c >= 0 && c < 8) {
        pcmFreq_[static_cast<std::size_t>(c)] =
            static_cast<std::uint16_t>((pcmFreq_[static_cast<std::size_t>(c)] & 0xFF00u) | value);
      }
      return;
    }
    case 3: {
      const int c = pcmChannel_;
      if (c >= 0 && c < 8) {
        pcmFreq_[static_cast<std::size_t>(c)] =
            static_cast<std::uint16_t>((pcmFreq_[static_cast<std::size_t>(c)] & 0x00FFu) |
                                       (static_cast<std::uint16_t>(value) << 8));
        startNote(c);
      }
      return;
    }
    case 7:
      if ((value & 0x40u) != 0) pcmChannel_ = value & 7u;
      return;
    case 8:
      for (int c = 0; c < 8; ++c) {
        if ((value & (1u << c)) != 0) closeNote(c, currentSample_);
      }
      return;
    default:
      return;
  }
}

bool SonicCdPcmMachine::call(std::uint32_t entry, int blockLimit) {
  const std::uint32_t oldStack = cpu_.a[7];
  cpu_.a[7] = (cpu_.a[7] - 4u) & 0xFFFFFFu;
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

bool SonicCdPcmMachine::run(int soundId, int updates, bool detectLoop, SonicCdPcmRunReport* report) {
  cpu_.s = 1;
  cpu_.imask = 7;
  cpu_.a[7] = kStackTop;
  cpu_.cycles = 1000000;
  // First UpdateDriver call (empty queue) initialises the original driver.
  currentSample_ = 0;
  if (!call(kPcmDriver, 40000000)) return false;
  ram_[kPcmQueue] = static_cast<std::uint8_t>(soundId & 0xFF);
  DriverLoopTracker tracker(detectLoop, 4u * 44100u);
  DriverLoopResult loopResult;
  bool stopped = false;
  int updatesRun = 0;
  for (int i = 0; i < updates; ++i) {
    currentSample_ = static_cast<std::uint64_t>(std::llround(i * 44100.0 / kPcmDriverRate));
    cpu_.a[7] = kStackTop;
    if (!call(kPcmDriver, 2000000)) return false;
    updatesRun = i + 1;
    if (tracker.enabled()) {
      std::vector<std::uint32_t> state;
      state.reserve(18);
      bool anyPlaying = false;
      for (int t = 0; t < 9; ++t) {
        const std::uint32_t off = kTrackSongBase + static_cast<std::uint32_t>(t) * kTrackSize;
        const std::uint32_t ptr = (static_cast<std::uint32_t>(ram_[off + 4]) << 24) |
                                  (static_cast<std::uint32_t>(ram_[off + 5]) << 16) |
                                  (static_cast<std::uint32_t>(ram_[off + 6]) << 8) |
                                  static_cast<std::uint32_t>(ram_[off + 7]);
        const bool playing = (ram_[off] & 0x80u) != 0;
        state.push_back(ptr);
        state.push_back(playing ? 1u : 0u);
        state.push_back(ram_[off + 10]);
        for (std::uint32_t b = 0x40; b < 0x80; ++b) state.push_back(ram_[off + b]);
        anyPlaying = anyPlaying || playing;
      }
      loopResult = tracker.observe(
          state,
          static_cast<std::uint64_t>(std::llround((i + 1) * 44100.0 / kPcmDriverRate)),
          anyPlaying);
      if (loopResult.stop) {
        stopped = true;
        break;
      }
    }
  }
  std::uint64_t end =
      static_cast<std::uint64_t>(std::llround(updates * 44100.0 / kPcmDriverRate));
  if (stopped && loopResult.looped) end = loopResult.loopEndSample;
  else if (stopped && loopResult.ended) end = loopResult.endedSample + 11025u;
  currentSample_ = end;
  for (int c = 0; c < 8; ++c) closeNote(c, end);
  if (report != nullptr) {
    report->updates = updatesRun;
    report->driverCalls = updatesRun + 1;
    report->pcmRegisterWrites = pcmWrites_;
    report->notes = static_cast<int>(notes_.size());
    report->samples = static_cast<int>(samples_.size());
    report->capturedSamples = static_cast<int>(end);
    report->completed = true;
    report->looped = stopped && loopResult.looped;
    report->ended = stopped && loopResult.ended;
    report->loopStartSample = static_cast<int>(loopResult.loopStartSample);
    report->loopEndSample = static_cast<int>(loopResult.loopEndSample);
  }
  return true;
}

}  // namespace

bool isSonicCdPcmBank(std::span<const std::uint8_t> bank) noexcept {
  return bank.size() >= 0x100 && std::equal(bank.begin(), bank.begin() + 6, "SNCBNK") &&
         bank[0x10] == 0x4E && bank[0x11] == 0xFA;
}

std::vector<SonicCdPcmBankInfo> sonicCdPcmBanks() {
  return {
      {"SNCBNK1B.BIN", "Palmtree Panic"},
      {"SNCBNK3B.BIN", "Collision Chaos"},
      {"SNCBNK4B.BIN", "Tidal Tempest"},
      {"SNCBNK5B.BIN", "Quartz Quadrant"},
      {"SNCBNK6B.BIN", "Wacky Workbench"},
      {"SNCBNK7B.BIN", "Stardust Speedway"},
      {"SNCBNK8B.BIN", "Metallic Madness"},
      {"SNCBNKB1.BIN", "Boss"},
      {"SNCBNKB2.BIN", "Final Boss"},
  };
}

std::vector<int> sonicCdPcmMusicIds() { return {0x81}; }

std::vector<int> sonicCdPcmSfxIds() {
  std::vector<int> ids;
  for (int id = 0xB0; id <= 0xBA; ++id) ids.push_back(id);
  return ids;
}

std::vector<int> sonicCdPcmBankSfxIds(std::span<const std::uint8_t> bank) {
  std::vector<int> ids;
  if (!isSonicCdPcmBank(bank)) return ids;
  constexpr std::uint32_t kBase = 0x40000;
  const auto be32 = [&](std::size_t at) -> std::uint32_t {
    if (at + 4 > bank.size()) return 0;
    return (static_cast<std::uint32_t>(bank[at]) << 24) |
           (static_cast<std::uint32_t>(bank[at + 1]) << 16) |
           (static_cast<std::uint32_t>(bank[at + 2]) << 8) |
           static_cast<std::uint32_t>(bank[at + 3]);
  };
  // DriverInfo is the ten-long record ending GetPointers: field 6 is
  // PCMS_START (B0h) and field 7 is PCMDrvOrigin (40010h in program RAM),
  // while fields 0/2/3 point at the song/SFX tables inside this bank.
  std::size_t sfxIndex = bank.size();
  for (std::size_t at = 0; at + 40 <= bank.size(); ++at) {
    if (be32(at + 24) != 0xB0u || be32(at + 28) != 0x40010u) continue;
    const std::uint32_t songIndex = be32(at + 8);
    const std::uint32_t sfx = be32(at + 12);
    if (songIndex < kBase || songIndex >= kBase + bank.size()) continue;
    if (sfx < kBase || sfx + 4u * 16u > kBase + bank.size()) continue;
    sfxIndex = sfx - kBase;
    break;
  }
  if (sfxIndex == bank.size()) return ids;
  for (int id = 0xB0; id <= 0xBF; ++id) {
    const std::size_t slot = sfxIndex + static_cast<std::size_t>(id - 0xB0) * 4u;
    if (slot + 4 > bank.size()) break;
    const std::uint32_t ptr = be32(slot);
    if (ptr < kBase || ptr + 12 > kBase + bank.size()) continue;
    const std::size_t q = ptr - kBase;
    if (bank[q + 3] == 0) continue;
    const std::uint16_t dataOffset =
        static_cast<std::uint16_t>((static_cast<unsigned>(bank[q + 6]) << 8) | bank[q + 7]);
    const std::size_t data = q + dataOffset;
    if (data >= bank.size()) continue;
    // F2 = Stop (the Blank/blank SFX rows), FE = TrkCmd_Invalid ("Unknown").
    if (bank[data] == 0xF2 || bank[data] == 0xFE) continue;
    ids.push_back(id);
  }
  return ids;
}

base::Result<driver::ImportedSong> importSonicCdPcmSound(
    std::span<const std::uint8_t> bank, int soundId, double maxSeconds,
    SonicCdPcmRunReport* report) {
  if (!isSonicCdPcmBank(bank)) {
    return {.value = {},
            .error = {base::Code::CorruptHeader,
                      "Sonic CD SMPS-PCM driver: the SNCBNK bank image was not recognised"}};
  }
  if (bank.size() > kProgramRamSize - kPcmBankBase) {
    return {.value = {},
            .error = {base::Code::UnsupportedValue,
                      "Sonic CD SMPS-PCM driver: bank is larger than the sub-CPU program RAM window"}};
  }
  if (maxSeconds <= 0.0 || maxSeconds > 600.0) maxSeconds = 8.0;
  if (soundId != 0x81) {
    const std::vector<int> validSfx = sonicCdPcmBankSfxIds(bank);
    if (std::find(validSfx.begin(), validSfx.end(), soundId) == validSfx.end()) {
      return {.value = {},
              .error = {base::Code::UnsupportedValue,
                        "Sonic CD SMPS-PCM driver: that sound id is blank or a placeholder in this bank"}};
    }
  }
  const int updates = std::max(1, static_cast<int>(std::lround(maxSeconds * kPcmDriverRate)));
  SonicCdPcmMachine machine(bank);
  SonicCdPcmRunReport runReport;
  if (!machine.run(soundId, updates, soundId == 0x81, &runReport)) {
    return {.value = {},
            .error = {base::Code::UnsupportedValue,
                      "Sonic CD SMPS-PCM driver: execution left its call/return boundary"}};
  }
  GenesisImportOptions options;
  options.maxSeconds = maxSeconds;
  // SFX pitch bends are frequent detune/modulation writes; music keeps the slow slur/vibrato filter.
  options.captureFastPitchChanges = soundId != 0x81;
  VgmFile baseFile;
  baseFile.header.version = 0x171;
  baseFile.header.totalSamples = static_cast<std::uint32_t>(runReport.capturedSamples);
  if (runReport.looped && runReport.loopEndSample > runReport.loopStartSample) {
    baseFile.header.loopOffset = 1;
    baseFile.header.loopSamples =
        static_cast<std::uint32_t>(runReport.loopEndSample - runReport.loopStartSample);
  }
  auto imported = importGenesisPerformance(
      &baseFile, options, config::GenesisVoiceKind::Rf5c164, machine.takeSamples(),
      machine.takeNotes(), machine.takeControls(), nullptr);
  if (report != nullptr) *report = runReport;
  if (!imported.ok()) return imported;
  imported.value.sourceDriverId = "segacd";
  imported.value.bankLabel = "Sega CD RF5C164 PCM bank";
  imported.value.versionText = "Sega CD SMPS-PCM original 68k driver";
  imported.value.report.push_back(
      "Sonic CD SMPS-PCM original driver: executed the bank's 68k entry at 0x40010 + " +
      std::to_string(runReport.updates) + " timer updates; " +
      std::to_string(runReport.pcmRegisterWrites) + " RF5C164 register writes; " +
      std::to_string(runReport.samples) + " full sample row(s), " +
      std::to_string(runReport.notes) + " driver-scheduled note(s)");
  return imported;
}

}  // namespace akseq::codec::genesis
