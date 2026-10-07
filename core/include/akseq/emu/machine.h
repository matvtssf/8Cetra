// Akao Sequencer — reference PlayStation machine (dossier milestone M3).
//
// Scope is deliberately narrow and is the surface the PSF spec documents (dossier 2.6): a R3000
// CPU, 2 MB of RAM, the 1 KB scratchpad, the kernel entry vectors, and enough I/O to observe the
// SPU. No GTE, GPU, CD-ROM, SIO or DMA channels other than 4 — none of which PSF playback needs.
//
// This is the oracle the rest of the project is verified against, so the CPU core is written for
// accuracy rather than speed: branch delay slots and the MIPS I load delay are both modelled,
// because either one being wrong would corrupt the register-write trace we intend to trust.
//
// Current state (M3, in progress): the CPU, the memory map and the HLE kernel run. Interrupt and
// event delivery — how a PS1 program actually waits for VBlank, which is the sequencer's clock —
// is the next piece and is NOT yet implemented. HLE calls that are not yet implemented return 0
// and are logged, so running the driver tells us which ones it really needs.

#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace akseq::emu {

// A read or write to a memory-mapped register. For the SPU range (0x1F801C00..0x1F801DFF) this
// is the raw material for oracle O-1: the driver's own key-on/key-off and parameter writes.
struct RegisterAccess {
  std::uint32_t address = 0;
  std::uint32_t value = 0;
  bool isWrite = false;
  std::size_t instruction = 0;
};

struct HleCall {
  std::uint8_t vector = 0;  // 0xA0, 0xB0, 0xC0
  std::uint8_t function = 0;
  std::uint32_t args[4] = {0, 0, 0, 0};  // $a0..$a3
  std::size_t instruction = 0;
};

struct RunStats {
  std::size_t instructions = 0;
  std::size_t cycles = 0;
  std::size_t hleCalls = 0;
  std::size_t spuReads = 0;
  std::size_t spuWrites = 0;
  std::size_t ioWrites = 0;
  std::size_t unmappedReads = 0;
  std::size_t unmappedWrites = 0;
  std::size_t unknownOpcodes = 0;
  std::size_t idleIterations = 0;
  std::uint32_t finalPc = 0;
  std::string stopReason;
};

class Machine {
 public:
  static constexpr std::size_t kRamSize = 2u * 1024u * 1024u;
  static constexpr std::size_t kScratchpadSize = 1024u;

  Machine();

  void reset();

  // Load a program image at `vma` and set the initial PC and SP, exactly as the PSF container
  // describes them (PC/SP come from the deepest library).
  void loadImage(std::span<const std::uint8_t> image, std::uint32_t vma);
  void setEntry(std::uint32_t pc, std::uint32_t sp);

  // Execute at most `maxInstructions`, stopping early on an idle loop, an unknown opcode, or a
  // fatal memory fault. Never throws.
  RunStats run(std::size_t maxInstructions);

  [[nodiscard]] std::uint32_t pc() const noexcept { return pc_; }
  [[nodiscard]] std::uint32_t gpr(unsigned index) const noexcept { return gpr_[index & 31u]; }
  [[nodiscard]] std::uint32_t hi() const noexcept { return hi_; }
  [[nodiscard]] std::uint32_t lo() const noexcept { return lo_; }

  [[nodiscard]] const std::vector<RegisterAccess>& spuAccesses() const noexcept {
    return spuAccesses_;
  }
  [[nodiscard]] const std::vector<RegisterAccess>& ioAccesses() const noexcept {
    return ioAccesses_;
  }
  [[nodiscard]] const std::vector<HleCall>& hleCalls() const noexcept { return hleCalls_; }
  [[nodiscard]] const std::array<std::uint32_t, 32>& cop0() const noexcept { return cop0_; }

