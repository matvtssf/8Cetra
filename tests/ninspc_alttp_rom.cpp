// Akao Sequencer — The Legend of Zelda: A Link to the Past cartridge gate (music + SFX).
//
// Asserts:
//   * Foreign/truncated buffers are refused cleanly by `probeNinSpcAlttpRom` and `probeNinSpcCart`.
//   * Stock USA ROM probes as `NinSpcCartGame::Alttp` ("alttp").
//   * All 33 unique music songs (Banks 1..3) assemble, decode as `NinSpcProfile::Alttp` with notes,
//     build non-empty S-DSP banks, and representative songs from all 3 banks roundtrip via
//     `exportNinSpcSpc("alttp", ...)`.
//   * All 116 primary resident sound effects (11 Set 1 + 54 Set 2 + 51 Set 3) list with real
//     cartridge offsets and assemble/decode as `NinSpcProfile::Alttp` with companion-voice chains
//     merged into multi-track songs and silent vol=0 delays preserved as rests.
//
// FIXTURE-GATED: exits 3 (CTest SKIP) when the ROM is absent.

#include "akseq/codec/snes/ninspc_alttp_rom.h"
#include "akseq/codec/snes/ninspc_cart.h"
#include "akseq/codec/snes/ninspc_spc.h"
#include "akseq/codec/snes/ninspc_spc_encode.h"
#include "akseq/play/akao_bank.h"

#include <cstdio>
#include <filesystem>
#include <set>
#include <string>
#include <vector>

namespace fs = std::filesystem;
using namespace akseq;
using codec::snes::NinSpcCartGame;
using codec::snes::NinSpcCartProbe;
using codec::snes::NinSpcProfile;
using codec::snes::buildNinSpcAlttpRomSfxSpc;
using codec::snes::buildNinSpcCartSfxSpc;
using codec::snes::buildNinSpcCartSongSpc;
using codec::snes::decodeNinSpcSpc;
using codec::snes::exportNinSpcSpc;
using codec::snes::listNinSpcAlttpRomSoundEffects;
using codec::snes::listNinSpcCartSongs;
using codec::snes::listNinSpcCartSoundEffects;
using codec::snes::ninSpcAlttpRomSongCount;
using codec::snes::ninSpcCartDriverId;
using codec::snes::probeNinSpcAlttpRom;
using codec::snes::probeNinSpcCart;

