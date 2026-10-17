// Akao Sequencer — guest RAM width bounds (audit CORE-01).
//
// The 8 MB physical window mirrors 2 MB of RAM, and the accessors fold the address with
// `& (kRamSize - 1)`. A 32-bit guest store whose start landed in the last bytes of RAM therefore
// wrote past the 2 MB `ram_` vector (a `sw` at 0x001FFFFF wrote bytes 0x1FFFFF..0x200002). On the
// real machine those widths must be aligned to their size, so the boundary case is an address
// error; the machine now counts it as unmapped and drops it.
//
// This test is written so it FAILS on the old code: the old store put 0x44 (the low byte of the
// value) into the last RAM byte, so "last byte untouched" was false, and the crossing load read
// past the heap instead of returning 0.

#include "akseq/emu/machine.h"

#include <cstdint>
#include <cstdio>
#include <string>

namespace {

int g_checks = 0;
int g_failures = 0;

void check(bool condition, const std::string& what) {
  ++g_checks;
  if (!condition) {
    ++g_failures;
    std::printf("  FAIL: %s\n", what.c_str());
  }
}

}  // namespace

int main() {
  using akseq::emu::Machine;
  std::printf("emu_bounds: guest RAM width bounds (audit CORE-01)\n");

  Machine m;
  constexpr std::uint32_t kLastWord = static_cast<std::uint32_t>(Machine::kRamSize) - 4u;  // 0x1FFFFC
  constexpr std::uint32_t kLastByte = static_cast<std::uint32_t>(Machine::kRamSize) - 1u;  // 0x1FFFFF

  m.write32(kLastWord, 0xAABBCCDDU);
  check(m.read32(kLastWord) == 0xAABBCCDDU, "an aligned word at the end of RAM still round-trips");
  const std::uint8_t lastByteBefore = m.read8(kLastByte);
  check(lastByteBefore == 0xAA, "the last RAM byte holds the top byte of the aligned word");

  // A word store STARTING at the last byte is an unaligned, out-of-bounds-width access.
  m.write32(kLastByte, 0x11223344U);
  check(m.read8(kLastByte) == lastByteBefore,
        "the crossing word store is rejected: the last byte is unchanged");
  check(m.read32(kLastWord) == 0xAABBCCDDU, "the crossing store did not disturb the neighbouring word");
  check(m.read32(kLastByte) == 0, "a crossing word load returns 0 rather than reading past RAM");

  // The 8 MB mirror must still alias in-range accesses onto the same 2 MB.
  m.write32(0x003FFFFCU, 0x55667788U);
  check(m.read32(kLastWord) == 0x55667788U, "the 8 MB mirror still aliases an in-range word");

  // One byte before the end is still a valid aligned word.
  m.write32(kLastWord, 0x01020304U);
  check(m.read8(kLastByte) == 0x01, "the last RAM byte is still addressable as the word's top byte");

  std::printf("emu_bounds: %d checks, %d failures\n", g_checks, g_failures);
  return g_failures == 0 ? 0 : 1;
}
