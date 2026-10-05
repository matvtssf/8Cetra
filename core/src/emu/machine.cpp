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
    return readLe16(ram_.data() + i);
  }
  const std::uint8_t lo = read8(address);
  const std::uint8_t hi = read8(address + 1);
  return static_cast<std::uint16_t>(lo | (hi << 8));
}

std::uint32_t Machine::read32(std::uint32_t address) {
  const std::uint32_t p = physical(address);
  if (p < 0x00800000u) {
    const std::size_t i = p & (kRamSize - 1);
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
    writeIo(p, (old & ~0xFFu) | value);
    return;
  }
  ++unmappedWrites_;
}

void Machine::write16(std::uint32_t address, std::uint16_t value) {
  const std::uint32_t p = physical(address);
  if (p < 0x00800000u) {
    const std::size_t i = p & (kRamSize - 1);
    ram_[i] = static_cast<std::uint8_t>(value & 0xFF);
    ram_[i + 1] = static_cast<std::uint8_t>((value >> 8) & 0xFF);
    return;
  }
  if (p >= 0x1F801000u && p < 0x1F803000u) {
    const std::uint32_t old = readIo(p);
    writeIo(p, (old & ~0xFFFFu) | value);
    return;
  }
  ++unmappedWrites_;
}

void Machine::write32(std::uint32_t address, std::uint32_t value) {
  const std::uint32_t p = physical(address);
  if (p < 0x00800000u) {
    const std::size_t i = p & (kRamSize - 1);
    ram_[i] = static_cast<std::uint8_t>(value & 0xFF);
    ram_[i + 1] = static_cast<std::uint8_t>((value >> 8) & 0xFF);
    ram_[i + 2] = static_cast<std::uint8_t>((value >> 16) & 0xFF);
    ram_[i + 3] = static_cast<std::uint8_t>((value >> 24) & 0xFF);
    return;
  }
  if (p >= 0x1F801000u && p < 0x1F803000u) {
    writeIo(p, value);
    return;
  }
  ++unmappedWrites_;
}

std::uint32_t Machine::readIo(std::uint32_t address) {
  if (isSpuAddress(address)) {
    spuAccesses_.push_back(RegisterAccess{address, 0, false, instructionsRun_});
    return 0;
  }
  if (address == kIoIStat) return iStat_;
  if (address == kIoIMask) return iMask_;
  if (address == kIoRamSize) return 0x00000B88u;  // 2 MB configuration
  if (address >= kIoRcntBase && address < kIoRcntBase + 0x30) {
    const unsigned counter = (address - kIoRcntBase) / 0x10;
    if (counter < 3) return static_cast<std::uint32_t>(cycles_ & 0xFFFFu);
  }
  return 0;
}

void Machine::writeIo(std::uint32_t address, std::uint32_t value) {
  ++ioWrites_;
  if (isSpuAddress(address)) {
    spuAccesses_.push_back(RegisterAccess{address, value, true, instructionsRun_});
    ++spuWriteCount_;
    return;
  }
  ioAccesses_.push_back(RegisterAccess{address, value, true, instructionsRun_});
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
  // GPU, DMA and everything else: recorded as an I/O write and ignored. PSF playback is not
  // permitted to depend on these (dossier 2.6).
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
  std::uint32_t result = 0;

  if (vector == kVectorA0) {
    switch (function) {
      case 0x13: break;  // SaveState — nothing to save in our implementation
      case 0x17: {       // strcmp
        std::size_t i = 0;
        while (true) {
          const std::uint8_t x = read8(a0 + static_cast<std::uint32_t>(i));
          const std::uint8_t y = read8(a1 + static_cast<std::uint32_t>(i));
          if (x != y) { result = static_cast<std::uint32_t>(x) - y; break; }
          if (x == 0) { result = 0; break; }
          ++i;
        }
        break;
      }
      case 0x18: {  // strncmp
        result = 0;
        for (std::uint32_t i = 0; i < a2; ++i) {
          const std::uint8_t x = read8(a0 + i);
          const std::uint8_t y = read8(a1 + i);
          if (x != y) { result = static_cast<std::uint32_t>(x) - y; break; }
          if (x == 0) break;
        }
        break;
      }
      case 0x1B: {  // strlen
        std::uint32_t i = 0;
        while (read8(a0 + i) != 0) ++i;
        result = i;
        break;
      }
      case 0x27: {  // bcopy(src, dst, len)
        for (std::uint32_t i = 0; i < a2; ++i) write8(a1 + i, read8(a0 + i));
        break;
      }
      case 0x2A: {  // memcpy(dst, src, len)
        for (std::uint32_t i = 0; i < a2; ++i) write8(a0 + i, read8(a1 + i));
        result = a0;
        break;
      }
      case 0x2B: {  // memset(dst, fill, len)
        for (std::uint32_t i = 0; i < a2; ++i) write8(a0 + i, static_cast<std::uint8_t>(a1));
        result = a0;
        break;
      }
      case 0x2E: {  // memchr(src, scanbyte, len)
        result = 0;
        for (std::uint32_t i = 0; i < a2; ++i) {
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
  } else {
    // B0 and C0: recorded and treated as returning 0 for now. Which of these the driver actually
    // reaches is exactly what running it is meant to reveal (dossier 2.17).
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
        case 0x0C:  // syscall — the kernel critical-section calls arrive here
          // SYS(01) EnterCriticalSection / SYS(02) ExitCriticalSection need no state in a
          // single-threaded emulator; anything else is simply resumed.
          break;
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
    step();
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
