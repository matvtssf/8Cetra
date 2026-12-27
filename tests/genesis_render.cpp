#include "akseq/codec/genesis/genesis_import.h"
#include "akseq/hub/document.h"
#include "akseq/play/genesis_renderer.h"
#include "akseq/play/hub_schedule.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <vector>

namespace {

int failures = 0;

std::size_t planNoteCount(const akseq::play::HubSchedule& plan);

void check(bool ok, const std::string& what) {
  if (ok) return;
  ++failures;
  std::cerr << "FAIL: " << what << "\n";
}

std::vector<std::uint8_t> readBytes(const std::filesystem::path& path) {
  std::ifstream input(path, std::ios::binary);
  return std::vector<std::uint8_t>(std::istreambuf_iterator<char>(input),
                                   std::istreambuf_iterator<char>());
}

void testGreenHill() {
  namespace fs = std::filesystem;
  const fs::path path = fs::path(AKSEQ_SONIC_DIR) / "s1" / "02 Green Hill Zone.vgz";
  if (!fs::exists(path)) {
    std::cout << "SKIP (Green Hill fixture absent)\n";
    return;
  }
  akseq::codec::genesis::GenesisImportOptions options;
  options.maxSeconds = 4.0;
  akseq::codec::genesis::GenesisImportReport report;
  auto imported = akseq::codec::genesis::importGenesisVgm(readBytes(path), options, &report);
  check(imported.ok(), "Green Hill imports: " + imported.error.detail);
  if (!imported.ok()) return;
  std::cout << "Green Hill: fmTracks=" << report.fmTracks << " psgTracks=" << report.psgTracks
            << " fmPatches=" << report.fmPatches << " notes=" << report.notes
            << " tracks=" << imported.value.sequence.tracks.size() << " loop=" << report.looped
            << " loopTicks=" << report.loopStartTick << ".." << report.loopEndTick << "\n";
  check(report.fmTracks > 0 && report.fmPatches > 0, "Green Hill has FM voices");
  check(report.notes > 50, "Green Hill decoded a useful number of notes");
  check(imported.value.bank.genesisPatches.size() == imported.value.bank.articulations.size(),
        "Every bank articulation has Genesis voice metadata");
  check(!imported.value.instrumentModel.instruments.empty() &&
            imported.value.instrumentModel.instruments.front().hasFm,
        "The FM instrument model carries a patch");

  akseq::hub::DocumentProjectionOptions projectionOptions;
  projectionOptions.sourceDriver = "genesis";
  const auto projected = akseq::hub::projectDocument(imported.value.sequence, &imported.value.bank, projectionOptions);
  check(projected.projected, "Green Hill projects to the hub: " + projected.reason);
  if (!projected.projected) return;
  std::size_t noteCount = 0;
  for (const auto& track : projected.score.tracks) noteCount += track.notes.size();
  check(noteCount > 20, "the hub projection retains notes");

  const akseq::play::HubSchedule plan = akseq::play::scheduleFromHub(projected.score);
  akseq::play::GenesisRendererConfig config;
  config.sampleRate = 48000;
  config.oversample = 2;
  config.targetDriver = "genesis";
  akseq::play::GenesisRenderer renderer(config, imported.value.bank);
  std::string error;
  check(renderer.configureFromPlan(plan, &error), "Genesis renderer configures: " + error);
  check(renderer.voiceCapacity() == 10, "Genesis VU exposes six FM + four PSG cells");
  check(renderer.plannedNotes() == planNoteCount(plan), "renderer sees every plan note");
  constexpr std::size_t kFrames = 48000;
  std::vector<float> left(kFrames, 0.0f);
  std::vector<float> right(kFrames, 0.0f);
  for (std::size_t at = 0; at < kFrames; at += 1024) {
    const std::size_t n = std::min<std::size_t>(1024, kFrames - at);
    renderer.render(left.data() + at, right.data() + at, n);
  }
  double energy = 0.0;
  double peak = 0.0;
  bool finite = true;
  for (std::size_t i = 0; i < kFrames; ++i) {
    finite = finite && std::isfinite(left[i]) && std::isfinite(right[i]);
    energy += static_cast<double>(left[i]) * left[i] + static_cast<double>(right[i]) * right[i];
    peak = std::max(peak, std::max(std::abs(static_cast<double>(left[i])),
                                   std::abs(static_cast<double>(right[i]))));
  }
  const double rms = std::sqrt(energy / (2.0 * kFrames));
  std::cout << "Green Hill render: rms=" << rms << " peak=" << peak << " active="
            << renderer.soundingVoiceCount() << " status.started=" << renderer.status().notesStarted
            << " status.ended=" << renderer.status().notesEnded << "\n";
  check(finite, "Genesis render stays finite");
  check(rms > 1.0e-4, "Genesis render is not silent");
  check(peak <= 1.0, "Genesis render stays inside full scale");
  std::size_t active = 0;
  for (std::size_t v = 0; v < renderer.voiceCapacity(); ++v) {
    if (renderer.voiceView(v).active) ++active;
  }
  check(active > 0, "at least one exposed Genesis VU cell is active");
}

std::size_t planNoteCount(const akseq::play::HubSchedule& plan) {
  std::size_t count = 0;
  for (const auto& track : plan.tracks) count += track.notes.size();
  return count;
}

}  // namespace

int main() {
  testGreenHill();
  if (failures != 0) {
    std::cerr << failures << " genesis render check(s) failed\n";
    return 1;
  }
  std::cout << "genesis_render: all checks passed\n";
  return 0;
}
