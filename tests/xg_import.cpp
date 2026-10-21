// Akao Sequencer — the Xenogears SMD/WDS input driver's tests.
//
// Three layers, in the order a regression would break them:
//
//   1. FIXTURE-FREE: a synthetic SMD+WDS image built in memory. It pins the container assumptions, the
//      little-endian header, the dispatch widths, the note encoding, the loop pair (C8/CA), the WDS
//      record/ADSR composition, the program bake and the effect-op emission without needing a fixture.
//   2. CORPUS: all 46 XGPSX PSFs decode, and their note/track totals match the docs/118 §8 census
//      (71,956 notes, 892 tracks; the named songs pin the per-file numbers). Skipped with exit 3 when
//      the fixture directory is absent, like the other fixture-backed suites.
//   3. LAWS: the measured conversions docs/118 §7/§11 asserts as constants (tempo 1.2236·operand,
//      volume→A3, velocity→A8, pan→AA, bend baked into keys, ADSR field re-encode), plus a render so
//      "the converted model makes sound" is measured and not assumed.
#include "akseq/codec/smd/smd_import.h"

#include "akseq/codec/akao/akao_effect_map.h"  // kFf7TempoDivisor
#include "akseq/play/akao_bank.h"
#include "akseq/play/player.h"
#include "akseq/psf/psf_file.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <memory>
#include <span>
#include <string>
#include <vector>

namespace fs = std::filesystem;
using akseq::codec::akao::Category;
using akseq::codec::smd::XgImport;
using akseq::codec::smd::XgImportOptions;

