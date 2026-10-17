// THE VOLUME MACRO, MEASURED THROUGH THE EXPORT AND BACK.
//
// WHY THIS TEST EXISTS. The user's requirement for the FF1/2/3 import is stated in one sentence:
//
//   "if I play the game and the NSF version of the music, I expect the PSF output conversion in
//    FF7's driver to sound near identical as much as a sample-based NES music player/editor can
//    sound. We need to spend extra time and care on the volume macros!"
//
// A NES channel's whole expression is its macro: a 4-bit level per FRAME (16.67 ms), restarted at
// every note-on, with the note's own waveform at a fixed amplitude underneath. The import puts that
// curve into the AKAO stream as `0xA8 Expression` sets and `0xA9 ExpressionFade` ramps. Everything
// between the ROM and the exported PSF is therefore in the business of preserving ONE function of
// time - the level - and until now nothing measured that function end to end.
//
// WHAT THIS PINS, per track of three real songs:
//
//   * the level the export actually produces at every master tick, replayed from the ENCODED BYTES
//     through the driver's own `0xA9` semantics (a linear ramp from the level in force to the target
//     over the operand's length), compared with the model the import produced;
//   * the peak absolute error, the RMS error and the first tick over the hard bound, so a failure
//     names a place in the song rather than a number.
//
// The comparison is model-vs-export ON PURPOSE. The model is what the ROM decoder produced (and
// `nes_rom` pins the model against the ROM's own pattern tables), so an export that reproduces the
// model reproduces the ROM as far as anything downstream can tell; comparing the export against the
// ROM directly would not say WHICH side was wrong.
//
// THE IMAGES ARE FIXTURES (D9) AND ARE NOT COMMITTED. Without them the test SKIPS (exit 3, which
// `tests/CMakeLists.txt` registers as SKIP_RETURN_CODE), because a green run on a machine with no
// ROM would otherwise be evidence of nothing.

#include "akseq/codec/akao/akao_encode.h"
#include "akseq/codec/akao/akao_seq.h"
#include "akseq/codec/nes/nes_rom.h"

#include "akseq/base/debug_env.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

#ifndef AKSEQ_NES_DIR
#define AKSEQ_NES_DIR "FF123NES"
#endif

