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
#include <array>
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

// ---------------------------------------------------------------------------------------------------
// THE ENVELOPE BAKE, AS THE CONVERTED STREAM CARRIES IT
// ---------------------------------------------------------------------------------------------------
//
// The importer writes a note's instrument envelope as five FF7 control commands AFTER the `0xA1` that selects
// the instrument and BEFORE the note they apply to, in the bake's fixed order: 0xAD attack rate, 0xB7 attack
// mode, 0xB1 sustain rate, 0xBB sustain mode, 0xB2 release rate. This is that window, one entry per program
// change (the bake resets its envelope memory at every program change, so a cluster is always complete).
struct StreamEnvelope {
  int program = -1;
  int attackRate = -1;
  int attackMode = -1;
  int sustainRate = -1;
  int sustainMode = -1;
  int releaseRate = -1;
};

std::vector<StreamEnvelope> streamEnvelopes(const Sequence& sequence) {
  std::vector<StreamEnvelope> out;
  for (const auto& track : sequence.tracks) {
    bool inWindow = false;
    StreamEnvelope current;
    for (const auto& e : track.events) {
      if (e.opcode == 0xA1 && e.operandBytes >= 1) {
        inWindow = true;
        current = StreamEnvelope{};
        current.program = e.operand;
        continue;
      }
      if (!inWindow) continue;
      if (e.category == Category::Note) {
        out.push_back(current);
        inWindow = false;
        continue;
      }
      switch (e.opcode) {
        case 0xAD: current.attackRate = e.operand & 0x7F; break;
        case 0xB7: current.attackMode = e.operand & 0xFF; break;
        case 0xB1: current.sustainRate = e.operand & 0x7F; break;
        case 0xBB: current.sustainMode = e.operand & 0x07; break;
        case 0xB2: current.releaseRate = e.operand & 0x1F; break;
        default: break;
      }
    }
  }
  return out;
}

// Recompose the ADSR1/ADSR2 register pair from the eight AKAO fields. This is the driver's packing
// (`play::adsrFromFields`) written out independently, so a test never reads the production encoder's own
// answer back.
struct ComposedAdsr {
  std::uint16_t adsr1 = 0;
  std::uint16_t adsr2 = 0;
};

ComposedAdsr composedFromFields(const std::array<std::uint8_t, 8>& f) {
  ComposedAdsr r;
  r.adsr1 = static_cast<std::uint16_t>(((f[5] & 4u) ? 0x8000u : 0u) |
                                       (static_cast<std::uint16_t>(f[0] & 0x7Fu) << 8) |
                                       (static_cast<std::uint16_t>(f[1] & 0x0Fu) << 4) |
                                       static_cast<std::uint16_t>(f[2] & 0x0Fu));
  r.adsr2 = static_cast<std::uint16_t>(((f[6] & 4u) ? 0x8000u : 0u) |
                                       ((f[6] & 2u) ? 0x4000u : 0u) |
                                       (static_cast<std::uint16_t>(f[3] & 0x7Fu) << 6) |
                                       ((f[7] & 4u) ? 0x20u : 0u) |
                                       static_cast<std::uint16_t>(f[4] & 0x1Fu));
  return r;
}

// The model's four envelope fields for a composed register pair: exactly what the bake's five operands must
// carry. `attack` bit 7 = exponential attack (ADSR1 bit 15), sustainMode = ADSR2 bits 15/14 as 0/3/5/7,
// releaseRate = ADSR2 bits 0..4.
struct EnvelopeFields {
  int attack = 0;
  int sustainRate = 0;
  int sustainMode = 0;
  int releaseRate = 0;
};

EnvelopeFields fieldsOfComposed(std::uint16_t adsr1, std::uint16_t adsr2) {
  EnvelopeFields f;
  f.attack = (static_cast<int>((adsr1 >> 8) & 0x7F)) | ((adsr1 & 0x8000u) != 0 ? 0x80 : 0);
  f.sustainRate = static_cast<int>((adsr2 >> 6) & 0x7F);
  f.releaseRate = static_cast<int>(adsr2 & 0x1Fu);
  switch (adsr2 & 0xC000u) {
    case 0x4000u: f.sustainMode = 3; break;
    case 0x8000u: f.sustainMode = 5; break;
    case 0xC000u: f.sustainMode = 7; break;
    default: f.sustainMode = 0; break;
  }
  return f;
}

bool clusterMatches(const StreamEnvelope& cluster, const EnvelopeFields& want) {
  return cluster.attackRate == (want.attack & 0x7F) &&
         cluster.attackMode == ((want.attack & 0x80) != 0 ? 4 : 0) &&
         cluster.sustainRate == want.sustainRate && cluster.sustainMode == want.sustainMode &&
         cluster.releaseRate == want.releaseRate;
}

// THE FOUR ENVELOPE BYTES COMPOSED OVER THE ARTICULATION BASE, the arithmetic docs/62 section 9.3 records and
// the importer's `composeMelodicAdsr`/`composeDrumAdsr` implement (written out here independently).
ComposedAdsr composeRegionEnvelope(std::uint16_t artAdsr1, std::uint16_t artAdsr2,
                                   const akseq::codec::akao::SourceInstrumentRegion& region) {
  ComposedAdsr r;
  r.adsr1 = static_cast<std::uint16_t>((static_cast<std::uint16_t>(region.attack) << 8) |
                                       (artAdsr1 & 0x80FFu));
  std::uint16_t a2 = static_cast<std::uint16_t>(artAdsr2 & 0x2000u);
  const std::uint16_t modeBits = region.sustainMode == 3   ? 0x4000u
                                 : region.sustainMode == 5 ? 0x8000u
                                 : region.sustainMode == 7 ? 0xC000u
                                                           : 0u;
  a2 = static_cast<std::uint16_t>(a2 |
                                  ((static_cast<std::uint16_t>(region.sustainRate) & 0x7Fu) << 6) |
                                  modeBits |
                                  (static_cast<std::uint16_t>(region.releaseRate) & 0x1Fu));
  r.adsr2 = static_cast<std::uint16_t>(a2 | (artAdsr2 & 0x20u));
  return r;
}

ComposedAdsr composeDrumEnvelope(std::uint16_t artAdsr1, std::uint16_t artAdsr2,
                                 const akseq::codec::akao::SourceDrumRecord& record) {
  ComposedAdsr r;
  r.adsr1 = static_cast<std::uint16_t>((static_cast<std::uint16_t>(record.attack) << 8) |
                                       (artAdsr1 & 0x80FFu));
  std::uint16_t a2 = static_cast<std::uint16_t>(artAdsr2 & 0x2000u);
  const std::uint16_t modeBits = record.sustainMode == 3   ? 0x4000u
                                 : record.sustainMode == 5 ? 0x8000u
                                 : record.sustainMode == 7 ? 0xC000u
                                                           : 0u;
  a2 = static_cast<std::uint16_t>(a2 |
                                  ((static_cast<std::uint16_t>(record.sustainRate) & 0x7Fu) << 6) |
                                  modeBits |
                                  (static_cast<std::uint16_t>(record.releaseRate) & 0x1Fu));
  r.adsr2 = static_cast<std::uint16_t>(a2 | (artAdsr2 & 0x20u));
  return r;
}

