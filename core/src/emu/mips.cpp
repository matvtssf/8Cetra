// Akao Sequencer — R3000 (MIPS I) disassembler.

#include "akseq/emu/mips.h"

#include <cstdarg>
#include <cstdio>

namespace akseq::emu {
namespace {

const char* const kRegisters[32] = {
    "zero", "at", "v0", "v1", "a0", "a1", "a2", "a3", "t0", "t1", "t2", "t3",
    "t4",   "t5", "t6", "t7", "s0", "s1", "s2", "s3", "s4", "s5", "s6", "s7",
    "t8",   "t9", "k0", "k1", "gp", "sp", "fp", "ra"};

std::string fmt(const char* format, ...) {
  char buf[192];
  va_list args;
  va_start(args, format);
  std::vsnprintf(buf, sizeof(buf), format, args);
  va_end(args);
  return buf;
}

std::int32_t signExtend16(std::uint16_t value) {
  return static_cast<std::int32_t>(static_cast<std::int16_t>(value));
}

// COP0 register names, for the privileged instructions the PSF driver uses during setup.
const char* cop0Name(unsigned index) {
  switch (index) {
    case 3: return "BPC";
    case 5: return "BDA";
    case 6: return "JUMPDEST";
    case 7: return "DCIC";
    case 8: return "BadVaddr";
    case 9: return "BDAM";
    case 11: return "BPCM";
    case 12: return "SR";
    case 13: return "CAUSE";
    case 14: return "EPC";
    case 15: return "PRID";
    default: return "cop0r";
  }
}

// The PS1 kernel exposes its syscalls through three entry vectors. A `jal` to one of these is a
// BIOS call, which is how the driver asks for VBlank callbacks, timers and so on.
bool isBiosVector(std::uint32_t address) {
  return address == 0xA0 || address == 0xB0 || address == 0xC0;
}

}  // namespace

const char* registerName(unsigned index) noexcept {
  return kRegisters[index & 31u];
}

Instruction decode(std::uint32_t address, std::uint32_t word) {
  Instruction insn;
  insn.address = address;
  insn.word = word;
  insn.opcode = static_cast<std::uint8_t>((word >> 26) & 0x3Fu);
  insn.rs = static_cast<std::uint8_t>((word >> 21) & 0x1Fu);
  insn.rt = static_cast<std::uint8_t>((word >> 16) & 0x1Fu);
  insn.rd = static_cast<std::uint8_t>((word >> 11) & 0x1Fu);
  insn.shamt = static_cast<std::uint8_t>((word >> 6) & 0x1Fu);
  insn.funct = static_cast<std::uint8_t>(word & 0x3Fu);
  insn.immediate = static_cast<std::uint16_t>(word & 0xFFFFu);
  insn.signedImmediate = signExtend16(insn.immediate);
  insn.target = ((address + 4u) & 0xF0000000u) | ((word & 0x03FFFFFFu) << 2);
  insn.branchTarget = address + 4u + (static_cast<std::uint32_t>(insn.signedImmediate) << 2);

  const char* rs = kRegisters[insn.rs];
  const char* rt = kRegisters[insn.rt];
  const char* rd = kRegisters[insn.rd];

  switch (insn.opcode) {
    case 0x00:  // SPECIAL
      switch (insn.funct) {
        case 0x00:
          insn.text = insn.word == 0 ? "nop" : fmt("sll   $%s, $%s, %u", rd, rt, insn.shamt);
          break;
        case 0x02: insn.text = fmt("srl   $%s, $%s, %u", rd, rt, insn.shamt); break;
        case 0x03: insn.text = fmt("sra   $%s, $%s, %u", rd, rt, insn.shamt); break;
        case 0x04: insn.text = fmt("sllv  $%s, $%s, $%s", rd, rt, rs); break;
        case 0x06: insn.text = fmt("srlv  $%s, $%s, $%s", rd, rt, rs); break;
        case 0x07: insn.text = fmt("srav  $%s, $%s, $%s", rd, rt, rs); break;
        case 0x08:
          insn.text = fmt("jr    $%s", rs);
          insn.isJump = true;  // register-indirect: the target is not known statically
          break;
        case 0x09:
          insn.text = fmt("jalr  $%s, $%s", rd, rs);
          insn.isJump = true;
          insn.isLink = true;
          break;
        case 0x0C:
          insn.text = fmt("syscall%s", insn.word & 0x03FFFFFFu ? " (code)" : "");
          insn.isSyscall = true;
          break;
        case 0x0D: insn.text = "break"; break;
        case 0x10: insn.text = fmt("mfhi  $%s", rd); break;
        case 0x11: insn.text = fmt("mthi  $%s", rs); break;
        case 0x12: insn.text = fmt("mflo  $%s", rd); break;
        case 0x13: insn.text = fmt("mtlo  $%s", rs); break;
        case 0x18: insn.text = fmt("mult  $%s, $%s", rs, rt); break;
        case 0x19: insn.text = fmt("multu $%s, $%s", rs, rt); break;
        case 0x1A: insn.text = fmt("div   $%s, $%s", rs, rt); break;
        case 0x1B: insn.text = fmt("divu  $%s, $%s", rs, rt); break;
        case 0x20: insn.text = fmt("add   $%s, $%s, $%s", rd, rs, rt); break;
        case 0x21: insn.text = fmt("addu  $%s, $%s, $%s", rd, rs, rt); break;
        case 0x22: insn.text = fmt("sub   $%s, $%s, $%s", rd, rs, rt); break;
        case 0x23: insn.text = fmt("subu  $%s, $%s, $%s", rd, rs, rt); break;
        case 0x24: insn.text = fmt("and   $%s, $%s, $%s", rd, rs, rt); break;
        case 0x25: insn.text = fmt("or    $%s, $%s, $%s", rd, rs, rt); break;
        case 0x26: insn.text = fmt("xor   $%s, $%s, $%s", rd, rs, rt); break;
        case 0x27: insn.text = fmt("nor   $%s, $%s, $%s", rd, rs, rt); break;
        case 0x2A: insn.text = fmt("slt   $%s, $%s, $%s", rd, rs, rt); break;
        case 0x2B: insn.text = fmt("sltu  $%s, $%s, $%s", rd, rs, rt); break;
        default:
          insn.text = fmt("special %02X", insn.funct);
          insn.isIllegal = true;
          break;
      }
      break;

    case 0x01:  // REGIMM
      switch (insn.rt) {
        case 0x00: insn.text = fmt("bltz  $%s, %+d", rs, insn.signedImmediate); insn.isBranch = true; break;
        case 0x01: insn.text = fmt("bgez  $%s, %+d", rs, insn.signedImmediate); insn.isBranch = true; break;
        case 0x10:
          insn.text = fmt("bltzal $%s, %+d", rs, insn.signedImmediate);
          insn.isBranch = true; insn.isLink = true;
          break;
        case 0x11:
          insn.text = fmt("bgezal $%s, %+d", rs, insn.signedImmediate);
          insn.isBranch = true; insn.isLink = true;
          break;
        default: insn.text = fmt("regimm %02X", insn.rt); insn.isIllegal = true; break;
      }
      break;

    case 0x02:
      insn.text = fmt("j     0x%08X", insn.target);
      insn.isJump = true;
      break;
    case 0x03:
      insn.text = fmt("jal   0x%08X", insn.target);
      insn.isJump = true;
      insn.isLink = true;
      insn.isBiosCall = isBiosVector(insn.target);
      break;

    case 0x04: insn.text = fmt("beq   $%s, $%s, %+d", rs, rt, insn.signedImmediate); insn.isBranch = true; break;
    case 0x05: insn.text = fmt("bne   $%s, $%s, %+d", rs, rt, insn.signedImmediate); insn.isBranch = true; break;
    case 0x06: insn.text = fmt("blez  $%s, %+d", rs, insn.signedImmediate); insn.isBranch = true; break;
    case 0x07: insn.text = fmt("bgtz  $%s, %+d", rs, insn.signedImmediate); insn.isBranch = true; break;

    case 0x08: insn.text = fmt("addi  $%s, $%s, %d", rt, rs, insn.signedImmediate); break;
    case 0x09: insn.text = fmt("addiu $%s, $%s, %d", rt, rs, insn.signedImmediate); break;
    case 0x0A: insn.text = fmt("slti  $%s, $%s, %d", rt, rs, insn.signedImmediate); break;
    case 0x0B: insn.text = fmt("sltiu $%s, $%s, %d", rt, rs, insn.signedImmediate); break;
    case 0x0C: insn.text = fmt("andi  $%s, $%s, 0x%04X", rt, rs, insn.immediate); break;
    case 0x0D: insn.text = fmt("ori   $%s, $%s, 0x%04X", rt, rs, insn.immediate); break;
    case 0x0E: insn.text = fmt("xori  $%s, $%s, 0x%04X", rt, rs, insn.immediate); break;
    case 0x0F: insn.text = fmt("lui   $%s, 0x%04X", rt, insn.immediate); break;

    case 0x10:  // COP0
      if (insn.rs == 0x00) insn.text = fmt("mfc0  $%s, $%s", rt, cop0Name(insn.rd));
      else if (insn.rs == 0x04) insn.text = fmt("mtc0  $%s, $%s", rt, cop0Name(insn.rd));
      else if (insn.rs == 0x10 && insn.funct == 0x10) insn.text = "rfe";
      else { insn.text = fmt("cop0  %02X/%02X", insn.rs, insn.funct); insn.isIllegal = true; }
      break;

    case 0x12:  // COP2 = GTE, explicitly out of scope for PSF playback
      insn.isGte = true;
      if (insn.rs == 0x00) insn.text = fmt("mfc2  $%s, $%s", rt, "gte");
      else if (insn.rs == 0x02) insn.text = fmt("cfc2  $%s, $%s", rt, "gte");
      else if (insn.rs == 0x04) insn.text = fmt("mtc2  $%s, $%s", rt, "gte");
      else if (insn.rs == 0x06) insn.text = fmt("ctc2  $%s, $%s", rt, "gte");
      else insn.text = fmt("gte   0x%08X", insn.word);
      break;

    case 0x20: insn.text = fmt("lb    $%s, %d($%s)", rt, insn.signedImmediate, rs); break;
    case 0x21: insn.text = fmt("lh    $%s, %d($%s)", rt, insn.signedImmediate, rs); break;
    case 0x22: insn.text = fmt("lwl   $%s, %d($%s)", rt, insn.signedImmediate, rs); break;
    case 0x23: insn.text = fmt("lw    $%s, %d($%s)", rt, insn.signedImmediate, rs); break;
    case 0x24: insn.text = fmt("lbu   $%s, %d($%s)", rt, insn.signedImmediate, rs); break;
    case 0x25: insn.text = fmt("lhu   $%s, %d($%s)", rt, insn.signedImmediate, rs); break;
    case 0x26: insn.text = fmt("lwr   $%s, %d($%s)", rt, insn.signedImmediate, rs); break;

    case 0x28: insn.text = fmt("sb    $%s, %d($%s)", rt, insn.signedImmediate, rs); break;
    case 0x29: insn.text = fmt("sh    $%s, %d($%s)", rt, insn.signedImmediate, rs); break;
    case 0x2A: insn.text = fmt("swl   $%s, %d($%s)", rt, insn.signedImmediate, rs); break;
    case 0x2B: insn.text = fmt("sw    $%s, %d($%s)", rt, insn.signedImmediate, rs); break;
    case 0x2E: insn.text = fmt("swr   $%s, %d($%s)", rt, insn.signedImmediate, rs); break;

    case 0x32: insn.text = fmt("lwc2  $%s, %d($%s)", rt, insn.signedImmediate, rs); insn.isGte = true; break;
    case 0x3A: insn.text = fmt("swc2  $%s, %d($%s)", rt, insn.signedImmediate, rs); insn.isGte = true; break;

    case 0x11:  // COP1 — the PS1 has no FPU
    case 0x31:
    case 0x39:
      insn.text = fmt("cop1  0x%08X (no FPU on PS1)", insn.word);
      insn.isIllegal = true;
      break;

    default:
      insn.text = fmt(".word 0x%08X", insn.word);
      insn.isIllegal = true;
      break;
  }

  insn.hasDelaySlot = insn.isBranch || insn.isJump;

  // The idle pattern the PSF spec documents: branch to the current line, then nop.
  if (insn.word == 0x1000FFFFu) insn.idle = Idle::SelfBranch;

  return insn;
}

std::vector<std::uint32_t> findIdleLoops(std::span<const std::uint8_t> image,
                                         std::uint32_t baseVma) {
  std::vector<std::uint32_t> found;
  const std::size_t words = image.size() / 4;
  // Read little-endian byte-wise: the image has no guaranteed alignment and reinterpreting the
  // buffer as uint32_t* would be both misaligned and a strict-aliasing violation.
  const auto wordAt = [&image](std::size_t index) {
    const std::uint8_t* p = image.data() + index * 4;
    return static_cast<std::uint32_t>(p[0]) | (static_cast<std::uint32_t>(p[1]) << 8) |
           (static_cast<std::uint32_t>(p[2]) << 16) | (static_cast<std::uint32_t>(p[3]) << 24);
  };

  for (std::size_t i = 0; i + 1 < words; ++i) {
    // The spec's pattern is the self-branch followed by nop.
    if (wordAt(i) == 0x1000FFFFu && wordAt(i + 1) == 0x00000000u) {
      found.push_back(baseVma + static_cast<std::uint32_t>(i * 4));
    }
  }
  return found;
}

std::vector<std::uint32_t> findWaitLoops(std::span<const std::uint8_t> image,
                                         std::uint32_t baseVma) {
  std::vector<std::uint32_t> found;
  const std::size_t words = image.size() / 4;
  const auto wordAt = [&image](std::size_t index) {
    const std::uint8_t* p = image.data() + index * 4;
    return static_cast<std::uint32_t>(p[0]) | (static_cast<std::uint32_t>(p[1]) << 8) |
           (static_cast<std::uint32_t>(p[2]) << 16) | (static_cast<std::uint32_t>(p[3]) << 24);
  };

  for (std::size_t i = 0; i < words; ++i) {
    const std::uint32_t word = wordAt(i);
    const std::uint32_t opcode = word >> 26;
    // beq, bne, blez, bgtz - the four that can form a spin on a register.
    if (opcode != 0x04u && opcode != 0x05u && opcode != 0x06u && opcode != 0x07u) continue;
    const std::int32_t offset = static_cast<std::int16_t>(word & 0xFFFFu);
    // Backwards and short: a spin, not a loop over data.
    if (offset >= 0 || offset < -4) continue;
    // `beq $zero,$zero,-1` is the idle loop, which findIdleLoops already reports. Counting it here as
    // well would blur exactly the distinction this function exists to draw.
    const std::uint32_t rs = (word >> 21) & 0x1Fu;
    const std::uint32_t rt = (word >> 16) & 0x1Fu;
    if (opcode == 0x04u && rs == 0 && rt == 0) continue;
    found.push_back(baseVma + static_cast<std::uint32_t>(i * 4));
  }
  return found;
}

std::vector<BiosStub> findBiosStubs(std::span<const std::uint8_t> image, std::uint32_t baseVma) {
  std::vector<BiosStub> found;
  const std::size_t words = image.size() / 4;
  const auto wordAt = [&image](std::size_t index) {
    const std::uint8_t* p = image.data() + index * 4;
    return static_cast<std::uint32_t>(p[0]) | (static_cast<std::uint32_t>(p[1]) << 8) |
           (static_cast<std::uint32_t>(p[2]) << 16) | (static_cast<std::uint32_t>(p[3]) << 24);
  };
  const auto opcodeOf = [](std::uint32_t w) { return (w >> 26) & 0x3Fu; };
  const auto rsOf = [](std::uint32_t w) { return (w >> 21) & 0x1Fu; };
  const auto rtOf = [](std::uint32_t w) { return (w >> 16) & 0x1Fu; };
  const auto immOf = [](std::uint32_t w) { return w & 0xFFFFu; };

  for (std::size_t i = 0; i + 2 < words; ++i) {
    const std::uint32_t w0 = wordAt(i);
    if (opcodeOf(w0) != 0x09u) continue;       // addiu
    if (rsOf(w0) != 0u) continue;              // addiu $rt, $zero, vector
    const std::uint32_t vector = immOf(w0);
    if (vector != 0xA0u && vector != 0xB0u && vector != 0xC0u) continue;

    const std::uint32_t w1 = wordAt(i + 1);
    if (opcodeOf(w1) != 0x00u) continue;                    // SPECIAL
    if ((w1 & 0x3Fu) != 0x08u) continue;                    // jr
    if (rsOf(w1) != rtOf(w0)) continue;                     // jr to the register we just loaded

    BiosStub stub;
    stub.address = baseVma + static_cast<std::uint32_t>(i * 4);
    stub.vector = static_cast<std::uint8_t>(vector);

    const std::uint32_t w2 = wordAt(i + 2);  // delay slot
    if (opcodeOf(w2) == 0x09u && rsOf(w2) == 0u) {
      stub.function = static_cast<std::uint8_t>(immOf(w2));
      stub.functionKnown = true;
    }
    found.push_back(stub);
  }
  return found;
}

}  // namespace akseq::emu
