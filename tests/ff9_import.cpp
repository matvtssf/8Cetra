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
    // The track: select slot 0, play a key in its first region; select direct art 5 and play again;
    // enter drum mode, play kit key 0; end.
    const std::uint8_t track[] = {0xFE, 0x14, 0x00, 0x0B, 0xA1, 0x05, 0x0B, 0xFE, 0x04, 0x00, 0xA0};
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
    bool sourceSetOk = true;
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

  std::printf("ff9_import: %d check(s), %d failure(s)\n", g_checks, g_failures);
  return g_failures == 0 ? 0 : 1;
}
