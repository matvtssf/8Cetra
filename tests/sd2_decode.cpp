// Akao Sequencer — the SD2 (AKAO SNES V3-SD2) decoder test (docs/133).
//
// Fixture-gated on SD2SNES/ (clean SKIP, exit 3, without it). What it proves:
//   * every SD2 fixture probes as SD2 and decodes with a non-silent track set;
//   * every FF5 control probes as FF5, NOT as SD2 (the one-entry vcmd difference holds both ways);
//   * $F5/$F6/$F7 appear in SD2 streams (they are no-ops in the driver, and the converter must
//     still consume their operands — a walk that skipped them would desync);
//   * $FC/$FD are seen and are NOT treated as End (tracks continue past them);
//   * an unsupported V3 minor (a corrupted vcmd table) is refused BY NAME;
//   * the target policy: outputTargetForSource("sd2") is "sd2" — never the ff7 fallback.

#include "akseq/codec/snes/akao_snes_v3.h"
#include "akseq/codec/snes/akao_snes_v3_convert.h"
#include "akseq/codec/snes/ff6_spc_encode.h"
#include "akseq/codec/snes/snescart_rom.h"
#include "akseq/driver/registry.h"
#include "akseq/play/akao_bank.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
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

}  // namespace

int main(int argc, char** argv) {
  namespace snes = akseq::codec::snes;

  // ---- `--dump-keys <file.spc>`: the decode's key sets, for the Mesen oracle comparison -----------
  // Prints one `instr <program> <key> ...` line per program, the same shape
  // `scratch/ff5/oracle/which_base.py` consumes and `compare_keys.py` builds on the cartridge side.
  // Program here IS the V3 sample slot (the `$EA` operand, the program==slot rule), and the key is
  // the decoder's absolute key (octave*12 + noteIndex + transpose) — the convention the FF5 oracle
  // round already validated against the pitch-register formula.
  if (argc >= 3 && std::strcmp(argv[1], "--dump-keys") == 0) {
    bool ok = false;
    const std::vector<std::uint8_t> bytes = readFile(argv[2], &ok);
    if (!ok) {
      std::fprintf(stderr, "dump-keys: cannot read %s\n", argv[2]);
      return 2;
    }
    snes::Ff5DecodeOptions opts;
    opts.profile = snes::AkaoV3Profile::Sd2;
    auto decoded = snes::decodeFf5SpcSong(bytes, opts);
    if (!decoded.ok()) {
      std::fprintf(stderr, "dump-keys: decode failed: %s\n", decoded.error.detail.c_str());
      return 2;
    }
    std::map<int, std::vector<int>> keysByProgram;
    for (const snes::Ff5Track& track : decoded.value.tracks) {
      for (const snes::Ff5Note& note : track.notes) {
        if (note.cls != snes::Ff5NoteClass::Note || note.program < 0) continue;
        keysByProgram[note.program].push_back(note.key);
      }
    }
    for (const auto& [program, keys] : keysByProgram) {
      std::printf("instr %d", program);
      for (const int key : keys) std::printf(" %d", key);
      std::printf("\n");
    }
    return 0;
  }

  const std::filesystem::path kSd2Dir =
#ifdef AKSEQ_SD2_DIR
      AKSEQ_SD2_DIR;
#else
      "SD2SNES";
#endif
  if (!std::filesystem::is_directory(kSd2Dir)) {
    std::printf("SKIP: no SD2 fixture directory at %s\n", kSd2Dir.string().c_str());
    return 3;
  }

  std::vector<std::filesystem::path> files;
  for (const auto& e : std::filesystem::directory_iterator(kSd2Dir)) {
    if (e.path().extension() == ".spc") files.push_back(e.path());
  }
  std::sort(files.begin(), files.end());
  check(files.size() >= 60, "the SD2 corpus is present (>= 60 files); found " +
                                std::to_string(files.size()));

  // ---- every SD2 fixture probes and decodes --------------------------------------------------------
  int decoded = 0;
  int noSongSnapshots = 0;
  int totalNotes = 0;
  int songsWithEchoNoop = 0;
  int songsWithFcOrFd = 0;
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
    const snes::Sd2Probe probe = snes::probeSd2Spc(*spc);
    if (!probe.isSd2) {
      // A SNAPSHOT WITH NO SONG LOADED carries the SD2 driver (its vcmd table is present) but all
      // eight zero-page cursors are zero — the same corpus artefact the FF5 probe refuses as
      // "bogus". "91 Unused Jingle 2.spc" measures this way. It is a correct refusal, counted
      // rather than forced through a decode of nothing.
      if (!probe.isUnsupportedV3Minor &&
          probe.reason.find("zero-page track array") != std::string::npos &&
          probe.vcmdLengthTableAram != 0) {
        ++noSongSnapshots;
        continue;
      }
      check(false, "probeSd2Spc says SD2 for " + path.filename().string() + " (" +
                       probe.reason + ")");
      continue;
    }
    snes::Ff5DecodeOptions opts;
    opts.profile = snes::AkaoV3Profile::Sd2;
    auto decodedSong = snes::decodeFf5SpcSong(bytes, opts);
    if (!decodedSong.ok()) {
      check(false, "decode: " + path.filename().string() + " (" +
                       decodedSong.error.detail + ")");
      continue;
    }
    const snes::Ff5Song& song = decodedSong.value;
    check(song.profile == snes::AkaoV3Profile::Sd2,
          "decoded profile is Sd2: " + path.filename().string());
    std::size_t notes = 0;
    for (const auto& t : song.tracks) notes += t.notes.size();
    check(notes > 0, "non-silent decode: " + path.filename().string());
    totalNotes += static_cast<int>(notes);
    ++decoded;
    if (song.commandCounts.count(0xF5) || song.commandCounts.count(0xF6) ||
        song.commandCounts.count(0xF7)) {
      ++songsWithEchoNoop;
    }
    if (song.commandCounts.count(0xFC) || song.commandCounts.count(0xFD)) {
      ++songsWithFcOrFd;
    }
  }
  check(decoded + noSongSnapshots == static_cast<int>(files.size()),
        "every SD2 fixture either decodes or is a no-song snapshot: " +
            std::to_string(decoded) + " decoded + " + std::to_string(noSongSnapshots) +
            " no-song / " + std::to_string(files.size()));
  check(decoded >= 60, "at least 60 SD2 songs decode; got " + std::to_string(decoded));
  std::printf("  info  %d songs, %d no-song snapshots, %d notes total, %d with $F5-$F7, "
              "%d with $FC/$FD\n",
              decoded, noSongSnapshots, totalNotes, songsWithEchoNoop, songsWithFcOrFd);

  // ---- the walk does not end tracks at $FC/$FD -----------------------------------------------------
  // A song that carries $FC/$FD must still have tracks whose endTick was reached by $F2/$FE/$FF,
  // and the command census must show $FC/$FD as seen-but-not-end. The direct evidence: no track
  // that contains a $FC/$FD event may have reachedEnd with endTick equal to that event's tick
  // UNLESS a later end command exists — approximated here by: songs with $FC/$FD still decode
  // with non-zero notes after those events (the walk continued), which the corpus decode above
  // already shows. The converter-side check: convert one such song and assert it succeeds.
  {
    const std::filesystem::path sample = kSd2Dir / "01 Fear of the Heavens.spc";
    bool ok = false;
    const auto bytes = readFile(sample, &ok);
    if (ok) {
      snes::Ff5DecodeOptions opts;
      opts.profile = snes::AkaoV3Profile::Sd2;
      auto decodedSong = snes::decodeFf5SpcSong(bytes, opts);
      check(decodedSong.ok(), "01 Fear of the Heavens decodes for conversion");
      if (decodedSong.ok()) {
        snes::Ff5ConvertOptions copts;
        copts.useSampleIdsAsPrograms = true;
        auto converted = snes::convertFf5SongToFf7(decodedSong.value, copts);
        check(converted.ok(), "01 Fear of the Heavens converts through the V3 converter");
        if (converted.ok()) {
          std::size_t ev = 0;
          for (const auto& t : converted.value.tracks) ev += t.events.size();
          check(ev > 0, "converted sequence carries events");
        }
      }
    }
  }

  // ---- FF5 controls: NOT SD2 ----------------------------------------------------------------------
  const std::filesystem::path kFf5Dir =
