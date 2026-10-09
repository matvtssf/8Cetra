// Diagnostic: how long does the MML view take, and does it repeat?
//
// Not registered with CTest. It exists to answer one question with a number: is `toMml` a plausible
// cause of a UI freeze when the tab is opened, or is it too cheap to be the culprit?

#include "akseq/codec/akao/akao_seq.h"
#include "akseq/mml/mml.h"
#include "akseq/psf/psf_file.h"

#include <chrono>
#include <cstdio>
#include <filesystem>
#include <string>

namespace fs = std::filesystem;

int main(int argc, char** argv) {
  if (argc < 2) {
    std::printf("usage: mml_cost <fixture-dir>\n");
    return 0;
  }
  const fs::path dir = argv[1];
  int songs = 0;
  long long worstMs = 0;
  std::string worst;
  long long totalMs = 0;
  for (const auto& entry : fs::directory_iterator(dir)) {
    if (entry.path().extension() != ".minipsf") continue;
    auto chain = akseq::psf::loadChain(entry.path());
    if (!chain.ok()) continue;
    auto program = akseq::psf::flatten(chain.value);
    if (!program.ok()) continue;
    auto decoded = akseq::codec::akao::decode(program.value.image, program.value.loadVma);
    if (!decoded.ok()) continue;

    const auto t0 = std::chrono::steady_clock::now();
    std::vector<akseq::mml::MmlTokenSpan> spans;
    const std::string text = akseq::mml::toMml(decoded.value, &spans);
    const auto t1 = std::chrono::steady_clock::now();
    const long long ms =
        std::chrono::duration_cast<std::chrono::milliseconds>(t1 - t0).count();
    ++songs;
    totalMs += ms;
    if (ms > worstMs) {
      worstMs = ms;
      worst = entry.path().filename().string();
    }
    if (songs <= 5 || ms > 200) {
      std::printf("%-52s %8lld ms  %8zu bytes  %6zu spans  %3zu tracks\n",
                  entry.path().filename().string().c_str(), ms, text.size(), spans.size(),
                  decoded.value.tracks.size());
    }
  }
  std::printf("\n%d songs, worst %lld ms (%s), total %lld ms\n", songs, worstMs, worst.c_str(),
              totalMs);
  return 0;
}
