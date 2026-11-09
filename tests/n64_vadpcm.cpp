// Akao Sequencer — N64 VADPCM tests (scaffold).
//
// STATUS: SCAFFOLD. `n64-vadpcm`'s implementation increment replaces this file with the real checks:
// docs/166 §8.6 vectors A-D (exact int16 outputs), a literal slow reference decoder for the differential
// test vector C cannot cover (trunc vs floor in `inner_product`), malformed-book/truncated-frame refusals,
// and the loop-state seek path (fixture-gated section exits 3). Until then this target exits 3 (CTest SKIP).

#include <cstdio>

int main() {
  std::puts("n64_vadpcm: SKIP - VADPCM decoder not implemented yet (docs/168 N2)");
  return 3;
}
