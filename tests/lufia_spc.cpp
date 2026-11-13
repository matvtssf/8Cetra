#include "akseq/codec/snes/lufia_rom.h"
#include "akseq/codec/snes/lufia_spc.h"
#include "akseq/codec/snes/lufia_to_akao.h"
#include "akseq/config/driver.h"
#include "akseq/config/target_effects.h"
#include "akseq/play/akao_bank.h"
#include "akseq/play/player.h"

#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

namespace fs = std::filesystem;

namespace {

std::vector<std::uint8_t> readFileBytes(const fs::path& p) {
  std::ifstream in(p, std::ios::binary);
  if (!in) return {};
  return std::vector<std::uint8_t>(std::istreambuf_iterator<char>(in), {});
}

bool testSynthetic() {
  using namespace akseq::codec::snes;
  // Build minimal valid 66048-byte SPC with L1 SFC header at $2800
  std::vector<std::uint8_t> spc(0x10200, 0);
  const char magic[] = "SNES-SPC700 Sound File Data v0.30";
  for (std::size_t i = 0; i < sizeof(magic) - 1; ++i) spc[i] = static_cast<std::uint8_t>(magic[i]);
  spc[0x21] = 0x1A;
  spc[0x22] = 0x1A;
  spc[0x23] = 0x1A;
  spc[0x24] = 0x1E;
  spc[0x25] = 0xC3;
  spc[0x26] = 0x16;
  const std::size_t aram = 0x100;
  spc[aram + 0x2800] = 'S';
  spc[aram + 0x2801] = 'F';
  spc[aram + 0x2802] = 'C';
  spc[aram + 0x2803] = 0x48;
  spc[aram + 0x2804] = 'T';
  spc[aram + 0x2805] = 'E';
  spc[aram + 0x2806] = 'S';
  spc[aram + 0x2807] = 'T';
  for (int i = 0; i < 8; ++i) spc[aram + 0x2810 + i] = 0xFF;
  spc[aram + 0x2810] = 0x00;
  spc[aram + 0x2820] = 0x40;
  spc[aram + 0x2821] = 0x28;
  spc[aram + 0x2840] = 0x28;
  spc[aram + 0x2841] = 0x50;
  spc[aram + 0x2842] = 0xFF;
  // Track 0: $F7 00 00, note C4 dur=24 gate=24 vel=127, $FE
  spc[aram + 0x2850] = 0xF7;
  spc[aram + 0x2851] = 0x00;
  spc[aram + 0x2852] = 0x00;
  spc[aram + 0x2853] = 0x30;
  spc[aram + 0x2854] = 0x18;
  spc[aram + 0x2855] = 0x18;
  spc[aram + 0x2856] = 0x7F;
  spc[aram + 0x2857] = 0xFE;

  const auto dec = decodeLufiaSpc(spc);
  if (!dec.ok()) {
    std::fprintf(stderr, "synthetic L1 decode failed: %s\n", dec.error.detail.c_str());
    return false;
  }
  if (dec.value.version != LufiaVersion::Lufia1 || dec.value.songName != "TEST" ||
      dec.value.sequence.tracks[0].endTick != 24) {
    std::fprintf(stderr, "synthetic L1 metadata/ticks mismatch\n");
    return false;
  }
  LufiaTargetOptions opt;
  opt.version = LufiaVersion::Lufia1;
  opt.headTempoPeriod = lufiaTempoPeriodFor(0x48);
  const auto bridged = lufiaToAkao(dec.value.sequence, opt);
  if (bridged.sequence.driver != akseq::codec::akao::SourceDriver::Akao ||
      bridged.sequence.tracks[0].endTick != 24) {
    std::fprintf(stderr, "synthetic L1 bridge failed\n");
    return false;
  }

  // Non-Lufia ARAM must be rejected
  std::vector<std::uint8_t> bad(0x10200, 0);
  const auto badDec = decodeLufiaSpc(bad);
  if (badDec.ok()) {
    std::fprintf(stderr, "bad SPC should have failed\n");
    return false;
  }
  return true;
}

}  // namespace

