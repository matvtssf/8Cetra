// Akao Sequencer — the Lufia source-byte re-encoder. See the header for the measured contract and the named limits.

#include "akseq/codec/snes/lufia_spc_encode.h"

#include "akseq/codec/akao/akao_seq.h"
#include "akseq/codec/snes/lufia_spc.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

namespace akseq::codec::snes {
namespace {

using akseq::codec::akao::Category;
using akseq::codec::akao::Event;
using akseq::codec::akao::Sequence;
using akseq::codec::akao::Track;

constexpr std::uint32_t kAramSize = 0x10000;

std::uint16_t readWord(std::span<const std::uint8_t> aram, std::uint32_t at) {
    return static_cast<std::uint16_t>(aram[at] | (aram[at + 1] << 8));
}

const char* versionName(LufiaVersion version) {
    return version == LufiaVersion::Lufia1 ? "Lufia 1" : version == LufiaVersion::Lufia2 ? "Lufia 2" : "Lufia";
}

std::string hex4(std::uint32_t value) {
    char buffer[8] = {};
    std::snprintf(buffer, sizeof(buffer), "%04X", value);
    return std::string(buffer);
}

// THE VERBATIM FINGERPRINT: the landed decode of the base equals the model the caller edits. Compared structurally
// (driver, track count, every event's category/opcode/tick/duration/key/operands), which is exactly what the writer
// re-emits; an unedited export therefore stays byte-identical to the user's snapshot.
bool sameSong(const Sequence& a, const Sequence& b) {
    if (a.driver != b.driver || a.tracks.size() != b.tracks.size()) return false;
    for (std::size_t t = 0; t < a.tracks.size(); ++t) {
        const Track& x = a.tracks[t];
        const Track& y = b.tracks[t];
        if (x.events.size() != y.events.size()) return false;
        for (std::size_t e = 0; e < x.events.size(); ++e) {
            const Event& p = x.events[e];
            const Event& q = y.events[e];
            if (p.category != q.category || p.opcode != q.opcode || p.tick != q.tick ||
                p.duration != q.duration || p.key != q.key || p.operand != q.operand ||
                p.operandBytes != q.operandBytes || p.raw[0] != q.raw[0] || p.raw[1] != q.raw[1] ||
                p.raw[2] != q.raw[2]) {
                return false;
            }
        }
    }
    return true;
}

struct TrackStream {
    std::vector<std::uint8_t> section;
    int notes = 0;
    int events = 0;
    int dropped = 0;
};

void appendBytes(std::vector<std::uint8_t>& out, const std::uint8_t* bytes, int count) {
    for (int i = 0; i < count; ++i) out.push_back(bytes[i]);
}

TrackStream encodeTrack(const Track& track) {
    TrackStream out;
    for (const Event& event : track.events) {
        switch (event.category) {
            case Category::Note:
            case Category::Rest: {
                const int key = event.key >= 0 ? std::clamp(event.key, 0, 127) : 0;
                const std::uint8_t dur = static_cast<std::uint8_t>(
                    std::clamp(event.duration > 0 ? event.duration : (event.raw[0] != 0 ? event.raw[0] : 1), 1, 255));
                std::uint8_t gate = event.raw[1];
                if (event.category == Category::Rest) gate = 0;
                else if (gate == 0) gate = dur;  // a read edit that zeroed the gate would turn a note into a rest
                const std::uint8_t vel = event.raw[2] != 0 ? event.raw[2] : 100;
                out.section.push_back(static_cast<std::uint8_t>(key));
                out.section.push_back(dur);
                out.section.push_back(gate);
                out.section.push_back(vel);
                if (event.category == Category::Note) ++out.notes;
                ++out.events;
                break;
            }
            case Category::Tie: {
                // The Neverland stream has no separate tie byte; a tie is folded into the previous note's duration by
                // the decoder. A landed model with a Tie event here cannot be written faithfully - named, counted.
                ++out.dropped;
                break;
            }
            case Category::Control:
            case Category::Tempo: {
                if (event.opcode < 0xF0) {
                    ++out.dropped;  // a model-only control with no Neverland byte
                    break;
                }
                out.section.push_back(event.opcode);
                const int width = std::clamp<int>(event.operandBytes, 0, 3);
                appendBytes(out.section, event.raw.data(), width);
                ++out.events;
                break;
            }
            case Category::Loop:
            case Category::Jump:
            case Category::End:
            case Category::Meter:
            case Category::Unknown:
                // Section/loop/end tokens are not re-emitted: the model's events are written as ONE linear section and
                // the report names the unrolled loops. Jump/End events are the driver's own flow, not song events.
                ++out.dropped;
                break;
            default:
                ++out.dropped;
                break;
        }
    }
    out.section.push_back(0xFD);  // end_section: the playlist then advances to its $FF terminator
    ++out.events;
    return out;
}

}  // namespace

base::Result<SpcExportResult> exportLufiaSpc(std::string_view driverId,
                                             const codec::akao::Sequence& sequence,
                                             std::span<const std::uint8_t> baseSpc,
                                             const SpcExportOptions& options) {
    const LufiaVersion wanted = driverId == "lufia1"   ? LufiaVersion::Lufia1
                                : driverId == "lufia2" ? LufiaVersion::Lufia2
                                                       : LufiaVersion::Unknown;
    if (wanted == LufiaVersion::Unknown) {
        return {SpcExportResult{},
                base::Error{base::Code::UnsupportedValue,
                            "exportLufiaSpc: unknown Lufia driver id '" + std::string(driverId) + "'"}};
    }
    auto snapshotResult = SpcSnapshot::fromBytes(baseSpc);
    if (!snapshotResult.ok()) return {SpcExportResult{}, snapshotResult.error};
    SpcSnapshot snapshot = std::move(snapshotResult.value);
    const std::span<const std::uint8_t> aram = snapshot.aram();

    const LufiaProbe probe = probeLufiaSpc(aram);
    if (!probe.isLufia || probe.version == LufiaVersion::Unknown) {
        return {SpcExportResult{}, base::Error{base::Code::CorruptHeader,
                                               "exportLufiaSpc: the base snapshot does not probe as a Lufia driver: " +
                                                   probe.reason}};
    }
    if (probe.version != wanted) {
        return {SpcExportResult{}, base::Error{base::Code::UnsupportedVersion,
                                               "exportLufiaSpc: the base snapshot is " +
                                                   std::string(versionName(probe.version)) + " but the target is " +
                                                   std::string(versionName(wanted))}};
    }
    const std::uint32_t header = probe.seqHeaderAram;
    const std::uint32_t headerSize = wanted == LufiaVersion::Lufia1 ? 0x40u : 0x50u;
    if (header == 0 || header + headerSize > kAramSize) {
        return {SpcExportResult{}, base::Error{base::Code::CorruptHeader,
                                               "exportLufiaSpc: the base snapshot's song header is not readable"}};
    }

    // ---- the verbatim anchor: an unedited model exports the base's own bytes ----
    auto baseDecoded = decodeLufiaSpc(baseSpc);
    if (baseDecoded.ok() && sameSong(baseDecoded.value.sequence, sequence)) {
        if (!options.title.empty()) snapshot.setTitle(options.title);
        SpcExportResult result;
        result.spc = snapshot.toBytes();
        result.tracksWritten = static_cast<int>(baseDecoded.value.sequence.tracks.size());
        for (const Track& track : baseDecoded.value.sequence.tracks) {
            for (const Event& event : track.events) {
                if (event.category == Category::Note) ++result.notesWritten;
                ++result.eventsWritten;
            }
        }
        result.diagnostics.push_back(std::string(versionName(wanted)) +
                                     " output: the song is UNEDITED, so the export is the base snapshot byte for byte "
                                     "(the native anchor; only the ID666 title may differ)");
        return base::Result<SpcExportResult>{std::move(result), {}};
    }

    // ---- the re-encode: keep the base header bytes (name/timer/track entries/tables), rewrite the playlists ----
    const std::uint32_t dataStart = (header + headerSize + 1u) & ~1u;
    std::uint32_t ceiling = kAramSize;
    if (probe.instrTableAram >= dataStart && probe.instrTableAram < ceiling) ceiling = probe.instrTableAram;
    const std::uint16_t dirPage = snapshot.dspReg(0x5D);
    if (dirPage != 0) {
        const std::uint32_t dir = static_cast<std::uint32_t>(dirPage) << 8;
        for (std::uint32_t i = 0; i < 64; ++i) {
            const std::uint32_t entry = dir + i * 4;
            if (entry + 4 > kAramSize) break;
            const std::uint16_t start = readWord(aram, entry);
            if (start == 0 || start == 0xFFFF) continue;
            if (start >= dataStart && start < ceiling) ceiling = start;
        }
    }
    const std::uint32_t esa = static_cast<std::uint32_t>(snapshot.dspReg(0x6D)) << 8;
    if (esa >= dataStart && esa < ceiling) ceiling = esa;
    if (ceiling <= dataStart) {
        return {SpcExportResult{}, base::Error{base::Code::EventLimit,
                                               "exportLufiaSpc: the base snapshot has no free ARAM above its song "
                                               "header (the instrument table or samples begin at once)"}};
    }

    int writable = std::min<int>(static_cast<int>(sequence.tracks.size()), options.maxTracks);
    writable = std::min(writable, 8);
    if (writable <= 0) {
        return {SpcExportResult{}, base::Error{base::Code::UnsupportedValue,
                                               "exportLufiaSpc: the export asks for 0 tracks"}};
    }

    std::vector<TrackStream> streams;
    streams.reserve(static_cast<std::size_t>(writable));
    for (int t = 0; t < writable; ++t) streams.push_back(encodeTrack(sequence.tracks[static_cast<std::size_t>(t)]));

    // Layout: header, then per track [section bytes][2-byte BE pointer playlist: BE16(section), $FF].
    std::uint32_t cursor = dataStart;
    std::vector<std::uint16_t> sectionAt(static_cast<std::size_t>(writable), 0);
    std::vector<std::uint16_t> playlistAt(static_cast<std::size_t>(writable), 0);
    int notesWritten = 0;
    int eventsWritten = 0;
    int droppedEvents = 0;
    for (int t = 0; t < writable; ++t) {
        const std::uint32_t need = static_cast<std::uint32_t>(streams[static_cast<std::size_t>(t)].section.size()) + 3;
        if (cursor + need > ceiling) {
            return {SpcExportResult{},
                    base::Error{base::Code::EventLimit,
                                "exportLufiaSpc: the encoded tracks need " + std::to_string(need) +
                                    " more byte(s) for track " + std::to_string(t + 1) + " but only " +
                                    std::to_string(ceiling > cursor ? ceiling - cursor : 0u) +
                                    " are free above the song header (the writer never truncates)"}};
        }
        sectionAt[static_cast<std::size_t>(t)] = static_cast<std::uint16_t>(cursor);
        cursor += static_cast<std::uint32_t>(streams[static_cast<std::size_t>(t)].section.size());
        playlistAt[static_cast<std::size_t>(t)] = static_cast<std::uint16_t>(cursor);
        cursor += 3;  // BE16 pointer + $FF terminator
        notesWritten += streams[static_cast<std::size_t>(t)].notes;
        eventsWritten += streams[static_cast<std::size_t>(t)].events;
        droppedEvents += streams[static_cast<std::size_t>(t)].dropped;
    }

    for (int t = 0; t < writable; ++t) {
        const TrackStream& stream = streams[static_cast<std::size_t>(t)];
        if (!snapshot.writeAramBlock(sectionAt[static_cast<std::size_t>(t)], stream.section)) {
            return {SpcExportResult{}, base::Error{base::Code::EventLimit,
                                                   "exportLufiaSpc: a section write left ARAM"}};
        }
        const std::uint16_t section = sectionAt[static_cast<std::size_t>(t)];
        const std::uint16_t playlist = playlistAt[static_cast<std::size_t>(t)];
        // THE PLAYLIST ENTRY IS RELATIVE ON LUFIA 2 (the decoder adds the header to it, docs/179): L1 stores the
        // absolute section address, L2 stores section - header. Writing an absolute address here made L2 walk into
        // unrelated ARAM (measured before the fix: a 119-note song decoded as 3366 notes).
        const std::uint16_t sectionRef =
            wanted == LufiaVersion::Lufia1 ? section : static_cast<std::uint16_t>(section - header);
        snapshot.writeAram(static_cast<std::uint16_t>(playlist), static_cast<std::uint8_t>(sectionRef >> 8));
        snapshot.writeAram(static_cast<std::uint16_t>(playlist + 1), static_cast<std::uint8_t>(sectionRef & 0xFF));
        snapshot.writeAram(static_cast<std::uint16_t>(playlist + 2), 0xFF);
        // The header's playlist pointer: absolute for Lufia 1, relative to the header for Lufia 2.
        const std::uint16_t stored =
            wanted == LufiaVersion::Lufia1 ? playlist
                                           : static_cast<std::uint16_t>(playlist - header);
        snapshot.writeAramWord(static_cast<std::uint16_t>(header + 0x20 + static_cast<std::uint32_t>(t) * 2),
                               stored);
        // A track the base header had disabled but the model now plays is enabled; a percussion track keeps the $80 bit.
        const std::uint8_t entry = aram[header + 0x10 + static_cast<std::uint32_t>(t)];
        if (entry == 0xFF && !stream.section.empty()) {
            const bool percussion = sequence.tracks[static_cast<std::size_t>(t)].voiceKind ==
                                    akseq::codec::akao::VoiceKind::Percussion;
            snapshot.writeAram(static_cast<std::uint16_t>(header + 0x10 + static_cast<std::uint32_t>(t)),
                               percussion ? 0x80 : 0x00);
        }
    }

    // THE START SECTION: the measured load-song routine initialises state from the header already in ARAM. Registers are
    // left as the base capture had them (the routine reads the header itself); the one -$12-shifted fixture's loader
    // address comes from the probe, not a constant.
    snapshot.setPc(probe.loadSongAram);

    SpcExportResult result;
    result.spc = snapshot.toBytes();
    result.tracksWritten = writable;
    result.notesWritten = notesWritten;
    result.eventsWritten = eventsWritten;
    result.droppedTracks = static_cast<int>(sequence.tracks.size()) - writable;
    result.droppedEvents = droppedEvents;
    result.regionBytesUsed = static_cast<int>(cursor - dataStart);
    result.regionBytesAvailable = static_cast<int>(ceiling - dataStart);
    result.diagnostics.push_back(
        std::string(versionName(wanted)) +
        " output: EDITED song re-encoded - the base header bytes (name, timer, track entries) and the instrument/"
        "percussion/FIR/sample tables are kept; the eight playlist pointers are rewritten (absolute on Lufia 1, relative "
        "on Lufia 2); each track is one linear section ending $FD with a BE16 playlist pointer + $FF terminator. The PC "
        "resumes at the MEASURED load-song routine $" +
        hex4(probe.loadSongAram) +
        ". Loops are written UNROLLED and the section/loop tokens are not re-emitted; hardware start behaviour is NOT "
        "oracle-verified in this environment.");
    result.diagnostics.push_back(std::string(versionName(wanted)) + " output: " + std::to_string(writable) +
                                 " track(s), " + std::to_string(notesWritten) + " note(s), " +
                                 std::to_string(eventsWritten) + " event(s) written; region " +
                                 std::to_string(cursor - dataStart) + "/" + std::to_string(ceiling - dataStart) +
                                 " byte(s)");
    return base::Result<SpcExportResult>{std::move(result), {}};
}

}  // namespace akseq::codec::snes
