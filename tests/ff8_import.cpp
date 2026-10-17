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
#include <limits>
#include <memory>
#include <set>
#include <string>
#include <vector>

namespace {

namespace fs = std::filesystem;
using akseq::codec::akao::Category;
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

}  // namespace

int main() {
  std::printf("ff8_import: FF8 (VERSION_3_1) -> FF7 model + synthesized bank\n");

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
      for (const auto& track : song.import.sequence.tracks) {
        for (const auto& e : track.events) {
          if (e.opcode == 0xF4 || e.opcode == 0xF8 || e.opcode == 0xEC || e.opcode == 0xED) {
            failures.push_back(file.filename().string() + ": emitted forbidden opcode 0x" +
                               std::to_string(static_cast<int>(e.opcode)));
          }
        }
      }
      if (!song.import.sequence.diagnostics.empty() && song.import.sequence.tracks.empty()) {
        failures.push_back(file.filename().string() + ": no tracks after conversion");
      }
    }
    std::printf("  %d/%zu documents imported, %d with notes, %d alias inlining, %d with drums, max %d tracks\n",
                imported, files.size(), withNotes, aliasesInlined, drumSongs, maxTracks);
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

  std::printf("ff8_import: %d checks, %d failure(s)\n", g_checks, g_failures);
  return g_failures == 0 ? 0 : 1;
}
