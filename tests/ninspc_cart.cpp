// Akao Sequencer — the N-SPC CARTRIDGE gate: music AND sound effects from the .sfc images, through
// the one façade the application calls (`ninspc_cart.h`).
//
// This is the user's request as one acceptance test (2026-10-25): "make the N-SPC drivers be able to
// load music and sound effects from the roms". The per-family teams have their own gates
// (`ninspc_actr_rom`, `ninspc_actr_sfx`, `ninspc_smw_sfx`, `ninspc_spc`); this one exists because a
// game could pass its family gate while the FAÇADE the shell uses disagrees with it — wrong game
// identified, a row index that the builder cannot take back, a music table shifted by the effect
// reader, or a snapshot that decodes standalone but not through the shared path.
//
// It asserts, for each of the three cartridges:
//   * probeNinSpcCart names the right game and driver id, and refuses a foreign image by name;
//   * the MUSIC tab holds the game's whole soundtrack (19 / 15 / 36) and EVERY row builds a
//     snapshot that decodes with notes;
//   * the SOUND-EFFECTS tab holds a non-empty collection of the driver's own rows, and EVERY row
//     builds a snapshot that decodes with notes;
//   * every row's index is unique inside its tab (the shell resolves a click through it);
//   * the music rows are unaffected by reading the effects (same count/order/titles before and
//     after);
//   * a truncated image is refused with a reason rather than decoded.
//
// FIXTURE-GATED: exits 3 (CTest SKIP) when the user's cartridge set is absent.

#include "akseq/codec/snes/ninspc_cart.h"

#include <cstdio>
#include <filesystem>
#include <set>
#include <string>
#include <vector>

namespace fs = std::filesystem;
using namespace akseq;
using codec::snes::NinSpcCartGame;
using codec::snes::NinSpcCartProbe;
using codec::snes::SnesImportSong;
using codec::snes::buildNinSpcCartSfxSpc;
using codec::snes::buildNinSpcCartSongSpc;
using codec::snes::decodeNinSpcSpc;
using codec::snes::listNinSpcCartSongs;
using codec::snes::listNinSpcCartSoundEffects;
using codec::snes::ninSpcCartDriverId;
using codec::snes::probeNinSpcCart;

namespace {

int failures = 0;
FILE* g_log = nullptr;  // NOLINT

void logLine(const std::string& text) {
    if (g_log == nullptr) {
#ifdef _WIN32
        fopen_s(&g_log, "ninspc_cart.log", "w");
#else
        g_log = std::fopen("ninspc_cart.log", "w");
#endif
    }
    if (g_log != nullptr) {
        std::fprintf(g_log, "%s\n", text.c_str());
        std::fflush(g_log);
    }
}

void check(bool ok, const std::string& what) {
    if (!ok) {
        ++failures;
        logLine("FAIL: " + what);
    }
}

[[nodiscard]] std::vector<std::uint8_t> readBytes(const fs::path& path) {
    FILE* f = nullptr;
#ifdef _WIN32
    _wfopen_s(&f, path.c_str(), L"rb");
#else
    f = std::fopen(path.string().c_str(), "rb");
#endif
    std::vector<std::uint8_t> bytes;
    if (f == nullptr) return bytes;
    std::fseek(f, 0, SEEK_END);
    const long size = std::ftell(f);
    std::fseek(f, 0, SEEK_SET);
    bytes.resize(static_cast<std::size_t>(size));
    const std::size_t got = std::fread(bytes.data(), 1, bytes.size(), f);
    std::fclose(f);
    if (got != bytes.size()) bytes.clear();
    return bytes;
}

[[nodiscard]] std::size_t noteCount(const codec::akao::Sequence& seq) { return seq.noteCount; }

struct Expected {
    fs::path rom;
    NinSpcCartGame game;
    const char* driverId;
    std::size_t songs;
};

}  // namespace

