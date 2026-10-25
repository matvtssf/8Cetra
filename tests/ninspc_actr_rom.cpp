// Akao Sequencer — the ActRaiser / ActRaiser 2 CARTRIDGE music gate (docs/132 §9).
//
// What it asserts, and why each check is the one that matters:
//   * the probe IDENTIFIES each stock USA image by its own bytes (driver + layout anchors), and
//     refuses a non-ActRaiser image by name rather than decoding it;
//   * the song table's count and order are the fixtures' (19 for ActRaiser, 15 for ActRaiser 2);
//   * EVERY song assembles from the cartridge ALONE and decodes with notes -- the acceptance test
//     the SMW route learned to use (a base a few bytes off validates and then decodes garbage);
//   * the decoded song is the SAME song the snapshot decodes: notes, track count and end tick are
//     compared against the fixture `.spc` where the fixture exists, because "it decodes" is not the
//     same claim as "it is the song".
//
// FIXTURE-GATED: exits 3 (CTest SKIP) when ActRaiser1and2/ is absent, like ninspc_spc.

#include "akseq/codec/snes/ninspc_actr_rom.h"
#include "akseq/codec/snes/ninspc_spc.h"

#include <cstdio>
#include <filesystem>
#include <string>
#include <vector>

namespace fs = std::filesystem;
using namespace akseq;
using codec::snes::NinSpcActrRomProbe;
using codec::snes::NinSpcProfile;
using codec::snes::NinSpcSong;
using codec::snes::buildNinSpcActrRomSpc;
using codec::snes::decodeNinSpcSpc;
using codec::snes::ninSpcActrRomSong;
using codec::snes::ninSpcActrRomSongCount;
using codec::snes::probeNinSpcActrRom;

namespace {

int failures = 0;
FILE* g_log = nullptr;  // NOLINT: fopen is fine for a scratch log

void logLine(const std::string& text) {
    if (g_log == nullptr) {
#ifdef _WIN32
        fopen_s(&g_log, "ninspc_actr_rom.log", "w");
#else
        g_log = std::fopen("ninspc_actr_rom.log", "w");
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

struct Stats {
    std::size_t tracks = 0;
    std::size_t notes = 0;
    std::int32_t endTick = 0;
};

[[nodiscard]] Stats statsOf(const codec::akao::Sequence& seq) {
    Stats s;
    s.tracks = seq.tracks.size();
    s.notes = seq.noteCount;
    for (const auto& track : seq.tracks) {
        if (track.endTick > s.endTick) s.endTick = track.endTick;
    }
    return s;
}

// The fixture snapshot for one song, when the user's set is present. The name is the table's own
// title, which is the fixture file name without its extension.
[[nodiscard]] fs::path fixtureFor(const fs::path& dir, const char* title) {
    return dir / (std::string(title) + ".spc");
}

}  // namespace

int main() {
#ifdef AKSEQ_ACTRAISER_DIR
    const fs::path root = AKSEQ_ACTRAISER_DIR;
    struct Game {
        const char* romName;
        const char* spcDir;
        NinSpcProfile profile;
        std::size_t expectedSongs;
    };
    const Game games[] = {
        {"1/ActRaiser (USA).sfc", "1", NinSpcProfile::QuintetActR, 19},
        {"2/ActRaiser 2 (USA).sfc", "2", NinSpcProfile::QuintetActR2, 15},
    };
    for (const Game& game : games) {
        const std::vector<std::uint8_t> rom = readBytes(root / game.romName);
        if (rom.empty()) {
            logLine(std::string("SKIP (no ") + game.romName + ")");
            continue;
        }
        const std::string label = std::string(game.romName);
        const NinSpcActrRomProbe probe = probeNinSpcActrRom(rom);
        check(probe.isActRaiserRom, label + ": the stock cartridge is claimed by the probe");
        check(probe.profile == game.profile, label + ": the probe names the right profile");
        check(probe.reason.empty() || probe.isActRaiserRom,
              label + ": a refusal carries a reason");
        if (!probe.isActRaiserRom) {
            logLine(label + ": probe refused: " + probe.reason);
            continue;
        }
        check(ninSpcActrRomSongCount(game.profile) == game.expectedSongs,
              label + ": the song table is the fixtures' count");
        check(probe.songCount == game.expectedSongs, label + ": the probe resolves every song row");

        std::size_t decoded = 0;
        std::size_t fromFixture = 0;
        std::size_t matchedFixture = 0;
        for (std::size_t i = 0; i < ninSpcActrRomSongCount(game.profile); ++i) {
            const auto& row = ninSpcActrRomSong(game.profile, i);
            const auto built = buildNinSpcActrRomSpc(rom, probe, i);
            if (!built.ok()) {
                logLine(label + ": song " + std::to_string(i) + " (" + row.title +
                        "): assemble refused: " + built.error.detail);
                continue;
            }
            const auto song = decodeNinSpcSpc(built.value);
            if (!song.ok()) {
                logLine(label + ": song " + std::to_string(i) + " (" + row.title +
                        "): decode refused: " + song.error.detail);
                continue;
            }
            ++decoded;
            const Stats romStats = statsOf(song.value.sequence);
            check(romStats.notes > 0, label + ": " + row.title + " decodes with notes");

            // THE SAME SONG, NOT MERELY A DECODE. Compare against the fixture snapshot when it is
            // present; a ROM route that produced a different song would pass a notes>0 check.
            const fs::path fixture = fixtureFor(root / game.spcDir, row.title);
            if (!fs::exists(fixture)) continue;
            ++fromFixture;
            const std::vector<std::uint8_t> spc = readBytes(fixture);
            const auto ref = decodeNinSpcSpc(spc);
            if (!ref.ok()) continue;
            const Stats refStats = statsOf(ref.value.sequence);
            const bool same = romStats.notes == refStats.notes &&
                              romStats.tracks == refStats.tracks &&
                              romStats.endTick == refStats.endTick;
            check(same, label + ": " + row.title +
                            " is the fixture's song (notes " + std::to_string(romStats.notes) +
                            " vs " + std::to_string(refStats.notes) + ")");
            if (same) ++matchedFixture;
        }
        logLine(label + ": decoded " + std::to_string(decoded) + " song(s); fixture parity " +
                std::to_string(matchedFixture) + "/" + std::to_string(fromFixture));
        check(decoded == ninSpcActrRomSongCount(game.profile),
              label + ": EVERY listed song assembles and decodes");
        if (fromFixture > 0) {
            check(matchedFixture == fromFixture, label + ": every fixture song matches its decode");
        }
    }

    // THE NEGATIVE: a cartridge that is not this layout must be refused, not guessed at.
    {
        const std::vector<std::uint8_t> other = readBytes(root / "2/ActRaiser 2 (USA).sfc");
        if (!other.empty()) {
            // Truncate the image so the anchors cannot be complete: a refusal, by name.
            std::vector<std::uint8_t> tiny(other.begin(), other.begin() + 0x4000);
            const NinSpcActrRomProbe probe = probeNinSpcActrRom(tiny);
            check(!probe.isActRaiserRom && !probe.reason.empty(),
                  "a truncated image is refused with a reason");
        }
    }
    logLine(failures == 0 ? "PASS" : "FAILURES: " + std::to_string(failures));
    std::fprintf(stderr, failures == 0 ? "PASS\n" : "FAIL (%d)\n", failures);
    return failures == 0 ? 0 : 1;
#else
    std::fprintf(stderr, "skip: no ActRaiser fixture directory was configured\n");
    return 3;  // CTest maps 3 to SKIPPED via SKIP_RETURN_CODE
#endif
}
