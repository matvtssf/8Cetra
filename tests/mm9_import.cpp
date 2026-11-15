// Akao Sequencer — Mega Man 9 (Wii JAudio2) integration test: decrypted ShowMiiWads folder -> BRSAR -> hub and
// the GC DSP engine. Synthetic half always runs; the fixture half is gated on AKSEQ_MM9_APP_DIR (exit 3 = SKIP).
#include "akseq/codec/wii/wii_import.h"
#include "akseq/play/gc_engine.h"
#include "akseq/edit/song_edit.h"
#include "akseq/play/hub_schedule.h"

#include <cstdio>
#include <cstdlib>
#include <string>

namespace {
int failures = 0;
void check(bool condition, const char* what) {
  std::printf("%s  %s\n", condition ? "PASS" : "FAIL", what);
  if (!condition) ++failures;
}
}  // namespace

int main() {
  // Always-on structural checks: the WJ2S envelope refuses a bad magic and a bad size.
  const std::vector<std::uint8_t> empty;
  check(!akseq::codec::wii::looksLikeWiiSet(empty), "an empty buffer is not a WJ2S set");
  const std::vector<std::uint8_t> bad = {'W', 'J', '2', 'S', 0, 0, 0, 1, 0, 0, 0, 8, 1, 2, 3, 4};
  auto parsed = akseq::codec::wii::parseWiiSet(bad);
  check(!parsed.ok(), "a truncated WJ2S BRSAR is refused");
  if (failures != 0) return 1;

  const char* folder = std::getenv("AKSEQ_MM9_APP_DIR");
  if (folder == nullptr || *folder == '\0') {
    std::printf("SKIP fixture section (set AKSEQ_MM9_APP_DIR to the extracted MM9 folder)\n");
    return 3;
  }
  std::string error;
  auto set = akseq::codec::wii::buildWiiSetFromExtractedFolder(folder, &error);
  check(set.ok(), "the decrypted .app folder builds a WJ2S set");
  if (!set.ok()) {
    std::printf("  %s\n", error.c_str());
    return 1;
  }
  auto brsar = akseq::codec::wii::parseWiiSet(set.value);
  check(brsar.ok(), "the WJ2S set carries a BRSAR");
  if (!brsar.ok()) return 1;
  auto sequences = akseq::codec::wii::listBrsarSequences(brsar.value);
  check(sequences.ok() && sequences.value.size() == 132, "the BRSAR lists 132 RSEQ documents");
  auto song = akseq::codec::wii::importBrsarSong(brsar.value, 0);
  check(song.ok(), "SEQ_STAGESELECT_S1 imports into the hub");
  if (!song.ok()) {
    std::printf("  %s\n", song.error.detail.c_str());
    return 1;
  }
  check(song.value.title == "SEQ_STAGESELECT_S1", "the selected sequence keeps its BRSAR name");
  check(song.value.noteCount == 117 && song.value.trackCount == 2,
        "the stage-select document has 117 notes over 2 tracks");
  check(song.value.score.samples.size() == 72, "the bank carries 72 source samples");
  check(song.value.nativeMaterial != nullptr && song.value.nativeMaterial->samples.size() == 72,
        "all 72 waves decode to PCM for the GC DSP engine");
  check(!song.value.sequence.tracks.empty(), "a display model is built");
  int ticksPerBeat = 0, meterNumerator = 0, meterDenominator = 0;
  check(akseq::edit::findTimeSignature(song.value.sequence, &ticksPerBeat, &meterNumerator,
                                       &meterDenominator) &&
            meterNumerator == 4 && meterDenominator == 4,
        "the display model declares the 4/4 meter");

  // A SECOND SONG: the boss sequence carries the pitch-bend and vibrato commands, so its effect rack must
  // expose both pages (the user's "there's no pitch bend tabs or vibrato being used").
  auto boss = akseq::codec::wii::importBrsarSong(brsar.value, 40);
  check(boss.ok(), "SEQ_BOSS_S1 imports into the hub");
  if (boss.ok()) {
    bool pitchTab = false;
    bool vibratoTab = false;
    for (const auto& row : akseq::edit::effectRack(boss.value.sequence, 0, &boss.value.velocities)) {
      if (!row.inUse) continue;
      pitchTab = pitchTab || row.kind == akseq::edit::EffectKind::PitchWheel;
      vibratoTab = vibratoTab || row.kind == akseq::edit::EffectKind::VibratoDepth;
    }
    check(pitchTab && vibratoTab, "the boss sequence exposes Pitch and Vibrato tabs");
  }
  auto schedule = akseq::play::scheduleFromHub(song.value.score);
  std::size_t scheduledNotes = 0;
  for (const auto& track : schedule.tracks) scheduledNotes += track.notes.size();
  check(schedule.tracks.size() == 2 && scheduledNotes == 117,
        "the hub schedule carries every note");
  akseq::play::GcDspEngineConfig config;
  config.sampleRate = 44100;
  config.maxVoices = 64;
  config.material = song.value.nativeMaterial;
  akseq::play::GcDspRenderer renderer(config);
  std::string engineError;
  check(renderer.configureFromPlan(schedule, &engineError), "the GC DSP engine configures the Wii plan");
  check(renderer.plannedNotes() == 117 && renderer.plannedNotesWithSample() == 117,
        "every Wii note resolves to a native sample");
  std::vector<float> left(176400, 0.0f), right(176400, 0.0f);
  renderer.render(left.data(), right.data(), left.size());
  double energy = 0.0;
  for (std::size_t i = 0; i < left.size(); ++i) energy += std::abs(left[i]) + std::abs(right[i]);
  check(energy > 1.0, "the GC DSP engine renders the Wii song audibly");
  return failures == 0 ? 0 : 1;
}