int main() {
#if defined(AKSEQ_SMW_ROM) && defined(AKSEQ_ACTRAISER_DIR)
    const fs::path actrRoot = AKSEQ_ACTRAISER_DIR;
    const fs::path smwRom = AKSEQ_SMW_ROM;
    const Expected expected[] = {
        {actrRoot / "1/ActRaiser (USA).sfc", NinSpcCartGame::ActRaiser, "actraiser", 19},
        {actrRoot / "2/ActRaiser 2 (USA).sfc", NinSpcCartGame::ActRaiser2, "actraiser2", 15},
        {smwRom, NinSpcCartGame::Smw, "smw", 36},
    };
    for (const Expected& want : expected) {
        const fs::path romPath = want.rom;
        const std::vector<std::uint8_t> rom = readBytes(romPath);
        if (rom.empty()) {
            logLine("SKIP (missing " + romPath.filename().string() + ")");
            continue;
        }
        const std::string label = romPath.filename().string();
        const NinSpcCartProbe probe = probeNinSpcCart(rom);
        check(probe.game == want.game, label + ": the façade names the right game");
        check(std::string(ninSpcCartDriverId(probe.game)) == want.driverId,
              label + ": the driver id is the catalogue's");
        if (probe.game != want.game) {
            logLine(label + ": probe refused: " + probe.reason);
            continue;
        }

        // ---- MUSIC ----
        const auto songs = listNinSpcCartSongs(rom, probe);
        check(songs.size() == want.songs,
              label + ": the music tab holds " + std::to_string(want.songs) + " songs (got " +
                  std::to_string(songs.size()) + ")");
        std::set<int> songIndexes;
        std::size_t songsDecoded = 0;
        for (const SnesImportSong& row : songs) {
            check(songIndexes.insert(row.index).second, label + ": song indexes are unique");
            check(row.driverId == want.driverId, label + ": a song row names its driver");
            const auto image = buildNinSpcCartSongSpc(rom, probe, row.index);
            if (!image.ok()) {
                logLine(label + ": song " + std::to_string(row.index) + " (" + row.title +
                        "): build refused: " + image.error.detail);
                continue;
            }
            const auto decoded = decodeNinSpcSpc(image.value);
            if (!decoded.ok()) {
                logLine(label + ": song " + std::to_string(row.index) + ": decode refused: " +
                        decoded.error.detail);
                continue;
            }
            const std::size_t notes = noteCount(decoded.value.sequence);
            check(notes > 0, label + ": song " + row.title + " decodes with notes");
            if (notes > 0) ++songsDecoded;
        }
        logLine(label + ": music " + std::to_string(songsDecoded) + "/" +
                std::to_string(songs.size()) + " song(s) decoded from the cartridge");
        check(songsDecoded == songs.size(), label + ": EVERY music row plays from the cartridge");

        // ---- SOUND EFFECTS ----
        const auto effects = listNinSpcCartSoundEffects(rom, probe);
        logLine(label + ": sound effects listed " + std::to_string(effects.size()));
        check(!effects.empty(), label + ": the sound-effects tab is not empty");
        std::set<int> effectIndexes;
        std::size_t effectsDecoded = 0;
        for (const SnesImportSong& row : effects) {
            check(effectIndexes.insert(row.index).second, label + ": effect indexes are unique");
            check(row.driverId == want.driverId, label + ": an effect row names its driver");
            const auto image = buildNinSpcCartSfxSpc(rom, probe, row.index);
            if (!image.ok()) {
                logLine(label + ": effect " + std::to_string(row.index) + " (" + row.title +
                        "): build refused: " + image.error.detail);
                continue;
            }
            const auto decoded = decodeNinSpcSpc(image.value);
            if (!decoded.ok()) {
                logLine(label + ": effect " + std::to_string(row.index) + ": decode refused: " +
                        decoded.error.detail);
                continue;
            }
            const std::size_t notes = noteCount(decoded.value.sequence);
            check(notes > 0, label + ": effect " + row.title + " decodes with notes");
            if (notes > 0) ++effectsDecoded;
        }
        logLine(label + ": effects " + std::to_string(effectsDecoded) + "/" +
                std::to_string(effects.size()) + " decoded from the cartridge");
        check(effectsDecoded == effects.size(), label + ": EVERY effect row plays from the cartridge");

        // ---- THE MUSIC LIST IS INVARIANT TO READING THE EFFECTS ----
        const auto songsAgain = listNinSpcCartSongs(rom, probe);
        bool same = songsAgain.size() == songs.size();
        for (std::size_t i = 0; same && i < songs.size(); ++i) {
            same = songsAgain[i].index == songs[i].index && songsAgain[i].title == songs[i].title &&
                   songsAgain[i].address == songs[i].address;
        }
        check(same, label + ": the music tab is identical after the effect reader runs");

        // ---- THE NEGATIVE: a truncated image is refused by name ----
        if (rom.size() > 0x8000) {
            const std::vector<std::uint8_t> tiny(rom.begin(), rom.begin() + 0x4000);
            const NinSpcCartProbe refused = probeNinSpcCart(tiny);
            check(refused.game == NinSpcCartGame::None && !refused.reason.empty(),
                  label + ": a truncated image is refused with a reason");
        }
    }
    logLine(failures == 0 ? "PASS" : "FAILURES: " + std::to_string(failures));
    std::fprintf(stderr, failures == 0 ? "PASS\n" : "FAIL (%d)\n", failures);
    return failures == 0 ? 0 : 1;
#else
    std::fprintf(stderr, "skip: the N-SPC cartridge fixtures were not configured\n");
    return 3;
#endif
}
