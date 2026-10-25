// PLACEHOLDER — replaced by the ffx_effects test (plan 122 §122.4 P3 / docs/123 §123.8 item 5).
// Registered by the Lead so the shared build stays configurable while the test is being written.
// Exits 3 (CTest SKIP) so it can never read as a green fake; the real file is owned by the
// ffx-effects workstream (sustain 0x3C + LFO/vibrato family 0x40/0x41/0x47/0x50, and the measured
// classification of the remaining effect candidates).
#include <cstdio>

int main() {
  std::printf("ffx_effects: placeholder (work in progress) - SKIP\n");
  return 3;
}
