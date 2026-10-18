// Akao Sequencer — the FF8 (AKAO VERSION_3_1) INPUT DRIVER, end to end.
//
// WHAT THIS PINS.
//
//   [1] The refusal path: a non-FF8 image is not claimed, and an FF8 image without the base program
//       (the psflib) is refused rather than guessed at. The second half matters because the driver's
//       own operand-length tables live in the base program — a `.psf` whose `_lib` did not resolve is
//       exactly the file this importer must not silently misparse.
//
//   [2] One song, field by field: the converted Sequence is playable (<= 24 tracks, no 0xF4/0xF8/0xEC,
//       every note carries a positive duration, a tempo event exists), the synthesized bank is valid by
//       the hand-built-bank checklist (samples non-empty and 16-byte sized, spuDest above the preview
//       waveforms, every articulation's absolute start/loop address block-aligned and inside the
//       section, adsr == adsrFromFields(adsrFields), programMap identity), and a 2-second render
//       produces real PCM — the audible half, not just the structural one.
//
//   [3] The whole fixture set: every FF8PSF *.psf opens, converts, and produces at least one note.
//       The count is reported per failure so a regression names the song rather than a total.
//
//   [4] A drum-only song (908 Choir Chant, whose tracks are all drum-kit voices) produces drum notes,
//       and its percussion is expressed as programs + notes rather than 0xEC.
//
// Fixture-dependent: exits 3 (CTest SKIP) when FF8PSF/ or ff8.psflib is absent, like the other
// fixture-backed tests in this suite.

#include "akseq/codec/akao/akao_ff8_import.h"
#include "akseq/play/akao_bank.h"
#include "akseq/play/player.h"
#include "akseq/psf/psf_file.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <iterator>
#include <limits>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <vector>

