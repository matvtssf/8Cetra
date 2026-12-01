// Akao Sequencer — the N64 ROM open route's STRUCTURAL dispatch tests (2026-11-12).
//
// MSVC's C4996 ("fopen/getenv may be unsafe") is silenced for this file only: the test writes throwaway
// synthetic cartridges into scratch and reads one environment variable, and the portable std:: versions are
// exactly what it wants. No other warning is suppressed.
#ifdef _MSC_VER
#define _CRT_SECURE_NO_WARNINGS
#endif
//
// The user's instruction this pins: "we need to remove any gates.. if these sound drivers are in other N64
// games we need to be able to automatically be able to play them even though they're not technically supported
// ... we should be allowing 'joeblow 64' if it supports the same music system Mario 64 or Zelda uses".
//
// THE CLAIM UNDER TEST is that the ROM route's decision is the ROM's STRUCTURE, not the cartridge header. The
// test proves it the only way that can falsify the old code: it takes the two fixture cartridges, rewrites the
// header TITLE and GAME CODE to a game this build has never heard of ("JOEBLOW 64" / NXJE and NZJE), and opens
// the result through the SHIPPING route (`akseq::ui::loadN64SetFromPath`). The old code refused exactly these
// files with "no audio locator for this title is wired"; this build must list their songs.
//
// Fixture-gated like the other n64 tests: no AKSEQ_N64_DIR, no fixtures -> exit 3 (ctest SKIP). The synthetic
// copies are written under `<AKSEQ_N64_DIR>/scratch/n64/work/gate-test` (scratch is ours; the user's fixture
// files are only READ).
//
// What a deliberate break does:
//   * restoring the title gate in ui/n64_preview.h -> the JOEBLOW checks fail with the old refusal (this is the
//     regression this file exists for);
//   * an order handling that forgets to normalise before patching -> the v64 synthetic keeps its old code and
//     the "unknown title" assertion fails (it would pass by accident as a NAMED game);
//   * a structural trial that returns a set from the wrong system -> the ABI assertions fail (sm64 vs oot).

#include "akseq/codec/n64/n64_rom.h"
#include "akseq/codec/n64/n64_sfx.h"  // enumerateN64SoundEffects: the open must carry the effects bank
#include "akseq/play/akao_bank.h"
#include "n64_preview.h"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <string>
#include <system_error>
#include <vector>

namespace {

int gFailures = 0;

void check(bool ok, const std::string& what) {
  if (ok) {
    std::printf("PASS %s\n", what.c_str());
  } else {
    std::printf("FAIL %s\n", what.c_str());
    ++gFailures;
  }
}

constexpr const char* kUnknownTitle = "JOEBLOW 64";
constexpr const char* kUnknownCodeSm64 = "NXJE";  // 'NXJE': N64, publisher X, Japan/USA, E = USA
constexpr const char* kUnknownCodeZelda = "NZJE";

// A cartridge with a header this build has never seen: same bytes otherwise. `canonical` is a normalised
// (big-endian) image; the file is written as a .z64.
bool writeRenamedRom(const std::vector<std::uint8_t>& canonical, const std::filesystem::path& out,
                     const char* title, const char* gameCode) {
  if (canonical.size() < 0x40) return false;
  std::vector<std::uint8_t> bytes = canonical;
  std::memset(bytes.data() + 0x20, ' ', 0x14);
  std::memcpy(bytes.data() + 0x20, title, std::min<std::size_t>(std::strlen(title), 0x14));
  std::memcpy(bytes.data() + 0x3B, gameCode, 4);
  std::error_code ec;
  std::filesystem::create_directories(out.parent_path(), ec);
  std::FILE* file = std::fopen(out.string().c_str(), "wb");
  if (file == nullptr) return false;
  const std::size_t written = std::fwrite(bytes.data(), 1, bytes.size(), file);
  std::fclose(file);
  return written == bytes.size();
}

// The one fixture of a folder with the given extension, or empty.
std::filesystem::path findFixture(const std::filesystem::path& folder, const std::string& extension) {
  std::error_code ec;
  for (std::filesystem::directory_iterator it(folder, ec), end; it != end; it.increment(ec)) {
    if (ec) break;
    if (!it->is_regular_file(ec)) continue;
    std::string candidate = it->path().extension().string();
    for (char& c : candidate) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    if (candidate == extension) return it->path();
  }
  return {};
}

bool readCanonical(const std::filesystem::path& path, std::vector<std::uint8_t>* out) {
  std::vector<std::uint8_t> raw;
  if (!akseq::play::readFileBytes(path, raw) || raw.empty()) return false;
  const akseq::codec::n64::N64RomProbe probe = akseq::codec::n64::probeN64Rom(raw);
  if (probe.order == akseq::codec::n64::N64RomOrder::Unknown) return false;
  *out = akseq::codec::n64::normaliseN64Rom(raw, probe.order);
  return true;
}

}  // namespace

