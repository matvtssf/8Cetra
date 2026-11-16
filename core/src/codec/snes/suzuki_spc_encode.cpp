// Akao Sequencer — the Suzuki source-byte re-encoder. See the header for the measured contract and the named limits.

#include "akseq/codec/snes/suzuki_spc_encode.h"

#include "akseq/codec/akao/akao_seq.h"
#include "akseq/codec/snes/suzuki_spc.h"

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

constexpr std::uint32_t kSuzukiAramSize = 0x10000;

std::uint16_t readWord(std::span<const std::uint8_t> aram, std::uint32_t at) {
    return static_cast<std::uint16_t>(aram[at] | (aram[at + 1] << 8));
}

// The version's probe id mapping. Bahamut is refused by name (no fixture set to verify a writer against).
base::Result<SuzukiVersion> versionForDriverId(std::string_view driverId) {
    if (driverId == "sd3") return base::Result<SuzukiVersion>{SuzukiVersion::Sd3, {}};
    if (driverId == "smrpg") return base::Result<SuzukiVersion>{SuzukiVersion::Smr, {}};
    if (driverId == "bahamut") {
        return base::Result<SuzukiVersion>{
            SuzukiVersion::Unknown,
            base::Error{base::Code::UnsupportedVersion,
                        "the Suzuki re-encoder does not cover Bahamut Lagoon (BL) - no fixture set exists in this "
                        "tree to verify an edited export against"}};
    }
    return base::Result<SuzukiVersion>{
        SuzukiVersion::Unknown,
        base::Error{base::Code::UnsupportedValue,
                    "exportSuzukiSequence: unknown Suzuki driver id '" + std::string(driverId) + "'"}};
}

constexpr std::uint8_t kOpEnd = 0xD0;
constexpr std::uint8_t kOpLoopStart = 0xD4;
constexpr std::uint8_t kOpLoopEnd = 0xD5;
constexpr std::uint8_t kOpLoopBreak = 0xD6;
constexpr std::uint8_t kOpLoopPoint = 0xD7;
constexpr std::uint8_t kOpOctave = 0xC6;
constexpr std::uint8_t kOpOctaveUp = 0xC4;
constexpr std::uint8_t kOpOctaveDown = 0xC5;
constexpr std::uint8_t kOpPercussionOn = 0xEE;
constexpr std::uint8_t kOpTransposeAbs = 0xEC;
constexpr std::uint8_t kOpTransposeRel = 0xED;
constexpr std::uint8_t kOpJumpSfxLo = 0xCD;
constexpr std::uint8_t kOpJumpSfxHi = 0xCE;
constexpr std::uint8_t kOpCallSfxLo = 0xFC;
constexpr std::uint8_t kOpCallSfxHi = 0xFD;
constexpr std::uint8_t kOpUnmapped = 0xE1;

bool shouldSkipCommand(std::uint8_t op) {
    switch (op) {
        case kOpEnd:
        case kOpLoopStart:
        case kOpLoopEnd:
        case kOpLoopBreak:
        case kOpLoopPoint:
        case kOpOctave:
        case kOpOctaveUp:
        case kOpOctaveDown:
        case kOpTransposeAbs:
        case kOpTransposeRel:
        case kOpJumpSfxLo:
        case kOpJumpSfxHi:
        case kOpCallSfxLo:
        case kOpCallSfxHi:
        case kOpUnmapped:
        case kOpPercussionOn:
            return true;
        default:
            return false;
    }
}

int noteIndexFor(std::uint8_t op) { return static_cast<int>(op) % 14; }
int durationIndexFor(std::uint8_t op) { return static_cast<int>(op) / 14; }

struct EncodedTrack {
    std::vector<std::uint8_t> bytes;
    int notes = 0;
    int events = 0;
    int dropped = 0;
};

void emitRest(EncodedTrack& out, std::int32_t ticks, SuzukiVersion version) {
    const auto ladder = suzukiNoteDurationTable();
    while (ticks > 0) {
        int chunk = std::min<std::int32_t>(ticks, 0xFF);
        int index = -1;
        for (std::size_t i = 0; i < ladder.size(); ++i) {
            if (ladder[i] == chunk) {
                index = static_cast<int>(i);
                break;
            }
        }
        if (index >= 0) {
            out.bytes.push_back(static_cast<std::uint8_t>(index * 14 + 12));  // noteIndex 12 = rest
            ticks -= chunk;
        } else {
            out.bytes.push_back(static_cast<std::uint8_t>(13 * 14 + 12));  // explicit-length rest
            out.bytes.push_back(static_cast<std::uint8_t>(version == SuzukiVersion::Sd3 ? chunk - 1 : chunk));
            ticks -= chunk;
        }
        ++out.events;
    }
}

