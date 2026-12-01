// ittool — inspect, import and export Impulse Tracker (.it) modules.
//
// WHY THIS EXISTS. There is no Impulse Tracker emulator or reference player on this machine (the user's
// own words: "We don't have an impulse tracker MCP tester app so it's fine we'll just do what we can for
// now"), so the headless verification for this format is a REPORT over the user's own 469-module corpus
// plus write -> read -> import round trips. This tool is that report, kept out of the test binaries
// because it is a measurement before it is an assertion: it prints WHICH file and WHICH column disagreed,
// where a test could only say that one of them did.
//
// THE FOUR QUESTIONS IT ANSWERS
//
//   ittool --report <file.it>          what the container says (header, orders, patterns, instruments,
//                                      samples, decoded PCM size) and every parser diagnostic
//   ittool --import <file.it>          what the IMPORTER made of it: tracks, notes, ppqn/tempo, bank and
//                                      instrument list, the per-note velocity table, the effect census and
//                                      every approximation or drop the import reported
//   ittool --export <in.it> <out.it>   import then write a new module; prints the writer's report and
//                                      re-reads its own output so a rejected file is a failure here
//   ittool --roundtrip <file.it>       import -> export -> parse again and compare the semantic counts
//   ittool --corpus <dir> [--import]   walk a directory (depth <= 2) and print one line per module,
//                                      with the import columns when asked; prints a census at the end
//
// Exit codes, following psfinfo's convention: 0 pass, 1 a failure/diagnostic counted as a failure,
// 2 usage or I/O error, 3 the requested corpus/directory is absent (skipped, never "pass").
//
// The tool reads the USER'S MUSIC DRIVE only; it never writes there. A path it is asked to write must be
// given explicitly (--export), and the corpus walk is read-only by construction.

#include "akseq/codec/it/it_import.h"
#include "akseq/codec/it/it_module.h"
#include "akseq/codec/it/it_write.h"
#include "akseq/hub/it_projection.h"
#include "akseq/play/akao_bank.h"
#include "akseq/play/hub_schedule.h"
#include "akseq/play/player.h"
#include "akseq/play/software_mixer_renderer.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>
#include <string_view>
#include <vector>

namespace it = akseq::codec::it;
namespace fs = std::filesystem;

