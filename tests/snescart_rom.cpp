// Akao Sequencer — the cartridge (ROM) route test for SD2 / SD3 / SMRPG (docs/133/134).
//
// Fixture-gated on the three ROMs (clean SKIP, exit 3, without them). Proves:
//   * each probe claims only its own cartridge (cross-probes refused);
//   * the generated tables carry one row per corpus song;
//   * buildSnescartSpcFromRom synthesises an image that decodes non-silent (Suzuki games;
//     SD2's deeper decode/bank assertions live in tests/sd2_decode.cpp).
// The SD3/SMRPG decode runs through the shared Suzuki decoder — the same call the SPC path makes.

#include "akseq/codec/snes/snescart_rom.h"
#include "akseq/codec/snes/akao_snes_v3.h"
#include "akseq/codec/snes/suzuki_spc.h"
#include "akseq/codec/akao/akao_seq.h"

#include <cstdio>
#include <cstring>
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

std::filesystem::path romPathIn(akseq::codec::snes::SnescartGame game) {
  switch (game) {
    case akseq::codec::snes::SnescartGame::Sd2:
      return "SD2SNES/Seiken Densetsu 2 (Japan).sfc";
    case akseq::codec::snes::SnescartGame::Sd3:
      return "SD3SNES/Seiken Densetsu 3 (Japan).sfc";
    case akseq::codec::snes::SnescartGame::Smrpg:
      return "SMRPGSNES/Super Mario RPG - Legend of the Seven Stars (USA).sfc";
  }
  return {};
}

std::filesystem::path dirOf(akseq::codec::snes::SnescartGame game) {
  switch (game) {
    case akseq::codec::snes::SnescartGame::Sd2: return "SD2SNES";
    case akseq::codec::snes::SnescartGame::Sd3: return "SD3SNES";
    case akseq::codec::snes::SnescartGame::Smrpg: return "SMRPGSNES";
  }
  return {};
}