void emitTimed(EncodedTrack& out, int noteIndex, std::int32_t ticks, bool isNote, SuzukiVersion version) {
    const auto ladder = suzukiNoteDurationTable();
    while (ticks > 0) {
        int chunk = std::min<std::int32_t>(ticks, 0xFF);
        int index = -1;
        for (std::size_t i = 0; i < ladder.size(); ++i) {
            if (ladder[i] == chunk) {
                index = static_cast<int>(i);
                break;
            }
        }
        if (index >= 0) {
            out.bytes.push_back(static_cast<std::uint8_t>(index * 14 + noteIndex));
            ticks -= chunk;
        } else {
            out.bytes.push_back(static_cast<std::uint8_t>(13 * 14 + noteIndex));
            out.bytes.push_back(static_cast<std::uint8_t>(version == SuzukiVersion::Sd3 ? chunk - 1 : chunk));
            ticks -= chunk;
        }
        if (isNote) ++out.notes;
        ++out.events;
    }
}

EncodedTrack encodeTrack(const Track& track, SuzukiVersion version) {
    EncodedTrack out;
    const bool percussion = track.voiceKind == akseq::codec::akao::VoiceKind::Percussion;
    int octave = 6;  // the driver's resetVars default (docs/134: octave start 6)
    if (percussion) {
        out.bytes.push_back(kOpPercussionOn);
        ++out.events;
    }
    std::int32_t cursor = 0;
    for (const Event& event : track.events) {
        switch (event.category) {
            case Category::Note: {
                if (event.key < 0) {
                    ++out.dropped;
                    break;
                }
                if (event.tick > cursor) emitRest(out, event.tick - cursor, version);
                if (percussion) {
                    const int index = event.key - 60;
                    if (index < 0 || index > 11) {
                        ++out.dropped;  // the percussion key space is 60..71 (docs/134)
                        cursor = event.tick + std::max<std::int32_t>(1, event.duration);
                        break;
                    }
                    emitTimed(out, index, std::max<std::int32_t>(1, event.duration), true, version);
                } else {
                    int pitch = std::clamp(event.key, 0, 127);
                    const int wantedOctave = pitch / 12;
                    const int index = pitch - wantedOctave * 12;
                    if (wantedOctave != octave) {
                        out.bytes.push_back(kOpOctave);
                        out.bytes.push_back(static_cast<std::uint8_t>(wantedOctave));
                        octave = wantedOctave;
                        ++out.events;
                    }
                    emitTimed(out, index, std::max<std::int32_t>(1, event.duration), true, version);
                }
                cursor = event.tick + std::max<std::int32_t>(1, event.duration);
                break;
            }
            case Category::Tie:
            case Category::Rest: {
                if (event.tick > cursor) emitRest(out, event.tick - cursor, version);
                const int index = event.category == Category::Tie ? 13 : 12;
                emitTimed(out, index, std::max<std::int32_t>(1, event.duration), false, version);
                cursor = event.tick + std::max<std::int32_t>(1, event.duration);
                break;
            }
            default: {
                if (event.opcode == 0xDE && event.mnemonic != nullptr) {
                    // program change: keep the source opcode/operand.
                }
                if (shouldSkipCommand(event.opcode)) {
                    ++out.dropped;
                    break;
                }
                const int width = suzukiOperandWidth(event.opcode, version);
                if (width < 0) {
                    ++out.events;
                } else {
                    out.bytes.push_back(event.opcode);
                    for (int i = 0; i < width; ++i) {
                        out.bytes.push_back(event.raw[static_cast<std::size_t>(i)]);
                    }
                    ++out.events;
                }
                break;
            }
        }
    }
    out.bytes.push_back(kOpEnd);
    ++out.events;
    return out;
}

}  // namespace

