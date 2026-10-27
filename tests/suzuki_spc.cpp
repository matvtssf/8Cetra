// Akao Sequencer — the SuzukiSnes (SD3 / Super Mario RPG) decoder test (docs/134).
//
// Fixture-gated on SD3SNES/ and SMRPGSNES/ (clean SKIP, exit 3, without them). What it proves:
//   * every SD3 fixture probes as Sd3 and decodes with a non-silent track set;
//   * every SMRPG fixture probes as Smr and decodes with a non-silent track set;
//   * NO CROSS-MISPROBE: no SD3 file answers Smr, no SMRPG file answers Sd3, and the FF5
//     control corpus answers "not Suzuki" at all;
//   * the measured addresses hold: sequence header $2000, DIR $5E00/$4600 (79/79 + 103/103);
//   * a corrupted ARAM (the song-load pattern zeroed) is refused BY NAME — the error text
//     says "Suzuki", not a plausible score from a near-miss reader;
//   * the target policy: outputTargetForSource("sd3") == "sd3" and ("smrpg") == "smrpg";
//   * the playback bridge converts one SD3 and one SMRPG song to a non-empty AKAO-shaped
//     sequence, and refuses a non-Suzuki landing by name.

#include "akseq/codec/snes/akao_snes_v1.h"  // loadSpc / SpcFile
#include "akseq/codec/snes/suzuki_spc.h"
#include "akseq/codec/snes/suzuki_to_akao.h"
#include "akseq/config/instrument_model.h"
#include "akseq/driver/registry.h"
#include "akseq/play/akao_bank.h"

#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

namespace {

int g_failures = 0;
int g_checks = 0;

void check(bool ok, const std::string& what) {
  ++g_checks;
  if (!ok) {
    ++g_failures;
    std::printf("  FAIL  %s\n", what.c_str());
  }
}

std::vector<std::uint8_t> readFile(const std::filesystem::path& path, bool* ok) {
  std::ifstream in(path, std::ios::binary);
  if (!in) {
    *ok = false;
    return {};
  }
  *ok = true;
  return std::vector<std::uint8_t>((std::istreambuf_iterator<char>(in)),
                                   std::istreambuf_iterator<char>());
}

std::vector<std::filesystem::path> spcFilesIn(const std::filesystem::path& dir) {
  std::vector<std::filesystem::path> files;
  if (!std::filesystem::is_directory(dir)) return files;
  for (const auto& e : std::filesystem::directory_iterator(dir)) {
    if (e.path().extension() == ".spc") files.push_back(e.path());
  }
  std::sort(files.begin(), files.end());
  return files;
}

struct CorpusResult {
  int decodedWithNotes = 0;
  int silent = 0;
  int wrongVersion = 0;
  long long totalNotes = 0;
};

// Probe + decode every fixture of one corpus; the EXPECTED version is asserted file by file.
CorpusResult runCorpus(const std::vector<std::filesystem::path>& files,
                       akseq::codec::snes::SuzukiVersion expected, const char* expectedId,
                       std::uint16_t expectedHeader, std::uint16_t expectedDir) {
  namespace snes = akseq::codec::snes;
  CorpusResult out;
  for (const auto& path : files) {
    bool ok = false;
    const auto bytes = readFile(path, &ok);
    if (!ok || bytes.size() < 0x10200) {
      check(false, "readable SPC: " + path.filename().string());
      continue;
    }
    auto spc = snes::loadSpc(bytes);
    if (!spc.ok()) {
      check(false, "loadSpc: " + path.filename().string());
      continue;
    }
    const snes::SuzukiProbe probe = snes::probeSuzukiSpc(spc.value.aram);
    if (!probe.isSuzuki) {
      check(false, "probeSuzukiSpc finds the family for " + path.filename().string() + " (" +
                       probe.reason + ")");
      continue;
    }
    if (probe.version != expected) {
      ++out.wrongVersion;
      check(false, std::string("version is ") + expectedId + " for " + path.filename().string() +
                       " (got " + snes::suzukiVersionId(probe.version) + ")");
      continue;
    }
    // The measured addresses (docs/134 §2): 79/79 SD3 and 103/103 SMRPG.
    check(probe.seqHeaderAram == expectedHeader,
          "sequence header $2000 for " + path.filename().string() + " (got $" +
              std::to_string(probe.seqHeaderAram) + ")");
    check(probe.dirPage == expectedDir,
          "DIR page $" + std::to_string(expectedDir) + " for " + path.filename().string() +
              " (got $" + std::to_string(probe.dirPage) + ")");
    auto decoded = snes::decodeSuzukiSpc(bytes);
    if (!decoded.ok()) {
      check(false, "decode: " + path.filename().string() + " (" + decoded.error.detail + ")");
      continue;
    }
    check(decoded.value.sequence.driver == akseq::codec::akao::SourceDriver::SuzukiSnes,
          path.filename().string() + " lands as SourceDriver::SuzukiSnes");
    const std::size_t notes = decoded.value.sequence.noteCount;
    if (notes > 0) {
      ++out.decodedWithNotes;
      out.totalNotes += static_cast<long long>(notes);
    } else {
      ++out.silent;  // a no-song snapshot: counted, never forced
    }
  }
  return out;
}

}  // namespace