int main() {
  const char* fixtureDir = std::getenv("AKSEQ_N64_DIR");
  if (fixtureDir == nullptr || *fixtureDir == '\0') {
    std::printf("SKIP n64_dispatch: AKSEQ_N64_DIR is not set (fixtures absent)\n");
    return 3;
  }
  const std::filesystem::path root(fixtureDir);
  const std::filesystem::path sm64Rom = findFixture(root / "Mario64N64", ".z64");
  const std::filesystem::path ootRom = findFixture(root / "Zelda64N64", ".n64");
  if (sm64Rom.empty() || ootRom.empty()) {
    std::printf("SKIP n64_dispatch: fixtures absent under %s\n", fixtureDir);
    return 3;
  }
  const std::filesystem::path scratch = root / "scratch" / "n64" / "work" / "gate-test";

  // ---- 0. THE NAMED GAMES STILL OPEN (nothing below may have broken them) -------------------------
  {
    auto loaded = akseq::ui::loadN64SetFromPath(sm64Rom);
    check(loaded.ok() && loaded.value.abiName == "sm64" && loaded.value.songs.size() > 30,
          "named SM64 ROM still opens through the shipping route (abi sm64, "
              + std::to_string(loaded.ok() ? loaded.value.songs.size() : 0u) + " songs)");
  }
  {
    auto loaded = akseq::ui::loadN64SetFromPath(ootRom);
    check(loaded.ok() && loaded.value.abiName == "oot" && loaded.value.songs.size() > 100,
          "named Zelda64 ROM still opens (abi " + std::string(loaded.ok() ? loaded.value.abiName : "?") +
              ", " + std::to_string(loaded.ok() ? loaded.value.songs.size() : 0u) + " songs)");
  }

  // ---- 1. AN UNKNOWN TITLE USING THE SM64 SYSTEM OPENS --------------------------------------------
  std::vector<std::uint8_t> sm64Canonical;
  if (readCanonical(sm64Rom, &sm64Canonical)) {
    const std::filesystem::path jbSm64 = scratch / "JOEBLOW64-sm64.z64";
    check(writeRenamedRom(sm64Canonical, jbSm64, kUnknownTitle, kUnknownCodeSm64),
          "wrote the renamed SM64 cartridge");
    const auto probe = akseq::codec::n64::probeN64Rom([&] {
      std::vector<std::uint8_t> raw;
      (void)akseq::play::readFileBytes(jbSm64, raw);
      return raw;
    }());
    check(probe.title == kUnknownTitle && probe.gameCode == kUnknownCodeSm64,
          "the renamed cartridge's header really says JOEBLOW 64 / NXJE (" + probe.title + " / " +
              probe.gameCode + ")");
    auto loaded = akseq::ui::loadN64SetFromPath(jbSm64);
    check(loaded.ok() && loaded.value.abiName == "sm64" && loaded.value.songs.size() > 30,
          "UNKNOWN-TITLE SM64-SYSTEM ROM opens (old code refused: 'no audio locator for this title is "
          "wired'); abi " +
              std::string(loaded.ok() ? loaded.value.abiName : "?") + ", " +
              std::to_string(loaded.ok() ? loaded.value.songs.size() : 0u) + " songs");
    if (loaded.ok()) {
      check(loaded.value.sourceName.find(kUnknownTitle) != std::string::npos,
            "the located source keeps the real cartridge title rather than a catalogued game name");
      check(!loaded.value.songs.empty() && !loaded.value.songs.front().title.empty(),
            "the rows are named (first row '" +
                (loaded.value.songs.empty() ? std::string() : loaded.value.songs.front().title) + "')");
    }
  } else {
    check(false, "read the SM64 fixture as a canonical ROM");
  }

  // ---- 2. AN UNKNOWN TITLE USING THE ZELDA64 SYSTEM OPENS -----------------------------------------
  std::vector<std::uint8_t> ootCanonical;
  if (readCanonical(ootRom, &ootCanonical)) {
    const std::filesystem::path jbOot = scratch / "JOEBLOW64-zelda.z64";
    check(writeRenamedRom(ootCanonical, jbOot, kUnknownTitle, kUnknownCodeZelda),
          "wrote the renamed Zelda64 cartridge");
    auto loaded = akseq::ui::loadN64SetFromPath(jbOot);
    check(loaded.ok() && loaded.value.abiName == "oot" && loaded.value.songs.size() > 100,
          "UNKNOWN-TITLE ZELDA64-SYSTEM ROM opens through the dmadata/AudioTable walk; abi " +
              std::string(loaded.ok() ? loaded.value.abiName : "?") + ", " +
              std::to_string(loaded.ok() ? loaded.value.songs.size() : 0u) + " songs" +
              (loaded.ok() ? "" : " (" + std::string(akseq::base::codeName(loaded.error.code)) + ": " +
                                       loaded.error.detail + ")"));
  } else {
    check(false, "read the Zelda64 fixture as a canonical ROM");
  }

  // ---- 3. A ROM WITH NEITHER SYSTEM IS REFUSED, AND THE REFUSAL NAMES BOTH TRIALS -----------------
  {
    // Zero the whole image except the header: structurally it is still "a cartridge" (magic/title) but no
    // SM64 ALSeqFile chain and no dmadata/AudioTables can be found, so the open must refuse with both reasons.
    std::vector<std::uint8_t> empty = sm64Canonical;
    for (std::size_t i = 0x40; i < empty.size(); ++i) empty[i] = 0;
    const std::filesystem::path barren = scratch / "no-audio.z64";
    std::error_code ec;
    std::filesystem::create_directories(scratch, ec);
    std::FILE* file = std::fopen(barren.string().c_str(), "wb");
    bool written = false;
    if (file != nullptr) {
      written = std::fwrite(empty.data(), 1, empty.size(), file) == empty.size();
      std::fclose(file);
    }
    check(written, "wrote a cartridge with no audio data");
    auto loaded = akseq::ui::loadN64SetFromPath(barren);
    check(!loaded.ok(), "a ROM with neither music system is refused (never a half set)");
    if (!loaded.ok()) {
      const std::string detail = std::string(akseq::base::codeName(loaded.error.code)) + ": " +
                                 loaded.error.detail;
      check(detail.find("sm64:") != std::string::npos && detail.find("zelda64:") != std::string::npos,
            "the refusal names BOTH structural trials (first 160 chars: " + detail.substr(0, 160) + ")");
    }
  }

  // ---- 4. A PICKED `.miniusf` NAMES ITS OWN SONG (user report 2026-11-12, second round) ------------
  // "getting this error when loading USFs ... Names sequence -1 ..." Two defects: (a) the catalogue dropped
  // the selector-resolved identity when the sparse bytes were absent, so the ordinal was -1; (b) the message
  // blamed the companion ROM. Correct behaviour: a picked USF song opens as ONE row, and '06 Kokiri Forest' -
  // whose bytes the rip genuinely lacks - plays the companion ROM's copy of sequence 60 with that provenance
  // named. Both opens are refused on the pre-fix code, so these checks are falsifying.
  {
    std::error_code ec;
    const std::filesystem::path titleUsf = root / "Zelda64N64" / "01 Title Theme.miniusf";
    const std::filesystem::path kokiriUsf = root / "Zelda64N64" / "06 Kokiri Forest.miniusf";
    if (std::filesystem::is_regular_file(titleUsf, ec)) {
      auto loaded = akseq::ui::loadN64SetFromPath(titleUsf);
      check(loaded.ok() && loaded.value.singleSong && loaded.value.songs.size() == 1,
            "picked .miniusf opens as ONE song through the shipping route" +
                (loaded.ok() ? std::string()
                             : " (" + std::string(akseq::base::codeName(loaded.error.code)) + ": " +
                                   loaded.error.detail + ")"));
      if (loaded.ok()) {
        check(loaded.value.songs.front().sequenceIndex == 30,
              "picked '01 Title Theme' names sequence ordinal 30 (its USF selector id)");
        check(loaded.value.songs.front().title.find("Title Theme") != std::string::npos,
              "the row is titled from the USF rip's own tags ('" + loaded.value.songs.front().title + "')");
      }
    } else {
      std::printf("SKIP n64_dispatch: USF single-file section (no 01 Title Theme.miniusf)\n");
    }
    if (std::filesystem::is_regular_file(kokiriUsf, ec)) {
      auto loaded = akseq::ui::loadN64SetFromPath(kokiriUsf);
      check(loaded.ok() && loaded.value.singleSong && loaded.value.songs.size() == 1,
            "Kokiri Forest (bytes absent from the sparse rip) still opens through the companion ROM" +
                (loaded.ok() ? std::string()
                             : " (old code: " + std::string(akseq::base::codeName(loaded.error.code)) + ": " +
                                   loaded.error.detail + ")"));
      if (loaded.ok()) {
        check(loaded.value.songs.front().sequenceIndex == 60,
              "Kokiri Forest names ordinal 60, not -1 (the reported 'names sequence -1')");
        check(loaded.value.locatorNote.find("NOT carried by the USF rip") != std::string::npos,
              "the open NAMES the ROM-supplied sequence provenance instead of blaming the ROM");
      }
    } else {
      std::printf("SKIP n64_dispatch: USF single-file section (no 06 Kokiri Forest.miniusf)\n");
    }
    // THE FOLDER ROUTE LISTS THE SAME SONG (109 rows: the catalogue's 109 minis, Kokiri's sequence taken from
    // the companion ROM). Before this round Kokiri's ordinal was -1, so it was silently unaddressed and the
    // folder listed 108.
    {
      auto loaded = akseq::ui::loadN64SetFromPath(root / "Zelda64N64");
      check(loaded.ok() && loaded.value.songs.size() == 109,
            "the Zelda64 USF FOLDER lists all 109 songs (Kokiri included, not silently skipped); got " +
                std::to_string(loaded.ok() ? loaded.value.songs.size() : 0u) +
                (loaded.ok() ? "" : " (" + loaded.error.detail + ")"));
      if (loaded.ok()) {
        bool kokiriListed = false;
        for (const auto& song : loaded.value.songs) {
          if (song.title.find("Kokiri Forest") != std::string::npos) kokiriListed = true;
        }
        check(kokiriListed, "the folder's Kokiri Forest row is titled from the USF rip");
      }
    }
  }

  // ---- 3b. CONKER'S BAD FUR DAY OPENS THROUGH THE SAME SHIPPING ROUTE -----------------------------
  // The third N64 audio family (2026-11-28): a cartridge whose system is an asset directory carrying an S1
  // compact-sequence bank and an RZIP B1 control graph. The open must list its 149 sequences, name the ABI
  // "conker", pick a member that actually carries notes (member 0 is silent in the corpus) and import that
  // member with its bank through the registered `n64` driver.
  {
    std::error_code ec;
    std::filesystem::path conkerRom;
    const std::filesystem::path folder = root / "conkerN64";
    if (std::filesystem::is_directory(folder, ec)) {
      for (const auto& entry : std::filesystem::directory_iterator(folder, ec)) {
        if (!entry.is_regular_file(ec)) continue;
        std::string name = entry.path().filename().string();
        std::transform(name.begin(), name.end(), name.begin(),
                       [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        if (entry.path().extension() == ".z64" || entry.path().extension() == ".n64") {
          conkerRom = entry.path();
          break;
        }
      }
    }
    if (!conkerRom.empty()) {
      auto loaded = akseq::ui::loadN64SetFromPath(conkerRom);
      check(loaded.ok() && loaded.value.abiName == "conker" && loaded.value.songs.size() == 149,
            "the Conker ROM opens through the shipping route (abi " +
                std::string(loaded.ok() ? loaded.value.abiName : "?") + ", " +
                std::to_string(loaded.ok() ? loaded.value.songs.size() : 0u) + " songs)" +
                (loaded.ok() ? "" : " (" + loaded.error.detail + ")"));
      if (loaded.ok()) {
        const int member = akseq::ui::firstN64MemberWithNotes(loaded.value.set, loaded.value.set.abiHint);
        check(member > 0, "the first open skips the corpus's silent member 0 and names member " +
                              std::to_string(member));
        if (member > 0) {
          auto imported = akseq::ui::importN64SetSong(loaded.value.set, member, conkerRom.string());
          check(imported.ok(), "member " + std::to_string(member) +
                                   " imports through the registered n64 driver" +
                                   (imported.ok() ? "" : " (" + imported.error.detail + ")"));
          if (imported.ok()) {
            check(!imported.value.bank.articulations.empty(),
                  "the imported Conker song carries its transcoded bank (" +
                      std::to_string(imported.value.bank.articulations.size()) + " row(s))");
            check(!imported.value.sequence.tracks.empty(),
                  "the imported Conker song has model tracks (" +
                      std::to_string(imported.value.sequence.tracks.size()) + ")");
            long long notes = 0;
            for (const auto& track : imported.value.sequence.tracks) {
              for (const auto& event : track.events) {
                if (event.category == akseq::codec::akao::Category::Note) ++notes;
              }
            }
            check(notes > 0, "the imported Conker song carries notes (" + std::to_string(notes) + ")");
          }
        }
      }
    } else {
      std::printf("SKIP n64_dispatch: Conker section (no ROM under conkerN64)\n");
    }
  }

  // ---- 3c. GOLDENEYE 007 OPENS THROUGH THE SAME SHIPPING ROUTE ------------------------------------
  // The fourth N64 audio family (2026-11-28): the STOCK SDK player. Its cartridge carries a music table of
  // `1172` compact sequences plus two `B1` bank files, so the open must recognise it STRUCTURALLY, list its 63
  // songs (all 63 entries carry data), pick a member that carries notes (entry 0 is "No Music", a silent
  // control track), and import that member with its bank and its song loop through the registered `n64` driver.
  {
    std::error_code ec;
    std::filesystem::path goldenEyeRom;
    const std::filesystem::path folder = root / "goldeneye64";
    if (std::filesystem::is_directory(folder, ec)) {
      for (const auto& entry : std::filesystem::directory_iterator(folder, ec)) {
        if (!entry.is_regular_file(ec)) continue;
        const std::string extension = entry.path().extension().string();
        if (extension == ".z64" || extension == ".n64") {
          goldenEyeRom = entry.path();
          break;
        }
      }
    }
    if (!goldenEyeRom.empty()) {
      auto loaded = akseq::ui::loadN64SetFromPath(goldenEyeRom);
      check(loaded.ok() && loaded.value.abiName == "goldeneye" && loaded.value.songs.size() == 63,
            "the GoldenEye ROM opens through the shipping route (abi " +
                std::string(loaded.ok() ? loaded.value.abiName : "?") + ", " +
                std::to_string(loaded.ok() ? loaded.value.songs.size() : 0u) + " songs)" +
                (loaded.ok() ? "" : " (" + loaded.error.detail + ")"));
      if (loaded.ok()) {
        const int member = akseq::ui::firstN64MemberWithNotes(loaded.value.set, loaded.value.set.abiHint);
        check(member > 0, "the first open skips 'No Music' (member 0) and names member " +
                              std::to_string(member));
        if (member > 0) {
          auto imported = akseq::ui::importN64SetSong(loaded.value.set, member, goldenEyeRom.string());
          check(imported.ok(), "member " + std::to_string(member) +
                                   " imports through the registered n64 driver" +
                                   (imported.ok() ? "" : " (" + imported.error.detail + ")"));
          if (imported.ok()) {
            check(!imported.value.bank.articulations.empty(),
                  "the imported GoldenEye song carries its transcoded bank (" +
                      std::to_string(imported.value.bank.articulations.size()) + " row(s))");
            long long notes = 0;
            for (const auto& track : imported.value.sequence.tracks) {
              for (const auto& event : track.events) {
                if (event.category == akseq::codec::akao::Category::Note) ++notes;
              }
            }
            check(notes > 0, "the imported GoldenEye song carries notes (" + std::to_string(notes) + ")");
            check(imported.value.compactLoops.hasSongLoop,
                  "the track-local loops reached the model as one song loop (" +
                      std::to_string(imported.value.compactLoops.loopStartTick) + ".." +
                      std::to_string(imported.value.compactLoops.loopEndTick) + ", " +
                      std::to_string(imported.value.compactLoops.patternTracks) + " pattern track(s))");
          }
        }
        // THE EFFECTS ARE PART OF THE OPEN (the user's condition for the round): the set the route built carries
        // the ROM's second bank, so the effects catalogue is non-empty before any extra work.
        akseq::codec::n64::N64SfxOptions sfxOptions;
        auto effects = akseq::codec::n64::enumerateN64SoundEffects(loaded.value.set, sfxOptions);
        check(effects.ok() && effects.value.rows.size() == 261,
              "the opened set enumerates the game's 261 sound effects" +
                  (effects.ok() ? std::string() : " (" + effects.error.detail + ")"));
      }
    } else {
      std::printf("SKIP n64_dispatch: GoldenEye section (no ROM under goldeneye64)\n");
    }
  }

  // ---- 3d. BANJO-KAZOOIE OPENS THROUGH THE SAME SHIPPING ROUTE -------------------------------------
  // The fifth N64 audio family (2026-11-28, docs/223): an asset table whose 173 music entries inflate from
  // `1172` chunks to compact sequences, over two `B1` bank files. The open must recognise it structurally,
  // list its 173 songs, pick a member that carries notes (track 0 is "Blank", track 1 "Scrap"), and import
  // that member with its bank and its song loop through the registered `n64` driver.
  {
    std::error_code ec;
    std::filesystem::path banjoRom;
    const std::filesystem::path folder = root / "banjon64";
    if (std::filesystem::is_directory(folder, ec)) {
      for (const auto& entry : std::filesystem::directory_iterator(folder, ec)) {
        if (!entry.is_regular_file(ec)) continue;
        const std::string extension = entry.path().extension().string();
        if (extension == ".z64" || extension == ".n64") {
          banjoRom = entry.path();
          break;
        }
      }
    }
    if (!banjoRom.empty()) {
      auto loaded = akseq::ui::loadN64SetFromPath(banjoRom);
      check(loaded.ok() && loaded.value.abiName == "banjo-kazooie" && loaded.value.songs.size() == 173,
            "the Banjo-Kazooie ROM opens through the shipping route (abi " +
                std::string(loaded.ok() ? loaded.value.abiName : "?") + ", " +
                std::to_string(loaded.ok() ? loaded.value.songs.size() : 0u) + " songs)" +
                (loaded.ok() ? "" : " (" + loaded.error.detail + ")"));
      if (loaded.ok()) {
        const int member = akseq::ui::firstN64MemberWithNotes(loaded.value.set, loaded.value.set.abiHint);
        check(member >= 0, "the first open lands on a track that decodes to notes (track " +
                               std::to_string(member) + ")");
        if (member >= 0) {
          auto imported = akseq::ui::importN64SetSong(loaded.value.set, member, banjoRom.string());
          check(imported.ok(), "track " + std::to_string(member) +
                                   " imports through the registered n64 driver" +
                                   (imported.ok() ? "" : " (" + imported.error.detail + ")"));
          if (imported.ok()) {
            check(!imported.value.bank.articulations.empty(),
                  "the imported song carries its transcoded bank (" +
                      std::to_string(imported.value.bank.articulations.size()) + " row(s))");
            long long notes = 0;
            for (const auto& track : imported.value.sequence.tracks) {
              for (const auto& event : track.events) {
                if (event.category == akseq::codec::akao::Category::Note) ++notes;
              }
            }
            check(notes > 0, "the imported song carries notes (" + std::to_string(notes) + ")");
          }
        }
        // THE SOUND EFFECTS ARE PART OF THE OPEN: the set carries the ROM's second bank, so the effects
        // catalogue lists the game's 402 before any extra work.
        akseq::codec::n64::N64SfxOptions sfxOptions;
        auto effects = akseq::codec::n64::enumerateN64SoundEffects(loaded.value.set, sfxOptions);
        check(effects.ok() && effects.value.rows.size() == 402,
              "the opened set enumerates the game's 402 sound effects" +
                  (effects.ok() ? std::string() : " (" + effects.error.detail + ")"));
      }
    } else {
      std::printf("SKIP n64_dispatch: Banjo-Kazooie section (no ROM under banjon64)\n");
    }
  }

  // ---- 3e. DONKEY KONG 64 OPENS THROUGH THE SAME SHIPPING ROUTE ----------------------------------
  {
    std::error_code ec;
    std::filesystem::path dk64Rom;
    const std::filesystem::path folder = root / "donkeykong64";
    if (std::filesystem::is_directory(folder, ec)) {
      for (const auto& entry : std::filesystem::directory_iterator(folder, ec)) {
        if (!entry.is_regular_file(ec)) continue;
        const std::string extension = entry.path().extension().string();
        if (extension == ".z64" || extension == ".n64" || extension == ".v64") {
          dk64Rom = entry.path();
          break;
        }
      }
    }
    if (!dk64Rom.empty()) {
      auto loaded = akseq::ui::loadN64SetFromPath(dk64Rom);
      check(loaded.ok() && loaded.value.abiName == "dk64" && loaded.value.songs.size() == 174,
            "the DK64 ROM opens through the shipping route (abi " +
                std::string(loaded.ok() ? loaded.value.abiName : "?") + ", " +
                std::to_string(loaded.ok() ? loaded.value.songs.size() : 0u) + " songs)" +
                (loaded.ok() ? "" : " (" + loaded.error.detail + ")"));
      if (loaded.ok()) {
        const int member = akseq::ui::firstN64MemberWithNotes(loaded.value.set, loaded.value.set.abiHint);
        check(member >= 0, "DK64: first open lands on a track that decodes to notes (track " +
                               std::to_string(member) + ")");
        if (member >= 0) {
          auto imported = akseq::ui::importN64SetSong(loaded.value.set, member, dk64Rom.string());
          check(imported.ok(), "DK64: track " + std::to_string(member) +
                                   " imports through the registered n64 driver" +
                                   (imported.ok() ? "" : " (" + imported.error.detail + ")"));
          if (imported.ok()) {
            check(!imported.value.bank.articulations.empty(),
                  "DK64: imported song carries its transcoded bank (" +
                      std::to_string(imported.value.bank.articulations.size()) + " row(s))");
            long long notes = 0;
            for (const auto& track : imported.value.sequence.tracks) {
              for (const auto& event : track.events) {
                if (event.category == akseq::codec::akao::Category::Note) ++notes;
              }
            }
            check(notes > 0, "DK64: imported song carries notes (" + std::to_string(notes) + ")");
          }
        }
        akseq::codec::n64::N64SfxOptions sfxOptions;
        auto effects = akseq::codec::n64::enumerateN64SoundEffects(loaded.value.set, sfxOptions);
        check(effects.ok() && effects.value.rows.size() == 1126,
              "DK64: opened set enumerates all 1,126 sound effects" +
                  (effects.ok() ? std::string() : " (" + effects.error.detail + ")"));
      }
    } else {
      std::printf("SKIP n64_dispatch: DK64 section (no ROM under donkeykong64)\n");
    }
  }

  // ---- 3f. BANJO-TOOIE OPENS THROUGH THE SAME SHIPPING ROUTE -----------------------------------
  {
    std::error_code ec;
    std::filesystem::path btRom;
    const std::filesystem::path folder = root / "banjo2n64";
    if (std::filesystem::is_directory(folder, ec)) {
      for (const auto& entry : std::filesystem::directory_iterator(folder, ec)) {
        if (!entry.is_regular_file(ec)) continue;
        const std::string extension = entry.path().extension().string();
        if (extension == ".z64" || extension == ".n64" || extension == ".v64") {
          btRom = entry.path();
          break;
        }
      }
    }
    if (!btRom.empty()) {
      auto loaded = akseq::ui::loadN64SetFromPath(btRom);
      check(loaded.ok() && loaded.value.abiName == "banjo-tooie" && loaded.value.songs.size() == 200,
            "the Banjo-Tooie ROM opens through the shipping route (abi " +
                std::string(loaded.ok() ? loaded.value.abiName : "?") + ", " +
                std::to_string(loaded.ok() ? loaded.value.songs.size() : 0u) + " songs)" +
                (loaded.ok() ? "" : " (" + loaded.error.detail + ")"));
      if (loaded.ok()) {
        const int member = akseq::ui::firstN64MemberWithNotes(loaded.value.set, loaded.value.set.abiHint);
        check(member >= 0, "BT: first open lands on a track that decodes to notes (track " +
                               std::to_string(member) + ")");
        if (member >= 0) {
          auto imported = akseq::ui::importN64SetSong(loaded.value.set, member, btRom.string());
          check(imported.ok(), "BT: track " + std::to_string(member) +
                                   " imports through the registered n64 driver" +
                                   (imported.ok() ? "" : " (" + imported.error.detail + ")"));
          if (imported.ok()) {
            check(!imported.value.bank.articulations.empty(),
                  "BT: imported song carries its transcoded bank (" +
                      std::to_string(imported.value.bank.articulations.size()) + " row(s))");
            long long notes = 0;
            for (const auto& track : imported.value.sequence.tracks) {
              for (const auto& event : track.events) {
                if (event.category == akseq::codec::akao::Category::Note) ++notes;
              }
            }
            check(notes > 0, "BT: imported song carries notes (" + std::to_string(notes) + ")");
          }
        }
        akseq::codec::n64::N64SfxOptions sfxOptions;
        auto effects = akseq::codec::n64::enumerateN64SoundEffects(loaded.value.set, sfxOptions);
        check(effects.ok() && effects.value.rows.size() == 695,
              "BT: opened set enumerates all 695 sound effects" +
                  (effects.ok() ? std::string() : " (" + effects.error.detail + ")"));
      }
    } else {
      std::printf("SKIP n64_dispatch: Banjo-Tooie section (no ROM under banjo2n64)\n");
    }
  }

  // ---- 3g. SUPER SMASH BROS. 64: THE PACKED-RUN USF FOLDER ---------------------------------------
  // The rip carries its soundtrack as bare compact-MIDI blobs in the sparse ROM and no id table, so the
  // loader pins each miniUSF's selector id to the packed run position. The folder must open as 47 rows and
  // one row must import real notes; the bank is honestly absent, so no sample rows are claimed.
  {
    std::error_code ec;
    const std::filesystem::path smashDir = root / "smashbrosn64";
    if (!std::filesystem::is_directory(smashDir, ec)) {
      std::printf("SKIP n64_dispatch: Smash section (no smashbrosn64 under AKSEQ_N64_DIR)\n");
    } else {
      auto loaded = akseq::ui::loadN64SetFromPath(smashDir);
      check(loaded.ok() && loaded.value.songs.size() == 47,
            "the Smash USF folder opens through the shipping route (" +
                std::to_string(loaded.ok() ? loaded.value.songs.size() : 0u) + " songs)" +
                (loaded.ok() ? "" : " (" + loaded.error.detail + ")"));
      if (loaded.ok()) {
        int member = -1;
        for (std::size_t i = 0; i < loaded.value.songs.size(); ++i) {
          // The rip's rows carry the USF track number before the title ("06 Peach's Castle").
          if (loaded.value.songs[i].title.find("Peach's Castle") != std::string::npos) {
            member = static_cast<int>(i);
          }
        }
        check(member >= 0, "the Smash folder lists Peach's Castle");
        if (member >= 0) {
          auto imported = akseq::ui::importN64SetSong(loaded.value.set, member, smashDir.string());
          check(imported.ok(), "Peach's Castle imports through the registered n64 driver" +
                                   (imported.ok() ? "" : " (" + imported.error.detail + ")"));
          if (imported.ok()) {
            long long peak = 0;
            if (imported.value.n64NativeBank) {
              for (const auto& nativeSample : imported.value.n64NativeBank->samples) {
                for (const std::int16_t value : nativeSample.pcm) {
                  peak = std::max<long long>(peak, value < 0 ? -static_cast<long long>(value) : value);
                }
              }
            }
            check(peak > 1000, "the rebuilt bank carries decoded PCM (peak " + std::to_string(peak) + ")");
            long long notes = 0;
            for (const auto& track : imported.value.sequence.tracks) {
              for (const auto& event : track.events) {
                if (event.category == akseq::codec::akao::Category::Note) ++notes;
              }
            }
            check(notes > 0, "Peach's Castle carries notes (" + std::to_string(notes) + ")");
          }
        }
      }
    }
  }

  // ---- 4b. ALL RAREWARE .miniusf SETS OPEN & IMPORT THROUGH THE SHIPPING ROUTE -------------------
  {
    std::error_code ec;
    const auto checkUsfSingle = [&](const std::filesystem::path& path, const char* expectedAbi,
                                    int expectedIndex, const char* label) {
      if (!std::filesystem::is_regular_file(path, ec)) {
        std::printf("SKIP n64_dispatch: %s (missing %s)\n", label, path.string().c_str());
        return;
      }
      auto loaded = akseq::ui::loadN64SetFromPath(path);
      check(loaded.ok() && loaded.value.singleSong && loaded.value.songs.size() == 1,
            std::string(label) + ": picked .miniusf opens as 1 song" +
                (loaded.ok() ? "" : " (" + loaded.error.detail + ")"));
      if (!loaded.ok()) return;
      check(loaded.value.abiName == expectedAbi,
            std::string(label) + ": ABI is " + expectedAbi + " (got " + loaded.value.abiName + ")");
      if (expectedIndex >= 0) {
        check(loaded.value.songs.front().sequenceIndex == expectedIndex,
              std::string(label) + ": mapped sequenceIndex == " + std::to_string(expectedIndex) +
                  " (got " + std::to_string(loaded.value.songs.front().sequenceIndex) + ")");
      }
      auto imported = akseq::ui::importN64SetSong(
          loaded.value.set, loaded.value.songs.front().sequenceIndex, path.string());
      check(imported.ok(), std::string(label) + ": imports via registered n64 driver" +
                               (imported.ok() ? "" : " (" + imported.error.detail + ")"));
      if (imported.ok()) {
        check(!imported.value.bank.articulations.empty(),
              std::string(label) + ": imported song carries transcoded bank (" +
                  std::to_string(imported.value.bank.articulations.size()) + " rows)");
        long long notes = 0;
        for (const auto& track : imported.value.sequence.tracks) {
          for (const auto& event : track.events) {
            if (event.category == akseq::codec::akao::Category::Note) ++notes;
          }
        }
        check(notes > 0, std::string(label) + ": imported song has notes (" + std::to_string(notes) + ")");
      }
    };

    checkUsfSingle(root / "DonkeyKong64" / "002 DK Rap.miniusf", "dk64", 74, "DK64 USF 002 DK Rap");
    checkUsfSingle(root / "DonkeyKong64" / "043 Frantic Factory.miniusf", "dk64", -1,
                   "DK64 USF 043 Frantic Factory");
    checkUsfSingle(root / "goldeneye64" / "101 Dam.miniusf", "goldeneye", 9, "GoldenEye USF 101 Dam");
    checkUsfSingle(root / "banjon64" / "002 Main Title.miniusf", "banjo-kazooie", 8,
                   "Banjo-Kazooie USF 002 Main Title");
    checkUsfSingle(root / "banjo2n64" / "an evil plan.miniusf", "banjo-tooie", -1,
                   "Banjo-Tooie USF an evil plan");
    checkUsfSingle(root / "conkerN64" / "sparse01.miniusf", "conker", -1, "Conker USF sparse01");

    const std::filesystem::path dkDir = root / "DonkeyKong64";
    if (std::filesystem::is_directory(dkDir, ec)) {
      auto loaded = akseq::ui::loadN64SetFromPath(dkDir);
      check(loaded.ok() && loaded.value.songs.size() > 140,
            "DK64 USF folder opens with >140 songs (got " +
                std::to_string(loaded.ok() ? loaded.value.songs.size() : 0u) + ")" +
                (loaded.ok() ? "" : " (" + loaded.error.detail + ")"));
    }
  }

  std::printf("\nn64_dispatch: %s (%d failure(s))\n", gFailures == 0 ? "PASS" : "FAIL", gFailures);
  return gFailures == 0 ? 0 : 1;
}