// The articulation's OWN ADSR1/ADSR2 base words, from the import's source-sample exposure (the origin row
// whose `art` is this id). False when the id names only a filler alias - its own base words are not part of
// the exposed source data, so the source-level check skips it rather than inventing one.
bool sourceArtAdsr(const Ff8Import& song, int art, std::uint16_t* adsr1, std::uint16_t* adsr2) {
  for (const auto& origin : song.samples) {
    if (origin.art == art) {
      *adsr1 = origin.adsr1;
      *adsr2 = origin.adsr2;
      return true;
    }
  }
  return false;
}

// THE CONVERTED SEQUENCE'S ENVELOPE CLUSTERS, checked against the program's OWN composed register: the
// program's articulation is exactly the pair the bake is meant to reproduce, so composing the five operands
// over the three digits the sequence cannot carry (decay rate, sustain level, release mode) must give the
// articulation's register back. A revert of `hasEnvelope` writes no cluster at all (every field comparison
// then fails), and the completeness check below also fails on a cluster missing one of the five commands.
void checkEnvelopeClusters(const Ff8Import& song, const std::string& name) {
  const auto clusters = streamEnvelopes(song.sequence);
  int programChanges = 0;
  for (const auto& track : song.sequence.tracks) {
    for (const auto& e : track.events) {
      if (e.opcode == 0xA1 && e.operandBytes >= 1) ++programChanges;
    }
  }
  check(!clusters.empty(), name + ": the converted stream carries baked envelope clusters");
  check(static_cast<int>(clusters.size()) == programChanges,
        name + ": one envelope cluster per baked program change in the converted sequence (" +
            std::to_string(clusters.size()) + " clusters, " + std::to_string(programChanges) +
            " program changes; the import stats count " + std::to_string(song.stats.programSwitches) +
            " over every source track, including the ones consolidation dropped)");
  check(song.stats.bakedEnvelopeEvents >= 5 * static_cast<int>(clusters.size()),
        name + ": at least the five envelope commands per program change (" +
            std::to_string(song.stats.bakedEnvelopeEvents) + " events; a source ADSR command forces an extra "
            "rewrite of the field it edits)");
  int incomplete = 0;
  int mismatched = 0;
  for (const StreamEnvelope& cluster : clusters) {
    if (cluster.attackRate < 0 || cluster.attackMode < 0 || cluster.sustainRate < 0 ||
        cluster.sustainMode < 0 || cluster.releaseRate < 0) {
      ++incomplete;
      continue;
    }
    if (cluster.program < 0 || cluster.program >= static_cast<int>(song.bank.articulations.size())) {
      ++mismatched;
      continue;
    }
    const auto& fields = song.bank.articulations[static_cast<std::size_t>(cluster.program)].adsrFields;
    const ComposedAdsr composed = composedFromFields(fields);
    if (!clusterMatches(cluster, fieldsOfComposed(composed.adsr1, composed.adsr2))) {
      ++mismatched;
    }
  }
  check(incomplete == 0, name + ": every program change writes all five envelope commands (" +
                           std::to_string(incomplete) + " incomplete)");
  check(mismatched == 0, name + ": every baked envelope cluster reproduces its program's composed ADSR (" +
                             std::to_string(static_cast<int>(clusters.size()) - mismatched - incomplete) +
                             " checked, " + std::to_string(mismatched) + " mismatched)");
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

// Little-endian writers for the synthetic image. The format is byte-addressed, so the test assembles it
// the way the parser reads it rather than through a struct.
void put16(std::vector<std::uint8_t>& bytes, std::size_t at, std::uint16_t value) {
  bytes[at] = static_cast<std::uint8_t>(value & 0xFF);
  bytes[at + 1] = static_cast<std::uint8_t>(value >> 8);
}

void put32(std::vector<std::uint8_t>& bytes, std::size_t at, std::uint32_t value) {
  put16(bytes, at, static_cast<std::uint16_t>(value & 0xFFFF));
  put16(bytes, at + 2, static_cast<std::uint16_t>(value >> 16));
}

// A SYNTHETIC FF8 IMAGE: the smallest image that parses, carrying exactly the source data the
// source-instrument-set test pins - one key-split slot with two regions, one direct articulation, and a
// four-record drum kit. The layout follows the real image: base text at 0x80010000 (the driver's operand
// tables are read from the base program's VMAs), overlay and song at 0x80100000, the collection after
// the sequence block. The bytes are assembled explicitly so a field offset or field-order bug in the
// parser/exposure fails the exact assertions rather than a "some value was set" check.
struct SyntheticImage {
  std::vector<std::uint8_t> bytes;
  std::uint32_t vma = 0x80010000;
};

SyntheticImage makeSyntheticFf8Image() {
  constexpr std::size_t kOverlay = 0xF0000;        // VMA 0x80100000 in the flattened image
  constexpr std::size_t kSeq = kOverlay + 0x14;    // overlay descriptor puts the sequence at +0x14
  constexpr std::size_t kColl = kOverlay + 0x118;  // the 0x100-byte sequence block ends here
  constexpr std::size_t kInstr = kSeq + 0x90;      // instrRel 0x60 from seq+0x30
  constexpr std::size_t kRegions = kInstr + 0x20;  // slot 0's list (pointer 0)
  constexpr std::size_t kDrums = kSeq + 0xE0;      // drumRel 0xAC from seq+0x34
  constexpr std::size_t kTrack = kSeq + 0x70;      // track 0's pointer rel 0x30 from seq+0x40
  SyntheticImage image;
  image.bytes.assign(0xF0200, 0);
  auto& b = image.bytes;
  // The boot-patch marker `looksLikeFf8Image` keys on.
  std::memcpy(b.data() + 0x800, "FF8PATCH.EXE", std::strlen("FF8PATCH.EXE"));
  // The driver's operand-length / FE-width / delta tables at the VMAs the real base program holds them.
  b[0x416F8 + 1] = 2;     // 0xA1 ProgramChange: opcode + one operand
  b[0x41758 + 0x14] = 2;  // FE 14: opcode + sub + one slot byte
  b[0x41758 + 0x04] = 1;  // FE 04: opcode + sub, no payload
  constexpr std::uint16_t kDelta[11] = {192, 96, 48, 24, 12, 6, 3, 32, 16, 8, 4};
  for (std::size_t i = 0; i < 11; ++i) put16(b, 0x417D8 + i * 2, kDelta[i]);
  // Overlay descriptor: {2, 0x14, seqSize, seq-to-collection, collection size}.
  put32(b, kOverlay + 0x00, 2);
  put32(b, kOverlay + 0x04, 0x14);
  put32(b, kOverlay + 0x08, 0x104);
  put32(b, kOverlay + 0x0C, 0x118);
  put32(b, kOverlay + 0x10, 0xD0);
  // Sequence header.
  std::memcpy(b.data() + kSeq, "AKAO", 4);
  put16(b, kSeq + 0x04, 7);      // sequence id
  put16(b, kSeq + 0x06, 0x100);  // blockSize: the block ends where the collection begins
  put16(b, kSeq + 0x08, 4);      // reverb type
  put32(b, kSeq + 0x20, 0x1);    // one track
  put32(b, kSeq + 0x30, 0x60);   // instrument set at seq+0x90
  put32(b, kSeq + 0x34, 0xAC);   // drum kit at seq+0xE0
  put16(b, kSeq + 0x40, 0x30);   // track 0's stream at seq+0x70
  // The track: select slot 0, play a key in its first region; select direct art 5 and play again;
  // enter drum mode, play kit key 0; end.
  const std::uint8_t track[] = {0xFE, 0x14, 0x00, 0x0B, 0xA1, 0x05, 0x0B, 0xFE, 0x04, 0x00, 0xA0};
  std::memcpy(b.data() + kTrack, track, sizeof(track));
  // The instrument set: slot 0 only, its region list at instr+0x20, terminated by an all-zero record.
  put16(b, kInstr, 0x0000);
  for (int slot = 1; slot < 16; ++slot) put16(b, kInstr + static_cast<std::size_t>(slot) * 2, 0xFFFF);
  const std::uint8_t region0[] = {1, 0, 63, 5, 7, 3, 9, 100};  // art lo hi attack sr sm rr vol
  const std::uint8_t region1[] = {2, 64, 127, 6, 8, 5, 10, 110};
  std::memcpy(b.data() + kRegions, region0, sizeof(region0));
  std::memcpy(b.data() + kRegions + 8, region1, sizeof(region1));
  // The drum kit: four raw records (the collection follows immediately, so the table is exactly four).
  const std::uint8_t drums[4][8] = {
      {3, 53, 4, 5, 3, 6, 100, 0xC1},  // art relUnity attack sr sm rr attenuation pan/reverb
      {4, 60, 7, 9, 5, 11, 90, 0x7F},
      {5, 62, 8, 10, 7, 12, 80, 0x40},
      {6, 64, 9, 11, 3, 13, 70, 0x00},
  };
  std::memcpy(b.data() + kDrums, drums, sizeof(drums));
  // The song collection: eight art records, all one sample span, so every art the track names resolves.
  std::memcpy(b.data() + kColl, "AKAO", 4);
  put32(b, kColl + 0x04, 0);       // collection id
  put32(b, kColl + 0x10, 0x3000);  // SPU destination
  put32(b, kColl + 0x14, 0x10);    // sample-data size: one 16-byte block
  put32(b, kColl + 0x18, 0);       // start art id
  put32(b, kColl + 0x1C, 8);       // art count
  for (int art = 0; art < 8; ++art) {
    const std::size_t at = kColl + 0x40 + static_cast<std::size_t>(art) * 0x10;
    put32(b, at + 0x00, 0);       // sample start, relative to the collection's SPU destination
    put32(b, at + 0x04, 0);       // loop start
    put16(b, at + 0x08, 0);       // pitch multiplier
    put16(b, at + 0x0A, 60);      // unity key
    put16(b, at + 0x0C, 0x00FF);  // ADSR1 base
    put16(b, at + 0x0E, 0x5FC7);  // ADSR2 base
  }
  for (std::size_t i = 0; i < 0x10; ++i) b[kColl + 0xC0 + i] = static_cast<std::uint8_t>(0x11 * (i + 1));
  return image;
}

const akseq::codec::akao::SourceInstrument* findSourceInstrument(
    const akseq::codec::akao::SourceInstrumentSet& set, int row) {
  for (const auto& instrument : set.instruments) {
    if (instrument.row == row) return &instrument;
  }
  return nullptr;
}

const akseq::codec::akao::Ff8InstrumentRow* findInstrumentRow(const Ff8Import& song, int id) {
  for (const auto& row : song.instrumentRows) {
    if (row.id == id) return &row;
  }
  return nullptr;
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

  // --- [1b] the source instrument set, from a synthetic image ------------------------------------
  //
  // Exact row ids, labels, region bytes and drum bytes without a fixture: the synthetic image carries
  // one key-split slot (two regions), one direct articulation and a four-record kit. A transposed field,
  // a dropped region or an off-by-one row id fails one of these checks.
  {
    std::printf("[1b] a synthetic FF8 image: the source instrument set\n");
    const SyntheticImage synth = makeSyntheticFf8Image();
    check(looksLikeFf8Image(synth.bytes), "the synthetic image carries the FF8 boot marker");
    const auto imported = importFf8(synth.bytes, synth.vma);
    check(imported.ok(), "the synthetic FF8 image imports");
    if (imported.ok()) {
      const Ff8Import& song = imported.value;
      const auto& set = song.sourceInstruments;
      check(set.hasInstrumentSet, "the synthetic image exposes an instrument set");
      check(set.hasDrumKit, "the synthetic image exposes a drum kit");
      check(set.instruments.size() == 3, "three source instruments: slot 0, direct art 5 and the kit");
      const auto* slot = findSourceInstrument(set, 0);
      check(slot != nullptr, "row 0 is the key-split slot");
      if (slot != nullptr) {
        const auto* row = findInstrumentRow(song, 0);
        check(row != nullptr && slot->program == row->program,
              "row 0's program is the one the modal row auditions");
        check(slot->label == "Instrument slot 0", "row 0 carries the modal's slot label");
        check(!slot->drumKit && slot->directArt == -1, "row 0 is neither a direct art nor the kit");
        check(slot->regions.size() == 2, "row 0 has the synthetic slot's two regions");
        if (slot->regions.size() == 2) {
          const auto& r0 = slot->regions[0];
          check(r0.art == 1 && r0.keyLow == 0 && r0.keyHigh == 63 && r0.attack == 5 &&
                    r0.sustainRate == 7 && r0.sustainMode == 3 && r0.releaseRate == 9 && r0.volume == 100,
                "region 0's eight bytes are exposed verbatim");
          const auto& r1 = slot->regions[1];
          check(r1.art == 2 && r1.keyLow == 64 && r1.keyHigh == 127 && r1.attack == 6 &&
                    r1.sustainRate == 8 && r1.sustainMode == 5 && r1.releaseRate == 10 && r1.volume == 110,
                "region 1's eight bytes are exposed verbatim");
        }
      }
      const auto* direct = findSourceInstrument(set, 105);
      check(direct != nullptr, "direct art 5 is row 105");
      if (direct != nullptr) {
        const auto* row = findInstrumentRow(song, 105);
        check(row != nullptr && direct->program == row->program,
              "row 105's program is the one the modal row auditions");
        check(direct->directArt == 5 && direct->regions.empty() && !direct->drumKit &&
                  direct->label == "Direct art 5",
              "row 105 names art 5 and has no regions");
      }
      const auto* kit = findSourceInstrument(set, 300);
      check(kit != nullptr, "the kit is row 300");
      if (kit != nullptr) {
        const auto* row = findInstrumentRow(song, 300);
        check(row != nullptr && kit->program == row->program,
              "row 300's program is the one the modal row auditions");
        check(kit->drumKit && kit->regions.empty() && kit->label == "Drum kit",
              "row 300 is the kit row: drumKit, no regions, the modal's label");
      }
      check(set.drums.size() == 4, "the synthetic kit exposes four records");
      const int expected[4][8] = {{3, 53, 4, 5, 3, 6, 100, 0xC1},
                                  {4, 60, 7, 9, 5, 11, 90, 0x7F},
                                  {5, 62, 8, 10, 7, 12, 80, 0x40},
                                  {6, 64, 9, 11, 3, 13, 70, 0x00}};
      bool exact = set.drums.size() == 4;
      bool legacyAgrees = song.drums.size() == 4;
      for (std::size_t i = 0; i < set.drums.size() && i < 4; ++i) {
        const auto& drum = set.drums[i];
        const int* want = expected[i];
        if (drum.key != static_cast<int>(i) || drum.art != want[0] || drum.relUnity != want[1] ||
            drum.attack != want[2] || drum.sustainRate != want[3] || drum.sustainMode != want[4] ||
            drum.releaseRate != want[5] || drum.attenuation != want[6] || drum.panReverb != want[7]) {
          exact = false;
        }
        if (legacyAgrees && (song.drums[i].art != drum.art || song.drums[i].panReverb != drum.panReverb)) {
          legacyAgrees = false;
        }
      }
      check(exact, "every drum record is exposed byte for byte, panReverb included");
      check(legacyAgrees, "the existing Ff8Import::drums table still carries the same kit");
      std::printf("  synthetic source instruments: %zu row(s), %zu kit record(s), set=%d kit=%d\n",
                  set.instruments.size(), set.drums.size(), set.hasInstrumentSet ? 1 : 0,
                  set.hasDrumKit ? 1 : 0);
    }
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
      // ARRANGE: a row mapped onto an FF7 program must redirect every program of that row to ONE host
      // articulation, so the sequence plays FF7's instrument without being rewritten. A row left unmapped
      // falls back to that row's REPRESENTATIVE program (its first baked program), not to each program's own
      // number - the one-sample rule for a key-split instrument. This check replaces the old per-program
      // identity fallback, which would have made one FF8 instrument change FF7 samples at its split points.
      {
        akseq::play::AkaoBank host;
        host.articulations.resize(8);
        host.programMap = {0, 1, 2, 3, 4, 5, 6, 7};
        const std::map<int, int> userMapping{{0, 3}, {300, 5}};
        std::map<int, int> rowRepresentative;
        for (std::size_t p = 0; p < song.import.programRow.size(); ++p) {
          const int row = song.import.programRow[p];
          if (row >= 0) rowRepresentative.emplace(row, static_cast<int>(p) & 0x7F);
        }
        const auto arranged = akseq::codec::akao::arrangeFf8BankOnFf7(
            host, song.import.programRow, userMapping);
        bool mappedRowOk = true;
        bool unmappedRowOk = true;
        for (std::size_t p = 0; p < song.import.programRow.size(); ++p) {
          const int row = song.import.programRow[p];
          if (row == 0) mappedRowOk = mappedRowOk && arranged->programMap[p] == 3;
          if (row == 300) mappedRowOk = mappedRowOk && arranged->programMap[p] == 5;
          if (row != 0 && row != 300) {
            std::int32_t target = static_cast<std::int32_t>(p & 0x7F);
            if (const auto own = rowRepresentative.find(row); own != rowRepresentative.end()) {
              target = own->second;
            }
            unmappedRowOk =
                unmappedRowOk &&
                arranged->programMap[p] == static_cast<std::int32_t>(host.articulationForProgram(target));
          }
        }
        check(mappedRowOk, "arrange redirects every program of a mapped instrument row");
        check(unmappedRowOk,
              "arrange falls every unmapped row back to its representative program (one host articulation "
              "per instrument)");
        check(arranged->articulations.size() == 8,
              "arrange keeps the FF7 host's articulations/samples");
        bool oneTargetPerRow = true;
        std::map<int, std::set<std::int32_t>> targetsPerRow;
        for (std::size_t p = 0; p < song.import.programRow.size(); ++p) {
          targetsPerRow[song.import.programRow[p]].insert(arranged->programMap[p]);
        }
        for (const auto& [row, targets] : targetsPerRow) {
          if (row >= 0 && targets.size() != 1) oneTargetPerRow = false;
        }
        check(oneTargetPerRow,
              "ONE INSTRUMENT = ONE SAMPLE: every program of an instrument row maps to the same host "
              "articulation");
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
    bool sourceSetOk = true;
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
      // THE SOURCE INSTRUMENT SET on every document: row ids/shapes are the format's, the kit row
      // exists exactly when the kit table does, the drum table is index-keyed, and the FF8-shaped
      // `drums` exposure carries the same records. [12] checks the exact measured values for 102/908.
      const auto& set = song.import.sourceInstruments;
      if (set.hasDrumKit != !set.drums.empty()) sourceSetOk = false;
      if (set.drums.size() != song.import.drums.size()) sourceSetOk = false;
      for (std::size_t i = 0; i < set.drums.size() && i < song.import.drums.size(); ++i) {
        const auto& drum = set.drums[i];
        const auto& legacy = song.import.drums[i];
        if (drum.key != static_cast<int>(i) || drum.art != legacy.art ||
            drum.relUnity != legacy.relUnity || drum.panReverb != legacy.panReverb) {
          sourceSetOk = false;
        }
      }
      for (const auto& instrument : set.instruments) {
        if (instrument.program != -1 &&
            (instrument.program < 0 ||
             instrument.program >= static_cast<int>(song.import.bank.articulations.size()))) {
          sourceSetOk = false;
        }
        if (instrument.row >= 0 && instrument.row < 16) {
          if (instrument.regions.empty() || instrument.drumKit || instrument.directArt != -1) {
            sourceSetOk = false;
          }
        } else if (!instrument.drumKit) {
          if (!instrument.regions.empty() || instrument.row - 100 != instrument.directArt ||
              instrument.directArt < 0 || instrument.directArt >= 128) {
            sourceSetOk = false;
          }
        }
        if (instrument.drumKit && (instrument.row != 300 || !instrument.regions.empty())) {
          sourceSetOk = false;
        }
      }
      for (const auto& row : song.import.instrumentRows) {
        const auto* instrument = findSourceInstrument(set, row.id);
        if (instrument == nullptr || instrument->program != row.program) sourceSetOk = false;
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
    check(sourceSetOk, "every document's source instrument set has the format's row shapes, covers every "
                       "instrument row and agrees with the FF8-shaped drum table");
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

  {
    // [5c] KEEPING THE TRACKS (the user's rule, docs/86). With a dynamic (FF8/FF9) OUTPUT target the shell
    // passes `maxModelTracks = kMaxModelTracks` (32) and `mergeEmptyTracks = false`, so a >24-track song's
    // parts survive into the model instead of being consolidated or truncated. That is the data the
    // FF8 output driver's dynamic allocator needs: the real driver never loses a part, it loses individual
    // notes under pressure (docs/78 §78.3.3). The static default must stay exactly as [5b] measures it.
    const fs::path file = fixtureDir / "203 Martial Law.psf";
    if (fs::exists(file)) {
      std::printf("[5c] 203 Martial Law: a dynamic target keeps every track\n");
      akseq::codec::akao::Ff8ImportOptions keepAll;
      keepAll.mergeEmptyTracks = false;
      keepAll.maxModelTracks = akseq::codec::akao::kMaxModelTracks;
      Loaded kept = loadSong(file, keepAll);
      check(kept.ok, "203 imports for the kept-track check: " + kept.detail);
      if (kept.ok) {
        check(kept.import.stats.sourceTracks > 24, "203 has more source tracks than the PS1 has voices");
        check(kept.import.sequence.tracks.size() > 24,
              "203 keeps more tracks than the 24-voice static ceiling when the target is dynamic (" +
                  std::to_string(kept.import.sequence.tracks.size()) + ")");
        check(static_cast<int>(kept.import.sequence.tracks.size()) == kept.import.stats.keptTracks,
              "203's sequence and its own kept-track count agree");
        check(kept.import.stats.mergedTracks == 0, "203 merges nothing when the target is dynamic");
        check(kept.import.stats.mergedLanes == 0, "203 creates no shared lane when the target is dynamic");
        check(kept.import.stats.droppedTracks == 0, "203 drops no non-empty track when the target is dynamic");
        check(kept.import.stats.droppedAliasTracks == 0,
              "203 drops no alias track when the target is dynamic (they are real layers there)");
        // THE MODEL'S TRACK BITS COVER EVERY KEPT TRACK: the V3 encoder and the FF7 encoder's own checks
        // both read this mask, and a mask wider than the track list would claim parts the model lacks.
        const std::size_t tracks = kept.import.sequence.tracks.size();
        const std::uint32_t expectedBits =
            tracks >= 32 ? 0xFFFFFFFFu : ((std::uint32_t{1} << tracks) - 1u);
        check(kept.import.sequence.trackBits == expectedBits,
              "the kept-track model's track mask covers every track it holds");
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
          // THE ONE-SAMPLE RULE'S EXPECTED TARGET PER ROW: the user's choice when the row is mapped, else the
          // FIRST program baked for the row (its representative - the one the modal auditions), masked to the
          // FF7 driver's one-byte program space. This is what makes a key-split instrument ONE host sample.
          std::map<int, int> rowFallback;
          for (std::size_t p = 0; p < song.import.programRow.size(); ++p) {
            const int row = song.import.programRow[p];
            if (row >= 0) rowFallback.emplace(row, static_cast<int>(p) & 0x7F);
          }
          const int mappedRow = song.import.programRow.empty() ? -1 : song.import.programRow[0];
          const std::size_t rewritten =
              akseq::codec::akao::arrangeFf8SequenceOnFf7(arranged, song.import.programRow, mapping);
          check(rewritten > 0, "arrange rewrites the sequence's baked program changes");
          bool arrangedTargetsOk = true;
          bool oneTargetPerRow = true;
          bool operandsInHostSpace = true;
          std::map<int, std::set<int>> targetsPerRow;
          int mappedCount = 0;
          for (std::size_t t = 0; t < arranged.tracks.size(); ++t) {
            for (std::size_t i = 0; i < arranged.tracks[t].events.size(); ++i) {
              const auto& e = arranged.tracks[t].events[i];
              const auto& orig = song.import.sequence.tracks[t].events[i];
              if (e.opcode != 0xA1 || e.operandBytes < 1) continue;
              const int row = orig.operand < static_cast<int>(song.import.programRow.size())
                                  ? song.import.programRow[static_cast<std::size_t>(orig.operand)]
                                  : -1;
              const auto fallback = rowFallback.find(row);
              const int want = (row == mappedRow)
                                   ? 7
                                   : (fallback != rowFallback.end() ? fallback->second
                                                                    : (orig.operand & 0x7F));
              if (e.operand != want) arrangedTargetsOk = false;
              if (e.operand == 7) ++mappedCount;
              if (e.operand > 127 || !hostBank.has_value() ||
                  e.operand >= static_cast<int>(hostBank->articulationCount())) {
                operandsInHostSpace = false;
              }
              targetsPerRow[row].insert(e.operand);
            }
          }
          for (const auto& [row, targets] : targetsPerRow) {
            if (row >= 0 && targets.size() != 1) oneTargetPerRow = false;
          }
          check(arrangedTargetsOk,
                "arrange maps the chosen instrument row to its FF7 program and falls unmapped rows back to "
                "their representative program");
          check(mappedCount > 0, "at least one program change actually took the mapped FF7 program");
          check(oneTargetPerRow,
                "ONE INSTRUMENT = ONE HOST PROGRAM: every program of an instrument row rewrites to the same "
                "FF7 program (a key-split instrument is one sample)");
          check(operandsInHostSpace,
                "every rewritten A1 operand is a legal host FF7 program (<= 127 and inside the host bank)");
          check(hostBank.has_value() && hostBank->articulationCount() > 0, "the arranged bank is the host's");

          // THE HEADLESS AKSEQ_FF8_ARRANGE_DEMO PATH USES AN EMPTY MAPPING. Even then each row must fall back
          // to ONE program: falling back to each baked program's own number would make the strings change FF7
          // samples at their key-split points, which is the defect the user's rule names.
          akseq::codec::akao::Sequence demo = song.import.sequence;
          const std::size_t demoRewritten =
              akseq::codec::akao::arrangeFf8SequenceOnFf7(demo, song.import.programRow, {});
          bool demoOnePerRow = true;
          std::map<int, std::set<int>> demoTargets;
          for (std::size_t t = 0; t < demo.tracks.size(); ++t) {
            for (std::size_t i = 0; i < demo.tracks[t].events.size(); ++i) {
              const auto& e = demo.tracks[t].events[i];
              if (e.opcode != 0xA1 || e.operandBytes < 1) continue;
              const auto& orig = song.import.sequence.tracks[t].events[i];
              const int row = orig.operand < static_cast<int>(song.import.programRow.size())
                                  ? song.import.programRow[static_cast<std::size_t>(orig.operand)]
                                  : -1;
              demoTargets[row].insert(e.operand);
            }
          }
          for (const auto& [row, targets] : demoTargets) {
            if (row >= 0 && targets.size() != 1) demoOnePerRow = false;
          }
          check(demoRewritten == rewritten, "the demo (empty mapping) rewrites the same program changes");
          check(demoOnePerRow,
                "the demo path (empty mapping) still gives each instrument row ONE host program");

          // THE ARRANGEMENT IS A SEQUENCE-OPERAND REWRITE AND NOTHING ELSE: no note, no effect and therefore
          // no sample-selecting data may change. (A sample lives in the bank; the only sample selector in the
          // sequence is the A1 program, which is exactly what is rewritten.)
          bool onlyA1Changed = arranged.tracks.size() == song.import.sequence.tracks.size();
          for (std::size_t t = 0; onlyA1Changed && t < arranged.tracks.size(); ++t) {
            if (arranged.tracks[t].events.size() != song.import.sequence.tracks[t].events.size()) {
              onlyA1Changed = false;
              break;
            }
            for (std::size_t i = 0; i < arranged.tracks[t].events.size(); ++i) {
              const auto& a = arranged.tracks[t].events[i];
              const auto& b = song.import.sequence.tracks[t].events[i];
              if (a.opcode == 0xA1) continue;
              if (a.opcode != b.opcode || a.operand != b.operand || a.tick != b.tick ||
                  a.operandBytes != b.operandBytes) {
                onlyA1Changed = false;
                break;
              }
            }
          }
          check(onlyA1Changed, "arrange rewrites ONLY A1 operands: the note/effect stream is untouched");

          // THE ARRANGED BANK IS THE HOST BANK: the same samples and articulations, only the program map
          // differs (the user's "samples shouldn't be changed").
          if (hostBank.has_value()) {
            std::map<int, int> fullMapping;
            int rowIndex = 0;
            for (const auto& row : song.import.instrumentRows) fullMapping[row.id] = 10 + (rowIndex++ % 60);
            const auto arrangedBank = akseq::codec::akao::arrangeFf8BankOnFf7(
                *hostBank, song.import.programRow, fullMapping);
            bool hostSamplesKept =
                arrangedBank != nullptr &&
                arrangedBank->articulations.size() == hostBank->articulations.size() &&
                arrangedBank->samples == hostBank->samples &&
                arrangedBank->sampleSize == hostBank->sampleSize &&
                arrangedBank->spuDest == hostBank->spuDest;
            bool sameArticulations = hostSamplesKept;
            for (std::size_t a = 0; sameArticulations && a < hostBank->articulations.size(); ++a) {
              const auto& h = hostBank->articulations[a];
              const auto& c = arrangedBank->articulations[a];
              if (h.spuStart != c.spuStart || h.spuLoop != c.spuLoop ||
                  h.adsrFields != c.adsrFields || h.unityKey != c.unityKey ||
                  h.fineTuneCents != c.fineTuneCents) {
                sameArticulations = false;
              }
            }
            check(sameArticulations,
                  "the arranged bank is the host bank with only a program map: its samples and "
                  "articulations are byte-identical");
            bool mapPointsAtHost = arrangedBank != nullptr &&
                                   arrangedBank->programMap.size() >= song.import.programRow.size();
            for (std::size_t p = 0; mapPointsAtHost && p < song.import.programRow.size(); ++p) {
              const auto target = arrangedBank->programMap[p];
              if (target < 0 ||
                  target >= static_cast<std::int32_t>(hostBank->articulationCount())) {
                mapPointsAtHost = false;
              }
            }
            check(mapPointsAtHost, "every arranged program map entry points into the host articulations");
          }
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

  // --- [12] THE SOURCE INSTRUMENT SET: slots, direct arts and the kit, from the real documents ---------
  //
  // `sourceInstruments` is the SONG's own instrument tables - what the instrument tab lists, and what an
  // FF8 output driver must write back - as opposed to `instrumentRows`, the projection onto the
  // synthesized bank. 102 has 7 used slots / 31 regions and NO drum set (docs/62 §11.3) and plays art 80
  // directly (docs/62 A11). 908 Choir Chant is the drum-only document docs/79 measured: a 63-record table
  // (highest used key 62), 16 used records, arts 64..79, relUnity 53 against art unity 72, every used
  // record's pan/reverb byte 0xC0. Both container forms of that document ("908 Choir Chant.psf" and
  // "FF8 912 Choir Chant.minipsf") must expose the identical kit.
  {
    const fs::path gardenFile = fixtureDir / "102 Balamb Garden.psf";
    if (fs::exists(gardenFile)) {
      std::printf("[12] 102 Balamb Garden: the source instrument set\n");
      const Loaded song = loadSong(gardenFile);
      check(song.ok, "102 imports for the source instrument set: " + song.detail);
      if (song.ok) {
        const auto& set = song.import.sourceInstruments;
        check(set.hasInstrumentSet, "102 exposes an instrument set");
        check(!set.hasDrumKit, "102 has no drum set (docs/62 section 11.3), so it has no kit row");
        int slots = 0;
        int regions = 0;
        bool shapeOk = true;
        for (const auto& instrument : set.instruments) {
          if (instrument.row < 16) {
            ++slots;
            regions += static_cast<int>(instrument.regions.size());
            if (instrument.regions.empty() || instrument.drumKit || instrument.directArt != -1) {
              shapeOk = false;
            }
          }
        }
        check(slots == 7, "102's seven used instrument slots are exposed (" + std::to_string(slots) + ")");
        check(regions == 31, "102's 31 key-split regions are exposed (" + std::to_string(regions) + ")");
        check(shapeOk, "every slot row carries its regions and is neither a direct art nor the kit");
        // The modal's rows and the source instruments view the same parse: every row must be present in
        // the source set with its program and label, and every direct-art row carries the art its id
        // encodes as an absolute id in the source's 0..127 space.
        bool rowsPresent = true;
        int directRows = 0;
        bool sawArt80 = false;
        for (const auto& row : song.import.instrumentRows) {
          const auto* instrument = findSourceInstrument(set, row.id);
          if (instrument == nullptr || instrument->program != row.program ||
              instrument->label != row.label) {
            rowsPresent = false;
          }
        }
        for (const auto& instrument : set.instruments) {
          if (instrument.directArt < 0) continue;
          ++directRows;
          if (instrument.directArt == 80) sawArt80 = true;
          if (instrument.directArt != instrument.row - 100 || !instrument.regions.empty() ||
              instrument.directArt >= 128) {
            rowsPresent = false;
          }
        }
        check(rowsPresent, "every modal row is present in the source set with the same program and label");
        check(directRows == 2, "102's two direct arts are exposed as source rows (" +
                                   std::to_string(directRows) + ")");
        check(sawArt80, "102's directly-played art 80 is one of the direct-art rows (docs/62 A11)");
        std::printf("  source instruments: 102 = %d slot(s)/%d region(s), %d direct art(s), no kit\n", slots,
                    regions, directRows);
      }
    } else {
      std::printf("  SKIP: FF8PSF/102 Balamb Garden.psf is not present\n");
    }
  }
  {
    const fs::path chantFile = fixtureDir / "908 Choir Chant.psf";
    const fs::path chantMini = fixtureDir / "FF8 912 Choir Chant.minipsf";
    if (fs::exists(chantFile)) {
      std::printf("[12b] 908/912 Choir Chant: the drum-kit exposure\n");
      const Loaded psf = loadSong(chantFile);
      check(psf.ok, "908 imports for the source instrument set: " + psf.detail);
      if (psf.ok) {
        const auto& set = psf.import.sourceInstruments;
        check(set.hasDrumKit, "908 exposes a drum kit");
        check(!set.hasInstrumentSet, "908 is drum-only: it has no instrument set (docs/62 A4)");
        check(set.instruments.size() == 1, "908 lists exactly the kit row, because the kit is its only "
                                           "instrument definition");
        const auto* kit = findSourceInstrument(set, 300);
        check(kit != nullptr && kit->drumKit && kit->regions.empty() && kit->label == "Drum kit",
              "908's single source instrument is the kit row 300");
        check(set.drums.size() == 63,
              "908's kit table is the 63 records docs/62 section 5.1 derives (highest used key 62 + 1), "
              "not the 16 used records only (" + std::to_string(set.drums.size()) + ")");
        check(psf.import.drums.size() == set.drums.size(),
              "the existing Ff8Import::drums table and the source kit have the same length");
        bool identical = psf.import.drums.size() == set.drums.size();
        std::set<int> usedArts;
        int used = 0;
        bool allPanReverbC0 = true;
        bool allRelUnity53 = true;
        bool keysInMeasuredRange = true;
        for (std::size_t i = 0; i < set.drums.size(); ++i) {
          const auto& drum = set.drums[i];
          if (drum.key != static_cast<int>(i)) keysInMeasuredRange = false;
          const bool zero = drum.art == 0 && drum.relUnity == 0 && drum.attack == 0 &&
                            drum.sustainRate == 0 && drum.sustainMode == 0 && drum.releaseRate == 0 &&
                            drum.attenuation == 0 && drum.panReverb == 0;
          if (zero) continue;
          ++used;
          usedArts.insert(drum.art);
          if (drum.panReverb != 0xC0) allPanReverbC0 = false;
          if (drum.relUnity != 53) allRelUnity53 = false;
          if (drum.key < 36 || drum.key > 62) keysInMeasuredRange = false;
          if (identical) {
            const auto& legacy = psf.import.drums[i];
            if (legacy.art != drum.art || legacy.relUnity != drum.relUnity ||
                legacy.attack != drum.attack || legacy.sustainRate != drum.sustainRate ||
                legacy.sustainMode != drum.sustainMode || legacy.releaseRate != drum.releaseRate ||
                legacy.attenuation != drum.attenuation || legacy.panReverb != drum.panReverb) {
              identical = false;
            }
          }
        }
        check(used == 16, "908's kit has the 16 used records docs/79 measured (" + std::to_string(used) + ")");
        check(usedArts.size() == 16 && !usedArts.empty() && *usedArts.begin() == 64 &&
                  *usedArts.rbegin() == 79,
              "908's 16 used records name exactly the arts 64..79 (one per record)");
        check(keysInMeasuredRange, "908's used drum keys stay in the measured 36..62 range and every key is "
                                   "the record's index");
        check(allPanReverbC0, "every used record's RAW panReverb byte is 0xC0 (centre pan + reverb on)");
        check(allRelUnity53, "every used record's relUnity is 53 (the art-unity-72 pitch defect)");
        check(identical, "Ff8Import::drums still carries the identical kit the source exposure does");
        if (fs::exists(chantMini)) {
          const Loaded mini = loadSong(chantMini);
          check(mini.ok, "912 (the minipsf copy of the same document) imports: " + mini.detail);
          if (mini.ok) {
            const auto& other = mini.import.sourceInstruments.drums;
            bool sameKit = other.size() == set.drums.size() &&
                           std::equal(set.drums.begin(), set.drums.end(), other.begin(),
                                      [](const auto& a, const auto& b) {
                                        return a.key == b.key && a.art == b.art &&
                                               a.relUnity == b.relUnity && a.attack == b.attack &&
                                               a.sustainRate == b.sustainRate &&
                                               a.sustainMode == b.sustainMode &&
                                               a.releaseRate == b.releaseRate &&
                                               a.attenuation == b.attenuation &&
                                               a.panReverb == b.panReverb;
                                      });
            check(sameKit, "912's source kit is byte-identical to 908's (the same document, two containers)");
          }
        }
        std::printf("  source instruments: 908/912 = drum-only, kit %zu record(s), %d used (arts 64..79, "
                    "relUnity 53, panReverb 0xC0)\n",
                    set.drums.size(), used);
      }
    } else {
      std::printf("  SKIP: FF8PSF/908 Choir Chant.psf is not present\n");
    }
  }

  // --- [13] THE INSTRUMENT DEFAULTS ARE BAKED INTO THE CONVERTED STREAM --------------------------------
  //
  // docs/79 section 79.7.2 option A: an FF8 drum record's attenuation, pan and reverb-on have no FF7
  // instrument field, so the conversion writes them as the FF7 driver's own 0xA3 / 0xAA / 0xC2-0xC3 events
  // immediately before each hit. These checks are on the CONVERTED MODEL, which is what the Player and the
  // PSF export read - a conversion that dropped the defaults again would have no AA 0x3C anywhere.
  {
    const fs::path file = fixtureDir / "104a Don't Be Afraid.psf";
    if (fs::exists(file)) {
      std::printf("[13] 104a Don't Be Afraid: the drum record defaults are baked\n");
      const Loaded song = loadSong(file);
      check(song.ok, "104a imports for the baked defaults: " + song.detail);
      if (song.ok) {
        check(song.import.stats.drumNotes > 0, "104a converts drum notes (" +
                                                  std::to_string(song.import.stats.drumNotes) + ")");
        check(song.import.stats.bakedVolumeEvents > 0,
              "104a's drum attenuation is baked as 0xA3 events (" +
                  std::to_string(song.import.stats.bakedVolumeEvents) + ")");
        check(song.import.stats.bakedPanEvents > 0,
              "104a's drum pan is baked as 0xAA events (" +
                  std::to_string(song.import.stats.bakedPanEvents) + ")");
        // 104's two records are key 55 (panReverb 0xBC -> pan 0x3C) and key 72 (0xC0 -> centre), docs/62
        // section 5.2. The OFF-CENTRE one is the discriminating value: centre could come from anywhere.
        bool foundOffCentrePan = false;
        bool panBeforeNote = false;
        for (const auto& track : song.import.sequence.tracks) {
          for (std::size_t i = 0; i < track.events.size(); ++i) {
            const auto& e = track.events[i];
            if (e.opcode != 0xAA || e.operandBytes < 1) continue;
            if (e.operand != 0x3C) continue;
            foundOffCentrePan = true;
            // THE ORDER MATTERS: a pan written after the note would move the NEXT hit, so a note must follow
            // this AA on the same tick. (The bake's contract: after any program change, before the note.)
            for (std::size_t j = i + 1; j < track.events.size() && track.events[j].tick == e.tick; ++j) {
              if (track.events[j].category == Category::Note) panBeforeNote = true;
            }
          }
        }
        check(foundOffCentrePan, "the 0xBC record's pan 0x3C reaches the stream (dropped defaults would "
                                 "leave only centre or nothing)");
        check(panBeforeNote, "the baked pan is written on the note's tick, before the note it applies to");
      }
    } else {
      std::printf("  SKIP: FF8PSF/104a Don't Be Afraid.psf is not present\n");
    }
  }
  {
    const fs::path file = fixtureDir / "110 Force Your Way.psf";
    if (fs::exists(file)) {
      std::printf("[14] 110 Force Your Way: the reverb-off record reaches the stream\n");
      const Loaded song = loadSong(file);
      check(song.ok, "110 imports for the baked defaults: " + song.detail);
      if (song.ok) {
        // 110 is the corpus song whose kit has exactly one record with bit 7 clear (key 36, panReverb
        // 0x40 - docs/79 section 79.3.3), so at least one C3 must have been written for it.
        check(song.import.stats.bakedReverbEvents > 0,
              "110's reverb-on/off records are baked as 0xC2/0xC3 events (" +
                  std::to_string(song.import.stats.bakedReverbEvents) + ")");
        bool reverbOffBeforeNote = false;
        for (const auto& track : song.import.sequence.tracks) {
          for (std::size_t i = 0; i < track.events.size(); ++i) {
            if (track.events[i].opcode != 0xC3) continue;
            for (std::size_t j = i + 1; j < track.events.size() && track.events[j].tick == track.events[i].tick;
                 ++j) {
              if (track.events[j].category == Category::Note) reverbOffBeforeNote = true;
            }
          }
        }
        check(reverbOffBeforeNote, "the dry record's reverb-off is written before the hit it applies to");
      }
    } else {
      std::printf("  SKIP: FF8PSF/110 Force Your Way.psf is not present\n");
    }
  }
  {
    // THE DRUM-ONLY SONG: every used record is attenuation 127 / centre / reverb-on (docs/79 section 79.6.2),
    // so its level is baked but no off-centre pan appears - the negative control for the pan above.
    const fs::path file = fixtureDir / "908 Choir Chant.psf";
    if (fs::exists(file)) {
      std::printf("[14b] 908 Choir Chant: uniform records bake level, not pan\n");
      const Loaded song = loadSong(file);
      check(song.ok, "908 imports for the baked defaults: " + song.detail);
      if (song.ok) {
        check(song.import.stats.bakedVolumeEvents > 0,
              "908's attenuation reaches the stream as 0xA3 events (" +
                  std::to_string(song.import.stats.bakedVolumeEvents) + ")");
        int offCentre = 0;
        for (const auto& track : song.import.sequence.tracks) {
          for (const auto& e : track.events) {
            if (e.opcode == 0xAA && e.operandBytes >= 1 && e.operand != 64) ++offCentre;
          }
        }
        check(offCentre == 0, "908's all-centre kit writes no off-centre pan (" + std::to_string(offCentre) +
                                  ")");
      }
    } else {
      std::printf("  SKIP: FF8PSF/908 Choir Chant.psf is not present\n");
    }
  }

  // --- [15] THE ENVELOPE BAKE IS THE SELECTING RECORD'S ENVELOPE ----------------------------------------
  //
  // The user's rule: "When converting a song to anything below FF8: ... ADSRs should be baked into the musical
  // sequence when converted." These checks are on the CONVERTED MODEL, which is what the Player and the PSF
  // export read, and they compare each baked cluster against the SOURCE record composed over its art base
  // (docs/62 section 9.3) - not against the bank the converter synthesized, so a wrong field order or a
  // dropped envelope cannot pass. 102 is the region and direct-art fixture; 908 is the drum-only one.
  {
    const fs::path file = fixtureDir / "102 Balamb Garden.psf";
    if (fs::exists(file)) {
      std::printf("[15] 102 Balamb Garden: the instrument envelope is baked from the source record\n");
      const Loaded song = loadSong(file);
      check(song.ok, "102 imports for the envelope bake: " + song.detail);
      if (song.ok) {
        check(song.import.stats.bakedEnvelopeEvents > 0,
              "102's instrument envelopes are baked (" + std::to_string(song.import.stats.bakedEnvelopeEvents) +
                  " envelope event(s))");
        checkEnvelopeClusters(song.import, "102");
        int regionCases = 0;
        int directCases = 0;
        int unmatched = 0;
        int mismatched = 0;
        int aliasArtSkips = 0;
        for (const StreamEnvelope& cluster : streamEnvelopes(song.import.sequence)) {
          const int p = cluster.program;
          if (p < 0 || p >= static_cast<int>(song.import.programRow.size()) ||
              p >= static_cast<int>(song.import.programArtIds.size())) {
            ++unmatched;
            continue;
          }
          const int row = song.import.programRow[p];
          const int art = song.import.programArtIds[p];
          std::uint16_t art1 = 0;
          std::uint16_t art2 = 0;
          if (!sourceArtAdsr(song.import, art, &art1, &art2)) {
            ++aliasArtSkips;
            continue;
          }
          const ComposedAdsr bankComposed =
              composedFromFields(song.import.bank.articulations[static_cast<std::size_t>(p)].adsrFields);
          if (row >= 0 && row < 16) {
            const akseq::codec::akao::SourceInstrument* instrument = nullptr;
            for (const auto& candidate : song.import.sourceInstruments.instruments) {
              if (candidate.row == row) instrument = &candidate;
            }
            bool attributed = false;
            if (instrument != nullptr) {
              for (const auto& region : instrument->regions) {
                if (region.art != art) continue;
                const ComposedAdsr composed = composeRegionEnvelope(art1, art2, region);
                if (composed.adsr1 != bankComposed.adsr1 || composed.adsr2 != bankComposed.adsr2) continue;
                attributed = true;
                ++regionCases;
                if (!clusterMatches(cluster, fieldsOfComposed(composed.adsr1, composed.adsr2))) ++mismatched;
                break;
              }
            }
            if (!attributed) ++unmatched;
          } else if (row >= 100 && row < 228) {
            // A DIRECT ARTICULATION: the driver plays the art's own ADSR1/ADSR2 unchanged.
            ++directCases;
            if (!clusterMatches(cluster, fieldsOfComposed(art1, art2))) ++mismatched;
          } else {
            ++unmatched;  // the kit (none in 102) or the malformed fallback row
          }
        }
        check(regionCases > 0, "102 exercises the melodic REGION envelope path (" +
                                   std::to_string(regionCases) + " cluster(s))");
        check(directCases > 0, "102 exercises the DIRECT-ART envelope path (" + std::to_string(directCases) +
                                   " cluster(s))");
        check(mismatched == 0,
              "every region/direct-art cluster equals the source record composed over its art base (" +
                  std::to_string(mismatched) + " mismatched, " + std::to_string(aliasArtSkips) +
                  " cluster(s) naming an art whose own base the source exposure does not carry)");
        check(unmatched == 0, "every 102 envelope cluster is attributed to a source instrument path (" +
                                  std::to_string(unmatched) + " unattributed)");
        std::printf("  102: region=%d direct=%d mismatched=%d unmatched=%d aliasArtSkips=%d\n", regionCases,
                    directCases, mismatched, unmatched, aliasArtSkips);
      }
    } else {
      std::printf("  SKIP: FF8PSF/102 Balamb Garden.psf is not present\n");
    }
  }
  {
    const fs::path file = fixtureDir / "908 Choir Chant.psf";
    if (fs::exists(file)) {
      std::printf("[15b] 908 Choir Chant: the drum record's envelope is baked\n");
      const Loaded song = loadSong(file);
      check(song.ok, "908 imports for the drum envelope bake: " + song.detail);
      if (song.ok) {
        check(song.import.stats.bakedEnvelopeEvents > 0,
              "908's drum envelopes are baked (" + std::to_string(song.import.stats.bakedEnvelopeEvents) +
                  " envelope event(s))");
        checkEnvelopeClusters(song.import, "908");
        int drumCases = 0;
        int mismatched = 0;
        for (const StreamEnvelope& cluster : streamEnvelopes(song.import.sequence)) {
          const int p = cluster.program;
          if (p < 0 || p >= static_cast<int>(song.import.programRow.size()) ||
              p >= static_cast<int>(song.import.programArtIds.size())) {
            continue;
          }
          if (song.import.programRow[p] != 300) continue;
          const int art = song.import.programArtIds[p];
          std::uint16_t art1 = 0;
          std::uint16_t art2 = 0;
          if (!sourceArtAdsr(song.import, art, &art1, &art2)) continue;
          const ComposedAdsr bankComposed =
              composedFromFields(song.import.bank.articulations[static_cast<std::size_t>(p)].adsrFields);
          for (const auto& record : song.import.sourceInstruments.drums) {
            if (record.art != art) continue;
            const ComposedAdsr composed = composeDrumEnvelope(art1, art2, record);
            if (composed.adsr1 != bankComposed.adsr1 || composed.adsr2 != bankComposed.adsr2) continue;
            ++drumCases;
            if (!clusterMatches(cluster, fieldsOfComposed(composed.adsr1, composed.adsr2))) ++mismatched;
            break;
          }
        }
        check(drumCases > 0, "908 exercises the DRUM-RECORD envelope path (" + std::to_string(drumCases) +
                                 " cluster(s))");
        check(mismatched == 0, "every drum cluster equals the source record composed over its art base (" +
                                   std::to_string(mismatched) + " mismatched)");
        std::printf("  908: drum=%d mismatched=%d\n", drumCases, mismatched);
      }
    } else {
      std::printf("  SKIP: FF8PSF/908 Choir Chant.psf is not present\n");
    }
  }

  std::printf("ff8_import: %d checks, %d failure(s)\n", g_checks, g_failures);
  return g_failures == 0 ? 0 : 1;
}


