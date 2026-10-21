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
//   [6] The source instrument set: slots, direct arts and the kit, from the real documents.
//
//   [7] The drum record defaults (attenuation / pan / reverb-on) are baked as FF7 control events.
//
// THE ORACLE-AUDIT SECTIONS (the FF8 round's docs/68 sections 68.8-68.11, applied to FF9; the runs and the
// measured numbers are recorded in docs/76 sections 10-12):
//
//   [8] Every sample the REAL FF9 driver keyed in a PSF-SPU-Player trace is present in the synthesized
//       bank at the driver's own SSA, with the art table's loop base (six songs, 110 baked SSA/LSAX pairs).
//   [9] Track-local A1 program numbers are globalised into the shared bank table (and the pre-fix scale).
//  [10] Counted loops re-enter AFTER the 0xC8, so a hot loop cannot inflate the note count / pass count.
//  [11] Drum notes are emitted at the record's relative unity key, not the articulation's unity key.
//  [12] Direct-art programs carry the art's whole ADSR2 (0x5FC7, not the masked 0x0000).
//  [13] A tie extends its note across interleaved control events (long held notes).
//  [14] Convert-original export agreement (compacted programs <-> spliced FF7 bank, host tail kept) and
//       the arranged rule (sequence rewritten to FF7 programs, no bank written).
//  [15] A dropped conductor track does not silence the song's tempo.
//
// Fixture-dependent: exits 3 (CTest SKIP) when FF9PSF/ is absent, like the other fixture tests here.
// `AKSEQ_FF9_DIR` overrides the directory.

#include "akseq/codec/akao/akao_ff9_import.h"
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
#include <limits>
#include <map>
#include <memory>
#include <optional>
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

// ---------------------------------------------------------------------------------------------------
// THE ENVELOPE BAKE, AS THE CONVERTED STREAM CARRIES IT (the FF8 test's helpers, for VERSION_3_2)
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
// (`play::adsrFromFields`) written out independently, so a test never reads the production encoder's answer
// back.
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
bool sourceArtAdsr(const Ff9Import& song, int art, std::uint16_t* adsr1, std::uint16_t* adsr2) {
  for (const auto& origin : song.samples) {
    if (origin.art == art) {
      *adsr1 = origin.adsr1;
      *adsr2 = origin.adsr2;
      return true;
    }
  }
  return false;
}

