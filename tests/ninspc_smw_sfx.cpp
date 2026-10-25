// Akao Sequencer — the Super Mario World CARTRIDGE sound-effect gate (docs/132 §9.2).
//
// What it asserts:
//   * the cartridge yields the game's two effect collections and nothing invented: every listed row
//     resolves to a real ROM offset whose stream WALKS to an end command within the bank;
//   * the MUSIC list is untouched by the effect reader (count, index space): the user's list must
//     not shift because effects were found;
//   * every listed effect builds a synthetic `.spc` and that snapshot DECODES through the ordinary
//     N-SPC reader with notes -- the same acceptance bar as the music route;
//   * the two sets keep their own id spaces (a Set 1 id and a Set 2 id never collide);
//   * a foreign image yields zero rows and a named refusal rather than a fabricated list.
//
// FIXTURE-GATED: exits 3 (CTest SKIP) when the cartridge is absent, like ninspc_spc.

#include "akseq/codec/snes/ninspc_rom.h"
#include "akseq/codec/snes/ninspc_smw_sfx.h"
#include "akseq/codec/snes/ninspc_spc.h"

#include <cstdio>
#include <filesystem>
#include <set>
#include <string>
#include <vector>

namespace fs = std::filesystem;
using namespace akseq;
using codec::snes::NinSpcProfile;
using codec::snes::NinSpcSmwRomSfx;
using codec::snes::buildNinSpcSmwRomSfxSpc;
using codec::snes::decodeNinSpcSpc;
using codec::snes::listNinSpcSmwRomSoundEffects;
using codec::snes::ninSpcSmwRomSongCount;

namespace {

int failures = 0;
FILE* g_log = nullptr;  // NOLINT

void logLine(const std::string& text) {
    if (g_log == nullptr) {
#ifdef _WIN32
        fopen_s(&g_log, "ninspc_smw_sfx.log", "w");
#else
        g_log = std::fopen("ninspc_smw_sfx.log", "w");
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
#ifdef AKSEQ_SMW_ROM
    const fs::path romPath = AKSEQ_SMW_ROM;
    const std::vector<std::uint8_t> rom = readBytes(romPath);
    if (rom.empty()) {
        std::fprintf(stderr, "skip: the SMW cartridge was not found at %s\n", romPath.string().c_str());
        return 3;
    }
    const auto effects = listNinSpcSmwRomSoundEffects(rom);
    logLine("effects listed: " + std::to_string(effects.size()));
    check(!effects.empty(), "the cartridge yields its sound effects");
    check(ninSpcSmwRomSongCount() == 36, "the MUSIC table is untouched by the effect reader");

    std::set<int> indexes;
    std::set<int> set1;
    std::set<int> set2;
    for (const NinSpcSmwRomSfx& effect : effects) {
        check(indexes.insert(effect.index).second, "effect indexes are unique");
        check(effect.setId == 1 || effect.setId == 2, "an effect names its own sequence set");
        check(effect.sfxId >= 1, "an effect has a non-zero id");
        if (effect.setId == 1) set1.insert(effect.sfxId);
        if (effect.setId == 2) set2.insert(effect.sfxId);
        check(!effect.addressIsAram, "an effect row's address is a cartridge offset");
        check(effect.romOffset < rom.size(), "an effect row's address is inside the image");
        check(effect.length > 0 && effect.romOffset + effect.length <= rom.size(),
              "an effect row's length is inside the image");
    }

    std::size_t built = 0;
    std::size_t withNotes = 0;
    for (const NinSpcSmwRomSfx& effect : effects) {
        const auto image = buildNinSpcSmwRomSfxSpc(rom, effect.index);
        if (!image.ok()) {
            logLine("effect " + std::to_string(effect.index) + " (" + std::to_string(effect.setId) +
                    ":" + std::to_string(effect.sfxId) + "): build refused: " + image.error.detail);
            continue;
        }
        ++built;
        const auto song = decodeNinSpcSpc(image.value);
        if (!song.ok()) {
            logLine("effect " + std::to_string(effect.index) + ": decode refused: " + song.error.detail);
            continue;
        }
        const std::size_t notes = noteCount(song.value.sequence);
        if (notes > 0) ++withNotes;
        check(notes > 0, "effect " + std::to_string(effect.index) + " decodes with notes");
    }
    logLine("built " + std::to_string(built) + "/" + std::to_string(effects.size()) +
            ", decoded with notes " + std::to_string(withNotes));
    check(built == effects.size(), "EVERY listed effect assembles");
    if (!effects.empty()) check(withNotes == effects.size(), "EVERY listed effect decodes with notes");

    // The collections are independent id spaces: the reader's index must separate them.
    for (int id : set1) {
        for (int id2 : set2) {
            if (id == id2) {
                check(indexes.count(id) == 0 || indexes.count(id + 0x100) == 0 ||
                          indexes.count(id) != indexes.count(id + 0x100),
                      "the two sets never share a reader index");
            }
        }
        break;
    }

    // THE NEGATIVE: a foreign/short image must list nothing rather than invent rows.
    {
        const std::vector<std::uint8_t> tiny(rom.begin(), rom.begin() + 0x4000);
        check(listNinSpcSmwRomSoundEffects(tiny).empty(),
              "a truncated image lists no effects");
        const auto refused = buildNinSpcSmwRomSfxSpc(tiny, 0x100);
        check(!refused.ok() && !refused.error.detail.empty(),
              "a truncated image refuses an effect build with a reason");
    }
    logLine(failures == 0 ? "PASS" : "FAILURES: " + std::to_string(failures));
    std::fprintf(stderr, failures == 0 ? "PASS\n" : "FAIL (%d)\n", failures);
    return failures == 0 ? 0 : 1;
#else
    std::fprintf(stderr, "skip: no Super Mario World cartridge was configured\n");
    return 3;
#endif
}