namespace {

namespace fs = std::filesystem;
using akseq::codec::akao::Category;
using akseq::codec::akao::Event;
using akseq::codec::akao::Ff8Import;
using akseq::codec::akao::importFf8;
using akseq::codec::akao::looksLikeFf8Image;
using akseq::codec::akao::Sequence;

int g_checks = 0;
int g_failures = 0;

void check(bool condition, const std::string& what) {
  ++g_checks;
  if (!condition) {
    ++g_failures;
    std::printf("  FAIL: %s\n", what.c_str());
  }
}

constexpr int kSampleRate = 44100;

struct Loaded {
  bool ok = false;
  std::string detail;
  std::vector<std::uint8_t> image;
  Ff8Import import;
};

Loaded loadSong(const fs::path& file, const akseq::codec::akao::Ff8ImportOptions& options = {}) {
  Loaded out;
  auto chain = akseq::psf::loadChain(file);
  if (!chain.ok()) {
    out.detail = "chain: " + std::string(akseq::base::codeName(chain.error.code));
    return out;
  }
  auto program = akseq::psf::flatten(chain.value);
  if (!program.ok()) {
    out.detail = "flatten: " + program.error.detail;
    return out;
  }
  out.image = std::move(program.value.image);
  auto imported = importFf8(out.image, program.value.loadVma, options);
  if (!imported.ok()) {
    out.detail = "import: " + std::string(akseq::base::codeName(imported.error.code)) + " " +
                 imported.error.detail;
    return out;
  }
  out.import = std::move(imported.value);
  out.ok = true;
  return out;
}

// 2 seconds of stereo audio, returned as the left channel. The Player is the real one the audio
// backend drives, chunked the way the backend chunks it.
std::vector<std::int16_t> render(const Sequence& seq, const akseq::play::AkaoBank& bank, double seconds) {
  akseq::play::PlayerOptions options;
  options.sampleRate = kSampleRate;
  options.bank = std::make_shared<const akseq::play::AkaoBank>(bank);
  options.loop = false;
  options.playbackSeconds = seconds;
  akseq::play::Player player(seq, options);
  const std::size_t frames = static_cast<std::size_t>(seconds * kSampleRate);
  std::vector<std::int16_t> stereo(frames * 2, 0);
  constexpr std::size_t kChunk = 512;
  std::size_t done = 0;
  while (done < frames) {
    const std::size_t n = std::min(kChunk, frames - done);
    player.render(stereo.data() + done * 2, n);
    done += n;
  }
  std::vector<std::int16_t> left(frames, 0);
  for (std::size_t f = 0; f < frames; ++f) left[f] = stereo[f * 2];
  return left;
}

double rms(const std::vector<std::int16_t>& pcm) {
  if (pcm.empty()) return 0.0;
  double sum = 0.0;
  for (auto sample : pcm) sum += static_cast<double>(sample) * static_cast<double>(sample);
  return std::sqrt(sum / static_cast<double>(pcm.size()));
}

// The hand-built-bank checklist from the player contract (scratch/ff8/impl/player.md §4).
void checkBank(const akseq::play::AkaoBank& bank, const std::string& label) {
  check(!bank.empty(), label + ": bank is non-empty (articulations AND samples)");
  check(bank.spuDest % 16 == 0, label + ": spuDest is block-aligned");
  check(bank.spuDest >= 0x1400, label + ": spuDest is above the Player's preview waveforms");
  check(bank.samples.size() % 16 == 0, label + ": samples.size() is a whole number of blocks");
  check(bank.articulations.size() <= bank.programMap.size(),
        label + ": programMap covers the articulations");
  const std::uint32_t end = bank.spuDest + bank.sampleSize;
  bool addressesOk = true;
  bool adsrOk = true;
  for (const auto& art : bank.articulations) {
    if (art.spuStart % 16 != 0 || art.spuLoop % 16 != 0) addressesOk = false;
    if (art.spuStart < bank.spuDest || art.spuStart >= end) addressesOk = false;
    if (art.spuLoop < bank.spuDest || art.spuLoop > end) addressesOk = false;
    const auto recomposed = akseq::play::adsrFromFields(art.adsrFields.data());
    if (recomposed.attackShift != art.adsr.attackShift || recomposed.decayShift != art.adsr.decayShift ||
        recomposed.sustainLevel != art.adsr.sustainLevel ||
        recomposed.sustainShift != art.adsr.sustainShift ||
        recomposed.releaseShift != art.adsr.releaseShift) {
      adsrOk = false;
    }
  }
  check(addressesOk, label + ": every articulation address is aligned and inside the section");
  check(adsrOk, label + ": adsr is adsrFromFields(adsrFields)");
  check(bank.programMapIsPerSong, label + ": the bank reports a per-song program map");
}

// THE ORACLE EVIDENCE, BAKED AS EXPECTATIONS. These are the distinct (SSA, LSA) register pairs the real FF8
// driver wrote in 60 s of PSF-SPU-Player trace for the named song, converted once to (art, byte addresses):
// SSA/LSA register values are byte addresses / 8. `art` is the articulation the sample-start map assigned;
// the trace itself only gives addresses. tests/ff8_import.cpp must not need the external checkout, so the
// measurement lives here as data (the run and its numbers are recorded in docs/68). A regression that drops
// a sample, aliases a span wrongly or moves a loop base changes one of these addresses and fails the check.
struct TraceKeyedSample {
  int art;
  std::uint32_t ssaReg;
  std::uint32_t lsaReg;
};

// 102 Balamb Garden, 60 s: 21 distinct samples = shared id 5 arts 36..41 (the strings/global patch) plus
// song-collection arts 64,65,66,67,68,70,71,76,77,78,79,80,82,83,84.
constexpr TraceKeyedSample kTrace102[] = {
    {36, 0x2952, 0x2B5C}, {37, 0x2FF8, 0x322A}, {38, 0x34DC, 0x3738}, {39, 0x39C8, 0x3BC0},
    {40, 0x4230, 0x4428}, {41, 0x48DE, 0x4A5A}, {64, 0x5600, 0x5A9A}, {65, 0x5D5A, 0x6048},
    {66, 0x623C, 0x6622}, {67, 0x67A2, 0x6CA4}, {68, 0x6DAC, 0x71A8}, {70, 0x7A5E, 0x7EEC},
    {71, 0x7F24, 0x8426}, {76, 0x94A2, 0x981C}, {77, 0x984A, 0x9B34}, {78, 0x9B94, 0x9F3A},
    {79, 0x9FA6, 0xA224}, {80, 0xA236, 0xA694}, {82, 0xAFEE, 0xB612}, {83, 0xB8D4, 0xBCC0},
    {84, 0xBE60, 0xC4A8},
};

// 106 Find Your Way, 60 s: 15 distinct = shared arts 32,36..41 (the whole melodic layer is the global patch)
// plus song arts 64..70,72.
constexpr TraceKeyedSample kTrace106[] = {
    {32, 0x1600, 0x173E}, {36, 0x2952, 0x2B5C}, {37, 0x2FF8, 0x322A}, {38, 0x34DC, 0x3738},
    {39, 0x39C8, 0x3BC0}, {40, 0x4230, 0x4428}, {41, 0x48DE, 0x4A5A}, {64, 0x5600, 0x57D0},
    {65, 0x58E6, 0x5FDA}, {66, 0x5FF8, 0x647C}, {67, 0x6628, 0x6CB2}, {68, 0x71FE, 0x7896},
    {69, 0x78D4, 0x7C48}, {70, 0x7CA4, 0x8268}, {72, 0x849C, 0x8AD4},
};

// 908 Choir Chant, 60 s: all 16 drum-kit samples, every one a one-shot (LSA == SSA).
constexpr TraceKeyedSample kTrace908[] = {
    {64, 0x5600, 0x5600}, {65, 0x5C1A, 0x5C1A}, {66, 0x62C4, 0x62C4}, {67, 0x6A2E, 0x6A2E},
    {68, 0x7168, 0x7168}, {69, 0x7756, 0x7756}, {70, 0x7E0E, 0x7E0E}, {71, 0x845C, 0x845C},
    {72, 0x8AA6, 0x8AA6}, {73, 0x9276, 0x9276}, {74, 0x98EC, 0x98EC}, {75, 0x9F84, 0x9F84},
    {76, 0xA5F2, 0xA5F2}, {77, 0xAC24, 0xAC24}, {78, 0xB28E, 0xB28E}, {79, 0xB940, 0xB940},
};

// Check one baked oracle table against the import's source-sample origin map: the sample must be present,
// the real driver's start address must be its identity, and the loop the driver programmed must be one of
// the art records that names that start (a zero-length placeholder keeps its own loop, so any alias counts).
void checkTraceKeyed(const Ff8Import& song, const TraceKeyedSample* table, std::size_t count,
                     const std::string& label) {
  int found = 0;
  int loopOk = 0;
  for (std::size_t i = 0; i < count; ++i) {
    const TraceKeyedSample& row = table[i];
    const akseq::codec::akao::Ff8SampleOrigin* sample = nullptr;
    for (const auto& origin : song.samples) {
      for (int art : origin.arts) {
        if (art == row.art) sample = &origin;
      }
    }
    if (sample == nullptr) {
      std::printf("  MISSING sample for art %d (SSA 0x%X)\n", row.art, row.ssaReg);
      continue;
    }
    ++found;
    check(sample->spuStart == row.ssaReg * 8,
          label + ": art " + std::to_string(row.art) + "'s driver SSA is 0x" +
              [&] {
                char b[16];
                std::snprintf(b, sizeof(b), "%X", static_cast<unsigned>(row.ssaReg * 8));
                return std::string(b);
              }());
    bool loopMatches = false;
    for (const auto& [art, loopOffset] : sample->artLoops) {
      if (art == row.art && sample->collectionSpuDest + loopOffset == row.lsaReg * 8) loopMatches = true;
    }
    if (loopMatches) {
      ++loopOk;
    } else {
      check(false, label + ": art " + std::to_string(row.art) +
                       "'s driver LSA is the loop of the art record that names its sample");
    }
  }
  check(found == static_cast<int>(count),
        label + ": every trace-keyed sample is present in the synthesized bank (" +
            std::to_string(found) + "/" + std::to_string(count) + ")");
  check(loopOk == static_cast<int>(count), label + ": every trace-keyed loop base is preserved");
}

}  // namespace

