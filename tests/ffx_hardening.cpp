//
// THE FFX P4/P5 HARDENING GATE (plan 122 section 122.4 P4/P5; docs/123 sections 123.6/123.8).
//
// THIS TEST IS NEW, so it PINS the P4 ff9 target rather than restoring anything: the FFX (Square PS2)
// decode is played on the PS2 profile (48 voices / 2 MB / 48 kHz), while the ff9 (AKAO VERSION_3_2)
// writer is a 24-voice PlayStation target. A 37-track FFX song therefore has to come down to 24 lanes
// and the export has to say, per song, what that cost. The numbers printed here are the documentation
// the Lead's plan 122 gets; nothing is invented -- every count comes from `ConsolidateReport`, the
// real `codec::ps2::importSquarePs2` bank, the registered `ff9` output driver, the container parser,
// the FF9 re-import, the Player's own `soundingVoices()` mask, or a `sizeof`/vector of the chip types.
//
// WHAT EACH CHECK WOULD DO IF THE FEATURE WERE ABSENT OR WRONG:
//   [1] Import: `importSquarePs2` on 105a/110/221/412 must return a model with the source lane count,
//       notes, and a non-empty WD bank. A decoder regression that desynchronises or produces an empty
//       bank fails here (and the ledger below then has no honest numbers to print).
//   [2] Downsize ledger: `consolidateTracks(sequence, 24)` must report `notesKept + notesDropped ==
//       noteEvents` and output <= 24 lanes. If the merge helper dropped notes without counting them,
//       or produced more lanes than the target, the ledger checks fail; the ledger line itself prints
//       source lanes, output lanes, notes kept/dropped/merged, ties/control events, and the bank's
//       bytes against the ff9 usable profile so a later reader sees exactly what the 37 -> 24 merge
//       cost for EACH song.
//   [3] Encode: the REAL registered `ff9` output driver must accept the consolidated model and
//       produce a TextImage tail (`encode().ok()`, form, `AKAO` at tail 0). A driver that refuses the
//       FFX bank, or a model/effect map that cannot write FFX-source events, fails here. This call is
//       the DRIVER directly, so it is deliberately untrimmed; the trim lives in the writer and is [5].
//   [4] Re-decode the DRIVER BYTES: the tail over a synthetic 0xF0000 driver prefix re-imports
//       through `importFf9` and yields <= 24 tracks with notes. This is what makes "the written output
//       represents 24 tracks" a measurement rather than a claim about the model we fed in.
//   [5] PSF1 container AND THE BANK FIT: `driver::writePsf` (the production write path the UI uses)
//       lays the tail over a real FF9 document's 0xF0000 prefix, and the resulting FILE parses as PSF1
//       (version 0x01, a PS-X EXE program), `parseExe` reads its text, and the text re-imports to <= 24
//       tracks. The file's own collection header must declare <= the plan's 448 KiB usable sample
//       profile -- the check that FAILS on the pre-fit path (measured then: 76/92 source banks were over
//       the 448 KiB profile, 24/92 over the SPU's full 512 KiB ARAM, max 980.4 KiB), and the fit ledger
//       lines must be in the export report. Without the trim, an over-profile song either writes a file
//       that cannot load in the target's ARAM or, for the largest banks, a PSF1 this project's own parser
//       refuses.
//   [6] THE THING THE USER SEES: a `play::Player` render of the CONSOLIDATED model is non-silent
//       (peak > 0, voices sound). A structurally perfect 24-track file that is silent fails.
//   [7] P5 performance: the PS2 profile (48 voices, 2 MB sample RAM, 48 kHz, SPU2 reverb,
//       polyphonicTracks, dynamic allocation) renders 105a Other World for 10 s and a synthetic
//       48-voice worst case for 10 s; wall clock gives the realtime factor and `soundingVoices()`
//       gives the peak voice usage. Print-only for the factor is not used: the plan's P5 bar is
//       "realtime", so the check asserts the render beat real time on this host (with a generous
//       margin, because the number is host-dependent).
//   [8] P5 memory: the imported bank's ARAM cost vs the 2 MB PS2 profile and vs the ff9 448 KiB usable
//       profile, the chip's 2 MB RAM vector, voice-state `sizeof`s and the 48-voice total, and the
//       SPU2 reverb's measured area-window span -- all read from the code/objects, never estimated.
//   [9a] The fit's own unit check, fixture-free: a hand-built MULTI-SECTION bank (the FF7 image's two
//       collections, whose bytes are known patterns) is fitted at two budgets -- the no-loss case keeps
//       each articulation's own section bytes and drops only the never-addressed rows; the lossy case
//       drops a used row, re-points its note through the fitted program map and says so in the ledger.
//   [9] P4 corpus: ALL 92 songs through `driver::writePsf`, asserting each written collection fits the
//       ff9 usable profile and the PSF1 re-reads (the budget assertion is the pre-fit failure: it
//       failed for 76/92 songs). Any song the fit cannot place in the profile must FAIL BY NAME from
//       writePsf and leave no file. Totals for the corpus (songs trimmed, arts dropped, notes
//       re-pointed, program numbers remapped) are printed as the P4 ledger, and 105a Other World must
//       still re-import to <= 24 tracks and render non-silent after the fit.
//
// WHAT THE MEASUREMENT DOES NOT COVER (stated in the output too): host x64, one machine, one build;
// "realtime" means "rendered faster than real time here", not a promise about other hardware. The
// FFX session's 48 kHz is the session rate the profile names; the SPU pitch law is 44100-referenced
// (see config/driver.h kPs2Profile), so this is a session-rate render, not a claim about a DAC.
//
// Fixture-gated on FFXPS2/ and exits 3 (CTest SKIP) without it, like ffx_import/ffx_export. The
// FF9PSF/ half of [5] needs a real FF9 document beside the fixtures; without FF9PSF that one half
// prints a named SKIP and [4] still proves the driver bytes re-decode.
//
#include "akseq/chip/spu2_reverb.h"
#include "akseq/chip/spu_voice.h"
#include "akseq/codec/akao/akao_ff9_import.h"
#include "akseq/codec/akao/akao_seq.h"
#include "akseq/codec/akao/akao_track_consolidate.h"
#include "akseq/codec/ps2/square_ps2_import.h"
#include "akseq/config/driver.h"
#include "akseq/driver/psf_writer.h"
#include "akseq/driver/registry.h"
#include "akseq/play/akao_bank.h"
#include "akseq/play/player.h"
#include "akseq/psf/psf_file.h"

#include <algorithm>
#include <array>
#include <bit>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <memory>
#include <span>
#include <string>
#include <vector>

#ifndef AKSEQ_FFXPS2_DIR
#error "AKSEQ_FFXPS2_DIR is not defined: build this test through CMake (tests/CMakeLists.txt)"
#endif

namespace fs = std::filesystem;
using namespace akseq;