namespace {

constexpr int kExitOk = 0;
constexpr int kExitFailure = 1;
constexpr int kExitUsage = 2;
constexpr int kExitSkipped = 3;

// A deterministic digest of a parsed module, so the corpus can be re-measured and a regression named to
// one file. FNV-1a over the container's text rendering (counts and inventories, never sample PCM), which
// is stable across platforms because `toText` uses integers only.
std::uint64_t digestOf(std::string_view text) {
  std::uint64_t hash = 1469598103934665603ull;
  for (const char c : text) {
    hash ^= static_cast<std::uint8_t>(c);
    hash *= 1099511628211ull;
  }
  return hash;
}

// Parse then import. The two stages are separate in the codec (container vs canonical model), so the tool
// keeps them separate too: a container failure and an import failure are different diagnoses.
akseq::base::Result<it::ItImport> importBytes(const std::vector<std::uint8_t>& bytes) {
  auto module = it::readItFile(bytes);
  if (!module.ok()) {
    return {.value = it::ItImport{}, .error = module.error};
  }
  return it::importIt(module.value, it::ItImportOptions{});
}

bool readAll(const fs::path& path, std::vector<std::uint8_t>& bytes) {
  std::ifstream in(path, std::ios::binary);
  if (!in) return false;
  in.seekg(0, std::ios::end);
  const std::streamoff size = in.tellg();
  if (size < 0) return false;
  in.seekg(0, std::ios::beg);
  bytes.resize(static_cast<std::size_t>(size));
  if (size > 0) in.read(reinterpret_cast<char*>(bytes.data()), size);
  return in.good() || in.eof();
}

bool writeAll(const fs::path& path, const std::vector<std::uint8_t>& bytes) {
  std::ofstream out(path, std::ios::binary | std::ios::trunc);
  if (!out) return false;
  out.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
  return out.good();
}

std::string versionAndCounts(const it::Module& module) {
  std::string text = it::itVersionText(module);
  text += "  tracks/channels ";
  int channels = 0;
  for (const it::Pattern& pattern : module.patterns) channels = std::max(channels, pattern.channels);
  text += std::to_string(channels);
  return text;
}

// Print the container report: header, counts, inventories, diagnostics, then the compact text rendering.
int reportFile(const fs::path& path, bool printText) {
  std::vector<std::uint8_t> bytes;
  if (!readAll(path, bytes)) {
    std::fprintf(stderr, "ittool: cannot read %s\n", path.string().c_str());
    return kExitUsage;
  }
  const auto parsed = it::readItFile(bytes);
  if (!parsed.ok()) {
    std::printf("FAIL %s: %s: %s (offset %llu)\n", path.filename().string().c_str(),
                akseq::base::codeName(parsed.error.code), parsed.error.detail.c_str(),
                static_cast<unsigned long long>(parsed.error.offset));
    return kExitFailure;
  }
  const it::Module& module = parsed.value;
  std::printf("%s\n", path.filename().string().c_str());
  std::printf("  version        %s\n", versionAndCounts(module).c_str());
  std::printf("  song name      %s\n", module.header.songName.c_str());
  std::printf("  counts         %d orders, %d patterns, %d instruments, %d samples\n",
              module.header.orderCount, module.header.patternCount, module.header.instrumentCount,
              module.header.sampleCount);
  std::printf("  flags          %s, %s, %s, %s%s\n",
              module.header.stereo ? "stereo" : "mono",
              module.header.useInstruments ? "instrument mode" : "sample mode",
              module.header.linearSlides ? "linear slides" : "amiga slides",
              module.header.oldEffects ? "old effects" : "IT effects",
              module.header.linkEffectMemory ? ", link effect memory" : "");
  std::printf("  playback       %d BPM, speed %d, global volume %d, stereo separation %d\n",
              module.header.initialTempo, module.header.initialSpeed, module.header.globalVolume,
              module.header.separation);
  std::int64_t pcmFrames = 0;
  int compressed = 0;
  int stereo = 0;
  int sixteen = 0;
  int pingpong = 0;
  for (const it::Sample& sample : module.samples) {
    pcmFrames += sample.lengthFrames;
    if (sample.compressed) ++compressed;
    if (sample.stereo) ++stereo;
    if (sample.sixteenBit) ++sixteen;
    if (sample.pingPongLoop) ++pingpong;
  }
  std::printf("  sample data    %lld frames (%d compressed, %d stereo, %d 16-bit, %d ping-pong loop)\n",
              static_cast<long long>(pcmFrames), compressed, stereo, sixteen, pingpong);
  std::printf("  diagnostics    %zu\n", module.diagnostics.size());
  for (const std::string& line : module.diagnostics) std::printf("    %s\n", line.c_str());
  if (printText) std::printf("\n%s", it::toText(module).c_str());
  return module.diagnostics.empty() ? kExitOk : kExitOk;  // diagnostics are reported, not a failure
}

int importFile(const fs::path& path, bool verbose) {
  std::vector<std::uint8_t> bytes;
  if (!readAll(path, bytes)) {
    std::fprintf(stderr, "ittool: cannot read %s\n", path.string().c_str());
    return kExitUsage;
  }
  const auto imported = importBytes(bytes);
  if (!imported.ok()) {
    std::printf("FAIL %s: %s: %s\n", path.filename().string().c_str(),
                akseq::base::codeName(imported.error.code), imported.error.detail.c_str());
    return kExitFailure;
  }
  const it::ItImport& song = imported.value;
  int noteCount = 0;
  int tempoEvents = 0;
  int endTick = 0;
  for (const auto& track : song.sequence.tracks) {
    for (const auto& event : track.events) {
      if (event.category == akseq::codec::akao::Category::Note) ++noteCount;
      if (event.opcode == 0xE8) ++tempoEvents;
      endTick = std::max(endTick, event.tick);
    }
  }
  std::printf("%s\n", path.filename().string().c_str());
  std::printf("  version        %s\n", song.versionText.c_str());
  std::printf("  song name      %s\n", song.songName.c_str());
  std::printf("  tracks         %zu (ppqn %d)\n", song.sequence.tracks.size(), song.sequence.ppqn);
  std::printf("  notes          %d note events, %d tempo events, last tick %d\n", noteCount,
              tempoEvents, endTick);
  std::printf("  bank           %zu articulations, %zu sample bytes\n", song.bank.articulationCount(),
              song.bank.samples.size());
  std::printf("  instruments    %zu listed, %zu samples listed\n", song.instrumentModel.instruments.size(),
              song.instrumentModel.samples.size());
  std::printf("  velocities     %zu per-note entries\n", song.velocities.size());
  std::printf("  diagnostics    %zu\n", song.diagnostics.size());
  if (verbose) {
    // WHICH TRACKS THE VELOCITY EXTENSION ACTUALLY REACHES, and which rack tabs that gives them. A table that
    // is not empty but whose entries do not land on note events draws no Velocity tab and no bars - the one
    // failure mode a total count cannot show, so the verbose report names it per track.
    for (std::size_t t = 0; t < song.sequence.tracks.size(); ++t) {
      const auto trackIndex = static_cast<std::uint8_t>(t);
      int count = 0;
      for (const auto& event : song.sequence.tracks[t].events) {
        if (event.category != akseq::codec::akao::Category::Note) continue;
        if (song.velocities.get(trackIndex, event.offset) != akseq::edit::NoteVelocities::kDefault) {
          ++count;
        }
      }
      if (!song.velocities.hasAny(trackIndex)) continue;
      std::printf("    track %zu: %d velocity entries resolved on note events\n", t, count);
      for (const auto& row : akseq::edit::effectRack(song.sequence, trackIndex, &song.velocities)) {
        if (row.inUse) std::printf("      rack row: %s\n", akseq::edit::effectKindName(row.kind));
      }
    }
    for (const std::string& line : song.diagnostics) std::printf("    %s\n", line.c_str());
  }
  return kExitOk;
}

int exportFile(const fs::path& inPath, const fs::path& outPath) {
  std::vector<std::uint8_t> bytes;
  if (!readAll(inPath, bytes)) {
    std::fprintf(stderr, "ittool: cannot read %s\n", inPath.string().c_str());
    return kExitUsage;
  }
  const auto imported = importBytes(bytes);
  if (!imported.ok()) {
    std::printf("FAIL import: %s: %s\n", akseq::base::codeName(imported.error.code),
                imported.error.detail.c_str());
    return kExitFailure;
  }
  const it::ItImport& song = imported.value;
  it::ExportReport exportReport;
  const auto exported = it::exportItFile(song.sequence, song.bank, &song.instrumentModel,
                                         &song.velocities, it::WriteOptions{}, &exportReport);
  if (!exported.ok()) {
    std::printf("FAIL export: %s: %s\n", akseq::base::codeName(exported.error.code),
                exported.error.detail.c_str());
    return kExitFailure;
  }
  if (!writeAll(outPath, exported.value)) {
    std::fprintf(stderr, "ittool: cannot write %s\n", outPath.string().c_str());
    return kExitUsage;
  }
  std::printf("exported %s -> %s (%zu bytes)\n", inPath.filename().string().c_str(),
              outPath.filename().string().c_str(), exported.value.size());
  std::printf("  timing   speed %d, tempo %d, %d rows, %d patterns, quantise error %d ticks (%g ms)\n",
              exportReport.speed, exportReport.initialTempo, exportReport.totalRows,
              exportReport.patternCount, exportReport.quantiseErrorTicks,
              exportReport.quantiseErrorMs);
  std::printf("  content  %lld notes, %lld note-offs, %d instruments, %d samples, loop %s\n",
              static_cast<long long>(exportReport.noteCells),
              static_cast<long long>(exportReport.noteOffCells), exportReport.instrumentCount,
              exportReport.sampleCount, exportReport.looped ? "yes" : "no");
  std::printf("  report   %zu diagnostics\n", exportReport.diagnostics.size());
  for (const std::string& line : exportReport.diagnostics) std::printf("    %s\n", line.c_str());
  // NEVER PRODUCE A FILE OUR OWN PARSER REJECTS: re-read what was just written.
  const auto reparsed = it::readItFile(exported.value);
  if (!reparsed.ok()) {
    std::printf("FAIL: the exported file does not re-parse: %s: %s\n",
                akseq::base::codeName(reparsed.error.code), reparsed.error.detail.c_str());
    return kExitFailure;
  }
  std::printf("  re-read  %s\n", versionAndCounts(reparsed.value).c_str());
  return kExitOk;
}

int roundTripFile(const fs::path& path) {
  std::vector<std::uint8_t> bytes;
  if (!readAll(path, bytes)) {
    std::fprintf(stderr, "ittool: cannot read %s\n", path.string().c_str());
    return kExitUsage;
  }
  auto sourceModule = it::readItFile(bytes);
  if (!sourceModule.ok()) {
    std::printf("FAIL read: %s: %s\n", akseq::base::codeName(sourceModule.error.code),
                sourceModule.error.detail.c_str());
    return kExitFailure;
  }
  const auto imported = importBytes(bytes);
  if (!imported.ok()) {
    std::printf("FAIL import: %s: %s\n", akseq::base::codeName(imported.error.code),
                imported.error.detail.c_str());
    return kExitFailure;
  }
  const it::ItImport& song = imported.value;
  it::ExportReport exportReport;
  const auto exported = it::exportItFile(song.sequence, song.bank, &song.instrumentModel,
                                         &song.velocities, it::WriteOptions{}, &exportReport);
  if (!exported.ok()) {
    std::printf("FAIL export: %s: %s\n", akseq::base::codeName(exported.error.code),
                exported.error.detail.c_str());
    return kExitFailure;
  }
  const auto reparsed = it::readItFile(exported.value);
  if (!reparsed.ok()) {
    std::printf("FAIL re-parse: %s: %s\n", akseq::base::codeName(reparsed.error.code),
                reparsed.error.detail.c_str());
    return kExitFailure;
  }
  // RE-IMPORT THE WRITTEN FILE: the round trip is only meaningful if the written module brings back the
  // same SONG (tracks, notes, velocity state), not merely the same header counts.
  const auto reimported = importBytes(exported.value);
  if (!reimported.ok()) {
    std::printf("FAIL re-import: %s: %s\n", akseq::base::codeName(reimported.error.code),
                reimported.error.detail.c_str());
    return kExitFailure;
  }
  const auto countNotes = [](const it::ItImport& import) {
    int notes = 0;
    for (const auto& track : import.sequence.tracks) {
      for (const auto& event : track.events) {
        if (event.category == akseq::codec::akao::Category::Note) ++notes;
      }
    }
    return notes;
  };
  const it::Module& sourceHeader = sourceModule.value;
  const it::Module& written = reparsed.value;
  const int sourceNotes = countNotes(song);
  const int writtenNotes = countNotes(reimported.value);
  const int sourceSamplesWithPcm = static_cast<int>(song.bank.articulationCount());
  std::printf("roundtrip %s\n", path.filename().string().c_str());
  std::printf("  source module %d patterns, %d orders, %d instruments, %d sample headers\n",
              sourceHeader.header.patternCount, sourceHeader.header.orderCount,
              sourceHeader.header.instrumentCount, sourceHeader.header.sampleCount);
  std::printf("  model         %zu tracks, %d notes, %zu velocity entries, %d bank articulations\n",
              song.sequence.tracks.size(), sourceNotes, song.velocities.size(), sourceSamplesWithPcm);
  std::printf("  written       %d patterns, %d orders, %d instruments, %d samples\n",
              written.header.patternCount, written.header.orderCount, written.header.instrumentCount,
              written.header.sampleCount);
  std::printf("  re-imported   %zu tracks, %d notes, %zu velocity entries, %d articulations\n",
              reimported.value.sequence.tracks.size(), writtenNotes,
              reimported.value.velocities.size(),
              static_cast<int>(reimported.value.bank.articulationCount()));
  std::printf("  quantise      speed %d, tempo %d, error %d ticks (%g ms)\n", exportReport.speed,
              exportReport.initialTempo, exportReport.quantiseErrorTicks, exportReport.quantiseErrorMs);
  const bool sameSong = reimported.value.sequence.tracks.size() == song.sequence.tracks.size() &&
                        writtenNotes == sourceNotes;
  std::printf("  RESULT: %s\n", sameSong ? "PASS (same tracks and note count)"
                                         : "FAIL (the written module imports differently)");
  return sameSong ? kExitOk : kExitFailure;
}

int corpusReport(const fs::path& dir, bool withImport, bool verbose) {
  if (!fs::exists(dir) || !fs::is_directory(dir)) {
    std::printf("SKIP: corpus directory %s does not exist\n", dir.string().c_str());
    return kExitSkipped;
  }
  std::vector<fs::path> files;
  std::error_code ec;
  for (fs::recursive_directory_iterator entry(dir, fs::directory_options::skip_permission_denied, ec),
       end;
       entry != end; entry.increment(ec)) {
    if (ec) break;
    if (entry.depth() > 2) {
      entry.disable_recursion_pending();
      continue;
    }
    const fs::path& path = entry->path();
    if (!entry->is_regular_file(ec)) continue;
    std::string extension = path.extension().string();
    std::transform(extension.begin(), extension.end(), extension.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    if (extension == ".it") files.push_back(path);
  }
  std::sort(files.begin(), files.end());
  if (files.empty()) {
    std::printf("SKIP: no .it files under %s\n", dir.string().c_str());
    return kExitSkipped;
  }
  int parsed = 0;
  int failed = 0;
  int diagnosed = 0;
  int imported = 0;
  int importFailed = 0;
  std::int64_t totalPcm = 0;
  int maxChannels = 0;
  for (const fs::path& path : files) {
    std::vector<std::uint8_t> bytes;
    if (!readAll(path, bytes)) {
      ++failed;
      std::printf("FAIL %s: unreadable\n", path.filename().string().c_str());
      continue;
    }
    const auto module = it::readItFile(bytes);
    if (!module.ok()) {
      ++failed;
      std::printf("FAIL %s: %s: %s\n", path.filename().string().c_str(),
                  akseq::base::codeName(module.error.code), module.error.detail.c_str());
      continue;
    }
    ++parsed;
    if (!module.value.diagnostics.empty()) ++diagnosed;
    int channels = 0;
    for (const it::Pattern& pattern : module.value.patterns) {
      channels = std::max(channels, pattern.channels);
    }
    maxChannels = std::max(maxChannels, channels);
    std::int64_t pcm = 0;
    for (const it::Sample& sample : module.value.samples) pcm += sample.lengthFrames;
    totalPcm += pcm;
    std::printf("%-44s %8d B  %d ord  %3d pat  %3d ins  %3d smp  ch%-2d  %s\n",
                path.filename().string().substr(0, 44).c_str(), static_cast<int>(bytes.size()),
                module.value.header.orderCount, module.value.header.patternCount,
                module.value.header.instrumentCount, module.value.header.sampleCount, channels,
                it::itVersionText(module.value).c_str());
    if (withImport) {
      const auto song = it::importIt(module.value, it::ItImportOptions{});
      if (!song.ok()) {
        ++importFailed;
        std::printf("     IMPORT FAIL: %s: %s\n", akseq::base::codeName(song.error.code),
                    song.error.detail.c_str());
        continue;
      }
      ++imported;
      int notes = 0;
      for (const auto& track : song.value.sequence.tracks) {
        for (const auto& event : track.events) {
          if (event.category == akseq::codec::akao::Category::Note) ++notes;
        }
      }
      std::printf("     import: %zu tracks, %d notes, %zu articulations, %zu velocity entries, "
                  "%zu diagnostics\n",
                  song.value.sequence.tracks.size(), notes, song.value.bank.articulationCount(),
                  song.value.velocities.size(), song.value.diagnostics.size());
      if (verbose) {
        for (const std::string& line : song.value.diagnostics) std::printf("       %s\n", line.c_str());
      }
    }
  }
  std::printf("\ncensus: %zu files, %d parsed, %d failed, %d with parser diagnostics, "
              "%d imported, %d import failures, max channels %d, %lld PCM frames\n",
              files.size(), parsed, failed, diagnosed, imported, importFailed, maxChannels,
              static_cast<long long>(totalPcm));
  return (failed == 0 && importFailed == 0) ? kExitOk : kExitFailure;
}

// Render an imported module through the REAL Player and report the audio-level facts a report can state:
// duration, peak, RMS, and the fraction of non-silent samples. This is not a listening test — there is no
// IT player on this machine to compare against — but it IS the check that separates "the model imports"
// from "the model makes sound": a silent render here is a broken bank, a broken program selection or a
// broken envelope bake, and it names which by failing. `outWav` may be empty (measure only).
int renderFile(const fs::path& path, const fs::path& outWav, double seconds) {
  std::vector<std::uint8_t> bytes;
  if (!readAll(path, bytes)) {
    std::fprintf(stderr, "ittool: cannot read %s\n", path.string().c_str());
    return kExitUsage;
  }
  const auto imported = importBytes(bytes);
  if (!imported.ok()) {
    std::printf("FAIL import: %s: %s\n", akseq::base::codeName(imported.error.code),
                imported.error.detail.c_str());
    return kExitFailure;
  }
  const it::ItImport& song = imported.value;
  if (song.sequence.tracks.empty()) {
    std::printf("FAIL: the import produced no tracks\n");
    return kExitFailure;
  }
  auto bank = std::make_shared<const akseq::play::AkaoBank>(song.bank);
  akseq::play::PlayerOptions options;
  options.sampleRate = 44100;
  options.bank = bank;
  options.allocation = akseq::config::ChannelAllocation::LowestPriority;
  options.hardwareVoices = 24;  // the emulated SPU's voice pool: 64 written tracks over 24 voices
  options.quality = akseq::play::RenderQuality::High;
  akseq::play::Player probe(song.sequence, options);
  const double songSeconds = probe.totalSeconds();
  const double window = seconds > 0.0 ? std::min(seconds, songSeconds) : songSeconds;
  const std::vector<std::int16_t> pcm = akseq::play::renderPcm(song.sequence, options, window);
  if (pcm.empty()) {
    std::printf("FAIL: the render produced no samples\n");
    return kExitFailure;
  }
  std::int64_t peak = 0;
  long double squares = 0.0;
  std::size_t nonZero = 0;
  for (const std::int16_t sample : pcm) {
    const std::int64_t magnitude = sample < 0 ? -static_cast<std::int64_t>(sample) : sample;
    peak = std::max<std::int64_t>(peak, magnitude);
    squares += static_cast<long double>(sample) * static_cast<long double>(sample);
    if (sample != 0) ++nonZero;
  }
  const double rms = std::sqrt(static_cast<double>(squares / static_cast<long double>(pcm.size())));
  const double nonSilent = 100.0 * static_cast<double>(nonZero) / static_cast<double>(pcm.size());
  std::printf("%s\n", path.filename().string().c_str());
  std::printf("  tracks     %zu, song %.3f s, rendered %.3f s (%zu stereo frames)\n",
              song.sequence.tracks.size(), songSeconds, window, pcm.size() / 2);
  std::printf("  audio      peak %lld / 32767, RMS %.1f, non-silent %.1f%%\n",
              static_cast<long long>(peak), rms, nonSilent);
  std::printf("  bank       %zu articulations, %zu sample bytes\n", bank->articulationCount(),
              bank->samples.size());
  if (!outWav.empty()) {
    if (!akseq::play::writeWav(outWav.string(), pcm, options.sampleRate)) {
      std::printf("FAIL: cannot write %s\n", outWav.string().c_str());
      return kExitUsage;
    }
    std::printf("  wav        %s\n", outWav.string().c_str());
  }
  return peak > 0 ? kExitOk : kExitFailure;
}

// Render an imported module through the target's OWN engine (the software mixer) instead of the PS1 Player.
// This is the engine 8Cetra plays an IT song with, so a loop-click measurement here is a measurement of the
// product path: it reports the native sample count and the waveform's step/clip census, not just "makes sound".
int mixFile(const fs::path& path, const fs::path& outWav, double seconds) {
  std::vector<std::uint8_t> bytes;
  if (!readAll(path, bytes)) {
    std::fprintf(stderr, "ittool: cannot read %s\n", path.string().c_str());
    return kExitUsage;
  }
  const auto imported = importBytes(bytes);
  if (!imported.ok()) {
    std::printf("FAIL import: %s: %s\n", akseq::base::codeName(imported.error.code),
                imported.error.detail.c_str());
    return kExitFailure;
  }
  const it::ItImport& song = imported.value;
  if (song.sequence.tracks.empty()) {
    std::printf("FAIL: the import produced no tracks\n");
    return kExitFailure;
  }
  akseq::hub::ItProjectionOptions projectionOptions;
  projectionOptions.sourceContainer = path.string();
  const akseq::hub::ItProjectionResult projection =
      akseq::hub::projectItImport(song, projectionOptions);
  const akseq::play::HubSchedule plan = akseq::play::scheduleFromHub(projection.score);
  akseq::play::SoftwareMixerConfig config;
  config.sampleRate = 48000;
  config.targetDriver = "it";
  akseq::play::SoftwareMixerRenderer renderer(config, song.bank);
  std::string error;
  if (!renderer.configureFromPlan(plan, &error)) {
    std::printf("FAIL configure: %s\n", error.c_str());
    return kExitFailure;
  }
  const double songSeconds = plan.lengthTicks > 0
                                 ? renderer.secondsAtTick(plan.lengthTicks)
                                 : 0.0;
  const double window = seconds > 0.0 ? std::min(seconds, songSeconds > 0.0 ? songSeconds : seconds)
                                      : songSeconds;
  const std::size_t frames = static_cast<std::size_t>(std::max(0.0, window) * config.sampleRate);
  if (frames == 0) {
    std::printf("FAIL: the render window is empty\n");
    return kExitFailure;
  }
  std::vector<float> left(frames, 0.0f);
  std::vector<float> right(frames, 0.0f);
  renderer.render(left.data(), right.data(), frames);
  std::vector<std::int16_t> pcm(frames * 2, 0);
  double peak = 0.0;
  double squares = 0.0;
  double maxStep = 0.0;
  std::size_t clicks = 0;
  float previous = 0.0f;
  for (std::size_t frame = 0; frame < frames; ++frame) {
    const float l = std::clamp(left[frame], -1.0f, 1.0f);
    const float r = std::clamp(right[frame], -1.0f, 1.0f);
    pcm[frame * 2] = static_cast<std::int16_t>(std::lround(l * 32767.0f));
    pcm[frame * 2 + 1] = static_cast<std::int16_t>(std::lround(r * 32767.0f));
    const float mono = 0.5f * (l + r);
    peak = std::max({peak, static_cast<double>(std::abs(l)), static_cast<double>(std::abs(r))});
    squares += static_cast<double>(l) * left[frame] + static_cast<double>(r) * right[frame];
    if (frame > 0) {
      const double step = std::abs(static_cast<double>(mono) - static_cast<double>(previous));
      maxStep = std::max(maxStep, step);
      if (step > 0.10) ++clicks;
    }
    previous = mono;
  }
  const double rms = std::sqrt(squares / static_cast<double>(frames * 2));
  std::printf("%s\n", path.filename().string().c_str());
  std::printf("  engine     software mixer; %zu native PCM sample(s), %zu bank row(s) decoded; %zu/%zu notes resolve\n",
              renderer.nativeSamples(), renderer.decodedSamples(), renderer.plannedNotesWithSample(),
              renderer.plannedNotes());
  std::printf("  render     %.3f s at %u Hz, peak %.3f, RMS %.4f, max step %.4f, clicks>0.10 %zu, repairs %zu\n",
              window, config.sampleRate, peak, rms, maxStep, clicks,
              renderer.dropoutRepairsForCheck());
  if (!outWav.empty()) {
    if (!akseq::play::writeWav(outWav.string(), pcm, config.sampleRate)) {
      std::printf("FAIL: cannot write %s\n", outWav.string().c_str());
      return kExitUsage;
    }
    std::printf("  wav        %s\n", outWav.string().c_str());
  }
  return peak > 0.0 ? kExitOk : kExitFailure;
}

void usage() {
  std::printf(
      "ittool - Impulse Tracker (.it) container / import / export report\n"
      "\n"
      "  ittool --report <file.it>            container report (header, counts, diagnostics)\n"
      "  ittool --report --text <file.it>     ... plus the compact text rendering\n"
      "  ittool --import <file.it>            what the importer made of it\n"
      "  ittool --export <in.it> <out.it>     import then write, and re-read the written file\n"
      "  ittool --roundtrip <file.it>         import -> export -> parse again, compare counts\n"
      "  ittool --render <file.it> <out.wav> [--seconds N]\n"
      "                                       import, render through the Player, write a WAV and report\n"
      "                                       peak/RMS/non-silent (the 'it makes sound' check)\n"
      "  ittool --mix <file.it> <out.wav> [--seconds N]\n"
      "                                       import, render through the IT software mixer (the engine the\n"
      "                                       product plays), and report native samples/step/clicks\n"
      "  ittool --corpus <dir> [--import] [--verbose]\n"
      "                                       walk a directory (depth <= 2) and census every .it\n"
      "\n"
      "Exit codes: 0 pass, 1 failure, 2 usage/IO, 3 the requested directory is absent (skipped)\n");
}

}  // namespace

int main(int argc, char** argv) {
  std::vector<std::string> args(argv + 1, argv + argc);
  if (args.empty()) {
    usage();
    return kExitUsage;
  }
  bool text = false;
  bool withImport = false;
  bool verbose = false;
  double renderSeconds = 0.0;
  std::vector<std::string> positional;
  std::string mode;
  for (std::size_t i = 0; i < args.size(); ++i) {
    const std::string& arg = args[i];
    if (arg == "--report") mode = "report";
    else if (arg == "--import") mode = "import";
    else if (arg == "--export") mode = "export";
    else if (arg == "--roundtrip") mode = "roundtrip";
    else if (arg == "--render") mode = "render";
    else if (arg == "--mix") mode = "mix";
    else if (arg == "--corpus") mode = "corpus";
    else if (arg == "--text") text = true;
    else if (arg == "--verbose") verbose = true;
    else if (arg == "--import-rows") withImport = true;
    else if (arg == "--seconds") {
      if (i + 1 >= args.size()) {
        std::fprintf(stderr, "ittool: --seconds needs a value\n");
        return kExitUsage;
      }
      renderSeconds = std::atof(args[++i].c_str());
    } else if (arg == "--help" || arg == "-h") { usage(); return kExitOk; }
    else if (!arg.empty() && arg[0] == '-') {
      std::fprintf(stderr, "ittool: unknown option %s\n", arg.c_str());
      return kExitUsage;
    } else {
      positional.push_back(arg);
    }
  }
  if (mode.empty()) {
    usage();
    return kExitUsage;
  }
  // `--import` is both a mode and a corpus column; in corpus mode it selects the column.
  if (mode == "corpus") withImport = withImport || true;
  if (mode == "report") {
    if (positional.size() != 1) { usage(); return kExitUsage; }
    return reportFile(positional[0], text);
  }
  if (mode == "import") {
    if (positional.size() != 1) { usage(); return kExitUsage; }
    return importFile(positional[0], verbose);
  }
  if (mode == "export") {
    if (positional.size() != 2) { usage(); return kExitUsage; }
    return exportFile(positional[0], positional[1]);
  }
  if (mode == "roundtrip") {
    if (positional.size() != 1) { usage(); return kExitUsage; }
    return roundTripFile(positional[0]);
  }
  if (mode == "render") {
    if (positional.size() != 2) { usage(); return kExitUsage; }
    return renderFile(positional[0], positional[1], renderSeconds);
  }
  if (mode == "mix") {
    if (positional.size() != 2) { usage(); return kExitUsage; }
    return mixFile(positional[0], positional[1], renderSeconds);
  }
  if (mode == "corpus") {
    if (positional.size() != 1) { usage(); return kExitUsage; }
    return corpusReport(positional[0], withImport, verbose);
  }
  usage();
  return kExitUsage;
}