  // --- kernel events and interrupts --------------------------------------
  // The kernel's interrupt path cannot be reached by vectoring the CPU: the driver installs no
  // handler and the exception vector is empty (dossier 2.19). So the HLE must perform the
  // kernel's interrupt-to-event delivery itself.
  static constexpr unsigned kMaxEvents = 16;
  static constexpr std::uint32_t kEvcbSize = 0x1C;

  [[nodiscard]] unsigned eventCount() const noexcept { return eventCount_; }
  [[nodiscard]] std::uint32_t eventAddress(unsigned index) const noexcept {
    return index < kMaxEvents ? events_[index] : 0;
  }
  [[nodiscard]] std::size_t syscallCount() const noexcept { return syscallCount_; }
  [[nodiscard]] std::size_t callbackDeliveriesSkipped() const noexcept {
    return callbackDeliveriesSkipped_;
  }
  [[nodiscard]] std::size_t interruptDeliveries() const noexcept { return interruptDeliveries_; }
  [[nodiscard]] std::uint32_t iStat() const noexcept { return iStat_; }
  [[nodiscard]] std::uint32_t iMask() const noexcept { return iMask_; }
  [[nodiscard]] std::size_t dmaTransfers() const noexcept { return dmaTransfers_; }
  [[nodiscard]] std::size_t dmaWords() const noexcept { return dmaWords_; }
  [[nodiscard]] std::size_t vblanks() const noexcept { return vblanks_; }

  // B0:0x19 SetCustomExitFromException(struct*). Recorded rather than acted on: the structure is
  // a SaveState-style register block that the kernel applies when its exception handler finishes.
  [[nodiscard]] std::uint32_t customExitStructure() const noexcept { return customExitStructure_; }

  // Where is the CPU actually spending its time? A tight polling loop shows up here as a
  // handful of addresses with enormous counts, which is how we find what a wait is spinning on.
  [[nodiscard]] std::vector<std::pair<std::uint32_t, std::uint32_t>> hotPcs(
      std::size_t count) const;

  // Register snapshot whenever execution reaches a chosen address. Far more direct than reading
  // disassembly when the question is "why does this comparison keep failing?".
  void setTracePc(std::uint32_t pc, unsigned limit) noexcept {
    tracePc_ = pc;
    traceLimit_ = limit;
    traceCount_ = 0;
    traceLog_.clear();
  }
  [[nodiscard]] const std::vector<std::string>& traceLog() const noexcept { return traceLog_; }

  // Region determines the refresh rate, and the refresh rate is the sequencer's clock — the
  // PSF spec makes this explicit (dossier 2.3): North America and Japan are 60Hz, Europe 50Hz.
  void setRefreshRate(unsigned hz) noexcept { refreshHz_ = hz == 50 ? 50u : 60u; }
  [[nodiscard]] unsigned refreshRate() const noexcept { return refreshHz_; }

  // Guest memory, for tests and for reading strings out of the image.
  [[nodiscard]] std::uint8_t read8(std::uint32_t address);
  [[nodiscard]] std::uint32_t read32(std::uint32_t address);
  [[nodiscard]] std::string readCString(std::uint32_t address, std::size_t maxLength = 256);

  // A GUEST-MEMORY WRITE, for a harness that has to stand in for a mechanism this machine does not
  // model. The reads above exist so a caller can see what the guest did; this exists because
  // `psfinfo --probe` substitutes hardware INTERRUPT DELIVERY, which this machine cannot do - it HLEs
  // the kernel with no callback path into guest code - by clearing the halfword the driver parks on
  // (see the "VBLANK SUBSTITUTION" note in tools/psfinfo/main.cpp). The guest never clears that
  // halfword itself, so without this the driver spins for ever and the trace shows nothing.
  //
  // Deliberately only the 32-bit form: the three widths are one family, and exposing the single one a
  // caller needs keeps the surface a caller can misuse as small as the one it needs.
  void write32(std::uint32_t address, std::uint32_t value);

