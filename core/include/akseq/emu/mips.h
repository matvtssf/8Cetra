// Akao Sequencer — R3000 (MIPS I) instruction decoding.
//
// This is the decode half of the reference emulator (dossier milestone M3). It exists before the
// CPU core for two reasons: it lets us confirm that the addresses we extracted from the PSF
// container really do hold plausible code, and it gives the emulator a readable trace to debug
// against.
//
// Scope note (dossier 2.6): PSF playback needs the CPU, interrupts, syscalls, RAM, scratchpad,
// the SPU, DMA channel 4, root counters and VBlank. It does NOT need the GTE, GPU, CDROM, SIO or
// the other DMA channels, so GTE instructions are recognised and marked rather than implemented.

#pragma once

#include <cstdint>
#include <span>
#include <string>
#include <vector>

namespace akseq::emu {

// MIPS o32 register names, for readable output.
[[nodiscard]] const char* registerName(unsigned index) noexcept;

enum class Idle : std::uint8_t {
  None,
  SelfBranch,  // beq $zero, $zero, -1 — the pattern the PSF spec documents
};

struct Instruction {
  std::uint32_t address = 0;
  std::uint32_t word = 0;

  std::uint8_t opcode = 0;
  std::uint8_t rs = 0;
  std::uint8_t rt = 0;
  std::uint8_t rd = 0;
  std::uint8_t shamt = 0;
  std::uint8_t funct = 0;

  std::uint16_t immediate = 0;
  std::int32_t signedImmediate = 0;  // sign-extended
  std::uint32_t target = 0;          // jump target, already composed with the PC

  std::string text;  // disassembly, e.g. "addu  $v0, $a0, $zero"

  bool isBranch = false;
  std::uint32_t branchTarget = 0;
  bool isJump = false;
  bool isLink = false;  // jal / jalr / bltzal / bgezal — writes $ra
  bool isSyscall = false;
  bool isBiosCall = false;  // jal into the A0/B0/C0 syscall stubs
  bool isGte = false;       // coprocessor 2 — out of scope for PSF playback
  bool isIllegal = false;   // not a MIPS I instruction we expect on a PS1
  bool hasDelaySlot = false;
  Idle idle = Idle::None;
};

[[nodiscard]] Instruction decode(std::uint32_t address, std::uint32_t word);

// Find the idle self-branch pattern the PSF spec documents, which the real driver uses to yield
// host time: "a jump or branch to the current line, followed by nop".
[[nodiscard]] std::vector<std::uint32_t> findIdleLoops(std::span<const std::uint8_t> image,
                                                       std::uint32_t baseVma);

// Short BACKWARD conditional branches - a small loop, or a spin waiting for a register to change.
//
// The sibling of findIdleLoops, and it exists because the two are easy to confuse. `beq $zero,$zero,-1`
// is the program PARKING and can never exit; anything this function returns can. Reading one for the
// other kept this project believing the driver had halted when it was merely looping (docs/10 10.12).
//
// Most hits are ordinary loops - FF7's driver has 125 - so this is not a list of waits. Its value is
// that the idle loop is a SINGLE, findable pattern, and everything else is not it.
[[nodiscard]] std::vector<std::uint32_t> findWaitLoops(std::span<const std::uint8_t> image,
                                                       std::uint32_t baseVma);

// A BIOS syscall stub: the PS1 C runtime emits one small thunk per kernel function, of the shape
//
//     addiu $t2, $zero, 0xA0     ; the A0/B0/C0 entry vector
//     jr    $t2                  ; transfer to the kernel
//     addiu $t1, $zero, 0x39     ; delay slot: the function number
//     nop
//
// Finding these tells us exactly which kernel calls the driver depends on, which is what bounds
// the HLE BIOS surface the dossier requires (2.6) and stops it growing without limit (risk R-12).
struct BiosStub {
  std::uint32_t address = 0;  // address of the instruction that loads the vector
  std::uint8_t vector = 0;    // 0xA0, 0xB0 or 0xC0
  std::uint8_t function = 0;  // function number, taken from the delay slot
  bool functionKnown = false;
};

[[nodiscard]] std::vector<BiosStub> findBiosStubs(std::span<const std::uint8_t> image,
                                                  std::uint32_t baseVma);

}  // namespace akseq::emu
