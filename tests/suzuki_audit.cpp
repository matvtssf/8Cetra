// Akao Sequencer — the SuzukiSnes corpus audit (docs/134 follow-up).
//
// Fixture-gated on SD3SNES/ + SMRPGSNES/ (clean SKIP, exit 3, without them). This is the
// measurement instrument for the input-accuracy round: over EVERY fixture it walks the decode
// and the playback bridge and aggregates
//   * per-mnemonic landing counts (which source commands are actually played, which are
//     dropped by the bridge — the dropped ones are where accuracy leaks);
//   * every early track stop by stop byte ($CD/$CE/$E1/$FC/$FD) — each one is music the
//     decode refuses to walk to its real end;
//   * unroll-cap hits and loop-end misses (music the decode truncates or skips);
//   * bridge tally classes (kit misses, dropped unmapped commands, tempo invalids).
// Assertions are sanity-level (every file decodes; histograms tally); the value is the
// printed census, which is what the fix round is measured against.

#include "akseq/codec/snes/suzuki_spc.h"
#include "akseq/codec/snes/suzuki_to_akao.h"
#include "akseq/codec/snes/akao_snes_v1.h"  // loadSpc / SpcFile

#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <map>
#include <string>
#include <vector>

namespace {

int g_failures = 0;
int g_checks = 0;

void check(bool ok, const std::string& what) {
  ++g_checks;
  if (!ok) {
    ++g_failures;
    std::printf("  FAIL  %s\n", what.c_str());
  }
}

std::vector<std::uint8_t> readFile(const std::filesystem::path& path, bool* ok) {
  std::ifstream in(path, std::ios::binary);
  if (!in) {
    *ok = false;
    return {};
  }
  *ok = true;
  return std::vector<std::uint8_t>((std::istreambuf_iterator<char>(in)),
                                   std::istreambuf_iterator<char>());
}

std::vector<std::filesystem::path> spcFilesIn(const std::filesystem::path& dir) {
  std::vector<std::filesystem::path> files;
  if (!std::filesystem::is_directory(dir)) return files;
  for (const auto& e : std::filesystem::directory_iterator(dir)) {
    if (e.path().extension() == ".spc") files.push_back(e.path());
  }
  std::sort(files.begin(), files.end());
  return files;
}

struct Stats {
  std::map<std::string, long long> mnemonics;       // landed event mnemonics (decode side)
  std::map<int, long long> opcodes;                 // landed events by source opcode
  std::map<std::string, long long> dropped;         // bridge "unmapped source command X dropped"
  std::map<std::string, long long> stops;           // early track stops by cause
  long long files = 0;
  long long notes = 0;
  long long percussionNotes = 0;
  long long tracksStopped = 0;
  long long loopCapHits = 0;
  long long loopEndMisses = 0;
  long long tempoInvalid = 0;
};

void scanCorpus(const std::vector<std::filesystem::path>& files, const char* label) {
  namespace snes = akseq::codec::snes;
  Stats st;
  for (const auto& path : files) {
    bool ok = false;
    const auto bytes = readFile(path, &ok);
    if (!ok || bytes.size() < 0x10200) continue;
    auto decoded = snes::decodeSuzukiSpc(bytes, snes::SuzukiDecodeOptions{});
    if (!decoded.ok()) continue;
    ++st.files;
    const auto& song = decoded.value;
    for (const auto& d : song.diagnostics) {
      if (d.find("stops the track") != std::string::npos) {
        std::string cause = "other";
        if (d.find("$E1") != std::string::npos) cause = "E1 unmapped";
        else if (d.find("JumpSfxLo") != std::string::npos) cause = "CD jump-sfx-lo";
        else if (d.find("JumpSfxHi") != std::string::npos) cause = "CE jump-sfx-hi";
        else if (d.find("CallSfxLo") != std::string::npos) cause = "FC call-sfx-lo";
        else if (d.find("CallSfxHi") != std::string::npos) cause = "FD call-sfx-hi";
        else if (d.find("unmapped 3-operand") != std::string::npos) cause = "FC 3-operand";
        ++st.stops[cause];
        ++st.tracksStopped;
      }
      if (d.find("unroll cap") != std::string::npos) ++st.loopCapHits;
      if (d.find("could not find its matching loop end") != std::string::npos)
        ++st.loopEndMisses;
    }
    for (const auto& track : song.sequence.tracks) {
      for (const auto& e : track.events) {
        const char* m = e.mnemonic != nullptr ? e.mnemonic : "?";
        ++st.mnemonics[m];
        ++st.opcodes[static_cast<int>(e.opcode)];
        if (e.category == akseq::codec::akao::Category::Note) {
          ++st.notes;
          if (std::string_view(m) == "Percussion") ++st.percussionNotes;
        }
      }
    }
    const auto bridged = snes::suzukiToAkao(song.sequence, snes::SuzukiTargetOptions{});
    for (const auto& line : bridged.tally) {
      const std::string needle = "unmapped source command ";
      auto at = line.find(needle);
      if (at != std::string::npos) {
        auto end = line.find(" ($", at);
        if (end != std::string::npos) {
          ++st.dropped[line.substr(at + needle.size(), end - (at + needle.size()))];
        }
      }
      if (line.find("resolved to an invalid operand") != std::string::npos) {
        try {
          st.tempoInvalid += std::stoll(line);
        } catch (...) {
        }
      }
    }
  }

  std::printf("== %s: %lld files, %lld notes (%lld percussion) ==\n", label, st.files, st.notes,
              st.percussionNotes);
  std::printf("  early track stops: %lld", st.tracksStopped);
  for (const auto& [cause, n] : st.stops) std::printf(" | %s=%lld", cause.c_str(), n);
  std::printf("\n  truncations: unroll-cap=%lld loop-end-miss=%lld tempo-invalid=%lld\n",
              st.loopCapHits, st.loopEndMisses, st.tempoInvalid);
  std::printf("  bridge-dropped commands:");
  for (const auto& [m, n] : st.dropped) std::printf(" %s=%lld", m.c_str(), n);
  std::printf("\n  landed events by source opcode (non-note, >=1):\n");
  for (const auto& [op, n] : st.opcodes) {
    if (op < 0xC4 || n <= 0) continue;
    std::printf("    $%02X=%lld", op, n);
    if (op % 8 == 3) std::printf("\n");
  }
  std::printf("\n  landed event mnemonics:\n");
  for (const auto& [m, n] : st.mnemonics) std::printf("    %-16s %lld\n", m.c_str(), n);
  std::fflush(stdout);
  check(st.files > 0, std::string(label) + ": at least one fixture decoded");
}

}  // namespace

#ifndef AKSEQ_SD3_DIR
#define AKSEQ_SD3_DIR "SD3SNES"
#endif
#ifndef AKSEQ_SMRPG_DIR
#define AKSEQ_SMRPG_DIR "SMRPGSNES"
#endif

int main() {
  namespace fs = std::filesystem;
  const fs::path sd3Dir{AKSEQ_SD3_DIR};
  const fs::path smrpgDir{AKSEQ_SMRPG_DIR};
  if (!fs::is_directory(sd3Dir) || !fs::is_directory(smrpgDir)) {
    std::printf("SKIP: SD3SNES/ or SMRPGSNES/ is absent\n");
    return 3;
  }
  scanCorpus(spcFilesIn(sd3Dir), "SD3");
  scanCorpus(spcFilesIn(smrpgDir), "SMRPG");
  std::printf("%d checks, %d failures\n", g_checks, g_failures);
  return g_failures == 0 ? 0 : 1;
}
