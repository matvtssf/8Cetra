// Tests for Konami N-SPC (Super Castlevania IV & TMNT IV: Turtles in Time), resident SFX, and
// LoROM cartridge readers (docs/252-konami-snes-driver.md).

#include "akseq/codec/snes/ninspc_cart.h"
#include "akseq/codec/snes/ninspc_konami_rom.h"
#include "akseq/codec/snes/ninspc_spc.h"
#include "akseq/codec/snes/ninspc_to_akao.h"
#include "akseq/hub/document.h"
#include "akseq/play/akao_bank.h"

#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <fstream>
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
  for (const auto& ent : std::filesystem::directory_iterator(dir)) {
    if (ent.is_regular_file() && ent.path().extension() == ".spc") {
      spcs.push_back(ent.path());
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
  }

  // SCIV ROM check.
  const auto sc4RomPath = dir / "Super Castlevania IV (USA).sfc";
  if (std::filesystem::exists(sc4RomPath)) {
    const auto rom = readFile(sc4RomPath);
    const auto cp = probeNinSpcCart(rom);
    check(cp.game == NinSpcCartGame::Sciv, "SCIV ROM detected via NinSpcCart");
    const auto songs = listNinSpcCartSongs(rom, cp);
    const auto sfxs = listNinSpcCartSoundEffects(rom, cp);
    check(songs.size() == 35, "SCIV ROM songs == 35 (got " + std::to_string(songs.size()) + ")");
    check(sfxs.size() >= 100, "SCIV ROM SFX >= 100 (got " + std::to_string(sfxs.size()) + ")");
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
  const auto tmntRomPath = dir / "Teenage Mutant Ninja Turtles IV - Turtles in Time (USA).sfc";
  if (std::filesystem::exists(tmntRomPath)) {
    const auto rom = readFile(tmntRomPath);
    const auto cp = probeNinSpcCart(rom);
    check(cp.game == NinSpcCartGame::Tmnt4, "TMNT4 ROM detected via NinSpcCart");
    const auto songs = listNinSpcCartSongs(rom, cp);
    const auto sfxs = listNinSpcCartSoundEffects(rom, cp);
    check(songs.size() >= 29, "TMNT4 ROM songs >= 29 (got " + std::to_string(songs.size()) + ")");
    check(sfxs.size() >= 40, "TMNT4 ROM SFX >= 40 (got " + std::to_string(sfxs.size()) + ")");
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
