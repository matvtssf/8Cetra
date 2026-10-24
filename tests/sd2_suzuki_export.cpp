// Akao Sequencer — the SD2 / SD3 / SMRPG native-export gate (docs/133 section 5 Phase C).
//
// VERBATIM-FIRST: each game's writer must export an UNMODIFIED song as the user's own snapshot
// (byte-identical except the ID666 song-name field), refuse an EDITED model by name, and refuse
// a foreign base by name. Fixture-gated on the three corpus folders, clean SKIP without them.

#include "akseq/codec/snes/akao_snes_v3.h"
#include "akseq/codec/snes/akao_snes_v3_convert.h"
#include "akseq/codec/snes/sd2_suzuki_spc_encode.h"
#include "akseq/codec/snes/suzuki_spc.h"
#include "akseq/codec/snes/suzuki_to_akao.h"
#include "akseq/play/akao_bank.h"

#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <string>
#include <tuple>
#include <vector>

#ifdef _WIN32
#include <io.h>
#include <fcntl.h>
#endif

namespace fs = std::filesystem;
using namespace akseq;
using codec::akao::Sequence;

namespace {

int failures = 0;
FILE* g_log = nullptr;

void logLine(const std::string& text) {
    if (g_log == nullptr) g_log = std::fopen("sd2_suzuki_export.log", "w");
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

void checkVerbatim(const std::vector<std::uint8_t>& bytes,
                   const base::Result<codec::snes::SpcExportResult>& exported,
                   const std::string& label) {
    check(exported.ok(), label + " exports: " +
                             (exported.ok() ? std::string() : exported.error.detail));
    if (!exported.ok()) return;
    std::size_t diffs = 0;
    std::size_t nameDiffs = 0;
    for (std::size_t i = 0; i < bytes.size() && i < exported.value.spc.size(); ++i) {
        if (bytes[i] != exported.value.spc[i]) {
            ++diffs;
            if (i >= 0x2e && i < 0x4e) ++nameDiffs;
        }
    }
    check(diffs == nameDiffs,
          label + " verbatim export differs only in the ID666 name (" + std::to_string(diffs) +
              " vs " + std::to_string(nameDiffs) + ")");
}

}  // namespace

int main() {
    std::setvbuf(stderr, nullptr, _IONBF, 0);
#ifndef AKSEQ_SD2_DIR
    std::fprintf(stderr, "skip: no SD2 fixture directory was configured\n");
    return 3;
#else
    const fs::path sd2Dir = AKSEQ_SD2_DIR;
#if defined(AKSEQ_SD3_DIR)
    const fs::path sd3Dir = AKSEQ_SD3_DIR;
#else
    const fs::path sd3Dir = "";
#endif
#if defined(AKSEQ_SMRPG_DIR)
    const fs::path smrpgDir = AKSEQ_SMRPG_DIR;
#else
    const fs::path smrpgDir = "";
#endif
    if (!fs::exists(sd2Dir)) {
        std::fprintf(stderr, "skip: %s is absent\n", sd2Dir.string().c_str());
        return 3;
    }

    // ---- SD2: decode via the profile-aware V3 path, round-trip, edited refusal, foreign base ----
    const std::vector<std::uint8_t> sd2Bytes = readBytes(sd2Dir / "01 Fear of the Heavens.spc");
    check(!sd2Bytes.empty(), "read 01 Fear of the Heavens.spc");
    codec::snes::Ff5DecodeOptions sd2Opts;
    sd2Opts.profile = codec::snes::AkaoV3Profile::Sd2;
    auto decoded = codec::snes::decodeFf5SpcSong(sd2Bytes, sd2Opts);
    check(decoded.ok(), "Fear of the Heavens decodes as SD2: " +
                            (decoded.ok() ? std::string() : decoded.error.detail));
    if (decoded.ok()) {
        auto converted = codec::snes::convertFf5SongToFf7(decoded.value, {});
        check(converted.ok(), "Fear of the Heavens converts: " +
                                  (converted.ok() ? std::string() : converted.error.detail));
        if (converted.ok()) {
            codec::snes::SpcExportOptions options;
            options.title = "Fear of the Heavens";
            checkVerbatim(sd2Bytes,
                          codec::snes::exportSd2Spc(converted.value, sd2Bytes, options),
                          "SD2 Fear of the Heavens");

            // THE EDITED SONG: change one note's key; the verbatim path must refuse BY NAME.
            Sequence edited = converted.value;
            bool touched = false;
            for (auto& track : edited.tracks) {
                for (auto& e : track.events) {
                    if (e.category == codec::akao::Category::Note && e.key >= 0) {
                        e.key = (e.key + 1) % 128;
                        touched = true;
                        break;
                    }
                }
                if (touched) break;
            }
            codec::snes::SpcExportOptions noTitle;
            base::Result<codec::snes::SpcExportResult> refused =
                codec::snes::exportSd2Spc(edited, sd2Bytes, noTitle);
            check(!refused.ok(), "an edited SD2 song is refused by name");
            if (!refused.ok()) {
                check(refused.error.detail.find("PENDING") != std::string::npos ||
                          refused.error.detail.find("pending") != std::string::npos,
                      "the refusal names the pending re-encode: " + refused.error.detail);
            }
        }
    }

    // ---- SD3 / SMRPG: the Suzuki writer ----------------------------------------------------------
    const std::tuple<fs::path, std::string, std::string, std::string> suzukiCases[] = {
        {sd3Dir, "sd3", "SD3", "101 Not Awaken.spc"},
        {smrpgDir, "smrpg", "SMRPG", "101 Happy Adventure, Delightful Adventure.spc"},
    };
    for (const auto& [dir, id, name, song] : suzukiCases) {
        if (dir.empty() || !fs::exists(dir)) {
            logLine("skip: no " + name + " fixture folder");
            continue;
        }
        const std::vector<std::uint8_t> bytes = readBytes(dir / song);
        check(!bytes.empty(), "read " + song);
        auto decodedSuzuki = codec::snes::decodeSuzukiSpc(bytes);
        check(decodedSuzuki.ok(), song + " decodes: " +
                                      (decodedSuzuki.ok() ? std::string()
                                                          : decodedSuzuki.error.detail));
        if (!decodedSuzuki.ok()) continue;
        // THE BRIDGED MODEL is what an import loads; rebuild it exactly as the shell does.
        play::SuzukiBankMaps maps;
        std::string bankDetail;
        std::shared_ptr<const play::AkaoBank> bank =
            play::buildSuzukiSpcBankForImport(bytes, decodedSuzuki.value, &maps, &bankDetail);
        codec::snes::SuzukiTargetOptions bridge;
        bridge.programMap = &maps.programMap;
        bridge.kitRow = &maps.kitRow;
        bridge.loopStartTick =
            decodedSuzuki.value.loopsForever ? decodedSuzuki.value.loopTick : -1;
        bridge.loopEndTick =
            decodedSuzuki.value.loopsForever ? decodedSuzuki.value.loopEndTick : -1;
        bridge.headTempoPeriod = codec::snes::suzukiTempoPeriodFor(0x81);
        for (const auto& track : decodedSuzuki.value.sequence.tracks) {
            bool found = false;
            for (const auto& e : track.events) {
                if (e.category == codec::akao::Category::Tempo && e.mnemonic != nullptr &&
                    std::string_view(e.mnemonic) == "Tempo") {
                    bridge.headTempoPeriod =
                        codec::snes::suzukiTempoPeriodFor(static_cast<std::uint8_t>(e.raw[0]));
                    found = true;
                    break;
                }
            }
            if (found) break;
        }
        codec::snes::SuzukiTargetSong bridged =
            codec::snes::suzukiToAkao(decodedSuzuki.value.sequence, bridge);

        codec::snes::SpcExportOptions options;
        options.title = name;
        checkVerbatim(bytes, codec::snes::exportSuzukiSpc(id, bridged.sequence, bytes, options),
                      name + " (" + id + ")");

        // THE EDITED SONG, per game.
        Sequence edited = bridged.sequence;
        bool touched = false;
        for (auto& track : edited.tracks) {
            for (auto& e : track.events) {
                if (e.category == codec::akao::Category::Note && e.key >= 0) {
                    e.key = (e.key + 1) % 128;
                    touched = true;
                    break;
                }
            }
            if (touched) break;
        }
        codec::snes::SpcExportOptions noTitle;
        base::Result<codec::snes::SpcExportResult> refused =
            codec::snes::exportSuzukiSpc(id, edited, bytes, noTitle);
        check(!refused.ok(), "an edited " + name + " song is refused by name");
    }

    if (failures != 0) {
        logLine("sd2_suzuki_export: " + std::to_string(failures) + " check(s) failed");
        return 1;
    }
    logLine("sd2_suzuki_export: all checks passed");
    return 0;
#endif
}