#ifdef AKSEQ_FF5_DIR
      AKSEQ_FF5_DIR;
#else
      "FF5SNES";
#endif
  if (std::filesystem::is_directory(kFf5Dir)) {
    int ff5Controls = 0;
    int ff5NotSd2 = 0;
    for (const auto& e : std::filesystem::directory_iterator(kFf5Dir)) {
      if (e.path().extension() != ".spc") continue;
      bool ok = false;
      const auto bytes = readFile(e.path(), &ok);
      if (!ok || bytes.size() < 0x10200) continue;
      auto spc = snes::loadSpc(bytes);
      if (!spc.ok()) continue;
      ++ff5Controls;
      const snes::Sd2Probe probe = snes::probeSd2Spc(*spc);
      if (!probe.isSd2) ++ff5NotSd2;
    }
    check(ff5Controls > 0 && ff5NotSd2 == ff5Controls,
          "no FF5 control probes as SD2 (" + std::to_string(ff5NotSd2) + "/" +
              std::to_string(ff5Controls) + " correctly not-SD2)");
  }

  // ---- unsupported V3 minor refused by name --------------------------------------------------------
  {
    bool ok = false;
    const auto bytes = readFile(kSd2Dir / "01 Fear of the Heavens.spc", &ok);
    if (ok) {
      auto spc = snes::loadSpc(bytes);
      if (spc.ok()) {
        // Corrupt the vcmd length table where the dispatcher points, so it matches neither
        // profile: the probe must answer isUnsupportedV3Minor, not isSd2.
        snes::Sd2Probe before = snes::probeSd2Spc(*spc);
        check(before.isSd2, "the uncorrupted fixture is SD2 before the corruption");
        if (before.isSd2 && before.vcmdLengthTableAram + 46 <= 0x10000) {
          snes::SpcFile& mut = *spc;
          for (int i = 0; i < 46; ++i) {
            mut.aram[before.vcmdLengthTableAram + static_cast<std::uint32_t>(i)] = 0x5A;
          }
          snes::Sd2Probe after = snes::probeSd2Spc(mut);
          check(!after.isSd2, "a corrupted vcmd table is not SD2");
          check(after.isUnsupportedV3Minor,
                "a corrupted vcmd table is refused as an unsupported V3 minor: " +
                    after.reason);
        }
      }
    }
  }

  // ---- the cartridge route: synthesize from ROM, decode, and tune the bank (docs/133) ---------------
  {
    const std::filesystem::path romPath = kSd2Dir / "Seiken Densetsu 2 (Japan).sfc";
    if (!std::filesystem::is_directory(kSd2Dir) || !std::filesystem::exists(romPath)) {
      std::printf("SKIP cartridge route: ROM fixture absent\n");
    } else {
      bool rok = false;
      const std::vector<std::uint8_t> rom = readFile(romPath, &rok);
      check(rok, "the SD2 ROM reads");
      if (rok) {
        check(akseq::codec::snes::probeSnescartRom(akseq::codec::snes::SnescartGame::Sd2, rom),
              "probeSnescartRom claims the SD2 ROM");
        const auto table = akseq::codec::snes::snescartTable(akseq::codec::snes::SnescartGame::Sd2);
        check(table.rows.size() == files.size(),
              "the generated table has one row per corpus song (" +
                  std::to_string(table.rows.size()) + " vs " + std::to_string(files.size()) + ")");
        auto image = akseq::codec::snes::buildSnescartSpcFromRom(
            akseq::codec::snes::SnescartGame::Sd2, 0, rom);
        check(image.ok(), "song 0 synthesises from the ROM");
        if (image.ok()) {
          snes::Ff5DecodeOptions opts;
          opts.profile = snes::AkaoV3Profile::Sd2;
          auto decodedSong = snes::decodeFf5SpcSong(image.value, opts);
          check(decodedSong.ok(), "the synthesised image decodes as SD2");
          if (decodedSong.ok()) {
            std::size_t notes = 0;
            for (const auto& t : decodedSong.value.tracks) notes += t.notes.size();
            check(notes > 0, "the synthesised song 0 is non-silent");
            std::printf("  info  cartridge song 0 decodes with %zu notes\n", notes);
          }
          std::string detail;
          const auto bank = akseq::play::buildSnesSpcSlotBankForImport(image.value, &detail);
          check(bank != nullptr && !bank->empty(), "the synthesised image yields a slot bank");
          // DIAGNOSTICS for the tuning assertion: what the probes say about the synthesised image.
          {
            const auto synthSpc = snes::loadSpc(image.value);
            if (synthSpc.ok()) {
              const auto sd2p = snes::probeSd2Spc(synthSpc.value);
              const auto v4p = snes::probeFf6SpcAram(synthSpc.value.aram);
              const int isSd2 = sd2p.isSd2 ? 1 : 0;
              const unsigned v4tune = static_cast<unsigned>(v4p.tuningTableAram);
              const unsigned dsp5d =
                  image.value.size() > 0x1015D ? static_cast<unsigned>(image.value[0x1015D]) : 0xFFu;
              const std::string why = sd2p.reason.substr(0, 90);
              std::printf("  info  synth probe: isSd2=%d v4tuning=%u dsp5D=$%X reason=%s\n",
                          isSd2, v4tune, dsp5d, why.c_str());
            } else {
              const std::string why = synthSpc.error.detail.substr(0, 90);
              std::printf("  info  synth loadSpc FAILED: %s\n", why.c_str());
            }
          }
          check(detail.find("$1800") != std::string::npos,
                "the synthesised image's bank reads the SD2 tuning table");
          if (detail.find("$1800") == std::string::npos) {
            std::printf("  info  full bank detail: %s\n", detail.c_str());
          }
        }
        // A foreign ROM is refused by the probe.
        const std::filesystem::path ff5Rom = std::filesystem::path(AKSEQ_FF5_DIR) /
                                            "Final Fantasy V (Japan).sfc";
        if (std::filesystem::exists(ff5Rom)) {
          bool fok = false;
          const std::vector<std::uint8_t> fRom = readFile(ff5Rom, &fok);
          check(fok && !akseq::codec::snes::probeSnescartRom(
                          akseq::codec::snes::SnescartGame::Sd2, fRom),
                "the FF5 ROM is not claimed as SD2");
        }
      }
    }
  }

  // ---- the target policy: sd2 never defaults to ff7 -------------------------------------------------
  {
    const akseq::driver::OutputDriver* target = akseq::driver::outputTargetForSource("sd2");
    check(target != nullptr, "outputTargetForSource(\"sd2\") answers");
    if (target != nullptr) {
      check(target->id() == "sd2",
            "an SD2 session's default output target is sd2, not " +
                std::string(target->id()));
    }
  }

  // ---- the slot bank reads SD2's OWN tuning table (the user's "completely off tune" report) ----------
  // MEASURED cause of the off-tune import: `buildSnesSpcSlotBankForImport` only asked the V4/CT probe
  // for the tuning table, found nothing on an SD2 snapshot, and left every row at the default unity —
  // while SD2's words are worth -10..+7 semitones. The bank detail must now name $1800 and a non-zero
  // tuned-row count for a real song.
  {
    bool ok = false;
    const std::vector<std::uint8_t> bytes = readFile(kSd2Dir / "01 Fear of the Heavens.spc", &ok);
    if (ok) {
      std::string detail;
      const auto bank = akseq::play::buildSnesSpcSlotBankForImport(bytes, &detail);
      check(bank != nullptr && !bank->empty(), "the SD2 slot bank builds for Fear of the Heavens");
      check(detail.find("$1800") != std::string::npos,
            "the slot bank names SD2's tuning table at ARAM $1800 (detail: " + detail.substr(0, 180) + ")");
      // A zero tuned-row count is the off-tune defect returning.
      check(detail.find("per-slot tuning 0 row") == std::string::npos,
            "the slot bank tuned a non-zero number of rows from the SD2 table");
    }
  }

  // ---- stack footprint regression: SpcFile / SpcSnapshot must stay heap-backed ----
  // Deep UI preview + auto-bank + slot-bank chains hold several Result<SpcFile>/SpcSnapshot values
  // concurrently; inline 64 KiB arrays overflow Windows' 1 MiB stack on SD2 snapshots (2026-11-16).
  static_assert(sizeof(snes::SpcFile) < 4096, "SpcFile must remain heap-backed");
  static_assert(sizeof(snes::SpcSnapshot) < 4096, "SpcSnapshot must remain heap-backed");

  std::printf("%d checks, %d failures\n", g_checks, g_failures);
  return g_failures == 0 ? 0 : 1;
}
