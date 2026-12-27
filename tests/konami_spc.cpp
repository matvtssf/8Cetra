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
  std::filesystem::path c3RomPath;
  for (const auto& ent : std::filesystem::recursive_directory_iterator(dir)) {
    if (!ent.is_regular_file()) continue;
    if (ent.path().extension() == ".spc") {
      spcs.push_back(ent.path());
    } else if (ent.path().extension() == ".sfc" &&
               ent.path().filename().string().find("Contra III") != std::string::npos) {
      c3RomPath = ent.path();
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

    // Dracula X 4-issue regressions:
    const std::string fn = p.filename().string();
    if (isDx && fn == "dx-03.spc") {
      // Issue #1: $F6/$F7 volta repeats must not truncate dx-03 (was 213 notes / 768 ticks).
      check(res.value.sequence.noteCount > 2000,
            "dx-03 noteCount > 2000 (got " + std::to_string(res.value.sequence.noteCount) + ")");
      std::int32_t maxEnd = 0;
      for (const auto& tr : res.value.sequence.tracks) maxEnd = std::max(maxEnd, tr.endTick);
      check(maxEnd >= 5184, "dx-03 endTick >= 5184 (got " + std::to_string(maxEnd) + ")");
      // Issue #3: curved VOL_TABLE amplitude under $FC 64 15 (chanVol=100) must be <= 0.10.
      bool sawCurvedLowNote = false;
      bool sawEnvelopes = false;
      for (const auto& tr : proj.score.tracks) {
        if (!tr.envelopes.empty()) sawEnvelopes = true;
        for (const auto& n : tr.notes) {
          if (n.velocity > 0.0 && n.velocity <= 0.10) sawCurvedLowNote = true;
        }
      }
      check(sawCurvedLowNote, "dx-03 has curved low-amplitude note (<= 0.10)");
      check(sawEnvelopes, "dx-03 $FC ProgramChangeVol populates track envelopes");
      // Issue #4: All 12 real drum rows (0..11) with drumUnityKey set and negative rootKey preserved.
      int drumRows = 0;
      bool drum0NegRoot = false;
      for (const auto& art : bank->articulations) {
        if (art.drumUnityKey >= 0) {
          ++drumRows;
          if (art.drumUnityKey == 0) {
            const double rateSemis =
                art.storedRateHz > 0 ? 12.0 * std::log2(static_cast<double>(art.storedRateHz) / 44100.0) : 0.0;
            const int effRoot = art.unityKey + static_cast<int>(std::lround(rateSemis));
            if (effRoot < 0) drum0NegRoot = true;
          }
        }
      }
      check(drumRows == 12, "dx-03 has 12 drum rows (got " + std::to_string(drumRows) + ")");
      check(drum0NegRoot, "dx-03 drum 0 preserves negative effective rootKey (-6)");
      bool badUnrouted = false;
      for (const auto& line : proj.report) {
        if (line.find("unrouted") != std::string::npos &&
            line.find("0 unrouted") == std::string::npos) {
          badUnrouted = true;
        }
      }
      check(!badUnrouted, "dx-03 drums routed without unrouted hits");
      // Verify all hub drum program changes actually point to a drum instrument in the score.
      std::size_t routedDrumHits = 0;
      std::size_t unroutedDrumHits = 0;
      for (const auto& tr : proj.score.tracks) {
        for (const auto& pc : tr.programs) {
          if (pc.instrumentId.empty()) continue;
          for (const auto& inst : proj.score.instruments) {
            if (inst.id == pc.instrumentId && inst.kind == hub::HubInstrument::Kind::Drum) {
              ++routedDrumHits;
              break;
            }
          }
        }
      }
      for (const auto& line : proj.report) {
        if (line.find("drum hits") != std::string::npos &&
            line.find("unrouted=") != std::string::npos &&
            line.find("unrouted=0") == std::string::npos) {
          ++unroutedDrumHits;
        }
      }
      check(routedDrumHits > 0 && unroutedDrumHits == 0,
            "dx-03 drum hits routed=" + std::to_string(routedDrumHits) +
                " unrouted=" + std::to_string(unroutedDrumHits));
      // Render brief stereo audio slice via SdspEngine and verify finite non-silent output.
      play::SdspEngineConfig ecfg;
      ecfg.sampleRate = 32000;
      play::SdspEngine engine;
      std::string err;
      const auto plan = play::scheduleFromHub(proj.score);
      // Load raw BRR sample sources from the SPC ARAM for native playback check.
      const auto aramSpan = std::span<const std::uint8_t>(bytes.data() + 0x100u, 0x10000u);
      for (std::size_t i = 0; i < bank->articulations.size(); ++i) {
        const auto src = play::sdspSampleFromAram(
            aramSpan, res.value.probe.dirPage, static_cast<int>(bank->articulations[i].sourceDirSlot));
        if (src.has_value()) {
          ecfg.samples.push_back(*src);
        } else {
          ecfg.samples.push_back(play::SdspSampleSource{});
        }
      }
      if (engine.configure(ecfg, plan, &err)) {
        std::vector<float> left(32000, 0.0f);
        std::vector<float> right(32000, 0.0f);
        engine.render(left.data(), right.data(), 32000);
        bool finite = true;
        float peak = 0.0f;
        for (float s : left) {
          if (!std::isfinite(s)) finite = false;
          peak = std::max(peak, std::abs(s));
        }
        for (float s : right) {
          if (!std::isfinite(s)) finite = false;
          peak = std::max(peak, std::abs(s));
        }
        check(finite && peak > 1e-4f,
              "dx-03 SdspEngine renders finite non-silent audio (peak=" + std::to_string(peak) + ")");
      }
    } else if (isDx && fn == "dx-05.spc") {
      std::size_t slurCount = 0;
      for (const auto& tr : proj.score.tracks) {
        for (const auto& n : tr.notes) {
          if (n.slurred) ++slurCount;
        }
      }
      check(slurCount > 0, "dx-05 projects slurred/legato notes (got " + std::to_string(slurCount) + ")");
    } else if (isDx && fn == "dx-09.spc") {
      check(res.value.sequence.noteCount > 1600,
            "dx-09 noteCount > 1600 (got " + std::to_string(res.value.sequence.noteCount) + ")");
      std::size_t vibCount = 0, slideCount = 0, fadeCount = 0;
      for (const auto& tr : proj.score.tracks) {
        for (const auto& v : tr.vibratos) {
          if (v.depthCents > 0.0 && v.rateHz > 0.0) ++vibCount;
        }
        slideCount += tr.slides.size();
        for (const auto& c : tr.controls) {
          if (c.param == hub::HubLevelParam::Volume && c.fadeTicks > 0) ++fadeCount;
        }
      }
      check(vibCount > 0, "dx-09 projects vibrato points (got " + std::to_string(vibCount) + ")");
      check(slideCount > 0, "dx-09 projects pitch slides (got " + std::to_string(slideCount) + ")");
      check(fadeCount > 0, "dx-09 projects $EF volume fades (got " + std::to_string(fadeCount) + ")");
    } else if (isDx && fn == "dx-10.spc") {
      check(res.value.sequence.noteCount > 1800,
            "dx-10 noteCount > 1800 (got " + std::to_string(res.value.sequence.noteCount) + ")");
    }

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
  if (!c3RomPath.empty() && std::filesystem::exists(c3RomPath)) {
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
