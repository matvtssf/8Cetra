// DIAGNOSTIC: the FF3 volume envelopes' own per-frame trajectories, read from the ROM.
//
// Prints, per envelope, the attack run and the first frames of the trajectory ff3EnvelopeLevels builds -
// so "the envelopes are off and far too fast" can be checked against what the trajectory actually holds.
#include <cstdio>
#include <fstream>
#include <iterator>
#include <vector>

#include "akseq/codec/nes/nes_ff3.h"

int main() {
  std::ifstream rom("FF123NES/Final Fantasy III (Japan).nes", std::ios::binary);
  if (!rom) {
    std::printf("ROM not present\n");
    return 1;
  }
  std::vector<std::uint8_t> bytes((std::istreambuf_iterator<char>(rom)),
                                  std::istreambuf_iterator<char>());
  const std::vector<std::uint8_t> window(bytes.begin() + 16 + 0x36 * 0x2000,
                                         bytes.begin() + 16 + 0x37 * 0x2000);
  const auto decoded = akseq::codec::nes::decodeFf3VolumeEnvelopes(window);
  if (!decoded.ok()) {
    std::printf("decode failed: %s\n", decoded.error.detail.c_str());
    return 1;
  }
  for (std::size_t index = 0; index < decoded.value.size(); ++index) {
    const auto& env = decoded.value[index];
    const auto trajectory = akseq::codec::nes::ff3EnvelopeLevels(env);
    std::printf("env %2zu attack %2zu frames, decay rate %3u present=%d, trajectory %3zu frames ended=%d\n",
                index, env.attack.size(), env.decayPhase.fadeRate, env.decayPhase.present ? 1 : 0,
                trajectory.levels.size(), trajectory.ended ? 1 : 0);
    std::printf("    attack : ");
    for (std::size_t i = 0; i < env.attack.size() && i < 24; ++i) {
      std::printf("%X ", env.attack[i]);
    }
    std::printf("\n    traject: ");
    for (std::size_t i = 0; i < trajectory.levels.size() && i < 24; ++i) {
      std::printf("%X ", trajectory.levels[i]);
    }
    std::printf("\n");
  }
  return 0;
}