int main() {
  namespace snes = akseq::codec::snes;
  const std::filesystem::path kSd3Dir =
#ifdef AKSEQ_SD3_DIR
      AKSEQ_SD3_DIR;
#else
      "SD3SNES";
#endif
  const std::filesystem::path kSmrpgDir =
#ifdef AKSEQ_SMRPG_DIR
      AKSEQ_SMRPG_DIR;
#else
      "SMRPGSNES";
#endif
  if (!std::filesystem::is_directory(kSd3Dir) ||
      !std::filesystem::is_directory(kSmrpgDir)) {
    std::printf("SKIP: no Suzuki fixture directories (%s / %s)\n",
                kSd3Dir.string().c_str(), kSmrpgDir.string().c_str());
    return 3;
  }

  const auto sd3Files = spcFilesIn(kSd3Dir);
  const auto smrpgFiles = spcFilesIn(kSmrpgDir);
  check(sd3Files.size() >= 70, "the SD3 corpus is present (>= 70 files); found " +
                                   std::to_string(sd3Files.size()));
  check(smrpgFiles.size() >= 90, "the SMRPG corpus is present (>= 90 files); found " +
                                     std::to_string(smrpgFiles.size()));

  // ---- every fixture probes as its own version and decodes ------------------------------------------
  // The DIR pages and headers are the 2026-10-23 measured ground truth: SD3 $2000/$5E00,
  // SMRPG $2000/$4600.
  const CorpusResult sd3 =
      runCorpus(sd3Files, snes::SuzukiVersion::Sd3, "sd3", 0x2000, 0x5E00);
  const CorpusResult smrpg =
      runCorpus(smrpgFiles, snes::SuzukiVersion::Smr, "smrpg", 0x2000, 0x4600);
  check(sd3.decodedWithNotes + sd3.silent == static_cast<int>(sd3Files.size()) -
                                                     sd3.wrongVersion,
        "every SD3 fixture decodes: " + std::to_string(sd3.decodedWithNotes) + " with notes + " +
            std::to_string(sd3.silent) + " no-song + " + std::to_string(sd3.wrongVersion) +
            " wrong-version / " + std::to_string(sd3Files.size()));
  check(smrpg.decodedWithNotes + smrpg.silent ==
            static_cast<int>(smrpgFiles.size()) - smrpg.wrongVersion,
        "every SMRPG fixture decodes: " + std::to_string(smrpg.decodedWithNotes) +
            " with notes + " + std::to_string(smrpg.silent) + " no-song + " +
            std::to_string(smrpg.wrongVersion) + " wrong-version / " +
            std::to_string(smrpgFiles.size()));
  check(sd3.wrongVersion == 0, "no SD3 fixture probes as another version (" +
                                   std::to_string(sd3.wrongVersion) + ")");
  check(smrpg.wrongVersion == 0, "no SMRPG fixture probes as another version (" +
                                     std::to_string(smrpg.wrongVersion) + ")");
  check(sd3.decodedWithNotes >= 70,
        "at least 70 SD3 songs decode with notes; got " + std::to_string(sd3.decodedWithNotes));
  check(smrpg.decodedWithNotes >= 90,
        "at least 90 SMRPG songs decode with notes; got " +
            std::to_string(smrpg.decodedWithNotes));
  std::printf("  info  SD3: %d with notes, %d no-song, %lld notes total; SMRPG: %d with notes, "
              "%d no-song, %lld notes total\n",
              sd3.decodedWithNotes, sd3.silent, sd3.totalNotes, smrpg.decodedWithNotes,
              smrpg.silent, smrpg.totalNotes);

  // ---- the FF5 control corpus answers "not Suzuki" -------------------------------------------------
  const std::filesystem::path kFf5Dir =
#ifdef AKSEQ_FF5_DIR
      AKSEQ_FF5_DIR;
#else
      "FF5SNES";
#endif
  if (std::filesystem::is_directory(kFf5Dir)) {
    int ff5Controls = 0;
    int ff5NotSuzuki = 0;
    for (const auto& path : spcFilesIn(kFf5Dir)) {
      bool ok = false;
      const auto bytes = readFile(path, &ok);
      if (!ok || bytes.size() < 0x10200) continue;
      auto spc = snes::loadSpc(bytes);
      if (!spc.ok()) continue;
      ++ff5Controls;
      if (!snes::probeSuzukiSpc(spc.value.aram).isSuzuki) ++ff5NotSuzuki;
    }
    check(ff5Controls > 0 && ff5NotSuzuki == ff5Controls,
          "no FF5 control probes as Suzuki (" + std::to_string(ff5NotSuzuki) + "/" +
              std::to_string(ff5Controls) + " correctly not-Suzuki)");
  }

  // ---- a corrupted ARAM refuses BY NAME ------------------------------------------------------------
  if (!sd3Files.empty()) {
    bool ok = false;
    const auto bytes = readFile(sd3Files.front(), &ok);
    if (ok) {
      auto spc = snes::loadSpc(bytes);
      if (spc.ok()) {
        // Zero the song-load pattern ($038B, 29 bytes): the family gate must fail, and the
        // refusal must NAME the family rather than decode something plausible.
        for (int i = 0; i < 29; ++i) spc.value.aram[0x038B + i] = 0x00;
        snes::SuzukiProbe after = snes::probeSuzukiSpc(spc.value.aram);
        check(!after.isSuzuki, "a zeroed song-load pattern does not probe as Suzuki");
        // decodeSuzukiSpc reads the FILE bytes; corrupt them the same way.
        auto corrupted = bytes;
        for (int i = 0; i < 29; ++i) corrupted[0x100 + 0x038B + i] = 0x00;
        auto refused = snes::decodeSuzukiSpc(corrupted);
        check(!refused.ok(), "the corrupted snapshot is refused");
        if (!refused.ok()) {
          check(refused.error.detail.find("Suzuki") != std::string::npos,
                "the refusal names Suzuki: " + refused.error.detail);
        }
      }
    }
  }

  // ---- the target policy: sd3/smrpg never default to ff7 --------------------------------------------
  {
    const akseq::driver::OutputDriver* sd3Target = akseq::driver::outputTargetForSource("sd3");
    check(sd3Target != nullptr && sd3Target->id() == "sd3",
          "outputTargetForSource(\"sd3\") answers sd3 (got " +
              std::string(sd3Target != nullptr ? sd3Target->id() : "null") + ")");
    const akseq::driver::OutputDriver* smrpgTarget =
        akseq::driver::outputTargetForSource("smrpg");
    check(smrpgTarget != nullptr && smrpgTarget->id() == "smrpg",
          "outputTargetForSource(\"smrpg\") answers smrpg (got " +
              std::string(smrpgTarget != nullptr ? smrpgTarget->id() : "null") + ")");
    check(std::string(snes::suzukiVersionId(snes::SuzukiVersion::Sd3)) == "sd3",
          "suzukiVersionId(Sd3) is \"sd3\"");
    check(std::string(snes::suzukiVersionId(snes::SuzukiVersion::Smr)) == "smrpg",
          "suzukiVersionId(Smr) is \"smrpg\"");
  }

  // ---- the playback bridge: one SD3 + one SMRPG song convert to a non-empty AKAO sequence -----------
  auto bridgeOne = [&](const std::vector<std::filesystem::path>& files, const char* what) {
    for (const auto& path : files) {
      bool ok = false;
      const auto bytes = readFile(path, &ok);
      if (!ok) continue;
      auto decoded = snes::decodeSuzukiSpc(bytes);
      if (!decoded.ok() || decoded.value.sequence.noteCount == 0) continue;
      snes::SuzukiSong& song = decoded.value;
      akseq::play::SuzukiBankMaps maps;
      std::string bankDetail;
      auto bank = akseq::play::buildSuzukiSpcBankForImport(bytes, song, &maps, &bankDetail);
      check(bank != nullptr && !bank->empty(),
            std::string(what) + " builds a bank (" + bankDetail + ")");
      if (bank != nullptr) {
        // ---- THE INSTRUMENT LIST THE USER SEES (docs/150) --------------------------------
        // The same defect the N-SPC bank had: `programMap`/`kitRow` are the BRIDGE's records and live
        // outside the bank, so `AkaoBank::programMap` is empty and the Instruments tab - which walks it
        // when a bank carries names but declares no grouping - listed NOTHING. The bank now declares one
        // single-sample instrument per row, with its kit entries marked as kit pieces.
        const std::size_t rows = bank->articulations.size();
        check(bank->instrumentLayout.size() == rows,
              std::string(what) + " declares one instrument per row (" +
                  std::to_string(bank->instrumentLayout.size()) + " of " + std::to_string(rows) + ")");
        std::size_t drums = 0;
        for (std::size_t i = 0; i < bank->instrumentLayout.size(); ++i) {
          const auto& layout = bank->instrumentLayout[i];
          // ONE SAMPLE, ONE REGION: full range for a melodic row (the driver pitches it by note), a single
          // key for a kit piece (the bridge's `60 + noteIndex` law reaches it from one note byte).
          const bool regionShape =
              layout.regions.size() == 1 && layout.regions[0].articulation == static_cast<int>(i) &&
              (layout.drum ? layout.regions[0].keyLow == layout.regions[0].keyHigh &&
                                 layout.regions[0].keyLow >= 60 && layout.regions[0].keyLow <= 127
                           : layout.regions[0].keyLow == 0 && layout.regions[0].keyHigh == 127);
          check(regionShape, std::string(what) + " instrument " + std::to_string(i) +
                                 (layout.drum ? " is one single-key kit region" : " is one full-range region"));
          check(i < bank->articulationNames.size() && layout.name == bank->articulationNames[i],
                std::string(what) + " instrument " + std::to_string(i) + " carries its row's name");
          if (layout.drum) ++drums;
        }
        check(drums == bank->percussionRows,
              std::string(what) + " declares exactly its kit rows as drums (" + std::to_string(drums) +
                  " of " + std::to_string(bank->percussionRows) + " percussion row(s))");
        const akseq::config::InstrumentModel model = akseq::config::modelFromBank(
            rows, akseq::config::InstrumentNames{}, 128, bank->instrumentLayout);
        check(model.instruments.size() == rows,
              std::string(what) + " model lists one instrument per row");
        std::size_t modelDrums = 0;
        for (std::size_t i = 0; i < model.instruments.size(); ++i) {
          if (model.instruments[i].samples.size() != 1 ||
              model.instruments[i].samples[0] != static_cast<int>(i)) {
            check(false, std::string(what) + " model instrument " + std::to_string(i) +
                             " assigns exactly its own sample");
          }
          if (model.instruments[i].kind == akseq::config::InstrumentKind::Drum) ++modelDrums;
        }
        check(modelDrums == bank->percussionRows,
              std::string(what) + " model marks exactly the kit rows as drums");
      }
      snes::SuzukiTargetOptions options;
      options.programMap = &maps.programMap;
      options.kitRow = &maps.kitRow;
      options.headTempoPeriod = snes::suzukiTempoPeriodFor(0x81);
      snes::SuzukiTargetSong bridged = snes::suzukiToAkao(song.sequence, options);
      check(bridged.sequence.driver == akseq::codec::akao::SourceDriver::Akao,
            std::string(what) + " bridge lands as Akao");
      std::size_t events = 0;
      for (const auto& t : bridged.sequence.tracks) events += t.events.size();
      check(!bridged.sequence.tracks.empty() && bridged.sequence.noteCount > 0 && events > 0,
            std::string(what) + " bridge is non-empty (" +
                std::to_string(bridged.sequence.tracks.size()) + " tracks, " +
                std::to_string(bridged.sequence.noteCount) + " notes, " +
                std::to_string(events) + " events)");
      check(!bridged.tally.empty(), std::string(what) + " bridge reports its tally");
      return;
    }
    check(false, std::string("found a non-silent ") + what + " song to bridge");
  };
  bridgeOne(sd3Files, "SD3");
  bridgeOne(smrpgFiles, "SMRPG");

  // ---- the bridge refuses a non-Suzuki landing by name ----------------------------------------------
  {
    akseq::codec::akao::Sequence notSuzuki;
    notSuzuki.driver = akseq::codec::akao::SourceDriver::Akao;
    snes::SuzukiTargetSong refused = snes::suzukiToAkao(notSuzuki, {});
    check(!refused.tally.empty() && refused.tally.front().find("REFUSED") != std::string::npos,
          "suzukiToAkao refuses a non-Suzuki sequence by name");
    check(refused.sequence.tracks.empty(), "the refusal produces no tracks");
  }

  std::printf("%d checks, %d failures\n", g_checks, g_failures);
  return g_failures == 0 ? 0 : 1;
}
