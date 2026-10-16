// scratch/lead/ff5_lfo_census.cpp -- the FF5 corpus's own vibrato/tremolo/pan-LFO operands.
//
// WHY IT EXISTS. Changing a depth mapping needs to know what depths the corpus actually holds, or the change
// is calibrated on one song. This walks every FF5 snapshot in the tree and histograms the operands of
// `$D7` (VibratoOn: delay, rate, depth), `$D9` (TremoloOn: delay, rate, depth) and `$DB` (PanLfoOn: delay,
// depth), together with the songs they appear in.
//
// USAGE: ff5_lfo_census
// BUILD: cl /nologo /std:c++20 /EHsc /MD /O2 /I core\include scratch\lead\ff5_lfo_census.cpp ^
//          /Fe:scratch\lead\ff5_lfo_census.exe /link build-ui\core\akseq_core.lib ^
//          build-ui\_deps\zlib-build\zlibstatic.lib build-ui\core\src\chip\akseq_chip.lib
#include "akseq/codec/snes/akao_snes_v3.h"

#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <string>
#include <vector>

namespace {

std::vector<std::uint8_t> readFile(const std::filesystem::path& path) {
  std::ifstream in(path, std::ios::binary);
  if (!in) return {};
  return std::vector<std::uint8_t>((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
}

struct Stats {
  std::map<int, int> depth;
  std::map<int, int> rate;
  std::map<int, int> delay;
  int events = 0;
  int songs = 0;
};

void printStats(const char* what, const Stats& s) {
  std::printf("\n%s: %d event(s) over %d song(s)\n", what, s.events, s.songs);
  for (const auto* field : {&s.depth, &s.rate, &s.delay}) {
    const char* name = field == &s.depth ? "depth" : (field == &s.rate ? "rate " : "delay");
    std::printf("  %s:", name);
    int shown = 0;
    for (const auto& [value, count] : *field) {
      if (shown++ >= 24) {
        std::printf(" ...");
        break;
      }
      std::printf(" %d x%d", value, count);
    }
    std::printf("\n");
  }
}

}  // namespace

int main() {
  namespace snes = akseq::codec::snes;
  const std::filesystem::path dir = "FF5SNES";
  if (!std::filesystem::exists(dir)) {
    std::printf("SKIP: no FF5SNES directory\n");
    return 3;
  }
  Stats vibrato;
  Stats tremolo;
  Stats panLfo;
  int files = 0;
  for (const auto& entry : std::filesystem::directory_iterator(dir)) {
    if (!entry.is_regular_file() || entry.path().extension() != ".spc") continue;
    const std::vector<std::uint8_t> bytes = readFile(entry.path());
    if (bytes.empty()) continue;
    const auto song = snes::decodeFf5SpcSong(bytes);
    if (!song.ok()) continue;
    ++files;
    bool usedV = false;
    bool usedT = false;
    bool usedP = false;
    for (const auto& track : song.value.tracks) {
      for (const auto& event : track.events) {
        if (event.opcode == 0xD7) {
          ++vibrato.events;
          ++vibrato.delay[event.raw[0]];
          ++vibrato.rate[event.raw[1]];
          ++vibrato.depth[event.raw[2]];
          usedV = true;
        } else if (event.opcode == 0xD9) {
          ++tremolo.events;
          ++tremolo.delay[event.raw[0]];
          ++tremolo.rate[event.raw[1]];
          ++tremolo.depth[event.raw[2]];
          usedT = true;
        } else if (event.opcode == 0xDB) {
          ++panLfo.events;
          ++panLfo.delay[event.raw[0]];
          ++panLfo.depth[event.raw[1]];
          usedP = true;
          std::printf("  $DB in %s: delay=%u depth=%u\n", entry.path().filename().string().c_str(),
                      static_cast<unsigned>(event.raw[0]), static_cast<unsigned>(event.raw[1]));
        }
      }
    }
    vibrato.songs += usedV ? 1 : 0;
    tremolo.songs += usedT ? 1 : 0;
    panLfo.songs += usedP ? 1 : 0;
  }
  std::printf("decoded %d FF5 snapshot(s)\n", files);
  printStats("$D7 VibratoOn (delay, rate, depth)", vibrato);
  printStats("$D9 TremoloOn (delay, rate, depth)", tremolo);
  printStats("$DB PanLfoOn (delay, depth)", panLfo);
  return 0;
}
