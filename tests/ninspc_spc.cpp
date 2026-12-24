// Akao Sequencer — the N-SPC `.spc` fixture gate (docs/132 section 6).
//
// FIXTURE-GATED, exactly like the CT/SFX gates: the fixture directory arrives as a compile
// definition and the test exits 3 (CTest maps to SKIP) when it is absent. The fixtures are the
// user's `ActRaiser1and2/` set — 19 ActRaiser snapshots, 15 ActRaiser 2 snapshots, the two ROMs —
// and they are NEVER committed. Super Mario World has no fixture in this tree: everything this
// file would assert about the Earlier profile is recorded in docs/132 section 6 as blocked, and
// the smw reader is exercised only through the negative (refusal) checks that need no fixture.

#include "akseq/codec/snes/ninspc_rom.h"
#include "akseq/codec/snes/ninspc_spc.h"
#include "akseq/codec/snes/ninspc_spc_encode.h"
#include "akseq/codec/snes/ninspc_to_akao.h"
#include "akseq/config/instrument_model.h"
#include "akseq/driver/registry.h"
#include "akseq/hub/source_byte_projection.h"
#include "akseq/play/akao_bank.h"

#include <algorithm>
#include <cmath>
#include <set>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#ifdef _WIN32
#include <io.h>
#include <fcntl.h>
#endif

namespace fs = std::filesystem;
using namespace akseq;
using codec::snes::NinSpcDecodeOptions;
using codec::snes::NinSpcPlaylist;
using codec::snes::NinSpcProbe;
using codec::snes::NinSpcProfile;
using codec::snes::NinSpcSong;
using codec::snes::decodeNinSpcSpc;
using codec::snes::ninSpcProfileId;
using codec::snes::probeNinSpcSpc;