namespace {

int g_failures = 0;

void check(bool ok, const std::string& what) {
    if (!ok) {
        ++g_failures;
        std::fprintf(stderr, "FAIL: %s\n", what.c_str());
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
    if (size <= 0) {
        std::fclose(f);
        return bytes;
    }
    bytes.resize(static_cast<std::size_t>(size));
    const std::size_t got = std::fread(bytes.data(), 1, bytes.size(), f);
    std::fclose(f);
    if (got != bytes.size()) bytes.clear();
    return bytes;
}

[[nodiscard]] int firstTempoOperand(const codec::akao::Sequence& seq) {
    const codec::akao::Event* best = nullptr;
    for (const auto& track : seq.tracks) {
        for (const auto& e : track.events) {
            if (e.category == codec::akao::Category::Tempo && e.mnemonic != nullptr &&
                std::string_view(e.mnemonic) == "Tempo" && e.operandBytes >= 1 &&
                (best == nullptr || e.tick < best->tick)) {
                best = &e;
            }
        }
    }
    return best != nullptr ? static_cast<int>(best->raw[0]) : -1;
}

}  // namespace

int main() {
    // 1. Foreign / truncated buffers refused cleanly.
    {
        std::vector<std::uint8_t> tiny(1024, 0xAA);
        check(!probeNinSpcAlttpRom(tiny).isAlttpRom, "tiny buffer refused by ALttP probe");
        check(probeNinSpcCart(tiny).game == NinSpcCartGame::None, "tiny buffer refused by cart");

        std::vector<std::uint8_t> zeros(0x100000, 0x00);
        const auto zp = probeNinSpcAlttpRom(zeros);
        check(!zp.isAlttpRom && !zp.reason.empty(), "zero ROM refused with reason");
        check(listNinSpcAlttpRomSoundEffects(zeros).empty(), "zero ROM yields no SFX");
        check(!buildNinSpcAlttpRomSfxSpc(zeros, 0x0101).ok(), "zero ROM SFX build fails");
    }

#ifndef AKSEQ_ALTTP_ROM
    std::printf("SKIP: AKSEQ_ALTTP_ROM not defined\n");
    return 3;
#else
    const fs::path romPath(AKSEQ_ALTTP_ROM);
    std::error_code ec;
    if (!fs::exists(romPath, ec)) {
        std::printf("SKIP: ALttP ROM not present at %s\n", romPath.string().c_str());
        return 3;
    }
    const std::vector<std::uint8_t> rom = readBytes(romPath);
    check(rom.size() == 0x100000, "ALttP USA ROM is 1 MiB");

    // 2. Probe via façade.
    const NinSpcCartProbe probe = probeNinSpcCart(rom);
    check(probe.game == NinSpcCartGame::Alttp, "cart probes as Alttp");
    check(probe.profile == NinSpcProfile::Alttp, "cart profile is Alttp");
    check(std::string(ninSpcCartDriverId(probe.game)) == "alttp", "driver id is 'alttp'");

    // 3. All 33 unique music songs.
    const auto songs = listNinSpcCartSongs(rom, probe);
    check(songs.size() == 33, "33 unique ALttP songs listed");
    check(ninSpcAlttpRomSongCount() == 33, "song table count is 33");

    int songsDecoded = 0;
    int banksBuilt = 0;
    for (std::size_t i = 0; i < songs.size(); ++i) {
        const auto spc = buildNinSpcCartSongSpc(rom, probe, static_cast<int>(i));
        if (!spc.ok()) {
            check(false, "song " + std::to_string(i) + " (" + songs[i].title +
                             ") build failed: " + spc.error.detail);
            continue;
        }
        const auto decoded = decodeNinSpcSpc(spc.value);
        if (!decoded.ok()) {
            check(false, "song " + std::to_string(i) + " (" + songs[i].title +
                             ") decode failed: " + decoded.error.detail);
            continue;
        }
        check(decoded.value.probe.profile == NinSpcProfile::Alttp,
              "song " + std::to_string(i) + " profile is Alttp");
        check(decoded.value.sequence.noteCount > 0,
              "song " + std::to_string(i) + " has notes");
        check(!decoded.value.sequence.headTempoPeriod.has_value(),
              "song " + std::to_string(i) + " preserves stream $E7 tempo (no head override)");
        if (i == 1) {
            const int tOp = firstTempoOperand(decoded.value.sequence);
            check(tOp == 0x1C, "Overworld first Tempo operand is 0x1C (got " +
                                   std::to_string(tOp) + ")");
        } else if (i == 6) {
            const int tOp = firstTempoOperand(decoded.value.sequence);
            check(tOp == 0x15, "Kakariko first Tempo operand is 0x15 (got " +
                                   std::to_string(tOp) + ")");
        } else if (i == 29) {
            const int tOp = firstTempoOperand(decoded.value.sequence);
            check(tOp == 0x31, "Prince of Darkness first Tempo operand is 0x31 (got " +
                                   std::to_string(tOp) + ")");
        }
        ++songsDecoded;

        std::string bankDetail;
        const auto bank = play::buildNinSpcBankForImport(spc.value, decoded.value, &bankDetail);
        if (bank != nullptr && !bank->empty()) {
            ++banksBuilt;
        } else {
            check(false, "song " + std::to_string(i) + " (" + songs[i].title +
                             ") bank empty: " + bankDetail);
        }

        // Export roundtrip check on one song from each bank: 0 (Bank 1), 15 (Bank 2), 30 (Bank 3).
        if (i == 0 || i == 15 || i == 30) {
            codec::snes::SpcExportOptions opts;
            const auto exp = exportNinSpcSpc("alttp", decoded.value.sequence, spc.value, opts);
            check(exp.ok(), "song " + std::to_string(i) + " export roundtrip ok: " +
                                exp.error.detail);
        }
    }
    check(songsDecoded == 33, "all 33 songs decoded");
    check(banksBuilt == 33, "all 33 songs built non-empty S-DSP banks");

    // 4. All 116 primary resident sound effects (companion sub-voices merged into multi-track songs).
    auto activeTrackCount = [](const codec::akao::Sequence& seq) {
        int count = 0;
        for (const auto& t : seq.tracks) {
            for (const auto& e : t.events) {
                if (e.category == codec::akao::Category::Note) {
                    ++count;
                    break;
                }
            }
        }
        return count;
    };
    auto firstNoteTick = [](const codec::akao::Track& t) -> int {
        for (const auto& e : t.events) {
            if (e.category == codec::akao::Category::Note) return e.tick;
        }
        return -1;
    };

    const auto sfxRows = listNinSpcCartSoundEffects(rom, probe);
    check(sfxRows.size() == 116, "116 primary ALttP SFX listed (got " +
                                     std::to_string(sfxRows.size()) + ")");
    std::set<int> seenIds;
    int sfxPerSet[4] = {0, 0, 0, 0};
    int sfxDecoded = 0;
    for (const auto& row : sfxRows) {
        check(seenIds.insert(row.index).second, "unique SFX index " + std::to_string(row.index));
        const int setId = row.index / 256;
        if (setId >= 1 && setId <= 3) ++sfxPerSet[setId];
        check(!row.addressIsAram && row.address > 0 && row.address < rom.size() && row.length > 0,
              "SFX " + std::to_string(row.index) + " has real ROM offset/length");

        const auto spc = buildNinSpcCartSfxSpc(rom, probe, row.index);
        if (!spc.ok()) {
            check(false, "SFX " + std::to_string(row.index) + " build failed: " +
                             spc.error.detail);
            continue;
        }
        const auto decoded = decodeNinSpcSpc(spc.value);
        if (!decoded.ok()) {
            check(false, "SFX " + std::to_string(row.index) + " decode failed: " +
                             decoded.error.detail);
            continue;
        }
        check(decoded.value.probe.profile == NinSpcProfile::Alttp,
              "SFX " + std::to_string(row.index) + " profile is Alttp");
        check(decoded.value.sequence.noteCount > 0,
              "SFX " + std::to_string(row.index) + " has notes");
        const int sfxTempo = firstTempoOperand(decoded.value.sequence);
        check(sfxTempo == 0x38, "SFX " + std::to_string(row.index) +
                                    " tempo operand is 0x38 (got " + std::to_string(sfxTempo) +
                                    ")");
        const int active = activeTrackCount(decoded.value.sequence);
        const int endTick =
            decoded.value.sequence.tracks.empty() ? -1 : decoded.value.sequence.tracks[0].endTick;
        const bool loops =
            !decoded.value.sequence.tracks.empty() && decoded.value.sequence.tracks[0].loops;
        if (row.index == 0x0101) {
            check(active == 2, "SFX 1:01 has 2 active tracks (got " + std::to_string(active) + ")");
            check(endTick == 291, "SFX 1:01 endTick == 291 (got " + std::to_string(endTick) + ")");
            check(loops, "SFX 1:01 loops");
        } else if (row.index == 0x0109) {
            check(active == 2, "SFX 1:09 has 2 active tracks (got " + std::to_string(active) + ")");
            check(endTick == 579, "SFX 1:09 endTick == 579 (got " + std::to_string(endTick) + ")");
            check(loops, "SFX 1:09 loops");
        } else if (row.index == 0x0202) {
            check(active == 1, "SFX 2:02 has 1 active track (got " + std::to_string(active) + ")");
            check(endTick == 13, "SFX 2:02 endTick == 13 (got " + std::to_string(endTick) + ")");
        } else if (row.index == 0x020D) {
            check(active == 2, "SFX 2:0D has 2 active tracks (got " + std::to_string(active) + ")");
            check(endTick == 51, "SFX 2:0D endTick == 51 (got " + std::to_string(endTick) + ")");
        } else if (row.index == 0x030F) {
            check(active == 5, "SFX 3:0F has 5 active tracks (got " + std::to_string(active) + ")");
            check(endTick == 162, "SFX 3:0F endTick == 162 (got " + std::to_string(endTick) + ")");
        } else if (row.index == 0x031B) {
            check(active == 2, "SFX 3:1B (with 3:3A) has 2 active tracks (got " +
                                   std::to_string(active) + ")");
            check(endTick == 134, "SFX 3:1B endTick == 134 (got " + std::to_string(endTick) + ")");
            const int v2Start = decoded.value.sequence.tracks.size() > 1
                                    ? firstNoteTick(decoded.value.sequence.tracks[1])
                                    : -1;
            check(v2Start == 14, "SFX 3:3A companion first note at tick 14 (got " +
                                     std::to_string(v2Start) + ")");
        } else if (row.index == 0x032E) {
            check(active == 3, "SFX 3:2E (with 3:35/3:34) has 3 active tracks (got " +
                                   std::to_string(active) + ")");
            check(endTick == 192, "SFX 3:2E endTick == 192 (got " + std::to_string(endTick) + ")");
        }
        ++sfxDecoded;
    }
    check(sfxPerSet[1] == 11, "Set 1 has 11 primary SFX (got " + std::to_string(sfxPerSet[1]) + ")");
    check(sfxPerSet[2] == 54, "Set 2 has 54 primary SFX (got " + std::to_string(sfxPerSet[2]) + ")");
    check(sfxPerSet[3] == 51, "Set 3 has 51 primary SFX (got " + std::to_string(sfxPerSet[3]) + ")");
    check(sfxDecoded == 116, "all 116 primary SFX decoded");

    std::printf("ALttP gate: %d/33 songs (%d banks), %d/116 SFX (sets %d/%d/%d), %d failure(s)\n",
                songsDecoded, banksBuilt, sfxDecoded, sfxPerSet[1], sfxPerSet[2], sfxPerSet[3],
                g_failures);
    return g_failures == 0 ? 0 : 1;
#endif
}