namespace {

int g_passed = 0;
int g_failed = 0;

void check(bool condition, const std::string& what) {
  if (condition) {
    ++g_passed;
    std::printf("  PASS: %s\n", what.c_str());
  } else {
    ++g_failed;
    std::printf("  FAIL: %s\n", what.c_str());
  }
}

// The ff9/PS1 hardware ceiling the downsize is measured against: the driver's own catalogue row
// (`config::driverById("ff9")->budget.channels`) is asserted to be this, so the literal cannot drift
// silently away from the registry (plan 122 section 122.4 P4: "FFX -> ff9 downsizes 48 -> 24 voices").
constexpr int kFf9TrackCap = 24;
// The PS2 session profile's DAC rate (config/driver.h kPs2Profile). The mix stays at the session rate;
// see the header note on what this does and does not claim.
constexpr unsigned kSampleRate = 48000;
constexpr double kDenseRenderSeconds = 10.0;
constexpr double kSyntheticRenderSeconds = 10.0;
constexpr double kDownsizeRenderSeconds = 3.0;

// The corpus's densest/stress songs (docs/123 section 123.6): 105a is the 37-track maximum and the
// plan's densest case; 110/221/412 are the only three songs that key core-1 voices (so they are the
// cross-core downsize cases). The exact fixture names are the FFXPS2/ directory listing's.
struct SongRow {
  const char* label;
  const char* file;
  const char* tag;
};
constexpr SongRow kSongs[] = {
    {"105a Other World (Alternate 1)", "105a Other World (Alternate 1).minipsf2", "105a"},
    {"110 Victory!", "110 Victory!.minipsf2", "110"},
    {"221 Ride ze Shoopuf", "221 Ride ze Shoopuf.minipsf2", "221"},
    {"412 Darkness", "412 Darkness.minipsf2", "412"},
};

std::vector<std::uint8_t> readFile(const fs::path& path) {
  std::ifstream in(path, std::ios::binary);
  if (!in) return {};
  in.seekg(0, std::ios::end);
  const std::streamoff size = in.tellg();
  in.seekg(0, std::ios::beg);
  std::vector<std::uint8_t> bytes(static_cast<std::size_t>(std::max<std::streamoff>(size, 0)));
  in.read(reinterpret_cast<char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
  return bytes;
}

int countNotes(const codec::akao::Sequence& sequence) {
  int notes = 0;
  for (const auto& track : sequence.tracks) {
    for (const auto& event : track.events) {
      if (event.category == codec::akao::Category::Note) ++notes;
    }
  }
  return notes;
}

// Decode one FFX fixture into the model + its WD bank. `wdBytes` keeps the raw WD member so the
// memory section can quote the bank's own declared sample-section size (WD +0x04, docs/123 123.5)
// beside the copied bytes rather than inventing a figure.
bool loadSong(const fs::path& dir, const char* file, codec::psx::PsxImport& out,
              std::vector<std::uint8_t>& wdBytes, std::string& detail) {
  const auto parsed = psf::parseFile(dir / file);
  if (!parsed.ok()) {
    detail = parsed.error.detail;
    return false;
  }
  std::span<const std::uint8_t> bgm;
  std::span<const std::uint8_t> wd;
  for (const auto& [name, bytes] : parsed.value.psf2Files) {
    if (name.starts_with("music/") && name.ends_with(".bgm")) bgm = bytes;
    if (name.starts_with("wave/") && name.ends_with(".wd")) wd = bytes;
  }
  if (bgm.empty() || wd.empty()) {
    detail = "the minipsf2 carries no BGM/WD pair";
    return false;
  }
  wdBytes.assign(wd.begin(), wd.end());
  codec::psx::PsxImportOptions options;
  options.maxModelTracks = codec::akao::kMaxModelTracks;  // 64: keep every FFX part (max 37)
  auto imported = codec::ps2::importSquarePs2(bgm, wd, options);
  if (!imported.ok()) {
    detail = imported.error.detail;
    return false;
  }
  out = std::move(imported.value);
  return true;
}

std::uint32_t le32(std::span<const std::uint8_t> bytes, std::size_t at) {
  if (at + 4 > bytes.size()) return 0;
  return static_cast<std::uint32_t>(bytes[at]) |
         (static_cast<std::uint32_t>(bytes[at + 1]) << 8) |
         (static_cast<std::uint32_t>(bytes[at + 2]) << 16) |
         (static_cast<std::uint32_t>(bytes[at + 3]) << 24);
}

std::string kib(std::int64_t bytes) {
  char text[64];
  std::snprintf(text, sizeof(text), "%lld B = %.1f KiB", static_cast<long long>(bytes),
                static_cast<double>(bytes) / 1024.0);
  return text;
}

// READ THE SAMPLE-SECTION SIZE A WRITTEN FF9 PSF1 DECLARES, from the file's own bytes.
//
// The PSF1 program is a PS-X EXE image (0x800-byte header) whose text is the 0xF0000-byte driver prefix
// followed by the writer's V3 tail; the tail puts its sequence at 0 and its sample collection at 0x20000.
// The collection's u32 at +0x14 is the declared sample-section size (V3CollectionBlock, docs/72) --
// i.e. the ARAM the file itself says it needs. This is what makes "the written collection fits the ff9
// profile" a measurement of the FILE rather than a claim about the bank we handed the driver.
bool writtenCollectionSampleBytes(const std::vector<std::uint8_t>& program,
                                  std::uint32_t& sampleBytes) {
  constexpr std::size_t kCollectionInExe = 0x800u + 0xF0000u + 0x20000u;
  if (program.size() < kCollectionInExe + 0x20) return false;
  if (std::memcmp(program.data() + kCollectionInExe, "AKAO", 4) != 0) return false;
  sampleBytes = le32(std::span<const std::uint8_t>(program), kCollectionInExe + 0x14);
  return true;
}

// One timed render with the statistics the plan asks for: wall seconds, audio seconds, realtime
// factor, peak |sample| and the largest publish of `Player::soundingVoices()`.
struct RenderResult {
  std::size_t frames = 0;
  double wallSeconds = 0.0;
  int peak = 0;
  unsigned maxSounding = 0;
  std::uint32_t maxDrops = 0;
  std::uint64_t notesTriggered = 0;
};

RenderResult renderTimed(play::Player& player, unsigned sampleRate, double audioSeconds) {
  constexpr std::size_t kChunk = 512;  // the audio backend's chunk (like the other Player tests)
  RenderResult result;
  const std::size_t frames = static_cast<std::size_t>(audioSeconds * static_cast<double>(sampleRate));
  std::vector<std::int16_t> pcm(kChunk * 2, 0);
  const auto start = std::chrono::steady_clock::now();
  std::size_t done = 0;
  while (done < frames) {
    const std::size_t count = std::min<std::size_t>(kChunk, frames - done);
    player.render(pcm.data(), count);
    done += count;
    result.maxSounding =
        std::max(result.maxSounding,
                 static_cast<unsigned>(std::popcount(player.soundingVoices())));
    result.maxDrops = std::max(result.maxDrops, player.dynamicDrops());
    for (std::size_t i = 0; i < count * 2; ++i) {
      const int sample = pcm[i];
      result.peak = std::max(result.peak, sample < 0 ? -sample : sample);
    }
  }
  const auto end = std::chrono::steady_clock::now();
  result.notesTriggered = player.notesTriggered();
  result.frames = done;
  result.wallSeconds = std::chrono::duration<double>(end - start).count();
  return result;
}

double realtimeFactor(const RenderResult& result, unsigned sampleRate) {
  const double audioSeconds =
      static_cast<double>(result.frames) / static_cast<double>(sampleRate);
  return result.wallSeconds > 0.0 ? audioSeconds / result.wallSeconds : 0.0;
}

// A SYNTHETIC 48-VOICE WORST CASE: one long note per track, all at tick 0. The Player's dynamic
// allocator must hand every note its own voice in the 48-voice profile, so this is the chip at its
// voice ceiling with no arrangement to hide behind (the plan's "48 voices ... realtime" case).
codec::akao::Sequence makeSyntheticVoices(int tracks, int firstKey) {
  codec::akao::Sequence sequence;
  sequence.id = 999;
  sequence.ppqn = codec::akao::kPpqn;
  sequence.length = 4096;
  sequence.size = 4096 - 0x10;
  sequence.trackBits = tracks >= 64 ? ~std::uint64_t{0}
                                    : (std::uint64_t{1} << static_cast<unsigned>(tracks)) - 1u;
  for (int t = 0; t < tracks; ++t) {
    codec::akao::Track track;
    track.offset = static_cast<std::uint32_t>(t) * 0x40u;
    track.reachedEnd = true;
    codec::akao::Event note;
    note.opcode = 0x0B;  // a note byte; the model carries the pitch in `key`
    note.category = codec::akao::Category::Note;
    note.mnemonic = "Note";
    note.tick = 0;
    note.deltaTime = 2000;
    note.duration = 2000;  // 2000 ticks = ~20.8 s at the default 120 BPM / 48 PPQN
    note.key = firstKey + t;
    track.events.push_back(note);
    sequence.tracks.push_back(std::move(track));
  }
  sequence.noteCount = static_cast<std::size_t>(tracks);
  return sequence;
}

// ---------------------------------------------------------------------------------------------------
// [1]-[6] ONE SONG: decode -> 24-lane ledger -> the real ff9 driver -> PSF1 -> re-import -> render.
// ---------------------------------------------------------------------------------------------------
void downsizeSong(const fs::path& dir, const SongRow& row, const driver::OutputDriver* ff9,
                  const fs::path& ff9Template, const fs::path& outDir) {
  std::printf("-- %s (%s)\n", row.label, row.file);

  codec::psx::PsxImport song;
  std::vector<std::uint8_t> wdBytes;
  std::string detail;
  check(loadSong(dir, row.file, song, wdBytes, detail),
        std::string(row.file) + " imports through importSquarePs2" +
            (detail.empty() ? std::string() : " (" + detail + ")"));
  if (song.sequence.tracks.empty()) return;

  const int sourceTracks = static_cast<int>(song.sequence.tracks.size());
  const int sourceNotes = countNotes(song.sequence);
  const std::int64_t bankBytes = static_cast<std::int64_t>(song.bank.samples.size());
  const std::uint32_t wdDeclared = le32(wdBytes, 4);  // WD +0x04: sample-section size (docs/123 123.5)
  const auto* ff9Row = config::driverById("ff9");
  const std::int64_t ff9Aram =
      ff9Row != nullptr ? static_cast<std::int64_t>(ff9Row->budget.aramBytes) : 0;
  // The plan's usable sample profile for the ff9 target (plan 122 §122.2.8): 448 KiB of the SPU's
  // 512 KiB ARAM. The write path fits the bank to this; the direct driver encode below is deliberately
  // untrimmed (the fit is writePsf's job) and is checked in [5].
  const std::int64_t ff9Budget = static_cast<std::int64_t>(play::kFf9UsableSampleBudgetBytes);
  if (ff9Row != nullptr) {
    check(ff9Row->budget.channels == kFf9TrackCap,
          "the registry's ff9 row is the 24-voice ceiling this test downsizes to");
  }
  check(sourceNotes > 0, std::string(row.file) + " decodes notes (" + std::to_string(sourceNotes) + ")");
  check(!song.bank.samples.empty(), std::string(row.file) + " carries a WD sample bank");

  // ---- [2] THE DOWNSIZE AND ITS LEDGER -----------------------------------------------------------------
  codec::akao::ConsolidateReport report;
  const codec::akao::Sequence consolidated =
      codec::akao::consolidateTracks(song.sequence, kFf9TrackCap, &report);
  check(report.sourceTracks == sourceTracks, "the report names every source track (" +
                                                 std::to_string(report.sourceTracks) + ")");
  check(report.noteEvents == sourceNotes,
        "the report's note total is the model's note total (" + std::to_string(report.noteEvents) +
            " vs " + std::to_string(sourceNotes) + ")");
  check(report.notesKept + report.notesDropped == report.noteEvents,
        "every note is accounted for: kept " + std::to_string(report.notesKept) + " + dropped " +
            std::to_string(report.notesDropped) + " = " + std::to_string(report.noteEvents));
  check(report.outputTracks <= kFf9TrackCap,
        "the consolidated model has <= 24 lanes (" + std::to_string(report.outputTracks) + ")");
  check(report.outputTracks == std::min(sourceTracks, kFf9TrackCap),
        "the consolidated model keeps min(source, 24) lanes (" + std::to_string(report.outputTracks) +
            ")");
  check(consolidated.tracks.size() == static_cast<std::size_t>(report.outputTracks),
        "the returned model's lane count is the report's outputTracks");

  // "Merged" = a note that was KEPT by moving it onto another lane (a source track beyond the
  // destination window that kept at least one note). Destinations keep their own notes in place and
  // are not merges. Both numbers are the report's own per-source rows, not a second count.
  int mergedNotes = 0;
  int mergedSourceTracks = 0;
  for (const auto& perTrack : report.perSourceTrack) {
    if (perTrack.track >= kFf9TrackCap) {
      mergedNotes += perTrack.notesKept;
      if (perTrack.notesKept > 0) ++mergedSourceTracks;
    }
  }
  const double keptPercent = report.noteEvents > 0
                                 ? 100.0 * static_cast<double>(report.notesKept) /
                                       static_cast<double>(report.noteEvents)
                                 : 0.0;
  std::printf(
      "    ledger: %d source lane(s) -> %d written lane(s) (ff9 cap %d); notes %d kept / %d dropped "
      "(%.2f%% kept), %d note(s) merged from %d source lane(s); ties %d; control writes %d copied / "
      "%d dropped; program inserts %d\n",
      report.sourceTracks, report.outputTracks, kFf9TrackCap, report.notesKept, report.notesDropped,
      keptPercent, mergedNotes, mergedSourceTracks, report.tiesCopied, report.controlEventsCopied,
      report.controlEventsDropped, report.programChangesInserted);
  std::printf(
      "    bank  : %s copied (%u B declared WD sample section); ff9 usable profile %s (SPU ARAM "
      "%s)%s\n",
      kib(bankBytes).c_str(), static_cast<unsigned>(wdDeclared), kib(ff9Budget).c_str(),
      kib(ff9Aram).c_str(),
      bankBytes > ff9Budget ? " -- over the profile: the write path fits it (tested in [5])"
                            : " -- fits the profile");
  if (sourceTracks > kFf9TrackCap) {
    std::printf(
        "    cost  : the 37 -> 24 downsize drops %d of %d notes (%.2f%%), moving %d note(s) from %d "
        "source lane(s) onto shared lanes\n",
        report.notesDropped, report.noteEvents, 100.0 - keptPercent, mergedNotes, mergedSourceTracks);
  } else {
    std::printf(
        "    cost  : no lane merge was required (source already <= 24 lanes); the 24-voice pressure for "
        "this song is polyphony WITHIN lanes (docs/123 123.6)\n");
  }

  // ---- [3] THE REAL ff9 OUTPUT DRIVER (the same registry entry the UI's export resolves) ---------------
  const std::vector<std::uint8_t> driverBase(0xF0000, 0);  // fixture-free prefix: the caller validates the template
  driver::OutputRequest request;
  request.sequence = &consolidated;
  request.bank = &song.bank;
  request.driverBase = driverBase;
  request.sourceDriverId = "ffx";
  request.title = std::string("FFX downsize ") + row.label;
  check(ff9->canEncode(request), "the ff9 driver accepts the consolidated model + WD bank");
  const auto encoded = ff9->encode(request);
  check(encoded.ok(), std::string("ff9 encode succeeds") +
                          (encoded.ok() ? std::string() : " (" + encoded.error.detail + ")"));
  if (!encoded.ok()) return;

  check(encoded.value.form == driver::OutputForm::TextImage, "the ff9 output form is TextImage");
  check(encoded.value.bytes.size() > 0x20000,
        "the ff9 text tail holds a sequence block and a collection (" +
            std::to_string(encoded.value.bytes.size()) + " bytes)");
  check(encoded.value.bytes.size() >= 4 && std::memcmp(encoded.value.bytes.data(), "AKAO", 4) == 0,
        "the ff9 tail starts with an AKAO sequence block");
  // THE COLLECTION AT TAIL 0x20000 IS THE BANK THE FF9 TARGET SOUNDS. Its u32 at +0x14 is the
  // declared sample-section size (V3CollectionBlock), so this is the file's own statement of the
  // ARAM it needs -- not a number copied from the model we fed in.
  const bool tailHasCollection =
      encoded.value.bytes.size() >= 0x20000 + 0x20 &&
      std::memcmp(encoded.value.bytes.data() + 0x20000, "AKAO", 4) == 0;
  check(tailHasCollection, "the ff9 tail carries the bank collection at tail 0x20000");
  if (tailHasCollection) {
    const std::uint32_t writtenSampleBytes = le32(encoded.value.bytes, 0x20000 + 0x14);
    check(writtenSampleBytes == static_cast<std::uint32_t>(bankBytes),
          "the DIRECT driver encode carries every WD sample byte (" +
              std::to_string(writtenSampleBytes) + " vs " + std::to_string(bankBytes) +
              "); the trim belongs to writePsf and is checked in [5]");
    std::printf("    driver encode: %u sample byte(s) = %.2f%% of the ff9 usable profile (%s)\n",
                static_cast<unsigned>(writtenSampleBytes),
                100.0 * static_cast<double>(writtenSampleBytes) /
                    static_cast<double>(ff9Budget),
                kib(ff9Budget).c_str());
  }
  std::vector<std::string> tailReport;
  for (const std::string& line : encoded.value.report.diagnostics) {
    if (line.find("FF9 text tail") != std::string::npos ||
        line.find("sample byte") != std::string::npos) {
      tailReport.push_back(line);
    }
  }
  for (const std::string& line : tailReport) std::printf("    report: %s\n", line.c_str());

  // ---- [4] RE-DECODE THE DRIVER BYTES (the tail over the synthetic prefix) ----------------------------
  std::vector<std::uint8_t> tailImage = driverBase;
  tailImage.insert(tailImage.end(), encoded.value.bytes.begin(), encoded.value.bytes.end());
  const auto readBack = codec::akao::importFf9(tailImage, 0x80010000u);
  check(readBack.ok(), std::string("the ff9 driver bytes re-import through importFf9") +
                           (readBack.ok() ? std::string() : " (" + readBack.error.detail + ")"));
  if (readBack.ok()) {
    const int reImportNotes = countNotes(readBack.value.sequence);
    const int modelNotes = countNotes(consolidated);
    check(readBack.value.sequence.tracks.size() <= static_cast<std::size_t>(kFf9TrackCap),
          "the re-imported driver bytes are <= 24 tracks (got " +
              std::to_string(readBack.value.sequence.tracks.size()) + ")");
    check(reImportNotes >= modelNotes,
          "the re-imported driver bytes carry at least the model's notes (" +
              std::to_string(reImportNotes) + " >= " + std::to_string(modelNotes) +
              "; the FF9 reader unrolls the song's loops, so more is expected)");
    // The re-import count is the FF9 reader's execution-order walk (one intro + two counted passes),
    // not the written model's note count; both are printed so the multiplier is visible and labelled.
    std::printf(
        "    re-import: %zu track(s), %d note(s) (model %d; loop-unrolled), %zu art(s), %zu sample "
        "byte(s)\n",
        readBack.value.sequence.tracks.size(), reImportNotes, modelNotes,
        readBack.value.bank.articulations.size(), readBack.value.bank.samples.size());
  }

  // ---- [5] THE PSF1 CONTAINER, THROUGH THE PRODUCTION WRITE PATH --------------------------------------
  if (ff9Template.empty()) {
    std::printf("    SKIP: no FF9PSF/ document beside the FFX fixtures: the PSF1 container half is skipped\n");
  } else {
    driver::PsfWriteRequest write;
    write.driver = ff9;
    write.song = request;
    write.outputPath =
        outDir / (std::string("ffx_downsize_") + row.tag + ".psf");
    write.templatePath = ff9Template;
    write.tags["title"] = std::string("FFX downsize ") + row.label;
    const auto written = driver::writePsf(write);
    check(written.ok(), std::string("the ff9 writer writes a PSF1 through writePsf") +
                            (written.ok() ? std::string()
                                          : " (" + written.error.detail + ")"));
    if (written.ok()) {
      const std::vector<std::uint8_t> fileBytes = readFile(write.outputPath);
      check(!fileBytes.empty(), "the written PSF1 is non-empty (" +
                                    std::to_string(fileBytes.size()) + " bytes)");
      const auto parsedWritten = psf::parse(fileBytes);
      check(parsedWritten.ok(), std::string("the written file parses as a PSF container") +
                                    (parsedWritten.ok()
                                         ? std::string()
                                         : " (" + parsedWritten.error.detail + ")"));
      if (parsedWritten.ok()) {
        check(parsedWritten.value.header.version == psf::kPsf1Version && !parsedWritten.value.isPsf2,
              "the written output is PSF1 (version 0x01), not PSF2");
        check(parsedWritten.value.exe.size() >= 0x800u + 0xF0000u,
              "the written program carries the 0xF0000 driver prefix (" +
                  std::to_string(parsedWritten.value.exe.size()) + " bytes)");
        // ---- THE BANK THAT ACTUALLY WENT INTO THE FILE, read from the file itself -------------------
        std::uint32_t writtenSamples = 0;
        check(writtenCollectionSampleBytes(parsedWritten.value.exe, writtenSamples),
              "the written program carries the ff9 sample collection");
        check(writtenSamples <= static_cast<std::uint32_t>(play::kFf9UsableSampleBudgetBytes),
              "the written PSF1's collection fits the ff9 448 KiB usable profile (" +
                  std::to_string(writtenSamples) + " B)");
        if (bankBytes > static_cast<std::int64_t>(play::kFf9UsableSampleBudgetBytes)) {
          check(static_cast<std::int64_t>(writtenSamples) < bankBytes,
                "the write path trimmed the source WD bank to the ff9 profile (" +
                    std::to_string(writtenSamples) + " < " + std::to_string(bankBytes) + " B)");
        }
        // ---- THE FIT LEDGER IS PART OF THE EXPORT REPORT (plan 122 §122.4 P4's per-song ledgers) ----
        std::vector<std::string> fitLines;
        for (const std::string& line : written.value.report.diagnostics) {
          if (line.find("bank fit:") != std::string::npos) fitLines.push_back(line);
        }
        if (bankBytes > static_cast<std::int64_t>(play::kFf9UsableSampleBudgetBytes)) {
          check(!fitLines.empty(),
                "the write report carries the bank-fit ledger for an over-profile song");
          for (const std::string& line : fitLines) std::printf("    ledger: %s\n", line.c_str());
        }
        // THE PSF1 PROGRAM BOUND, MEASURED. This project's parser inflates with a cap of
        // kMaxProgramSize and fails only once the output has reached the cap BEFORE a 64 KiB chunk, so
        // it tolerates up to kMaxProgramSize + 65535 bytes. The bank fit keeps the ff9 program far below
        // this (the margin is printed), which is why the corpus exports re-read (test [9]).
        const std::size_t programBytes = parsedWritten.value.exe.size();
        constexpr std::size_t kInflateChunkTolerance = 64u * 1024u;
        const std::size_t toleratedCeiling =
            static_cast<std::size_t>(psf::kMaxProgramSize) + kInflateChunkTolerance - 1u;
        std::printf(
            "    program: %zu B (PSF1 kMaxProgramSize %u B; this parser's tolerated ceiling %zu B; "
            "margin %+lld B)\n",
            programBytes, static_cast<unsigned>(psf::kMaxProgramSize), toleratedCeiling,
            static_cast<long long>(toleratedCeiling) - static_cast<long long>(programBytes));
        const auto exe = psf::parseExe(parsedWritten.value.exe);
        check(exe.ok(), std::string("the written program is a PS-X EXE image") +
                            (exe.ok() ? std::string() : " (" + exe.error.detail + ")"));
        if (exe.ok()) {
          const auto finalBack = codec::akao::importFf9(exe.value.text, exe.value.textVma);
          check(finalBack.ok(),
                std::string("the written PSF1's text re-imports through importFf9") +
                    (finalBack.ok() ? std::string() : " (" + finalBack.error.detail + ")"));
          if (finalBack.ok()) {
            const auto writtenTracks = finalBack.value.sequence.tracks.size();
            check(writtenTracks <= static_cast<std::size_t>(kFf9TrackCap),
                  "the written PSF1 represents <= 24 tracks (got " +
                      std::to_string(writtenTracks) + ")");
            check(countNotes(finalBack.value.sequence) > 0,
                  "the written PSF1 re-imports with notes (" +
                      std::to_string(countNotes(finalBack.value.sequence)) + ")");
            std::printf(
                "    written: %s | file %zu B | collection %u sample B | re-import %zu track(s) / "
                "%d note(s) / %zu art(s) / %zu sample B\n",
                write.outputPath.filename().string().c_str(), fileBytes.size(),
                static_cast<unsigned>(writtenSamples), writtenTracks,
                countNotes(finalBack.value.sequence),
                finalBack.value.bank.articulations.size(), finalBack.value.bank.samples.size());
          }
        }
      }
    }
  }

  // ---- [6] THE THING THE USER SEES: THE CONSOLIDATED MODEL RENDERS NON-SILENT -------------------------
  play::PlayerOptions options;
  options.sampleRate = kSampleRate;
  options.allocation = config::ChannelAllocation::LowestPriority;  // ff9's policy
  options.hardwareVoices = static_cast<unsigned>(kFf9TrackCap);    // the ff9/PS1 voice ceiling
  options.polyphonicTracks = true;  // FFX lanes carry chords; the merge keeps them legal per lane
  options.bank = std::make_shared<const play::AkaoBank>(song.bank);
  options.loop = false;
  options.playbackSeconds = kDownsizeRenderSeconds;
  options.useSpu2Reverb = true;  // the PS2 session's reverb unit (routing only)
  play::Player player(consolidated, options);
  const RenderResult rendered = renderTimed(player, kSampleRate, kDownsizeRenderSeconds);
  std::printf(
      "    render : %.1f s at %u Hz, 24 voices -> peak |sample| %d, max soundingVoices %u, "
      "drop(s) %u\n",
      kDownsizeRenderSeconds, kSampleRate, rendered.peak, rendered.maxSounding,
      static_cast<unsigned>(rendered.maxDrops));
  check(rendered.peak > 0, "the consolidated model renders non-silent (peak |sample| > 0)");
  check(rendered.maxSounding > 0, "the consolidated model sounds at least one voice");
  check(rendered.maxSounding <= static_cast<unsigned>(kFf9TrackCap),
        "the consolidated render never sounds more than the 24-voice ff9 ceiling (got " +
            std::to_string(rendered.maxSounding) + ")");
}

// ---------------------------------------------------------------------------------------------------
// [7] P5 PERFORMANCE: the PS2 profile on the densest song, and the synthetic 48-voice worst case.
// ---------------------------------------------------------------------------------------------------
void performanceSuite(const fs::path& dir) {
  std::printf("== P5 performance (plan 122 section 122.4 P5: 48 voices / 2 MB / 48 kHz realtime)\n");
  codec::psx::PsxImport dense;
  std::vector<std::uint8_t> wdBytes;
  std::string detail;
  check(loadSong(dir, kSongs[0].file, dense, wdBytes, detail),
        std::string("the densest song (") + kSongs[0].file + ") re-imports for the perf measurement" +
            (detail.empty() ? std::string() : " (" + detail + ")"));
  if (dense.sequence.tracks.empty()) return;

  // THE PS2 SESSION PROFILE, read from the registry table rather than hardcoded here.
  const auto& profile = config::kPs2Profile;
  check(profile.voices == 48 && profile.cores == 2 && profile.aramBytes == 2u * 1024u * 1024u,
        "the PS2 profile is 48 voices / 2 cores / 2 MB");
  check(profile.dacRate == 48000, "the PS2 profile names the 48 kHz session rate");

  auto makeOptions = [&]() {
    play::PlayerOptions options;
    options.sampleRate = kSampleRate;  // the session rate (profile.dacRate)
    options.allocation = config::ChannelAllocation::LowestPriority;  // dynamic allocation
    options.hardwareVoices = static_cast<unsigned>(profile.voices);  // 48
    options.polyphonicTracks = true;
    options.useSpu2Reverb = true;
    options.bank = std::make_shared<const play::AkaoBank>(dense.bank);
    options.loop = false;
    return options;
  };

  {
    play::PlayerOptions options = makeOptions();
    options.playbackSeconds = kDenseRenderSeconds;
    play::Player player(dense.sequence, options);
    const RenderResult rendered = renderTimed(player, kSampleRate, kDenseRenderSeconds);
    const double factor = realtimeFactor(rendered, kSampleRate);
    std::printf(
        "  dense : %s | %zu track(s), %d note(s) | rendered %.1f s in %.3f s wall = %.1fx realtime | "
        "peak voices %u / 48 | drops %u | peak |sample| %d\n",
        kSongs[0].label, dense.sequence.tracks.size(), countNotes(dense.sequence),
        kDenseRenderSeconds, rendered.wallSeconds, factor, rendered.maxSounding,
        static_cast<unsigned>(rendered.maxDrops), rendered.peak);
    check(rendered.frames == static_cast<std::size_t>(kDenseRenderSeconds * kSampleRate),
          "the dense render produced the requested 10 s of frames");
    check(rendered.peak > 0, "the dense PS2 render is non-silent");
    check(rendered.maxSounding > 0 && rendered.maxSounding <= static_cast<unsigned>(profile.voices),
          "the dense render's peak voice count is within the 48-voice profile (got " +
              std::to_string(rendered.maxSounding) + ")");
    // THE PLAN'S P5 BAR IS "REALTIME". Generous by a wide factor: this asserts the render beat
    // real time on this host with room for a debug build / a busy machine, not a target budget.
    check(factor > 1.0, "the 48-voice PS2 profile renders the densest song faster than real time (" +
                            std::to_string(factor) + "x)");
  }

  {
    constexpr int kVoices = 48;
    const codec::akao::Sequence synthetic = makeSyntheticVoices(kVoices, 40);
    play::PlayerOptions options = makeOptions();
    options.playbackSeconds = kSyntheticRenderSeconds;
    play::Player player(synthetic, options);
    const RenderResult rendered = renderTimed(player, kSampleRate, kSyntheticRenderSeconds);
    const double factor = realtimeFactor(rendered, kSampleRate);
    std::printf(
        "  synth : %d track(s) x 1 held note | rendered %.1f s in %.3f s wall = %.1fx realtime | "
        "peak voices %u / 48 | drops %u | peak |sample| %d\n",
        kVoices, kSyntheticRenderSeconds, rendered.wallSeconds, factor, rendered.maxSounding,
        static_cast<unsigned>(rendered.maxDrops), rendered.peak);
    check(rendered.peak > 0, "the 48-voice synthetic worst case is non-silent");
    check(rendered.maxSounding == static_cast<unsigned>(kVoices),
          "all 48 voices sound at once (got " + std::to_string(rendered.maxSounding) + ")");
    check(factor > 1.0, "the 48-voice synthetic worst case renders faster than real time (" +
                            std::to_string(factor) + "x)");
  }
}

// ---------------------------------------------------------------------------------------------------
// [8] P5 MEMORY: the bank's ARAM cost, the chip's RAM vector, voice-state sizes, reverb window span.
// ---------------------------------------------------------------------------------------------------
void memorySuite(const fs::path& dir) {
  std::printf("== P5 memory (plan 122 section 122.2.3: the PS2 profile's 2 MB sample RAM)\n");
  codec::psx::PsxImport dense;
  std::vector<std::uint8_t> wdBytes;
  std::string detail;
  if (!loadSong(dir, kSongs[0].file, dense, wdBytes, detail)) {
    check(false, std::string("the densest song loads for the memory measurement (") + detail + ")");
    return;
  }

  // ---- THE IMPORTED BANK'S ARAM COST vs BOTH BUDGETS ---------------------------------------------------
  const std::int64_t bankBytes = static_cast<std::int64_t>(dense.bank.samples.size());
  const std::int64_t ps2Budget = static_cast<std::int64_t>(config::kPs2Profile.aramBytes);
  const std::int64_t ff9Profile = static_cast<std::int64_t>(play::kFf9UsableSampleBudgetBytes);
  const std::int64_t ff9Aram = static_cast<std::int64_t>(config::driverById("ff9")->budget.aramBytes);
  const std::uint32_t wdDeclared = le32(wdBytes, 4);
  std::printf("  bank  : %s copied into the model (WD +0x04 declares %u B); %zu articulation(s)\n",
              kib(bankBytes).c_str(), static_cast<unsigned>(wdDeclared),
              dense.bank.articulations.size());
  std::printf("  PS2   : budget %s; bank %.2f%% of it; headroom %s\n", kib(ps2Budget).c_str(),
              100.0 * static_cast<double>(bankBytes) / static_cast<double>(ps2Budget),
              kib(ps2Budget - bankBytes).c_str());
  check(bankBytes <= ps2Budget, "the imported FFX bank fits the 2 MB PS2 profile budget");
  std::printf("  ff9   : usable sample profile %s (SPU ARAM %s); the source bank is %.2f%% of the profile\n",
              kib(ff9Profile).c_str(), kib(ff9Aram).c_str(),
              100.0 * static_cast<double>(bankBytes) / static_cast<double>(ff9Profile));
  if (bankBytes > ff9Profile) {
    std::printf("  ff9   : the source bank is OVER the profile; the ff9 write path's bank fit trims it "
                "(ledger in [5], corpus totals in [9])\n");
  }

  // ---- THE CHIP'S RAM VECTOR AND THE VOICE STATE -------------------------------------------------------
  chip::spu::ChipState chip;  // default construction allocates the profile RAM vector
  const std::size_t ramBytes = chip.ram.size();
  std::printf("  chip  : Ram vector %zu B = %.2f MiB (kRamBytes %zu); ChipState sizeof %zu B\n",
              ramBytes, static_cast<double>(ramBytes) / (1024.0 * 1024.0),
              chip::spu::kRamBytes, sizeof(chip::spu::ChipState));
  check(ramBytes == 2u * 1024u * 1024u, "the chip's RAM vector is the 2 MB PS2 vector");
  std::printf(
      "  voice : sizeof(Voice) %zu B; %zu per core x %zu core(s) = %zu voices = %zu B of voice state\n",
      sizeof(chip::spu::Voice), chip::spu::kVoicesPerCore,
      chip::spu::kVoiceCount / chip::spu::kVoicesPerCore, chip.voices.size(),
      sizeof(chip::spu::Voice) * chip.voices.size());
  std::printf(
      "          EnvelopeRegister %zu B, Envelope %zu B, Pitch %zu B, History %zu B, LoopState %zu B, "
      "Block %zu B, Ram object %zu B\n",
      sizeof(chip::spu::EnvelopeRegister), sizeof(chip::spu::Envelope), sizeof(chip::spu::Pitch),
      sizeof(chip::spu::History), sizeof(chip::spu::LoopState), sizeof(chip::spu::Block),
      sizeof(chip::spu::Ram));
  check(chip.voices.size() == chip::spu::kVoiceCount,
        "the chip carries the profile's 48 voice states (2 cores x 24)");
  std::printf("  player: sizeof(play::Player) %zu B; PlayerOptions sizeof %zu B\n",
              sizeof(play::Player), sizeof(play::PlayerOptions));

  // ---- THE SPU2 REVERB WINDOW -------------------------------------------------------------------------
  chip::spu::Spu2Reverb reverb;
  check(reverb.configure(&chip::spu::kFfxSpu2ReverbCore0, 48000.0),
        "the SPU2 reverb configures on the measured FFX core-0 window");
  const std::uint32_t span0 = chip::spu::spu2ReverbSpan(chip::spu::kFfxSpu2ReverbCore0);
  const std::uint32_t span1 = chip::spu::spu2ReverbSpan(chip::spu::kFfxSpu2ReverbCore1);
  std::printf(
      "  spu2  : reverb window core0 ESA 0x%05X EEA 0x%05X = %u halfwords (%u B), configured span %u; "
      "core1 span %u halfwords (%u B); object %zu B + window heap\n",
      static_cast<unsigned>(chip::spu::kFfxSpu2ReverbCore0.esa),
      static_cast<unsigned>(chip::spu::kFfxSpu2ReverbCore0.eea), static_cast<unsigned>(span0),
      static_cast<unsigned>(span0 * 2u), reverb.windowSpan(), static_cast<unsigned>(span1),
      static_cast<unsigned>(span1 * 2u), sizeof(chip::spu::Spu2Reverb));
  check(reverb.windowSpan() == span0 && span0 == 14320u,
        "the configured window is the measured 14,320-halfword (28,640-byte) FFX core-0 span");
  std::printf(
      "  note  : host x64 (MSVC), one machine, one build; the figures above are this build's own "
      "objects, not datasheet estimates\n");
}

// ---------------------------------------------------------------------------------------------------
// [9a] THE FIT'S OWN UNIT CHECK, fixture-free: a MULTI-SECTION bank (the FF7 image's two collections).
// ---------------------------------------------------------------------------------------------------
//
// The FFX corpus is one collection per song, so it cannot exercise the path a real FF7/FF9 source takes
// through the writer: those banks carry `collections` (and the FF7 one has TWO sections that OVERLAP in
// SPU RAM), so the fit must copy each kept articulation's bytes from ITS OWN section and re-lay them
// into one contiguous collection. This is a hand-built bank with known byte patterns, so the fitted
// output is checkable exactly.
void fitUnitSuite() {
  std::printf("== P4 bank-fit unit checks (multi-section bank, fixture-free)\n");
  play::AkaoBank bank;
  bank.spuDest = 0x1000;
  bank.sampleSize = 32;
  bank.samples.assign(32, 0x11);  // the primary section's bytes
  bank.collections.resize(2);
  // Collection 0: arts 0 and 1, one 16-byte sample each.
  bank.collections[0].spuDest = 0x1000;
  bank.collections[0].sampleSize = 32;
  bank.collections[0].samples.assign(32, 0x11);
  bank.collections[0].startingArtId = 0;
  bank.collections[0].articulations.resize(2);
  bank.collections[0].articulations[0].spuStart = 0x1000;
  bank.collections[0].articulations[0].spuLoop = 0x1000;
  bank.collections[0].articulations[1].spuStart = 0x1010;
  bank.collections[0].articulations[1].spuLoop = 0x1010;
  // Collection 1: arts 2 and 3, at a DIFFERENT section (its bytes are 0x22, distinguishable).
  bank.collections[1].spuDest = 0x2000;
  bank.collections[1].sampleSize = 32;
  bank.collections[1].samples.assign(32, 0x22);
  bank.collections[1].startingArtId = 2;
  bank.collections[1].articulations.resize(2);
  bank.collections[1].articulations[0].spuStart = 0x2000;
  bank.collections[1].articulations[0].spuLoop = 0x2000;
  bank.collections[1].articulations[1].spuStart = 0x2010;
  bank.collections[1].articulations[1].spuLoop = 0x2010;
  bank.articulations.resize(4);
  for (std::size_t i = 0; i < 4; ++i) {
    bank.articulations[i] = bank.collections[i / 2].articulations[i % 2];
  }
  bank.articulationNames = {"a", "b", "c", "d"};

  // The song sounds program 0 (art 0, primary) and program 2 (art 2, second section); arts 1/3 are
  // never addressed. No programMap, so the bank uses the FF7 modulo rule -- the case the full 256-entry
  // fitted map has to preserve.
  codec::akao::Sequence sequence;
  sequence.ppqn = 48;
  sequence.length = 512;
  sequence.size = 512 - 0x10;
  sequence.trackBits = 0x3;
  const auto addTrack = [&sequence, &bank](int program, int key) {
    codec::akao::Track track;
    track.reachedEnd = true;
    codec::akao::Event change;
    change.opcode = 0xA1;
    change.operandBytes = 1;
    change.category = codec::akao::Category::Control;
    change.mnemonic = "ProgramChange";
    change.tick = 0;
    change.raw[0] = static_cast<std::uint8_t>(program);
    change.operand = program;
    track.events.push_back(change);
    codec::akao::Event note;
    note.opcode = 0x0B;
    note.category = codec::akao::Category::Note;
    note.mnemonic = "Note";
    note.tick = 0;
    note.deltaTime = 10;
    note.duration = 10;
    note.key = key;
    track.events.push_back(note);
    sequence.tracks.push_back(std::move(track));
  };
  addTrack(0, 60);
  addTrack(2, 62);

  {
    play::BankFitReport report;
    const play::AkaoBank fitted = play::fitBankToSampleBudget(bank, sequence, 32, &report);
    check(report.sampleBytesBefore == 32 && report.sampleBytesAfter == 32,
          "a multi-section bank that fits is trimmed to its used sections (32 -> 32 B)");
    check(report.artsBefore == 4 && report.artsAfter == 2 && report.unusedArticulationsDropped == 2,
          "the two never-addressed articulations are dropped, as no-loss");
    check(fitted.collections.empty(), "the fitted bank is ONE section (what the V3 collection writes)");
    check(fitted.samples.size() == 32 && fitted.samples[0] == 0x11 && fitted.samples[16] == 0x22,
          "each kept articulation's bytes came from ITS OWN section (0x11 then 0x22)");
    check(fitted.articulations.size() == 2 && fitted.articulations[0].spuStart == 0x1000 &&
              fitted.articulations[1].spuStart == 0x1010,
          "the kept articulations are re-laid contiguously at the bank's SPU destination");
    check(fitted.programMap.size() == 256 && fitted.programMap[0] == 0 && fitted.programMap[2] == 1,
          "the fitted program map keeps program 0 -> art 0 and program 2 -> the second kept row (modulo "
          "rule preserved)");
    check(report.programsRemapped == 0 && report.notesRepointed == 0,
          "the lossless trim re-points nothing (both notes keep their own sample)");
  }

  {
    // A 16-byte budget cannot hold both used samples: one used articulation must be dropped, and the
    // note that sounded it is re-pointed through the fitted map -- counted, never silent.
    play::BankFitReport report;
    const play::AkaoBank fitted = play::fitBankToSampleBudget(bank, sequence, 16, &report);
    check(report.sampleBytesAfter == 16 && report.artsAfter == 1,
          "a 16-byte budget keeps exactly one articulation");
    check(report.usedArticulationsDropped == 1 && report.notesRepointed == 1,
          "one used articulation is dropped and its note is counted as re-pointed");
    check(report.programsRemapped == 1,
          "the program whose articulation was dropped is re-pointed in the fitted map");
    check(fitted.programMap[0] == 0,
          "program 0 (art 0 dropped) now selects the surviving row -- the note still sounds");
    check(report.diagnostics.size() >= 2, "the fit's ledger lines are produced for the lossy case");
  }
}

// ---------------------------------------------------------------------------------------------------
// [9] P4 CORPUS: EVERY FFX SONG THROUGH THE REAL ff9 WRITE PATH, WITH THE FIT LEDGER TOTALS.
// ---------------------------------------------------------------------------------------------------
//
// WHAT THIS PROVES THAT [1]-[5] CANNOT. The four stress songs show the mechanism; this runs all 92
// fixture songs through `driver::writePsf` -- the production path the UI uses -- with the model
// consolidated to 24 lanes, and asserts on the FILE: its declared sample-section size fits the plan's
// 448 KiB usable profile and the PSF1 parses. THAT BUDGET CHECK IS THE BEFORE-FIX FAILURE: measured on
// the unwired path, 76 of 92 source banks were over the 448 KiB profile (24 of them over the SPU's full
// 512 KiB ARAM; max 1,003,904 B = 980.4 KiB) and 10 of those wrote PSF1 programs this project could not
// even re-read. A song the fit cannot place in the profile must FAIL BY NAME from writePsf and leave no
// file, never write an unloadable export.
void corpusSuite(const fs::path& dir, const driver::OutputDriver* ff9,
                 const fs::path& ff9Template, const fs::path& outDir) {
  const std::int64_t profile = static_cast<std::int64_t>(play::kFf9UsableSampleBudgetBytes);
  std::printf("== P4 corpus: all 92 songs through driver::writePsf (ff9 %s usable profile)\n",
              kib(profile).c_str());
  if (ff9 == nullptr || ff9Template.empty()) {
    std::printf("  SKIP: %s\n",
                ff9 == nullptr ? "no ff9 output driver is registered"
                               : "no FF9PSF/ document supplies the driver base");
    return;
  }
  std::vector<fs::path> corpus;
  for (const auto& entry : fs::directory_iterator(dir)) {
    if (entry.is_regular_file() && entry.path().extension() == ".minipsf2") {
      corpus.push_back(entry.path());
    }
  }
  std::sort(corpus.begin(), corpus.end());
  check(corpus.size() == 92,
        "the FFXPS2/ corpus holds the 92 songs the P0 census names (got " +
            std::to_string(corpus.size()) + ")");

  int importedSongs = 0;
  int writtenSongs = 0;
  int overProfile = 0;  // the pre-bank-fit failure this suite exists to catch
  int fitSongs = 0;
  int fitRefused = 0;
  int refusedByName = 0;
  int reimportedFit = 0;
  int artsUnusedDropped = 0;
  int artsUsedDropped = 0;
  int notesRepointed = 0;
  int programsRemapped = 0;
  std::int64_t bytesBefore = 0;
  std::int64_t bytesAfter = 0;
  const fs::path writePath = outDir / "ffx_corpus_ff9.psf";
  for (const fs::path& path : corpus) {
    const std::string name = path.filename().string();
    codec::psx::PsxImport song;
    std::vector<std::uint8_t> wd;
    std::string detail;
    if (!loadSong(dir, name.c_str(), song, wd, detail)) {
      check(false, name + ": imports (" + detail + ")");
      continue;
    }
    ++importedSongs;
    codec::akao::ConsolidateReport consolidation;
    const codec::akao::Sequence consolidated =
        codec::akao::consolidateTracks(song.sequence, kFf9TrackCap, &consolidation);
    const std::int64_t bankBytes = static_cast<std::int64_t>(song.bank.samples.size());
    play::AkaoBank fitted;
    play::BankFitReport fit;
    const play::AkaoBank* bankForWrite = &song.bank;
    const bool needsFit = bankBytes > profile;
    if (needsFit) {
      fitted = play::fitBankToSampleBudget(song.bank, consolidated,
                                           static_cast<std::size_t>(profile), &fit);
      bankForWrite = &fitted;
      ++fitSongs;
      artsUnusedDropped += fit.unusedArticulationsDropped;
      artsUsedDropped += fit.usedArticulationsDropped;
      notesRepointed += fit.notesRepointed;
      programsRemapped += fit.programsRemapped;
      bytesBefore += static_cast<std::int64_t>(fit.sampleBytesBefore);
      bytesAfter += static_cast<std::int64_t>(fit.sampleBytesAfter);
      if (!fit.fits()) ++fitRefused;
      std::printf(
          "    fit: %-36s %s -> %s | arts %zu -> %zu (%d unused, %d used) | notes re-pointed %d%s\n",
          name.c_str(), kib(static_cast<std::int64_t>(fit.sampleBytesBefore)).c_str(),
          kib(static_cast<std::int64_t>(fit.sampleBytesAfter)).c_str(), fit.artsBefore,
          fit.artsAfter, fit.unusedArticulationsDropped, fit.usedArticulationsDropped,
          fit.notesRepointed, fit.fits() ? "" : " [CANNOT FIT]");
    } else {
      bytesBefore += bankBytes;
      bytesAfter += bankBytes;
    }
    const std::vector<std::uint8_t> driverBase(0xF0000, 0);
    driver::OutputRequest request;
    request.sequence = &consolidated;
    request.bank = bankForWrite;
    request.driverBase = driverBase;
    request.sourceDriverId = "ffx";
    request.title = "FFX corpus " + name;
    driver::PsfWriteRequest write;
    write.driver = ff9;
    write.song = request;
    write.outputPath = writePath;
    write.templatePath = ff9Template;
    std::error_code removeError;
    fs::remove(writePath, removeError);  // no stale file can be mistaken for this song's output
    const auto written = driver::writePsf(write);
    if (needsFit && !fit.fits()) {
      check(!written.ok(), name + ": a song that cannot fit the profile is refused, not written");
      check(!fs::exists(writePath), name + ": a refused export leaves no file");
      if (!written.ok()) {
        ++refusedByName;
        std::printf("      refused: %s\n", written.error.detail.c_str());
        check(written.error.detail.find("ff9 bank fit") != std::string::npos,
              name + ": the refusal is named as an ff9 bank fit, not a generic failure");
        check(written.error.detail.find("NOT written") != std::string::npos,
              name + ": the refusal says the export was not written");
      }
      continue;
    }
    check(written.ok(), name + ": the ff9 write succeeds" +
                             (written.ok() ? std::string() : " (" + written.error.detail + ")"));
    if (!written.ok()) continue;
    ++writtenSongs;
    const std::vector<std::uint8_t> fileBytes = readFile(writePath);
    const auto container = psf::parse(fileBytes);
    check(container.ok(), name + ": the written PSF1 parses");
    if (!container.ok()) continue;
    std::uint32_t writtenSamples = 0;
    const bool haveCollection = writtenCollectionSampleBytes(container.value.exe, writtenSamples);
    check(haveCollection, name + ": the written program carries the ff9 collection");
    if (!haveCollection) continue;
    if (static_cast<std::int64_t>(writtenSamples) > profile) {
      ++overProfile;
      check(false, name + ": the written collection (" + std::to_string(writtenSamples) +
                       " B) fits the ff9 usable profile");
    }
    if (needsFit) {
      check(writtenSamples == static_cast<std::uint32_t>(fit.sampleBytesAfter),
            name + ": the written collection is the fitted bank's own bytes (" +
                std::to_string(writtenSamples) + " vs " +
                std::to_string(fit.sampleBytesAfter) + ")");
      const auto exe = psf::parseExe(container.value.exe);
      check(exe.ok(), name + ": the fitted PSF1 is a PS-X EXE");
      if (exe.ok()) {
        const auto back = codec::akao::importFf9(exe.value.text, exe.value.textVma);
        check(back.ok(), name + ": the fitted PSF1 re-imports");
        if (back.ok()) {
          check(back.value.sequence.tracks.size() <= static_cast<std::size_t>(kFf9TrackCap),
                name + ": the fitted PSF1 represents <= 24 tracks");
          check(countNotes(back.value.sequence) > 0, name + ": the fitted PSF1 carries notes");
          ++reimportedFit;
        }
      }
    } else {
      check(writtenSamples == static_cast<std::uint32_t>(song.bank.samples.size()),
            name + ": a bank already under the profile is written unchanged (" +
                std::to_string(writtenSamples) + " B)");
    }
  }
  std::printf(
      "  corpus: %d/92 imported, %d written+parsed, %d refused by name; fit applied to %d; %d "
      "re-imported after fit\n",
      importedSongs, writtenSongs, refusedByName, fitSongs, reimportedFit);
  std::printf(
      "  corpus: of the %d songs over the 448 KiB profile, %d fit after the trim and %d cannot fit (one "
      "sample alone is larger than the profile) and are REFUSED by name -- never written.\n",
      fitSongs, fitSongs - fitRefused, fitRefused);
  std::printf(
      "  corpus: sample bytes over the corpus %s -> %s; arts dropped %d unused / %d used; notes "
      "re-pointed %d; program numbers remapped %d\n",
      kib(bytesBefore).c_str(), kib(bytesAfter).c_str(), artsUnusedDropped, artsUsedDropped,
      notesRepointed, programsRemapped);
  check(importedSongs == 92, "all 92 FFX songs import for the corpus write pass");
  check(writtenSongs + refusedByName == importedSongs,
        "every song either exports or is refused by name (written " +
            std::to_string(writtenSongs) + " + refused " + std::to_string(refusedByName) + ")");
  check(overProfile == 0,
        "EVERY written collection fits the ff9 usable profile (before the bank fit this check failed "
        "for 76/92 songs; over-profile now: " + std::to_string(overProfile) + ")");
  check(fitRefused == refusedByName,
        "every song the fit could not place is refused by name, none written silently (" +
            std::to_string(fitRefused) + " cannot-fit, " + std::to_string(refusedByName) +
            " refused)");
  if (fitSongs > 0) {
    check(bytesAfter < bytesBefore,
          "the fit's corpus sample bytes are below the source banks' total (" + kib(bytesAfter) +
              " < " + kib(bytesBefore) + ")");
  }

  // ---- THE REQUIREMENT THE USER SEES: 105a OTHER WORLD AFTER THE FIT, STILL NON-SILENT -------------
  {
    codec::psx::PsxImport otherWorld;
    std::vector<std::uint8_t> wd;
    std::string detail;
    check(loadSong(dir, kSongs[0].file, otherWorld, wd, detail),
          std::string("105a Other World loads for the after-fit render") +
              (detail.empty() ? std::string() : " (" + detail + ")"));
    if (!otherWorld.sequence.tracks.empty()) {
      codec::akao::ConsolidateReport consolidation;
      const codec::akao::Sequence consolidated =
          codec::akao::consolidateTracks(otherWorld.sequence, kFf9TrackCap, &consolidation);
      play::AkaoBank fitted;
      play::BankFitReport fit;
      const play::AkaoBank* bankForWrite = &otherWorld.bank;
      const bool needsFit = static_cast<std::int64_t>(otherWorld.bank.samples.size()) > profile;
      if (needsFit) {
        fitted = play::fitBankToSampleBudget(otherWorld.bank, consolidated,
                                             static_cast<std::size_t>(profile), &fit);
        bankForWrite = &fitted;
        check(fit.fits(), "105a's bank fits the ff9 profile after the fit (" +
                              kib(static_cast<std::int64_t>(fit.sampleBytesBefore)) + " -> " +
                              kib(static_cast<std::int64_t>(fit.sampleBytesAfter)) + ")");
      }
      const std::vector<std::uint8_t> driverBase(0xF0000, 0);
      driver::OutputRequest request;
      request.sequence = &consolidated;
      request.bank = bankForWrite;
      request.driverBase = driverBase;
      request.sourceDriverId = "ffx";
      request.title = "FFX 105a after the fit";
      driver::PsfWriteRequest write;
      write.driver = ff9;
      write.song = request;
      write.outputPath = outDir / "ffx_105a_after_fit.psf";
      write.templatePath = ff9Template;
      const auto written = driver::writePsf(write);
      check(written.ok(), std::string("105a exports after the bank fit") +
                              (written.ok() ? std::string() : " (" + written.error.detail + ")"));
      if (written.ok()) {
        const auto container = psf::parse(readFile(write.outputPath));
        check(container.ok(), "105a's fitted PSF1 parses");
        if (container.ok()) {
          const auto exe = psf::parseExe(container.value.exe);
          if (exe.ok()) {
            const auto back = codec::akao::importFf9(exe.value.text, exe.value.textVma);
            check(back.ok(), "105a's fitted PSF1 re-imports");
            if (back.ok()) {
              check(back.value.sequence.tracks.size() <= static_cast<std::size_t>(kFf9TrackCap),
                    "105a's fitted PSF1 has <= 24 tracks (got " +
                        std::to_string(back.value.sequence.tracks.size()) + ")");
              play::PlayerOptions options;
              options.sampleRate = kSampleRate;
              options.allocation = config::ChannelAllocation::LowestPriority;
              options.hardwareVoices = static_cast<unsigned>(kFf9TrackCap);
              options.polyphonicTracks = true;
              options.bank = std::make_shared<const play::AkaoBank>(back.value.bank);
              options.loop = false;
              options.playbackSeconds = kDownsizeRenderSeconds;
              options.useSpu2Reverb = true;
              play::Player player(back.value.sequence, options);
              const RenderResult rendered = renderTimed(player, kSampleRate, kDownsizeRenderSeconds);
              std::printf(
                  "  105a after fit: %zu track(s), %d note(s), %zu art(s), %zu sample B -> render "
                  "peak %d, max voices %u, drop(s) %u\n",
                  back.value.sequence.tracks.size(), countNotes(back.value.sequence),
                  back.value.bank.articulations.size(), back.value.bank.samples.size(),
                  rendered.peak, rendered.maxSounding, static_cast<unsigned>(rendered.maxDrops));
              check(rendered.peak > 0,
                    "105a after the fit re-imports and renders non-silent (peak > 0)");
            }
          }
        }
      }
    }
  }
}

}  // namespace

int main() {
  const fs::path dir(AKSEQ_FFXPS2_DIR);
  if (!fs::is_directory(dir)) {
    std::printf("ffx_hardening: SKIP (no %s)\n", dir.string().c_str());
    return 3;
  }
  std::printf("-- ffx hardening: P4 ff9 24-voice downsize ledger + P5 PS2 performance/memory\n");
  // THIS TEST IS NEW, so it PINS the P4 ff9 target and the P5 PS2 profile; it is not a regression gate
  // on pre-existing behaviour. Its numbers are the evidence for the Lead's plan-122 P4/P5 rows.
  std::printf("  note: this gate pins plan 122 P4 (ffx -> ff9: a 24-lane target AND the 448 KiB usable "
              "sample profile) and P5 (48 voices / 2 MB / 48 kHz)\n");

  driver::registerBuiltinDrivers();
  const driver::OutputDriver* ff9 = driver::outputDriverById("ff9");
  check(ff9 != nullptr, "the ff9 output driver is registered");
  if (ff9 == nullptr) {
    std::printf("ffx_hardening: %d passed, %d failed\n", g_passed, g_failed);
    return 1;
  }

  // The FF9 driver base: a real document beside the FFX fixtures supplies the 0xF0000 prefix, the
  // same way the UI's export resolves the user's own container (docs/86). Absent = a named skip of
  // the container half only; the driver-bytes half of the test still runs.
  const fs::path ff9Template =
      dir.parent_path() / "FF9PSF" / "105 Vivi's Theme.psf";
  const fs::path containerTemplate = fs::exists(ff9Template) ? ff9Template : fs::path();
  if (containerTemplate.empty()) {
    std::printf("  note: no FF9PSF/105 Vivi's Theme.psf beside the FFX fixtures; the PSF1 container "
                "half is skipped (the driver bytes are still re-decoded)\n");
  }
  const fs::path outDir = fs::current_path() / "ffx_hardening_tmp";
  std::error_code ec;
  fs::create_directories(outDir, ec);
  if (ec) {
    std::printf("ffx_hardening: cannot create %s (%s)\n", outDir.string().c_str(),
                ec.message().c_str());
    return 1;
  }

  std::printf("== P4 ffx -> ff9 downsize (24-lane target) and the per-song loss ledger\n");
  for (const SongRow& row : kSongs) {
    if (!fs::exists(dir / row.file)) {
      std::printf("  SKIP: FFXPS2/%s is not present\n", row.file);
      continue;
    }
    downsizeSong(dir, row, ff9, containerTemplate, outDir);
  }

  performanceSuite(dir);
  memorySuite(dir);
  fitUnitSuite();
  corpusSuite(dir, ff9, containerTemplate, outDir);

  // WHAT THE OUTPUT DOES NOT COVER is printed with the numbers so a reader cannot mistake the scope.
  std::printf(
      "scope: host x64 (MSVC build), one machine, one run; \"realtime\" means this host rendered "
      "faster than real time. The PS2 session rate is the profile's 48 kHz; the SPU pitch law stays "
      "44100-referenced (config/driver.h kPs2Profile). The ff9 target's 24 lanes and its 448 KiB "
      "usable sample profile are the chips/format budgets, not this host's.\n");

  std::printf("ffx_hardening: %d passed, %d failed\n", g_passed, g_failed);
  return g_failed > 0 ? 1 : 0;
}
