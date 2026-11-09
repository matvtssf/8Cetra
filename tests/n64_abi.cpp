// Akao Sequencer — N64 ABI-table tests (scaffold).
//
// STATUS: SCAFFOLD. `n64-abi`'s implementation increment replaces this file with the real checks: every
// table row's section legality, masked-opcode consistency, note-form operand widths, and the pinned
// per-context command counts from docs/165 §6 / docs/166 §5. Until then this target exits 3 (CTest SKIP) so
// a green suite cannot mistake a placeholder for a passing test.

#include <cstdio>

int main() {
  std::puts("n64_abi: SKIP - ABI tables not implemented yet (docs/168 N1)");
  return 3;
}