namespace {

namespace akao = akseq::codec::akao;

// WHERE THE IMAGES LIVE. `AKSEQ_NES_DIR` is compiled in from the source tree (tests/CMakeLists.txt), so
// the test finds them whether it is run from the repository root or from `build-ui` by ctest.
std::string nesImage(const char* name) {
  return std::string(AKSEQ_NES_DIR) + "/" + name;
}

using akao::Event;
using akao::Sequence;
using akao::Track;

int g_checks = 0;
int g_failures = 0;

void check(bool condition, const std::string& message) {
  ++g_checks;
  if (!condition) {
    ++g_failures;
    std::printf("  FAIL: %s\n", message.c_str());
  }
}

// THE DRIVER'S OWN LEVEL AT EVERY TICK, replayed from a track's expression writes.
//
// `0xA8 Expression` sets the level at its tick. `0xA9 ExpressionFade` ramps LINEARLY from the level
// in force at the event's tick to its target over its length operand (0 means 256), and every tick in
// between carries an interpolated value - that is the driver's contract, and `player.cpp` builds
// exactly these values as a run of instant cues while `akao_snes_v1.cpp` reads the same operand pair
// for the SNES target.
//
// A note-on does NOT reset the level: expression is a per-voice register that survives the note,
// which is why the import re-writes it at every note onset rather than relying on a default.
std::vector<int> trajectoryOf(const Track& track, std::int32_t ticks) {
  const std::size_t count = static_cast<std::size_t>(std::max<std::int32_t>(ticks, 0)) + 1;
  std::vector<int> level(count, 127);
  int current = 127;
  std::size_t filled = 0;  // the first tick not yet given a value
  for (const Event& event : track.events) {
    if (event.opcode != 0xA8 && event.opcode != 0xA9) continue;
    const std::size_t at = static_cast<std::size_t>(
        std::clamp<std::int32_t>(event.tick, 0, static_cast<std::int32_t>(count - 1)));
    // The stretch from the previous write to this one holds the level that was in force.
    for (std::size_t t = filled; t < at && t < count; ++t) level[t] = current;
    if (event.opcode == 0xA8) {
      current = std::clamp(event.operand, 0, 127);
      level[at] = current;
      filled = at + 1;
    } else {
      const int length = event.raw[0] == 0 ? 256 : static_cast<int>(event.raw[0]);
      const int target = std::clamp(static_cast<int>(event.raw[1] & 0x7F), 0, 127);
      const int start = current;
      const int span = std::max(length, 1);
      for (int step = 0; step <= length; ++step) {
        const std::size_t t = at + static_cast<std::size_t>(step);
        if (t >= count) break;
        level[t] = start + (target - start) * step / span;
      }
      current = target;
      filled = std::min(count, at + static_cast<std::size_t>(length) + 1);
    }
  }
  for (std::size_t t = filled; t < count; ++t) level[t] = current;
  return level;
}

struct TrackScore {
  double worst = 0.0;          // peak |model - export| over the whole track, in 0..127 units
  double rms = 0.0;
  std::int32_t worstAt = -1;
  std::int32_t firstBad = -1;  // the first tick above the bound
  /// How many ticks are above the bound. AKAO cannot write a control 1 or 2 ticks after a note's start
  /// (its note byte must hold a delta-table entry and the smallest is 3), so a level change there is moved
  /// by one tick and the old level holds for one tick. That is a TRANSIENT of the format, not a wrong
  /// curve: the measured error is bounded by how steep the envelope is over one tick (FF3 Battle 1:
  /// 10 units = 1.2 NES steps, on a single tick of a 6,144-tick track, rms 0.39). So the gate allows a
  /// handful of such ticks and still refuses a curve that is wrong for a whole run.
  int overBound = 0;
};

// A DIAGNOSTIC WINDOW, kept because the first measurement this test produced needed one: the model's
// and the export's expression writes around a tick, so a divergence can be SEEN. `before` is the model
// as the import left it, `after` the same model once the layout's re-grid has run, `exported` what the
// encoder wrote. Run with AKSEQ_NES_VOL_DEBUG=1.
void dumpWindow(const Track& before, const Track& after, const Track& exported, std::int32_t centre,
                std::int32_t radius) {
  const auto dump = [&](const char* who, const Track& track) {
    std::printf("      %s writes near tick %d:\n", who, static_cast<int>(centre));
    for (const Event& event : track.events) {
      if (event.opcode != 0xA8 && event.opcode != 0xA9) continue;
      if (event.tick < centre - radius || event.tick > centre + radius) continue;
      if (event.opcode == 0xA8) {
        std::printf("        tick %6d  0xA8 set %d\n", static_cast<int>(event.tick), event.operand);
      } else {
        std::printf("        tick %6d  0xA9 fade %d -> %d\n", static_cast<int>(event.tick),
                    static_cast<int>(event.raw[0]),
                    static_cast<int>(event.raw[1] & 0x7F));
      }
    }
  };
  dump("import ", before);
  dump("regrid ", after);
  dump("export ", exported);
  // A WIDE WINDOW, ALL WRITES, BOTH SIDES: the transformation the re-grid performs is only visible
  // with enough of the run on screen to see what became what.
  const std::int32_t wide = 140;
  std::printf("      wide window [%d, %d]:\n", static_cast<int>(centre - wide),
              static_cast<int>(centre + wide));
  for (const Event& event : before.events) {
    if (event.opcode != 0xA8 && event.opcode != 0xA9) continue;
    if (event.tick < centre - wide || event.tick > centre + wide) continue;
    std::printf("        import tick %6d  %s %d%s\n", static_cast<int>(event.tick),
                event.opcode == 0xA8 ? "set " : "fade",
                event.opcode == 0xA8 ? event.operand : static_cast<int>(event.raw[1] & 0x7F),
                event.opcode == 0xA9 ? ("  (len " + std::to_string(event.raw[0]) + ")").c_str() : "");
  }
  for (const Event& event : after.events) {
    if (event.opcode != 0xA8 && event.opcode != 0xA9) continue;
    if (event.tick < centre - wide || event.tick > centre + wide) continue;
    std::printf("        regrid tick %6d  %s %d%s\n", static_cast<int>(event.tick),
                event.opcode == 0xA8 ? "set " : "fade",
                event.opcode == 0xA8 ? event.operand : static_cast<int>(event.raw[1] & 0x7F),
                event.opcode == 0xA9 ? ("  (len " + std::to_string(event.raw[0]) + ")").c_str() : "");
  }
  // AND THE LEVELS EACH PRODUCES, tick by tick, because the writes alone cannot show a replay effect.
  const std::vector<int> beforeLevels = trajectoryOf(before, centre + radius);
  const std::vector<int> afterLevels = trajectoryOf(after, centre + radius);
  const std::vector<int> exportLevels = trajectoryOf(exported, centre + radius);
  std::printf("      levels:\n");
  for (std::int32_t t = std::max<std::int32_t>(0, centre - radius / 2); t <= centre + radius; ++t) {
    const std::size_t at = static_cast<std::size_t>(t);
    const int b = at < beforeLevels.size() ? beforeLevels[at] : -1;
    const int a = at < afterLevels.size() ? afterLevels[at] : -1;
    const int e = at < exportLevels.size() ? exportLevels[at] : -1;
    std::printf("        tick %6d  import %3d  regrid %3d  export %3d%s\n", static_cast<int>(t), b,
                a, e, b != e ? "   <<<" : "");
  }
}

TrackScore compare(const std::vector<int>& model, const std::vector<int>& exported, double bound) {
  TrackScore score;
  const std::size_t count = std::min(model.size(), exported.size());
  if (count == 0) return score;
  double sum = 0.0;
  for (std::size_t i = 0; i < count; ++i) {
    const double diff = std::fabs(static_cast<double>(model[i] - exported[i]));
    sum += diff * diff;
    if (diff > score.worst) {
      score.worst = diff;
      score.worstAt = static_cast<std::int32_t>(i);
    }
    if (diff > bound) {
      ++score.overBound;
      if (score.firstBad < 0) score.firstBad = static_cast<std::int32_t>(i);
    }
  }
  score.rms = std::sqrt(sum / static_cast<double>(count));
  return score;
}

bool readFile(const char* path, std::vector<std::uint8_t>& out) {
  std::ifstream file(path, std::ios::binary);
  if (!file) return false;
  out.assign(std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>());
  return !out.empty();
}

// ============================================================================
// THE ROUND TRIP AND ITS MEASUREMENT
// ============================================================================
void measureSong(const char* romPath, int song, const char* what) {
  std::vector<std::uint8_t> rom;
  if (!readFile(romPath, rom)) {
    std::printf("  (%s: image not present, skipped)\n", romPath);
    return;
  }
  std::printf(" %s (song %d)\n", what, song);
  const auto decoded = akseq::codec::nes::decodeNesRomSong(rom, song);
  if (!decoded.ok) {
    check(false, std::string(what) + ": the import decodes (" + decoded.error + ")");
    return;
  }
  check(true, std::string(what) + ": the import decodes");

  // THE MODEL THE IMPORT PRODUCES, exactly as `--export-psf` hands it to the encoder.
  Sequence model = decoded.sequence;
  const std::size_t trackCount = model.tracks.size();
  check(trackCount > 0, std::string(what) + ": the import produced at least one track");

  // Snapshot the model's trajectories BEFORE the layout/encode, because those mutate the copy.
  std::vector<std::vector<int>> modelLevels;
  modelLevels.reserve(trackCount);
  for (const Track& track : model.tracks) {
    modelLevels.push_back(trajectoryOf(track, track.endTick));
  }

  // THE MODEL AS THE IMPORT LEFT IT, kept so the diagnostic can show what the re-grid did to it.
  const Sequence beforeLayout = model;
  // THE EXPORT PATH: layout the image-less model, then encode it. `encode()` is the function the PSF
  // export calls, and the re-grid inside it is where any tick movement comes from.
  akao::layoutImageLessSequence(model);
  if (akseq::base::debugEnvSet("AKSEQ_NES_VOL_DEBUG")) {
    // DID THE LAYOUT ITSELF MOVE ANYTHING? A probe at the tick the comparison diverges on, before and
    // after, so "the model changed under us" cannot be mistaken for an encoder defect.
    for (std::size_t t = 0; t < model.tracks.size(); ++t) {
      const auto after = trajectoryOf(model.tracks[t], model.tracks[t].endTick);
      if (after.size() != modelLevels[t].size()) {
        std::printf("      layout probe: track %zu length %zu -> %zu\n", t + 1, modelLevels[t].size(),
                    after.size());
      }
      std::size_t differing = 0;
      for (std::size_t i = 0; i < std::min(after.size(), modelLevels[t].size()); ++i) {
        if (after[i] != modelLevels[t][i]) ++differing;
      }
      std::printf("      layout probe: track %zu differs at %zu tick(s) after layout\n", t + 1,
                  differing);
    }
  }
  akao::EncodeReport report;
  const auto bytes = akao::encode(model, &report);
  if (!bytes.ok()) {
    check(false, std::string(what) + ": the export encodes (" + bytes.error.detail + ")");
    return;
  }
  check(true, std::string(what) + ": the export encodes (" +
                  std::to_string(bytes.value.size()) + " bytes)");

  // AND BACK, through the same decoder every consumer uses.
  const auto exported = akao::decode(bytes.value, 0x800110C0);
  if (!exported.ok()) {
    check(false, std::string(what) + ": the exported bytes decode again (" +
                     exported.error.detail + ")");
    return;
  }
  check(exported.value.tracks.size() == trackCount,
        std::string(what) + ": the export keeps every track");

  // THE HARD BOUND. One 4-bit NES step is 8.5 of the driver's 127 units, so an 8-unit peak error is
  // "the curve survives to within one step" - the coarsest thing that is still the same music.
  constexpr double kPeakBound = 8.0;
  constexpr double kRmsBound = 3.0;
  std::size_t compared = 0;
  for (std::size_t t = 0; t < trackCount && t < exported.value.tracks.size(); ++t) {
    const std::int32_t ticks = model.tracks[t].endTick;
    if (ticks <= 0) continue;
    const std::vector<int> exportedLevels = trajectoryOf(exported.value.tracks[t], ticks);
    const TrackScore score = compare(modelLevels[t], exportedLevels, kPeakBound);
    ++compared;
    std::printf("    track %zu: %d ticks, peak error %3.0f at tick %d, rms %5.2f\n", t + 1,
                static_cast<int>(ticks), score.worst, score.worstAt, score.rms);
    if (akseq::base::debugEnvSet("AKSEQ_NES_VOL_DEBUG") && score.worstAt >= 0) {
      const std::size_t at = static_cast<std::size_t>(score.worstAt);
      std::printf("      compare: sizes %zu/%zu, at tick %d model %d export %d\n",
                  modelLevels[t].size(), exportedLevels.size(), score.worstAt,
                  at < modelLevels[t].size() ? modelLevels[t][at] : -1,
                  at < exportedLevels.size() ? exportedLevels[at] : -1);
      dumpWindow(beforeLayout.tracks[t], model.tracks[t], exported.value.tracks[t], score.worstAt,
                 24);
    }
    check(score.overBound <= 8,
          std::string(what) + ": track " + std::to_string(t + 1) +
              " is never more than one NES step off for a RUN of ticks (peak " +
              std::to_string(score.worst) + " at tick " + std::to_string(score.worstAt) + ", " +
              std::to_string(score.overBound) + " tick(s) above the bound)");
    check(score.rms <= kRmsBound,
          std::string(what) + ": track " + std::to_string(t + 1) +
              " keeps its level's RMS error small (" + std::to_string(score.rms) + ")");
  }
  check(compared > 0, std::string(what) + ": at least one track was measured");
}

// ============================================================================
// THE CORPUS SWEEP (`--sweep`): every song of all three games, worst error per song.
//
// The four checks above are the gate; this is the coverage measurement that says whether the fix
// generalised or only fixed the songs a test happens to name. It is an argument rather than part of the
// gate because 24+31+65 songs is a second of work, not a millisecond, and because a corpus whose worst
// member is known is more useful read than asserted.
// ============================================================================
struct SongScore {
  std::string game;
  int song = 0;
  double worst = 0.0;
  double rms = 0.0;
  int track = 0;
  int ticks = 0;
};

SongScore sweepSong(const char* romPath, const char* gameName, int song) {
  SongScore score;
  score.game = gameName;
  score.song = song;
  std::vector<std::uint8_t> rom;
  if (!readFile(romPath, rom)) return score;
  const auto decoded = akseq::codec::nes::decodeNesRomSong(rom, song);
  if (!decoded.ok) {
    if (akseq::base::debugEnvSet("AKSEQ_NES_VOL_DEBUG")) {
      std::printf("    %s song %d: IMPORT FAILED (%s)\n", gameName, song, decoded.error.c_str());
    }
    return score;
  }
  Sequence model = decoded.sequence;
  std::vector<std::vector<int>> modelLevels;
  for (const Track& track : model.tracks) modelLevels.push_back(trajectoryOf(track, track.endTick));
  akao::layoutImageLessSequence(model);
  akao::EncodeReport report;
  const auto bytes = akao::encode(model, &report);
  if (!bytes.ok()) {
    if (akseq::base::debugEnvSet("AKSEQ_NES_VOL_DEBUG")) {
      std::printf("    %s song %d: EXPORT ENCODE FAILED (%s)\n", gameName, song,
                  bytes.error.detail.c_str());
    }
    return score;
  }
  const auto exported = akao::decode(bytes.value, 0x800110C0);
  if (!exported.ok()) {
    if (akseq::base::debugEnvSet("AKSEQ_NES_VOL_DEBUG")) {
      std::printf("    %s song %d: EXPORT DECODE FAILED (%s)\n", gameName, song,
                  exported.error.detail.c_str());
    }
    return score;
  }
  for (std::size_t t = 0; t < model.tracks.size() && t < exported.value.tracks.size(); ++t) {
    const std::int32_t ticks = model.tracks[t].endTick;
    if (ticks <= 0) continue;
    // `ticks` IS SET FOR EVERY TRACK MEASURED, whatever its error: an earlier version set it only when a
    // track beat the running worst, so a song whose volume curve matched EXACTLY (error 0) fell out of
    // the corpus count - the figure went DOWN as the import got better, which is the measurement lying.
    if (score.ticks == 0) score.ticks = static_cast<int>(ticks);
    const TrackScore track = compare(modelLevels[t], trajectoryOf(exported.value.tracks[t], ticks), 1e9);
    if (track.worst >= score.worst) {
      score.worst = track.worst;
      score.rms = track.rms;
      score.track = static_cast<int>(t);
      score.ticks = static_cast<int>(ticks);
    }
  }
  return score;
}

int runSweep(const char* ff1, const char* ff2, const char* ff3) {
  std::vector<SongScore> all;
  const auto add = [&](const char* path, const char* name, int from, int to, int* present) {
    std::vector<std::uint8_t> probe;
    if (!readFile(path, probe)) {
      std::printf("  (%s: image not present, skipped)\n", path);
      return;
    }
    ++*present;
    for (int song = from; song < to; ++song) all.push_back(sweepSong(path, name, song));
  };
  int present = 0;
  add(ff1, "FF1", 0, 24, &present);
  add(ff2, "FF2", 0, 31, &present);
  add(ff3, "FF3", 0, 65, &present);
  if (present == 0) {
    std::printf("  no image present: nothing to sweep\n");
    return 3;
  }
  std::sort(all.begin(), all.end(),
            [](const SongScore& a, const SongScore& b) { return a.worst > b.worst; });
  double sumWorst = 0.0;
  double sumRms = 0.0;
  std::size_t counted = 0;
  for (const SongScore& score : all) {
    if (score.ticks <= 0) continue;
    sumWorst += score.worst;
    sumRms += score.rms;
    ++counted;
  }
  std::printf("  corpus: %zu songs measured, mean peak %.2f, mean rms %.2f (of 127 units)\n", counted,
              counted ? sumWorst / static_cast<double>(counted) : 0.0,
              counted ? sumRms / static_cast<double>(counted) : 0.0);
  std::printf("  worst %zu songs:\n", std::min<std::size_t>(all.size(), 12));
  for (std::size_t i = 0; i < all.size() && i < 12; ++i) {
    const SongScore& score = all[i];
    if (score.ticks <= 0) continue;
    std::printf("    %s song %2d  track %d  peak %5.1f  rms %5.2f  (%d ticks)\n", score.game.c_str(),
                score.song, score.track + 1, score.worst, score.rms, score.ticks);
  }
  // THE WORST SONG, MEASURED IN FULL, so the sweep and the diagnostic agree about what went wrong.
  if (akseq::base::debugEnvSet("AKSEQ_NES_VOL_DEBUG")) {
    for (const SongScore& score : all) {
      if (score.ticks <= 0) continue;
      const char* path = score.game == "FF1" ? ff1 : score.game == "FF2" ? ff2 : ff3;
      std::printf("  worst song in detail:\n");
      measureSong(path, score.song, (score.game + " worst").c_str());
      break;
    }
  }
  return 0;
}

}  // namespace

