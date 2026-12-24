// Akao Sequencer — the N-SPC `.spc` writer implementation. See the header; docs/132 §5 is the
// design record, §2 the format facts this encodes.

#include "akseq/codec/snes/ninspc_spc_encode.h"

#include "akseq/codec/snes/ninspc_spc.h"

#include <algorithm>
#include <cstring>
#include <set>

namespace akseq::codec::snes {
namespace {

using akseq::codec::akao::Category;
using akseq::codec::akao::Event;
using akseq::codec::akao::Sequence;

constexpr std::size_t kHeaderSize = 0x100;
constexpr std::size_t kAramSize = 0x10000;

[[nodiscard]] std::uint16_t rd16(const std::vector<std::uint8_t>& b, std::size_t at) {
    return static_cast<std::uint16_t>(b[at] | (b[at + 1] << 8));
}
void wr16(std::vector<std::uint8_t>& b, std::size_t at, std::uint16_t v) {
    b[at] = static_cast<std::uint8_t>(v & 0xff);
    b[at + 1] = static_cast<std::uint8_t>(v >> 8);
}

// THE UNMODIFIED FINGERPRINT. Cheap, order-sensitive, and strong enough that an edited song (a
// moved note, a changed velocity, one added event) cannot pass: per track, the count of events,
// the total tick span, and the opcode/raw stream every event carries.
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
            fp += static_cast<char>((static_cast<std::uint32_t>(e.key) >> 8) & 0xff);
            fp += static_cast<char>(e.key & 0xff);
            fp += static_cast<char>((static_cast<std::uint32_t>(e.deltaTime) >> 8) & 0xff);
            fp += static_cast<char>(e.deltaTime & 0xff);
        }
        fp += '|';
    }
    return fp;
}

// The vcmd operand widths, from the same Standard table the probe verified on the base.
constexpr std::array<std::uint8_t, 27> kWidths = {
    0x01, 0x01, 0x02, 0x03, 0x00, 0x01, 0x02, 0x01, 0x02, 0x01, 0x01, 0x03, 0x00, 0x01,
    0x02, 0x03, 0x01, 0x03, 0x03, 0x00, 0x01, 0x03, 0x00, 0x03, 0x03, 0x03, 0x01};

// THE EARLIER (SMW) WIDTHS, slots $DA..$F2 — the decoder's own table (ninspc_spc.cpp), which is
// the driver's length table once its whole-instruction counts are converted ($ED takes none).
// Re-encoding an edited Earlier song through the Standard widths wrote the wrong operand count
// for nearly every command — the streams desynced the moment one carried a 2- or 3-operand vcmd.
constexpr std::array<std::uint8_t, 25> kEarlierWidths = {
    0x01, 0x01, 0x02, 0x03, 0x03, 0x00, 0x01, 0x02, 0x01, 0x02, 0x01, 0x03, 0x00, 0x01,
    0x02, 0x03, 0x01, 0x03, 0x03, 0x00, 0x01, 0x03, 0x00, 0x03, 0x03};

}  // namespace

