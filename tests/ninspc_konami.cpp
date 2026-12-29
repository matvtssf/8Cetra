// Tests for Konami N-SPC (Super Castlevania IV & TMNT IV: Turtles in Time), resident SFX, and
// LoROM cartridge readers (docs/252-konami-snes-driver.md).

#include "akseq/codec/snes/ninspc_cart.h"
#include "akseq/codec/snes/ninspc_konami_rom.h"
#include "akseq/codec/snes/ninspc_spc.h"
#include "akseq/codec/snes/ninspc_to_akao.h"
#include "akseq/hub/document.h"
#include "akseq/play/akao_bank.h"
#include "akseq/play/sdsp_engine.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <set>
#include <string>
#include <vector>

namespace {

int gFailures = 0;

void check(bool cond, const std::string& msg) {
  if (!cond) {
    std::fprintf(stderr, "FAIL: %s\n", msg.c_str());
    ++gFailures;
  }
}

std::vector<std::uint8_t> readFile(const std::filesystem::path& path) {
  std::ifstream in(path, std::ios::binary);
  if (!in) return {};
  return std::vector<std::uint8_t>((std::istreambuf_iterator<char>(in)),
                                   std::istreambuf_iterator<char>());
}

int testCorpus(const std::filesystem::path& dir) {
  using namespace akseq;
  using namespace akseq::codec::snes;

  int sc4Count = 0, tmntCount = 0;
  int sc4Sfx = 0, tmntSfx = 0;
  bool checkedSc4Sfx = false, checkedTmntSfx = false;

  std::vector<std::filesystem::path> spcs;
  std::filesystem::path sc4RomPath, tmntRomPath;
  for (const auto& ent : std::filesystem::recursive_directory_iterator(dir)) {
    if (!ent.is_regular_file()) continue;
    if (ent.path().extension() == ".spc") {
      spcs.push_back(ent.path());
    } else if (ent.path().extension() == ".sfc") {
      const std::string fn = ent.path().filename().string();
      if (fn.find("Castlevania IV") != std::string::npos) sc4RomPath = ent.path();
      if (fn.find("Turtles in Time") != std::string::npos) tmntRomPath = ent.path();
    }
  }
  std::sort(spcs.begin(), spcs.end());

  for (const auto& p : spcs) {
    const auto bytes = readFile(p);
    if (bytes.size() < 0x10180) continue;
    std::string game(reinterpret_cast<const char*>(bytes.data() + 0x4E), 32);
    game.erase(game.find('\0') == std::string::npos ? game.size() : game.find('\0'));
    const bool isSc4 = game.find("Super Castlevania 4") != std::string::npos;
    const bool isTmnt = game.find("Teenage Mutant") != std::string::npos;
    if (!isSc4 && !isTmnt) continue;

    const auto aram = std::span<const std::uint8_t>(bytes.data() + 0x100, 0x10000);
    const auto probe = probeNinSpcSpc(aram);
    check(probe.isNinSpc && probe.profile == NinSpcProfile::Konami,
          p.filename().string() + ": probed as NinSpcProfile::Konami (" + probe.reason + ")");
    if (!probe.isNinSpc || probe.profile != NinSpcProfile::Konami) continue;

    auto res = decodeNinSpcSpc(bytes);
    check(res.ok(), p.filename().string() + ": decode ok (" + res.error.detail + ")");
    if (!res.ok()) continue;
    check(res.value.sequence.ninspcNoteCurve == 1,
          p.filename().string() + ": Konami N-SPC pitch stretch curve enabled");

    if (isSc4) ++sc4Count;
    if (isTmnt) ++tmntCount;

    if (isSc4 && !checkedSc4Sfx) {
      checkedSc4Sfx = true;
      auto sfxs = scanNinSpcKonamiSfx(aram, probe);
      sc4Sfx = static_cast<int>(sfxs.size());
      check(sc4Sfx >= 100, "SCIV resident SFX >= 100 (got " + std::to_string(sc4Sfx) + ")");
      if (!sfxs.empty()) {
        auto sfxSpc = buildNinSpcKonamiSfxSpc(bytes, sfxs.front().headerAram);
        check(sfxSpc.ok() && decodeNinSpcSpc(sfxSpc.value).ok(), "SCIV SFX[0] decodes");
      }
      // Regression: SCIV SFX 18 uses $E5..$E6 pitchDelta = 0x19 (25/16 semitones per repeat).
      if (sfxs.size() > 18) {
        auto s18Spc = buildNinSpcKonamiSfxSpc(bytes, sfxs[18].headerAram);
        check(s18Spc.ok(), "SCIV SFX[18] builds");
        if (s18Spc.ok()) {
          auto s18 = decodeNinSpcSpc(s18Spc.value);
          check(s18.ok(), "SCIV SFX[18] decodes");
          if (s18.ok()) {
            play::NinSpcBankMaps maps;
            auto bank = play::buildNinSpcBankForImport(s18Spc.value, s18.value, &maps);
            hub::DocumentProjectionOptions opts;
            opts.sourceDriver = "konaminspc";
            opts.sourceName = "SCIV SFX 18";
            auto proj = hub::projectDocument(s18.value.sequence, bank.get(), opts);
            check(proj.projected && !proj.score.tracks.empty(), "SCIV SFX[18] projects");
            if (proj.projected && !proj.score.tracks.empty() &&
                proj.score.tracks[0].notes.size() >= 3) {
              const auto& n = proj.score.tracks[0].notes;
              const double step = n[1].pitch - n[0].pitch;
              check(std::abs(step - (25.0 / 16.0)) < 0.05,
                    "SCIV SFX[18] $E6 loop pitchDelta step == 25/16 semi (got " +
                        std::to_string(step) + ")");
            }
          }
        }
      }
      // Regression: SCIV SFX 1 uses E3 00 FF F1 (rate 0xFF -> effRate 1, slow ~0.18 Hz, NOT 20 Hz!).
      if (sfxs.size() > 1) {
        auto s1Spc = buildNinSpcKonamiSfxSpc(bytes, sfxs[1].headerAram);
        if (s1Spc.ok()) {
          auto s1 = decodeNinSpcSpc(s1Spc.value);
          if (s1.ok()) {
            play::NinSpcBankMaps maps;
            auto bank = play::buildNinSpcBankForImport(s1Spc.value, s1.value, &maps);
            hub::DocumentProjectionOptions opts;
            opts.sourceDriver = "konaminspc";
            opts.sourceName = "SCIV SFX 1";
            auto proj = hub::projectDocument(s1.value.sequence, bank.get(), opts);
            bool sawSlowVib = false;
            bool sawFastVib = false;
            if (proj.projected) {
              for (const auto& tr : proj.score.tracks) {
                for (const auto& v : tr.vibratos) {
                  if (v.depthCents > 0.0 && v.rateHz > 0.0) {
                    if (v.rateHz < 1.0) sawSlowVib = true;
                    if (v.rateHz > 5.0) sawFastVib = true;
                  }
                }
              }
            }
            check(sawSlowVib && !sawFastVib,
                  "SCIV SFX[1] E3 00 FF F1 rate aliases to <1 Hz (no 20 Hz siren)");
          }
        }
      }
      // Regression: SCIV SFX 0 has octave-6 wrapped pitch note ($C3) and SFX 9 has low stretch ($84).
      if (sfxs.size() > 9) {
        auto s0Spc = buildNinSpcKonamiSfxSpc(bytes, sfxs[0].headerAram);
        auto s9Spc = buildNinSpcKonamiSfxSpc(bytes, sfxs[9].headerAram);
        check(s0Spc.ok() && decodeNinSpcSpc(s0Spc.value).ok(), "SCIV SFX[0] builds & decodes");
        check(s9Spc.ok() && decodeNinSpcSpc(s9Spc.value).ok(), "SCIV SFX[9] builds & decodes");
        if (s0Spc.ok()) {
          auto s0 = decodeNinSpcSpc(s0Spc.value);
          if (s0.ok()) {
            // Confirm tuning table indexed by logical instrument index, not srcn.
            check(s0.value.instruments[0].hasKonamiTuning &&
                      s0.value.instruments[0].konamiCoarse == 3 &&
                      s0.value.instruments[0].konamiFine == 230,
                  "SCIV instrument[0] tuning == (+3, 230)");
            check(s0.value.instruments[16].hasKonamiTuning &&
                      s0.value.instruments[16].konamiCoarse == 9 &&
                      s0.value.instruments[16].konamiFine == 178,
                  "SCIV instrument[16] tuning == (+9, 178)");
          }
        }
      }
    }
    if (isTmnt && !checkedTmntSfx) {
      checkedTmntSfx = true;
      auto sfxs = scanNinSpcKonamiSfx(aram, probe);
      tmntSfx = static_cast<int>(sfxs.size());
      check(tmntSfx >= 40, "TMNT4 resident SFX >= 40 (got " + std::to_string(tmntSfx) + ")");
      if (!sfxs.empty()) {
        auto sfxSpc = buildNinSpcKonamiSfxSpc(bytes, sfxs.front().headerAram);
        check(sfxSpc.ok() && decodeNinSpcSpc(sfxSpc.value).ok(), "TMNT4 SFX[0] decodes");
      }
    }

    // Regression: bridged N-SPC drum 0xA1 rows (e.g. 65..70 in TMNT4 04 Big Apple, 3 A.M.) must
    // resolve to drum articulations (not collide with melodic entries in the source-dialect programMap).
    if (isTmnt && p.filename().string() == "04 Big Apple, 3 A.M..spc") {
      play::NinSpcBankMaps maps;
      auto bank = play::buildNinSpcBankForImport(bytes, res.value, &maps);
      check(bank != nullptr && !bank->articulations.empty(), "TMNT4 04 bank built");
      if (bank != nullptr) {
        check(bank->programMapIsSourceDialect, "TMNT4 04 bank marks programMapIsSourceDialect");
        NinSpcTargetOptions topts;
        topts.logicalForByte = res.value.logicalForByte;
        topts.programMap = &maps.programMap;
        topts.slotToArticulation = &maps.slotToArticulation;
        topts.panTable = res.value.probe.panTable;
        topts.volumeTable = res.value.probe.volumeTable;
        topts.percussionStatusMin = res.value.probe.percussionStatusMin;
        auto bridged = ninspcToAkao(res.value.sequence, topts);
        check(bridged.sequence.noteCount > 0, "TMNT4 04 bridged has notes");

        std::set<int> drumRows;
        for (const int r : maps.slotToArticulation) {
          if (r >= 0 && r < 128) drumRows.insert(r);
        }
        std::set<int> usedDrumA1;
        int maxA1 = -1;
        for (const auto& tr : bridged.sequence.tracks) {
          for (const auto& ev : tr.events) {
            if (ev.category == codec::akao::Category::Control && ev.opcode == 0xA1 &&
                ev.operandBytes >= 1) {
              const int pVal = static_cast<int>(ev.raw[0]);
              maxA1 = std::max(maxA1, pVal);
              if (drumRows.count(pVal) != 0) usedDrumA1.insert(pVal);
            }
          }
        }
        check(!usedDrumA1.empty(), "TMNT4 04 bridged sequence emits drum 0xA1 rows");
        const auto bridgedBank =
            play::bankForBridgedAkao(*bank, /*normalizeLowDrumUnityTo60=*/false);
        check(!bridgedBank->programMapIsSourceDialect,
              "TMNT4 04 bridged bank clears programMapIsSourceDialect");
        for (const int r : usedDrumA1) {
          const std::size_t artIdx = bridgedBank->articulationForProgram(r);
          check(artIdx == static_cast<std::size_t>(r) &&
                    bridgedBank->articulations[artIdx].drumUnityKey >= 0,
                "TMNT4 04 bridged bank maps drum 0xA1 " + std::to_string(r) + " to drum row");
        }
        const auto compact =
            play::compactBankForExport(*bridgedBank, static_cast<std::size_t>(std::max(maxA1, 0) + 1));
        check(!compact.empty(), "TMNT4 04 compactBankForExport succeeds");
        for (const int r : usedDrumA1) {
          const std::size_t cArt = compact.articulationForProgram(r);
          check(cArt < compact.articulations.size() &&
                    compact.articulations[cArt].drumUnityKey >= 0,
                "TMNT4 04 compact bank preserves drum row " + std::to_string(r));
        }
      }
    }
  }

  // SCIV ROM check.
  if (!sc4RomPath.empty() && std::filesystem::exists(sc4RomPath)) {
    const auto rom = readFile(sc4RomPath);
    const auto cp = probeNinSpcCart(rom);
    check(cp.game == NinSpcCartGame::Sciv, "SCIV ROM detected via NinSpcCart");
    const auto songs = listNinSpcCartSongs(rom, cp);
    const auto sfxs = listNinSpcCartSoundEffects(rom, cp);
    check(songs.size() == 35, "SCIV ROM songs == 35 (got " + std::to_string(songs.size()) + ")");
    check(sfxs.size() >= 100, "SCIV ROM SFX >= 100 (got " + std::to_string(sfxs.size()) + ")");
    if (songs.size() == 35) {
      std::set<std::string> seen;
      int titled = 0;
      for (const auto& s : songs) {
        if (s.title.rfind("Song ", 0) != 0) ++titled;
        check(seen.insert(s.title).second, "SCIV duplicate song title: " + s.title);
      }
      check(titled == 34, "SCIV ROM titled songs == 34 (got " + std::to_string(titled) + ")");
      check(songs[0].title == "Prologue" && songs[10].title == "Entrance Hall" &&
                songs[26].title == "Password" && songs[2].title == "Forest of Monsters" &&
                songs[17].title == "Beginning" && songs[22].title == "Boss 2",
            "SCIV ROM key titles match segregated SPCs");
    }
    if (!songs.empty()) {
      auto spc = buildNinSpcCartSongSpc(rom, cp, 0);
      check(spc.ok() && decodeNinSpcSpc(spc.value).ok(), "SCIV ROM song 0 builds & decodes");
    }
    if (!sfxs.empty()) {
      auto sfxSpc = buildNinSpcCartSfxSpc(rom, cp, 0);
      check(sfxSpc.ok() && decodeNinSpcSpc(sfxSpc.value).ok(), "SCIV ROM SFX 0 builds & decodes");
    }
  }

  // TMNT4 ROM check.
  if (!tmntRomPath.empty() && std::filesystem::exists(tmntRomPath)) {
    const auto rom = readFile(tmntRomPath);
    const auto cp = probeNinSpcCart(rom);
    check(cp.game == NinSpcCartGame::Tmnt4, "TMNT4 ROM detected via NinSpcCart");
    const auto songs = listNinSpcCartSongs(rom, cp);
    const auto sfxs = listNinSpcCartSoundEffects(rom, cp);
    check(songs.size() >= 29, "TMNT4 ROM songs >= 29 (got " + std::to_string(songs.size()) + ")");
    check(sfxs.size() >= 40, "TMNT4 ROM SFX >= 40 (got " + std::to_string(sfxs.size()) + ")");
    if (songs.size() >= 38) {
      check(songs[0].title == "Big Apple, 3 A.M." && songs[7].title == "Sparring Match" &&
                songs[4].title == "Alleycat Blues" && songs[9].title == "Sewer Surfin'",
            "TMNT4 ROM key titles match segregated SPCs");
    }
    if (!songs.empty()) {
      auto spc = buildNinSpcCartSongSpc(rom, cp, 0);
      check(spc.ok() && decodeNinSpcSpc(spc.value).ok(), "TMNT4 ROM song 0 builds & decodes");
    }
    if (!sfxs.empty()) {
      auto sfxSpc = buildNinSpcCartSfxSpc(rom, cp, 0);
      check(sfxSpc.ok() && decodeNinSpcSpc(sfxSpc.value).ok(), "TMNT4 ROM SFX 0 builds & decodes");
    }
  }

  std::printf("ninspc_konami corpus: SCIV=%d SPCs (%d SFX), TMNT4=%d SPCs (%d SFX)\n",
              sc4Count, sc4Sfx, tmntCount, tmntSfx);
  check(sc4Count == 36, "expected 36 SCIV SPCs");
  check(tmntCount == 42, "expected 42 TMNT4 SPCs");
  return gFailures == 0 ? 0 : 1;
}

}  // namespace

int main() {
#ifdef AKSEQ_KONAMI_DIR
  const std::filesystem::path dir = AKSEQ_KONAMI_DIR;
#else
  const std::filesystem::path dir = "KonamiSNES";
#endif
  if (!std::filesystem::is_directory(dir)) {
    std::printf("SKIP: KonamiSNES/ fixture directory not present\n");
    return 3;
  }
  return testCorpus(dir);
}
