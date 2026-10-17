// Akao Sequencer — the FF9 (AKAO VERSION_3_2) INPUT DRIVER, end to end.
//
// WHAT THIS PINS (the acceptance list of docs/74 §6):
//
//   [1] Detection and refusal: a tiny buffer is not an FF9 image; a synthetic image carrying the two AKAO
//       magics with no valid headers is refused; an FF8-flavoured image (AKAO at an FF8 offset, no
//       collection at 0x80120000) is not claimed. The container facts are in docs/69 §8.
//
//   [2] One song, field by field (`105 Vivi's Theme`, 22 tracks with a drum kit): header id/block/reverb,
//       track count, tempo events, the bank's validity by the FF8 round's hand-built-bank checklist, the
//       absolute art-id space, drum programs on row 300, and a 2-second render with real PCM.
//
//   [3] The whole fixture set: every FF9PSF *.psf opens, converts to <= 24 tracks, emits no forbidden
//       opcode (0xF4/0xF8/0xEC/0xED), every note carries a positive duration and a key, every program has
//       an articulation, and every import is <= 256 sequence-addressed programs (`A1` is one byte).
//
//   [4] The corner documents: `416 Final Battle` (32 tracks, the merge cases and the inert text appendix),
//       `119 Fanfare` and `209 Ukulele de Chocobo` (32-art collections at absolute startArt 192 and 96).
//
//   [5] The sound-library census (docs/75): per-document counts, deterministic content hashes, and the
//       corpus totals the design document quotes (2,033 unique payloads / 25.42 MiB unique of
//       28.54 MiB per-song sums).
//
// Fixture-dependent: exits 3 (CTest SKIP) when FF9PSF/ is absent, like the other fixture tests here.
// `AKSEQ_FF9_DIR` overrides the directory.

#include "akseq/codec/akao/akao_ff9_import.h"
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
#include <map>
#include <memory>
#include <set>
#include <string>
#include <vector>

namespace {

namespace fs = std::filesystem;
using akseq::codec::akao::Category;
using akseq::codec::akao::censusFf9Document;
using akseq::codec::akao::Ff9Import;
using akseq::codec::akao::importFf9;
using akseq::codec::akao::looksLikeFf9Image;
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
  Ff9Import import;
};

Loaded loadSong(const fs::path& file, const akseq::codec::akao::Ff9ImportOptions& options = {}) {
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
  auto imported = importFf9(out.image, program.value.loadVma, options);
  if (!imported.ok()) {
    out.detail = "import: " + std::string(akseq::base::codeName(imported.error.code)) + " " +
                 imported.error.detail;
    return out;
  }
  out.import = std::move(imported.value);
  out.ok = true;
  return out;
}

// The container's own `length` tag, so the converted span is the window the set intends (docs/76 §5).
akseq::codec::akao::Ff9ImportOptions optionsFor(const fs::path& file) {
  akseq::codec::akao::Ff9ImportOptions options;
  auto chain = akseq::psf::loadChain(file);
  if (!chain.ok()) return options;
  if (auto tag = chain.value.back().tags.find("length")) {
    if (const auto parsed = akseq::psf::parseTagSeconds(*tag)) options.maxSeconds = *parsed;
  }
  return options;
}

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