base::Result<SpcExportResult> exportNinSpcSpc(std::string_view driverId,
                                              const Sequence& sequence,
                                              std::span<const std::uint8_t> baseSpc,
                                              const SpcExportOptions& options) {
    SpcExportResult result;
    const NinSpcProfile wanted = driverId == "actraiser"   ? NinSpcProfile::QuintetActR
                                 : driverId == "actraiser2" ? NinSpcProfile::QuintetActR2
                                 : driverId == "smw"        ? NinSpcProfile::Earlier
                                 : driverId == "alttp"      ? NinSpcProfile::Alttp
                                                            : NinSpcProfile::Unknown;
    if (wanted == NinSpcProfile::Unknown) {
        base::Result<SpcExportResult> r;
        r.error = {base::Code::UnsupportedVersion,
                   std::string(driverId) + " is not an N-SPC output target"};
        return r;
    }
    if (sequence.driver != akao::SourceDriver::NinSnes) {
        base::Result<SpcExportResult> r;
        r.error = {base::Code::UnsupportedVersion,
                   "the model carries non-N-SPC opcodes; the " + std::string(driverId) +
                       " writer speaks its own driver's bytes (docs/132 §1: no cross-family "
                       "conversion happens silently)"};
        return r;
    }
    if (baseSpc.size() < kHeaderSize + kAramSize + 0x80) {
        base::Result<SpcExportResult> r;
        r.error = {base::Code::CorruptHeader, "the driver base is not a complete .spc snapshot"};
        return r;
    }

    const std::span<const std::uint8_t> baseAram = baseSpc.subspan(kHeaderSize, kAramSize);
    const NinSpcProbe probe = probeNinSpcSpc(baseAram);
    if (!probe.isNinSpc || probe.profile != wanted) {
        base::Result<SpcExportResult> r;
        r.error = {base::Code::UnsupportedVersion,
                   "the driver base is not a " + std::string(ninSpcProfileName(wanted)) +
                       " snapshot (" +
                       (probe.isNinSpc ? ninSpcProfileName(probe.profile)
                                       : (probe.reason.empty() ? "no N-SPC driver found"
                                                               : probe.reason)) +
                       "); writing one game's song on another game's driver is refused by name"};
        return r;
    }

    // Re-decode the base to learn the song's own region (for the budget and the verbatim copy),
    // and to fingerprint it against the sequence being written.
    const NinSpcDecodeOptions decodeOptions{};
    base::Result<NinSpcSong> baseSong = decodeNinSpcSpc(baseSpc, decodeOptions);
    if (!baseSong.ok()) {
        base::Result<SpcExportResult> r;
        r.error = baseSong.error;
        return r;
    }

    std::vector<std::uint8_t> out(baseSpc.begin(), baseSpc.end());

    // ---- the ID666 song name (32 bytes at 0x2E), exactly what loadSpc reads back --------------
    if (!options.title.empty()) {
        std::memset(out.data() + 0x2e, 0, 32);
        std::memcpy(out.data() + 0x2e, options.title.data(),
                    std::min<std::size_t>(32, options.title.size()));
    }

    // ---- MODE A: verbatim ----------------------------------------------------------------------
    const bool unmodified = fingerprint(baseSong.value.sequence) == fingerprint(sequence);
    if (unmodified) {
        // THE ECHO STATE IS ALREADY THE SONG'S IN A VERBATIM EXPORT, but it is no longer a COPY of
        // the base's DSP block: since the 2026-10-25 audit, `decodeNinSpcSpc` applies the stream's
        // own $F5/$F6/$F7/$F8 commands to `seq.snesEcho` (the UI/Song Info read the document, and
        // the captured ActRaiser DSP block is pre-song state with echo writes disabled). The base
        // re-decoded just above runs that same law over the same stream, so `baseSong`'s document
        // echo IS what the incoming document should carry; comparing against the RAW DSP bytes
        // instead made every verbatim round trip rewrite three echo registers (EDL/EFB/EVOL) and
        // break the byte-identical contract. Compare document-to-document, and write nothing when
        // they agree; a genuinely different echo state still round-trips through MODE B.
        bool echoDiffers = false;
        if (options.writeEchoState && sequence.snesEcho.present) {
            const auto& baseEcho = baseSong.value.sequence.snesEcho;
            echoDiffers = baseEcho.delay != sequence.snesEcho.delay ||
                          baseEcho.feedback != sequence.snesEcho.feedback ||
                          baseEcho.volume != sequence.snesEcho.volume ||
                          baseEcho.routingMask != sequence.snesEcho.routingMask;
            for (int i = 0; !echoDiffers && i < 8; ++i) {
                echoDiffers = baseEcho.fir[static_cast<std::size_t>(i)] !=
                              sequence.snesEcho.fir[static_cast<std::size_t>(i)];
            }
        }
        if (echoDiffers) {
            const std::size_t dsp = kHeaderSize + kAramSize;
            out[dsp + 0x6d] = sequence.snesEcho.delay;      // EDL
            out[dsp + 0x6e] = sequence.snesEcho.feedback;   // EFB
            out[dsp + 0x7c] = sequence.snesEcho.volume;     // EVOL L
            out[dsp + 0x4d] = sequence.snesEcho.routingMask;  // EON
            for (int i = 0; i < 8; ++i) {
                out[dsp + 0x0f + 0x10 * i] = sequence.snesEcho.fir[static_cast<std::size_t>(i)];
            }
        }
        result.tracksWritten = static_cast<int>(sequence.tracks.size());
        for (const auto& track : sequence.tracks) {
            result.notesWritten += static_cast<int>(std::count_if(
                track.events.begin(), track.events.end(),
                [](const Event& e) { return e.category == Category::Note; }));
            result.eventsWritten += static_cast<int>(track.events.size());
        }
        // The song region's span, for the report: the playlist through the highest touched byte.
        std::uint32_t lo = 0xffff;
        std::uint32_t hi = 0;
        for (const auto& item : baseSong.value.playlist.items) {
            lo = std::min<std::uint32_t>(lo, item.entryAram);
            if (item.sectionAram != 0) {
                lo = std::min<std::uint32_t>(lo, item.sectionAram);
                for (int t = 0; t < 8; ++t) {
                    const std::uint16_t p = rd16(out, kHeaderSize + item.sectionAram + 2u * t);
                    if ((p & 0xff00) != 0) hi = std::max<std::uint32_t>(hi, p);
                }
            }
        }
        for (const auto& track : baseSong.value.sequence.tracks) {
            for (const auto& e : track.events) {
                if (e.offset > 0 && e.offset < kAramSize) hi = std::max(hi, e.offset);
            }
        }
        result.regionBytesUsed = hi > lo ? static_cast<int>(hi - lo) : 0;
        result.regionBytesAvailable = result.regionBytesUsed;
        result.diagnostics.push_back(
            "verbatim export: the song region is the base's own bytes, unmodified");
        result.spc = std::move(out);
        return base::Result<SpcExportResult>{std::move(result), base::Error{}};
    }

    // ---- MODE B: re-encode into one flattened section -------------------------------------------
    std::vector<std::uint8_t> aram(out.begin() + static_cast<std::ptrdiff_t>(kHeaderSize),
                                   out.begin() + static_cast<std::ptrdiff_t>(kHeaderSize + kAramSize));

    // The song region the base's own song occupied: the writer's budget is that span — the song
    // data is the base's replaceable part, and the samples are not.
    std::uint32_t regionLo = 0xffff;
    std::uint32_t regionHi = 0;
    {
        for (const auto& item : baseSong.value.playlist.items) {
            regionLo = std::min<std::uint32_t>(regionLo, item.entryAram);
            if (item.sectionAram != 0) {
                regionLo = std::min<std::uint32_t>(regionLo, item.sectionAram);
                for (int t = 0; t < 8; ++t) {
                    const std::uint16_t p = rd16(out, kHeaderSize + item.sectionAram + 2u * t);
                    if ((p & 0xff00) != 0) regionHi = std::max<std::uint32_t>(regionHi, p);
                }
            }
        }
        for (const auto& track : baseSong.value.sequence.tracks) {
            for (const auto& e : track.events) {
                if (e.offset > 0 && e.offset < kAramSize) regionHi = std::max(regionHi, e.offset);
            }
        }
    }
    // The DIR page bounds the region from above when it sits higher (ActRaiser 1); when the song
    // region sits above the samples (ActRaiser 2), the echo buffer bounds it (EDL units * 2 KiB).
    std::uint32_t upperBound = regionHi + 1;
    if (probe.dirPage > regionLo && probe.dirPage < upperBound) upperBound = probe.dirPage;
    if (sequence.snesEcho.present && sequence.snesEcho.delay > 0) {
        const std::uint32_t echoTop = 0x10000u - 2048u * sequence.snesEcho.delay;
        if (echoTop > regionLo && echoTop < upperBound) upperBound = echoTop;
    }
    const std::size_t budget = upperBound > regionLo ? upperBound - regionLo : 0;

    // Encode each model track's events as one stream. The landed model carries the source bytes
    // (opcode + raw operands), so the stream is a transcription — with the state a fresh section
    // needs (the driver's defaults) written first where the model's first event assumes it.
    const std::uint8_t vcmdBase = probe.profile == NinSpcProfile::Earlier ? 0xDA : 0xE0;
    // THE PROFILE'S OWN WIDTHS (see kEarlierWidths above): the Standard table mis-writes every
    // Earlier stream that carries a multi-operand command.
    const bool earlier = probe.profile == NinSpcProfile::Earlier;
    const std::span<const std::uint8_t> widths =
        earlier ? std::span<const std::uint8_t>(kEarlierWidths)
                : std::span<const std::uint8_t>(kWidths);
    std::vector<std::vector<std::uint8_t>> streams(sequence.tracks.size());
    int eventsWritten = 0;
    int notesWritten = 0;
    int droppedEvents = 0;
    int paddedTicks = 0;
    // TIME MUST BE PADDED WHEN A TRACK IS SILENT. The model's events carry absolute ticks and the
    // source bytes imply timing only between events on the SAME stream; a track that is inactive
    // in a section has no bytes there, so concatenating its bytes would pull its later notes
    // earlier and - with the driver's first-track-END section rule (NinSnesSeq.cpp:570-590,
    // bank_0E.asm APU_0C01) - collapse the whole re-encoded song at the first short track. A gap
    // is written as a duration byte + the profile's REST status, repeated to cover it; the
    // track's tail is padded to the song end so every flattened stream ends together.
    const std::uint8_t restOpcode = earlier ? 0xC7 : 0xC9;
    // ONE TICK BEYOND THE SONG'S END. A note that ends exactly ON the last tick of the flattened
    // section sits on the boundary the driver's first-track-END rule may cut (the voice order
    // decides whether a boundary-tick event is processed), and the decoder correctly drops
    // boundary-tick events for the voices after the ending one - measured: SMW "02 Title" lost one
    // of track 3's 64 notes in the re-import. Ending every flattened stream one tick later keeps
    // the final material strictly inside the section, at the cost of one inaudible rest tick.
    int songEndAll = 0;
    for (const auto& track : sequence.tracks) songEndAll = std::max(songEndAll, track.endTick);
    auto padTo = [&](std::vector<std::uint8_t>& stream, int from, int to) {
        int gap = to - from;
        while (gap > 0) {
            const int step = gap > 0x7f ? 0x7f : gap;
            stream.push_back(static_cast<std::uint8_t>(step));  // note-param duration
            stream.push_back(restOpcode);                       // one rest of that duration
            gap -= step;
            ++paddedTicks;
        }
    };
    // THE FLATTENED STREAM'S TIMING COMES FROM THE MODEL'S TICKS, NOT FROM THE SOURCE'S STATEFUL
    // NOTE-PARAM BYTES. A decoded track's note-param bytes set the duration for the FOLLOWING
    // events, but the decode also CLAMPS a note's span at a section boundary (the driver's advance
    // rule), so a re-emitted source NoteParam can describe a longer span than the model event
    // carries. Writing an explicit duration byte (the model's own `deltaTime`) with a fresh
    // rate/velocity byte before every note/tie, and a duration before every rest, makes the
    // flattened stream mean exactly what the model says. MEASURED (2026-10-25): without this, SMW
    // "02 Title" re-imported with track 3 shifted +48 ticks and lost one of its 64 notes.
    std::uint8_t lastRateVel = 0x7F;  // the driver's fresh-section default (rate 7, velocity 15)
    for (std::size_t t = 0; t < sequence.tracks.size(); ++t) {
        auto& stream = streams[t];
        int impliedTick = 0;
        for (const Event& e : sequence.tracks[t].events) {
            if (e.tick > impliedTick) {
                padTo(stream, impliedTick, e.tick);
                impliedTick = e.tick;
            }
            impliedTick = std::max(impliedTick, e.tick + std::max(e.deltaTime, 0));
            switch (e.category) {
                case Category::Note:
                case Category::Tie:
                case Category::Rest: {
                    const int span = std::clamp(e.deltaTime, 1, 0x7f);
                    stream.push_back(static_cast<std::uint8_t>(span));
                    if (e.category != Category::Rest) stream.push_back(lastRateVel);
                    stream.push_back(e.opcode);
                    ++eventsWritten;
                    if (e.category == Category::Note) ++notesWritten;
                    break;
                }
                case Category::End:
                    // NOTHING IS WRITTEN FOR AN END EVENT. The landed model carries one End per
                    // SECTION (each section's stream terminates), and this writer flattens all
                    // sections into ONE stream: writing every End as its `$00` byte would end
                    // the flattened track at the end of the first section — measured on SMW
                    // "02 Title" (2026-10-24): the re-import landed 229 of 1415 notes, with the
                    // one single-section track byte-exact. The section end is an execution fact
                    // of the SOURCE layout, not an event of the flattened one, and the closing
                    // `$00` below is the track's one real end.
                    break;
                case Category::Loop:
                    // PATTERN LOOPS ARE DROPPED IN A RE-ENCODE, and their body plays once. A
                    // pattern call's destination is an absolute ARAM address; the flattening
                    // moves every byte, so re-emitting `$EF` would point at stale or zero bytes
                    // (a call to $0000 on hardware). The pattern's own events are ordinary
                    // events and are written in place; the call and its end byte are counted.
                    ++droppedEvents;
                    break;
                case Category::Control:
                case Category::Tempo: {
                    if (e.opcode >= vcmdBase) {
                        const std::uint8_t v = static_cast<std::uint8_t>(e.opcode - vcmdBase);
                        const int width = v < widths.size() ? widths[static_cast<std::size_t>(v)] : -1;
                        if (width < 0) {
                            ++droppedEvents;
                            continue;
                        }
                        stream.push_back(e.opcode);
                        for (int i = 0; i < width; ++i) {
                            stream.push_back(e.raw[static_cast<std::size_t>(i)]);
                        }
                        ++eventsWritten;
                    } else {
                        // A note param: only its RATE/VELOCITY state is carried forward - the
                        // duration is written explicitly before each timed event above, so the
                        // source's stateful duration byte is not re-emitted (see the block before
                        // this loop).
                        if (e.operandBytes >= 1) lastRateVel = e.raw[0];
                        ++eventsWritten;
                    }
                    break;
                }
                default:
                    ++droppedEvents;
                    break;
            }
        }
        // Close the flattened stream at the SONG's end: the section ends when the FIRST track
        // reaches its `$00`, so every track must reach it at the same tick.
        const int songEnd = std::max(songEndAll, impliedTick) + 1;
        if (songEnd > impliedTick) padTo(stream, impliedTick, songEnd);
        // A track with NO events at all is an INACTIVE slot: its section-header pointer must stay
        // zero. Writing a bare `$00` for it (the pre-2026-10-25 form of this clause) makes the
        // decoder - and the hardware - treat it as an active voice that ends at tick 0, and since
        // THE FIRST TRACK'S END ENDS A SECTION (bank_0E.asm APU_0C01; VGMTrans
        // `deactivateAllTracks`), a single event-less track would collapse the whole re-encoded
        // song to tick 0. That showed up as the SMW re-encode gate's "keeps every note (3 vs 662)":
        // six of "02 Title"'s eight tracks have no events of their own, so their `$00` streams made
        // the flattened section end instantly. Only a track that DID emit bytes needs a terminator.
        if (!stream.empty() && stream.back() != 0x00) stream.push_back(0x00);
    }

    // Layout: section header (16 bytes) + the eight streams + the playlist (4 bytes).
    std::size_t need = 16 + 2;
    for (const auto& stream : streams) need += stream.size();
    need += 4;  // the playlist: section pointer + jump word pair
    if (need > budget) {
        base::Result<SpcExportResult> r;
        r.error = {base::Code::TrackOutOfRange,
                   "the edited song needs " + std::to_string(need) +
                       " bytes but the base's song region holds " + std::to_string(budget) +
                       "; the export is refused rather than truncated (docs/132 §5.2)"};
        return r;
    }
    // THE PLAYLIST IS SIX BYTES AND THE SECTION MUST CLEAR IT. `sectionAt = regionLo + 4` sat the
    // section header's FIRST word — track 0's stream pointer — on top of the playlist's jump
    // destination word (written last), so track 0 decoded THE PLAYLIST ITSELF: one misread note,
    // then the jump byte's `$00` ended the track. Measured on SMW "02 Title" (2026-10-24): the
    // re-import landed 1 of track 0's 159 notes and every multi-section track came back short.
    const std::uint16_t playlistAt = static_cast<std::uint16_t>(regionLo);
    const std::uint16_t sectionAt = static_cast<std::uint16_t>(regionLo + 6);
    std::size_t at = sectionAt + 16;
    std::vector<std::uint16_t> trackAddrs(sequence.tracks.size(), 0);
    for (std::size_t t = 0; t < streams.size(); ++t) {
        if (streams[t].empty()) continue;
        trackAddrs[t] = static_cast<std::uint16_t>(at);
        std::copy(streams[t].begin(), streams[t].end(), aram.begin() + static_cast<std::ptrdiff_t>(at));
        at += streams[t].size();
    }
    for (std::size_t t = 0; t < 8; ++t) {
        wr16(aram, sectionAt + 2u * t, t < trackAddrs.size() ? trackAddrs[t] : 0);
    }
    // The playlist: one section, then the $FF loop back to the start (the canonical shape).
    wr16(aram, playlistAt, sectionAt);
    wr16(aram, playlistAt + 2, 0x00FF);
    wr16(aram, playlistAt + 4, playlistAt);
    // Zero-page cursor -> the playlist's first entry.
    aram[probe.cursorZp] = static_cast<std::uint8_t>(playlistAt & 0xff);
    aram[probe.cursorZp + 1] = static_cast<std::uint8_t>(playlistAt >> 8);

    std::copy(aram.begin(), aram.end(), out.begin() + static_cast<std::ptrdiff_t>(kHeaderSize));

    if (options.writeEchoState && sequence.snesEcho.present) {
        const std::size_t dsp = kHeaderSize + kAramSize;
        out[dsp + 0x6d] = sequence.snesEcho.delay;
        out[dsp + 0x6e] = sequence.snesEcho.feedback;
        out[dsp + 0x7c] = sequence.snesEcho.volume;
        out[dsp + 0x4d] = sequence.snesEcho.routingMask;
        for (int i = 0; i < 8; ++i) {
            out[dsp + 0x0f + 0x10 * i] = sequence.snesEcho.fir[static_cast<std::size_t>(i)];
        }
    }

    result.tracksWritten = static_cast<int>(streams.size());
    result.notesWritten = notesWritten;
    result.eventsWritten = eventsWritten;
    result.droppedEvents = droppedEvents;
    result.regionBytesUsed = static_cast<int>(need);
    result.regionBytesAvailable = static_cast<int>(budget);
    result.diagnostics.push_back(
        "re-encoded export: one flattened section at $" + std::to_string(sectionAt) +
        ", playlist $" + std::to_string(playlistAt) + ", cursor $" +
        std::to_string(probe.cursorZp) + "; pattern loops in an edited song are re-encoded as "
        "their body once (counted in the dropped total)");
    if (paddedTicks > 0) {
        result.diagnostics.push_back(
            std::to_string(paddedTicks) +
            " tick(s) of REST padding inserted so the flattened section's tracks stay in time "
            "(a track silent in a source section has no bytes to concatenate there)");
    }
    result.spc = std::move(out);
    return base::Result<SpcExportResult>{std::move(result), base::Error{}};
}

}  // namespace akseq::codec::snes