base::Result<SpcExportResult> exportSuzukiSequence(std::string_view driverId,
                                                   const codec::akao::Sequence& sequence,
                                                   std::span<const std::uint8_t> baseSpc,
                                                   const SpcExportOptions& options) {
    auto versionResult = versionForDriverId(driverId);
    if (!versionResult.ok()) return {SpcExportResult{}, versionResult.error};
    const SuzukiVersion version = versionResult.value;

    auto snapshotResult = SpcSnapshot::fromBytes(baseSpc);
    if (!snapshotResult.ok()) return {SpcExportResult{}, snapshotResult.error};
    SpcSnapshot snapshot = std::move(snapshotResult.value);
    const std::span<const std::uint8_t> aram = snapshot.aram();

    const SuzukiProbe probe = probeSuzukiSpc(aram);
    if (!probe.isSuzuki || probe.version == SuzukiVersion::Unknown) {
        return {SpcExportResult{}, base::Error{base::Code::CorruptHeader,
                                               "exportSuzukiSequence: the base snapshot does not probe as a Suzuki "
                                               "driver: " + probe.reason}};
    }
    if (probe.version != version) {
        return {SpcExportResult{}, base::Error{base::Code::UnsupportedVersion,
                                               "exportSuzukiSequence: the base snapshot is " +
                                                   std::string(suzukiVersionName(probe.version)) + " but the target is " +
                                                   std::string(suzukiVersionName(version))}};
    }
    const std::uint32_t seqHeader = probe.seqHeaderAram;
    if (seqHeader == 0 || seqHeader + 16 > kSuzukiAramSize) {
        return {SpcExportResult{}, base::Error{base::Code::CorruptHeader,
                                               "exportSuzukiSequence: the base snapshot's sequence header is not "
                                               "readable"}};
    }
    std::uint32_t kitAt = seqHeader;
    std::uint32_t ptrAt = 0;
    if (version == SuzukiVersion::Sd3) {
        ptrAt = seqHeader;
        kitAt = seqHeader + 16;
    }
    // Walk the kit block to its end (5-byte entries, terminated by a byte >= 0x80) — the decoder's parseHeader law.
    std::uint32_t kitCursor = kitAt;
    while (kitCursor < kSuzukiAramSize && aram[kitCursor] < 0x80) kitCursor += 5;
    if (kitCursor >= kSuzukiAramSize) {
        return {SpcExportResult{}, base::Error{base::Code::CorruptHeader,
                                               "exportSuzukiSequence: the base snapshot's kit block has no "
                                               "terminator"}};
    }
    ++kitCursor;  // the terminator byte belongs to the block
    if (version != SuzukiVersion::Sd3) ptrAt = kitCursor;
    if (ptrAt + 16 > kSuzukiAramSize) {
        return {SpcExportResult{}, base::Error{base::Code::CorruptHeader,
                                               "exportSuzukiSequence: the base snapshot's pointer table runs past "
                                               "ARAM"}};
    }
    // The kit block and the pointer table are preserved/rewritten in place; the streams go after both.
    const std::uint32_t headerEnd = std::max(kitCursor, ptrAt + 16);
    const std::uint32_t dataStart = headerEnd;

    // The tracks beyond the S-DSP's eight voices are dropped BY NAME (the same contract as every SNES writer).
    int writable = std::min<int>(static_cast<int>(sequence.tracks.size()), options.maxTracks);
    writable = std::min(writable, 8);
    if (writable <= 0) {
        return {SpcExportResult{}, base::Error{base::Code::UnsupportedValue,
                                               "exportSuzukiSequence: the export asks for 0 tracks"}};
    }

    // Capacity ceiling: the first DIR sample at/above the song data, and the echo buffer's page. The base's sample bank
    // is kept (docs/189's rule), so a track region that would cover it is refused by name instead of truncating.
    std::uint16_t dirPage = snapshot.dspReg(0x5D);
    std::uint32_t ceiling = kSuzukiAramSize;
    if (dirPage != 0) {
        const std::uint32_t dir = static_cast<std::uint32_t>(dirPage) << 8;
        for (std::uint32_t i = 0; i < 64; ++i) {
            const std::uint32_t entry = dir + i * 4;
            if (entry + 4 > kSuzukiAramSize) break;
            const std::uint16_t start = readWord(aram, entry);
            if (start == 0 || start == 0xFFFF) continue;
            if (start >= dataStart && start < ceiling) ceiling = start;
        }
    }
    const std::uint32_t esa = static_cast<std::uint32_t>(snapshot.dspReg(0x6D)) << 8;
    if (esa >= dataStart && esa < ceiling) ceiling = esa;
    if (ceiling <= dataStart) {
        return {SpcExportResult{}, base::Error{base::Code::EventLimit,
                                               "exportSuzukiSequence: the base snapshot has no free ARAM above its "
                                               "song header (samples/echo begin at or before the data start)"}};
    }

    std::vector<EncodedTrack> encoded;
    encoded.reserve(static_cast<std::size_t>(writable));
    std::uint32_t cursor = dataStart;
    std::vector<std::uint16_t> starts(8, 0);
    int notesWritten = 0;
    int eventsWritten = 0;
    int droppedEvents = 0;
    for (int track = 0; track < writable; ++track) {
        EncodedTrack bytes = encodeTrack(sequence.tracks[static_cast<std::size_t>(track)], version);
        if (cursor + bytes.bytes.size() > ceiling) {
            return {SpcExportResult{}, base::Error{base::Code::EventLimit,
                                                   "exportSuzukiSequence: the encoded tracks need " +
                                                       std::to_string(bytes.bytes.size()) +
                                                       " more byte(s) but only " +
                                                       std::to_string(ceiling > cursor ? ceiling - cursor : 0u) +
                                                       " are free above the song header"}};
        }
        starts[static_cast<std::size_t>(track)] = static_cast<std::uint16_t>(cursor);
        notesWritten += bytes.notes;
        eventsWritten += bytes.events;
        droppedEvents += bytes.dropped;
        encoded.push_back(std::move(bytes));
        cursor += static_cast<std::uint32_t>(encoded.back().bytes.size());
    }
    // Unused tracks point at the region's end (they are silent: their slot is simply not started).
    for (int track = writable; track < 8; ++track) starts[static_cast<std::size_t>(track)] = static_cast<std::uint16_t>(cursor);

    // ---- write the streams, then the eight pointers (the kit block and everything else stay as the base had it) ----
    std::uint32_t at = dataStart;
    for (const EncodedTrack& track : encoded) {
        if (!snapshot.writeAramBlock(static_cast<std::uint16_t>(at), track.bytes)) {
            return {SpcExportResult{}, base::Error{base::Code::EventLimit,
                                                   "exportSuzukiSequence: the write left ARAM"}};
        }
        at += static_cast<std::uint32_t>(track.bytes.size());
    }
    for (int track = 0; track < 8; ++track) {
        snapshot.writeAramWord(static_cast<std::uint16_t>(ptrAt + static_cast<std::uint32_t>(track) * 2),
                               starts[static_cast<std::size_t>(track)]);
    }

    // ---- the measured self-contained start section: pattern hit + 9; explicit registers (SMRPG needs Y=0) ----
    const std::uint32_t startSection = probe.songLoadPatternOffset + 9;
    if (startSection + 3 >= kSuzukiAramSize) {
        return {SpcExportResult{}, base::Error{base::Code::CorruptHeader,
                                               "exportSuzukiSequence: the song-load pattern offset is not in ARAM"}};
    }
    snapshot.setPc(static_cast<std::uint16_t>(startSection));
    snapshot.setRegisters(0, 0, 0, 0, 0xFF);
    if (version == SuzukiVersion::Sd3) {
        snapshot.writeAram(0x1A, 0);  // the song number the start section shifts into Y
    } else {
        snapshot.writeAram(0x1D, 0);  // the song number the start section shifts into X
    }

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
        std::string(suzukiVersionName(version)) + " output: the driver's own song-start section at ARAM $" +
        [&] {
            char buffer[8] = {};
            std::snprintf(buffer, sizeof(buffer), "%04X", startSection);
            return std::string(buffer);
        }() +
        " (the measured song-load pattern + 9) is where the container's PC resumes; registers are set explicitly "
        "(A=0 X=0 Y=0 P=0 SP=$FF) and dp $" +
        std::string(version == SuzukiVersion::Sd3 ? "1A" : "1D") +
        " (the song number) is 0. The loop markers are written UNROLLED (the model's events), and the base snapshot's "
        "kit blocks and sample bank are kept. Hardware start behaviour is NOT oracle-verified in this environment.");
    result.diagnostics.push_back(
        std::string(suzukiVersionName(version)) + " output: " + std::to_string(writable) + " track(s), " +
        std::to_string(notesWritten) + " note(s), " + std::to_string(eventsWritten) + " event(s) written; region " +
        std::to_string(cursor - dataStart) + "/" + std::to_string(ceiling - dataStart) + " byte(s)");
    return base::Result<SpcExportResult>{std::move(result), {}};
}

}  // namespace akseq::codec::snes