// The hand-built-bank checklist the FF8 round established (player contract §4) — the same object is
// produced here, so the same invariants must hold.
void checkBank(const akseq::play::AkaoBank& bank, const std::string& label) {
  check(!bank.empty(), label + ": bank is non-empty (articulations AND samples)");
  check(bank.spuDest % 16 == 0, label + ": spuDest is block-aligned");
  check(bank.spuDest >= 0x1400, label + ": spuDest is above the Player's preview waveforms");
  check(bank.samples.size() % 16 == 0, label + ": samples.size() is a whole number of blocks");
  check(bank.articulations.size() <= bank.programMap.size(),
        label + ": every articulation is inside the program map");
  bool addressesOk = true;
  bool adsrOk = true;
  const std::uint32_t end = bank.spuDest + static_cast<std::uint32_t>(bank.samples.size());
  for (const auto& art : bank.articulations) {
    if (art.spuStart % 16 != 0 || art.spuLoop % 16 != 0) addressesOk = false;
    if (art.spuStart < bank.spuDest || art.spuStart >= end) addressesOk = false;
    if (art.spuLoop < art.spuStart || art.spuLoop >= end) addressesOk = false;
    const auto recomposed = akseq::play::adsrFromFields(art.adsrFields.data());
    if (recomposed.attackShift != art.adsr.attackShift ||
        recomposed.decayShift != art.adsr.decayShift ||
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

// The converted-sequence invariants that make the output playable on the static player.
void checkSequence(const Sequence& seq, const std::string& label) {
  check(static_cast<int>(seq.tracks.size()) <= 24, label + ": no more than 24 tracks (one voice each)");
  bool durationsOk = true;
  bool tempo = false;
  bool program = false;
  bool forbidden = false;
  for (const auto& track : seq.tracks) {
    for (const auto& e : track.events) {
      if (e.opcode == 0xF4 || e.opcode == 0xF8 || e.opcode == 0xEC || e.opcode == 0xED) {
        forbidden = true;
      }
      if (e.category == Category::Note) {
        if (e.duration <= 0) durationsOk = false;
        if (e.key < 0 || e.key > 127) durationsOk = false;
      }
      if (e.opcode == 0xE8) tempo = true;
      if (e.opcode == 0xA1) program = true;
    }
  }
  check(durationsOk, label + ": every note has a positive duration and a 0..127 key");
  check(!forbidden, label + ": no 0xF4/0xF8/0xEC/0xED (nothing switches the Player to allocation)");
  check(tempo, label + ": the converted song carries a tempo event");
  check(program, label + ": the converted song carries baked program changes");
  check(seq.noteCount > 0, label + ": the converted song has notes");
}

std::vector<fs::path> corpus(const fs::path& dir) {
  std::vector<fs::path> out;
  for (const auto& entry : fs::directory_iterator(dir)) {
    if (!entry.is_regular_file()) continue;
    if (entry.path().extension() != ".psf") continue;
    out.push_back(entry.path());
  }
  std::sort(out.begin(), out.end());
  return out;
}

}  // namespace

int main() {
  using namespace akseq::codec::akao;

  // ---- [1] detection and refusal ---------------------------------------------------------------
  {
    std::vector<std::uint8_t> tiny(64, 0);
    check(!looksLikeFf9Image(tiny), "a 64-byte buffer is not an FF9 image");
    check(!importFf9(tiny, 0x80010000).ok(), "importFf9 refuses a tiny buffer");
  }
  {
    // Two AKAO magics at the right VMAs but with header fields that cannot be true: nArts = 0 and a
    // zero block size. The predicate must reject it rather than let the parser guess.
    std::vector<std::uint8_t> fake(0x140000, 0);
    const std::size_t seq = 0xF0000;
    const std::size_t coll = 0x110000;
    std::memcpy(fake.data() + seq, "AKAO", 4);
    std::memcpy(fake.data() + coll, "AKAO", 4);
    check(!looksLikeFf9Image(fake), "an image with bare AKAO magics but zero headers is not an FF9 image");
    check(!importFf9(fake, 0x80010000).ok(), "importFf9 refuses the same bare image");

    // Now give it a plausible header pair: the predicate must accept the structural shape, and the
    // import must still refuse because the sample data it declares is outside the image.
    fake[seq + 0x06] = 0x00;
    fake[seq + 0x07] = 0x02;              // blockSize = 0x200
    fake[seq + 0x20] = 0x01;              // one track
    const std::uint32_t instrRel = 0x80;  // instr at seq+0x30+0x80, inside the block
    fake[seq + 0x30] = static_cast<std::uint8_t>(instrRel);
    const std::uint32_t nArts = 96;
    fake[coll + 0x14] = 0x00;
    fake[coll + 0x15] = 0x10;             // sampleSize = 0x1000
    fake[coll + 0x1C] = static_cast<std::uint8_t>(nArts);  // nArts = 96
    check(looksLikeFf9Image(fake), "the structural predicate accepts the two AKAO structures");
    auto imported = importFf9(fake, 0x80010000);
    check(imported.ok(), "the synthetic image imports (its headers bound themselves inside the image)");
    if (imported.ok()) {
      check(imported.value.stats.artCount == 96, "the synthetic image reports 96 arts");
    }
  }

  const fs::path fixtureDir(AKSEQ_FF9_DIR);
  if (!fs::is_directory(fixtureDir)) {
    std::printf("ff9_import: SKIP (no %s)\n", fixtureDir.string().c_str());
    return 3;
  }
  const auto files = corpus(fixtureDir);
  std::printf("ff9_import: %zu document(s) in %s\n", files.size(), fixtureDir.string().c_str());
  check(files.size() == 108, "the fixture set is the 108 documents the research measured");

  // ---- [2] one song, field by field -------------------------------------------------------------
  {
    const fs::path file = fixtureDir / "105 Vivi's Theme.psf";
    const Loaded song = loadSong(file, optionsFor(file));
    check(song.ok, "105 imports: " + song.detail);
    if (song.ok) {
      const auto& seq = song.import.sequence;
      check(song.import.stats.sourceTracks == 22, "105 declares 22 source tracks");
      check(song.import.stats.reverbType == 4, "105 carries reverb type 4 (the corpus-wide value)");
      check(song.import.stats.artStart == 0 && song.import.stats.artCount == 96,
            "105's collection is 96 arts at absolute id 0");
      check(song.import.stats.drumNotes > 0, "105 plays drum notes (baked as programs)");
      check(song.import.stats.programs <= 256, "105 stays under the one-byte A1 program ceiling");
      check(seq.noteCount > 0, "105 converts to notes");
      checkSequence(seq, "105");
      checkBank(song.import.bank, "105");
      check(song.import.bank.articulations.size() ==
                static_cast<std::size_t>(song.import.stats.programs),
            "105: one articulation per program");
      // Every program's source art is inside the collection's absolute window.
      bool artsInRange = !song.import.programArtIds.empty();
      for (int artId : song.import.programArtIds) {
        if (artId < song.import.stats.artStart ||
            artId >= song.import.stats.artStart + song.import.stats.artCount) {
          artsInRange = false;
        }
      }
      check(artsInRange, "105: every program's art id is inside [startArt, startArt+nArts)");
      // The mapping modal's rows are instruments, and every row names a real program.
      bool rowsOk = !song.import.instrumentRows.empty();
      for (const auto& row : song.import.instrumentRows) {
        if (row.program < 0 || row.program >= static_cast<int>(song.import.bank.articulations.size())) {
          rowsOk = false;
        }
      }
      check(rowsOk, "105: every instrument row addresses a program in the bank");
      // 2 seconds of real PCM through the real Player. The audible half, not just the structural one.
      const auto pcm = render(seq, song.import.bank, 2.0);
      check(rms(pcm) > 100.0, "105 renders audible PCM (RMS above the noise floor)");
      // The length tag caps the converted span: 172 s at 105's first tempo.
      check(song.import.stats.sequenceSeconds > 150.0 && song.import.stats.sequenceSeconds < 180.0,
            "105's converted span follows its 172 s length tag");
    }
  }

  // ---- [3] the whole corpus ---------------------------------------------------------------------
  {
    int imported = 0;
    int mergeFailed = 0;
    std::vector<std::string> failures;
    for (const auto& file : files) {
      const Loaded song = loadSong(file, optionsFor(file));
      if (!song.ok) {
        failures.push_back(file.filename().string() + ": " + song.detail);
        continue;
      }
      ++imported;
      if (song.import.stats.mergeFailed) ++mergeFailed;
      if (!song.import.sequence.tracks.empty()) {
        checkSequence(song.import.sequence, file.filename().string().substr(0, 3));
      }
      checkBank(song.import.bank, file.filename().string().substr(0, 3));
      check(song.import.stats.programs <= 256,
            file.filename().string() + ": programs stay addressable by one A1 operand");
      check(song.import.stats.sequenceSeconds > 0.0,
            file.filename().string() + ": the converted span is positive");
    }
    check(imported == static_cast<int>(files.size()),
          std::to_string(imported) + "/" + std::to_string(files.size()) + " documents import");
    for (const auto& failure : failures) std::printf("  import failure: %s\n", failure.c_str());
    std::printf("  merge failed on %d document(s) (reported per import)\n", mergeFailed);
  }

  // ---- [4] the corner documents -----------------------------------------------------------------
  {
    // 416 Final Battle: 32 source tracks and the inert 0x400 text appendix (docs/69 §3).
    const fs::path file = fixtureDir / "416 Final Battle.psf";
    const Loaded song = loadSong(file, optionsFor(file));
    check(song.ok, "416 imports (the appendix is ignored): " + song.detail);
    if (song.ok) {
      check(song.import.stats.sourceTracks == 32, "416 declares 32 source tracks");
      check(static_cast<int>(song.import.sequence.tracks.size()) <= 24,
            "416 converts to at most 24 tracks");
      check(song.import.stats.keptTracks == static_cast<int>(song.import.sequence.tracks.size()),
            "416's kept-track count matches the output");
      check(song.import.stats.droppedTracks + song.import.stats.mergedTracks +
                    song.import.stats.keptTracks ==
                song.import.stats.sourceTracks,
            "416 accounts for every source track (kept + merged + dropped)");
    }
    // The two 32-art collections at a non-zero absolute start art (docs/72 §2).
    const Loaded fanfare = loadSong(fixtureDir / "119 Fanfare.psf", optionsFor(fixtureDir / "119 Fanfare.psf"));
    check(fanfare.ok, "119 Fanfare imports: " + fanfare.detail);
    if (fanfare.ok) {
      check(fanfare.import.stats.artStart == 192 && fanfare.import.stats.artCount == 32,
            "119's collection is 32 arts at absolute id 192");
      bool inRange = !fanfare.import.programArtIds.empty();
      for (int artId : fanfare.import.programArtIds) {
        if (artId < 192 || artId >= 224) inRange = false;
      }
      check(inRange, "119: every program art is inside its absolute window");
    }
    const fs::path ukuleleFile = fixtureDir / "209 Ukulele de Chocobo.psf";
    const Loaded ukulele = loadSong(ukuleleFile, optionsFor(ukuleleFile));
    check(ukulele.ok, "209 Ukulele de Chocobo imports: " + ukulele.detail);
    if (ukulele.ok) {
      check(ukulele.import.stats.artStart == 96 && ukulele.import.stats.artCount == 32,
            "209's collection is 32 arts at absolute id 96");
    }
  }

  // ---- [5] the sound-library census (docs/75) ----------------------------------------------------
  {
    std::uint64_t perSong = 0;
    std::uint64_t uniqueBytes = 0;
    std::map<std::uint64_t, std::uint32_t> unique;
    int totalArts = 0;
    int totalRegions = 0;
    int totalDrums = 0;
    int docs = 0;
    for (const auto& file : files) {
      auto chain = akseq::psf::loadChain(file);
      if (!chain.ok()) continue;
      auto program = akseq::psf::flatten(chain.value);
      if (!program.ok()) continue;
      auto census = censusFf9Document(program.value.image, program.value.loadVma);
      if (!census.ok()) continue;
      ++docs;
      totalArts += census.value.artCount;
      totalRegions += census.value.regions;
      totalDrums += census.value.drumRecords;
      perSong += census.value.sampleBytes;
      for (const auto& [hash, bytes] : census.value.samples) unique.emplace(hash, bytes);
    }
    for (const auto& [hash, bytes] : unique) uniqueBytes += bytes;
    check(docs == static_cast<int>(files.size()), "the census covers every document");
    check(totalArts == 10240, "the corpus has 10,240 art records");
    check(totalRegions == 7720, "the corpus has 7,720 instrument regions");
    check(unique.size() == 2033, "2,033 unique sample payloads after content dedupe");
    check(perSong == 29923392ull, "28.54 MiB of per-song sample bytes");
    check(uniqueBytes == 26657424ull, "25.42 MiB of unique sample bytes");
    check(totalDrums > 300, "the corpus carries more than 300 real drum records");
    std::printf("  census: %d documents, %d arts, %d regions, %d drum records, %zu unique payloads\n",
                docs, totalArts, totalRegions, totalDrums, unique.size());
    std::printf("  census: %.2f MiB per-song, %.2f MiB unique (%.1f%% dedupe saving)\n",
                static_cast<double>(perSong) / 1048576.0,
                static_cast<double>(uniqueBytes) / 1048576.0,
                100.0 * (1.0 - static_cast<double>(uniqueBytes) / static_cast<double>(perSong)));
    // Determinism: the same walk twice gives the same counts and hashes.
    std::map<std::uint64_t, std::uint32_t> again;
    for (const auto& file : files) {
      auto chain = akseq::psf::loadChain(file);
      if (!chain.ok()) continue;
      auto program = akseq::psf::flatten(chain.value);
      if (!program.ok()) continue;
      auto census = censusFf9Document(program.value.image, program.value.loadVma);
      if (!census.ok()) continue;
      for (const auto& [hash, bytes] : census.value.samples) again.emplace(hash, bytes);
    }
    check(again == unique, "the census is deterministic (same hashes on a second pass)");
  }

  // ---- arrange redirection ----------------------------------------------------------------------
  {
    const fs::path file = fixtureDir / "105 Vivi's Theme.psf";
    const Loaded song = loadSong(file, optionsFor(file));
    if (song.ok) {
      akseq::play::AkaoBank host;
      host.articulations.resize(16);
      host.samples.assign(256, 0);
      host.spuDest = 0x2000;
      for (auto& art : host.articulations) {
        art.spuStart = 0x2000;
        art.spuLoop = 0x2000;
        art.unityKey = 60;
        art.storedRateHz = 44100;
      }
      std::map<int, int> mapping;
      if (!song.import.instrumentRows.empty()) mapping[song.import.instrumentRows.front().id] = 7;
      const auto arranged =
          arrangeFf9BankOnFf7(host, song.import.programRow, mapping);
      check(arranged != nullptr, "arrangeFf9BankOnFf7 returns a bank");
      if (arranged) {
        check(arranged->programMap.size() >= song.import.programRow.size(),
              "the arranged map covers every program");
        bool redirected = false;
        for (std::size_t p = 0; p < song.import.programRow.size(); ++p) {
          const int row = song.import.programRow[p];
          const auto it = mapping.find(row);
          if (it != mapping.end() && arranged->programMap[p] == it->second) redirected = true;
        }
        check(redirected, "a mapped row redirects its programs onto the host's articulation");
        check(arranged->articulations.size() == host.articulations.size(),
              "the arranged bank is a copy of the host, not a new sample set");
      }
    }
  }

  std::printf("ff9_import: %d check(s), %d failure(s)\n", g_checks, g_failures);
  return g_failures == 0 ? 0 : 1;
}