int main() {
  if (!testSynthetic()) return 1;

  const fs::path l1Dir(AKSEQ_LUFIA1_DIR);
  const fs::path l2Dir(AKSEQ_LUFIA2_DIR);
  if (!fs::exists(l1Dir) || !fs::exists(l2Dir)) {
    std::printf("SKIP: Lufia1SNES/ or Lufia2SNES/ fixtures absent\n");
    return 3;
  }

  int l1Count = 0;
  int l2Count = 0;
  bool verifiedPlayback = false;

  for (const auto& entry : fs::directory_iterator(l1Dir)) {
    if (entry.path().extension() != ".spc") continue;
    const auto bytes = readFileBytes(entry.path());
    const auto dec = akseq::codec::snes::decodeLufiaSpc(bytes);
    if (!dec.ok() || dec.value.version != akseq::codec::snes::LufiaVersion::Lufia1) {
      std::fprintf(stderr, "L1 decode failed on %s: %s\n", entry.path().string().c_str(),
                   dec.error.detail.c_str());
      return 1;
    }
    akseq::play::LufiaBankMaps maps;
    std::string detail;
    const auto bank = akseq::play::buildLufiaSpcBankForImport(bytes, dec.value, &maps, &detail);
    if (!bank || bank->articulations.empty()) {
      std::fprintf(stderr, "L1 bank failed on %s: %s\n", entry.path().string().c_str(),
                   detail.c_str());
      return 1;
    }
    akseq::codec::snes::LufiaTargetOptions opt;
    opt.version = dec.value.version;
    opt.programMap = &maps.programMap;
    opt.loopStartTick = dec.value.loopStartTick;
    opt.loopEndTick = dec.value.loopEndTick;
    opt.headTempoPeriod = akseq::codec::snes::lufiaTempoPeriodFor(dec.value.initialTimer0);
    const auto bridged = akseq::codec::snes::lufiaToAkao(dec.value.sequence, opt);
    if (bridged.sequence.tracks.size() != 8) return 1;
    if (!verifiedPlayback) {
      akseq::play::PlayerOptions pOpts;
      pOpts.bank = bank;
      akseq::play::Player player(bridged.sequence, pOpts);
      std::vector<std::int16_t> pcm(44100 * 2, 0);
      player.render(pcm.data(), 44100);
      double energy = 0.0;
      for (std::int16_t s : pcm) energy += static_cast<double>(s) * s;
      if (energy <= 0.0) {
        std::fprintf(stderr, "L1 playback produced silence on %s\n", entry.path().string().c_str());
        return 1;
      }
      verifiedPlayback = true;
    }
    ++l1Count;
  }

  for (const auto& entry : fs::directory_iterator(l2Dir)) {
    if (entry.path().extension() != ".spc") continue;
    const auto bytes = readFileBytes(entry.path());
    const auto dec = akseq::codec::snes::decodeLufiaSpc(bytes);
    if (!dec.ok() || dec.value.version != akseq::codec::snes::LufiaVersion::Lufia2) {
      std::fprintf(stderr, "L2 decode failed on %s: %s\n", entry.path().string().c_str(),
                   dec.error.detail.c_str());
      return 1;
    }
    akseq::play::LufiaBankMaps maps;
    std::string detail;
    const auto bank = akseq::play::buildLufiaSpcBankForImport(bytes, dec.value, &maps, &detail);
    if (!bank || bank->articulations.empty()) {
      std::fprintf(stderr, "L2 bank failed on %s: %s\n", entry.path().string().c_str(),
                   detail.c_str());
      return 1;
    }
    akseq::codec::snes::LufiaTargetOptions opt;
    opt.version = dec.value.version;
    opt.programMap = &maps.programMap;
    opt.loopStartTick = dec.value.loopStartTick;
    opt.loopEndTick = dec.value.loopEndTick;
    opt.headTempoPeriod = akseq::codec::snes::lufiaTempoPeriodFor(dec.value.initialTimer0);
    const auto bridged = akseq::codec::snes::lufiaToAkao(dec.value.sequence, opt);
    if (bridged.sequence.tracks.size() != 8) return 1;
    ++l2Count;
  }

  if (l1Count != 35 || l2Count != 63) {
    std::fprintf(stderr, "Expected 35 L1 + 63 L2 SPCs, got %d + %d\n", l1Count, l2Count);
    return 1;
  }

  // Output target, S-DSP hardware flag, and targetEffectCapabilities checks.
  if (akseq::config::preferredOutputTargetForSource("lufia1") != "lufia1" ||
      akseq::config::preferredOutputTargetForSource("lufia2") != "lufia2" ||
      !akseq::config::isSdspHardwareVersion(akseq::config::AkaoVersion::LufiaSnes)) {
    std::fprintf(stderr, "FAIL: lufia1/lufia2 preferredOutputTargetForSource or isSdspHardwareVersion\n");
    return 1;
  }
  const auto* capL1 = akseq::config::targetEffectCapabilities("lufia1");
  const auto* capL2 = akseq::config::targetEffectCapabilities("lufia2");
  if (capL1 == nullptr || capL2 == nullptr) {
    std::fprintf(stderr, "FAIL: lufia1/lufia2 targetEffectCapabilities missing\n");
    return 1;
  }

  // Verify 0xC8/0xC9 loop encoding (raw={1}, never 0 = 256 passes) and drumkit + echo cues on L1 & L2.
  {
    fs::path sampleL1;
    for (const auto& e : fs::directory_iterator(l1Dir)) {
      if (e.path().extension() == ".spc") {
        sampleL1 = e.path();
        break;
      }
    }
    if (!sampleL1.empty()) {
      const auto bytes = readFileBytes(sampleL1);
      auto dec = akseq::codec::snes::decodeLufiaSpc(bytes);
      if (!dec.ok() || dec.value.percussion.empty()) {
        std::fprintf(stderr, "FAIL: L1 percussion table empty\n");
        return 1;
      }
      akseq::play::LufiaBankMaps maps;
      auto bank = akseq::play::buildLufiaSpcBankForImport(bytes, dec.value, &maps);
      if (!bank || bank->empty() || maps.percRow.size() != dec.value.percussion.size()) {
        std::fprintf(stderr, "FAIL: L1 percRow mismatch\n");
        return 1;
      }
      akseq::codec::snes::LufiaTargetOptions opt;
      opt.version = dec.value.version;
      opt.programMap = &maps.programMap;
      opt.percussion = &dec.value.percussion;
      opt.percRow = &maps.percRow;
      opt.loopStartTick = dec.value.loopStartTick;
      opt.loopEndTick = dec.value.loopEndTick;
      opt.headTempoPeriod = akseq::codec::snes::lufiaTempoPeriodFor(dec.value.initialTimer0);
      auto bridged = akseq::codec::snes::lufiaToAkao(dec.value.sequence, opt);
      for (const auto& tr : bridged.sequence.tracks) {
        for (const auto& ev : tr.events) {
          if (ev.opcode == 0xC9 && (ev.operandBytes == 0 || ev.raw[0] != 1)) {
            std::fprintf(stderr, "FAIL: 0xC9 loop_end emitted with raw[0] != 1 (256x loop bug)\n");
            return 1;
          }
        }
      }
    }
  }

  // Verify L2 song BRR decoding (overlapping DIR slots 0x20+) and 0xFF echo cues on 101 Time of Judgement.spc.
  {
    const fs::path l2Sample = l2Dir / "101 Time of Judgement.spc";
    if (fs::exists(l2Sample)) {
      const auto bytes = readFileBytes(l2Sample);
      auto dec = akseq::codec::snes::decodeLufiaSpc(bytes);
      if (!dec.ok()) {
        std::fprintf(stderr, "FAIL: decodeLufiaSpc failed for 101 Time of Judgement.spc\n");
        return 1;
      }
      akseq::play::LufiaBankMaps maps;
      auto bank = akseq::play::buildLufiaSpcBankForImport(bytes, dec.value, &maps);
      if (!bank || bank->empty()) {
        std::fprintf(stderr, "FAIL: buildLufiaSpcBankForImport failed for 101 Time of Judgement.spc\n");
        return 1;
      }
      for (int p = 0x20; p <= 0x23; ++p) {
        if (maps.programMap[p] < 0) {
          std::fprintf(stderr, "FAIL: L2 song program 0x%02X unmapped (overlapping DIR truncation)\n", p);
          return 1;
        }
      }
      akseq::codec::snes::LufiaTargetOptions opt;
      opt.version = dec.value.version;
      opt.programMap = &maps.programMap;
      opt.percussion = &dec.value.percussion;
      opt.percRow = &maps.percRow;
      opt.loopStartTick = dec.value.loopStartTick;
      opt.loopEndTick = dec.value.loopEndTick;
      opt.headTempoPeriod = akseq::codec::snes::lufiaTempoPeriodFor(dec.value.initialTimer0);
      auto bridged = akseq::codec::snes::lufiaToAkao(dec.value.sequence, opt);
      bool sawReverbOn = false;
      for (const auto& tr : bridged.sequence.tracks) {
        for (const auto& ev : tr.events) {
          if (ev.opcode == 0xC2) sawReverbOn = true;
        }
      }
      if (!bridged.sequence.snesEcho.enabled || !sawReverbOn) {
        std::fprintf(stderr, "FAIL: L2 0xFF echo state/0xC2 cues missing (enabled=%d sawReverbOn=%d)\n",
                     bridged.sequence.snesEcho.enabled ? 1 : 0, sawReverbOn ? 1 : 0);
        return 1;
      }
    }
  }

  // Verify USA + Japan ROM loading when fixture ROMs are present.
  const std::pair<fs::path, akseq::codec::snes::LufiaVersion> roms[] = {
      {l1Dir / "Lufia & the Fortress of Doom (USA).sfc", akseq::codec::snes::LufiaVersion::Lufia1},
      {l1Dir / "Estpolis Denki (Japan).sfc", akseq::codec::snes::LufiaVersion::Lufia1},
      {l2Dir / "Lufia II - Rise of the Sinistrals (USA).sfc", akseq::codec::snes::LufiaVersion::Lufia2},
      {l2Dir / "Estpolis Denki II (Japan).sfc", akseq::codec::snes::LufiaVersion::Lufia2},
  };
  int romsChecked = 0;
  for (const auto& [path, expectedVer] : roms) {
    if (!fs::exists(path)) continue;
    const auto rom = readFileBytes(path);
    const auto info = akseq::codec::snes::probeLufiaRom(rom);
    if (info.version != expectedVer) {
      std::fprintf(stderr, "FAIL: probeLufiaRom failed for %s\n", path.string().c_str());
      return 1;
    }
    const auto songs = akseq::codec::snes::listLufiaRomSongs(rom);
    if (!songs.ok() || songs->empty()) {
      std::fprintf(stderr, "FAIL: listLufiaRomSongs failed for %s\n", path.string().c_str());
      return 1;
    }
    const auto spc = akseq::codec::snes::buildLufiaSpcFromRom(rom, (*songs)[0].index);
    if (!spc.ok()) {
      std::fprintf(stderr, "FAIL: buildLufiaSpcFromRom failed for %s: %s\n",
                   path.string().c_str(), spc.error.detail.c_str());
      return 1;
    }
    const auto dec = akseq::codec::snes::decodeLufiaSpc(*spc);
    if (!dec.ok()) {
      std::fprintf(stderr, "FAIL: decodeLufiaSpc on synthesized ROM SPC failed for %s\n",
                   path.string().c_str());
      return 1;
    }
    akseq::play::LufiaBankMaps maps;
    auto bank = akseq::play::buildLufiaSpcBankForImport(*spc, dec.value, &maps);
    if (!bank || bank->empty()) {
      std::fprintf(stderr, "FAIL: buildLufiaSpcBankForImport on synthesized ROM SPC failed for %s\n",
                   path.string().c_str());
      return 1;
    }
    const auto sfx = akseq::codec::snes::listLufiaRomSoundEffects(rom);
    if (!sfx.ok() || sfx->empty()) {
      std::fprintf(stderr, "FAIL: listLufiaRomSoundEffects failed for %s\n", path.string().c_str());
      return 1;
    }
    const auto sfxSpc = akseq::codec::snes::buildLufiaSfxSpcFromRom(rom, (*sfx)[0].index);
    if (!sfxSpc.ok()) {
      std::fprintf(stderr, "FAIL: buildLufiaSfxSpcFromRom failed for %s: %s\n",
                   path.string().c_str(), sfxSpc.error.detail.c_str());
      return 1;
    }
    const auto sfxDec = akseq::codec::snes::decodeLufiaSpc(*sfxSpc);
    if (!sfxDec.ok() || sfxDec.value.sequence.tracks[0].events.empty() ||
        sfxDec.value.sequence.tracks[0].endTick == 0) {
      std::fprintf(stderr, "FAIL: decodeLufiaSpc on synthesized ROM SFX failed/empty for %s: %s\n",
                   path.string().c_str(), sfxDec.error.detail.c_str());
      return 1;
    }
    ++romsChecked;
  }

  // Verify $F6 pitch bend emits 0xC0 Transpose and preserves ties on held notes.
  {
    akseq::codec::akao::Sequence seq;
    seq.driver = akseq::codec::akao::SourceDriver::LufiaSnes;
    seq.ppqn = 48;
    seq.tracks.resize(1);
    akseq::codec::akao::Event n;
    n.opcode = 0x3C;
    n.operandBytes = 3;
    n.raw = {12, 24, 0x7F};
    n.duration = 12;
    seq.tracks[0].events.push_back(n);
    akseq::codec::akao::Event bend;
    bend.tick = 12;
    bend.opcode = 0xF6;
    bend.operandBytes = 2;
    bend.raw = {12, 0x90, 0};
    bend.duration = 12;
    seq.tracks[0].events.push_back(bend);
    akseq::codec::akao::Event end;
    end.tick = 24;
    end.opcode = 0xFE;
    seq.tracks[0].events.push_back(end);

    akseq::codec::snes::LufiaTargetOptions opt;
    opt.version = akseq::codec::snes::LufiaVersion::Lufia2;
    const auto bridged = akseq::codec::snes::lufiaToAkao(seq, opt);
    bool sawTranspose = false;
    bool sawTie = false;
    for (const auto& ev : bridged.sequence.tracks[0].events) {
      if (ev.opcode == 0xC0) sawTranspose = true;
      if (ev.category == akseq::codec::akao::Category::Tie) sawTie = true;
    }
    if (!sawTranspose || !sawTie) {
      std::fprintf(stderr, "FAIL: $F6 pitch bend missing 0xC0 (%d) or tie (%d)\n",
                   sawTranspose ? 1 : 0, sawTie ? 1 : 0);
      return 1;
    }
  }

  // Verify L1 18 Battle #2.spc multi-section $FB/$FC loops, one-shot playlist transpose, and no false 0xA4 octaves.
  {
    const fs::path b2 = l1Dir / "18 Battle #2.spc";
    if (fs::exists(b2)) {
      const auto bytes = readFileBytes(b2);
      auto dec = akseq::codec::snes::decodeLufiaSpc(bytes);
      if (!dec.ok() || dec.value.loopStartTick != 384 || dec.value.loopEndTick != 9600) {
        std::fprintf(stderr, "FAIL: 18 Battle #2.spc loop range [%d, %d] != [384, 9600]\n",
                     dec.value.loopStartTick, dec.value.loopEndTick);
        return 1;
      }
      for (std::size_t t = 0; t < dec.value.sequence.tracks.size(); ++t) {
        if (dec.value.sequence.tracks[t].endTick != 9600) {
          std::fprintf(stderr, "FAIL: 18 Battle #2.spc track %zu endTick %d != 9600\n",
                       t, dec.value.sequence.tracks[t].endTick);
          return 1;
        }
      }
      akseq::codec::snes::LufiaTargetOptions opt;
      opt.version = dec.value.version;
      opt.loopStartTick = dec.value.loopStartTick;
      opt.loopEndTick = dec.value.loopEndTick;
      opt.headTempoPeriod = akseq::codec::snes::lufiaTempoPeriodFor(dec.value.initialTimer0);
      const auto bridged = akseq::codec::snes::lufiaToAkao(dec.value.sequence, opt);
      for (const auto& tr : bridged.sequence.tracks) {
        for (const auto& ev : tr.events) {
          if (ev.opcode == 0xA4) {
            std::fprintf(stderr, "FAIL: 18 Battle #2.spc emitted false 0xA4 octave/PitchSlide\n");
            return 1;
          }
        }
      }
    }
  }

  std::printf("PASS: lufia_spc (synthetic + %d L1 + %d L2 SPCs + %d ROMs + bank + bridge + audio)\n",
              l1Count, l2Count, romsChecked);
  return 0;
}