namespace {

int g_checks = 0;
int g_failures = 0;

void check(bool condition, const std::string& what) {
  ++g_checks;
  if (!condition) {
    ++g_failures;
    std::printf("  FAIL %s\n", what.c_str());
  }
}

void put16(std::vector<std::uint8_t>& image, std::size_t at, std::uint16_t value) {
  image[at] = static_cast<std::uint8_t>(value & 0xFF);
  image[at + 1] = static_cast<std::uint8_t>(value >> 8);
}

void put32(std::vector<std::uint8_t>& image, std::size_t at, std::uint32_t value) {
  for (int i = 0; i < 4; ++i) image[at + static_cast<std::size_t>(i)] = static_cast<std::uint8_t>(value >> (8 * i));
}

// A minimal flattened text image at 0x80010000: one SMD bank at text 0xF0000 and one real WDS bank at
// text 0x170000 (plus the driver's own template header at 0x40940, which the importer must ignore).
std::vector<std::uint8_t> syntheticImage() {
  constexpr std::size_t kText = 0x180000;
  std::vector<std::uint8_t> image(kText, 0);
  constexpr std::size_t kSmd = 0xF0000;
  constexpr std::size_t kWds = 0x170000;
  constexpr std::size_t kTemplate = 0x40940;
  // The driver template: bank 251 with one empty record and a 0x30-byte zero sample section.
  const char* wds = "wds ";
  std::memcpy(image.data() + kTemplate, wds, 4);
  put32(image, kTemplate + 0x08, 0x40);
  put32(image, kTemplate + 0x10, 0x40);
  put32(image, kTemplate + 0x14, 0x30);
  put32(image, kTemplate + 0x18, 0x40);
  put32(image, kTemplate + 0x1C, 0);
  put32(image, kTemplate + 0x20, 251);
  put32(image, kTemplate + 0x28, 0x12000);

  // ---- the SMD bank: 3 tracks. Track 0: conductor (tempo 0x44, 4/4) then end. Track 1: loop point,
  // one note, rest, end. Track 2: the OCTAVE-IN-REPEAT regression (see below). ----
  const std::size_t headerBytes = 0x22 + 3 * 2;  // pointer table for 3 tracks
  const std::size_t titlePtr = headerBytes + 2;
  const char* title = "test";
  const std::size_t titleBytes = 5;
  const std::size_t percPtr = titlePtr + titleBytes;
  const std::size_t track0 = percPtr;
  const std::uint8_t track0Bytes[] = {0xA0, 0x44, 0x97, 0x04, 0x04, 0x90};
  const std::size_t track1 = track0 + sizeof(track0Bytes);
  const std::uint8_t track1Bytes[] = {
      0x91,              // loop point
      0x94, 0x04,        // octave 4
      0x64, 0x00, 0x0C,  // note: velocity 100, data 0 -> key 48, duration table[0]=0, explicit 12
      0x80, 0x0C,        // rest 12
      0x90,              // end (infinite loop because 0x91 was set)
  };
  // THE DRIVER'S LOOP RECORD SAVES THE OCTAVE BASE, so a `0x95 OCTUP` inside a counted repeat must be
  // undone on every loop-back: the three body passes all produce the SAME key, and the post-loop note
  // keeps the octave the last pass left (the driver's exit path does not restore it). A walker that
  // carries the octave across repeats produces 48, 60, 72 and 84 here — the user's "octaves either
  // progressively get higher or lower" bug — so this fixture is the regression test for it.
  const std::size_t track2 = track1 + sizeof(track1Bytes);
  const std::uint8_t track2Bytes[] = {
      0x98, 0x03,        // repeat the body 3 times
      0x95,              // octave UP inside the body (must be undone by the repeat)
      0x64, 0x00, 0x0C,  // note: octave 4 -> key 48, duration 12
      0x99,              // repeat end
      0x64, 0x00, 0x0C,  // post-loop note: octave 4 in force -> key 48
      0x90,              // end
  };
  const std::size_t length = track2 + sizeof(track2Bytes);
  std::memcpy(image.data() + kSmd, "smds", 4);
  put16(image, kSmd + 0x04, 0x1234);
  put16(image, kSmd + 0x08, static_cast<std::uint16_t>(length));
  put16(image, kSmd + 0x0A, 0);
  put16(image, kSmd + 0x0C, 0x0101);
  put16(image, kSmd + 0x10, 0);
  put16(image, kSmd + 0x12, 0x0102);
  image[kSmd + 0x14] = 3;  // tracks
  image[kSmd + 0x15] = 0;  // percussion count
  put16(image, kSmd + 0x16, 7);  // associated bank id
  put16(image, kSmd + 0x1E, static_cast<std::uint16_t>(titlePtr));
  put16(image, kSmd + 0x20, static_cast<std::uint16_t>(percPtr));
  put16(image, kSmd + 0x22, static_cast<std::uint16_t>(track0));
  put16(image, kSmd + 0x24, static_cast<std::uint16_t>(track1));
  put16(image, kSmd + 0x26, static_cast<std::uint16_t>(track2));
  // Title sits after the pointer table (two pad bytes first, as the real files do).
  std::memcpy(image.data() + kSmd + titlePtr, title, titleBytes);
  std::memcpy(image.data() + kSmd + track0, track0Bytes, sizeof(track0Bytes));
  std::memcpy(image.data() + kSmd + track1, track1Bytes, sizeof(track1Bytes));
  std::memcpy(image.data() + kSmd + track2, track2Bytes, sizeof(track2Bytes));

  // ---- the WDS bank: id 7, last instrument 0, one 16-byte record, one 3-block sample ----
  std::memcpy(image.data() + kWds, wds, 4);
  put32(image, kWds + 0x08, 0x40);
  put32(image, kWds + 0x10, 0x40);
  put32(image, kWds + 0x14, 0x30);
  put32(image, kWds + 0x18, 0x40);
  put32(image, kWds + 0x1C, 0);
  put32(image, kWds + 0x20, 7);
  put32(image, kWds + 0x28, 0x18000);
  std::size_t rec = kWds + 0x30;
  put32(image, rec + 0x00, 0);       // ptBody
  put16(image, rec + 0x04, 2);       // ptLoop -> byte 16 (the second block)
  image[rec + 0x06] = 0x80;          // fine tune
  image[rec + 0x07] = 0xF8;          // semitone -8 -> unity key 68
  put32(image, rec + 0x08, 0x0A7FFF00u);  // Ar 0, Dr 15, Sl 15, Sr 127, Rr 10
  put16(image, rec + 0x0C, 0x0731);       // Am 1, Sm 3, Rm 7
  image[rec + 0x0E] = 0x7F;
  image[rec + 0x0F] = 0x00;
  // Sample body: 16 zero marker bytes, then two ADPCM blocks; block 1 sets LOOP START (0x04).
  const std::size_t body = kWds + 0x40;
  image[body + 16 + 1] = 0x04;
  image[body + 32 + 1] = 0x03;
  return image;
}

// The model's tempo word -> BPM (docs/77 §2's FF7 law), for the measured-law assertion.
double bpmOfWord(std::uint16_t word) {
  return static_cast<double>(word) / akseq::codec::akao::kFf7TempoDivisor;
}

const akseq::codec::akao::Event* firstEvent(const akseq::codec::akao::Sequence& seq, std::uint8_t opcode) {
  for (const auto& track : seq.tracks) {
    for (const auto& event : track.events) {
      if (event.opcode == opcode) return &event;
    }
  }
  return nullptr;
}

int countEvents(const akseq::codec::akao::Sequence& seq, std::uint8_t opcode) {
  int count = 0;
  for (const auto& track : seq.tracks) {
    for (const auto& event : track.events) {
      if (event.opcode == opcode) ++count;
    }
  }
  return count;
}

// THE CORPUS KEY DIGEST. The round's Python walk implements the driver's octave save/restore (it is the
// reference that produced the corpus census); this is the same FNV-1a 64 over every note key in track
// order, so a walker that drifts the octave inside a repeat cannot pass the corpus check again. The
// expected constant was produced by `scratch/smdwds/scan_octave_repeat_bug.py`.
std::uint64_t noteKeyDigest(const akseq::codec::akao::Sequence& seq) {
  std::uint64_t hash = 0xCBF29CE484222325ull;
  for (const auto& track : seq.tracks) {
    for (const auto& event : track.events) {
      if (event.category != Category::Note) continue;
      const int key = event.key;
      hash ^= static_cast<std::uint64_t>(key & 0xFF);
      hash *= 0x100000001B3ull;
      hash ^= static_cast<std::uint64_t>((key >> 8) & 0xFF);
      hash *= 0x100000001B3ull;
    }
  }
  return hash;
}

int countNotes(const akseq::codec::akao::Sequence& seq) {
  int count = 0;
  for (const auto& track : seq.tracks) {
    for (const auto& event : track.events) {
      if (event.category == Category::Note) ++count;
    }
  }
  return count;
}

void fixtureFree() {
  std::printf("== fixture-free synthetic image ==\n");
  const auto image = syntheticImage();
  constexpr std::uint32_t kLoadVma = 0x80010000;
  check(akseq::codec::smd::looksLikeXgImage(image, kLoadVma), "detection accepts the synthetic SMD/WDS image");
  check(akseq::codec::smd::xgGameId(image, kLoadVma) == "xgpsx", "the game id is xgpsx");
  check(akseq::codec::smd::xgInternalTitle(image, kLoadVma) == "test", "the internal SMD title is read");
  check(!akseq::codec::smd::looksLikeXgImage(std::span<const std::uint8_t>(), kLoadVma),
        "detection rejects an empty image");
  {
    // A template-only image must NOT be claimed: this is the bank-251 trap docs/118 §5 records.
    std::vector<std::uint8_t> templateOnly = image;
    for (std::size_t i = 0x170000; i < templateOnly.size(); ++i) templateOnly[i] = 0;
    check(!akseq::codec::smd::looksLikeXgImage(templateOnly, kLoadVma),
          "detection rejects a WDS template without a real song bank");
  }
  XgImportOptions options;
  auto imported = akseq::codec::smd::importXg(image, kLoadVma, options);
  check(imported.ok(), "the synthetic image imports");
  if (!imported.ok()) return;
  const XgImport& song = imported.value;
  check(song.stats.sourceTracks == 3, "three source tracks");
  check(song.sequence.tracks.size() == 3, "three model tracks");
  check(countNotes(song.sequence) == 5, "five notes (one looper, three repeated, one post-loop)");
  check(song.stats.loops == 1, "one infinite loop pair");
  check(song.sequence.reverbType == akseq::codec::psx::kPsxAkaoDefaultReverbType,
        "the synthetic image has no preset block, so the model takes the AKAO default template");
  {
    const auto profile = akseq::codec::smd::xgReverbProfile(image);
    check(!profile.found, "the preset probe reports no match for the synthetic image");
  }
  check(song.hasBank && song.bank.articulations.size() == 1, "one synthesised articulation");
  check(song.samples.size() == 1 && song.samples.front().bytes == 0x30, "the sample body is copied");
  check(song.samples.front().loops && song.samples.front().loopOffset == 16,
        "ptLoop is an 8-byte-unit offset from the sample start");
  check(song.samples.front().unityKey == 68 && song.samples.front().adsr1 == 0x00FF &&
            song.samples.front().adsr2 == 0x5FEA,
        "the WDS ADSR words compose exactly as the driver packs them");
  // The measured tempo law: BPM = 1.2236 * operand; the model stores word = BPM * 214.998204.
  const akseq::codec::akao::Event* tempo = firstEvent(song.sequence, 0xE8);
  check(tempo != nullptr, "the tempo command became 0xE8");
  if (tempo != nullptr) {
    check(std::abs(bpmOfWord(static_cast<std::uint16_t>(tempo->operand)) - 1.2236 * 0x44) < 0.5,
          "the tempo word follows the measured 1.2236*operand BPM law");
  }
  const akseq::codec::akao::Event* loop = firstEvent(song.sequence, 0xC8);
  check(loop != nullptr, "the loop start is a 0xC8");
  check(countEvents(song.sequence, 0xCA) == 1, "the loop end is a 0xCA");
  check(countEvents(song.sequence, 0xA0) == 3, "all three tracks end with 0xA0");

  // ---- the octave-in-repeat regression: all three body passes and the post-loop note are key 48 ----
  {
    std::vector<int> octaveKeys;
    for (const auto& event : song.sequence.tracks[2].events) {
      if (event.category == Category::Note) octaveKeys.push_back(event.key);
    }
    check(octaveKeys.size() == 4, "the repeat body's three passes and the post-loop note are modelled");
    check(octaveKeys == std::vector<int>({48, 48, 48, 48}),
          "0x95 inside a counted repeat is undone on every loop-back (no progressive octave drift)");
  }
  // The note's velocity is baked as A8 and the key as a note event (octave 4 + data 0).
  const akseq::codec::akao::Event* expression = firstEvent(song.sequence, 0xA8);
  check(expression != nullptr && expression->operand == 100, "velocity 100 becomes an A8 expression");
  const akseq::codec::akao::Event* note = nullptr;
  for (const auto& track : song.sequence.tracks) {
    for (const auto& event : track.events) {
      if (event.category == Category::Note) note = &event;
    }
  }
  check(note != nullptr && note->key == 48, "the note key is octave*12 + data/19");
}

struct CorpusCase {
  const char* file;
  int tracks;
  int notes;
};

const CorpusCase kCorpus[] = {
    {"103 Bonds of Sea and Fire.psf", 21, 1038},
    {"104 My Village is Number One.psf", 21, 3088},
    {"115a Leftovers from the Dreams of the Strong.psf", 22, 5067},
    {"119 Stage of Death.psf", 21, 2974},
    {"209 Flight.psf", 21, 4922},
    {"901 Nature.psf", 9, 162},
    {"903 Sewer.psf", 17, 319},
    {"904 Strong Wind.psf", 11, 10},
};

void corpus() {
  const fs::path dir = AKSEQ_XGPSX_DIR;
  if (!fs::exists(dir)) {
    std::printf("SKIP corpus: %s is absent\n", dir.string().c_str());
    std::exit(3);
  }
  std::printf("== corpus: %s ==\n", dir.string().c_str());
  int files = 0;
  int totalNotes = 0;
  int totalTracks = 0;
  int silentBanks = 0;
  std::vector<int> corpusWalkKeys;
  std::vector<fs::path> filesToCheck;
  for (const fs::directory_entry& entry : fs::directory_iterator(dir)) {
    if (entry.path().extension() == ".psf") filesToCheck.push_back(entry.path());
  }
  std::sort(filesToCheck.begin(), filesToCheck.end());  // the digest is order-sensitive
  for (const fs::path& file : filesToCheck) {
    auto chain = akseq::psf::loadChain(file);
    check(chain.ok(), "chain resolves: " + file.filename().string());
    if (!chain.ok()) continue;
    auto program = akseq::psf::flatten(chain.value);
    check(program.ok(), "flatten: " + file.filename().string());
    if (!program.ok()) continue;
    ++files;
    check(akseq::codec::smd::looksLikeXgImage(program.value.image, program.value.loadVma),
          "detection accepts " + file.filename().string());
    auto imported = akseq::codec::smd::importXg(program.value.image, program.value.loadVma);
    check(imported.ok(), "import: " + file.filename().string());
    if (!imported.ok()) continue;
    const XgImport& song = imported.value;
    check(song.sequence.reverbType == 3,
          "the driver-wide preset maps to AKAO Studio Large (type 3): " + file.filename().string());
    {
      // THE WALK ITSELF, not the converted model: the octave state is a walk property, and the model's
      // keys are changed by the percussion bake and transposition.
      const std::vector<int> keys =
          akseq::codec::smd::xgSourceNoteKeys(program.value.image, program.value.loadVma);
      corpusWalkKeys.insert(corpusWalkKeys.end(), keys.begin(), keys.end());
    }
    totalNotes += countNotes(song.sequence);
    totalTracks += static_cast<int>(song.sequence.tracks.size());
    if (song.bank.articulations.empty()) ++silentBanks;
    if (song.sequence.tracks.empty()) check(false, "tracks exist: " + file.filename().string());
  }
  check(files == 46, "46 files decoded");
  check(totalNotes == 71956, "census total: 71,956 notes");
  check(totalTracks == 892, "census total: 892 tracks");
  check(silentBanks == 0, "no song has an empty synthesized bank");
  // THE OCTAVE-IN-REPEAT REGRESSION, across the whole corpus. 38 of the 46 songs step the octave inside
  // a counted repeat, so a walker that carries the octave across repeats changes thousands of note keys;
  // this digest is the driver-faithful key sequence (octave saved at 0x98, restored on every 0x99
  // loop-back) and is what `scratch/smdwds/scan_octave_repeat_bug.py` emits from the round's reference
  // walk.
  check(corpusWalkKeys.size() == static_cast<std::size_t>(totalNotes),
        "the digest input is exactly the corpus note count");
  {
    std::uint64_t digest = 0xCBF29CE484222325ull;
    for (const int key : corpusWalkKeys) {
      digest ^= static_cast<std::uint64_t>(key & 0xFF);
      digest *= 0x100000001B3ull;
      digest ^= static_cast<std::uint64_t>((key >> 8) & 0xFF);
      digest *= 0x100000001B3ull;
    }
    constexpr std::uint64_t kDriverFaithfulDigest = 0x5383B6155B6071DAull;
    check(digest == kDriverFaithfulDigest,
          "the corpus note-key digest is the driver-faithful one (no octave drift across repeats)");
  }
  for (const CorpusCase& expected : kCorpus) {
    auto chain = akseq::psf::loadChain(dir / expected.file);
    if (!chain.ok()) {
      check(false, std::string("named song chain: ") + expected.file);
      continue;
    }
    auto program = akseq::psf::flatten(chain.value);
    auto imported = akseq::codec::smd::importXg(program.value.image, program.value.loadVma);
    check(imported.ok(), std::string("named song imports: ") + expected.file);
    if (!imported.ok()) continue;
    check(static_cast<int>(imported.value.sequence.tracks.size()) == expected.tracks,
          std::string("track count: ") + expected.file);
    check(countNotes(imported.value.sequence) == expected.notes,
          std::string("note count: ") + expected.file);
  }

  // ---- laws on a real song (103): every measured family must leave model events ----
  auto chain = akseq::psf::loadChain(dir / "103 Bonds of Sea and Fire.psf");
  auto program = akseq::psf::flatten(chain.value);
  auto imported = akseq::codec::smd::importXg(program.value.image, program.value.loadVma);
  if (imported.ok()) {
    const XgImport& song = imported.value;
    check(song.sequence.reverbType == 3, "103's reverb is Studio Large (AKAO type 3)");
    {
      const auto profile = akseq::codec::smd::xgReverbProfile(program.value.image);
      check(profile.found && profile.presetName == "Studio Large",
            "103's preset block is identified as the standard Studio Large preset");
      check(profile.akaoType == 3, "and it maps to AKAO template 3");
    }
    std::printf("  laws 103: vol=%d pan=%d adsr=%d reverb=%d bend=%d vibrato=%d programs=%d\n",
                song.stats.volumeEvents, song.stats.panEvents, song.stats.adsrEvents,
                song.stats.reverbEvents, song.stats.pitchBends, song.stats.vibratoCommands,
                song.stats.programSwitches);
    check(song.stats.volumeEvents > 0 && countEvents(song.sequence, 0xA3) > 0, "volume -> 0xA3");
    check(song.stats.panEvents > 0 && countEvents(song.sequence, 0xAA) > 0, "pan -> 0xAA");
    check(song.stats.adsrEvents > 0, "ADSR overrides are carried");
    check(song.stats.reverbEvents > 0 && countEvents(song.sequence, 0xC2) > 0, "reverb send -> 0xC2");
    check(song.stats.programSwitches > 0 && countEvents(song.sequence, 0xA1) > 0,
          "program changes are baked as 0xA1");
    check(song.stats.notes == 1038, "the exercised song's note count");
#ifndef AKSEQ_NO_CHIP
    akseq::play::PlayerOptions renderOptions;
    renderOptions.sampleRate = 44100;
    renderOptions.bank = std::make_shared<const akseq::play::AkaoBank>(song.bank);
    renderOptions.playbackSeconds = 2.0;
    renderOptions.loop = false;
    akseq::play::Player player(song.sequence, renderOptions);
    std::vector<std::int16_t> stereo(static_cast<std::size_t>(44100) * 2 * 2, 0);
    player.render(stereo.data(), 44100 * 2 / 2);
    std::int32_t peak = 0;
    for (const auto sample : stereo) peak = std::max(peak, std::abs(static_cast<std::int32_t>(sample)));
    std::printf("  render 103 peak=%d\n", peak);
    check(peak > 100, "the converted model renders sound (2 s, peak > 100)");
#endif
  }
}

}  // namespace

int main() {
  // Unbuffered: a crash must not swallow the progress line that localises it.
  std::setvbuf(stdout, nullptr, _IONBF, 0);
  std::printf("xg_import: start\n");
  fixtureFree();
  std::printf("xg_import: fixture-free done\n");
  corpus();
  std::printf("xg_import: %d checks, %d failure(s)\n", g_checks, g_failures);
  return g_failures == 0 ? 0 : 1;
}
