// Akao Sequencer — reference PlayStation machine. See machine.h for scope and caveats.

#include "akseq/emu/machine.h"

#include <algorithm>
#include <cstdio>
#include <cstring>

namespace akseq::emu {
namespace {

// Kernel entry vectors. A `jr` to one of these is a BIOS call.
constexpr std::uint32_t kVectorA0 = 0xA0;
constexpr std::uint32_t kVectorB0 = 0xB0;
constexpr std::uint32_t kVectorC0 = 0xC0;

// The idle pattern the PSF spec documents. Host time may be conserved while the CPU sits here.
constexpr std::uint32_t kIdleSelfBranch = 0x1000FFFFu;

// I/O register addresses we care about.
constexpr std::uint32_t kIoRamSize = 0x1F801060u;
constexpr std::uint32_t kIoIStat = 0x1F801070u;
constexpr std::uint32_t kIoIMask = 0x1F801074u;
constexpr std::uint32_t kIoRcntBase = 0x1F801100u;

std::uint16_t readLe16(const std::uint8_t* p) {
  return static_cast<std::uint16_t>(p[0] | (p[1] << 8));
}

std::uint32_t readLe32(const std::uint8_t* p) {
  return static_cast<std::uint32_t>(p[0]) | (static_cast<std::uint32_t>(p[1]) << 8) |
         (static_cast<std::uint32_t>(p[2]) << 16) | (static_cast<std::uint32_t>(p[3]) << 24);
}

// DOES AN ACCESS OF `width` BYTES AT `index` STAY INSIDE RAM?
//
// The 8 MB physical window mirrors 2 MB of RAM, and the accessors fold the address with
// `& (kRamSize - 1)`. Without this test an access whose START lands in the last bytes of RAM runs
// off `ram_`: a `sw` at 0x001FFFFF wrote three bytes past a 2 MB heap vector (audit CORE-01). On
// the real machine those widths must be aligned to their size, so the boundary case is an address
// error; here it is counted as an unmapped access and the read returns 0 / the write is dropped.
// This is deliberately a width check and not an alignment check: the CPU core already raises no
// exceptions for misalignment elsewhere, and tightening every unaligned access would change the
// driver paths this oracle exists to observe.
bool ramAccessFits(std::size_t index, std::size_t width) noexcept {
  return index + width <= Machine::kRamSize;
}

}  // namespace

Machine::Machine() : ram_(kRamSize, 0) { reset(); }

void Machine::reset() {
  ram_.assign(kRamSize, 0);
  scratchpad_.fill(0);
  gpr_.fill(0);
  cop0_.fill(0);
  hi_ = lo_ = 0;
  pc_ = 0;
  pendingLoadRegister_ = -1;
  pendingLoadValue_ = 0;
  branchPending_ = false;
  branchTarget_ = 0;
  iStat_ = 0;
  iMask_ = 0;
  hleHeapNext_ = 0x80000100u;
  spuAccesses_.clear();
  hleCalls_.clear();
  spuWriteCount_ = 0;
  instructionsRun_ = 0;
  cycles_ = 0;
  unmappedReads_ = 0;
  unmappedWrites_ = 0;
  unknownOpcodes_ = 0;
  ioWrites_ = 0;
  rcntMode_.fill(0);
  rcntTarget_.fill(0);
  events_.fill(0);
  eventCount_ = 0;
  syscallCount_ = 0;
  callbackDeliveriesSkipped_ = 0;
  interruptDeliveries_ = 0;
  spuRegs_.fill(0);
  ioRegs_.fill(0);
  spuTransferAddress_ = 0;
  spuTransferWords_ = 0;
  spuTransferActive_ = false;
  spuTransferCompletesAt_ = 0;
  dmaTransfers_ = 0;
  dmaWords_ = 0;
  customExitStructure_ = 0;
  nextVblankCycle_ = kCpuClock / (refreshHz_ != 0 ? refreshHz_ : 60u);
  vblanks_ = 0;
  // We HLE the BIOS, so we must also stand in for its boot state. The real kernel leaves
  // interrupts enabled; without this nothing would ever be delivered.
  cop0_[12] = 0x00000001u;  // SR: IEc set
  fatal_ = false;
  fatalReason_.clear();
}

void Machine::loadImage(std::span<const std::uint8_t> image, std::uint32_t vma) {
  const std::uint32_t p = physical(vma);
  const std::size_t count = std::min(image.size(), kRamSize - std::min<std::size_t>(p, kRamSize));
  std::memcpy(ram_.data() + std::min<std::size_t>(p, kRamSize), image.data(), count);
}

void Machine::setEntry(std::uint32_t pc, std::uint32_t sp) {
  pc_ = pc;
  gpr_[29] = sp;
  gpr_[0] = 0;
}

// ---------------------------------------------------------------------------
// memory
// ---------------------------------------------------------------------------

std::uint8_t Machine::read8(std::uint32_t address) {
  const std::uint32_t p = physical(address);
  if (p < 0x00800000u) return ram_[p & (kRamSize - 1)];
  if (p >= 0x1F800000u && p < 0x1F800000u + kScratchpadSize) {
    return scratchpad_[p - 0x1F800000u];
  }
  if (p >= 0x1F801000u && p < 0x1F803000u) return static_cast<std::uint8_t>(readIo(p));
  if (p >= 0x1FC00000u) return 0;  // no real BIOS; the vectors are intercepted instead
  ++unmappedReads_;
  return 0;
}

std::uint16_t Machine::read16(std::uint32_t address) {
  const std::uint32_t p = physical(address);
  if (p < 0x00800000u) {
    const std::size_t i = p & (kRamSize - 1);
    if (!ramAccessFits(i, 2u)) {
      ++unmappedReads_;
      return 0;
    }
    return readLe16(ram_.data() + i);
  }
  if (p >= kIoBase && p < 0x1F803000u) return static_cast<std::uint16_t>(readIo(p));
  const std::uint8_t lo = read8(address);
  const std::uint8_t hi = read8(address + 1);
  return static_cast<std::uint16_t>(lo | (hi << 8));
}

std::uint32_t Machine::read32(std::uint32_t address) {
  const std::uint32_t p = physical(address);
  if (p < 0x00800000u) {
    const std::size_t i = p & (kRamSize - 1);
    if (!ramAccessFits(i, 4u)) {
      ++unmappedReads_;
      return 0;
    }
    return readLe32(ram_.data() + i);
  }
  if (p >= 0x1F801000u && p < 0x1F803000u) return readIo(p);
  const std::uint32_t lo = read16(address);
  const std::uint32_t hi = read16(address + 2);
  return lo | (hi << 16);
}

void Machine::write8(std::uint32_t address, std::uint8_t value) {
  const std::uint32_t p = physical(address);
  if (p < 0x00800000u) {
    ram_[p & (kRamSize - 1)] = value;
    return;
  }
  if (p >= 0x1F800000u && p < 0x1F800000u + kScratchpadSize) {
    scratchpad_[p - 0x1F800000u] = value;
    return;
  }
  if (p >= 0x1F801000u && p < 0x1F803000u) {
    const std::uint32_t old = readIo(p);
    writeIo(p, (old & ~0xFFu) | value, 1);
    return;
  }
  ++unmappedWrites_;
}

void Machine::write16(std::uint32_t address, std::uint16_t value) {
  const std::uint32_t p = physical(address);
  if (p < 0x00800000u) {
    const std::size_t i = p & (kRamSize - 1);
    if (!ramAccessFits(i, 2u)) {
      ++unmappedWrites_;
      return;
    }
    ram_[i] = static_cast<std::uint8_t>(value & 0xFF);
    ram_[i + 1] = static_cast<std::uint8_t>((value >> 8) & 0xFF);
    return;
  }
  if (p >= 0x1F801000u && p < 0x1F803000u) {
    const std::uint32_t old = readIo(p);
    writeIo(p, (old & ~0xFFFFu) | value, 2);
    return;
  }
  ++unmappedWrites_;
}

void Machine::write32(std::uint32_t address, std::uint32_t value) {
  const std::uint32_t p = physical(address);
  if (p < 0x00800000u) {
    const std::size_t i = p & (kRamSize - 1);
    if (!ramAccessFits(i, 4u)) {
      ++unmappedWrites_;
      return;
    }
    ram_[i] = static_cast<std::uint8_t>(value & 0xFF);
    ram_[i + 1] = static_cast<std::uint8_t>((value >> 8) & 0xFF);
    ram_[i + 2] = static_cast<std::uint8_t>((value >> 16) & 0xFF);
    ram_[i + 3] = static_cast<std::uint8_t>((value >> 24) & 0xFF);
    return;
  }
  if (p >= 0x1F801000u && p < 0x1F803000u) {
    writeIo(p, value, 4);
    return;
  }
  ++unmappedWrites_;
}

std::uint32_t Machine::readIo(std::uint32_t address) {
  if (isSpuAddress(address)) {
    spuAccesses_.push_back(RegisterAccess{address, 0, false, instructionsRun_});
    if (address == kSpuStatAddress) return spuStatus();
    return spuRegs_[spuRegisterIndex(address)];
  }
  if (address == kIoIStat) return iStat_;
  if (address == kIoIMask) return iMask_;
  if (address == kIoRamSize) return 0x00000B88u;  // 2 MB configuration
  if (address >= kIoRcntBase && address < kIoRcntBase + 0x30) {
    const unsigned counter = (address - kIoRcntBase) / 0x10;
    if (counter < 3) return static_cast<std::uint32_t>(cycles_ & 0xFFFFu);
  }
  if (address >= kIoBase && address + 2u <= kIoEnd) {
    // Logged as well: a polling loop shows up here as a large count, which is how we find out
    // what a wait helper is actually spinning on.
    ioAccesses_.push_back(RegisterAccess{address, 0, false, instructionsRun_});
    const std::uint32_t index = ioIndex(address & ~1u);
    std::uint32_t value = ioRegs_[index];
    if (index + 1 < ioRegs_.size()) {
      value |= static_cast<std::uint32_t>(ioRegs_[index + 1]) << 16;
    }
    // A DMA that we complete instantly is never busy by the time it is polled.
    if ((address & ~1u) == kDmaCh4Chcr) value &= ~kChcrBusy;
    return value;
  }
  return 0;
}

// SPUSTAT (1F801DAE). Per PSXSPX: bits 0-5 hold the low bits of the transfer address, bit 6 is
// the IRQ flag, bit 10 is the data-transfer busy flag, and bits 11-15 mirror SPUCNT.
//
// Only the SPUCNT mirror is reported, so that bits 0..10 stay constant. The driver's transfer
// path samples SPUSTAT *before* starting a transfer and then waits for its low eleven bits to
// return to that same value:
//
//   0x800366EC  lhu   $a1, 0x01AE($v0)   ; baseline sample
//   0x80036818  beq   $v0, $a1, +0x14    ; wait until it matches the baseline again
//
// Reporting a live transfer address or a latched IRQ flag makes that comparison unsatisfiable,
// which is exactly the timeout the driver was printing ("wait (dmaf clear/W)").
std::uint16_t Machine::spuStatus() const noexcept {
  return static_cast<std::uint16_t>(spuRegs_[spuRegisterIndex(kSpuCntAddress)] & 0xF800u);
}

// A transfer started by setting SPUCNT bits 4/5 finishes after a short delay and raises the SPU
// interrupt.
//
// It deliberately does NOT clear bits 4/5. The driver's transfer path waits until those bits
// EQUAL a specific pattern before proceeding:
//
//   0x80036BA8  lhu   $v0, 426($a1)     ; read SPUCNT
//   0x80036BB0  andi  $v0, $v0, 0x0030  ; mask bits 4/5
//   0x80036BB4  beq   $v0, $a0, +9      ; wait until they equal 0x20 or 0x30
//
// Clearing them here made that comparison unsatisfiable, so every transfer ran to its
// 3841-iteration timeout and the driver printed "SPU:T/O [wait (dmaf clear/W)]".
void Machine::tickSpuTransfer() {
  if (!spuTransferActive_) return;
  if (cycles_ < spuTransferCompletesAt_) return;

  spuTransferActive_ = false;
  raiseInterrupt(9);
}

std::vector<std::pair<std::uint32_t, std::uint32_t>> Machine::hotPcs(std::size_t count) const {
  std::vector<std::pair<std::uint32_t, std::uint32_t>> all(pcSamples_.begin(), pcSamples_.end());
  std::sort(all.begin(), all.end(),
            [](const auto& a, const auto& b) { return a.second > b.second; });
  if (all.size() > count) all.resize(count);
  return all;
}

void Machine::tickTimers() {
  const std::size_t frameCycles = kCpuClock / (refreshHz_ != 0 ? refreshHz_ : 60u);
  while (cycles_ >= nextVblankCycle_) {
    nextVblankCycle_ += frameCycles;
    ++vblanks_;
    raiseInterrupt(0);  // IRQ0, VBLANK
  }
}

void Machine::writeIo(std::uint32_t address, std::uint32_t value, unsigned width) {
  ++ioWrites_;
  if (isSpuAddress(address)) {
    // Store the halfword(s) — see the note in machine.h: the driver reads these registers back.
    const std::uint32_t index = spuRegisterIndex(address);
    spuRegs_[index] = static_cast<std::uint16_t>(value & 0xFFFFu);
    if (width >= 4 && index + 1 < spuRegs_.size()) {
      spuRegs_[index + 1] = static_cast<std::uint16_t>((value >> 16) & 0xFFFFu);
    }

    spuAccesses_.push_back(RegisterAccess{address, value, true, instructionsRun_});
    ++spuWriteCount_;

    if (address == kSpuTransferAddress) {
      spuTransferAddress_ = value & 0xFFFFu;
      spuTransferWords_ = 0;
    } else if (address == kSpuTransferData) {
      ++spuTransferWords_;
      // Writing data advances the transfer address, as the SPU does.
      spuTransferAddress_ = static_cast<std::uint32_t>(
          (spuTransferAddress_ + 2u) & 0xFFFFu);
      spuRegs_[spuRegisterIndex(kSpuTransferAddress)] =
          static_cast<std::uint16_t>(spuTransferAddress_);
    } else if (address == kSpuCntAddress) {
      if ((spuRegs_[index] & kSpuCntTransferBusy) != 0 && !spuTransferActive_) {
        spuTransferActive_ = true;
        spuTransferCompletesAt_ = cycles_ + 512;  // a short, deterministic delay
      }
    }
    return;
  }
  ioAccesses_.push_back(RegisterAccess{address, value, true, instructionsRun_});

  // Store the register so it can be read back. The driver polls registers rather than assuming
  // its writes took effect, so an unreadable register means a timeout (see machine.h).
  if (address >= kIoBase && address + 2u <= kIoEnd) {
    const std::uint32_t index = ioIndex(address & ~1u);
    ioRegs_[index] = static_cast<std::uint16_t>(value & 0xFFFFu);
    if (width >= 4 && index + 1 < ioRegs_.size()) {
      ioRegs_[index + 1] = static_cast<std::uint16_t>((value >> 16) & 0xFFFFu);
    }
  }

  if (address == kIoIStat) {
    iStat_ &= ~value;  // writing one bits acknowledges them
    return;
  }
  if (address == kIoIMask) {
    iMask_ = value;
    return;
  }
  if (address >= kIoRcntBase && address < kIoRcntBase + 0x30) {
    const unsigned counter = (address - kIoRcntBase) / 0x10;
    const unsigned reg = (address - kIoRcntBase) % 0x10;
    if (counter < 3 && reg == 0x4) rcntMode_[counter] = value;
    if (counter < 3 && reg == 0x8) rcntTarget_[counter] = value;
    return;
  }

  // DMA channel 4 (SPU). Setting the busy or trigger bit starts a transfer; we complete it
  // immediately, clear the busy bit and raise the DMA interrupt.
  //
  // This is the piece the PSF spec named all along: it lists "DMA channel 4 (SPU)" in the
  // required emulation surface (dossier 2.6), and the driver's own timeout message says
  // "SPU:T/O [wait (dmaf clear/W)]" — it is waiting for exactly this transfer.
  if ((address & ~1u) == kDmaCh4Chcr) {
    const std::uint32_t chcr = ioRegs_[ioIndex(kDmaCh4Chcr)] |
                               (static_cast<std::uint32_t>(ioRegs_[ioIndex(kDmaCh4Chcr) + 1]) << 16);
    if ((chcr & (kChcrBusy | kChcrTrigger)) != 0) performSpuDma();
    return;
  }
}

void Machine::performSpuDma() {
  const std::uint32_t madr = ioRegs_[ioIndex(kDmaCh4Madr)] |
                             (static_cast<std::uint32_t>(ioRegs_[ioIndex(kDmaCh4Madr) + 1]) << 16);
  const std::uint32_t bcr = ioRegs_[ioIndex(kDmaCh4Bcr)] |
                            (static_cast<std::uint32_t>(ioRegs_[ioIndex(kDmaCh4Bcr) + 1]) << 16);

  std::uint32_t words = bcr & 0xFFFFu;
  if (words == 0) words = 0x10000u;  // a zero block size means the full 64K block

  std::uint32_t source = madr & 0x1FFFFCu;  // always inside RAM
  for (std::uint32_t i = 0; i < words; ++i) {
    const std::uint32_t data = read32(source);
    // The SPU consumes the block as 16-bit halfwords through its transfer data register, and
    // advances its own transfer address as it goes.
    spuRegs_[spuRegisterIndex(kSpuTransferData)] = static_cast<std::uint16_t>(data & 0xFFFFu);
    spuTransferAddress_ = (spuTransferAddress_ + 2u) & 0xFFFFu;
    spuRegs_[spuRegisterIndex(kSpuTransferData)] = static_cast<std::uint16_t>((data >> 16) & 0xFFFFu);
    spuTransferAddress_ = (spuTransferAddress_ + 2u) & 0xFFFFu;
    source += 4;
  }
  spuRegs_[spuRegisterIndex(kSpuTransferAddress)] = static_cast<std::uint16_t>(spuTransferAddress_);
  ++dmaTransfers_;
  dmaWords_ += static_cast<std::size_t>(words) * 2u;

  // Clear the busy bit (bit 24 lives in the high halfword) and report the interrupt.
  ioRegs_[ioIndex(kDmaCh4Chcr) + 1] &=
      static_cast<std::uint16_t>(~((kChcrBusy >> 16) & 0xFFFFu));
  raiseInterrupt(3);  // IRQ3, the DMA interrupt
}

std::string Machine::readCString(std::uint32_t address, std::size_t maxLength) {
  std::string out;
  for (std::size_t i = 0; i < maxLength; ++i) {
    const std::uint8_t c = read8(address + static_cast<std::uint32_t>(i));
    if (c == 0) break;
    out.push_back(static_cast<char>(c));
  }
  return out;
}

// ---------------------------------------------------------------------------
// hle kernel
// ---------------------------------------------------------------------------

std::uint32_t Machine::hleAlloc(std::uint32_t size) {
  const std::uint32_t aligned = (size + 15u) & ~15u;
  if (hleHeapNext_ + aligned > kHleHeapEnd) return 0;
  const std::uint32_t address = hleHeapNext_;
  hleHeapNext_ += aligned;
  return address;
}

// ---------------------------------------------------------------------------
// kernel events and interrupts
// ---------------------------------------------------------------------------

std::uint32_t Machine::eventClassForIrq(unsigned irq) noexcept {
  switch (irq) {
    case 0: return 0xF0000001u;   // VBLANK
    case 1: return 0xF0000002u;   // GPU
    case 2: return 0xF0000003u;   // CDROM decoder
    case 3: return 0xF0000004u;   // DMA
    case 4: return 0xF0000005u;   // root counter 0
    case 5: return 0xF0000006u;   // root counter 1
    case 6: return 0xF0000007u;   // root counter 2
    case 7: return 0xF0000008u;   // controller
    case 8: return 0xF000000Bu;   // SIO
    case 9: return 0xF0000009u;   // SPU
    case 10: return 0xF000000Au;  // PIO
    default: return 0xF0000000u;
  }
}

std::uint32_t Machine::eventSpecForIrq(unsigned irq) noexcept {
  // "command completed" for the sources that report transfer completion, "interrupted" for the
  // rest. Event Specs, PSXSPX BIOS Event Functions.
  return (irq == 3 || irq == 9) ? 0x0020u : 0x0002u;
}

bool Machine::isLiveEvent(std::uint32_t address) const noexcept {
  if (address == 0) return false;
  for (unsigned i = 0; i < kMaxEvents; ++i) {
    if (events_[i] == address) return true;
  }
  return false;
}

void Machine::raiseInterrupt(unsigned irq) {
  if (irq >= 11) return;
  iStat_ |= (1u << irq);
  // Deliver straight away if an event is already listening. If not, the flag stays pending in
  // I_STAT so a later EnableEvent can still pick it up — the IRQ must not be consumed just
  // because nobody was listening yet.
  serviceInterrupts();
}

unsigned Machine::deliverEvent(std::uint32_t eventClass, std::uint32_t spec) {
  unsigned delivered = 0;
  for (unsigned i = 0; i < kMaxEvents; ++i) {
    const std::uint32_t address = events_[i];
    if (address == 0) continue;

    const std::uint32_t status = read32(address + 0x04);
    if ((status & 0x2000u) == 0) continue;  // must be enabled/busy
    if (read32(address + 0x00) != eventClass) continue;
    if (read32(address + 0x08) != spec) continue;

    if ((read32(address + 0x0Cu) & 0x1000u) != 0) {
      // Callback mode would require invoking guest code from inside the HLE. That call
      // mechanism does not exist yet, so this is counted rather than silently dropped.
      ++callbackDeliveriesSkipped_;
    } else {
      write32(address + 0x04, (status & ~0xF000u) | 0x4000u);  // enabled/ready
      ++delivered;
    }
  }
  return delivered;
}

void Machine::serviceInterrupts() {
  if (!interruptsEnabled()) return;
  // Deliberately NOT gated by I_MASK. The kernel's DefaultInterruptHandler is documented as
  // "randomly triggering Events" (PSXSPX BIOS Interrupt/Exception Handling), and this driver
  // registers for the SPU interrupt while enabling only VBLANK and DMA in I_MASK — so gating
  // event delivery on I_MASK would mean its event never fires. The pending flag is left set in
  // I_STAT for software to acknowledge, rather than being consumed by this delivery.
  const std::uint32_t pending = iStat_ & 0x7FFu;
  if (pending == 0) return;

  for (unsigned irq = 0; irq < 11; ++irq) {
    if ((pending & (1u << irq)) == 0) continue;
    interruptDeliveries_ += deliverEvent(eventClassForIrq(irq), eventSpecForIrq(irq));
  }
}

void Machine::hleCall(std::uint8_t vector) {
  const std::uint8_t function = static_cast<std::uint8_t>(gpr_[9] & 0xFFu);  // $t1
  HleCall call;
  call.vector = vector;
  call.function = function;
  for (int i = 0; i < 4; ++i) call.args[i] = gpr_[4 + i];
  call.instruction = instructionsRun_;
  hleCalls_.push_back(call);

  const std::uint32_t a0 = gpr_[4];
  const std::uint32_t a1 = gpr_[5];
  const std::uint32_t a2 = gpr_[6];
  const std::uint32_t a3 = gpr_[7];
  std::uint32_t result = 0;

  if (vector == kVectorA0) {
    switch (function) {
      case 0x13: break;  // SaveState — nothing to save in our implementation
      case 0x17: {       // strcmp
        std::size_t i = 0;
        while (i < kRamSize) {
          const std::uint8_t x = read8(a0 + static_cast<std::uint32_t>(i));
          const std::uint8_t y = read8(a1 + static_cast<std::uint32_t>(i));
          if (x != y) { result = static_cast<std::uint32_t>(x) - y; break; }
          if (x == 0) { result = 0; break; }
          ++i;
        }
        break;
      }
      case 0x18: {  // strncmp
        const std::uint32_t limit = std::min<std::uint32_t>(a2, static_cast<std::uint32_t>(kRamSize));
        result = 0;
        for (std::uint32_t i = 0; i < limit; ++i) {
          const std::uint8_t x = read8(a0 + i);
          const std::uint8_t y = read8(a1 + i);
          if (x != y) { result = static_cast<std::uint32_t>(x) - y; break; }
          if (x == 0) break;
        }
        break;
      }
      case 0x1B: {  // strlen
        std::uint32_t i = 0;
        while (i < static_cast<std::uint32_t>(kRamSize) && read8(a0 + i) != 0) ++i;
        result = i;
        break;
      }
      case 0x27: {  // bcopy(src, dst, len)
        const std::uint32_t limit = std::min<std::uint32_t>(a2, static_cast<std::uint32_t>(kRamSize));
        for (std::uint32_t i = 0; i < limit; ++i) write8(a1 + i, read8(a0 + i));
        break;
      }
      case 0x2A: {  // memcpy(dst, src, len)
        const std::uint32_t limit = std::min<std::uint32_t>(a2, static_cast<std::uint32_t>(kRamSize));
        for (std::uint32_t i = 0; i < limit; ++i) write8(a0 + i, read8(a1 + i));
        result = a0;
        break;
      }
      case 0x2B: {  // memset(dst, fill, len)
        const std::uint32_t limit = std::min<std::uint32_t>(a2, static_cast<std::uint32_t>(kRamSize));
        for (std::uint32_t i = 0; i < limit; ++i) write8(a0 + i, static_cast<std::uint8_t>(a1));
        result = a0;
        break;
      }
      case 0x2E: {  // memchr(src, scanbyte, len)
        const std::uint32_t limit = std::min<std::uint32_t>(a2, static_cast<std::uint32_t>(kRamSize));
        result = 0;
        for (std::uint32_t i = 0; i < limit; ++i) {
          if (read8(a0 + i) == static_cast<std::uint8_t>(a1)) { result = a0 + i; break; }
        }
        break;
      }
      case 0x2F: {  // rand — deterministic, so runs are reproducible (NFR-2)
        static std::uint32_t state = 1;
        state = state * 1103515245u + 12345u;
        result = (state >> 16) & 0x7FFFu;
        break;
      }
      case 0x30: break;  // srand
      case 0x39: break;  // InitHeap — we manage our own arena
      case 0x3F: break;  // printf — deliberately silent
      case 0x44: break;  // FlushCache
      case 0x49: break;  // GPU_cw — must not be depended on
      case 0x70: break;  // _bu_init
      case 0x72: break;  // CdRemove
      case 0x9F: break;  // SetMemSize
      default: break;    // unimplemented: returns 0 and is logged above
    }
  } else if (vector == kVectorB0) {
    // The kernel event functions. EvCB layout (PSXSPX BIOS Control Blocks):
    //   +00 class, +04 status, +08 spec, +0C mode, +10 callback
    // status: 0 free, 0x1000 disabled, 0x2000 enabled/busy, 0x4000 enabled/ready
    switch (function) {
      case 0x07:  // DeliverEvent(class, spec)
        deliverEvent(a0, a1);
        break;

      case 0x08: {  // OpenEvent(class, spec, mode, func)
        unsigned slot = kMaxEvents;
        for (unsigned i = 0; i < kMaxEvents; ++i) {
          if (events_[i] == 0) { slot = i; break; }
        }
        const std::uint32_t address = (slot < kMaxEvents) ? hleAlloc(kEvcbSize) : 0;
        if (address == 0) {
          result = 0xFFFFFFFFu;  // the documented failure value
        } else {
          write32(address + 0x00, a0);     // class
          write32(address + 0x04, 0x1000); // disabled initially
          write32(address + 0x08, a1);     // spec
          write32(address + 0x0C, a2);     // mode
          write32(address + 0x10, a3);     // callback
          events_[slot] = address;
          ++eventCount_;
          result = address;
        }
        break;
      }

      case 0x09:  // CloseEvent — documented to always return 1, even for a stale handle
        if (isLiveEvent(a0)) {
          write32(a0 + 0x04, 0);
          for (unsigned i = 0; i < kMaxEvents; ++i) {
            if (events_[i] == a0) {
              events_[i] = 0;
              if (eventCount_ > 0) --eventCount_;
              break;
            }
          }
        }
        result = 1;
        break;

      case 0x0A: {  // WaitEvent
        if (!isLiveEvent(a0)) {
          result = 0;
          break;
        }
        const std::uint32_t status = read32(a0 + 0x04);
        if ((status & 0x4000u) != 0) {
          write32(a0 + 0x04, (status & ~0xF000u) | 0x2000u);
          result = 1;
        } else {
          // A busy event would block the caller until ready. A single-threaded HLE must not
          // spin on the guest's behalf, so this returns "not ready" instead.
          result = 0;
        }
        break;
      }

      case 0x0B: {  // TestEvent
        if (!isLiveEvent(a0)) {
          result = 0;
          break;
        }
        const std::uint32_t status = read32(a0 + 0x04);
        if ((status & 0x4000u) != 0) {
          write32(a0 + 0x04, (status & ~0xF000u) | 0x2000u);
          result = 1;
        } else {
          result = 0;
        }
        break;
      }

      case 0x0C:  // EnableEvent
        if (isLiveEvent(a0)) {
          write32(a0 + 0x04, 0x2000);
          // An interrupt may already be pending from before this event existed; pick it up now.
          serviceInterrupts();
        }
        result = 1;
        break;

      case 0x0D:  // DisableEvent
        if (isLiveEvent(a0)) write32(a0 + 0x04, 0x1000);
        result = 1;
        break;

      case 0x19: {  // SetCustomExitFromException(struct*)
        // NOT an interrupt hook. Documented (PSXSPX BIOS Interrupt/Exception Handling) as
        // setting the "Exit" structure the kernel applies once the exception handler finishes.
        // The structure is a SaveState-style register block:
        //   +00 r31/ra, +04 r28/sp (exception stacktop - 4), +08 r30/fp, +0C r16..r23, +2C gp
        //
        // An earlier attempt here read +04 and jumped to it as an exception dispatcher. That was
        // wrong: +04 is a stack top, not code. The driver's structure at 0x800504E4 holds
        // 0x800514C4 there, a zero-filled region, so execution ran off the end of it into data
        // and hit "unknown opcode 0x00000001 at 0x800515B4".
        customExitStructure_ = a0;
        result = 0;
        break;
      }

      case 0x20:  // UnDeliverEvent: ready events matching class and spec go back to busy
        for (unsigned i = 0; i < kMaxEvents; ++i) {
          const std::uint32_t address = events_[i];
          if (address == 0) continue;
          const std::uint32_t status = read32(address + 0x04);
          if ((status & 0x4000u) == 0) continue;
          if (read32(address + 0x00) != a0) continue;
          if (read32(address + 0x08) != a1) continue;
          write32(address + 0x04, (status & ~0xF000u) | 0x2000u);
        }
        break;

      default:
        break;  // recorded above; returns 0
    }
  } else {
    // C0 functions are recorded and return 0 for now.
  }

  gpr_[2] = result;  // $v0
  pc_ = gpr_[31];    // return to $ra, set by the jal that entered the stub
}

// ---------------------------------------------------------------------------
// cpu
// ---------------------------------------------------------------------------

void Machine::noteUnknownOpcode(std::uint32_t pc, std::uint32_t word) {
  ++unknownOpcodes_;
  if (!fatal_) {
    fatal_ = true;
    char buf[128];
    std::snprintf(buf, sizeof(buf), "unknown opcode 0x%08X at 0x%08X", word, pc);
    fatalReason_ = buf;
  }
}

void Machine::step() {
  // MIPS I load delay: the result of a load is not visible to the instruction right after it.
  const int carriedLoad = pendingLoadRegister_;
  const std::uint32_t carriedValue = pendingLoadValue_;
  pendingLoadRegister_ = -1;

  int writtenRegister = -1;
  const auto writeReg = [&](unsigned index, std::uint32_t value) {
    if (index == 0) return;
    gpr_[index & 31u] = value;
    writtenRegister = static_cast<int>(index & 31u);
  };
  const auto readReg = [&](unsigned index) { return gpr_[index & 31u]; };

  // Intercept the kernel vectors before fetching: we HLE the BIOS, so there is no code there.
  if (pc_ == kVectorA0 || pc_ == kVectorB0 || pc_ == kVectorC0) {
    hleCall(static_cast<std::uint8_t>(pc_));
    ++instructionsRun_;
    ++cycles_;
    return;
  }

  const std::uint32_t pc = pc_;
  const std::uint32_t word = read32(pc);

  // Track the documented idle pattern so run() can stop rather than spin forever.
  idleRun_ = (word == kIdleSelfBranch) ? idleRun_ + 1 : 0;

  // Where to go after this instruction. If the previous instruction was a branch, this
  // instruction is its delay slot, so control transfers afterwards.
  std::uint32_t newPc;
  if (branchPending_) {
    newPc = branchTarget_;
    branchPending_ = false;
  } else {
    newPc = pc + 4;
  }

  const std::uint32_t op = (word >> 26) & 0x3Fu;
  const unsigned rs = (word >> 21) & 0x1Fu;
  const unsigned rt = (word >> 16) & 0x1Fu;
  const unsigned rd = (word >> 11) & 0x1Fu;
  const unsigned shamt = (word >> 6) & 0x1Fu;
  const unsigned funct = word & 0x3Fu;
  const std::uint32_t imm = word & 0xFFFFu;
  const std::uint32_t simm = static_cast<std::uint32_t>(static_cast<std::int32_t>(
      static_cast<std::int16_t>(static_cast<std::uint16_t>(imm))));

  const auto branchTo = [&](std::uint32_t target) {
    branchPending_ = true;
    branchTarget_ = target;
  };

  unsigned cycles = 1;

  switch (op) {
    case 0x00:  // SPECIAL
      switch (funct) {
        case 0x00: if (word != 0) writeReg(rd, readReg(rt) << shamt); break;  // sll / nop
        case 0x02: writeReg(rd, readReg(rt) >> shamt); break;
        case 0x03: writeReg(rd, static_cast<std::uint32_t>(
                                 static_cast<std::int32_t>(readReg(rt)) >> shamt)); break;
        case 0x04: writeReg(rd, readReg(rt) << (readReg(rs) & 31u)); break;
        case 0x06: writeReg(rd, readReg(rt) >> (readReg(rs) & 31u)); break;
        case 0x07: writeReg(rd, static_cast<std::uint32_t>(
                                 static_cast<std::int32_t>(readReg(rt)) >> (readReg(rs) & 31u))); break;
        case 0x08: branchTo(readReg(rs)); cycles = 2; break;  // jr
        case 0x09: {                                          // jalr
          const std::uint32_t target = readReg(rs);
          writeReg(rd == 0 ? 31u : rd, pc + 8);
          branchTo(target);
          cycles = 2;
          break;
        }
        case 0x0C: {  // syscall — SYS functions, number in $a0 (R4)
          ++syscallCount_;
          const std::uint32_t code = readReg(4);
          if (code == 0x01u) {  // SYS(01) EnterCriticalSection: clear SR bits 2 and 10
            const bool bothWereSet = (cop0_[12] & 0x404u) == 0x404u;
            cop0_[12] &= ~0x405u;  // and IEc, which the kernel copies from bit 2
            writeReg(2, bothWereSet ? 1u : 0u);
          } else if (code == 0x02u) {  // SYS(02) ExitCriticalSection: set SR bits 2 and 10
            cop0_[12] |= 0x405u;
          }
          break;
        }
        case 0x0D: break;  // break
        case 0x10: writeReg(rd, hi_); break;
        case 0x11: hi_ = readReg(rs); break;
        case 0x12: writeReg(rd, lo_); break;
        case 0x13: lo_ = readReg(rs); break;
        case 0x18: {  // mult (signed)
          const std::int64_t product =
              static_cast<std::int64_t>(static_cast<std::int32_t>(readReg(rs))) *
              static_cast<std::int32_t>(readReg(rt));
          lo_ = static_cast<std::uint32_t>(product);
          hi_ = static_cast<std::uint32_t>(product >> 32);
          cycles = 8;
          break;
        }
        case 0x19: {  // multu
          const std::uint64_t product = static_cast<std::uint64_t>(readReg(rs)) * readReg(rt);
          lo_ = static_cast<std::uint32_t>(product);
          hi_ = static_cast<std::uint32_t>(product >> 32);
          cycles = 8;
          break;
        }
        case 0x1A: {  // div
          const std::int32_t divisor = static_cast<std::int32_t>(readReg(rt));
          const std::int32_t dividend = static_cast<std::int32_t>(readReg(rs));
          if (divisor != 0) {
            lo_ = static_cast<std::uint32_t>(dividend / divisor);
            hi_ = static_cast<std::uint32_t>(dividend % divisor);
          } else {
            lo_ = (dividend >= 0) ? 0xFFFFFFFFu : 1u;
            hi_ = static_cast<std::uint32_t>(dividend);
          }
          cycles = 34;
          break;
        }
        case 0x1B: {  // divu
          const std::uint32_t divisor = readReg(rt);
          if (divisor != 0) {
            lo_ = readReg(rs) / divisor;
            hi_ = readReg(rs) % divisor;
          } else {
            lo_ = 0xFFFFFFFFu;
            hi_ = readReg(rs);
          }
          cycles = 34;
          break;
        }
        case 0x20: writeReg(rd, readReg(rs) + readReg(rt)); break;  // add
        case 0x21: writeReg(rd, readReg(rs) + readReg(rt)); break;  // addu
        case 0x22: writeReg(rd, readReg(rs) - readReg(rt)); break;  // sub
        case 0x23: writeReg(rd, readReg(rs) - readReg(rt)); break;  // subu
        case 0x24: writeReg(rd, readReg(rs) & readReg(rt)); break;
        case 0x25: writeReg(rd, readReg(rs) | readReg(rt)); break;
        case 0x26: writeReg(rd, readReg(rs) ^ readReg(rt)); break;
        case 0x27: writeReg(rd, ~(readReg(rs) | readReg(rt))); break;
        case 0x2A: writeReg(rd, (static_cast<std::int32_t>(readReg(rs)) <
                                 static_cast<std::int32_t>(readReg(rt))) ? 1u : 0u); break;
        case 0x2B: writeReg(rd, (readReg(rs) < readReg(rt)) ? 1u : 0u); break;
        default: noteUnknownOpcode(pc, word); break;
      }
      break;

    case 0x01:  // REGIMM
      switch (rt) {
        case 0x00: if (static_cast<std::int32_t>(readReg(rs)) < 0) branchTo(pc + 4 + (simm << 2)); cycles = 2; break;
        case 0x01: if (static_cast<std::int32_t>(readReg(rs)) >= 0) branchTo(pc + 4 + (simm << 2)); cycles = 2; break;
        case 0x10:
          writeReg(31, pc + 8);
          if (static_cast<std::int32_t>(readReg(rs)) < 0) branchTo(pc + 4 + (simm << 2));
          cycles = 2;
          break;
        case 0x11:
          writeReg(31, pc + 8);
          if (static_cast<std::int32_t>(readReg(rs)) >= 0) branchTo(pc + 4 + (simm << 2));
          cycles = 2;
          break;
        default: noteUnknownOpcode(pc, word); break;
      }
      break;

    case 0x02: branchTo((pc + 4) & 0xF0000000u | ((word & 0x03FFFFFFu) << 2)); cycles = 2; break;
    case 0x03:
      writeReg(31, pc + 8);
      branchTo((pc + 4) & 0xF0000000u | ((word & 0x03FFFFFFu) << 2));
      cycles = 2;
      break;

    case 0x04: if (readReg(rs) == readReg(rt)) branchTo(pc + 4 + (simm << 2)); cycles = 2; break;
    case 0x05: if (readReg(rs) != readReg(rt)) branchTo(pc + 4 + (simm << 2)); cycles = 2; break;
    case 0x06: if (static_cast<std::int32_t>(readReg(rs)) <= 0) branchTo(pc + 4 + (simm << 2)); cycles = 2; break;
    case 0x07: if (static_cast<std::int32_t>(readReg(rs)) > 0) branchTo(pc + 4 + (simm << 2)); cycles = 2; break;

    case 0x08: writeReg(rt, readReg(rs) + simm); break;   // addi
    case 0x09: writeReg(rt, readReg(rs) + simm); break;   // addiu
    case 0x0A: writeReg(rt, (static_cast<std::int32_t>(readReg(rs)) <
                             static_cast<std::int32_t>(simm)) ? 1u : 0u); break;
    case 0x0B: writeReg(rt, (readReg(rs) < simm) ? 1u : 0u); break;
    case 0x0C: writeReg(rt, readReg(rs) & imm); break;
    case 0x0D: writeReg(rt, readReg(rs) | imm); break;
    case 0x0E: writeReg(rt, readReg(rs) ^ imm); break;
    case 0x0F: writeReg(rt, imm << 16); break;  // lui

    case 0x10:  // COP0
      if (rs == 0x00) writeReg(rt, cop0_[rd & 31u]);
      else if (rs == 0x04) cop0_[rd & 31u] = readReg(rt);
      else if (rs == 0x10 && funct == 0x10) {
        // rfe: restore the previous interrupt-enable stack
        const std::uint32_t sr = cop0_[12];
        cop0_[12] = (sr & ~0x3Fu) | ((sr >> 2) & 0x0Fu);
      } else {
        noteUnknownOpcode(pc, word);
      }
      break;

    case 0x12: break;  // COP2 / GTE — out of scope for PSF playback (dossier 2.6)

    case 0x20: {  // lb
      const std::uint32_t address = readReg(rs) + simm;
      pendingLoadRegister_ = static_cast<int>(rt);
      pendingLoadValue_ = static_cast<std::uint32_t>(
          static_cast<std::int32_t>(static_cast<std::int8_t>(read8(address))));
      break;
    }
    case 0x21: {  // lh
      const std::uint32_t address = readReg(rs) + simm;
      pendingLoadRegister_ = static_cast<int>(rt);
      pendingLoadValue_ = static_cast<std::uint32_t>(
          static_cast<std::int32_t>(static_cast<std::int16_t>(read16(address))));
      break;
    }
    case 0x23: {  // lw
      const std::uint32_t address = readReg(rs) + simm;
      pendingLoadRegister_ = static_cast<int>(rt);
      pendingLoadValue_ = read32(address);
      break;
    }
    case 0x24: {  // lbu
      const std::uint32_t address = readReg(rs) + simm;
      pendingLoadRegister_ = static_cast<int>(rt);
      pendingLoadValue_ = read8(address);
      break;
    }
    case 0x25: {  // lhu
      const std::uint32_t address = readReg(rs) + simm;
      pendingLoadRegister_ = static_cast<int>(rt);
      pendingLoadValue_ = read16(address);
      break;
    }
    case 0x22:    // lwl
    case 0x26: {  // lwr — misaligned word loads; combine with the existing value
      const std::uint32_t address = readReg(rs) + simm;
      const std::uint32_t aligned = read32(address & ~3u);
      const unsigned shift = (address & 3u) * 8u;
      const std::uint32_t keep = readReg(rt);
      const std::uint32_t merged = (op == 0x22)
          ? (keep & ((1u << shift) - 1u)) | (aligned << shift)
          : (keep >> (32u - shift)) | (aligned >> shift);
      pendingLoadRegister_ = static_cast<int>(rt);
      pendingLoadValue_ = shift == 0 ? aligned : merged;
      break;
    }

    case 0x28: write8(readReg(rs) + simm, static_cast<std::uint8_t>(readReg(rt))); break;
    case 0x29: write16(readReg(rs) + simm, static_cast<std::uint16_t>(readReg(rt))); break;
    case 0x2B: write32(readReg(rs) + simm, readReg(rt)); break;

    case 0x2A:    // swl
    case 0x2E: {  // swr
      const std::uint32_t address = readReg(rs) + simm;
      const std::uint32_t alignedAddress = address & ~3u;
      const unsigned shift = (address & 3u) * 8u;
      const std::uint32_t current = read32(alignedAddress);
      const std::uint32_t value = readReg(rt);
      const std::uint32_t merged = (op == 0x2A)
          ? (current & ~((1u << shift) - 1u)) | (value << shift)
          : (current & ~(0xFFFFFFFFu >> shift)) | (value >> shift);
      write32(alignedAddress, shift == 0 ? value : merged);
      break;
    }

    default: noteUnknownOpcode(pc, word); break;
  }

  // MIPS I: a register written by this instruction cancels a pending load to the same register.
  if (carriedLoad >= 0 && writtenRegister != carriedLoad) {
    gpr_[carriedLoad] = carriedValue;
  }

  instructionsRun_++;
  cycles_ += cycles;
  pc_ = newPc;
}

RunStats Machine::run(std::size_t maxInstructions) {
  RunStats stats;

  for (std::size_t i = 0; i < maxInstructions; ++i) {
    if (fatal_) break;
    if ((i & 63u) == 0u) ++pcSamples_[pc_];  // sampled so the cost stays negligible
    if (tracePc_ != 0 && pc_ == tracePc_ && traceCount_ < traceLimit_) {
      char buf[256];
      std::snprintf(buf, sizeof(buf),
                    "pc=0x%08X v0=0x%08X v1=0x%08X a0=0x%08X a1=0x%08X a2=0x%08X s3=0x%08X s4=0x%08X gp=0x%08X",
                    pc_, gpr_[2], gpr_[3], gpr_[4], gpr_[5], gpr_[6], gpr_[19], gpr_[20], gpr_[28]);
      traceLog_.emplace_back(buf);
      ++traceCount_;
    }
    step();
    tickSpuTransfer();
    tickTimers();
    // A pending IRQ is delivered as soon as interrupts permit and an event is listening. That
    // mirrors the hardware taking the exception at the first opportunity, and it means an event
    serviceInterrupts();
    if (idleRun_ > 1000) {
      stats.idleIterations = idleRun_;
      stats.stopReason = "settled into the documented idle self-branch loop";
      break;
    }
  }

  stats.instructions = instructionsRun_;
  stats.cycles = cycles_;
  stats.hleCalls = hleCalls_.size();
  stats.spuWrites = spuWriteCount_;
  stats.unmappedReads = unmappedReads_;
  stats.unmappedWrites = unmappedWrites_;
  stats.unknownOpcodes = unknownOpcodes_;
  stats.ioWrites = ioWrites_;
  stats.finalPc = pc_;
  if (stats.stopReason.empty()) {
    stats.stopReason = fatal_ ? fatalReason_ : "instruction budget exhausted";
  }
  return stats;
}

}  // namespace akseq::emu