 private:
  // --- memory ------------------------------------------------------------
  [[nodiscard]] static std::uint32_t physical(std::uint32_t address) noexcept {
    return address & 0x1FFFFFFFu;
  }
  [[nodiscard]] std::uint16_t read16(std::uint32_t address);
  void write8(std::uint32_t address, std::uint8_t value);
  void write16(std::uint32_t address, std::uint16_t value);
  [[nodiscard]] std::uint32_t readIo(std::uint32_t address);
  void writeIo(std::uint32_t address, std::uint32_t value, unsigned width);
  [[nodiscard]] bool isSpuAddress(std::uint32_t address) const noexcept {
    return address >= kSpuBase && address < kSpuEnd;
  }
  [[nodiscard]] std::uint32_t spuRegisterIndex(std::uint32_t address) const noexcept {
    return (address - kSpuBase) / 2u;
  }
  [[nodiscard]] std::uint16_t spuStatus() const noexcept;
  void tickSpuTransfer();
  void tickTimers();

  // --- memory-mapped I/O -------------------------------------------------
  // The driver polls registers back rather than assuming its writes took effect (see the SPU
  // note below), so ordinary I/O registers are stored too, not just counted.
  static constexpr std::uint32_t kIoBase = 0x1F801000u;
  static constexpr std::uint32_t kIoEnd = 0x1F802000u;
  static constexpr std::uint32_t kIoSize = kIoEnd - kIoBase;
  static constexpr std::uint32_t kDmaCh4Madr = 0x1F8010C0u;
  static constexpr std::uint32_t kDmaCh4Bcr = 0x1F8010C4u;
  static constexpr std::uint32_t kDmaCh4Chcr = 0x1F8010C8u;
  static constexpr std::uint32_t kChcrBusy = 0x01000000u;     // bit 24, transfer busy
  static constexpr std::uint32_t kChcrTrigger = 0x10000000u;  // bit 28, start/trigger

  [[nodiscard]] std::uint32_t ioIndex(std::uint32_t address) const noexcept {
    return (address - kIoBase) / 2u;
  }
  void performSpuDma();

  // --- cpu ---------------------------------------------------------------
  void step();
  void noteUnknownOpcode(std::uint32_t pc, std::uint32_t word);

  // --- hle ---------------------------------------------------------------
  void hleCall(std::uint8_t vector);
  [[nodiscard]] std::uint32_t hleAlloc(std::uint32_t size);

  // --- kernel events and interrupts --------------------------------------
  unsigned deliverEvent(std::uint32_t eventClass, std::uint32_t spec);
  void raiseInterrupt(unsigned irq);
  void serviceInterrupts();
  [[nodiscard]] bool isLiveEvent(std::uint32_t address) const noexcept;
  [[nodiscard]] bool interruptsEnabled() const noexcept { return (cop0_[12] & 0x1u) != 0; }
  [[nodiscard]] static std::uint32_t eventClassForIrq(unsigned irq) noexcept;
  [[nodiscard]] static std::uint32_t eventSpecForIrq(unsigned irq) noexcept;

  std::vector<std::uint8_t> ram_;
  std::array<std::uint8_t, kScratchpadSize> scratchpad_{};

  std::array<std::uint32_t, 32> gpr_{};
  std::uint32_t hi_ = 0;
  std::uint32_t lo_ = 0;
  std::uint32_t pc_ = 0;
  std::uint32_t nextPc_ = 0;
  std::array<std::uint32_t, 32> cop0_{};

  // MIPS I load delay: a load's result is not visible to the immediately following instruction.
  int pendingLoadRegister_ = -1;
  std::uint32_t pendingLoadValue_ = 0;

  // Branch delay slot handling.
  bool branchPending_ = false;
  std::uint32_t branchTarget_ = 0;

  // Interrupt controller and root counters (I_STAT, I_MASK at 0x1F801070/74).
  std::uint32_t iStat_ = 0;
  std::uint32_t iMask_ = 0;