int main(int argc, char** argv) {
  std::printf("nes_volume: the volume macro through the export and back\n");
  // The three images are fixtures (D9). If none is present, this test must SKIP rather than pass: a
  // green result with no ROM in sight would be evidence of nothing at all.
  const std::string ff1 = nesImage("Final Fantasy (USA).nes");
  const std::string ff2 = nesImage("Final Fantasy II (USA) (Proto).nes");
  const std::string ff3 = nesImage("Final Fantasy III (Japan).nes");
  std::vector<std::uint8_t> probe;
  const bool anyImage = readFile(ff1.c_str(), probe) || readFile(ff2.c_str(), probe) ||
                        readFile(ff3.c_str(), probe);
  if (!anyImage) {
    std::printf("  no FF1/2/3 image present under %s: SKIP\n", AKSEQ_NES_DIR);
    return 3;
  }

  if (argc > 1 && std::string(argv[1]) == "--sweep") {
    return runSweep(ff1.c_str(), ff2.c_str(), ff3.c_str());
  }

  // FF1 Ship: the song the user named, and the one whose channel 2 was reported broken.
  measureSong(ff1.c_str(), 4, "FF1 Ship");
  // FF1 Prelude: the slowest, most sustained square writing in the game - a held macro rather than a
  // decaying one, which is the other half of the curve's behaviour.
  measureSong(ff1.c_str(), 0, "FF1 Prelude");
  // FF2 Main Theme: its own envelope system on the same landing.
  measureSong(ff2.c_str(), 4, "FF2 Main Theme");
  // FF3 Battle 1: the noise and kick channels, and the driver's 41-volume envelope bank.
  measureSong(ff3.c_str(), 41, "FF3 Battle 1");
  // FF3 Lute of Noah: reported by the user as "especially bad". The slowest FF3 piece with the most
  // sustained square writing, which is where a stretched or truncated macro is most audible.
  measureSong(ff3.c_str(), 4, "FF3 Lute of Noah");

  std::printf("nes_volume: %d checks, %d failures\n", g_checks, g_failures);
  return g_failures == 0 ? 0 : 1;
}