int main() {  std::printf("ff8_import: FF8 (VERSION_3_1) -> FF7 model + synthesized bank\n");

  // --- [1] refusal path --------------------------------------------------------------------------
  {
    std::printf("[1] non-FF8 and table-less images are refused\n");
    const std::vector<std::uint8_t> tiny(64, 0);
    check(!looksLikeFf8Image(tiny), "a 64-byte buffer is not an FF8 image");
    check(!importFf8(tiny, 0x80010000).ok(), "importFf8 refuses a tiny buffer");

    std::vector<std::uint8_t> fake(0x20000, 0);
    const char* marker = "Final Fantasy 8 psf driver v1.0";
    std::copy(marker, marker + std::strlen(marker), fake.begin() + 0x1000);
    check(looksLikeFf8Image(fake), "the boot-patch marker identifies an FF8 image");
    check(!importFf8(fake, 0x80010000).ok(), "an FF8 marker with no driver tables/overlay is refused");
  }

  const fs::path fixtureDir(AKSEQ_FF8_DIR);
  if (!fs::exists(fixtureDir / "ff8.psflib")) {
    std::printf("  SKIP: %s/ff8.psflib is not present\n", fixtureDir.string().c_str());
    return 3;
  }

  // --- [2] one song, field by field ---------------------------------------------------------------
  {
    const fs::path file = fixtureDir / "102 Balamb Garden.psf";
    if (!fs::exists(file)) {
      std::printf("  SKIP: %s is not present\n", file.string().c_str());
      return 3;
    }
    std::printf("[2] 102 Balamb Garden: structure, bank and audio\n");
    Loaded song = loadSong(file);
    check(song.ok, "102 imports: " + song.detail);
    if (song.ok) {
      const Sequence& seq = song.import.sequence;
      check(song.import.stats.sourceTracks == 26, "the source declares 26 tracks");
      check(static_cast<int>(seq.tracks.size()) <= 24, "the converted sequence has at most 24 tracks");
      check(static_cast<int>(seq.tracks.size()) == song.import.stats.keptTracks,
            "the kept-track count matches the Sequence");
      check(song.import.stats.droppedTracks == 26 - song.import.stats.keptTracks,
            "dropped = source - kept");
      check(seq.noteCount > 0, "the converted song has notes");
      check(song.import.stats.notes == static_cast<int>(seq.noteCount),
            "the note tally matches the emitted notes");

      bool hasTempo = false;
      bool hasProgram = false;
      bool positiveDurations = true;
      bool noOverlay = true;
      bool noDrumOpcode = true;
      for (const auto& track : seq.tracks) {
        for (const auto& e : track.events) {
          if (e.opcode == 0xE8) hasTempo = true;
          if (e.opcode == 0xA1) hasProgram = true;
          if (e.opcode == 0xF4 || e.opcode == 0xF8) noOverlay = false;
          if (e.opcode == 0xEC || e.opcode == 0xED) noDrumOpcode = false;
          if (e.category == Category::Note && e.duration <= 0) positiveDurations = false;
          if (e.category == Category::Note && e.key < 0) positiveDurations = false;
        }
      }
      check(hasTempo, "the converted song carries a tempo event");
      check(hasProgram, "the converted song carries baked program changes");
      check(positiveDurations, "every note has a positive duration and a key");
      check(noOverlay, "no 0xF4/0xF8 is emitted (they would switch the Player to dynamic allocation)");
      check(noDrumOpcode, "no 0xEC/0xED is emitted (drums are baked as programs)");

      checkBank(song.import.bank, "102");
      check(song.import.bank.articulations.size() == static_cast<std::size_t>(song.import.stats.programs),
            "one articulation per program");
      check(!song.import.bank.samples.empty(), "the synthesized bank carries sample bytes");
      check(static_cast<int>(song.import.bank.articulations.size()) >= 20,
            "the song resolves its key-split regions into many programs");
      check(song.import.stats.samples >= 50,
            "the bank imports every real sample of the song plus both shared collections (52 for 102)");
      check(song.import.bank.samples.size() > 350000,
            "the bank's sample bytes cover the whole resident set, not just referenced spans");
      // The modal rows are INSTRUMENTS: slots, direct arts, drum kit - and slot 0 (the global patch that
      // carries the shared strings) must be one of them even if a sequence never selects it.
      check(!song.import.instrumentRows.empty(), "the mapping modal has instrument rows");
      bool hasSlotZero = false;
      for (const auto& row : song.import.instrumentRows) {
        if (row.id == 0 && row.label == "Instrument slot 0") hasSlotZero = true;
        check(row.program >= 0 &&
                  row.program < static_cast<int>(song.import.bank.articulations.size()),
              "every instrument row points at a real bank program");
      }
      check(hasSlotZero, "the global-patch slot 0 (shared strings) is offered as an instrument row");
      check(song.import.programRow.size() == song.import.bank.articulations.size(),
            "every bank program is assigned to a modal instrument row");
      // ARRANGE: a row mapped onto an FF7 program must redirect every program of that row through the
      // host bank's program map, so the sequence plays FF7's instrument without being rewritten.
      {
        akseq::play::AkaoBank host;
        host.articulations.resize(8);
        host.programMap = {0, 1, 2, 3, 4, 5, 6, 7};
        const std::map<int, int> userMapping{{0, 3}, {300, 5}};
        const auto arranged = akseq::codec::akao::arrangeFf8BankOnFf7(
            host, song.import.programRow, userMapping);
        bool mappedRowOk = true;
        bool unmappedRowOk = true;
        for (std::size_t p = 0; p < song.import.programRow.size(); ++p) {
          const int row = song.import.programRow[p];
          if (row == 0) mappedRowOk = mappedRowOk && arranged->programMap[p] == 3;
          if (row == 300) mappedRowOk = mappedRowOk && arranged->programMap[p] == 5;
          if (row != 0 && row != 300) {
            unmappedRowOk = unmappedRowOk &&
                            arranged->programMap[p] == static_cast<std::int32_t>(p % 8);
          }
        }
        check(mappedRowOk, "arrange redirects every program of a mapped instrument row");
        check(unmappedRowOk, "arrange keeps the host bank's mapping for unmapped rows");
        check(arranged->articulations.size() == 8,
              "arrange keeps the FF7 host's articulations/samples");
      }
      // The tempo operand is RESCALED for the FF7 player's divisor (218.453333 -> 214.998204):
      // 18569 becomes 18275. A raw copy would play the song 1.6% fast.
      bool tempoOk = false;
      for (const auto& track : seq.tracks) {
        for (const auto& e : track.events) {
          if (e.opcode == 0xE8) {
            const int period = static_cast<int>(e.raw[0]) | (static_cast<int>(e.raw[1]) << 8);
            tempoOk = period == 18275;
          }
          if (tempoOk) break;
        }
      }
      check(tempoOk, "the tempo operand is rescaled to the FF7 divisor (18569 -> 18275)");
      // The conversion runs ONE INTRO + TWO LOOP PASSES, which is what the container's 3:18 tag
      // describes (97.43 s per pass). The end-to-end length is therefore a check on the loop analysis,
      // not just on the decode.
      check(std::abs(song.import.stats.sequenceSeconds - 197.6) < 2.0,
            "the converted length matches the file's loop structure (~197.6 s for 102)");

      std::printf("  stats: srcTracks=%d kept=%d dropped=%d programs=%d samples=%d notes=%d "
                  "regionNotes=%d direct=%d drums=%d regionMiss=%d malformed=%d droppedCmd=%d loops=%d "
                  "tempo=%d\n",
                  song.import.stats.sourceTracks, song.import.stats.keptTracks,
                  song.import.stats.droppedTracks, song.import.stats.programs, song.import.stats.samples,
                  song.import.stats.notes, song.import.stats.melodicRegionNotes,
                  song.import.stats.directArtNotes, song.import.stats.drumNotes,
                  song.import.stats.regionMisses, song.import.stats.malformedRegions,
                  song.import.stats.droppedCommandEvents, song.import.stats.loopPasses,
                  song.import.stats.tempoEvents);
      for (const auto& d : song.import.stats.diagnostics) {
        std::printf("  diag: %s\n", d.c_str());
      }
      for (std::size_t t = 0; t < std::min<std::size_t>(seq.tracks.size(), 2); ++t) {
        std::printf("  track %zu first events:", t);
        for (std::size_t i = 0; i < std::min<std::size_t>(seq.tracks[t].events.size(), 8); ++i) {
          const auto& e = seq.tracks[t].events[i];
          std::printf(" [t%u op%02X cat%u]", static_cast<unsigned>(e.tick),
                      static_cast<unsigned>(e.opcode), static_cast<unsigned>(e.category));
        }
        std::printf("\n");
      }
      const auto pcm = render(seq, song.import.bank, 2.0);
      const double level = rms(pcm);
      std::printf("  rendered 2.0 s: RMS %.1f LSB over %zu frames\n", level, pcm.size());
      check(level > 10.0, "the render produces real audio (RMS above the noise floor)");
      bool finite = true;
      for (auto sample : pcm) {
        if (sample == std::numeric_limits<std::int16_t>::min() ||
            sample == std::numeric_limits<std::int16_t>::max()) {
          finite = false;
        }
      }
      check(finite, "the render does not clip to full scale");
    }
  }

  // --- [3] the whole fixture set ------------------------------------------------------------------
  {
    std::printf("[3] every FF8PSF *.psf converts\n");
    std::vector<fs::path> files;
    for (const auto& entry : fs::directory_iterator(fixtureDir)) {
      if (!entry.is_regular_file()) continue;
      if (entry.path().extension() != ".psf") continue;
      files.push_back(entry.path());
    }
    std::sort(files.begin(), files.end());
    check(files.size() >= 80, "the fixture set has the expected number of regular documents");
    int imported = 0;
    int withNotes = 0;
    int aliasesInlined = 0;
    int drumSongs = 0;
    int maxTracks = 0;
    int maxPrograms = 0;
    std::vector<std::string> failures;
    for (const auto& file : files) {
      Loaded song = loadSong(file);
      if (!song.ok) {
        failures.push_back(file.filename().string() + ": " + song.detail);
        continue;
      }
      ++imported;
      if (song.import.sequence.noteCount > 0) ++withNotes;
      if (song.import.stats.aliasJumps > 0) ++aliasesInlined;
      if (song.import.stats.drumNotes > 0) ++drumSongs;
      maxTracks = std::max(maxTracks, static_cast<int>(song.import.sequence.tracks.size()));
      if (song.import.bank.empty()) {
        failures.push_back(file.filename().string() + ": empty bank");
      }
      // THE PLAYER CONTRACT: any 0xF4 anywhere would switch the whole song to dynamic allocation, and
      // 0xEC would make the Player parse a drum kit out of a non-FF7 image. Neither may be emitted.
      // AND THE EXPORT CONTRACT: the FF7 host's articulation table is 128 records and an `0xA1` operand is
      // one byte, so every baked program number a converted sequence names must be below 128 - otherwise the
      // bank cannot be spliced into a host image and arranged mode cannot name an FF7 program.
      int maxA1 = -1;
      for (const auto& track : song.import.sequence.tracks) {
        for (const auto& e : track.events) {
          if (e.opcode == 0xA1 && e.operandBytes >= 1) maxA1 = std::max(maxA1, e.operand);
          if (e.opcode == 0xF4 || e.opcode == 0xF8 || e.opcode == 0xEC || e.opcode == 0xED) {
            failures.push_back(file.filename().string() + ": emitted forbidden opcode 0x" +
                               std::to_string(static_cast<int>(e.opcode)));
          }
        }
      }
      if (maxA1 >= 128) {
        failures.push_back(file.filename().string() + ": baked program " + std::to_string(maxA1) +
                           " is beyond the FF7 host's 128-record program space");
      }
      if (maxA1 >= song.import.stats.programs) {
        failures.push_back(file.filename().string() + ": baked program " + std::to_string(maxA1) +
                           " names no bank program (" + std::to_string(song.import.stats.programs) + ")");
      }
      maxPrograms = std::max(maxPrograms, maxA1);
      if (!song.import.sequence.diagnostics.empty() && song.import.sequence.tracks.empty()) {
        failures.push_back(file.filename().string() + ": no tracks after conversion");
      }
    }
    std::printf("  %d/%zu documents imported, %d with notes, %d alias inlining, %d with drums, max %d tracks, "
                "highest baked program %d\n",
                imported, files.size(), withNotes, aliasesInlined, drumSongs, maxTracks, maxPrograms);
    for (const auto& failure : failures) std::printf("  FAILED: %s\n", failure.c_str());
    check(failures.empty(), "every FF8 document opens and converts");
    check(imported == static_cast<int>(files.size()), "every document imported");
    check(withNotes == imported, "every imported document has notes");
    check(maxTracks <= 24, "no converted sequence exceeds the 24 static channels");
  }

  // --- [4] a drum-kit-only song -------------------------------------------------------------------
  {
    const fs::path file = fixtureDir / "908 Choir Chant.psf";
    if (fs::exists(file)) {
      std::printf("[4] 908 Choir Chant is all drum kit\n");
      Loaded song = loadSong(file);
      check(song.ok, "908 imports: " + song.detail);
      if (song.ok) {
        check(song.import.stats.drumNotes > 0, "908 produces drum notes");
        check(song.import.sequence.noteCount > 0, "908 produces notes");
        // The bank now imports EVERY real sample of the song and the two shared collections, so the
        // count is no longer "one per program": 908's 16 drum samples plus the shared library's 18 + 12.
        check(song.import.stats.samples >= 45,
              "908's bank carries its drum samples AND the shared global collection samples");
        std::set<int> arts(song.import.programArtIds.begin(), song.import.programArtIds.end());
        check(arts.size() == 16, "908's sixteen drum articulations are sixteen distinct recipes");
        check(song.import.bank.samples.size() > 300000,
              "908's bank carries the whole resident sample set (not one shared filler span)");
        const auto pcm = render(song.import.sequence, song.import.bank, 1.0);
        check(rms(pcm) > 500.0, "908 renders real audio (RMS well above the noise floor)");
        bool noDrumOpcode = true;
        for (const auto& track : song.import.sequence.tracks) {
          for (const auto& e : track.events) {
            if (e.opcode == 0xEC || e.opcode == 0xED) noDrumOpcode = false;
          }
        }
        check(noDrumOpcode, "908's drums are baked as programs, not 0xEC");
      }
    }
  }

  // --- [5] track consolidation ---------------------------------------------------------------------
  //
  // FF8 songs have more tracks than the 24 PS1 voices because its driver allocates voices dynamically.
  // A static conversion has to share channels between parts that never overlap; the handoff resets the
  // sticky per-voice state. 303 Movin' (31 tracks) and 412 Overture (27) fit this way, so they must keep
  // every track and produce no overlapping notes inside any output channel.
  {
    int fitting = 0;
    for (const char* name : {"303 Movin'.psf", "412 Overture.psf"}) {
      const fs::path file = fixtureDir / name;
      if (!fs::exists(file)) continue;
      std::printf("[5] %s consolidates its %s tracks\n", name, "many");
      Loaded song = loadSong(file);
      check(song.ok, std::string(name) + " imports: " + song.detail);
      if (!song.ok) continue;
      ++fitting;
      check(song.import.stats.mergedTracks > 0, std::string(name) + " merges parts onto shared channels");
      check(song.import.stats.mergedLanes <= 24, std::string(name) + " fits the 24 channels");
      check(song.import.stats.mergedLanes == static_cast<int>(song.import.sequence.tracks.size()),
            std::string(name) + " reports the channel count it produced");
      check(song.import.stats.droppedTracks == 0, std::string(name) + " keeps every source track");
      check(song.import.stats.sourceTracks ==
                song.import.stats.mergedTracks + song.import.stats.mergedLanes,
            std::string(name) + " accounts for every source track as a lane or a merged part");
      // NO OVERLAPPING NOTES INSIDE ONE CHANNEL - the safety property of the merge, checked on the real
      // output rather than trusted from the partition.
      bool noOverlap = true;
      bool resetsPresent = false;
      for (const auto& track : song.import.sequence.tracks) {
        std::vector<std::pair<std::int32_t, std::int32_t>> notes;
        for (const auto& e : track.events) {
          if (e.category == Category::Note) {
            notes.emplace_back(e.tick, e.tick + std::max<std::int32_t>(e.duration, 1));
          }
          if (e.opcode == 0xB3 || e.opcode == 0xC3) resetsPresent = true;
        }
        std::sort(notes.begin(), notes.end());
        for (std::size_t i = 1; i < notes.size(); ++i) {
          if (notes[i - 1].second > notes[i].first) noOverlap = false;
        }
      }
      check(noOverlap, std::string(name) + " has no overlapping notes inside a channel");
      check(resetsPresent, std::string(name) + " writes handoff resets (ADSR/reverb) between parts");
    }
    check(fitting > 0, "the fixture set has at least one song that consolidation can fit");
  }
  {
    // THE OPTION ITSELF: the same 32-track song (203 Martial Law) needs 31 non-overlapping channels, so
    // consolidation cannot fit it and the old busiest-24 fallback must still be reachable - and turning
    // the option off must be observably different from turning it on.
    const fs::path file = fixtureDir / "203 Martial Law.psf";
    if (fs::exists(file)) {
      std::printf("[5b] 203 Martial Law: dynamic-allocation case\n");
      Loaded merged = loadSong(file);
      akseq::codec::akao::Ff8ImportOptions noMerge;
      noMerge.mergeEmptyTracks = false;
      Loaded plain = loadSong(file, noMerge);
      check(merged.ok && plain.ok, "203 imports in both modes");
      if (merged.ok && plain.ok) {
        check(merged.import.stats.mergeFailed, "203's parts overlap too densely for a static merge");
        check(merged.import.sequence.tracks.size() == 24, "203 keeps 24 channels when merging cannot fit");
        check(merged.import.stats.droppedTracks > 0, "203 reports the tracks it could not place");
        check(plain.import.stats.mergedTracks == 0, "203 with consolidation off merges nothing");
        check(plain.import.sequence.tracks.size() == 24, "203 with consolidation off still stays at 24");
      }
    }
  }

  // --- [6] ORACLE: every sample the real driver keyed is imported, with its loop base ------------------
  //
  // The SSA/LSA register pairs below were measured on the real FF8 driver with the PSF-SPU-Player tracer
  // (docs/68 §68.8 records the command and the run). A sample the importer dropped, an address arithmetic
  // error, or a wrong loop base moves one of these addresses and fails here.
  {
    std::printf("[6] oracle: trace-keyed samples and loops are present in the synthesized bank\n");
    struct OracleCase {
      const char* file;
      const TraceKeyedSample* table;
      std::size_t count;
    };
    const OracleCase cases[] = {
        {"102 Balamb Garden.psf", kTrace102, std::size(kTrace102)},
        {"106 Find Your Way.psf", kTrace106, std::size(kTrace106)},
        {"908 Choir Chant.psf", kTrace908, std::size(kTrace908)},
    };
    for (const OracleCase& c : cases) {
      const fs::path file = fixtureDir / c.file;
      if (!fs::exists(file)) continue;
      std::printf("  %s\n", c.file);
      Loaded song = loadSong(file);
      check(song.ok, std::string(c.file) + " imports: " + song.detail);
      if (!song.ok) continue;
      check(song.import.samples.size() >= c.count,
            std::string(c.file) + " imports at least the driver-keyed sample count");
      checkTraceKeyed(song.import, c.table, c.count, c.file);
    }
  }

  // --- [7] THE PROGRAM TABLE IS GLOBAL, AND THE BAKED A1 NUMBERS NAME IT --------------------------------
  //
  // Each track's walk numbers its programs from zero in its own table; importFf8 merges them into one bank
  // table and MUST rewrite that track's A1 operands to the merged numbers. Measured on 102 before the fix:
  // 152 of 153 baked program changes named another track's program, i.e. most tracks played the wrong
  // sample. 106 keeps all 21 tracks (no merge, no drop), so output track i is source track i and the
  // comparison is exact. The `sourceTrackPrograms` table is the merge's own record of the first-use order,
  // which is exactly the order the A1 events appear in.
  {
    const fs::path file = fixtureDir / "106 Find Your Way.psf";
    if (fs::exists(file)) {
      std::printf("[7] 106 Find Your Way: track-local program numbers are globalised into the bank table\n");
      Loaded song = loadSong(file);
      check(song.ok, "106 imports: " + song.detail);
      if (song.ok) {
        check(song.import.sourceTrackPrograms.size() == song.import.stats.sourceTracks,
              "the source-track program table covers every source track");
        check(song.import.sequence.tracks.size() == song.import.sourceTrackPrograms.size(),
              "106 keeps every source track as its own converted track");
        bool allMatch = true;
        bool sawGlobalised = false;
        const std::size_t tracks = std::min(song.import.sequence.tracks.size(),
                                            song.import.sourceTrackPrograms.size());
        for (std::size_t t = 0; t < tracks; ++t) {
          // FIRST APPEARANCE ORDER. A track re-selects programs as its key moves between regions, so the A1
          // stream repeats; the walk's own table records each program's FIRST use, which is the order the
          // first appearances must follow.
          std::vector<int> firstSeen;
          std::set<int> seen;
          for (const auto& e : song.import.sequence.tracks[t].events) {
            if (e.opcode != 0xA1 || e.operandBytes < 1) continue;
            if (seen.insert(e.operand).second) firstSeen.push_back(e.operand);
          }
          const std::vector<int>& expected = song.import.sourceTrackPrograms[t];
          if (firstSeen != expected) {
            allMatch = false;
            std::printf("  track %zu A1 first use [", t);
            for (int p : firstSeen) std::printf(" %d", p);
            std::printf(" ] != bank table [");
            for (int p : expected) std::printf(" %d", p);
            std::printf(" ]\n");
          }
          for (std::size_t i = 0; i < expected.size(); ++i) {
            if (expected[i] != static_cast<int>(i)) sawGlobalised = true;
          }
        }
        check(allMatch, "every track's baked A1 numbers are the shared-bank programs its walk created");
        check(sawGlobalised, "at least one track's program numbers needed globalising (the pre-fix defect)");
      }
    }
  }

  // --- [8] COUNTED LOOPS RE-ENTER AFTER THE LoopStart, NOT AT IT ---------------------------------------
  //
  // The driver's 0xC8 handler pushes the stream pointer AFTER the opcode. Re-entering at the 0xC8 pushed a
  // fresh frame every pass and inflated 110 Force Your Way to 2,856 s / 10,886 loop passes. The fixed
  // conversion is 315.78 s / 5,222 passes; the tag is 3:41 (221 s) and the documented loop-pass model says
  // the converted timeline can exceed it, so the bound is deliberately loose - it only has to fail on the
  // inflated form.
  {
    const fs::path file = fixtureDir / "110 Force Your Way.psf";
    if (fs::exists(file)) {
      std::printf("[8] 110 Force Your Way: hot counted loops do not inflate the timeline\n");
      Loaded song = loadSong(file);
      check(song.ok, "110 imports: " + song.detail);
      if (song.ok) {
        std::printf("  converted %.2f s, notes %d, loop passes %d\n", song.import.stats.sequenceSeconds,
                    song.import.stats.notes, song.import.stats.loopPasses);
        check(song.import.stats.sequenceSeconds < 400.0,
              "110's converted length is minutes, not the inflated ~2,856 s the at-the-C8 re-entry produced");
        check(song.import.stats.notes < 10000,
              "110's note count is the song, not the inflated 27,130 the at-the-C8 re-entry produced");
        check(song.import.stats.loopPasses < 6000,
              "110's counted-loop passes are the song's, not the inflated 10,886");
      }
    }
  }

  // --- [9] DRUM PITCH COMES FROM THE RECORD'S relative unity key ---------------------------------------
  //
  // The conversion emits a drum note at `record.relUnity`, because the converted FF7 articulation already
  // carries the art's unity key and pitch multiplier; the real driver pitches the hit from that byte.
  // 908's 16 chant records all have relUnity 53 against art unity 72 - the art-unity version played every
  // hit 19 semitones sharp (traced PITCH 1366 vs 4096). 318a's record 59 (art 64, relUnity 65, art unity
  // 72) is the same defect at 7 semitones.
  {
    const fs::path file = fixtureDir / "908 Choir Chant.psf";
    if (fs::exists(file)) {
      std::printf("[9] 908 Choir Chant: drum notes are emitted at the record's relUnity\n");
      Loaded song = loadSong(file);
      check(song.ok, "908 imports: " + song.detail);
      if (song.ok) {
        check(song.import.drums.size() >= 16, "908's drum kit table is exposed");
        std::map<int, int> relUnityByArt;
        int recordsWithUnityMismatch = 0;
        for (const auto& drum : song.import.drums) {
          if (drum.art == 0 && drum.relUnity == 0) continue;  // padding slot
          relUnityByArt[drum.art] = drum.relUnity;
          const akseq::codec::akao::Ff8SampleOrigin* sample = nullptr;
          for (const auto& origin : song.import.samples) {
            for (int art : origin.arts) {
              if (art == drum.art) sample = &origin;
            }
          }
          if (sample != nullptr && sample->unityKey != drum.relUnity) ++recordsWithUnityMismatch;
        }
        check(recordsWithUnityMismatch >= 1,
              "908 has drum records whose relUnity differs from the art unity key (the pitch defect)");
        bool drumNotesAtRelUnity = true;
        int drumNotesChecked = 0;
        for (const auto& track : song.import.sequence.tracks) {
          int program = -1;
          for (const auto& e : track.events) {
            if (e.opcode == 0xA1 && e.operandBytes >= 1) program = e.operand;
            if (e.category != Category::Note || program < 0) continue;
            if (program >= static_cast<int>(song.import.programRow.size())) continue;
            if (song.import.programRow[static_cast<std::size_t>(program)] != 300) continue;
            const int art = program < static_cast<int>(song.import.programArtIds.size())
                                ? song.import.programArtIds[static_cast<std::size_t>(program)]
                                : -1;
            const auto it = relUnityByArt.find(art);
            if (it == relUnityByArt.end()) continue;
            ++drumNotesChecked;
            if (e.key != it->second) drumNotesAtRelUnity = false;
          }
        }
        check(drumNotesChecked > 0, "908's converted sequence has drum notes");
        check(drumNotesAtRelUnity,
              "every converted drum note is emitted at its record's relUnity, not the art's unity key");
      }
    }
  }

  // --- [10] EXPORT AGREEMENT: THE CONVERTED SEQUENCE AND THE SPLICED FF7 BANK --------------------------
  //
  // This is the end-to-end plan the shell uses (`MainWindow::psfExportTo` -> `exportSong` with a
  // `replaceBankInImage` rewrite) and it does not need the GUI:
  //   * CONVERT ORIGINAL: the exported sequence's baked programs are compacted to `max A1 + 1` records,
  //     spliced into the FF7 host image's own art table and sample section, and the rest of the host's
  //     record table is left intact (a zeroed tail crashed the real driver - see replaceBankInImage).
  //   * ARRANGE: the sequence's program numbers are rewritten to FF7 programs and NO bank is written.
  // The oracle run of the resulting files is docs/68's evidence; these checks fail if the plan regresses.
  {
    const fs::path hostFile = fixtureDir.parent_path() / "FF7PSF" / "101 The Prelude.minipsf";
    const fs::path file = fixtureDir / "102 Balamb Garden.psf";
    if (fs::exists(hostFile) && fs::exists(file)) {
      std::printf("[10] 102 Balamb Garden: export plan (sequence <-> FF7 host bank)\n");
      Loaded song = loadSong(file);
      check(song.ok, "102 imports for export: " + song.detail);
      auto hostChain = akseq::psf::loadChain(hostFile);
      check(hostChain.ok(), "the FF7 host container loads");
      bool hostFlatOk = false;
      akseq::psf::Program hostFlat;
      if (hostChain.ok()) {
        auto flat = akseq::psf::flatten(hostChain.value);
        hostFlatOk = flat.ok();
        if (flat.ok()) hostFlat = std::move(flat.value);
      }
      check(hostFlatOk, "the FF7 host flattens");
      if (song.ok && hostChain.ok() && hostFlatOk) {
        auto hostSeq = akseq::codec::akao::decode(hostFlat.image, hostFlat.loadVma);
        check(hostSeq.ok(), "the FF7 host carries a decodable sequence");
        if (hostSeq.ok()) {
          // THE EXPORTED SEQUENCE AND THE BANK MUST AGREE ON THE PROGRAM TABLE.
          int maxA1 = -1;
          for (const auto& track : song.import.sequence.tracks) {
            for (const auto& e : track.events) {
              if (e.opcode == 0xA1 && e.operandBytes >= 1) maxA1 = std::max(maxA1, e.operand);
            }
          }
          check(maxA1 >= 0, "102's converted sequence bakes program changes");
          const std::size_t programSpan = static_cast<std::size_t>(std::max(maxA1, 0) + 1);
          check(programSpan <= 128, "the program span a converted export needs fits the FF7 record table");
          const akseq::play::AkaoBank compact =
              akseq::play::compactBankForExport(song.import.bank, programSpan);
          check(!compact.empty(), "the imported bank compacts to the sequence's program span");
          check(compact.articulations.size() <= programSpan,
                "the compact bank keeps at most one articulation per program");
          // The oracle-image half of the plan: splice the compact bank into a COPY of the host image.
          std::vector<std::uint8_t> image = hostFlat.image;
          const auto hostBank = akseq::play::AkaoBank::find(image);
          check(hostBank.has_value(), "the FF7 host image carries a bank to replace");
          akseq::play::BankSplice splice;
          std::string spliceError;
          const bool spliced =
              hostBank.has_value() &&
              akseq::play::replaceBankInImage(image, compact, &splice, &spliceError);
          check(spliced, "the compact converted bank splices into the FF7 host image: " + spliceError);
          if (spliced) {
            const auto splicedBank = akseq::play::AkaoBank::find(image);
            check(splicedBank.has_value(), "the spliced image still carries a readable bank");
            if (splicedBank) {
              check(splice.recordsWritten == programSpan,
                    "the spliced table holds exactly the programs the sequence names");
              check(splicedBank->articulationCount() >= programSpan,
                    "the spliced bank exposes every baked program");
              bool addressesOk = true;
              for (std::size_t p = 0; p < programSpan && p < splicedBank->articulationCount(); ++p) {
                const auto art = splicedBank->articulationForProgram(static_cast<std::int32_t>(p));
                const auto& record = splicedBank->articulations[art];
                const std::uint32_t lo = splice.spuDest;
                const std::uint32_t hi = splice.spuDest + static_cast<std::uint32_t>(splice.sampleBytes);
                if (record.spuStart < lo || record.spuStart >= hi) addressesOk = false;
                if (record.spuLoop < lo || record.spuLoop > hi) addressesOk = false;
              }
              check(addressesOk, "every exported record's start/loop lands inside the spliced sample section");
              // THE HOST'S UNUSED RECORDS ARE KEPT, NOT ZEROED (the crash the oracle measured).
              check(splicedBank->articulationCount() >= hostBank->articulationCount(),
                    "the export keeps the host's unused record tail (a zeroed tail crashed the real driver)");
            }
          }
          // ARRANGED MODE: rewrite the sequence, do not touch the bank.
          akseq::codec::akao::Sequence arranged = song.import.sequence;
          std::map<int, int> mapping;
          if (!song.import.programRow.empty()) mapping[song.import.programRow[0]] = 7;
          const std::size_t rewritten =
              akseq::codec::akao::arrangeFf8SequenceOnFf7(arranged, song.import.programRow, mapping);
          check(rewritten > 0, "arrange rewrites the sequence's baked program changes");
          bool arrangedTargetsOk = true;
          int mappedCount = 0;
          for (std::size_t t = 0; t < arranged.tracks.size(); ++t) {
            int program = -1;
            for (std::size_t i = 0; i < arranged.tracks[t].events.size(); ++i) {
              const auto& e = arranged.tracks[t].events[i];
              const auto& orig = song.import.sequence.tracks[t].events[i];
              if (e.opcode == 0xA1 && e.operandBytes >= 1) {
                const int row = orig.operand < static_cast<int>(song.import.programRow.size())
                                    ? song.import.programRow[static_cast<std::size_t>(orig.operand)]
                                    : -1;
                const int want = (row == song.import.programRow[0]) ? 7 : (orig.operand & 0x7F);
                if (e.operand != want) arrangedTargetsOk = false;
                if (e.operand == 7) ++mappedCount;
                program = e.operand;
              }
              (void)program;
            }
          }
          check(arrangedTargetsOk, "arrange maps the chosen instrument row to its FF7 program and masks the rest");
          check(mappedCount > 0, "at least one program change actually took the mapped FF7 program");
          check(hostBank.has_value() && hostBank->articulationCount() > 0, "the arranged bank is the host's");
        }
      }
    } else {
      std::printf("  SKIP: FF7PSF/101 The Prelude.minipsf is not present\n");
    }
  }

  // --- [11] A TIE EXTENDS ITS NOTE ACROSS CONTROL EVENTS THAT SIT BETWEEN THEM ------------------------
  //
  // The user's report: "longer notes that appear to have manual volume settings applied cuts the note
  // prematurely ... an example is the FF8 demo song 'The Landing' (called 'The Landing (Alternate)'). The
  // first note is supposed to be much much longer." The raw stream of 901 track 3 is
  //   Note(96) + TieLen(72) + ([ExpressionFade, Tie(192)] x 5) + Tie(192) x 5 + Volume(0xA3) + Tie(48)
  // so the first note's written span is 2136 ticks. FF8 interleaves the fades with the ties (that is the
  // "manual volume settings" the user heard), and the old rule extended only when the LAST EMITTED event
  // was the note, so every tie after the first fade was dropped: the pad played 168 ticks (3.5 s).
  // Measured against the real driver with the PSF-SPU-Player tracer: it keys the pad (SSA 0x0B000, the
  // shared id5 strings sample) at 0.09 s and re-uses the voice at 43.8 s, i.e. ~44 s of note. 70 of the 86
  // FF8 documents contain ties separated from their note by control events.
  {
    const fs::path file = fixtureDir / "FF8 901 The Landing (Alternate).minipsf";
    if (fs::exists(file)) {
      std::printf("[11] 901 The Landing (Alternate): ties extend the note across interleaved controls\n");
      Loaded song = loadSong(file);
      check(song.ok, "901 imports: " + song.detail);
      if (song.ok && song.import.sequence.tracks.size() > 3) {
        const auto& track = song.import.sequence.tracks[3];
        const Event* first = nullptr;
        for (const auto& e : track.events) {
          if (e.category == Category::Note) {
            first = &e;
            break;
          }
        }
        check(first != nullptr, "901 track 3 has a note");
        if (first != nullptr) {
          check(first->tick == 0, "901's pad starts at tick 0");
          check(first->duration == 2136,
                "901's pad keeps the whole written span: 2136 ticks, not the 168 the adjacent-tie rule "
                "left (duration " + std::to_string(first->duration) + ")");
          check(first->deltaTime == 2136,
                "the image-less model gives the pad its whole span so the exporter can carry it (deltaTime " +
                    std::to_string(first->deltaTime) + ")");
          int controlsInside = 0;
          for (const auto& e : track.events) {
            if (e.category == Category::Control && e.tick > 0 && e.tick < first->duration) {
              ++controlsInside;
            }
          }
          check(controlsInside >= 5,
                "the stream really interleaves control events inside the pad's span (" +
                    std::to_string(controlsInside) + ")");
          // AND NO LATER NOTE ON THE TRACK STARTS INSIDE THE PAD'S SPAN, so the assertion above is the
          // note's duration and not a different note's.
          for (const auto& e : track.events) {
            if (e.category == Category::Note && &e != first) {
              check(e.tick >= 2136, "the next note on the pad's track starts after the pad ends");
              break;
            }
          }
        }
      }
    } else {
      std::printf("  SKIP: FF8PSF/FF8 901 The Landing (Alternate).minipsf is not present\n");
    }
  }

  std::printf("ff8_import: %d checks, %d failure(s)\n", g_checks, g_failures);
  return g_failures == 0 ? 0 : 1;
}


