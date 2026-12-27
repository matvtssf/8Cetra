// Tests for Konami proprietary SNES SPC700 driver (V1-V6), Konami LZSS, resident SFX, and
// Contra III ROM route (docs/252-konami-snes-driver.md).

#include "akseq/codec/snes/konami_lzss.h"
#include "akseq/codec/snes/konami_spc.h"
#include "akseq/codec/snes/konami_to_akao.h"
#include "akseq/hub/document.h"
#include "akseq/play/akao_bank.h"
#include "akseq/play/sdsp_engine.h"

#include <cmath>
#include <cstdio>
#include <cstdlib>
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

void testKonamiLzssSynthetic() {
  using namespace akseq::codec::snes;
  // Stream:
  //   0x83 'A' 'B' 'C'     -> literals "ABC"
  //   0xA0 0x55 0x66       -> 2 interleaved pairs: 0x00, 0x55, 0x00, 0x66
  //   0xC1 0x77            -> RLE fill: 3 x 0x77
  //   0xE1                 -> zero fill: 3 x 0x00
  //   0xFF                 -> end
  std::vector<std::uint8_t> stream = {
      0x0D, 0x00,  // compLen = 13 bytes
      0x83, 'A', 'B', 'C',
      0xA0, 0x55, 0x66,
      0xC1, 0x77,
      0xE1,
      0xFF,
  };
  auto res = konamiDecompressLzss(stream, 0);
  check(res.ok(), "lzss synthetic decode ok");
  const std::vector<std::uint8_t> expect = {
      'A', 'B', 'C', 0x00, 0x55, 0x00, 0x66, 0x77, 0x77, 0x77, 0x00, 0x00, 0x00};
  check(res.value == expect, "lzss synthetic exact bytes match");

  // Truncated refusal
  auto bad = konamiDecompressLzss(std::span<const std::uint8_t>(stream.data(), 5), 0);
  check(!bad.ok(), "lzss truncated header refused");

  // LoROM address conversion
  check(konamiLoRomToFileOffset(0x8000, 0x1D) == 0xE8000u, "LoROM $1D:8000 -> 0xE8000");
  check(konamiLoRomToFileOffset(0x8000, 0x9F) == 0xF8000u, "LoROM $9F:8000 -> 0xF8000");
}

void testRefusalsAndCurves() {
  using namespace akseq::codec::snes;
  // Tiny buffer refused
  std::vector<std::uint8_t> tiny(100, 0);
  check(!decodeKonamiSnesSpc(tiny).ok(), "tiny buffer refused");
  std::vector<std::uint8_t> blank(0x10180, 0);
  check(!probeKonamiSnesSpc(std::span<const std::uint8_t>(blank.data() + 0x100, 0x10000)).isKonami,
        "blank ARAM rejected");

  // Curves & tempo math
  check(std::abs(konamiBpmFor(KonamiSnesVersion::V1, 0xFF) - 311.279) < 0.5, "V1 tempo FF BPM");
  check(std::abs(konamiBpmFor(KonamiSnesVersion::V6, 0xFF) - 155.640) < 0.5, "V6 tempo FF BPM");
  check(konamiSnesVolumeScalar(KonamiSnesVersion::V1, 64) == 64, "V1 volume linear");
  check(konamiSnesVolumeScalar(KonamiSnesVersion::V6, 64) == 9, "V6 volume table[64]==9");
  check(konamiSnesMidiPan(KonamiSnesVersion::V1, 10) == 64, "V1 centre pan == 64");
  check(konamiSnesMidiPan(KonamiSnesVersion::V6, 20) == 64, "V6 centre pan == 64");
}

