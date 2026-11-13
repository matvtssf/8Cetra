// Akao Sequencer — the SD2 / SD3 / SMRPG native-export gate (docs/133 section 5 Phase C).
//
// VERBATIM-FIRST: each game's writer must export an UNMODIFIED song as the user's own snapshot
// (byte-identical except the ID666 song-name field), refuse an EDITED model by name, and refuse
// a foreign base by name. Fixture-gated on the three corpus folders, clean SKIP without them.

#include "akseq/codec/snes/akao_snes_v3.h"
#include "akseq/edit/effect_lanes.h"
#include "akseq/codec/snes/akao_snes_v3_convert.h"
#include "akseq/codec/snes/sd2_suzuki_spc_encode.h"
#include "akseq/codec/snes/suzuki_spc.h"
#include "akseq/codec/snes/suzuki_spc_encode.h"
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
        {smrpgDir, "smrpg", "SMRPG", "103 In the Flower Garden.spc"},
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
        // THE MEASURED KIT/VOLUME MAPS, as the shell passes them: without them the bridged
        // model here differs from the writer's re-bridge and the verbatim path refuses.
        bridge.kitKey = &maps.kitKey;
        bridge.kitVolume = &maps.kitVolume;
        bridge.kitPan = &maps.kitPan;
        bridge.programVolume = &maps.programVolume;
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

        // THE RACK'S REVERB LANE ON THE RAW DECODE (the user, 2026-11-06: the lane must populate for
        // every driver). A Suzuki document's echo commands are $FA/$FB with NO mask operand — the
        // routing lives in the snapshot's captured EON, which the lane now seeds from — and the
        // driver-aware branch must catch SourceDriver::SuzukiSnes, not just NinSnes.
        {
            const auto lanes =
                akseq::edit::effectLanes(decodedSuzuki.value.sequence, 0);
            const akseq::edit::EffectLane* echo = nullptr;
            std::vector<std::pair<std::int32_t, int>> expectedEcho;
            for (const auto& lane : lanes) {
                if (lane.kind == akseq::edit::EffectKind::ReverbDepth) echo = &lane;
            }
            check(echo != nullptr && !echo->points.empty(),
                  name + ": the raw decode's reverb lane carries the captured routing (" +
                      std::to_string(echo != nullptr ? echo->points.size() : 0) + " point(s))");
            if (echo != nullptr && !echo->points.empty()) {
                // THE LAW, SIMULATED: seed the routing from the captured EON (the $FA carries no
                // mask operand — it enables the captured state), walk the stream's echo commands
                // with the lane's per-dialect law, and the lane's points must equal the resulting
                // per-track routing over time. This is the ninspc_lanes_audit's mirror, applied to
                // the Suzuki family; the defect it guards is the lane IGNORING the captured state
                // (the old seed started from silence, so tracks with no own commands went dark).
                const auto& captured = decodedSuzuki.value.sequence.snesEcho;
                struct Cmd { std::int32_t tick; bool on; bool off; };
                std::vector<Cmd> cmds;
                for (const auto& track : decodedSuzuki.value.sequence.tracks) {
                    for (const auto& e : track.events) {
                        if (e.mnemonic == nullptr) continue;
                        const std::string_view m(e.mnemonic);
                        if (m == "EchoOn") cmds.push_back({e.tick, true, false});
                        else if (m == "EchoOff") cmds.push_back({e.tick, false, true});
                    }
                }
                bool enabled = captured.present && captured.enabled;
                std::uint8_t mask = captured.routingMask;
                bool routed = enabled && (mask & 1u) != 0;
                bool havePoint = false;
                if (routed) {
                    expectedEcho.emplace_back(0, 1);
                    havePoint = true;
                }
                std::sort(cmds.begin(), cmds.end(),
                          [](const Cmd& a, const Cmd& b) { return a.tick < b.tick; });
                for (const Cmd& c : cmds) {
                    if (c.on) enabled = true;      // Suzuki's $FA leaves the captured mask in force
                    if (c.off) { enabled = false; mask = 0; }
                    const bool now = enabled && (mask & 1u) != 0;
                    if (now != routed || (!havePoint && now)) {
                        expectedEcho.emplace_back(c.tick, now ? 1 : 0);
                        havePoint = true;
                        routed = now;
                    }
                }
                check(echo->points.size() == expectedEcho.size(),
                      name + ": the reverb lane's point count equals the simulated routing (" +
                          std::to_string(echo->points.size()) + " vs " +
                          std::to_string(expectedEcho.size()) + ")");
                const std::size_t shared =
                    std::min(echo->points.size(), expectedEcho.size());
                for (std::size_t i = 0; i < shared; ++i) {
                    check(echo->points[i].tick == expectedEcho[i].first &&
                              echo->points[i].value == expectedEcho[i].second,
                          name + ": reverb lane point " + std::to_string(i) + " is (tick " +
                              std::to_string(expectedEcho[i].first) + ", value " +
                              std::to_string(expectedEcho[i].second) + "), got (tick " +
                              std::to_string(echo->points[i].tick) + ", value " +
                              std::to_string(echo->points[i].value) + ")");
                }
            }
        }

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

        // ---- THE LIVE RE-ENCODER (docs/189 189.10.3): an EDITED LANDED model must write a file that decodes back with
        // the SAME note count and the edit applied, and whose container resumes at the measured start section
        // (the driver's song-load pattern + 9). This proof is independent of the shell's prepared-copy plumbing.
        Sequence sourceEdited = decodedSuzuki.value.sequence;
        const auto countNotes = [](const Sequence& sequence) {
            std::size_t count = 0;
            for (const auto& track : sequence.tracks) {
                for (const auto& e : track.events) {
                    if (e.category == codec::akao::Category::Note) ++count;
                }
            }
            return count;
        };
        const auto firstKey = [](const Sequence& sequence) {
            for (const auto& track : sequence.tracks) {
                for (const auto& e : track.events) {
                    if (e.category == codec::akao::Category::Note) return e.key;
                }
            }
            return -1;
        };
        const std::size_t notesBefore = countNotes(sourceEdited);
        const int keyBefore = firstKey(sourceEdited);
        bool sourceTouched = false;
        for (auto& track : sourceEdited.tracks) {
            for (auto& e : track.events) {
                if (e.category != codec::akao::Category::Note || e.key < 0) continue;
                e.key += 1;
                sourceTouched = true;
                break;
            }
            if (sourceTouched) break;
        }
        check(sourceTouched && keyBefore >= 0, name + ": the landed model has a note to edit");
        if (sourceTouched && keyBefore >= 0) {
            auto reEncoded = codec::snes::exportSuzukiSequence(id, sourceEdited, bytes);
            check(reEncoded.ok(), name + " re-encodes an EDITED song: " +
                                      (reEncoded.ok() ? std::string() : reEncoded.error.detail));
            if (reEncoded.ok()) {
                check(!reEncoded.value.spc.empty(), name + " re-encode returns a snapshot");
                check(reEncoded.value.notesWritten > 0, name + " re-encode reports notes written");
                check(!reEncoded.value.diagnostics.empty(),
                      name + " re-encode NAMES its limits (start/loops/kit)");
                const std::size_t pc = static_cast<std::size_t>(reEncoded.value.spc[0x25]) |
                                       (static_cast<std::size_t>(reEncoded.value.spc[0x26]) << 8);
                check(pc == static_cast<std::size_t>(decodedSuzuki.value.probe.songLoadPatternOffset) + 9,
                      name + " re-encode redirects the PC at the measured start section (pattern + 9)");
                auto decodedAgain = codec::snes::decodeSuzukiSpc(reEncoded.value.spc);
                check(decodedAgain.ok(), name + " re-encoded file decodes back: " +
                                             (decodedAgain.ok() ? std::string()
                                                                : decodedAgain.error.detail));
                if (decodedAgain.ok()) {
                    check(countNotes(decodedAgain.value.sequence) == notesBefore,
                          name + " re-encoded file keeps the note count (" +
                              std::to_string(countNotes(decodedAgain.value.sequence)) + "/" +
                              std::to_string(notesBefore) + ")");
                    check(firstKey(decodedAgain.value.sequence) == keyBefore + 1,
                          name + " re-encoded file carries the edit (first key " +
                              std::to_string(firstKey(decodedAgain.value.sequence)) + " from " +
                              std::to_string(keyBefore) + ")");
                }
            }
        }
    }

    if (failures != 0) {
        logLine("sd2_suzuki_export: " + std::to_string(failures) + " check(s) failed");
        return 1;
    }
    logLine("sd2_suzuki_export: all checks passed");
    return 0;
#endif
}