void runGame(akseq::codec::snes::SnescartGame game) {
  namespace snes = akseq::codec::snes;
  const char* id = snes::snescartGameId(game);
  const std::filesystem::path romPath = romPathIn(game);
  const std::filesystem::path dir = dirOf(game);
  if (!std::filesystem::exists(romPath)) {
    std::printf("SKIP %s: ROM absent\n", id);
    return;
  }
  bool rok = false;
  const std::vector<std::uint8_t> rom = readFile(romPath, &rok);
  check(rok, std::string(id) + ": the ROM reads");
  if (!rok) return;

  check(snes::probeSnescartRom(game, rom), std::string(id) + ": its own ROM probes true");

  // Cross-probes: each ROM must be claimed by exactly one game.
  for (const auto other : {snes::SnescartGame::Sd2, snes::SnescartGame::Sd3,
                           snes::SnescartGame::Smrpg}) {
    if (other == game) continue;
    const std::filesystem::path otherRom = romPathIn(other);
    if (!std::filesystem::exists(otherRom)) continue;
    bool ook = false;
    const std::vector<std::uint8_t> otherBytes = readFile(otherRom, &ook);
    if (!ook) continue;
    check(!snes::probeSnescartRom(game, otherBytes),
          std::string(id) + std::string(" does not claim the ") +
              snes::snescartGameId(other) + " ROM");
  }

  // Corpus count: one row per .spc snapshot.
  int spcCount = 0;
  for (const auto& e : std::filesystem::directory_iterator(dir)) {
    if (e.path().extension() == ".spc") ++spcCount;
  }
  const auto table = snes::snescartTable(game);
  check(static_cast<int>(table.rows.size()) == spcCount,
        std::string(id) + ": one row per snapshot (" + std::to_string(table.rows.size()) +
            " vs " + std::to_string(spcCount) + ")");

  // ---- THE EFFECTS TAB (docs/133/134): a resident bank the ROM actually carries -----------------
  const auto effects = snes::snescartListSoundEffects(game, rom);
  // Measured census 2026-10-24: SD2 193, SD3 253, SMRPG 163 populated ids. Gate on a floor so a
  // layout that silently answers empty fails rather than shipping an empty tab.
  const int minEffects = game == snes::SnescartGame::Sd2 ? 150
                        : game == snes::SnescartGame::Sd3 ? 200
                                                          : 120;
  check(static_cast<int>(effects.size()) >= minEffects,
        std::string(id) + ": lists at least " + std::to_string(minEffects) + " effects (got " +
            std::to_string(effects.size()) + ")");
  int verified = 0;
  for (const auto& e : effects) {
    if (e.verified) ++verified;
  }
  check(verified > minEffects / 2,
        std::string(id) + ": a majority of effects walk to End (got " + std::to_string(verified) +
            "/" + std::to_string(effects.size()) + ")");
  // Cross-probe: another cartridge must list nothing.
  for (const auto other : {snes::SnescartGame::Sd2, snes::SnescartGame::Sd3,
                           snes::SnescartGame::Smrpg}) {
    if (other == game) continue;
    const std::filesystem::path otherRom = romPathIn(other);
    if (!std::filesystem::exists(otherRom)) continue;
    bool ook = false;
    const std::vector<std::uint8_t> otherBytes = readFile(otherRom, &ook);
    if (!ook) continue;
    check(snes::snescartListSoundEffects(game, otherBytes).empty(),
          std::string(id) + ": lists no effects on the " + snes::snescartGameId(other) + " ROM");
  }
  // The first listed effect synthesises to a real SPC image.
  if (!effects.empty()) {
    auto sfxImage = snes::buildSnescartSfxSpcFromRom(game, effects.front().index, rom);
    check(sfxImage.ok(), std::string(id) + ": effect " + std::to_string(effects.front().index) +
                             " synthesises" + (sfxImage.ok() ? "" : ": " + sfxImage.error.detail));
    if (sfxImage.ok()) {
      check(sfxImage.value.size() == 0x10180, std::string(id) + ": the SFX image is a full SPC");
      // The stream itself must be present in the assembled ARAM (at the voice's address).
      const std::uint8_t* aram = sfxImage.value.data() + 0x100;
      const std::uint16_t voice = effects.front().voiceLo != 0 ? effects.front().voiceLo
                                                               : effects.front().voiceHi;
      if (voice != 0 && voice < 0x10000) {
        bool any = false;
        for (std::size_t i = 0; i < 16 && voice + i < 0x10000; ++i) {
          if (aram[voice + i] != 0) any = true;
        }
        check(any, std::string(id) + ": the first effect's stream bytes are in the ARAM image");
      }
      if (game != snes::SnescartGame::Sd2) {
        auto sfxDecoded = snes::decodeSuzukiSpc(sfxImage.value);
        check(sfxDecoded.ok(), std::string(id) + ": the synthesised SFX image probes as Suzuki" +
                                   (sfxDecoded.ok() ? "" : ": " + sfxDecoded.error.detail));
      }
    }
  }

  // Song 0 synthesises and decodes non-silent. SD2 takes the V3 profile path (its deeper
  // assertions live in tests/sd2_decode.cpp); the Suzuki games take the shared decoder.
  auto image = snes::buildSnescartSpcFromRom(game, 0, rom);
  check(image.ok(), std::string(id) + ": song 0 synthesises");
  if (!image.ok()) return;
  if (game == snes::SnescartGame::Sd2) {
    snes::Ff5DecodeOptions opts;
    opts.profile = snes::AkaoV3Profile::Sd2;
    auto decoded = snes::decodeFf5SpcSong(image.value, opts);
    check(decoded.ok(), std::string(id) + ": the synthesised song 0 decodes (V3-SD2)");
    if (decoded.ok()) {
      std::size_t notes = 0;
      for (const auto& t : decoded.value.tracks) notes += t.notes.size();
      check(notes > 0, std::string(id) + ": song 0 is non-silent");
      std::printf("  info  %s song 0 '%s': %zu notes\n", id,
                  std::string(table.rows[0].title).c_str(), notes);
    }
    return;
  }
  auto decoded = snes::decodeSuzukiSpc(image.value);
  check(decoded.ok(), std::string(id) + ": the synthesised song 0 decodes");
  if (decoded.ok()) {
    std::size_t notes = 0;
    for (const auto& t : decoded.value.sequence.tracks) {
      for (const auto& ev : t.events) {
        if (ev.category == akseq::codec::akao::Category::Note) ++notes;
      }
    }
    check(notes > 0, std::string(id) + ": song 0 is non-silent");
    std::printf("  info  %s song 0 '%s': %zu note events\n", id,
                std::string(table.rows[0].title).c_str(), notes);
  }
}

}  // namespace

int main() {
  using akseq::codec::snes::SnescartGame;
  runGame(SnescartGame::Sd2);
  runGame(SnescartGame::Sd3);
  runGame(SnescartGame::Smrpg);
  std::printf("snescart_rom: %d check(s), %d failure(s)\n", g_checks, g_failures);
  return g_failures == 0 ? 0 : 1;
}
