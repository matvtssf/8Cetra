// Akao Sequencer — N64 MML walker tests (scaffold).
//
// STATUS: SCAFFOLD. `n64-parser`'s implementation increment replaces this file with the synthetic-fixture
// checks listed in docs/168 N1: time advances only on delays; the note gate is not time; wrong-ABI refusal;
// depth-bound refusal; truncation; totality (unknown byte counted, not hung); layer discovery; tempo map;
// pinned per-track tick/key/duration multisets. Until then this target exits 3 (CTest SKIP).

#include <cstdio>

int main() {
  std::puts("n64_seq: SKIP - MML walker not implemented yet (docs/168 N1)");
  return 3;
}