int testCorpus(const std::filesystem::path& dir) {
  using namespace akseq;
  using namespace akseq::codec::snes;

  int c3Count = 0, c3Sfx = 0;
  std::size_t c3Notes = 0;
  int dxCount = 0, dxSfx = 0;
  std::size_t dxNotes = 0;
  bool checkedC3Sfx = false, checkedDxSfx = false;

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
    const bool isC3 = game.find("Contra III") != std::string::npos;
    const bool isDx = game.find("Dracula X") != std::string::npos;
    if (!isC3 && !isDx) continue;

    auto res = decodeKonamiSnesSpc(bytes);
    check(res.ok(), p.filename().string() + ": decode ok (" + res.error.detail + ")");
    if (!res.ok()) continue;

    if (isC3) {
      ++c3Count;
      c3Notes += res.value.sequence.noteCount;
      check(res.value.probe.version == KonamiSnesVersion::V1, p.filename().string() + ": V1");
    } else {
      ++dxCount;
      dxNotes += res.value.sequence.noteCount;
      check(res.value.probe.version == KonamiSnesVersion::V6, p.filename().string() + ": V6");
    }

    // Determinism check on first file of each game.
    if ((isC3 && c3Count == 1) || (isDx && dxCount == 1)) {
      auto res2 = decodeKonamiSnesSpc(bytes);
      check(res2.ok() && res2.value.sequence.noteCount == res.value.sequence.noteCount,
            p.filename().string() + ": deterministic decode");
    }

    // Bank + bridge + hub check.
    std::vector<std::int32_t> progMap, percMap;
    std::string bankDetail;
    auto bank = play::buildKonamiSnesSpcBankForImport(bytes, res.value, &progMap, &percMap, &bankDetail);
    check(bank != nullptr && !bank->articulations.empty(),
          p.filename().string() + ": bank built (" + bankDetail + ")");

    hub::DocumentProjectionOptions opts;
    opts.sourceDriver = "konamisnes";
    opts.sourceName = res.value.songName;
    auto proj = hub::projectDocument(res.value.sequence, bank.get(), opts);
    check(proj.projected && !proj.score.tracks.empty(), p.filename().string() + ": hub projected");

    KonamiSnesTargetOptions topts;
    topts.programMap = progMap;
    topts.percMap = percMap;
    topts.version = res.value.probe.version;
    topts.headTempoPeriod = konamiSnesTempoPeriodFor(res.value.probe.version, res.value.headTempo);
    auto bridged = konamiSnesToAkao(res.value.sequence, topts);
    check(bridged.sequence.noteCount > 0, p.filename().string() + ": bridged has notes");

    // Resident SFX check (once per game).
    const auto aram = std::span<const std::uint8_t>(bytes.data() + 0x100, 0x10000);
    if (isC3 && !checkedC3Sfx) {
      checkedC3Sfx = true;
      auto sfxs = scanKonamiSnesSfx(aram, res.value.probe);
      c3Sfx = static_cast<int>(sfxs.size());
      check(c3Sfx >= 90, "Contra III resident SFX count >= 90 (got " + std::to_string(c3Sfx) + ")");
      if (!sfxs.empty()) {
        auto sfxSpc = buildKonamiSnesSfxSpc(bytes, sfxs.front().headerAram);
        check(sfxSpc.ok() && decodeKonamiSnesSpc(sfxSpc.value).ok(), "Contra III SFX[0] decodes");
      }
    }
    if (isDx && !checkedDxSfx) {
      checkedDxSfx = true;
      auto sfxs = scanKonamiSnesSfx(aram, res.value.probe);
      dxSfx = static_cast<int>(sfxs.size());
      check(dxSfx >= 70, "Dracula X resident SFX count >= 70 (got " + std::to_string(dxSfx) + ")");
      if (!sfxs.empty()) {
        auto sfxSpc = buildKonamiSnesSfxSpc(bytes, sfxs.front().headerAram);
        check(sfxSpc.ok() && decodeKonamiSnesSpc(sfxSpc.value).ok(), "Dracula X SFX[0] decodes");
      }
    }
  }

  // Contra III ROM check.
  const auto c3RomPath = dir / "Contra III - The Alien Wars (USA).sfc";
  if (std::filesystem::exists(c3RomPath)) {
    const auto rom = readFile(c3RomPath);
    check(isKonamiSnesRom(rom), "Contra III ROM probed");
    auto songs = scanKonamiRomSongs(rom);
    check(songs.ok() && songs.value.size() >= 10,
          "Contra III ROM songs >= 10 (got " + (songs.ok() ? std::to_string(songs.value.size()) : songs.error.detail) + ")");
    if (songs.ok() && !songs.value.empty()) {
      auto spc = buildKonamiRomSongSpc(rom, 0);
      check(spc.ok() && decodeKonamiSnesSpc(spc.value).ok(), "Contra III ROM song 0 builds & decodes");
    }
    auto sfxs = locateKonamiRomSfx(rom);
    check(sfxs.ok() && sfxs.value.size() >= 90,
          "Contra III ROM SFX >= 90 (got " + (sfxs.ok() ? std::to_string(sfxs.value.size()) : sfxs.error.detail) + ")");
    if (sfxs.ok() && !sfxs.value.empty()) {
      auto sfxSpc = buildKonamiRomSfxSpc(rom, sfxs.value.front().headerAram);
      check(sfxSpc.ok() && decodeKonamiSnesSpc(sfxSpc.value).ok(), "Contra III ROM SFX[0] decodes");
    }
  }

  std::printf("konami_spc corpus: Contra3=%d SPCs (%zu notes, %d SFX), DraculaX=%d SPCs (%zu notes, %d SFX)\n",
              c3Count, c3Notes, c3Sfx, dxCount, dxNotes, dxSfx);
  check(c3Count == 15, "expected 15 Contra III SPCs");
  check(dxCount == 20, "expected 20 Dracula X SPCs");
  return gFailures == 0 ? 0 : 1;
}

}  // namespace

int main() {
  testKonamiLzssSynthetic();
  testRefusalsAndCurves();
#ifdef AKSEQ_KONAMI_DIR
  const std::filesystem::path dir = AKSEQ_KONAMI_DIR;
#else
  const std::filesystem::path dir = "KonamiSNES";
#endif
  if (!std::filesystem::is_directory(dir)) {
    if (gFailures != 0) return 1;
    std::printf("SKIP: KonamiSNES/ fixture directory not present\n");
    return 3;
  }
  return testCorpus(dir);
}