// THE CONVERTED SEQUENCE'S ENVELOPE CLUSTERS, checked against the program's OWN composed register. A revert of
// `hasEnvelope` writes no cluster at all (every field comparison then fails), and the completeness check below
// also fails on a cluster missing one of the five commands.
void checkEnvelopeClusters(const Ff9Import& song, const std::string& name) {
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

// ONE SONG'S CLUSTERS, EACH ATTRIBUTED TO THE SOURCE RECORD THAT SELECTED IT and compared against that
// record composed over its articulation base - so a wrong field order, a dropped envelope or a direct-art
// register split that lost the art's bits shows up as a mismatch, not merely as "an event exists".
struct EnvelopePathCounts {
  int region = 0;
  int direct = 0;
  int drum = 0;
  int mismatched = 0;
  int unmatched = 0;
  int aliasArtSkips = 0;
};

EnvelopePathCounts checkSourceEnvelopePaths(const Ff9Import& song) {
  EnvelopePathCounts counts;
  for (const StreamEnvelope& cluster : streamEnvelopes(song.sequence)) {
    const int p = cluster.program;
    if (p < 0 || p >= static_cast<int>(song.programRow.size()) ||
        p >= static_cast<int>(song.programArtIds.size())) {
      ++counts.unmatched;
      continue;
    }
    const int row = song.programRow[p];
    const int art = song.programArtIds[p];
    std::uint16_t art1 = 0;
    std::uint16_t art2 = 0;
    if (!sourceArtAdsr(song, art, &art1, &art2)) {
      ++counts.aliasArtSkips;
      continue;
    }
    const ComposedAdsr bankComposed =
        composedFromFields(song.bank.articulations[static_cast<std::size_t>(p)].adsrFields);
    if (row >= 0 && row < 16) {
      const akseq::codec::akao::SourceInstrument* instrument = nullptr;
      for (const auto& candidate : song.sourceInstruments.instruments) {
        if (candidate.row == row) instrument = &candidate;
      }
      bool attributed = false;
      if (instrument != nullptr) {
        for (const auto& region : instrument->regions) {
          if (region.art != art) continue;
          const ComposedAdsr composed = composeRegionEnvelope(art1, art2, region);
          if (composed.adsr1 != bankComposed.adsr1 || composed.adsr2 != bankComposed.adsr2) continue;
          attributed = true;
          ++counts.region;
          if (!clusterMatches(cluster, fieldsOfComposed(composed.adsr1, composed.adsr2))) ++counts.mismatched;
          break;
        }
      }
      if (!attributed) ++counts.unmatched;
    } else if (row == 300) {
      bool attributed = false;
      for (const auto& record : song.sourceInstruments.drums) {
        if (record.art != art) continue;
        const ComposedAdsr composed = composeDrumEnvelope(art1, art2, record);
        if (composed.adsr1 != bankComposed.adsr1 || composed.adsr2 != bankComposed.adsr2) continue;
        attributed = true;
        ++counts.drum;
        if (!clusterMatches(cluster, fieldsOfComposed(composed.adsr1, composed.adsr2))) ++counts.mismatched;
        break;
      }
      if (!attributed) ++counts.unmatched;
    } else if (row >= 100 && row < 228) {
      // A DIRECT ARTICULATION: the driver plays the art's own ADSR1/ADSR2 unchanged.
      ++counts.direct;
      if (!clusterMatches(cluster, fieldsOfComposed(art1, art2))) ++counts.mismatched;
    } else {
      ++counts.unmatched;  // the malformed fallback row
    }
  }
  return counts;
}

// A one-line readback of one song's path counts, so a failure says which path is wrong.
std::string envelopePathSummary(const EnvelopePathCounts& c) {
  return "region=" + std::to_string(c.region) + " direct=" + std::to_string(c.direct) +
         " drum=" + std::to_string(c.drum) + " mismatched=" + std::to_string(c.mismatched) +
         " unmatched=" + std::to_string(c.unmatched) +
         " aliasArtSkips=" + std::to_string(c.aliasArtSkips);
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

const akseq::codec::akao::SourceInstrument* findSourceInstrument(
    const akseq::codec::akao::SourceInstrumentSet& set, int row) {
  for (const auto& instrument : set.instruments) {
    if (instrument.row == row) return &instrument;
  }
  return nullptr;
}

// The census (docs/75) counts a kit's REAL records only: FF9's table runs to the sequence block's end,
// so unused keys are all-zero records and the census skips them. The exposure must keep every record
// (the index is the driver's key) and the census is the independent count to compare the real ones to.
bool isZeroDrumRecord(const akseq::codec::akao::SourceDrumRecord& drum) {
  return drum.art == 0 && drum.relUnity == 0 && drum.attack == 0 && drum.sustainRate == 0 &&
         drum.sustainMode == 0 && drum.releaseRate == 0 && drum.attenuation == 0 && drum.panReverb == 0;
}

bool censusFor(const fs::path& file, akseq::codec::akao::Ff9SampleCensus& out) {
  auto chain = akseq::psf::loadChain(file);
  if (!chain.ok()) return false;
  auto program = akseq::psf::flatten(chain.value);
  if (!program.ok()) return false;
  auto census = akseq::codec::akao::censusFf9Document(program.value.image, program.value.loadVma);
  if (!census.ok()) return false;
  out = census.value;
  return true;
}

// The source instrument set against the DOCUMENT's own independent census. `slotOut`/`directOut` report
// the counts the census cannot measure (slot and direct-art row counts) for the caller's census line.
void checkSourceSetAgainstCensus(const akseq::codec::akao::Ff9Import& import,
                                 const akseq::codec::akao::Ff9SampleCensus& census,
                                 const std::string& label, int* slotOut = nullptr,
                                 int* directOut = nullptr) {
  const auto& set = import.sourceInstruments;
  const int artEnd = census.artStart + census.artCount;
  auto inWindow = [artEnd, &census](int art) { return art >= census.artStart && art < artEnd; };
  check(set.hasInstrumentSet, label + ": exposes an instrument set");
  check(set.hasDrumKit == (census.drumRecords > 0), label + ": hasDrumKit agrees with the census");
  int slotCount = 0;
  int regionCount = 0;
  int directCount = 0;
  bool shapeOk = true;
  bool windowOk = true;
  bool programOk = true;
  for (const auto& instrument : set.instruments) {
    if (instrument.program != -1 &&
        (instrument.program < 0 || instrument.program >= static_cast<int>(import.bank.articulations.size()))) {
      programOk = false;
    }
    if (instrument.row >= 0 && instrument.row < 16) {
      ++slotCount;
      regionCount += static_cast<int>(instrument.regions.size());
      if (instrument.regions.empty() || instrument.drumKit || instrument.directArt != -1) shapeOk = false;
      for (const auto& region : instrument.regions) {
        if (!inWindow(region.art)) windowOk = false;
      }
    } else if (!instrument.drumKit) {
      ++directCount;
      if (instrument.directArt != instrument.row - 100) shapeOk = false;
      if (!instrument.regions.empty()) shapeOk = false;
      if (!inWindow(instrument.directArt)) windowOk = false;
    }
    if (instrument.drumKit) {
      if (instrument.row != 300 || !instrument.regions.empty()) shapeOk = false;
    }
  }
  check(shapeOk, label + ": slot rows carry regions, direct rows carry no regions, the kit is row 300");
  check(windowOk, label + ": every slot region art and direct art is inside the collection's absolute window");
  check(programOk, label + ": every exposed program is -1 or a bank program");
  check(regionCount == census.regions,
        label + ": slot regions match the independent census (" + std::to_string(regionCount) + " vs " +
            std::to_string(census.regions) + ")");
  int realDrums = 0;
  bool drumKeysOk = true;
  bool drumArtsOk = true;
  for (std::size_t i = 0; i < set.drums.size(); ++i) {
    const auto& drum = set.drums[i];
    if (drum.key != static_cast<int>(i)) drumKeysOk = false;
    if (isZeroDrumRecord(drum)) continue;
    ++realDrums;
    if (!inWindow(drum.art)) drumArtsOk = false;
  }
  check(drumKeysOk, label + ": every drum record's key is its index (the driver's note key)");
  check(realDrums == census.drumRecords,
        label + ": drum records match the independent census (" + std::to_string(realDrums) + " vs " +
            std::to_string(census.drumRecords) + ")");
  check(drumArtsOk, label + ": every real drum record's art is inside the collection's absolute window");
  bool rowsPresent = true;
  for (const auto& row : import.instrumentRows) {
    const auto* instrument = findSourceInstrument(set, row.id);
    if (instrument == nullptr || instrument->program != row.program) rowsPresent = false;
  }
  check(rowsPresent, label + ": every instrument row is exposed with the same program");
  // ROW 300 IS THE KIT'S ID. FF9's direct-art row ids reach 355, so the importer must not also emit a
  // "Direct art 200" row for the kit program (the duplicate this round found and fixed).
  bool kitRowsOk = true;
  int kitRows = 0;
  for (const auto& row : import.instrumentRows) {
    if (row.id != 300) continue;
    ++kitRows;
    if (row.label != "Drum kit") kitRowsOk = false;
  }
  if (kitRows > 1) kitRowsOk = false;
  check(kitRowsOk, label + ": row 300 is the drum kit, never a direct art (no duplicate row)");
  if (slotOut != nullptr) *slotOut = slotCount;
  if (directOut != nullptr) *directOut = directCount;
}

// THE ORACLE EVIDENCE, BAKED AS EXPECTATIONS (the FF8 round's docs/68 section 68.8 twin; the FF9 run and
// its numbers are recorded in docs/76 sections 10-12). These are the distinct (SSA, LSAX) register pairs
// the real FF9 driver wrote in the PSF-SPU-Player trace for the named song, converted once to
// (absolute art id, byte addresses): SSA/LSAX register values are byte addresses / 8. The trace itself
// only gives addresses; `art` is the articulation the importer's source-sample map assigned. The test must
// not need the external checkout, so the measurement lives here as data. A regression that drops a sample,
// aliases a span wrongly or moves a loop base changes one of these addresses and fails here.
struct TraceKeyedSample {
  int art;
  std::uint32_t ssaReg;
  std::uint32_t lsaReg;
};

// 105 Vivi's Theme, 30 s: 21 distinct samples = the song collection's arts 1..14, 17, 19, 20, 23..26, 32.
constexpr TraceKeyedSample kTrace105[] = {
    {1, 0xBBA, 0xBBA},   {2, 0x1166, 0x1166}, {3, 0x171A, 0x171A}, {4, 0x1B4A, 0x1B4A},
    {5, 0x1E66, 0x1E66}, {6, 0x2166, 0x2166}, {8, 0x29B6, 0x2D8E}, {9, 0x2E18, 0x32A2},
    {10, 0x32F0, 0x37B8}, {11, 0x3840, 0x3C06}, {12, 0x3C4E, 0x3F5C}, {13, 0x4222, 0x446C},
    {14, 0x480E, 0x4BC0}, {17, 0x5856, 0x5BA6}, {19, 0x6224, 0x658E}, {20, 0x65B8, 0x65B8},
    {23, 0x6C28, 0x6C28}, {24, 0x6EB6, 0x6EB6}, {25, 0x7124, 0x7124}, {26, 0x735C, 0x735C},
    {32, 0x7CCA, 0x7CCA},
};

// 131 Zidane's Theme, 30 s: 15 distinct = arts 0..10 (the melodic slots) plus 19, 22, 29, 30.
constexpr TraceKeyedSample kTrace131[] = {
    {0, 0x620, 0xB90},  {1, 0x1020, 0x126A}, {2, 0x18F8, 0x1B80}, {3, 0x2010, 0x23CC},
    {4, 0x292A, 0x2AA8}, {5, 0x30FA, 0x3446}, {6, 0x384A, 0x3C96}, {7, 0x3F34, 0x4564},
    {8, 0x46FC, 0x4BE2}, {9, 0x4D76, 0x5076}, {10, 0x539C, 0x5620}, {19, 0x6C8A, 0x6C8A},
    {22, 0x7438, 0x7AE8}, {29, 0xAADA, 0xAADA}, {30, 0xAF16, 0xAF16},
};

// 205 Hunter's Chance, 30 s: 35 distinct = arts 0..18, 20, 21, 23..26, 28..33, 36..40. The largest set in
// the audit, and the only one with 32 source tracks reduced to 24 (8 tracks dropped).
constexpr TraceKeyedSample kTrace205[] = {
    {0, 0x620, 0x844},   {1, 0x89C, 0xBD4},   {2, 0x1028, 0x1242}, {3, 0x15B8, 0x17D8},
    {4, 0x1AB0, 0x1DAA}, {5, 0x1FBA, 0x2182}, {6, 0x21CA, 0x23D8}, {7, 0x23F6, 0x25BC},
    {8, 0x25E0, 0x27A8}, {9, 0x27B0, 0x27B0}, {10, 0x29F8, 0x29F8}, {11, 0x35FC, 0x35FC},
    {12, 0x3A1A, 0x3A1A}, {14, 0x42A4, 0x42A4}, {15, 0x4668, 0x4806}, {16, 0x4872, 0x494E},
    {17, 0x49B2, 0x49B2}, {18, 0x4B16, 0x4CF8}, {20, 0x507A, 0x52E4}, {21, 0x5378, 0x55BA},
    {23, 0x5908, 0x5A3A}, {24, 0x5A74, 0x5BE8}, {25, 0x5CC6, 0x5DAC}, {26, 0x5DEC, 0x5EFA},
    {28, 0x6106, 0x628C}, {29, 0x62AE, 0x64D0}, {30, 0x6530, 0x668C}, {31, 0x66E0, 0x67C4},
    {32, 0x68A8, 0x697E}, {33, 0x6A48, 0x6AFE}, {36, 0x7692, 0x7780}, {37, 0x77FE, 0x78C4},
    {38, 0x7940, 0x7A4E}, {39, 0x7ACA, 0x7EEA}, {40, 0x7EFE, 0x8482},
};

// 409 You're Not Alone!, 30 s: 9 distinct = arts 0..6 (melodic) plus 12, 13 (drum samples).
constexpr TraceKeyedSample kTrace409[] = {
    {0, 0x620, 0x7E4},  {1, 0xEA4, 0x11C2}, {2, 0x16C0, 0x16C0}, {3, 0x1934, 0x1934},
    {4, 0x1A5E, 0x1A5E}, {5, 0x1C10, 0x215E}, {6, 0x21A4, 0x26DC}, {12, 0x404E, 0x4262},
    {13, 0x4312, 0x45C0},
};

// 119 Fanfare, 30 s: the WINDOW document - 32 arts at absolute startArt 192, so every id below is
// 193..206 and a conversion that treated art ids as collection-relative could not produce these bytes.
constexpr TraceKeyedSample kTrace119[] = {
    {193, 0x9F76, 0xA1BC}, {194, 0xA31E, 0xA4F4}, {195, 0xA5A6, 0xAC4C}, {196, 0xAD68, 0xAD68},
    {197, 0xB184, 0xB184}, {199, 0xB4CE, 0xB838}, {200, 0xB862, 0xB862}, {201, 0xB9D6, 0xBC1A},
    {202, 0xBC44, 0xBD88}, {203, 0xBDD8, 0xBE98}, {204, 0xBF38, 0xC22A}, {206, 0xC3BA, 0xC5B8},
};

// 307 Ceremony for the Gods, 60 s: 18 distinct samples; its first note's written span is 5760 ticks and the
// real driver holds that voice for the whole trace (the tide document, docs/76 section 11). 5760 is also the
// note's SOUNDING duration, because VERSION_3_2 has no two-tick cut (docs/104 section 1.4, re-measured
// 2026-10-20); before that law was fixed the walk carried FF7's `delta - 2` and reported 5758.
constexpr TraceKeyedSample kTrace307[] = {
    {0, 0x620, 0xB42},  {1, 0xC18, 0x1008}, {2, 0x10DE, 0x146E}, {3, 0x1570, 0x1AB6},
    {4, 0x1B28, 0x2154}, {5, 0x221C, 0x27A6}, {6, 0x2826, 0x2C70}, {7, 0x2D30, 0x3162},
    {8, 0x32E4, 0x37F6}, {10, 0x3898, 0x566E}, {11, 0x587C, 0x66E4}, {12, 0x6946, 0x6946},
    {13, 0x6BB6, 0x6BB6}, {14, 0x7096, 0x7096}, {15, 0x798E, 0x798E}, {16, 0x7BBC, 0x7BBC},
    {17, 0x8422, 0x8422}, {18, 0x989C, 0x989C},
};

// Check one baked oracle table against the import's source-sample origin map: the sample must be present,
// the real driver's start address must be its identity, and the loop the driver programmed must be one of
// the art records that names that start (a zero-length placeholder keeps its own loop, so any alias counts).
void checkTraceKeyed(const Ff9Import& song, const TraceKeyedSample* table, std::size_t count,
                     const std::string& label) {
  int found = 0;
  int loopOk = 0;
  for (std::size_t i = 0; i < count; ++i) {
    const TraceKeyedSample& row = table[i];
    const akseq::codec::akao::Ff9SampleOrigin* sample = nullptr;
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
    char expected[32];
    std::snprintf(expected, sizeof(expected), "0x%X", static_cast<unsigned>(row.ssaReg * 8));
    char observed[32];
    std::snprintf(observed, sizeof(observed), "0x%X", static_cast<unsigned>(sample->spuStart));
    check(sample->spuStart == row.ssaReg * 8,
          label + ": art " + std::to_string(row.art) + "'s driver SSA is " + expected + " (import says " +
              observed + ")");
    bool loopMatches = false;
    for (const auto& [art, loopOffset] : sample->artLoops) {
      if (art == row.art && sample->collectionSpuDest + loopOffset == row.lsaReg * 8) loopMatches = true;
    }
    if (loopMatches) {
      ++loopOk;
    } else {
      check(false, label + ": art " + std::to_string(row.art) +
                       "'s driver LSAX is the loop of the art record that names its sample");
    }
  }
  check(found == static_cast<int>(count),
        label + ": every trace-keyed sample is present in the synthesized bank (" +
            std::to_string(found) + "/" + std::to_string(count) + ")");
  check(loopOk == static_cast<int>(count), label + ": every trace-keyed loop base is preserved");
}

// The origin table's own invariants: both address spaces agree with the art records, and the synthesized
// copy keeps the source's loop delta. This is the half of the audit that needs no trace at all.
void checkSampleOrigins(const Ff9Import& song, const std::string& label) {
  bool addressesOk = !song.samples.empty();
  bool loopDeltaOk = true;
  bool spansOk = true;
  const std::uint32_t bankEnd = song.bank.spuDest + static_cast<std::uint32_t>(song.bank.samples.size());
  for (const auto& origin : song.samples) {
    if (origin.spuStart != origin.collectionSpuDest + origin.sourceOffset) addressesOk = false;
    if (origin.spuLoop != origin.collectionSpuDest + origin.sourceLoopOffset) addressesOk = false;
    if (origin.bankStart < song.bank.spuDest || origin.bankStart >= bankEnd) addressesOk = false;
    if (origin.bankStart % 16 != 0) addressesOk = false;
    const std::uint32_t sourceDelta = origin.sourceLoopOffset - origin.sourceOffset;
    const std::uint32_t bankDelta = origin.bankLoop - origin.bankStart;
    if (sourceDelta != bankDelta) loopDeltaOk = false;
    if (origin.sourceLength == 0 || origin.arts.empty() || origin.art < 0) spansOk = false;
  }
  check(addressesOk, label + ": every source-sample origin names a real bank span and driver address");
  check(loopDeltaOk, label + ": the synthesized copy preserves every sample's loop delta");
  check(spansOk, label + ": every origin carries a span, an art and a source length");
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

    // Now give it a plausible header pair plus the source data this test pins: one key-split slot with
    // two regions, one direct articulation, and a two-record drum kit. The predicate must accept the
    // structural shape and the import must succeed.
    fake[seq + 0x06] = 0x00;
    fake[seq + 0x07] = 0x02;              // blockSize = 0x200 (seqLimit = seq + 0x204)
    fake[seq + 0x20] = 0x01;              // one track
    const std::uint32_t instrRel = 0x80;  // instrument set at seq+0x30+0x80 = seq+0xB0
    put32(fake, seq + 0x30, instrRel);
    const std::uint32_t drumRel = 0x1BC;  // kit at seq+0x34+0x1BC = seq+0x1F0 (two records)
    put32(fake, seq + 0x34, drumRel);
    put16(fake, seq + 0x40, 0x20);        // track 0's stream starts at seq+0x60
    // The track: select slot 0, carry the measured modulator/pitch-slide/slur bytes (docs/109), play a
    // key in the slot's first region; select direct art 5 and play again; enter drum mode, play kit
    // key 0; end. The command bytes are zero-clock, so they must not move the notes.
    const std::uint8_t track[] = {
        0xFE, 0x14, 0x00,                          // FE 14 slot 0
        0xA4, 0x04, 0x01,                          // A4 pitch slide: length 4, +1 semitone
        0xB4, 0x30, 0x01, 0x06,                    // B4 vibrato: delay 48, rate 1, shape 6
        0xB5, 0x0F,                                // B5 vibrato depth 15
        0xB6,                                      // B6 vibrato off
        0xB8, 0x18, 0x18, 0x0E,                    // B8 tremolo: delay 24, rate 24, shape 14
        0xB9, 0x40,                                // B9 tremolo depth 64
        0xBA,                                      // BA tremolo off
        0xCC, 0xCD,                                // CC slur on / CD slur off (CD must not be dropped)
        0x0B,                                      // note in slot 0's first region
        0xA1, 0x05, 0x0B,                          // direct art 5, note
        0xFE, 0x04, 0x00,                          // drum mode on
        0xA0};                                     // end (the 0x00 above is the kit-key-0 note)
    std::memcpy(fake.data() + seq + 0x60, track, sizeof(track));
    // Slot 0's region list at instr+0x20 = seq+0xD0; the all-zero 8-byte record after it terminates it.
    put16(fake, seq + 0xB0, 0x0000);
    for (int slot = 1; slot < 16; ++slot) {
      put16(fake, seq + 0xB0 + static_cast<std::size_t>(slot) * 2, 0xFFFF);
    }
    const std::uint8_t region0[] = {1, 0, 63, 5, 7, 3, 9, 100};  // art lo hi attack sr sm rr vol
    const std::uint8_t region1[] = {2, 64, 127, 6, 8, 5, 10, 110};
    std::memcpy(fake.data() + seq + 0xD0, region0, sizeof(region0));
    std::memcpy(fake.data() + seq + 0xD8, region1, sizeof(region1));
    // The kit: two records at seq+0x1F0, raw bytes, so the exposure's drum fields are asserted exactly.
    const std::uint8_t drums[2][8] = {
        {3, 40, 5, 7, 3, 9, 100, 0xC5},  // art relUnity attack sr sm rr attenuation pan/reverb
        {4, 45, 6, 8, 7, 10, 90, 0x7F},
    };
    std::memcpy(fake.data() + seq + 0x1F0, drums, sizeof(drums));
    const std::uint32_t nArts = 96;
    fake[coll + 0x14] = 0x00;
    fake[coll + 0x15] = 0x10;             // sampleSize = 0x1000
    fake[coll + 0x1C] = static_cast<std::uint8_t>(nArts);  // nArts = 96
    check(looksLikeFf9Image(fake), "the structural predicate accepts the two AKAO structures");
    auto imported = importFf9(fake, 0x80010000);
    check(imported.ok(), "the synthetic image imports (its headers bound themselves inside the image)");
    if (imported.ok()) {
      const Ff9Import& song = imported.value;
      check(song.stats.artCount == 96, "the synthetic image reports 96 arts");
      const auto& set = song.sourceInstruments;
      check(set.hasInstrumentSet, "the synthetic image exposes an instrument set");
      check(set.hasDrumKit, "the synthetic image exposes a drum kit");
      check(set.instruments.size() == 3, "the synthetic image exposes slot 0, direct art 5 and the kit");
      const auto* slot = findSourceInstrument(set, 0);
      check(slot != nullptr, "row 0 is the key-split slot");
      if (slot != nullptr) {
        check(slot->label == "Instrument slot 0", "row 0 carries the modal's slot label");
        check(!slot->drumKit && slot->directArt == -1, "row 0 is neither a direct art nor the kit");
        check(slot->regions.size() == 2, "row 0 has the synthetic slot's two regions");
        check(slot->program >= 0, "row 0 has a synthesized audition program");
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
        check(direct->directArt == 5 && direct->regions.empty() && !direct->drumKit &&
                  direct->label == "Direct art 5",
              "row 105 names absolute art 5 and has no regions");
      }
      const auto* kit = findSourceInstrument(set, 300);
      check(kit != nullptr, "the kit is row 300");
      if (kit != nullptr) {
        check(kit->drumKit && kit->regions.empty() && kit->label == "Drum kit",
              "row 300 is the kit row: drumKit, no regions, the modal's label");
      }
      check(set.drums.size() == 2, "the synthetic kit exposes two records");
      if (set.drums.size() == 2) {
        const auto& d0 = set.drums[0];
        check(d0.key == 0 && d0.art == 3 && d0.relUnity == 40 && d0.attack == 5 &&
                  d0.sustainRate == 7 && d0.sustainMode == 3 && d0.releaseRate == 9 &&
                  d0.attenuation == 100 && d0.panReverb == 0xC5,
              "drum record 0 is exposed byte for byte, panReverb included");
        const auto& d1 = set.drums[1];
        check(d1.key == 1 && d1.art == 4 && d1.relUnity == 45 && d1.attack == 6 &&
                  d1.sustainRate == 8 && d1.sustainMode == 7 && d1.releaseRate == 10 &&
                  d1.attenuation == 90 && d1.panReverb == 0x7F,
              "drum record 1 is exposed byte for byte, panReverb included");
      }
      // THE MODULATOR / PITCH-SLIDE / SLUR BYTES CARRY INTO THE MODEL (measured on the real V3_2 driver
      // this round, docs/109). Each command keeps its opcode and operands, so a converted FF9 song's
      // vibrato/tremolo/pitch-slide/slur is preserved for the player and for a re-export.
      const auto findConvertedEvent = [&song](std::uint8_t opcode) -> const akseq::codec::akao::Event* {
        for (const auto& convertedTrack : song.sequence.tracks) {
          for (const auto& event : convertedTrack.events) {
            if (event.opcode == opcode) return &event;
          }
        }
        return nullptr;
      };
      const auto* vibrato = findConvertedEvent(0xB4);
      check(vibrato != nullptr && vibrato->operandBytes == 3 && vibrato->raw[0] == 0x30 &&
                vibrato->raw[1] == 0x01 && vibrato->raw[2] == 0x06,
            "B4 vibrato keeps delay/rate/shape (48/1/6) in the model");
      const auto* vibratoDepth = findConvertedEvent(0xB5);
      check(vibratoDepth != nullptr && vibratoDepth->raw[0] == 0x0F,
            "B5 vibrato depth keeps 15 in the model");
      check(findConvertedEvent(0xB6) != nullptr, "B6 vibrato off is carried");
      const auto* tremolo = findConvertedEvent(0xB8);
      check(tremolo != nullptr && tremolo->operandBytes == 3 && tremolo->raw[0] == 0x18 &&
                tremolo->raw[1] == 0x18 && tremolo->raw[2] == 0x0E,
            "B8 tremolo keeps delay/rate/shape (24/24/14) in the model");
      const auto* tremoloDepth = findConvertedEvent(0xB9);
      check(tremoloDepth != nullptr && tremoloDepth->raw[0] == 0x40,
            "B9 tremolo depth keeps 64 in the model");
      check(findConvertedEvent(0xBA) != nullptr, "BA tremolo off is carried");
      const auto* slide = findConvertedEvent(0xA4);
      check(slide != nullptr && slide->operandBytes == 2 && slide->raw[0] == 4 && slide->raw[1] == 1,
            "A4 pitch slide keeps length 4 and +1 semitone in the model");
      check(findConvertedEvent(0xCC) != nullptr && findConvertedEvent(0xCD) != nullptr,
            "the CC/CD slur pair is carried (CD used to be dropped as a V3 no-op)");
      check(song.stats.droppedCommandEvents == 0,
            "no command event is dropped (" + std::to_string(song.stats.droppedCommandEvents) + ")");
      // THE NOTE-LENGTH LAW, FIXTURE-FREE. VERSION_3_2 has no `delta - 2` cut: an ordinary note sounds its
      // full written span and the next note keys on at its release frame (docs/104 Section 1.4, measured
      // with the real driver this round). The synthetic track's two notes are opcode 0x0B = pitch class 1,
      // duration index 0 = 192 ticks, so a conversion that still applied FF7's cut would report 190.
      // This is the guard that fails if the cut law ever comes back without needing an FF9PSF fixture.
      std::vector<std::int32_t> noteDurations;
      std::vector<std::int32_t> noteWrittenSpans;
      for (const auto& convertedTrack : song.sequence.tracks) {
        for (const auto& event : convertedTrack.events) {
          if (event.category != Category::Note) continue;
          noteDurations.push_back(event.duration);
          noteWrittenSpans.push_back(event.deltaTime);
        }
      }
      check(noteDurations.size() == 3,
            "the synthetic track converts all three notes (slot, direct art, drum: " +
                std::to_string(noteDurations.size()) + ")");
      bool fullSpans = !noteDurations.empty();
      bool spansAgree = !noteDurations.empty();
      for (const std::int32_t duration : noteDurations) fullSpans = fullSpans && duration == 192;
      for (std::size_t i = 0; i < noteDurations.size() && i < noteWrittenSpans.size(); ++i) {
        spansAgree = spansAgree && noteDurations[i] == noteWrittenSpans[i];
      }
      check(fullSpans,
            "every synthetic note sounds its full written 192-tick span (no VERSION_3_2 `delta - 2` cut)");
      check(spansAgree, "the synthetic notes' sounding duration equals their written span");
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
    int maxPrograms = 0;
    bool sourceSetOk = true;
    std::vector<std::string> failures;
    for (const auto& file : files) {
      const Loaded song = loadSong(file, optionsFor(file));
      if (!song.ok) {
        failures.push_back(file.filename().string() + ": " + song.detail);
        continue;
      }
      ++imported;
      maxPrograms = std::max(maxPrograms, song.import.stats.programs);
      if (song.import.stats.mergeFailed) ++mergeFailed;
      if (!song.import.sequence.tracks.empty()) {
        checkSequence(song.import.sequence, file.filename().string().substr(0, 3));
      }
      checkBank(song.import.bank, file.filename().string().substr(0, 3));
      checkSampleOrigins(song.import, file.filename().string().substr(0, 3));
      check(song.import.stats.programs <= 256,
            file.filename().string() + ": programs stay addressable by one A1 operand");
      check(song.import.stats.sequenceSeconds > 0.0,
            file.filename().string() + ": the converted span is positive");
      // THE SOURCE INSTRUMENT SET on every document: the row ids and shapes are the format's, the kit
      // row exists exactly when the kit table does, every drum record is index-keyed, and every modal
      // row has a source instrument with the same program. The counts against the census are checked
      // for two named documents in [6]; these invariants hold for all 108.
      const auto& set = song.import.sourceInstruments;
      if (set.hasDrumKit != !set.drums.empty()) sourceSetOk = false;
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
          if (!instrument.regions.empty() || instrument.row - 100 != instrument.directArt) {
            sourceSetOk = false;
          }
        }
        if (instrument.drumKit && (instrument.row != 300 || !instrument.regions.empty())) {
          sourceSetOk = false;
        }
      }
      for (std::size_t i = 0; i < set.drums.size(); ++i) {
        if (set.drums[i].key != static_cast<int>(i)) sourceSetOk = false;
      }
      int kitRows = 0;
      for (const auto& row : song.import.instrumentRows) {
        if (row.id == 300) {
          ++kitRows;
          if (row.label != "Drum kit") sourceSetOk = false;
        }
        const auto* instrument = findSourceInstrument(set, row.id);
        if (instrument == nullptr || instrument->program != row.program) sourceSetOk = false;
      }
      if (kitRows > 1) sourceSetOk = false;
    }
    check(imported == static_cast<int>(files.size()),
          std::to_string(imported) + "/" + std::to_string(files.size()) + " documents import");
    check(sourceSetOk, "every document's source instrument set has the format's row shapes and covers "
                       "every instrument row");
    // THE EXPORT CEILING. The converted sequence's `0xA1` operands must fit the FF7 host's 128-record
    // program table for `Convert Original / Replace Soundbank` to be possible at all; the corpus's largest
    // program table is the measured 48 (docs/76 section 12).
    check(maxPrograms == 48,
          "the corpus's largest program table is the measured 48 (a converted export needs " +
              std::to_string(maxPrograms) + " records of the FF7 host's 128)");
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

  // ---- [6] the source instrument set (slots, direct arts, drum kit) -------------------------------
  //
  // The converter bakes regions and drum records into FF7-shaped programs, which is right for playback
  // and useless as an instrument list (akao_source_instruments.h states why both exist). The counts
  // below are compared against the census (docs/75), a SECOND parser of the same image, so they are
  // not the importer grading its own work.
  {
    const fs::path file = fixtureDir / "105 Vivi's Theme.psf";
    const Loaded song = loadSong(file, optionsFor(file));
    check(song.ok, "105 imports for the source instrument set: " + song.detail);
    akseq::codec::akao::Ff9SampleCensus census;
    const bool haveCensus = censusFor(file, census);
    check(haveCensus, "105's independent census parses");
    if (song.ok && haveCensus) {
      int slots = 0;
      int directs = 0;
      checkSourceSetAgainstCensus(song.import, census, "105", &slots, &directs);
      int regionCount = 0;
      int realDrums = 0;
      for (const auto& instrument : song.import.sourceInstruments.instruments) {
        if (instrument.row < 16) regionCount += static_cast<int>(instrument.regions.size());
      }
      for (const auto& drum : song.import.sourceInstruments.drums) {
        if (!isZeroDrumRecord(drum)) ++realDrums;
      }
      std::printf("  source instruments: 105 = %d slot(s)/%d region(s), %d direct art(s), %zu kit "
                  "record(s) (%d real, census %d)\n",
                  slots, regionCount, directs, song.import.sourceInstruments.drums.size(), realDrums,
                  census.drumRecords);
    }
  }
  {
    // The two 32-art collections are where the ABSOLUTE art-id rule bites: an exposure that copied the
    // ids RELATIVE to startArt would put every art outside the document's own window (docs/72 §2).
    for (const char* name : {"119 Fanfare.psf", "209 Ukulele de Chocobo.psf"}) {
      const fs::path file = fixtureDir / name;
      if (!fs::exists(file)) continue;
      const Loaded song = loadSong(file, optionsFor(file));
      check(song.ok, std::string(name) + " imports for the source instrument set: " + song.detail);
      if (!song.ok) continue;
      const int artStart = song.import.stats.artStart;
      const int artEnd = artStart + song.import.stats.artCount;
      bool artsInWindow = true;
      for (const auto& instrument : song.import.sourceInstruments.instruments) {
        for (const auto& region : instrument.regions) {
          if (region.art < artStart || region.art >= artEnd) artsInWindow = false;
        }
        if (instrument.directArt >= 0 &&
            (instrument.directArt < artStart || instrument.directArt >= artEnd)) {
          artsInWindow = false;
        }
      }
      for (const auto& drum : song.import.sourceInstruments.drums) {
        if (isZeroDrumRecord(drum)) continue;
        if (drum.art < artStart || drum.art >= artEnd) artsInWindow = false;
      }
      check(artsInWindow, std::string(name) + ": every exposed art id is absolute, inside " +
                              std::to_string(artStart) + ".." + std::to_string(artEnd - 1));
      std::printf("  source instruments: %s = window %d..%d\n", name, artStart, artEnd - 1);
    }
  }
  {
    // 106 Feel My Blade, the document docs/72 §4 measured a kit for: 82 records, keys 36/38/54/59/80/81
    // present. Exact values, not "at least one".
    const fs::path file = fixtureDir / "106 Feel My Blade.psf";
    const Loaded song = loadSong(file, optionsFor(file));
    check(song.ok, "106 imports for the source instrument set: " + song.detail);
    akseq::codec::akao::Ff9SampleCensus census;
    const bool haveCensus = censusFor(file, census);
    check(haveCensus, "106's independent census parses");
    if (song.ok && haveCensus) {
      int slots = 0;
      int directs = 0;
      checkSourceSetAgainstCensus(song.import, census, "106", &slots, &directs);
      const auto& set = song.import.sourceInstruments;
      check(set.hasDrumKit, "106 exposes a drum kit");
      check(set.drums.size() == 82, "106's kit table is the measured 82 records (docs/72 section 4)");
      const int measuredKeys[] = {36, 38, 54, 59, 80, 81};
      bool keysPresent = true;
      for (int key : measuredKeys) {
        if (key < 0 || key >= static_cast<int>(set.drums.size())) {
          keysPresent = false;
          continue;
        }
        const auto& drum = set.drums[static_cast<std::size_t>(key)];
        if (drum.key != key || isZeroDrumRecord(drum)) keysPresent = false;
      }
      check(keysPresent, "106's kit has the measured nonzero keys 36/38/54/59/80/81");
      std::printf("  source instruments: 106 = %d slot(s)/%d direct art(s), kit %zu record(s) (%d real)\n",
                  slots, directs, set.drums.size(), census.drumRecords);
    }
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

  // ---- [7] the drum record defaults are baked into the converted stream ---------------------------
  //
  // docs/79 section 79.7.2 option A applied to FF9: a VERSION_3_2 drum record's attenuation, pan and
  // reverb-on have no FF7 instrument field, so the conversion writes them as the FF7 driver's own
  // 0xA3 / 0xAA / 0xC2-0xC3 events before each hit. The EXPECTED values come from the same source set the
  // pane shows, so a conversion that stopped carrying them cannot pass this by coincidence.
  {
    const fs::path file = fixtureDir / "106 Feel My Blade.psf";
    const Loaded song = loadSong(file, optionsFor(file));
    check(song.ok, "106 imports for the baked defaults: " + song.detail);
    if (song.ok) {
      std::set<int> expectedPans;
      bool anyAttenuation = false;
      bool anyReverbOff = false;
      for (const auto& drum : song.import.sourceInstruments.drums) {
        if (isZeroDrumRecord(drum)) continue;
        if ((drum.panReverb & 0x7F) != 64) expectedPans.insert(drum.panReverb & 0x7F);
        if (drum.attenuation != 127) anyAttenuation = true;
        if ((drum.panReverb & 0x80) == 0) anyReverbOff = true;
      }
      if (anyAttenuation) {
        check(song.import.stats.bakedVolumeEvents > 0,
              "106's non-unity attenuation is baked as 0xA3 events (" +
                  std::to_string(song.import.stats.bakedVolumeEvents) + ")");
      }
      if (anyReverbOff) {
        check(song.import.stats.bakedReverbEvents > 0,
              "106's dry records are baked as 0xC3 events (" +
                  std::to_string(song.import.stats.bakedReverbEvents) + ")");
      }
      bool foundExpectedPanBeforeNote = false;
      for (const auto& track : song.import.sequence.tracks) {
        for (std::size_t i = 0; i < track.events.size(); ++i) {
          const auto& e = track.events[i];
          if (e.opcode != 0xAA || e.operandBytes < 1) continue;
          if (expectedPans.count(e.operand) == 0) continue;
          // The bake's contract: the value lands on the note's tick, before the note it applies to.
          for (std::size_t j = i + 1; j < track.events.size() && track.events[j].tick == e.tick; ++j) {
            if (track.events[j].category == akseq::codec::akao::Category::Note) {
              foundExpectedPanBeforeNote = true;
            }
          }
        }
      }
      if (!expectedPans.empty()) {
        check(foundExpectedPanBeforeNote,
              "106's off-centre drum pans reach the stream as 0xAA before their note (" +
                  std::to_string(expectedPans.size()) + " distinct pan value(s))");
      }
      std::printf("  baked defaults: 106 = %d volume, %d pan, %d reverb event(s); %zu off-centre pan "
                  "value(s) expected\n",
                  song.import.stats.bakedVolumeEvents, song.import.stats.bakedPanEvents,
                  song.import.stats.bakedReverbEvents, expectedPans.size());
    }
  }

  // ---- [8] ORACLE: every sample the real driver keyed is imported, with its loop base -----------------
  //
  // The SSA/LSAX register pairs baked above were measured on the real FF9 driver with the PSF-SPU-Player
  // tracer (docs/76 section 10 records the command and the run). A sample the importer dropped, an address
  // arithmetic error, or a wrong loop base moves one of these addresses and fails here. 119 is the window
  // document: its art ids are absolute 193..206, so a collection-relative reading cannot match.
  {
    std::printf("[8] oracle: trace-keyed samples and loops are present in the synthesized bank\n");
    struct OracleCase {
      const char* file;
      const TraceKeyedSample* table;
      std::size_t count;
    };
    const OracleCase cases[] = {
        {"105 Vivi's Theme.psf", kTrace105, std::size(kTrace105)},
        {"131 Zidane's Theme.psf", kTrace131, std::size(kTrace131)},
        {"205 Hunter's Chance.psf", kTrace205, std::size(kTrace205)},
        {"409 You're Not Alone!.psf", kTrace409, std::size(kTrace409)},
        {"119 Fanfare.psf", kTrace119, std::size(kTrace119)},
        {"307 Ceremony for the Gods.psf", kTrace307, std::size(kTrace307)},
    };
    for (const OracleCase& c : cases) {
      const fs::path file = fixtureDir / c.file;
      if (!fs::exists(file)) continue;
      std::printf("  %s\n", c.file);
      Loaded song = loadSong(file, optionsFor(file));
      check(song.ok, std::string(c.file) + " imports: " + song.detail);
      if (!song.ok) continue;
      check(song.import.samples.size() >= c.count,
            std::string(c.file) + " imports at least the driver-keyed sample count");
      checkTraceKeyed(song.import, c.table, c.count, c.file);
    }
  }

  // ---- [9] THE PROGRAM TABLE IS GLOBAL, AND THE BAKED A1 NUMBERS NAME IT ------------------------------
  //
  // Each track's walk numbers its programs from zero in its own table; importFf9 merges them into one bank
  // table and MUST rewrite that track's A1 operands to the merged numbers. Without the remap the second
  // track's program number names whichever program the MERGED table happened to store at that index - the
  // FF8 round measured 152 of 153 wrong on 102. Corpus-wide this conversion globalised 55,575 references
  // (docs/76 section 11). 105 keeps all 22 source tracks, so output track i is source track i and the
  // comparison is exact; `sourceTrackPrograms` is the merge's own record of the first-use order, which is
  // exactly the order the A1 events appear in. This check fails if the remap is removed.
  {
    const fs::path file = fixtureDir / "105 Vivi's Theme.psf";
    if (fs::exists(file)) {
      std::printf("[9] 105 Vivi's Theme: track-local program numbers are globalised into the bank table\n");
      Loaded song = loadSong(file, optionsFor(file));
      check(song.ok, "105 imports: " + song.detail);
      if (song.ok) {
        check(song.import.sourceTrackPrograms.size() ==
                  static_cast<std::size_t>(song.import.stats.sourceTracks),
              "the source-track program table covers every source track");
        check(song.import.sequence.tracks.size() == song.import.sourceTrackPrograms.size(),
              "105 keeps every source track as its own converted track");
        bool allMatch = true;
        bool sawGlobalised = false;
        std::size_t globalisedPrograms = 0;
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
            if (expected[i] != static_cast<int>(i)) {
              sawGlobalised = true;
              ++globalisedPrograms;
            }
          }
        }
        check(allMatch, "every track's baked A1 numbers are the shared-bank programs its walk created");
        check(sawGlobalised, "at least one track's program numbers needed globalising (the pre-fix defect)");
        check(globalisedPrograms > 20,
              "105 has the measured scale of the defect: programs whose merged index differs from their "
              "track-local index (" + std::to_string(globalisedPrograms) + ")");
      }
    }
  }

  // ---- [10] COUNTED LOOPS RE-ENTER AFTER THE LoopStart, NOT AT IT -------------------------------------
  //
  // The driver's 0xC8 handler pushes the stream pointer AFTER the opcode. Re-entering at the 0xC8 pushed a
  // fresh frame and count every pass: 205 Hunter's Chance converted with 6,776 notes and 9,337 counted-loop
  // passes instead of the fixed 7,483 / 5,251 (identical converted seconds, because the file's length tag
  // caps the span - the tag clamp hides the inflation in the time figure, which is why this check counts
  // notes and passes, and docs/76 section 11 also measures the converted-note/trace-key-on match). The
  // bounds sit between the two measured forms, so reverting the fix fails them.
  {
    const fs::path file = fixtureDir / "205 Hunter's Chance.psf";
    if (fs::exists(file)) {
      std::printf("[10] 205 Hunter's Chance: hot counted loops do not inflate the timeline\n");
      Loaded song = loadSong(file, optionsFor(file));
      check(song.ok, "205 imports: " + song.detail);
      if (song.ok) {
        std::printf("  converted %.2f s, notes %d, loop passes %d\n",
                    song.import.stats.sequenceSeconds, song.import.stats.notes,
                    song.import.stats.loopPasses);
        check(song.import.stats.notes > 7200,
              "205's note count is the song's, not the 6,776 the at-the-C8 re-entry produced");
        check(song.import.stats.loopPasses < 7000,
              "205's counted-loop passes are the song's, not the inflated 9,337");
        check(song.import.stats.sequenceSeconds > 180.0 && song.import.stats.sequenceSeconds < 240.0,
              "205's converted span follows its 207 s length tag");
      }
    }
  }

  // ---- [11] DRUM PITCH COMES FROM THE RECORD'S relative unity key -------------------------------------
  //
  // The conversion emits a drum note at `record.relUnity`, because the converted FF7 articulation already
  // carries the art's unity key and pitch multiplier; the real driver pitches the hit from that byte
  // (`record + 1`, docs/79 section 79.14). 131's record 36 names art 19 with relUnity 60 against the art's
  // unity key 72: emitting the art unity played that hit an octave sharp (the FF8 round measured 19
  // semitones on 908 and 7 on 318a; the FF9 oracle measured the traced PITCH 1393 = 4096*2^((60-72)/12)
  // with the record's relUnity, docs/76 section 11).
  {
    const fs::path file = fixtureDir / "131 Zidane's Theme.psf";
    if (fs::exists(file)) {
      std::printf("[11] 131 Zidane's Theme: drum notes are emitted at the record's relUnity\n");
      Loaded song = loadSong(file, optionsFor(file));
      check(song.ok, "131 imports: " + song.detail);
      if (song.ok) {
        check(!song.import.drums.empty(), "131's drum kit table is exposed");
        std::map<int, int> relUnityByArt;
        std::map<int, int> artUnityByArt;
        int recordsWithUnityMismatch = 0;
        for (const auto& drum : song.import.drums) {
          if (drum.art == 0 && drum.relUnity == 0) continue;  // all-zero padding slot
          relUnityByArt[drum.art] = drum.relUnity;
          const akseq::codec::akao::Ff9SampleOrigin* sample = nullptr;
          for (const auto& origin : song.import.samples) {
            for (int art : origin.arts) {
              if (art == drum.art) sample = &origin;
            }
          }
          if (sample != nullptr) {
            artUnityByArt[drum.art] = sample->unityKey;
            if (sample->unityKey != drum.relUnity) ++recordsWithUnityMismatch;
          }
        }
        check(recordsWithUnityMismatch >= 1,
              "131 has drum records whose relUnity differs from the art unity key (the pitch defect)");
        const auto record36 = relUnityByArt.find(19);
        check(record36 != relUnityByArt.end() && record36->second == 60,
              "131's measured record names art 19 at relUnity 60");
        check(artUnityByArt.find(19) == artUnityByArt.end() || artUnityByArt[19] == 72,
              "art 19's own unity key is 72, so the record is 12 semitones below it");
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
        check(drumNotesChecked > 0, "131's converted sequence has drum notes");
        check(drumNotesAtRelUnity,
              "every converted drum note is emitted at its record's relUnity, not the art's unity key");
      }
    }
  }

  // ---- [12] DIRECT-ARTICULATION ENVELOPES ARE THE ART RECORD, BOTH WORDS ------------------------------
  //
  // A track that plays an absolute art directly (Mode::Direct, `A1`/`FE 14`) has no region, so the driver
  // plays the art's own ADSR1/ADSR2. The first version composed `(adsr2 & 0x2000) | (adsr2 & 0x20)` there -
  // the only two bits the region path re-applies - which zeroed sustain rate/mode and release rate. 416
  // Final Battle is the ONE FF9 document with direct-art notes (296); its direct arts all carry ADSR2
  // 0x5FC7, so the masked form would be 0x0000. The oracle (traced ADSR registers, 51 direct-art key-ons in
  // the first 30 s) agreed with the art bytes and not with the masked form: docs/76 section 11.
  {
    const fs::path file = fixtureDir / "416 Final Battle.psf";
    if (fs::exists(file)) {
      std::printf("[12] 416 Final Battle: direct-art programs carry the art's whole ADSR2\n");
      Loaded song = loadSong(file, optionsFor(file));
      check(song.ok, "416 imports: " + song.detail);
      if (song.ok) {
        // The inverse of `fieldsFromRegister`, the same packing the FF7 record uses (akao_bank.cpp).
        const auto recordAdsr = [](const akseq::play::AkaoArticulation& art) {
          const auto& f = art.adsrFields;
          const std::uint16_t adsr1 = static_cast<std::uint16_t>(
              ((f[5] & 4u) ? 0x8000u : 0u) | (static_cast<std::uint16_t>(f[0] & 0x7Fu) << 8) |
              (static_cast<std::uint16_t>(f[1] & 0x0Fu) << 4) | static_cast<std::uint16_t>(f[2] & 0x0Fu));
          const std::uint16_t adsr2 = static_cast<std::uint16_t>(
              ((f[6] & 4u) ? 0x8000u : 0u) | ((f[6] & 2u) ? 0x4000u : 0u) |
              (static_cast<std::uint16_t>(f[3] & 0x7Fu) << 6) | ((f[7] & 4u) ? 0x20u : 0u) |
              static_cast<std::uint16_t>(f[4] & 0x1Fu));
          return std::pair<std::uint16_t, std::uint16_t>{adsr1, adsr2};
        };
        int directPrograms = 0;
        int matched = 0;
        int maskedWouldDiffer = 0;
        bool sawFiveFcSeven = false;
        for (std::size_t p = 0; p < song.import.programRow.size(); ++p) {
          // Direct-art rows are 100+art absolute ids; row 300 is the drum kit and is NOT a direct art (the
          // FF9 art space reaches 355, which is why the kit id has to be excluded explicitly).
          if (song.import.programRow[p] < 100 || song.import.programRow[p] == 300) continue;
          ++directPrograms;
          const int artId = p < song.import.programArtIds.size() ? song.import.programArtIds[p] : -1;
          const akseq::codec::akao::Ff9SampleOrigin* sample = nullptr;
          for (const auto& origin : song.import.samples) {
            for (int art : origin.arts) {
              if (art == artId) sample = &origin;
            }
          }
          if (sample == nullptr || p >= song.import.bank.articulations.size()) continue;
          const auto [adsr1, adsr2] = recordAdsr(song.import.bank.articulations[p]);
          if (adsr1 == sample->adsr1 && adsr2 == sample->adsr2) ++matched;
          if (sample->adsr2 == 0x5FC7) sawFiveFcSeven = true;
          const std::uint16_t masked =
              static_cast<std::uint16_t>((sample->adsr2 & 0x2000) | (sample->adsr2 & 0x20));
          if (masked != sample->adsr2) ++maskedWouldDiffer;
        }
        check(directPrograms >= 1, "416's converted bank has direct-art programs (" +
                                       std::to_string(directPrograms) + ")");
        check(matched == directPrograms,
              "every direct-art program's bank record is the source art's ADSR1/ADSR2 (" +
                  std::to_string(matched) + "/" + std::to_string(directPrograms) + ")");
        check(sawFiveFcSeven, "the measured direct art carries ADSR2 0x5FC7");
        check(maskedWouldDiffer == directPrograms,
              "the pre-fix masked ADSR2 would differ on every direct-art program (the regression guard)");
      }
    }
  }

  // ---- [13] A TIE EXTENDS ITS NOTE ACROSS CONTROL EVENTS THAT SIT BETWEEN THEM ------------------------
  //
  // The old fold rule extended a note only while the immediately preceding emitted event was the note.
  // FF9's streams interleave parameter changes with the ties of a held note (78 of the 108 documents
  // contain such ties, like FF8's 70 of 86), so every tie after the first interleaved control was orphaned.
  // 307 Ceremony for the Gods opens with it: the raw stream of track 0 is Note(96) + Tie(48) + a run of
  // interleaved control/tie pairs = a 5760-tick first note (110.8 s at the song's tempo; the sounding span
  // is the full written span, because V3_2 has no two-tick cut - docs/104 section 1.4). Measured against
  // the real driver: it keys the pad once at 0.073 s on voice 0 and that voice's ENVX stays > 0 for the
  // whole 60 s trace with no key-off and no re-use. The old rule emitted 190 ticks (3.65 s).
  {
    const fs::path file = fixtureDir / "307 Ceremony for the Gods.psf";
    if (fs::exists(file)) {
      std::printf("[13] 307 Ceremony for the Gods: ties extend the note across interleaved controls\n");
      Loaded song = loadSong(file, optionsFor(file));
      check(song.ok, "307 imports: " + song.detail);
      if (song.ok) {
        const Event* first = nullptr;
        const Track* firstTrack = nullptr;
        for (const auto& track : song.import.sequence.tracks) {
          for (const auto& e : track.events) {
            if (e.category != Category::Note) continue;
            if (first == nullptr || e.tick < first->tick) {
              first = &e;
              firstTrack = &track;
            }
          }
        }
        check(first != nullptr, "307 has a note");
        if (first != nullptr && firstTrack != nullptr) {
          check(first->tick == 0, "307's pad starts at tick 0");
          // THE SOUNDING DURATION IS THE WHOLE WRITTEN SPAN. The FF7 driver cuts a note two ticks before the
          // next event; VERSION_3_2 does not (docs/104 section 1.4: the oracle trace writes the KEYOFF mask
          // and the next KEYON mask in the SAME frame). So `duration` must equal `deltaTime` here - the same
          // 5760 ticks the exporter writes. If this ever reads 5758 again, the FF7 cut law has come back -
          // which is exactly what the first version of this check asserted (5758 duration, 5760 deltaTime).
          check(first->duration == 5760,
                "307's pad keeps the whole written span: 5760 ticks, not the 190 the adjacent-tie rule "
                "left (duration " + std::to_string(first->duration) + ")");
          check(first->deltaTime == 5760,
                "the image-less model gives the pad its whole written span so the exporter can carry it "
                "(deltaTime " + std::to_string(first->deltaTime) + ")");
          check(first->duration == first->deltaTime,
                "the sounding duration equals the written span on V3_2 (duration " +
                    std::to_string(first->duration) + ", deltaTime " +
                    std::to_string(first->deltaTime) + ")");
          int controlsInside = 0;
          for (const auto& e : firstTrack->events) {
            if (e.category == Category::Control && e.tick > 0 && e.tick < first->duration) {
              ++controlsInside;
            }
          }
          check(controlsInside >= 5,
                "the stream really interleaves control events inside the pad's span (" +
                    std::to_string(controlsInside) + ")");
          // AND NO LATER NOTE ON THE TRACK STARTS INSIDE THE PAD'S SPAN, so the assertion above is this
          // note's duration and not a different note's.
          for (const auto& e : firstTrack->events) {
            if (e.category == Category::Note && &e != first) {
              check(e.tick >= first->duration, "the next note on the pad's track starts after the pad ends");
              break;
            }
          }
        }
      }
    }
  }

  // ---- [14] EXPORT AGREEMENT: THE CONVERTED SEQUENCE AND THE SPLICED FF7 BANK --------------------------
  //
  // The end-to-end plan the shell uses for `Convert Original / Replace Soundbank`, and the arranged rule,
  // without the GUI (the FF8 round's [10] twin; the oracle run of the resulting files is docs/76 section
  // 12):
  //   * CONVERT ORIGINAL: the exported sequence's baked programs are compacted to `max A1 + 1` records,
  //     spliced into the FF7 host image's own art table and sample section, and the rest of the host's
  //     record table is left intact (a zeroed tail crashed the real FF7 driver on FF8).
  //   * ARRANGE: the sequence's program numbers are rewritten to FF7 programs (arrangeFf9SequenceOnFf7)
  //     and NO bank is written - the arranged file carries the host's bank untouched.
  {
    const fs::path hostFile = fixtureDir.parent_path() / "FF7PSF" / "101 The Prelude.minipsf";
    const fs::path file = fixtureDir / "105 Vivi's Theme.psf";
    if (fs::exists(hostFile) && fs::exists(file)) {
      std::printf("[14] 105 Vivi's Theme: export plan (sequence <-> FF7 host bank, arranged rule)\n");
      Loaded song = loadSong(file, optionsFor(file));
      check(song.ok, "105 imports for export: " + song.detail);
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
          // THE SEQUENCE ID IS 1, NOT 0 (docs/76 section 12). The real FF7 driver treats sequence id 0 as
          // "no sequence": a converted export with id 0 ran the driver and keyed only the register-reset
          // voices (measured on 105: 2 key-ons and 0 voices in ENVX over 15 s), while the same file with
          // id 1 keys the song. The source id is not carried because the player reserves 82.
          check(song.import.sequence.id == 1,
                "the converted sequence id is 1 (0 means 'no sequence' to the real FF7 driver)");
          // THE EXPORTED SEQUENCE AND THE BANK MUST AGREE ON THE PROGRAM TABLE.
          int maxA1 = -1;
          for (const auto& track : song.import.sequence.tracks) {
            for (const auto& e : track.events) {
              if (e.opcode == 0xA1 && e.operandBytes >= 1) maxA1 = std::max(maxA1, e.operand);
            }
          }
          check(maxA1 >= 0, "105's converted sequence bakes program changes");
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
              // THE HOST'S UNUSED RECORDS ARE KEPT, NOT ZEROED (the FF8 crash the oracle measured).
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
          // FF7 driver's one-byte program space.
          std::map<int, int> rowFallback;
          for (std::size_t p = 0; p < song.import.programRow.size(); ++p) {
            const int row = song.import.programRow[p];
            if (row >= 0) rowFallback.emplace(row, static_cast<int>(p) & 0x7F);
          }
          const int mappedRow = song.import.programRow.empty() ? -1 : song.import.programRow[0];
          const std::size_t rewritten = akseq::codec::akao::arrangeFf9SequenceOnFf7(
              arranged, song.import.programRow, mapping);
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

          // THE HEADLESS AKSEQ_FF9_ARRANGE_DEMO PATH USES AN EMPTY MAPPING. Even then each row must fall back
          // to ONE program, or the strings would change FF7 samples at their key-split points.
          akseq::codec::akao::Sequence demo = song.import.sequence;
          const std::size_t demoRewritten =
              akseq::codec::akao::arrangeFf9SequenceOnFf7(demo, song.import.programRow, {});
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
          // no sample-selecting data may change.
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
            const auto arrangedBank = akseq::codec::akao::arrangeFf9BankOnFf7(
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
          }
        }
      }
    } else {
      std::printf("  SKIP: FF7PSF/101 The Prelude.minipsf is not present\n");
    }
  }

  // ---- [15] A DROPPED CONDUCTOR TRACK MUST NOT SILENCE THE SONG'S TEMPO ---------------------------------
  //
  // 413 Place of Memory has 32 source tracks and cannot fit 24 channels, so the fallback keeps the busiest
  // tracks - and the only `FE 00` tempo lives on source track 0 (34 notes), which stopped making the top
  // 24 once the counted loops were expanded correctly. The converted sequence then carried no tempo event
  // at all and played at the model's default period: measured span 200.1 s against the file's 217 s
  // `length` tag. Tempo is a global stream fact, so the import writes the song's first tempo (raw word
  // 16384 rescaled to the FF7 driver's 16125) on the first output track. The converted span then matches
  // the tag again (216.8 s).
  {
    const fs::path file = fixtureDir / "413 Place of Memory.psf";
    if (fs::exists(file)) {
      std::printf("[15] 413 Place of Memory: the dropped conductor track's tempo is still in the stream\n");
      Loaded song = loadSong(file, optionsFor(file));
      check(song.ok, "413 imports: " + song.detail);
      if (song.ok) {
        bool anyTempo = false;
        int tempoPeriod = 0;
        for (const auto& track : song.import.sequence.tracks) {
          for (const auto& e : track.events) {
            if (e.opcode != 0xE8 || e.operandBytes < 2) continue;
            anyTempo = true;
            tempoPeriod = static_cast<int>(e.raw[0] | (static_cast<int>(e.raw[1]) << 8));
            break;
          }
          if (anyTempo) break;
        }
        check(anyTempo, "413's converted sequence carries a tempo event even though its conductor track "
                        "was dropped");
        check(tempoPeriod == 16125,
              "the injected tempo is the source word 16384 rescaled to the FF7 divisor's 16125 (got " +
                  std::to_string(tempoPeriod) + ")");
        bool reported = false;
        for (const auto& line : song.import.stats.diagnostics) {
          if (line.find("first tempo") != std::string::npos) reported = true;
        }
        check(reported, "the import reports that the tempo-bearing source track was dropped");
        check(song.import.stats.sequenceSeconds > 216.0 && song.import.stats.sequenceSeconds < 218.0,
              "413's converted span matches its 217 s tag again (was 200 s without the tempo event)");
      }
    }
  }

  // ---- [16] THE INSTRUMENT ENVELOPE IS BAKED, AND IT IS THE SOURCE RECORD'S ENVELOPE -------------------
  //
  // The user's rule: "When converting a song to anything below FF8: ... ADSRs should be baked into the musical
  // sequence when converted." The bake writes 0xAD/0xB7/0xB1/0xBB/0xB2 after every program change; these
  // checks compare each cluster against the SOURCE record composed over its art base (docs/62 section 9.3 /
  // docs/72 section 7), not against the bank the converter synthesized. 105 and 131 cover the region and
  // drum-record paths; 416 covers the direct-art path (296 direct-art notes).
  {
    struct SongCase {
      const char* file;
      const char* name;
      bool wantRegion;
      bool wantDirect;
      bool wantDrum;
    };
    const SongCase cases[] = {
        {"105 Vivi's Theme.psf", "105 Vivi's Theme", true, false, true},
        {"131 Zidane's Theme.psf", "131 Zidane's Theme", true, false, true},
        {"416 Final Battle.psf", "416 Final Battle", true, true, false},
    };
    for (const SongCase& c : cases) {
      const fs::path file = fixtureDir / c.file;
      if (!fs::exists(file)) {
        std::printf("  SKIP: FF9PSF/%s is not present\n", c.file);
        continue;
      }
      std::printf("[16] %s: the instrument envelope is baked from the source record\n", c.name);
      const Loaded song = loadSong(file, optionsFor(file));
      check(song.ok, std::string(c.name) + " imports for the envelope bake: " + song.detail);
      if (!song.ok) continue;
      check(song.import.stats.bakedEnvelopeEvents > 0,
            std::string(c.name) + "'s instrument envelopes are baked (" +
                std::to_string(song.import.stats.bakedEnvelopeEvents) + " envelope event(s))");
      checkEnvelopeClusters(song.import, c.name);
      const EnvelopePathCounts counts = checkSourceEnvelopePaths(song.import);
      std::printf("  %s: %s\n", c.name, envelopePathSummary(counts).c_str());
      if (c.wantRegion) {
        check(counts.region > 0, std::string(c.name) + " exercises the melodic REGION envelope path");
      }
      if (c.wantDirect) {
        check(counts.direct > 0, std::string(c.name) + " exercises the DIRECT-ART envelope path");
      }
      if (c.wantDrum) {
        check(counts.drum > 0, std::string(c.name) + " exercises the DRUM-RECORD envelope path");
      }
      check(counts.mismatched == 0,
            std::string(c.name) + ": every cluster equals the source record composed over its art base (" +
                envelopePathSummary(counts) + ")");
      check(counts.unmatched == 0,
            std::string(c.name) + ": every envelope cluster is attributed to a source instrument path (" +
                envelopePathSummary(counts) + ")");
    }
  }

  // ---- [17] ARRANGED MODE: ONE INSTRUMENT = ONE HOST PROGRAM, AND NO SAMPLES CHANGED --------------------
  //
  // The user's rule: "When Arranged to a driver that doesn't support them, multi-sample changes for
  // instruments like the strings for example should be treated as one sample and samples shouldn't be
  // changed." The arranged path rewrites A1 operands only, so a key-split instrument's baked programs (one
  // per region) must all name ONE host program: one sample. This is checked on 105 and 412, the two arranged
  // fixtures docs/76 section 12 proves through the real driver, for the empty-mapping headless demo path and
  // for a full row mapping.
  {
    const fs::path hostFile = fixtureDir.parent_path() / "FF7PSF" / "101 The Prelude.minipsf";
    if (!fs::exists(hostFile)) {
      std::printf("  SKIP: FF7PSF/101 The Prelude.minipsf is not present\n");
    } else {
      std::optional<akseq::play::AkaoBank> host;
      auto chain = akseq::psf::loadChain(hostFile);
      if (chain.ok()) {
        auto flat = akseq::psf::flatten(chain.value);
        if (flat.ok()) {
          auto bank = akseq::play::AkaoBank::find(flat.value.image);
          if (bank.has_value()) host = std::move(bank.value());
        }
      }
      check(host.has_value(), "the FF7 host bank loads for the arranged checks");
      if (host.has_value()) {
        for (const char* name : {"105 Vivi's Theme.psf", "412 Assault of the White Dragons.psf"}) {
          const fs::path file = fixtureDir / name;
          if (!fs::exists(file)) {
            std::printf("  SKIP: FF9PSF/%s is not present\n", name);
            continue;
          }
          std::printf("[17] %s: arranged mode gives each instrument ONE host program\n", name);
          const Loaded song = loadSong(file, optionsFor(file));
          check(song.ok, std::string(name) + " imports for the arranged one-sample check: " + song.detail);
          if (!song.ok) continue;
          std::map<int, int> rowFallback;
          for (std::size_t p = 0; p < song.import.programRow.size(); ++p) {
            const int row = song.import.programRow[p];
            if (row >= 0) rowFallback.emplace(row, static_cast<int>(p) & 0x7F);
          }
          const auto run = [&](const std::map<int, int>& mapping, const std::string& which) {
            akseq::codec::akao::Sequence arranged = song.import.sequence;
            const std::size_t rewritten = akseq::codec::akao::arrangeFf9SequenceOnFf7(
                arranged, song.import.programRow, mapping);
            check(rewritten > 0, which + ": arrange rewrites program changes");
            bool oneTargetPerRow = true;
            bool targetsOk = true;
            bool operandsLegal = true;
            bool onlyA1 = arranged.tracks.size() == song.import.sequence.tracks.size();
            std::map<int, std::set<int>> targets;
            for (std::size_t t = 0; t < arranged.tracks.size() && onlyA1; ++t) {
              if (arranged.tracks[t].events.size() != song.import.sequence.tracks[t].events.size()) {
                onlyA1 = false;
                break;
              }
              for (std::size_t i = 0; i < arranged.tracks[t].events.size(); ++i) {
                const auto& a = arranged.tracks[t].events[i];
                const auto& b = song.import.sequence.tracks[t].events[i];
                if (a.opcode != 0xA1) {
                  if (a.opcode != b.opcode || a.operand != b.operand || a.tick != b.tick) onlyA1 = false;
                  continue;
                }
                if (a.operandBytes < 1) continue;
                const int row = b.operand >= 0 && b.operand < static_cast<int>(song.import.programRow.size())
                                    ? song.import.programRow[static_cast<std::size_t>(b.operand)]
                                    : -1;
                targets[row].insert(a.operand);
                const auto mapped = mapping.find(row);
                const auto own = rowFallback.find(row);
                const int want = mapped != mapping.end() ? (mapped->second & 0x7F)
                                 : own != rowFallback.end() ? own->second
                                                            : (b.operand & 0x7F);
                if (a.operand != want) targetsOk = false;
                if (a.operand > 127 || a.operand >= static_cast<int>(host->articulationCount())) {
                  operandsLegal = false;
                }
              }
            }
            for (const auto& [row, set] : targets) {
              if (row >= 0 && set.size() != 1) oneTargetPerRow = false;
            }
            check(oneTargetPerRow, which +
                                       ": every program of an instrument row maps to ONE host program (a "
                                       "key-split instrument is one sample)");
            check(targetsOk, which + ": every A1 took the mapped program, or the row representative");
            check(operandsLegal, which + ": every A1 operand is a legal host program (<= 127, inside the bank)");
            check(onlyA1, which + ": only A1 operands change (no note, effect or sample data)");
          };
          run({}, "empty mapping (the AKSEQ_FF9_ARRANGE_DEMO path)");
          std::map<int, int> fullMapping;
          int rowIndex = 0;
          for (const auto& row : song.import.instrumentRows) fullMapping[row.id] = 10 + (rowIndex++ % 60);
          run(fullMapping, "full row mapping");
        }
      }
    }
  }

  // ---- [18] KEEPING THE TRACKS (the user's rule, docs/86) ---------------------------------------------
  //
  // With a dynamic (FF9/FF8) OUTPUT target the shell passes `maxModelTracks = kMaxModelTracks` (32) and
  // `mergeEmptyTracks = false`, so a >24-track document keeps every part: the output driver's allocator
  // places each note on the same 24 voices, which is what the real driver does and what the static
  // conversion's merge could not represent. The static default is measured by [3] and must not change.
  {
    const fs::path file = fixtureDir / "416 Final Battle.psf";
    if (!fs::exists(file)) {
      std::printf("  SKIP: FF9PSF/416 Final Battle.psf is not present\n");
    } else {
      std::printf("[18] 416 Final Battle: a dynamic target keeps every track\n");
      const Loaded dynamic = loadSong(file, [] {
        akseq::codec::akao::Ff9ImportOptions options;
        options.mergeEmptyTracks = false;
        options.maxModelTracks = akseq::codec::akao::kMaxModelTracks;
        return options;
      }());
      check(dynamic.ok, "416 imports for the kept-track check: " + dynamic.detail);
      if (dynamic.ok) {
        check(dynamic.import.stats.sourceTracks > 24, "416 has more source tracks than the PS1 has voices");
        // 416's 32 source tracks include five that carry no events at all; the importer drops an EMPTY
        // part (nothing to hear) but no track with content, and the model's mask must describe exactly the
        // tracks that exist. `droppedTracks`/`mergedTracks` staying zero is the "nothing was sacrificed"
        // part of the user's rule.
        check(dynamic.import.sequence.tracks.size() > 24,
              "416 keeps more tracks than the 24-voice static ceiling under a dynamic target (" +
                  std::to_string(dynamic.import.sequence.tracks.size()) + ")");
        check(static_cast<int>(dynamic.import.sequence.tracks.size()) ==
                  dynamic.import.stats.keptTracks,
              "416's sequence and its own kept-track count agree");
        check(dynamic.import.stats.mergedTracks == 0, "416 merges nothing when the target is dynamic");
        check(dynamic.import.stats.mergedLanes == 0, "416 creates no shared lane when the target is dynamic");
        check(dynamic.import.stats.droppedTracks == 0, "416 drops no non-empty track when the target is dynamic");
        const std::size_t tracks = dynamic.import.sequence.tracks.size();
        const std::uint32_t expectedBits =
            tracks >= 32 ? 0xFFFFFFFFu : ((std::uint32_t{1} << tracks) - 1u);
        check(dynamic.import.sequence.trackBits == expectedBits,
              "416's kept-track model track mask covers every track it holds");
        // THE STATIC DEFAULT ON THE SAME DOCUMENT still reduces to what the FF7 driver can sound, so the
        // option is a real branch rather than a number nothing reads.
        const Loaded stat = loadSong(file, optionsFor(file));
        check(stat.ok, "416 still imports for the static target");
        if (stat.ok) {
          check(static_cast<int>(stat.import.sequence.tracks.size()) <= 24,
                "416 under the static default still fits 24 channels");
          check(stat.import.sequence.tracks.size() < dynamic.import.sequence.tracks.size(),
                "the dynamic target keeps strictly more tracks than the static one");
        }
      }
    }
  }

  std::printf("ff9_import: %d check(s), %d failure(s)\n", g_checks, g_failures);
  return g_failures == 0 ? 0 : 1;
}
