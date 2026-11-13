// Akao Sequencer — the SD2 / SD3 / SMRPG `.spc` writer implementation. See the header for the
// verbatim-first contract; docs/133 section 5 and docs/134 name the full re-encoder as the
// follow-up this file's refusal points at.

#include "akseq/codec/snes/sd2_suzuki_spc_encode.h"

#include "akseq/codec/snes/akao_snes_v1.h"
#include "akseq/codec/snes/akao_snes_v3.h"
#include "akseq/codec/snes/akao_snes_v3_convert.h"
#include "akseq/codec/snes/suzuki_spc.h"
#include "akseq/play/akao_bank.h"
#include "akseq/codec/snes/suzuki_to_akao.h"

#include <algorithm>
#include <cstring>

namespace akseq::codec::snes {
namespace {

using akseq::codec::akao::Category;
using akseq::codec::akao::Event;
using akseq::codec::akao::Sequence;

constexpr std::size_t kHeaderSize = 0x100;
constexpr std::size_t kAramSize = 0x10000;

// The same per-track event-stream fingerprint the N-SPC writer uses: count, end tick, and the
// opcode/operand bytes of every event, so any edit (a moved note, a changed velocity, one added
// event) breaks equality and the verbatim copy is refused rather than mis-shipped.
[[nodiscard]] std::string fingerprint(const Sequence& seq) {
    std::string fp;
    for (const auto& track : seq.tracks) {
        fp += std::to_string(track.events.size());
        fp += ':';
        fp += std::to_string(track.endTick);
        fp += ':';
        for (const auto& e : track.events) {
            fp += static_cast<char>((e.opcode >> 4) & 0xf);
            fp += static_cast<char>(e.opcode & 0xf);
            for (int i = 0; i < e.operandBytes; ++i) {
                fp += static_cast<char>(e.raw[static_cast<std::size_t>(i)]);
            }
            // THE NOTE IDENTITY TOO: an edit can move key/duration without touching the opcode
            // byte (the model carries them as fields), and the first version of this fingerprint
            // let a transposed note export verbatim - caught by the gate, fixed here.
            fp += static_cast<char>((static_cast<std::uint32_t>(e.key) >> 8) & 0xff);
            fp += static_cast<char>(e.key & 0xff);
            fp += static_cast<char>((static_cast<std::uint32_t>(e.deltaTime) >> 8) & 0xff);
            fp += static_cast<char>(e.deltaTime & 0xff);
        }
        fp += '|';
    }
    return fp;
}

// The verbatim body shared by both families: ID666 song-name patch, optional echo registers
// (masked compare, so a raw high nibble is not "a difference"), and the byte-equality report.
[[nodiscard]] SpcExportResult finishVerbatim(const std::vector<std::uint8_t>& base,
                                             const Sequence& sequence,
                                             const SpcExportOptions& options) {
    SpcExportResult result;
    std::vector<std::uint8_t> out(base.begin(), base.end());
    if (!options.title.empty()) {
        std::memset(out.data() + 0x2e, 0, 32);
        std::memcpy(out.data() + 0x2e, options.title.data(),
                    std::min<std::size_t>(32, options.title.size()));
    }
    // THE ECHO REGISTERS ARE NOT TOUCHED in verbatim mode: the base IS the song the user opened,
    // so its own DSP state is correct by definition, and the model's snesEcho was READ from these
    // same bytes. (The N-SPC writer patches only on a masked difference; here the fingerprint has
    // already proven the model came from this base, so any write would be a no-op or a mistake.)
    result.tracksWritten = static_cast<int>(sequence.tracks.size());
    for (const auto& track : sequence.tracks) {
        result.notesWritten += static_cast<int>(std::count_if(
            track.events.begin(), track.events.end(),
            [](const Event& e) { return e.category == Category::Note; }));
        result.eventsWritten += static_cast<int>(track.events.size());
    }
    std::size_t diffs = 0;
    for (std::size_t i = 0; i < base.size() && i < out.size(); ++i) {
        if (base[i] != out[i]) ++diffs;
    }
    result.regionBytesUsed = static_cast<int>(diffs);
    result.regionBytesAvailable = static_cast<int>(base.size());
    result.diagnostics.push_back(
        "verbatim export: the snapshot is the song's own bytes, unmodified (" +
        std::to_string(diffs) + " byte(s) patched: ID666 name)");
    result.spc = std::move(out);
    return result;
}

[[nodiscard]] base::Result<SpcExportResult> refusePending(std::string_view game,
                                                          const char* familyDoc) {
    base::Result<SpcExportResult> r;
    r.error = {base::Code::UnsupportedValue,
               std::string(game) +
                   ": the song was EDITED after import, and this family's native re-encoder is "
                   "PENDING (Phase C follows, " +
                   std::string(familyDoc) +
                   "); the verbatim path only exports the snapshot's own bytes. No implicit "
                   "fallback driver was used — pick an explicit cross-target to convert elsewhere"};
    return r;
}

}  // namespace

namespace {

// THE SD2 START-SONG PAIR, measured over all 69 SD2 fixtures (2026-11-15, docs/189 189.10.1): the FF5 writer's
// 16-byte start-body literal with SD2's own CALL operand at index 5 (wildcard, measured $061B in every fixture), and
// the header-load loop at body+$0x85 reading the $1A00 header. The FF5 constants are $0DA8/$0E47 (+$0x9F) with a $1C
// header; SD2's driver sits $0x200 lower and its header is $1A00.
constexpr std::uint8_t kSd2StartPrefix[] = {0xE8, 0xFF, 0x8D, 0x5C, 0x3F};
constexpr std::uint8_t kSd2StartRest[] = {0x06, 0x8F, 0x00, 0xF1, 0x8F, 0x40, 0xFA, 0x8F, 0x01, 0xF1};
constexpr std::uint16_t kSd2StartToLoader = 0x85;
constexpr std::uint8_t kSd2LoadPattern[] = {0xCD, 0x10, 0xF5, 0x01, 0x1A, 0xD4, 0x0B, 0x1D, 0xD0, 0xF8};

}  // namespace

Sd2SongStart probeSd2SongStart(std::span<const std::uint8_t> aram) {
  Sd2SongStart result;
  if (aram.size() < 0x10000) {
    result.detail = "the ARAM image is not a full 64 KiB, so the driver cannot be searched";
    return result;
  }
  for (std::size_t at = 0x0200; at + 16 + kSd2StartToLoader + sizeof(kSd2LoadPattern) <= 0x10000; ++at) {
    bool prefixOk = true;
    for (std::size_t i = 0; i < sizeof(kSd2StartPrefix); ++i) {
      if (aram[at + i] != kSd2StartPrefix[i]) {
        prefixOk = false;
        break;
      }
    }
    if (!prefixOk) continue;
    bool restOk = true;
    for (std::size_t i = 0; i < sizeof(kSd2StartRest); ++i) {
      if (aram[at + 6 + i] != kSd2StartRest[i]) {
        restOk = false;
        break;
      }
    }
    if (!restOk) continue;
    const std::size_t loader = at + kSd2StartToLoader;
    bool loaderOk = true;
    for (std::size_t i = 0; i < sizeof(kSd2LoadPattern); ++i) {
      if (aram[loader + i] != kSd2LoadPattern[i]) {
        loaderOk = false;
        break;
      }
    }
    if (!loaderOk) continue;
    result.found = true;
    result.entry = static_cast<std::uint16_t>(at);
    result.loader = static_cast<std::uint16_t>(loader);
    result.detail = "SD2 start-song body at ARAM " + std::to_string(at) + " and header-load loop at " +
                    std::to_string(loader) + " (body+" + std::to_string(kSd2StartToLoader) + ")";
    return result;
  }
  result.detail =
      "the base does not carry the SD2 start-song pair (the 16-byte start body with its call operand, followed at "
      "+$0x85 by the $1A00 header-load loop); this writer will not redirect the APU into a guess";
  return result;
}

base::Result<SpcExportResult> exportSd2Spc(const Sequence& sequence,
                                           std::span<const std::uint8_t> baseSpc,
                                           const SpcExportOptions& options) {
    if (baseSpc.size() < kHeaderSize + kAramSize + 0x80) {
        base::Result<SpcExportResult> r;
        r.error = {base::Code::CorruptHeader, "the driver base is not a complete .spc snapshot"};
        return r;
    }
    const SpcFile base = [&] {
        auto loaded = loadSpc(baseSpc);
        return loaded.ok() ? std::move(loaded.value) : SpcFile{};
    }();
    const Sd2Probe probe = probeSd2Spc(base);
    if (!probe.isSd2) {
        base::Result<SpcExportResult> r;
        r.error = {base::Code::UnsupportedVersion,
                   "the driver base is not a Seiken Densetsu 2 (AKAO SNES V3-SD2) snapshot (" +
                       (probe.reason.empty() ? std::string("probe did not match")
                                             : probe.reason) +
                       "); writing one game's song on another game's driver is refused by name"};
        return r;
    }
    // The model must be THIS family's conversion. An AKAO-model request is not enough — an FF5
    // song's model looks identical in shape — so the base is RE-DECODED as SD2 and the converted
    // result is what the fingerprint compares. A sequence the converter did not produce cannot
    // pass, which is the guard that keeps cross-family songs out of the verbatim path.
    Ff5DecodeOptions sd2Opts;
    sd2Opts.profile = AkaoV3Profile::Sd2;
    auto baseSong = decodeFf5SpcSong(baseSpc, sd2Opts);
    if (!baseSong.ok() || baseSong.value.profile != AkaoV3Profile::Sd2) {
        base::Result<SpcExportResult> r;
        r.error = {base::Code::UnsupportedVersion,
                   "the driver base did not re-decode as Seiken Densetsu 2 (" +
                       (baseSong.ok() ? std::string("profile is ") +
                                            akaoV3ProfileName(baseSong.value.profile)
                                      : baseSong.error.detail) +
                       ")"};
        return r;
    }
    auto converted = convertFf5SongToFf7(baseSong.value, Ff5ConvertOptions{});
    if (!converted.ok()) {
        base::Result<SpcExportResult> r;
        r.error = converted.error;
        return r;
    }
    if (fingerprint(converted.value) != fingerprint(sequence)) {
        return refusePending("Seiken Densetsu 2", "docs/133 section 5");
    }
    base::Result<SpcExportResult> r;
    r.value = finishVerbatim(
        std::vector<std::uint8_t>(baseSpc.begin(), baseSpc.end()), sequence, options);
    return r;
}

base::Result<SpcExportResult> exportSuzukiSpc(std::string_view driverId, const Sequence& sequence,
                                              std::span<const std::uint8_t> baseSpc,
                                              const SpcExportOptions& options) {
    const SuzukiVersion wanted = driverId == "sd3"   ? SuzukiVersion::Sd3
                                 : driverId == "smrpg" ? SuzukiVersion::Smr
                                                       : SuzukiVersion::Unknown;
    if (wanted == SuzukiVersion::Unknown) {
        base::Result<SpcExportResult> r;
        r.error = {base::Code::UnsupportedVersion,
                   std::string(driverId) + " is not a SuzukiSnes output target"};
        return r;
    }
    if (sequence.driver != akseq::codec::akao::SourceDriver::Akao) {
        base::Result<SpcExportResult> r;
        r.error = {base::Code::UnsupportedVersion,
                   std::string(driverId) + " output: the model must be this game's own conversion"};
        return r;
    }
    if (baseSpc.size() < kHeaderSize + kAramSize + 0x80) {
        base::Result<SpcExportResult> r;
        r.error = {base::Code::CorruptHeader, "the driver base is not a complete .spc snapshot"};
        return r;
    }
    const std::span<const std::uint8_t> baseAram = baseSpc.subspan(kHeaderSize, kAramSize);
    const SuzukiProbe probe = probeSuzukiSpc(baseAram);
    if (!probe.isSuzuki || probe.version != wanted) {
        base::Result<SpcExportResult> r;
        r.error = {base::Code::UnsupportedVersion,
                   "the driver base is not a " + std::string(suzukiVersionName(wanted)) +
                       " snapshot (" +
                       (probe.isSuzuki ? suzukiVersionName(probe.version)
                                       : (probe.reason.empty() ? "no Suzuki song-load pattern"
                                                               : probe.reason)) +
                       "); writing one game's song on another game's driver is refused by name"};
        return r;
    }
    auto baseSong = decodeSuzukiSpc(baseSpc);
    if (!baseSong.ok()) {
        base::Result<SpcExportResult> r;
        r.error = baseSong.error;
        return r;
    }
    // THE REQUEST IS THE BRIDGED MODEL (the shell loads `suzukiToAkao(song.sequence, bridge)`),
    // so the fingerprint compares against the SAME bridge output — the maps from the same bank
    // builder, the song's own loop ticks, and its head tempo — never the pre-bridge model.
    play::SuzukiBankMaps maps;
    std::string bankDetail;
    std::shared_ptr<const play::AkaoBank> bank =
        play::buildSuzukiSpcBankForImport(baseSpc, baseSong.value, &maps, &bankDetail);
    SuzukiTargetOptions bridge;
    bridge.programMap = &maps.programMap;
    bridge.kitRow = &maps.kitRow;
    // THE KIT AND VOLUME MAPS TOO: the shell's bridge emits the measured kit fields (pitch
    // key, volume, pan) and the program volume as expression events; a re-bridge without
    // them produces a different stream and the fingerprint would refuse every verbatim
    // export (measured: the round that added the fields initially missed this site).
    bridge.kitKey = &maps.kitKey;
    bridge.kitVolume = &maps.kitVolume;
    bridge.kitPan = &maps.kitPan;
    bridge.programVolume = &maps.programVolume;
    bridge.loopStartTick = baseSong.value.loopsForever ? baseSong.value.loopTick : -1;
    bridge.loopEndTick = baseSong.value.loopsForever ? baseSong.value.loopEndTick : -1;
    bridge.headTempoPeriod = suzukiTempoPeriodFor(0x81);
    for (const auto& track : baseSong.value.sequence.tracks) {
        bool found = false;
        for (const auto& e : track.events) {
            if (e.category == Category::Tempo && e.mnemonic != nullptr &&
                std::string_view(e.mnemonic) == "Tempo") {
                bridge.headTempoPeriod =
                    suzukiTempoPeriodFor(static_cast<std::uint8_t>(e.raw[0]));
                found = true;
                break;
            }
        }
        if (found) break;
    }
    SuzukiTargetSong bridged = suzukiToAkao(baseSong.value.sequence, bridge);
    if (fingerprint(bridged.sequence) != fingerprint(sequence)) {
        return refusePending(suzukiVersionName(wanted), "docs/134");
    }
    base::Result<SpcExportResult> r;
    r.value = finishVerbatim(
        std::vector<std::uint8_t>(baseSpc.begin(), baseSpc.end()), sequence, options);
    return r;
}

}  // namespace akseq::codec::snes
