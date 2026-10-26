// Akao Sequencer — the ActRaiser / ActRaiser 2 CARTRIDGE sound-effect gate (docs/132 §9.2).
//
// What it asserts:
//   * each stock image yields its own effect collection, identified by content (never by file name);
//   * every listed row resolves to a real ROM offset inside the image, with a walked length;
//   * every listed effect builds a synthetic `.spc` that DECODES through the ordinary N-SPC reader
//     with notes -- the same acceptance bar the music route uses;
//   * the MUSIC table is untouched by the effect reader (its count and index space);
//   * an image whose layout is not this reader's yields zero rows and a named refusal.
//
// FIXTURE-GATED: exits 3 (CTest SKIP) when ActRaiser1and2/ is absent, like ninspc_spc.

#include "akseq/codec/snes/ninspc_actr_rom.h"
#include "akseq/codec/snes/ninspc_actr_sfx.h"
#include "akseq/codec/snes/ninspc_spc.h"

#include <cstdio>
#include <filesystem>
#include <set>
#include <string>
#include <vector>

namespace fs = std::filesystem;
using namespace akseq;
using codec::snes::NinSpcActrRomProbe;
using codec::snes::NinSpcActrRomSfx;
using codec::snes::NinSpcProfile;
using codec::snes::buildNinSpcActrRomSfxSpc;
using codec::snes::decodeNinSpcSpc;
using codec::snes::listNinSpcActrRomSoundEffects;
using codec::snes::ninSpcActrRomSongCount;
using codec::snes::probeNinSpcActrRom;

namespace {

int failures = 0;
FILE* g_log = nullptr;  // NOLINT

void logLine(const std::string& text) {
    if (g_log == nullptr) {
#ifdef _WIN32
        fopen_s(&g_log, "ninspc_actr_sfx.log", "w");
#else
        g_log = std::fopen("ninspc_actr_sfx.log", "w");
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

[[nodiscard]] std::size_t noteCount(const codec::akao::Sequence& seq) {
    std::size_t n = 0;
    for (const auto& track : seq.tracks) {
        for (const auto& e : track.events) {
            if (e.category == codec::akao::Category::Note) ++n;
        }
    }
    return n;
}

}  // namespace

int main() {
#ifdef AKSEQ_ACTRAISER_DIR
    const fs::path root = AKSEQ_ACTRAISER_DIR;
    struct Game {
        const char* romName;
        NinSpcProfile profile;
    };
    const Game games[] = {
        {"1/ActRaiser (USA).sfc", NinSpcProfile::QuintetActR},
        {"2/ActRaiser 2 (USA).sfc", NinSpcProfile::QuintetActR2},
    };
    for (const Game& game : games) {
        const std::vector<std::uint8_t> rom = readBytes(root / game.romName);
        if (rom.empty()) {
            logLine(std::string("SKIP (no ") + game.romName + ")");
            continue;
        }
        const std::string label = game.romName;
        const NinSpcActrRomProbe probe = probeNinSpcActrRom(rom);
        if (!probe.isActRaiserRom) {
            logLine(label + ": probe refused: " + probe.reason);
        }
        const auto effects = listNinSpcActrRomSoundEffects(rom, game.profile);
        logLine(label + ": effects listed " + std::to_string(effects.size()));
        check(!effects.empty(), label + ": the cartridge yields its sound effects");
        check(ninSpcActrRomSongCount(game.profile) ==
                  (game.profile == NinSpcProfile::QuintetActR ? 19u : 15u),
              label + ": the MUSIC table is untouched by the effect reader");

        std::set<int> indexes;
        std::size_t built = 0;
        std::size_t withNotes = 0;
        for (const NinSpcActrRomSfx& effect : effects) {
            check(indexes.insert(effect.index).second, label + ": effect indexes are unique");
            check(effect.profile == game.profile, label + ": an effect names its own profile");
            check(!effect.addressIsAram, label + ": an effect row's address is a cartridge offset");
            check(effect.romOffset < rom.size(), label + ": an effect address is inside the image");
            check(effect.length > 0 && effect.romOffset + effect.length <= rom.size(),
                  label + ": an effect length is inside the image");
            const auto image = buildNinSpcActrRomSfxSpc(rom, game.profile, effect.index);
            if (!image.ok()) {
                logLine(label + ": effect " + std::to_string(effect.index) +
                        ": build refused: " + image.error.detail);
                continue;
            }
            ++built;
            // THE IMAGE MUST BE BOOTABLE, not only decodable: the user's "why aren't you extracting
            // them to SPC and using Mesen". The header's execution state is measured from the
            // fixtures (PC $045A/SP $CF in an ActRaiser snapshot; all FF4 rips sit at PC $10ED/SP
            // $CD): 0x25/0x26 = PC, 0x2B = SP. The old oracle emitted PC=0, so Mesen started the
            // SPC at address 0 and every "bootable" image was silent (a 10 s capture of this very
            // image showed only the static DSP block, no writes and no KON).
            if (built == 1) {
                const bool boots = image.value[0x25] == 0x00 && image.value[0x26] == 0x04 &&
                                   image.value[0x2b] == 0xcf;
                check(boots,
                      label + ": the emitted image boots at the driver's reset PC $0400, SP $CF "
                              "(not PC 0, which is silent)");
            }
            const auto song = decodeNinSpcSpc(image.value);
            if (!song.ok()) {
                logLine(label + ": effect " + std::to_string(effect.index) +
                        ": decode refused: " + song.error.detail);
                continue;
            }
            const std::size_t notes = noteCount(song.value.sequence);
            if (notes > 0) ++withNotes;
            check(notes > 0, label + ": effect " + std::to_string(effect.index) +
                                 " decodes with notes");
        }
        logLine(label + ": built " + std::to_string(built) + "/" + std::to_string(effects.size()) +
                ", with notes " + std::to_string(withNotes));
        if (!effects.empty()) {
            check(built == effects.size(), label + ": EVERY listed effect assembles");
            check(withNotes == effects.size(), label + ": EVERY listed effect decodes with notes");
        }

        // THE NEGATIVE: a truncated image lists nothing rather than inventing rows.
        if (rom.size() > 0x8000) {
            const std::vector<std::uint8_t> tiny(rom.begin(), rom.begin() + 0x4000);
            check(listNinSpcActrRomSoundEffects(tiny, game.profile).empty(),
                  label + ": a truncated image lists no effects");
            const auto refused = buildNinSpcActrRomSfxSpc(tiny, game.profile, 0);
            check(!refused.ok() && !refused.error.detail.empty(),
                  label + ": a truncated image refuses an effect build with a reason");
        }
    }
    logLine(failures == 0 ? "PASS" : "FAILURES: " + std::to_string(failures));
    std::fprintf(stderr, failures == 0 ? "PASS\n" : "FAIL (%d)\n", failures);
    return failures == 0 ? 0 : 1;
#else
    std::fprintf(stderr, "skip: no ActRaiser fixture directory was configured\n");
    return 3;
#endif
}