  // HLE allocation arena. We HLE the BIOS, so the first 64 KB of RAM — which on real hardware
  // belongs to the kernel — is ours to hand out for kernel objects such as event control blocks.
  std::uint32_t hleHeapNext_ = 0x80000100u;
  static constexpr std::uint32_t kHleHeapEnd = 0x8000F000u;

  std::vector<RegisterAccess> spuAccesses_;
  std::vector<RegisterAccess> ioAccesses_;
  std::vector<HleCall> hleCalls_;
  std::size_t spuWriteCount_ = 0;

  // Running counters, folded into the RunStats snapshot that run() returns.
  std::size_t instructionsRun_ = 0;
  std::size_t cycles_ = 0;
  std::size_t unmappedReads_ = 0;
  std::size_t unmappedWrites_ = 0;
  std::size_t unknownOpcodes_ = 0;
  std::size_t ioWrites_ = 0;
  std::size_t idleRun_ = 0;  // consecutive executions of the documented idle self-branch

  // Root counters 0..2, and the current counter value derived from the cycle count.
  std::array<std::uint32_t, 3> rcntMode_{};
  std::array<std::uint32_t, 3> rcntTarget_{};

  // Kernel event table: guest addresses of live EvCB structures (0 = free).
  std::array<std::uint32_t, kMaxEvents> events_{};
  unsigned eventCount_ = 0;
  std::size_t syscallCount_ = 0;
  std::size_t callbackDeliveriesSkipped_ = 0;
  std::size_t interruptDeliveries_ = 0;

  // SPU transfer state. We do not yet synthesise audio; we only need enough of the transfer
  // handshake for the driver's completion callback to fire.
  //
  // The register file matters: the driver polls registers back rather than assuming its writes
  // took effect. `command 2` in the transfer dispatcher spins until the transfer address
  // register reads back the value it just wrote (0x80036AB8), so a write-only log deadlocks it.
  static constexpr std::uint32_t kSpuBase = 0x1F801C00u;
  static constexpr std::uint32_t kSpuEnd = 0x1F801E00u;
  static constexpr std::uint32_t kSpuSize = kSpuEnd - kSpuBase;
  static constexpr std::uint32_t kSpuCntAddress = 0x1F801DAAu;   // SPUCNT
  static constexpr std::uint32_t kSpuStatAddress = 0x1F801DAEu;  // SPUSTAT
  static constexpr std::uint32_t kSpuTransferAddress = 0x1F801DA6u;
  static constexpr std::uint32_t kSpuTransferData = 0x1F801DA8u;
  static constexpr std::uint32_t kSpuTransferControl = 0x1F801DACu;
  static constexpr std::uint16_t kSpuCntTransferBusy = 0x0030u;  // SPUCNT bits 4 and 5

  std::array<std::uint16_t, kSpuSize / 2> spuRegs_{};
  std::array<std::uint16_t, kIoSize / 2> ioRegs_{};
  std::uint32_t spuTransferAddress_ = 0;
  unsigned spuTransferWords_ = 0;
  bool spuTransferActive_ = false;
  std::size_t spuTransferCompletesAt_ = 0;  // cycle count at which the transfer finishes
  std::size_t dmaTransfers_ = 0;
  std::size_t dmaWords_ = 0;

  // VBlank (IRQ0) is the sequencer's clock; without it a music driver has nothing to tick on.
  static constexpr std::size_t kCpuClock = 33868800u;
  unsigned refreshHz_ = 60;
  std::size_t nextVblankCycle_ = kCpuClock / 60u;
  std::size_t vblanks_ = 0;
  mutable std::unordered_map<std::uint32_t, std::uint32_t> pcSamples_;
  std::uint32_t tracePc_ = 0;
  unsigned traceLimit_ = 0;
  unsigned traceCount_ = 0;
  std::vector<std::string> traceLog_;

  std::uint32_t customExitStructure_ = 0;

  bool fatal_ = false;
  std::string fatalReason_;
};

}  // namespace akseq::emu