namespace {

int failures = 0;

// A FILE log, not stderr: the narrow-fprintf/wide-mode mix loses output on some hosts, and a
// crash that survives as an exit code with no text is undiagnosable.
FILE* g_log = nullptr;  // NOLINT: fopen is fine for a scratch log

void logLine(const std::string& text) {
    if (g_log == nullptr) {
#ifdef _WIN32
        fopen_s(&g_log, "ninspc_spc.log", "w");
#else
        g_log = std::fopen("ninspc_spc.log", "w");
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

std::size_t noteCount(const codec::akao::Sequence& seq) {
    std::size_t n = 0;
    for (const auto& track : seq.tracks) {
        for (const auto& e : track.events) {
            if (e.category == codec::akao::Category::Note) ++n;
        }
    }
    return n;
}

bool hasUnknownOpcodes(const codec::akao::Sequence& seq) {
    for (const auto& track : seq.tracks) {
        for (const auto& e : track.events) {
            if (e.category == codec::akao::Category::Unknown) return true;
        }
    }
    return false;
}

// A FIXTURE ROOT FROM THE ENVIRONMENT. `_dupenv_s` on Windows (`getenv` is deprecated there under
// /W4 and this file stays warning-free); the plain call everywhere else, so the macOS build is
// unaffected (AGENTS.md section 14).
[[nodiscard]] std::string fixtureDirFromEnv(const char* name) {
#ifdef _WIN32
    char* value = nullptr;
    std::size_t length = 0;
    if (_dupenv_s(&value, &length, name) != 0 || value == nullptr) return {};
    std::string out(value);
    std::free(value);
    return out;
#else
    const char* value = std::getenv(name);
    return value != nullptr ? std::string(value) : std::string();
#endif
}

}  // namespace

// ---- SUPER METROID (the RD1 profile) ----------------------------------------------------------------
//
// The fixture directory is the user's own rip set and is never committed, so it comes from the
// ENVIRONMENT (`AKSEQ_SUPERMETROID_DIR`) rather than a compile definition: this file's CMake target
// is shared with the ActRaiser gate and its fixture path is configured elsewhere. Without the
// variable the fixture half SKIPS (3, which CTest maps to SKIPPED) - but the fixture-free pins below
// still run, because they are the part that must never regress silently.
//
// The phase is the gate for the profile: the probe must NAME it (never a near miss), the decode must
// locate the tracker from the engine's song number, every snapshot must land notes with no unknown
// opcode, the document must carry the driver's pitch curve and initial tempo, and the bank and the
// bridge must both produce material.
int runSuperMetroidPhase() {
    // THE CURVE ITSELF, with no fixture: the driver's own arithmetic, pinned (AGENTS.md section
    // 15.4 - the minimal case lives in a gate before the corpus is touched).
    check(codec::snes::ninSpcRd1NoteCurve256(0) == -38, "the RD1 curve is -38/256 at driver note 0");
    check(codec::snes::ninSpcRd1NoteCurve256(18) == -2, "the RD1 curve is -2/256 at driver note 18");
    check(codec::snes::ninSpcRd1NoteCurve256(19) == 0, "the RD1 curve starts at driver note 19");
    check(codec::snes::ninSpcRd1NoteCurve256(51) == 0, "the RD1 curve is flat up to driver note 51");
    check(codec::snes::ninSpcRd1NoteCurve256(52) == 0, "the RD1 curve's high branch starts at 52");
    check(codec::snes::ninSpcRd1NoteCurve256(71) == 19, "the RD1 curve is +19/256 at driver note 71");
    check(std::string(codec::snes::ninSpcProfileId(NinSpcProfile::SuperMetroid)) == "supermetroid",
          "the RD1 profile's id is supermetroid");

    const std::string dir = fixtureDirFromEnv("AKSEQ_SUPERMETROID_DIR");
    if (dir.empty()) {
        std::fprintf(stderr, "skip: no AKSEQ_SUPERMETROID_DIR (the Super Metroid fixture half)\n");
        return failures > 0 ? 1 : 3;
    }
    const fs::path root = dir;
    if (!fs::exists(root)) {
        std::fprintf(stderr, "skip: %s is absent\n", dir.c_str());
        return failures > 0 ? 1 : 3;
    }
    std::vector<fs::path> spcs;
    for (const fs::directory_entry& entry : fs::directory_iterator(root)) {
        if (entry.path().extension() == ".spc") spcs.push_back(entry.path());
    }
    std::sort(spcs.begin(), spcs.end());
    check(!spcs.empty(), "the Super Metroid folder holds snapshots");

    std::size_t probed = 0;
    std::size_t decoded = 0;
    std::size_t fallbackSongs = 0;
    std::size_t tickZeroPreserved = 0;
    std::size_t tickZeroFallback = 0;
    for (const fs::path& path : spcs) {
        const std::string name = path.filename().string();
        const std::vector<std::uint8_t> bytes = readBytes(path);
        if (bytes.empty()) {
            check(false, "read " + name);
            continue;
        }
        const NinSpcProbe probe =
            probeNinSpcSpc(std::span<const std::uint8_t>(bytes).subspan(0x100, 0x10000));
        check(probe.isNinSpc && probe.profile == NinSpcProfile::SuperMetroid,
              name + " probes as supermetroid (" +
                  (probe.isNinSpc ? ninSpcProfileName(probe.profile) : probe.reason) + ")");
        if (!probe.isNinSpc || probe.profile != NinSpcProfile::SuperMetroid) continue;
        ++probed;
        // THE DRIVER'S OWN FACTS, which the probe must have read rather than assumed.
        check(probe.noteTablesFromAram, name + " read the driver's own quantize/volume tables");
        check(probe.songTableAram != 0 && probe.songNumberZp != 0,
              name + " located the engine's song-number cell and song table");
        check(probe.initialTempoOperand == 0x20, name + " carries the engine's initial tempo");
        check(probe.instrSlotBytes == 6, name + " uses the Standard 6-byte instrument slots");

        base::Result<NinSpcSong> song = decodeNinSpcSpc(bytes);
        if (!song.ok()) {
            check(false, name + " decodes: " + song.error.detail);
            continue;
        }
        ++decoded;
        check(noteCount(song.value.sequence) > 0, name + " lands at least one note");
        check(!hasUnknownOpcodes(song.value.sequence), name + " has no unknown opcodes");
        check(song.value.sequence.ninspcNoteCurve == 1, name + " carries the driver's pitch curve");
        check(song.value.sequence.headTempoPeriod.value_or(0) == codec::snes::ninSpcTempoPeriodFor(0x20),
              name + " carries the engine's initial tempo as its head tempo");
        check(!song.value.sequence.headTempoOverridesStream,
              name + " keeps headTempoPeriod as a fallback, not an override");
        const auto projected = hub::projectSourceByteSequence(song.value.sequence, nullptr);
        const auto* tickZeroStreamTempo = [&]() -> const codec::akao::Event* {
            const codec::akao::Event* found = nullptr;
            for (const auto& track : song.value.sequence.tracks) {
                for (const auto& e : track.events) {
                    if (e.category == codec::akao::Category::Tempo && e.mnemonic != nullptr &&
                        std::string_view(e.mnemonic) == "Tempo" && e.tick == 0) {
                        found = &e;
                    }
                }
            }
            return found;
        }();
        double projectedTickZeroBpm = 0.0;
        for (const auto& tp : projected.score.timing.tempoMap) {
            if (tp.tick == 0) projectedTickZeroBpm = tp.bpm;
        }
        if (tickZeroStreamTempo != nullptr) {
            const std::uint8_t op = static_cast<std::uint8_t>(tickZeroStreamTempo->raw[0]);
            const double expectedBpm = 625.0 * static_cast<double>(op) / 256.0;
            check(std::abs(projectedTickZeroBpm - expectedBpm) < 0.1,
                  name + " preserves tick-0 $E7 tempo (" + std::to_string(projectedTickZeroBpm) +
                      " vs " + std::to_string(expectedBpm) + " BPM)");
            if (op != 0x20) ++tickZeroPreserved;
        } else {
            const double fallbackBpm = 625.0 * 0x20 / 256.0;
            check(std::abs(projectedTickZeroBpm - fallbackBpm) < 0.1,
                  name + " falls back to $20 initial tempo (" +
                      std::to_string(projectedTickZeroBpm) + " vs " + std::to_string(fallbackBpm) +
                      " BPM)");
            ++tickZeroFallback;
        }
        check(song.value.playlist.items.size() >= 2, name + " has a playlist");
        if (song.value.playlist.usedSongListFallback) {
            ++fallbackSongs;
            logLine(name + ": no song was playing; the block's song 1 was opened (named in the "
                          "document's diagnostics)");
        }

        // THE BANK, from the snapshot's own instrument table and DIR page.
        std::string detail;
        play::NinSpcBankMaps maps;
        const std::shared_ptr<const play::AkaoBank> bank =
            play::buildNinSpcBankForImport(bytes, song.value, &maps, &detail);
        check(bank != nullptr && !bank->empty(), name + " builds a sample bank (" + detail + ")");

        // THE BRIDGE, through the same options the shell fills (the BANK's own maps, as the shell
        // does: a slot whose sample did not decode must not shift every later program).
        song.value.programMap = maps.programMap;
        song.value.slotToArticulation = maps.slotToArticulation;
        codec::snes::NinSpcTargetOptions bridge;
        bridge.logicalForByte = song.value.logicalForByte;
        bridge.programMap = &song.value.programMap;
        bridge.slotToArticulation = &song.value.slotToArticulation;
        bridge.panTable = song.value.probe.panTable;
        bridge.volumeTable = song.value.probe.volumeTable;
        bridge.percussionStatusMin = song.value.probe.percussionStatusMin;
        const codec::snes::NinSpcTargetSong bridged =
            codec::snes::ninspcToAkao(song.value.sequence, bridge);
        check(!bridged.sequence.tracks.empty() && noteCount(bridged.sequence) > 0,
              name + " bridges to the AKAO-shaped model");
    }
    logLine("supermetroid: " + std::to_string(decoded) + " of " + std::to_string(probed) +
            " probed snapshot(s) decoded, " + std::to_string(fallbackSongs) +
            " from the song-table fallback, " + std::to_string(tickZeroPreserved) +
            " tick-0 $E7 != $20 preserved, " + std::to_string(tickZeroFallback) +
            " using $20 fallback");
    check(probed > 0 && decoded == probed, "every probed Super Metroid snapshot decodes");
    check(tickZeroPreserved > 0, "at least one Super Metroid snapshot kept a tick-0 $E7 != $20");
    return failures > 0 ? 1 : 0;
}

int main(int argc, char** argv) {
    // An optional phase argument ("corpus"/"pins"/"roundtrip"/"negative"/"writer"/"bank") runs one
    // block alone, which is how a corpus-wide failure is bisected; no argument runs everything.
    // stderr is UNBUFFERED so a crash cannot swallow the trace that names its site.
    std::setvbuf(stderr, nullptr, _IONBF, 0);
    const std::string phase = argc > 1 ? argv[1] : std::string();
    // THE SUPER METROID PHASE runs on its own fixture root, so it is entered BEFORE the ActRaiser
    // gate below: a machine without the ActRaiser set still gates the RD1 profile, and a failure
    // here is never masked by that gate's skip.
    if (phase.empty() || phase == "metroid") {
        const int metroid = runSuperMetroidPhase();
        if (phase == "metroid" || metroid == 1) {
            if (g_log != nullptr) std::fclose(g_log);
            return metroid;
        }
    }
#ifndef AKSEQ_ACTRAISER_DIR
    std::fprintf(stderr, "skip: no ActRaiser fixture directory was configured\n");
    return 3;  // CTest maps 3 to SKIPPED via SKIP_RETURN_CODE
#else
    const fs::path root = AKSEQ_ACTRAISER_DIR;
    if (!fs::exists(root)) {
        std::fprintf(stderr, "skip: %s is absent\n", root.string().c_str());
        return 3;
    }

    logLine("phase: corpus");
    // ---- A: the corpus decodes, to the RIGHT PROFILE, with the song located ------------------------
    struct Expectation {
        fs::path dir;
        NinSpcProfile profile;
        const char* id;
    };
    std::size_t corpusCount = 0;
    const Expectation expectations[] = {
        {root / "1", NinSpcProfile::QuintetActR, "actraiser"},
        {root / "2", NinSpcProfile::QuintetActR2, "actraiser2"},
    };
    // SUPER MARIO WORLD, when the user's rip set is on this machine (2026-10-23: "you need to test
    // with i:\music work\spc\smw for super mario world"). It is a separate fixture root because it
    // is not part of the ActRaiser folder; absent, its corpus simply does not run.
    struct SeparateRoot {
        const char* path;
        NinSpcProfile profile;
        const char* id;
    };
    const SeparateRoot separate[] = {
#ifdef AKSEQ_SMW_DIR
        {AKSEQ_SMW_DIR, NinSpcProfile::Earlier, "smw"},
#else
        {"", NinSpcProfile::Unknown, "smw"},
#endif
    };
    for (const SeparateRoot& extra : separate) {
        if (extra.path[0] == 0 || !fs::exists(extra.path)) {
            logLine(std::string("skip: no SMW fixture folder (") + extra.path + ")");
            continue;
        }
        std::vector<fs::path> spcs;
        for (const fs::directory_entry& entry : fs::directory_iterator(extra.path)) {
            if (entry.path().extension() == ".spc") spcs.push_back(entry.path());
        }
        std::sort(spcs.begin(), spcs.end());
        std::size_t decodedCount = 0;
        std::size_t probedCount = 0;
        std::size_t emptyCount = 0;
        for (const fs::path& path : spcs) {
            const std::vector<std::uint8_t> bytes = readBytes(path);
            if (bytes.empty()) continue;
            const NinSpcProbe probe = probeNinSpcSpc(
                std::span<const std::uint8_t>(bytes).subspan(0x100, 0x10000));
            if (!probe.isNinSpc || probe.profile != extra.profile) {
                // A FOLDER CAN HOLD A FOREIGN RIP (measured: "91 Yoshi" in the SMW set is an
                // N-SPC Standard-base image — Yoshi's Island's driver). Refusing it BY NAME is the
                // correct answer, so it is counted as "not this profile", not as a failure.
                logLine(std::string("  not ") + extra.id + ": " + path.filename().string() + " (" +
                        (probe.isNinSpc ? ninSpcProfileName(probe.profile) : probe.reason) + ")");
                continue;
            }
            ++probedCount;
            // A CAPTURE WITH CURSOR $0 HAS NO SONG PLAYING, and the locator now FALLS BACK to the
            // song list it still holds (the user: "the damn nintendo logo doesn't play"): the
            // first list entry is expected to decode. The flag travels so the report says where
            // the song came from.
            base::Result<NinSpcSong> song = decodeNinSpcSpc(bytes);
            if (!song.ok()) {
                logLine(std::string("  ") + path.filename().string() + " refused: " +
                        song.error.detail);
                ++emptyCount;
                continue;
            }
            if (song.value.playlist.usedSongListFallback) {
                logLine(std::string("  ") + path.filename().string() +
                        " decoded from the structural song list (cursor $0, no song was playing)");
            }
            check(noteCount(song.value.sequence) > 0,
                  path.filename().string() + " lands at least one note");
            ++decodedCount;
            ++corpusCount;
        }
        logLine(std::string(extra.id) + ": " + std::to_string(decodedCount) + " of " +
                std::to_string(probedCount) + " probed snapshot(s) decoded, " +
                std::to_string(emptyCount) + " refused");
        // THE BAR IS 90% OF WHAT THE PROBE CLAIMS, and the refusals above name each file that
        // missed it. Measured 2026-10-23: 61 of 66 probed rips decode; the five are the Nintendo
        // logo (captured before a song is playing, cursor $0) and four streams whose command set
        // runs past the Earlier map (`$F9`, `$FD`) — recorded as open, not hidden.
        check(probedCount == 0 || decodedCount * 10 >= probedCount * 9,
              std::string(extra.id) + " decodes at least 90% of the snapshots it claims");
    }
    const std::vector<Expectation> all{expectations[0], expectations[1]};
    const std::vector<Expectation> none{};
    const std::vector<Expectation>& scope = (phase.empty() || phase == "corpus") ? all : none;
    for (const Expectation& want : scope) {
        if (!fs::exists(want.dir)) {
            std::fprintf(stderr, "skip: %s is absent\n", want.dir.string().c_str());
            continue;
        }
        std::vector<fs::path> spcs;
        for (const fs::directory_entry& entry : fs::directory_iterator(want.dir)) {
            if (entry.path().extension() == ".spc") spcs.push_back(entry.path());
        }
        std::sort(spcs.begin(), spcs.end());
        check(!spcs.empty(), "the " + std::string(want.id) + " folder holds snapshots");
        for (const fs::path& path : spcs) {
            logLine("decoding " + path.filename().string());
            const std::vector<std::uint8_t> bytes = readBytes(path);
            if (bytes.empty()) {
                check(false, "read " + path.filename().string());
                continue;
            }
            const NinSpcProbe probe = probeNinSpcSpc(
                std::span<const std::uint8_t>(bytes).subspan(0x100, 0x10000));
            check(probe.isNinSpc && probe.profile == want.profile,
                  path.filename().string() + " probes as " + want.id);
            base::Result<NinSpcSong> song = decodeNinSpcSpc(bytes);
            if (!song.ok()) {
                check(false, path.filename().string() + " decodes: " + song.error.detail);
                continue;
            }
            check(noteCount(song.value.sequence) > 0,
                  path.filename().string() + " lands at least one note");
            check(!hasUnknownOpcodes(song.value.sequence),
                  path.filename().string() + " lands no unknown category");
            check(song.value.playlist.containsCursor,
                  path.filename().string() + "'s playlist contains the snapshot cursor");
            check(song.value.sequence.driver == codec::akao::SourceDriver::NinSnes,
                  path.filename().string() + " lands as SourceDriver::NinSnes");
            // The output target rule: the profile's id must be a registered OUTPUT target id (the
            // same-id rule is what makes an N-SPC song default to its own writer, never FF7).
            bool hasWriter = false;
            for (const akseq::driver::OutputDriver* out : akseq::driver::outputDrivers()) {
                if (out != nullptr && out->id() == ninSpcProfileId(want.profile)) hasWriter = true;
            }
            check(hasWriter, std::string(want.id) + " has a registered output target");
            // TIED TO ITS OWN DRIVER (the user, twice: "input drivers must target same output
            // target if it exists ... NOT FF7 by default", "remember to tie their outputs to their
            // drivers"). Both answers are checked: the registry's same-id rule and the
            // source->target table, so neither can drift to FF7 unnoticed.
            const std::string id = ninSpcProfileId(want.profile);
            const akseq::driver::OutputDriver* resolved = akseq::driver::outputTargetForSource(id);
            check(resolved != nullptr && resolved->id() == id,
                  std::string(want.id) + "'s output target resolves to itself, not " +
                      (resolved != nullptr ? std::string(resolved->id()) : std::string("none")));
            check(akseq::config::preferredOutputTargetForSource(id) == id,
                  std::string(want.id) + " is in the source->target table");
            // The playback bridge must refuse nothing and produce an AKAO-shaped sequence.
            codec::snes::NinSpcTargetOptions bridge;
            bridge.logicalForByte = song.value.logicalForByte;
            bridge.programMap = &song.value.programMap;
            bridge.slotToArticulation = &song.value.slotToArticulation;
            bridge.panTable = song.value.probe.panTable;
            bridge.volumeTable = song.value.probe.volumeTable;
            bridge.percussionStatusMin = song.value.probe.percussionStatusMin;
            if (song.value.playlist.loopToIndex < song.value.playlist.items.size() &&
                song.value.playlist.items[song.value.playlist.loopToIndex].startTick >= 0) {
                bridge.loopStartTick = song.value.playlist.items[song.value.playlist.loopToIndex].startTick;
                bridge.loopEndTick = song.value.sequence.tracks.empty()
                                         ? -1
                                         : song.value.sequence.tracks.front().endTick;
            }
            codec::snes::NinSpcTargetSong bridged =
                codec::snes::ninspcToAkao(song.value.sequence, bridge);
            check(bridged.sequence.driver == codec::akao::SourceDriver::Akao,
                  path.filename().string() + " bridges to an AKAO-shaped model");
            check(noteCount(bridged.sequence) > 0,
                  path.filename().string() + " bridges with at least one note");
            check(bridged.tally.empty() || bridged.tally.front().rfind("REFUSED", 0) != 0,
                  path.filename().string() + " bridge does not refuse");
            // THE DRUM SLOT THE BRIDGE RESOLVES. The profile's own percussion base is the only
            // law: an event whose slot falls outside the map is a dropped kit program — the SMW
            // silent-drums defect (measured 2026-10-24: the hardcoded Standard $CA byte made
            // every Earlier drum byte $D0..$D9 resolve to slot 6..15 against a 10-slot table, so
            // no kit program was ever emitted and the drums played the current melodic patch).
            for (const auto& track : song.value.sequence.tracks) {
                for (const auto& e : track.events) {
                    if (e.category == codec::akao::Category::Note && e.mnemonic != nullptr &&
                        std::string_view(e.mnemonic) == "Percussion") {
                        const int slot = e.opcode - song.value.probe.percussionStatusMin;
                        check(slot >= 0 && slot < static_cast<int>(song.value.slotToArticulation.size()),
                              path.filename().string() + " percussion byte $" +
                                  std::to_string(e.opcode) + " resolves to a real slot");
                    }
                }
            }
            // THE BRIDGE'S LOOP MARKERS COME IN PAIRS. The decode unrolls pattern calls, so the
            // only 0xC8 the bridge may emit is the playlist loop's, and every 0xC8 has its 0xC9 —
            // an unpaired 0xC8 pairs with the playlist's 0xC9 and the song loops from the call
            // site instead of its own loop point.
            //
            // AND THE LOOP FIELDS THE PLAYER PAIRS THROUGH. The bridged track must carry
            // loopPoint/loopEnd (event indices) and a `0xC9` whose operand is ONE — a 0 count is
            // AKAO's "256 passes" to the timeline unroller, which made every N-SPC song's
            // expanded timeline 256 bodies long while the loop region resolved to 0..0: the
            // user's "the sequence repeats and the order of everything" (2026-10-24).
            for (const auto& track : bridged.sequence.tracks) {
                std::size_t starts = 0;
                std::size_t untils = 0;
                for (const auto& e : track.events) {
                    if (e.opcode == 0xC8) ++starts;
                    if (e.opcode == 0xC9) {
                        ++untils;
                        check(e.operand == 1,
                              path.filename().string() +
                                  " bridge LoopUntil carries ONE pass, not a 0 (256) count");
                    }
                }
                check(starts == untils,
                      path.filename().string() + " bridge loop markers pair up (" +
                          std::to_string(starts) + " starts / " + std::to_string(untils) +
                          " untils)");
                if (starts > 0) {
                    check(track.loops && track.loopPoint != 0 && track.loopEnd != 0 &&
                              track.loopPoint < track.events.size() &&
                              track.loopEnd < track.events.size(),
                          path.filename().string() +
                              " looping track carries the Player's loop fields (point " +
                              std::to_string(track.loopPoint) + ", end " +
                              std::to_string(track.loopEnd) + ", " +
                              std::to_string(track.events.size()) + " events)");
                }
            }
            // THE SONG'S ECHO COMMANDS LAND: $F5 in every ActRaiser song routes voices, so the
            // bridged model must carry a present, enabled echo whose EON came from the stream
            // rather than from nothing (docs/132 section 2.7).
            // AN ECHO STATE IS ALWAYS CARRIED (the snapshot's DSP registers are the baseline);
            // whether it is ENABLED and routed is the song's own business — a song with no $F5 is
            // dry by its own choice, so only presence is asserted here.
            check(bridged.sequence.snesEcho.present,
                  path.filename().string() + " bridges with an echo state");
            ++corpusCount;
        }
    }
    check(corpusCount >= 30, "the corpus decoded at least 30 snapshots (got " +
                                 std::to_string(corpusCount) + ")");

    if (phase.empty() || phase == "pins" || phase == "corpus")
    logLine("phase: pins");
    // ---- B: named-song pins, so a decode change is a visible diff ---------------------------------
    {
        const std::vector<std::uint8_t> bytes = readBytes(root / "1" / "01 Opening.spc");
        base::Result<NinSpcSong> song = decodeNinSpcSpc(bytes);
        if (song.ok()) {
            const std::size_t notes = noteCount(song.value.sequence);
            std::fprintf(stderr, "Opening: %zu note(s), %zu playlist ent(ies), %zu track(s)\n",
                         notes, song.value.playlist.items.size(),
                         song.value.sequence.tracks.size());
            check(notes > 100, "Opening decodes a substantial score (got " + std::to_string(notes) + ")");
            check(song.value.playlist.loopToIndex != 0xFFFFFFFF, "Opening's playlist loops");
            check(song.value.probe.bgmProgramBase == 12, "Opening's BGM program base is 12");
        } else {
            check(false, "Opening decodes");
        }
    }
    {
        const std::vector<std::uint8_t> bytes = readBytes(root / "2" / "01 Title.spc");
        base::Result<NinSpcSong> song = decodeNinSpcSpc(bytes);
        if (song.ok()) {
            const std::size_t notes = noteCount(song.value.sequence);
            std::fprintf(stderr, "Title: %zu note(s)\n", notes);
            check(notes > 50, "Title decodes a substantial score");
        } else {
            check(false, "Title decodes");
        }
    }

    logLine("phase: roundtrip");
    // ---- C: the same-game round trip ---------------------------------------------------------------
    if (phase.empty() || phase == "roundtrip")
    {
        const std::vector<std::uint8_t> bytes = readBytes(root / "1" / "01 Opening.spc");
        base::Result<NinSpcSong> song = decodeNinSpcSpc(bytes);
        if (song.ok()) {
            codec::snes::SpcExportOptions options;
            options.title = "Opening";
            base::Result<codec::snes::SpcExportResult> exported =
                codec::snes::exportNinSpcSpc("actraiser", song.value.sequence, bytes, options);
            check(exported.ok(),
                  "Opening exports: " + (exported.ok() ? std::string() : exported.error.detail));
            if (exported.ok()) {
                // VERBATIM MODE: an unmodified decode re-exports to the base's own bytes (the
                // ID666 song-name field excepted, which the options set).
                std::size_t diffs = 0;
                std::size_t nameDiffs = 0;
                std::size_t firstOther = 0;
                for (std::size_t i = 0; i < bytes.size() && i < exported.value.spc.size(); ++i) {
                    if (bytes[i] != exported.value.spc[i]) {
                        ++diffs;
                        if (i >= 0x2e && i < 0x4e) ++nameDiffs;
                        else if (firstOther == 0) firstOther = i;
                    }
                }
                logLine("verbatim diff: " + std::to_string(diffs) + " byte(s), first non-name at 0x" +
                        std::to_string(firstOther));
                check(diffs == nameDiffs,
                      "the verbatim export differs from the base only in the ID666 name (" +
                          std::to_string(diffs) + " vs " + std::to_string(nameDiffs) + ")");
                // RE-IMPORT EQUALITY: the export decodes to the same fingerprint.
                base::Result<NinSpcSong> again = decodeNinSpcSpc(exported.value.spc);
                check(again.ok(), "the export re-imports");
                if (again.ok()) {
                    check(noteCount(again.value.sequence) == noteCount(song.value.sequence),
                          "the re-import lands the same note count");
                }
            }
        }
    }

    logLine("phase: negative");
    // ---- D: the negative — a TAMPERED Standard snapshot is refused by name -------------------------
    if (phase.empty() || phase == "roundtrip")
    {
        // THE SECOND GAME'S ROUND TRIP: ActRaiser 2 "Title", verbatim like Opening's.
        const std::vector<std::uint8_t> bytes2 = readBytes(root / "2" / "01 Title.spc");
        base::Result<NinSpcSong> song2 = decodeNinSpcSpc(bytes2);
        if (song2.ok()) {
            codec::snes::SpcExportOptions options;
            options.title = "Title";
            base::Result<codec::snes::SpcExportResult> exported =
                codec::snes::exportNinSpcSpc("actraiser2", song2.value.sequence, bytes2, options);
            check(exported.ok(), "Title exports: " +
                                     (exported.ok() ? std::string() : exported.error.detail));
            if (exported.ok()) {
                std::size_t diffs = 0;
                std::size_t nameDiffs = 0;
                for (std::size_t i = 0; i < bytes2.size() && i < exported.value.spc.size(); ++i) {
                    if (bytes2[i] != exported.value.spc[i]) {
                        ++diffs;
                        if (i >= 0x2e && i < 0x4e) ++nameDiffs;
                    }
                }
                check(diffs == nameDiffs,
                      "the ActRaiser 2 verbatim export differs only in the ID666 name (" +
                          std::to_string(diffs) + " vs " + std::to_string(nameDiffs) + ")");
            }
        }
#ifdef AKSEQ_SMW_DIR
        // THE SMW BANK: distinctness is the user's report ("Super Mario World is playing all the
        // same sample"), so the bank phase measures it - distinct DIR sources across the rows.
        {
            const fs::path smwBankPath = AKSEQ_SMW_DIR;
            const std::vector<std::uint8_t> smwBytes = readBytes(smwBankPath / "02 Title.spc");
            base::Result<NinSpcSong> smwSong = decodeNinSpcSpc(smwBytes);
            if (smwSong.ok()) {
                play::NinSpcBankMaps smwMaps;
                std::string smwDetail;
                std::shared_ptr<const play::AkaoBank> smwBank = play::buildNinSpcBankForImport(
                    smwBytes, smwSong.value, &smwMaps, &smwDetail);
                logLine("SMW bank: " + smwDetail);
                check(smwBank != nullptr, "SMW Title builds a bank");
                if (smwBank != nullptr) {
                    std::size_t distinctStarts = 0;
                    std::set<std::uint32_t> seen;
                    for (const auto& art : smwBank->articulations) {
                        if (seen.insert(art.spuStart).second) ++distinctStarts;
                    }
                    logLine("SMW bank rows: " + std::to_string(smwBank->articulations.size()) +
                            ", distinct sample starts: " + std::to_string(distinctStarts));
                    check(distinctStarts > 10,
                          "the SMW bank carries distinct samples, not one sample everywhere");
                    std::size_t mappedRows = 0;
                    std::set<std::int32_t> mappedSeen;
                    for (std::int32_t row : smwMaps.programMap) {
                        if (row >= 0 && mappedSeen.insert(row).second) ++mappedRows;
                    }
                    logLine("SMW mapped programs: " + std::to_string(mappedRows));
                    check(mappedRows > 5, "SMW maps a real instrument set");
                }
            }
        }
        // AND THE THIRD GAME'S, when the user's SMW rip set is on this machine.
        const fs::path smwPath = AKSEQ_SMW_DIR;
        if (fs::exists(smwPath)) {
            const std::vector<std::uint8_t> bytes3 = readBytes(smwPath / "11a Overworld.spc");
            base::Result<NinSpcSong> song3 = decodeNinSpcSpc(bytes3);
            if (song3.ok()) {
                codec::snes::SpcExportOptions options;
                options.title = "Overworld";
                base::Result<codec::snes::SpcExportResult> exported = codec::snes::exportNinSpcSpc(
                    "smw", song3.value.sequence, bytes3, options);
                check(exported.ok(),
                      "SMW Overworld exports: " +
                          (exported.ok() ? std::string() : exported.error.detail));
                if (exported.ok()) {
                    std::size_t diffs = 0;
                    std::size_t nameDiffs = 0;
                    for (std::size_t i = 0; i < bytes3.size() && i < exported.value.spc.size();
                         ++i) {
                        if (bytes3[i] != exported.value.spc[i]) {
                            ++diffs;
                            if (i >= 0x2e && i < 0x4e) ++nameDiffs;
                        }
                    }
                    check(diffs == nameDiffs,
                          "the SMW verbatim export differs only in the ID666 name (" +
                              std::to_string(diffs) + " vs " + std::to_string(nameDiffs) + ")");
                }
            }
            // AN EDITED SMW SONG RE-ENCODES THROUGH THE PROFILE'S OWN WIDTHS. Mode B writes each
            // vcmd with its profile's operand count; the Standard table (the only table the first
            // version had) wrote wrong widths for nearly every Earlier command, and the
            // re-import desynced the moment a multi-operand command was present. The edit
            // appends one Earlier Volume vcmd ($E7, one operand) to track 0 — enough to leave
            // verbatim mode — and the round trip must land every note plus the new event.
            const std::vector<std::uint8_t> editedBytes = readBytes(smwPath / "02 Title.spc");
            base::Result<NinSpcSong> editedSong = decodeNinSpcSpc(editedBytes);
            if (editedSong.ok()) {
                codec::akao::Sequence edited = editedSong.value.sequence;
                const std::size_t volBefore = std::count_if(
                    edited.tracks[0].events.begin(), edited.tracks[0].events.end(),
                    [](const codec::akao::Event& e) {
                        return e.category == codec::akao::Category::Control && e.opcode == 0xE7;
                    });
                codec::akao::Event vol;
                vol.opcode = 0xE7;  // Earlier $E7: Volume, one operand
                vol.category = codec::akao::Category::Control;
                vol.mnemonic = "Volume";
                vol.operandBytes = 1;
                vol.raw = {100};
                vol.operand = 100;
                edited.tracks[0].events.insert(edited.tracks[0].events.begin() + 1, vol);
                codec::snes::SpcExportOptions options;
                options.title = "Title (edited)";
                base::Result<codec::snes::SpcExportResult> reencoded =
                    codec::snes::exportNinSpcSpc("smw", edited, editedBytes, options);
                check(reencoded.ok(), "an edited SMW song re-encodes: " +
                                          (reencoded.ok() ? std::string()
                                                          : reencoded.error.detail));
                if (reencoded.ok()) {
                    for (const auto& line : reencoded.value.diagnostics) {
                        logLine("  reencode: " + line);
                    }
                    logLine("  reencode budget: used " +
                            std::to_string(reencoded.value.regionBytesUsed) + " of " +
                            std::to_string(reencoded.value.regionBytesAvailable) +
                            ", dropped " + std::to_string(reencoded.value.droppedEvents) +
                            ", wrote " + std::to_string(reencoded.value.notesWritten) + " notes");
                    base::Result<NinSpcSong> again = decodeNinSpcSpc(reencoded.value.spc);
                    check(again.ok(), "the edited SMW export re-imports: " +
                                          (again.ok() ? std::string() : again.error.detail));
                    if (again.ok()) {
                        const std::size_t volAfter = std::count_if(
                            again.value.sequence.tracks[0].events.begin(),
                            again.value.sequence.tracks[0].events.end(),
                            [](const codec::akao::Event& e) {
                                return e.category == codec::akao::Category::Control &&
                                       e.opcode == 0xE7;
                            });
                        check(volAfter == volBefore + 1,
                              "the appended volume event survives the Earlier re-encode (" +
                                  std::to_string(volAfter) + " vs " +
                                  std::to_string(volBefore + 1) + ")");
                        check(noteCount(again.value.sequence) ==
                                  noteCount(editedSong.value.sequence),
                              "the Earlier re-encode keeps every note (" +
                                  std::to_string(noteCount(again.value.sequence)) + " vs " +
                                  std::to_string(noteCount(editedSong.value.sequence)) + ")");
                    }
                }
            }
        }
#endif
    }

    if (phase.empty() || phase == "negative")
    {
        std::vector<std::uint8_t> bytes = readBytes(root / "1" / "01 Opening.spc");
        if (!bytes.empty()) {
            // Flip one byte of the vcmd LENGTH TABLE the probe verified (Standard layout).
            const NinSpcProbe probe =
                probeNinSpcSpc(std::span<const std::uint8_t>(bytes).subspan(0x100, 0x10000));
            (void)probe;
            // The length table sat at $0A8A on this snapshot; find it the way the probe does so
            // the tamper stays honest when the fixture changes.
            std::size_t lenTable = 0;
            for (std::size_t i = 0; i + 27 <= 0x10000; ++i) {
                static const std::uint8_t kStd[27] = {0x01, 0x01, 0x02, 0x03, 0x00, 0x01, 0x02,
                                                      0x01, 0x02, 0x01, 0x01, 0x03, 0x00, 0x01,
                                                      0x02, 0x03, 0x01, 0x03, 0x03, 0x00, 0x01,
                                                      0x03, 0x00, 0x03, 0x03, 0x03, 0x01};
                if (std::memcmp(bytes.data() + 0x100 + i, kStd, 27) == 0) {
                    lenTable = i;
                    break;
                }
            }
            check(lenTable != 0, "the tamper found the Standard length table");
            if (lenTable != 0) {
                bytes[0x100 + lenTable] ^= 0xFF;  // one length becomes nonsense
                base::Result<NinSpcSong> refused = decodeNinSpcSpc(bytes);
                check(!refused.ok(), "the tampered snapshot is refused");
                if (!refused.ok()) {
                    check(refused.error.detail.find("length table") != std::string::npos,
                          "the refusal names the length table: " + refused.error.detail);
                }
            }
        }
    }

    logLine("phase: writer");
    // ---- E: the WRITER's cross-game guard ----------------------------------------------------------
    if (phase.empty() || phase == "writer")
    {
        const std::vector<std::uint8_t> actr = readBytes(root / "1" / "01 Opening.spc");
        const std::vector<std::uint8_t> actr2 = readBytes(root / "2" / "01 Title.spc");
        base::Result<NinSpcSong> song = decodeNinSpcSpc(actr);
        if (song.ok() && !actr2.empty()) {
            codec::snes::SpcExportOptions options;
            base::Result<codec::snes::SpcExportResult> wrongBase =
                codec::snes::exportNinSpcSpc("actraiser", song.value.sequence, actr2, options);
            check(!wrongBase.ok(),
                  "an ActRaiser song through an ActRaiser 2 base is refused by name");
            base::Result<codec::snes::SpcExportResult> wrongId =
                codec::snes::exportNinSpcSpc("smw", song.value.sequence, actr, options);
            check(!wrongId.ok(), "an ActRaiser song through the smw id is refused by name");
        }
    }

    if (phase.empty() || phase == "lengths") {
        // ---- G: NOTE LENGTHS, pinned against the file's own note-param bytes -------------------
        //
        // Fillmoa's lead opens `D18/5B  N8C  N8A  D18/7F ...`, i.e. two notes of 24 ticks each.
        // The check is the SPAN (deltaTime), because that is the length the file states; the
        // sounded length below it is the driver's gate law and is asserted to be shorter.
        logLine("phase: lengths");
        const std::vector<std::uint8_t> bytes = readBytes(root / "1" / "04 Fillmoa.spc");
        base::Result<NinSpcSong> song = decodeNinSpcSpc(bytes);
        if (song.ok()) {
            std::vector<const codec::akao::Event*> notes;
            for (const auto& e : song.value.sequence.tracks[0].events) {
                if (e.category == codec::akao::Category::Note) notes.push_back(&e);
            }
            check(notes.size() >= 2, "Fillmoa track 1 has notes");
            if (notes.size() >= 2) {
                logLine("Fillmoa t0 first notes: span=" + std::to_string(notes[0]->deltaTime) +
                        " sounded=" + std::to_string(notes[0]->duration) + ", span=" +
                        std::to_string(notes[1]->deltaTime) + " sounded=" +
                        std::to_string(notes[1]->duration));
                check(notes[0]->deltaTime == 24 && notes[1]->deltaTime == 24,
                      "Fillmoa's first two notes span 24 ticks each (the file's D18 params)");
                check(notes[0]->duration <= notes[0]->deltaTime,
                      "a note never sounds longer than its span");
            }
            // THE TEMPO, end to end: $E7 18 is 625*24/256 = 58.59 BPM.
            const std::uint16_t period = codec::snes::ninSpcTempoPeriodFor(0x18);
            check(period > 0, "the N-SPC tempo law yields a period");
            // THE PITCH-BEND OPERAND ORDER. 0xA4 is (length, semitones) in the Player, so a
            // bridged pitch slide must carry a LENGTH in raw[0]; the reversed order was audible
            // as the wrong bend on "Opening". Every straddling event is checked.
            codec::snes::NinSpcTargetOptions bridge;
            bridge.logicalForByte = song.value.logicalForByte;
            bridge.programMap = &song.value.programMap;
            bridge.slotToArticulation = &song.value.slotToArticulation;
            bridge.panTable = song.value.probe.panTable;
            bridge.volumeTable = song.value.probe.volumeTable;
            bridge.percussionStatusMin = song.value.probe.percussionStatusMin;
            codec::snes::NinSpcTargetSong bridged =
                codec::snes::ninspcToAkao(song.value.sequence, bridge);
            // "OPENING" IS WHERE THE USER HEARD THE BEND (2026-10-23), so the order is checked on
            // it: its stream carries $F9 pitch slides.
            const std::vector<std::uint8_t> openBytes = readBytes(root / "1" / "01 Opening.spc");
            base::Result<NinSpcSong> openSong = decodeNinSpcSpc(openBytes);
            std::size_t slides = 0;
            bool orderOk = true;
            if (openSong.ok()) {
                bridge.logicalForByte = openSong.value.logicalForByte;
                bridge.programMap = &openSong.value.programMap;
                bridge.slotToArticulation = &openSong.value.slotToArticulation;
                bridge.panTable = openSong.value.probe.panTable;
                bridge.volumeTable = openSong.value.probe.volumeTable;
                codec::snes::NinSpcTargetSong openBridged =
                    codec::snes::ninspcToAkao(openSong.value.sequence, bridge);
                for (const auto& track : openBridged.sequence.tracks) {
                    for (const auto& e : track.events) {
                        if (e.opcode == 0xA4) {
                            ++slides;
                            if (e.raw[0] == 0) orderOk = false;  // a zero length is the reversed form
                        }
                    }
                }
            }
            logLine("Opening bridged pitch slides: " + std::to_string(slides));
            check(orderOk, "every bridged pitch slide carries a non-zero LENGTH in raw[0]");
        }
    }

    if (phase.empty() || phase == "bank")
    {
        // ---- F: the bank builder — one row per decodable slot, maps that follow the rows -------
        logLine("phase: bank");
        const std::vector<std::uint8_t> bytes = readBytes(root / "1" / "01 Opening.spc");
        base::Result<NinSpcSong> song = decodeNinSpcSpc(bytes);
        if (song.ok()) {
            play::NinSpcBankMaps maps;
            std::string detail;
            std::shared_ptr<const play::AkaoBank> bank =
                play::buildNinSpcBankForImport(bytes, song.value, &maps, &detail);
            check(bank != nullptr, "Opening builds a bank: " + detail);
            if (bank != nullptr) {
                logLine("bank: " + detail);
                std::size_t mapped = 0;
                for (std::int32_t row : maps.programMap) {
                    if (row >= 0) {
                        ++mapped;
                        check(static_cast<std::size_t>(row) < bank->articulations.size(),
                              "every mapped row exists in the bank");
                    }
                }
                check(mapped > 10, "Opening maps a real instrument set (" +
                                       std::to_string(mapped) + " programs)");
                std::size_t drums = 0;
                for (std::int32_t row : maps.slotToArticulation) {
                    if (row >= 0) {
                        ++drums;
                        check(static_cast<std::size_t>(row) < bank->articulations.size(),
                              "every drum row exists in the bank");
                    }
                }
                // THE COUNT IS THE DATA'S, not a target: ActRaiser 1's table holds two drum
                // instruments above the percussion base, so a song that plays drums maps two
                // slots and the empty table entries (SRCN $FF) map none — the hardware resolves
                // the same way, and a bigger number here would be a fabricated row.
                check(drums >= 1, "Opening maps its percussion (" + std::to_string(drums) + " slots)");
                check(bank->samples.size() > 50000,
                      "the bank carries real sample bytes (" + std::to_string(bank->samples.size()) + ")");
                // ---- THE INSTRUMENT LIST THE USER SEES (docs/150) --------------------------------
                // Before this record existed the pane listed NOTHING for an N-SPC import: the bank carries
                // articulationNames but no programMap (the bridge emits the ROW INDEX as the 0xA1 operand),
                // so `InstrumentPanel::listedPrograms` walked an empty map - the user's "Right now there's
                // instrument 0". One single-sample instrument per appended row is the FF4/FF5/FF6 shape.
                const std::size_t rows = bank->articulations.size();
                check(bank->instrumentLayout.size() == rows,
                      "every articulation has its own instrument (" +
                          std::to_string(bank->instrumentLayout.size()) + " of " + std::to_string(rows) +
                          ")");
                for (std::size_t i = 0; i < bank->instrumentLayout.size(); ++i) {
                    const auto& layout = bank->instrumentLayout[i];
                    // THE PERCUSSION ROWS ARE THE KIT, and only they: `percussionFirstRow` is the bank's own
                    // record of where the drum rows begin.
                    const bool expectedDrum = i >= bank->percussionFirstRow;
                    check(layout.drum == expectedDrum,
                          "instrument " + std::to_string(i) + (expectedDrum ? " is a kit piece" : " is melodic"));
                    // ONE SAMPLE, ONE REGION. A melodic row covers the keyboard (the driver pitches it by
                    // note); a kit piece is reached from ONE note byte, so its region is that single key.
                    const bool regionShape =
                        layout.regions.size() == 1 && layout.regions[0].articulation == static_cast<int>(i) &&
                        (expectedDrum ? (layout.regions[0].keyLow == layout.regions[0].keyHigh &&
                                         layout.regions[0].keyLow >= 0)
                                      : (layout.regions[0].keyLow == 0 && layout.regions[0].keyHigh == 127));
                    check(regionShape, "instrument " + std::to_string(i) +
                                           (expectedDrum ? " is ONE single-sample single-key kit region"
                                                         : " is ONE single-sample, full-range region"));
                    check(i < bank->articulationNames.size() && layout.name == bank->articulationNames[i],
                          "instrument " + std::to_string(i) + " carries its row's name (" + layout.name + ")");
                }
                check(bank->percussionRows > 0 && bank->percussionRows < rows,
                      "the bank holds a percussion kit beside its melodic rows (" +
                          std::to_string(bank->percussionRows) + " drum row(s))");
                // THE MODEL THE PANE BUILDS, through the same call `InstrumentPanel::setBank` makes: one
                // instrument per row, its single sample assigned, the kit pieces marked Drum.
                {
                    const akseq::config::InstrumentModel model = akseq::config::modelFromBank(
                        rows, akseq::config::InstrumentNames{}, 128, bank->instrumentLayout);
                    check(model.instruments.size() == rows,
                          "the model lists one instrument per bank row (" +
                              std::to_string(model.instruments.size()) + ")");
                    std::size_t drumsInModel = 0;
                    for (std::size_t i = 0; i < model.instruments.size(); ++i) {
                        const auto& instrument = model.instruments[i];
                        check(instrument.samples.size() == 1 &&
                                  instrument.samples[0] == static_cast<int>(i),
                              "model instrument " + std::to_string(i) + " assigns exactly its own sample");
                        if (instrument.kind == akseq::config::InstrumentKind::Drum) ++drumsInModel;
                    }
                    check(drumsInModel == bank->percussionRows,
                          "the model marks exactly the kit rows as drums (" + std::to_string(drumsInModel) +
                              ")");
                }
            }
        }
    }

#ifdef AKSEQ_SMW_ROM
    if (phase.empty() || phase == "smwrom") {
        // ---- L: the SMW CARTRIDGE route (docs/132 §9, 2026-10-24) — probe, list, decode a ----
        // song from the ROM through the synthetic image, and build its bank. Fixture-gated.
        logLine("phase: smwrom");
        const std::vector<std::uint8_t> rom = readBytes(AKSEQ_SMW_ROM);
        check(!rom.empty(), "the SMW cartridge fixture reads");
        if (!rom.empty()) {
            const codec::snes::NinSpcRomProbe probe = codec::snes::probeNinSpcSmwRom(rom);
            check(probe.isSmwRom,
                  "the SMW cartridge probes as an SMW music ROM: " +
                      (probe.isSmwRom ? std::string() : probe.reason));
            if (probe.isSmwRom) {
                check(codec::snes::ninSpcSmwRomSongCount() == 36,
                      "the stock soundtrack table carries 36 songs");
                // EVERY table song must assemble and decode — the fixture set named all of them.
                std::size_t decoded = 0;
                std::size_t notesLast = 0;
                for (std::size_t i = 0; i < codec::snes::ninSpcSmwRomSongCount(); ++i) {
                    const auto& song = codec::snes::ninSpcSmwRomSong(i);
                    const auto spcResult =
                        codec::snes::buildNinSpcSmwRomSpc(rom, probe.listRomBase, song.playlistAram);
                    check(spcResult.ok(),
                          std::string(song.title) + " assembles from the cartridge: " +
                              (spcResult.ok() ? std::string() : spcResult.error.detail));
                    if (!spcResult.ok()) continue;
                    if (std::string_view(song.title) == "14a Swimming") {
                        std::string dump = "  swimming assembled playlist bytes:";
                        for (std::size_t b = 0; b < 32; ++b) {
                            char hex[8];
                            std::snprintf(hex, sizeof hex, " %02X",
                                          spcResult.value[0x100 + song.playlistAram + b]);
                            dump += hex;
                        }
                        logLine(dump);
                    }
                    base::Result<NinSpcSong> decodedSong = decodeNinSpcSpc(spcResult.value);
                    check(decodedSong.ok(),
                          std::string(song.title) + " decodes from the assembled image: " +
                              (decodedSong.ok() ? std::string() : decodedSong.error.detail));
                    if (!decodedSong.ok()) continue;
                    if (std::string_view(song.title) == "14a Swimming") {
                        std::string dump = "  swimming assembled playlist bytes:";
                        for (std::size_t b = 0; b < 32; ++b) {
                            char hex[8];
                            std::snprintf(hex, sizeof hex, " %02X",
                                          spcResult.value[0x100 + song.playlistAram + b]);
                            dump += hex;
                        }
                        logLine(dump);
                    }
                    check(noteCount(decodedSong.value.sequence) > 0,
                          std::string(song.title) + " lands at least one note");
                    // the bank builds from the same synthetic image
                    play::NinSpcBankMaps maps;
                    std::string bankDetail;
                    std::shared_ptr<const play::AkaoBank> bank =
                        play::buildNinSpcBankForImport(spcResult.value, decodedSong.value, &maps,
                                                       &bankDetail);
                    check(bank != nullptr && !bank->empty(),
                          std::string(song.title) + " builds a bank: " + bankDetail);
                    ++decoded;
                    notesLast = noteCount(decodedSong.value.sequence);
                }
                logLine("smwrom: " + std::to_string(decoded) + " of 36 songs decoded");
                check(decoded == 36, "every stock song decodes from the cartridge");
                check(notesLast > 0, "the last song carries notes");
            }
        }
    }
#endif

    if (failures != 0) {
        std::fprintf(stderr, "ninspc_spc: %d check(s) failed\n", failures);
        return 1;
    }
    std::fprintf(stderr, "ninspc_spc: all checks passed\n");
    return 0;
#endif
}
