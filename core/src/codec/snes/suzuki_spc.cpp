// Akao Sequencer — the SuzukiSnes `.spc` reader implementation. See the header and docs/134.
//
// Every byte pattern below is VGMTrans's (`formats/SuzukiSnes/SuzukiSnesScanner.cpp`, zlib),
// transcribed with its mask. Each one was replayed against the 79 SD3 fixtures in `SD3SNES/` and
// the 103 SMRPG fixtures in `SMRPGSNES/` on 2026-10-23 (measured ground truth recorded in
// docs/134 §2): SD3 resolves ptnLoadSongSD3 at $038B with the sequence header at $2000, DIR
// $5E00, SRCN $5E80; SMRPG resolves ptnLoadSongBL at $038B with DIR $4600, SRCN $4680, and
// ptnExecVCmdBL at $1010 with its vcmd length table at $17B9 (byte[+56] == 4 -> SMR).
//
// The walk itself follows VGMTrans `SuzukiSnesSeq.cpp` (`readEvent`), cited per rule in the
// code and in docs/134 §5.

#include "akseq/codec/snes/suzuki_spc.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>

namespace akseq::codec::snes {
namespace {

using akseq::codec::akao::Category;
using akseq::codec::akao::Event;
using akseq::codec::akao::Sequence;
using akseq::codec::akao::Track;

constexpr std::size_t kAramSize = 0x10000;
// VGMTrans `SuzukiSnesInstr.cpp`: SRCN values at or past this are not samples of this bank.
constexpr std::uint8_t kSuzukiSrcnCount = 0x40;
// VGMTrans `SuzukiSnesSeq.h`: SUZUKISNES_LOOP_LEVEL_MAX.
constexpr int kLoopDepthMax = 10;
// The prompt's unroll budget: a counted loop plays min(count, 64) passes (count 0 means 256).
constexpr int kLoopUnrollCap = 64;

[[nodiscard]] std::uint16_t rd16(std::span<const std::uint8_t> aram, std::uint32_t at) {
    if (at + 1 >= aram.size()) return 0;
    return static_cast<std::uint16_t>(aram[at] | (aram[at + 1] << 8));
}

[[nodiscard]] std::string hexByte(std::uint8_t value) {
    char buffer[8];
    std::snprintf(buffer, sizeof buffer, "%02X", value);
    return buffer;
}

// A VGMTrans BytePattern: bytes with an 'x'/'?' mask. `pat`/`mask` must be the same length.
struct Pattern {
    const char* bytes;
    const char* mask;
    std::size_t size;
    const char* name;
};

[[nodiscard]] std::int32_t findPattern(std::span<const std::uint8_t> aram, const Pattern& p,
                                       std::size_t from = 0) {
    const auto n = p.size;
    if (n == 0 || aram.size() < n) return -1;
    for (std::size_t i = from; i + n <= aram.size(); ++i) {
        bool ok = true;
        for (std::size_t j = 0; j < n; ++j) {
            if (p.mask[j] == 'x' && aram[i + j] != static_cast<std::uint8_t>(p.bytes[j])) {
                ok = false;
                break;
            }
        }
        if (ok) return static_cast<std::int32_t>(i);
    }
    return -1;
}

// --- the patterns this round needs (VGMTrans SuzukiSnesScanner.cpp:14-148) -----------------------

// Seiken Densetsu 3: the song-load loop at $038B; the sequence header is the `mov a,$2000+x`
// operand at pattern offset 16.
constexpr Pattern kPtnLoadSongSD3{
    "\xfa\xf5\x5c\xfa\x5c\xf5\x3f\x0f"
    "\x0a\xcd\x00\xe4\x1a\x1c\xfd\xf5"
    "\x00\x20\xd6\x79\x1b\xf5\x01\x20"
    "\xd6\x7a\x1b\x3d\x3d",
    "x??x??x?"
    "?xxx?xxx"
    "??x??x??"
    "x??xx",
    29, "SD3 song-load"};

// Bahamut Lagoon / Super Mario RPG share this song-load loop; the sequence header is the
// `mov a,$2000+y` operand at pattern offset 17. SMRPG is told from BL by the vcmd length
// table's $FC entry (byte[table+56] == 4 -> SMR).
constexpr Pattern kPtnLoadSongBL{
    "\xfa\xf5\x5f\x3f\xfe\x09\x3f\x8a"
    "\x04\x8f\x08\x06\xe4\x1d\x1c\x5d"
    "\xf6\x00\x20\xd5\x4c\x1b\xf6\x01"
    "\x20\xd5\x4d\x1b\x3d\x3d",
    "x??x??x?"
    "?x??x?xx"
    "x??x??x?"
    "?x??xx",
    30, "BL/SMR song-load"};

// The BL-family vcmd dispatcher; `mov a,$XXXX+x` at offset 6 names the vcmd length table.
constexpr Pattern kPtnExecVCmdBL{
    "\x80\xa8\xc4\x2d\x5d\xf5\x21\x17"
    "\x28\x07\xc4\x06\x8d\x00\xcd\x00"
    "\x8b\x06\xf0\x09\xf7\x29\xd4\x0e"
    "\x3a\x29\x3d\x2f\xf3\xae\x1c\x5d"
    "\x60\xeb\x1e\x1f\xa9\x16",
    "xxxxxx??"
    "xxx?xxxx"
    "x?x?x?x?"
    "x?xx?xxx"
    "xx?x??",
    38, "BL vcmd dispatcher"};

// The DSP DIR-page write: `mov $f2,#$5d / mov $f3,#$XX` — the DIR page is byte[hit+4] << 8
// ($5E on SD3, $46 on SMRPG; measured 79/79 and 103/103).
constexpr Pattern kPtnLoadDIR{"\x8f\x5d\xf2\x8f\x5e\xf3", "xxxx?x", 6, "DIR page load"};

// The instrument loader: SRCN/VOL/ADSR/TUNE table addresses at +5/+10/+18/+30 ($5E80/$5F01/
// $5F40/$5F80 on SD3; $4680/$4701/$4740/$4780 on SMRPG).
constexpr Pattern kPtnLoadInstr{
    "\xd6\x48\x01\x5d\xf5\x80\x5e\x1c"
    "\x5d\xf5\x01\x5f\xd6\x60\x01\xeb"
    "\x23\xf5\x40\x5f\xd6\x78\x01\xf5"
    "\x41\x5f\xd6\x79\x01\xf5\x80\x5f"
    "\xd6\xa8\x01\xf5\x81\x5f\xd6\xa9"
    "\x01",
    "x??xx??x"
    "xx??x??x"
    "?x??x??x"
    "??x??x??"
    "x??x??x?"
    "?",
    41, "instrument tables"};

}  // namespace

const char* suzukiVersionId(SuzukiVersion version) noexcept {
    switch (version) {
        case SuzukiVersion::Sd3: return "sd3";
        case SuzukiVersion::Smr: return "smrpg";
        case SuzukiVersion::Bahamut: return "bahamut";
        case SuzukiVersion::Unknown: break;
    }
    return "suzuki";
}

const char* suzukiVersionName(SuzukiVersion version) noexcept {
    switch (version) {
        case SuzukiVersion::Sd3: return "Seiken Densetsu 3 (SuzukiSnes SD3)";
        case SuzukiVersion::Smr: return "Super Mario RPG (SuzukiSnes SMR)";
        case SuzukiVersion::Bahamut: return "Bahamut Lagoon (SuzukiSnes BL)";
        case SuzukiVersion::Unknown: break;
    }
    return "SuzukiSnes (unknown version)";
}

SuzukiProbe probeSuzukiSpc(std::span<const std::uint8_t> aram) {
    SuzukiProbe probe;
    if (aram.size() < kAramSize) {
        probe.reason = "ARAM is smaller than 64 KiB";
        return probe;
    }

    // ---- the family gate: the song-load pattern ----------------------------------------------------
    const std::int32_t sd3 = findPattern(aram, kPtnLoadSongSD3);
    if (sd3 >= 0) {
        probe.version = SuzukiVersion::Sd3;
        probe.songLoadPatternOffset = static_cast<std::uint16_t>(sd3);
        probe.seqHeaderAram = rd16(aram, static_cast<std::uint32_t>(sd3) + 16);
    } else {
        const std::int32_t bl = findPattern(aram, kPtnLoadSongBL);
        if (bl >= 0) probe.songLoadPatternOffset = static_cast<std::uint16_t>(bl);
        if (bl < 0) {
            probe.reason =
                "no Suzuki song-load pattern found (neither the SD3 nor the BL/SMR loop is in "
                "this ARAM)";
            return probe;
        }
        probe.seqHeaderAram = rd16(aram, static_cast<std::uint32_t>(bl) + 17);
        // The BL/SMR discriminator (VGMTrans SuzukiSnesScanner.cpp:176-190): the dispatcher's
        // vcmd length table, byte[table+56] == 4 (the $FC operand width) means SMR. Without a
        // readable table the snapshot is Bahamut Lagoon's shape — refused BY NAME below.
        probe.version = SuzukiVersion::Bahamut;
        const std::int32_t exec = findPattern(aram, kPtnExecVCmdBL);
        if (exec >= 0) {
            const std::uint16_t table = rd16(aram, static_cast<std::uint32_t>(exec) + 6);
            if (static_cast<std::uint32_t>(table) + 60 <= kAramSize) {
                probe.vcmdLengthTable = table;
                if (aram[static_cast<std::size_t>(table) + 56] == 4) {
                    probe.version = SuzukiVersion::Smr;
                }
            }
        }
    }
    probe.isSuzuki = true;

    if (probe.version == SuzukiVersion::Bahamut) {
        probe.reason =
            "Bahamut Lagoon's Suzuki (BL) driver is UNSUPPORTED this round (no BLSNES fixture "
            "set exists in this tree to check a decode against); Seiken Densetsu 3 and Super "
            "Mario RPG are the versions this build reads";
        return probe;
    }

    // ---- the DIR page, from the loader's own operand (docs/134 §2) ---------------------------------
    const std::int32_t dir = findPattern(aram, kPtnLoadDIR);
    if (dir < 0) {
        probe.reason = "the Suzuki DIR-page load pattern (mov $f3,#$XX) was not found";
        return probe;
    }
    probe.dirPage = static_cast<std::uint16_t>(aram[static_cast<std::size_t>(dir) + 4] << 8);

    // ---- the four instrument-table addresses (VGMTrans SuzukiSnesScanner.cpp:207-219) --------------
    const std::int32_t instr = findPattern(aram, kPtnLoadInstr);
    if (instr < 0) {
        probe.reason = "the Suzuki instrument-table load pattern was not found";
        return probe;
    }
    probe.srcnTable = rd16(aram, static_cast<std::uint32_t>(instr) + 5);
    probe.volumeTable = rd16(aram, static_cast<std::uint32_t>(instr) + 10);
    probe.adsrTable = rd16(aram, static_cast<std::uint32_t>(instr) + 18);
    probe.tuningTable = rd16(aram, static_cast<std::uint32_t>(instr) + 30);
    probe.reason.clear();
    return probe;
}

// ---- the walker (VGMTrans SuzukiSnesSeq.cpp readEvent) -------------------------------------------

namespace {

// The note-duration ladder (VGMTrans SuzukiSnesSeq.cpp:15-18).
constexpr std::array<std::uint8_t, 13> kNoteDurTable = {
    0xc0, 0x90, 0x60, 0x48, 0x30, 0x24, 0x20, 0x18, 0x10, 0x0c, 0x08, 0x06, 0x03};

// The operand width of every status byte, from VGMTrans loadEventMap (SuzukiSnesSeq.cpp:112-207)
// with the operand counts its handlers actually read. Notes carry one byte only when
// durIndex == 13 (the explicit-length run). This function is the single width law: the walker
// and the loop-end pre-scan both read through it, so they cannot desync from each other.
[[nodiscard]] int operandWidth(std::uint8_t op, SuzukiVersion version) {
    if (op <= 0xc3) return (op / 14 == 13) ? 1 : 0;
    switch (op) {
        case 0xc4:  // octave up
        case 0xc5:  // octave down
        case 0xc7:  // NOP
        case 0xc9:  // noise on
        case 0xca:  // noise off
        case 0xcb:  // pitch mod on
        case 0xcc:  // pitch mod off
        case 0xd0:  // END
        case 0xd5:  // loop end
        case 0xd6:  // loop break
        case 0xd7:  // infinite loop point
        case 0xd8:  // ADSR default
        case 0xe1:  // UNMAPPED in VGMTrans's EventMap (SuzukiSnesSeq.cpp:157)
        case 0xe6:  // portamento toggle
        case 0xea:  // pan LFO restart
        case 0xeb:  // pan LFO off
        case 0xee:  // percussion on
        case 0xef:  // percussion off
        case 0xf3:  // vibrato off
        case 0xf7:  // tremolo off
        case 0xf8:  // slur on
        case 0xf9:  // slur off
        case 0xfa:  // echo on
        case 0xfb:  // echo off
        case 0xfe:
        case 0xff:
            return 0;
        case 0xc6:  // octave set
        case 0xc8:  // noise freq
        case 0xcd:  // jump to SFX lo
        case 0xce:  // jump to SFX hi
        case 0xcf:  // tuning
        case 0xd1:  // tempo
        case 0xd9:  // ADSR AR
        case 0xda:  // ADSR DR
        case 0xdb:  // ADSR SL
        case 0xdc:  // ADSR SR
        case 0xdd:  // duration rate
        case 0xde:  // program change
        case 0xdf:  // noise freq rel
        case 0xe2:  // volume
        case 0xe3:  // volume rel
        case 0xe7:  // pan
        case 0xec:  // transpose abs
        case 0xed:  // transpose rel
        case 0xf2:  // tempo rel
            return 1;
        case 0xd2:
        case 0xd3:
        case 0xd4:  // loop start (SD3 duplicates D2/D3 onto it)
        case 0xe0:  // SD3 volume / BL-SMR unknown1
        case 0xf6:  // SD3 octave up / BL-SMR unknown1
            return 1;
        case 0xe4:  // volume fade
        case 0xe5:  // portamento
        case 0xe8:  // pan fade
        case 0xe9:  // pan LFO on
        case 0xf0:  // vibrato on
        case 0xf4:  // tremolo on
            return 2;
        case 0xf1:  // vibrato on with delay
        case 0xf5:  // tremolo on with delay
            return 3;
        case 0xfc:
            if (version == SuzukiVersion::Sd3) return 1;    // call SFX lo (stops the track)
            if (version == SuzukiVersion::Smr) return 3;    // unknown3 (stops the track)
            return 0;                                       // BL: octave up
        case 0xfd:
            if (version == SuzukiVersion::Sd3) return 1;    // call SFX hi (stops the track)
            return 0;                                       // SMR/BL: octave up
        default:
            return 0;
    }
}

[[nodiscard]] bool isLoopStartOp(std::uint8_t op, SuzukiVersion version) {
    if (op == 0xd4) return true;
    return version == SuzukiVersion::Sd3 && (op == 0xd2 || op == 0xd3);
}

// The track-stopping bytes: the two SFX jumps, SD3's two SFX calls. ($E1 on SD3 is the
// UNMAPPED byte VGMTrans stops on; on SMRPG its handler IS the octave-up handler — the
// driver's own dispatch table at $173F sends $E1 to the same code as $C4 — so SMRPG's $E1
// is an octave-up, not a stop. SMRPG's $FC is the echo-configuration command, decoded as a
// named event below; only SD3's $FC/$FD call-SFX pair stops the walk.)
[[nodiscard]] bool isStopOp(std::uint8_t op, SuzukiVersion version) {
    if (op == 0xcd || op == 0xce) return true;
    if (op == 0xe1 && version != SuzukiVersion::Smr) return true;
    return version == SuzukiVersion::Sd3 && (op == 0xfc || op == 0xfd);
}

[[nodiscard]] bool isOctaveUpOp(std::uint8_t op, SuzukiVersion version) {
    if (op == 0xc4) return true;
    switch (version) {
        case SuzukiVersion::Sd3: return op == 0xf6 || op == 0xfe || op == 0xff;
        case SuzukiVersion::Smr:
            // MEASURED against the driver's handler table ($173F in the SMRPG image): $E1,
            // $EA and $EB share the octave-up handler with $C4 — VGMTrans's "unmapped" /
            // "pan LFO restart" / "pan LFO off" readings for this version are wrong.
            return op == 0xe1 || op == 0xea || op == 0xeb || op == 0xfd || op == 0xff;
        case SuzukiVersion::Bahamut: return op == 0xfc || op == 0xfd;
        case SuzukiVersion::Unknown: break;
    }
    return false;
}

// WHERE THE MATCHING D5 OF A LOOP AT `start` LIVES (the address after it), found by a dry walk
// with the same width law the real walker uses. Needed because D6's final-pass jump targets it
// even when the loop body repeats only once — VGMTrans reads a stale `loopEnd` there
// (SuzukiSnesSeq.cpp:515-527), which is undefined behaviour; the dry walk is deterministic.
// Returns 0 when no matching D5 is reachable (the loop never closes in the stream).
[[nodiscard]] std::uint32_t findLoopEnd(std::span<const std::uint8_t> aram, std::uint32_t start,
                                        SuzukiVersion version) {
    int depth = 0;
    std::uint32_t at = start;
    for (std::size_t steps = 0; steps < kAramSize && at < kAramSize; ++steps) {
        const std::uint8_t op = aram[at++];
        if (op <= 0xc3) {
            if (op / 14 == 13) {
                if (at >= kAramSize) return 0;
                ++at;
            }
            continue;
        }
        if (isLoopStartOp(op, version)) {
            ++depth;
            ++at;  // the count byte
            continue;
        }
        if (op == 0xd5) {
            if (depth == 0) return at;  // at is already past the (operand-less) D5
            --depth;
            continue;
        }
        if (op == 0xd0 || isStopOp(op, version)) return 0;
        at += static_cast<std::uint32_t>(operandWidth(op, version));
    }
    return 0;
}

struct TrackState {
    int octave = 6;             // VGMTrans resetVars: octave = 6
    int transpose = 0;          // EC/ED, folded into note keys (int8 / 4)
    bool percussion = false;    // EE/EF
    std::uint8_t nonPercussionProgram = 0;
    // The pattern-loop stack: loopCount[] is the EXTRA passes after the first (VGMTrans's
    // `count - 1` with uint8 wrap for count 0), capped at kLoopUnrollCap - 1.
    int loopLevel = 0;
    std::array<int, kLoopDepthMax> loopRemaining{};
    std::array<std::uint32_t, kLoopDepthMax> loopStart{};
    std::array<std::uint32_t, kLoopDepthMax> loopEnd{};
    std::array<bool, kLoopDepthMax> loopEndValid{};
    std::array<int, kLoopDepthMax> loopOctave{};
    // The D7 infinite-loop point and whether the one permitted pass through it was taken.
    std::uint32_t infinitePoint = 0;
    std::int32_t infinitePointTick = -1;
    bool infiniteTaken = false;
};

// One track's walk: events land with SOURCE opcodes, absolute ticks (0 at the track start).
// Loops are UNROLLED — D4's body is walked min(count, 64) times with the octave restored per
// repeat (the prompt's walk spec; VGMTrans SuzukiSnesSeq.cpp:473-513 performs the same passes
// through its PC jumps). `song` receives the first closed infinite-loop pair.
struct TrackWalk {
    std::vector<Event> events;
    std::int32_t endTick = 0;
    bool hadNote = false;
    bool hadDrum = false;
    bool reachedEnd = false;
    bool loops = false;
};

[[nodiscard]] base::Result<TrackWalk> decodeTrack(std::span<const std::uint8_t> aram,
                                                  SuzukiVersion version, int trackNo,
                                                  std::uint32_t startPc, SuzukiSong& song,
                                                  const SuzukiDecodeOptions& options) {
    const std::string trackName = "track " + std::to_string(trackNo + 1);
    base::Result<TrackWalk> result;
    result.value.reachedEnd = false;
    TrackWalk& out = result.value;
    TrackState st;
    std::int32_t tick = 0;
    std::uint32_t at = startPc;
    bool ended = false;

    auto push = [&](std::uint32_t opAt, std::uint8_t opcode, Category cat, const char* mnemonic,
                    std::initializer_list<std::uint8_t> raw, std::int32_t deltaTicks, int key,
                    std::int32_t duration) {
        Event e;
        e.opcode = opcode;
        e.category = cat;
        e.mnemonic = mnemonic;
        e.tick = tick;
        e.offset = opAt;
        e.operandBytes = static_cast<std::uint8_t>(raw.size());
        std::size_t i = 0;
        for (std::uint8_t v : raw) {
            if (i < e.raw.size()) e.raw[static_cast<std::size_t>(i++)] = v;
        }
        if (e.operandBytes == 1) {
            e.operand = e.raw[0];
            e.signedOperand = static_cast<std::int8_t>(e.raw[0]);
        } else if (e.operandBytes >= 2) {
            e.operand = e.raw[0] | (e.raw[1] << 8);
        }
        e.deltaTime = deltaTicks;
        e.duration = duration;
        e.key = key;
        out.events.push_back(e);
        tick += deltaTicks;
    };

    auto fail = [&](base::Code code, const std::string& detail) {
        result.error = base::Error{code, trackName + ": " + detail};
        return result;
    };

    // The loop-start command (D4, and D2/D3 on SD3): push the marker, then arm one stack
    // level. `at` is already past the count byte when this runs.
    auto startLoop = [&](std::uint32_t opAt, std::uint8_t op, std::uint8_t count) {
        push(opAt, op, Category::Loop, "LoopStart", {count}, 0, -1, 0);
        if (st.loopLevel >= kLoopDepthMax) {
            // VGMTrans breaks out of the switch on stack overflow: the byte is consumed, the
            // event lands, no state is pushed (SuzukiSnesSeq.cpp:480-483).
            song.diagnostics.push_back(
                trackName + ": an 11th nested loop start at $" + std::to_string(opAt) +
                " exceeded the 10-level stack and was ignored");
            return;
        }
        const int realCount = count == 0 ? 256 : count;
        const int passes = std::min(realCount, kLoopUnrollCap);
        const int lev = st.loopLevel;
        st.loopRemaining[static_cast<std::size_t>(lev)] = passes - 1;
        st.loopStart[static_cast<std::size_t>(lev)] = at;  // after the count byte
        st.loopOctave[static_cast<std::size_t>(lev)] = st.octave;
        st.loopEnd[static_cast<std::size_t>(lev)] = findLoopEnd(aram, at, version);
        st.loopEndValid[static_cast<std::size_t>(lev)] =
            st.loopEnd[static_cast<std::size_t>(lev)] != 0;
        ++st.loopLevel;
        if (realCount > kLoopUnrollCap) {
            song.diagnostics.push_back(trackName + ": a loop of " + std::to_string(realCount) +
                                       " passes at $" + std::to_string(opAt) +
                                       " was unrolled for " + std::to_string(kLoopUnrollCap) +
                                       " passes (the unroll cap)");
        }
    };

    while (out.events.size() < options.maxTrackEvents) {
        if (at >= kAramSize) {
            return fail(base::Code::TrackOutOfRange, "ran past ARAM at $" + std::to_string(at));
        }
        const std::uint32_t opAt = at;
        const std::uint8_t op = aram[at++];

        // ---- notes 0x00..0xC3 (VGMTrans SuzukiSnesSeq.cpp:298-333) ---------------------------------
        if (op <= 0xc3) {
            const int durIndex = op / 14;
            const int noteIndex = op % 14;
            int dur = 0;
            bool hasLen = false;
            std::uint8_t explicitByte = 0;
            if (durIndex == 13) {
                if (at >= kAramSize) {
                    return fail(base::Code::TrackOutOfRange,
                                "explicit note length ran past ARAM");
                }
                explicitByte = aram[at++];
                dur = explicitByte;
                // SD3 counts the stored byte one higher (SuzukiSnesSeq.cpp:304-308).
                if (version == SuzukiVersion::Sd3) dur += 1;
                hasLen = true;
            } else {
                dur = kNoteDurTable[static_cast<std::size_t>(durIndex)];
            }
            if (noteIndex < 12) {
                // Pitched: octave*12 + noteIndex + transpose. Percussion: a FIXED key 60 +
                // noteIndex (KEY_BIAS; VGMTrans passes noteIndex + KEY_BIAS - transpose into a
                // player that adds transpose back, so the net key is exactly 60 + noteIndex).
                const int key = st.percussion
                                    ? 60 + noteIndex
                                    : st.octave * 12 + noteIndex + st.transpose;
                const int clamped = std::clamp(key, 0, 191);
                const Category cat = Category::Note;
                const char* mnemonic = st.percussion ? "Percussion" : "Note";
                if (hasLen) {
                    push(opAt, op, cat, mnemonic, {explicitByte}, dur, clamped, dur);
                } else {
                    push(opAt, op, cat, mnemonic, {}, dur, clamped, dur);
                }
                if (st.percussion) {
                    out.hadDrum = true;
                } else {
                    out.hadNote = true;
                }
                continue;
            }
            if (noteIndex == 13) {  // tie
                if (hasLen) {
                    push(opAt, op, Category::Tie, "Tie", {explicitByte}, dur, -1, dur);
                } else {
                    push(opAt, op, Category::Tie, "Tie", {}, dur, -1, dur);
                }
                continue;
            }
            // noteIndex 12: rest
            if (hasLen) {
                push(opAt, op, Category::Rest, "Rest", {explicitByte}, dur, -1, 0);
            } else {
                push(opAt, op, Category::Rest, "Rest", {}, dur, -1, 0);
            }
            continue;
        }

        // ---- operand read (the width law is the walker's and the loop pre-scan's shared one) --------
        const int width = operandWidth(op, version);
        std::uint8_t o[3] = {0, 0, 0};
        if (at + static_cast<std::uint32_t>(width) > kAramSize) {
            return fail(base::Code::TrackOutOfRange,
                        "operands for $" + hexByte(op) + " ran past ARAM");
        }
        for (int i = 0; i < width; ++i) o[static_cast<std::size_t>(i)] = aram[at++];

        // ---- the stops: SFX calls/jumps and the unmapped $E1 (VGMTrans: bContinue = false) ---------
        if (isStopOp(op, version)) {
            const char* mnemonic = "Unknown";
            std::string what;
            if (op == 0xcd) {
                mnemonic = "JumpSfxLo";
                what = "a jump-to-SFX (JumpSfxLo) stops the track";
            } else if (op == 0xce) {
                mnemonic = "JumpSfxHi";
                what = "a jump-to-SFX (JumpSfxHi) stops the track";
            } else if (version == SuzukiVersion::Sd3 && op == 0xfc) {
                mnemonic = "CallSfxLo";
                what = "a call-SFX (CallSfxLo) stops the track";
            } else if (version == SuzukiVersion::Sd3 && op == 0xfd) {
                mnemonic = "CallSfxHi";
                what = "a call-SFX (CallSfxHi) stops the track";
            } else if (op == 0xe1) {
                // Absent from VGMTrans's EventMap (SuzukiSnesSeq.cpp:157) -> its default case
                // logs an unknown and ends the walk. Named with its byte, per the contract.
                what = "the UNMAPPED command $E1 stops the track";
            } else {
                what = "an unmapped 3-operand command at $" + hexByte(op) +
                       " stops the track";
            }
            if (width == 0) {
                push(opAt, op, Category::Unknown, mnemonic, {}, 0, -1, 0);
            } else if (width == 1) {
                push(opAt, op, Category::Unknown, mnemonic, {o[0]}, 0, -1, 0);
            } else {
                push(opAt, op, Category::Unknown, mnemonic, {o[0], o[1], o[2]}, 0, -1, 0);
            }
            song.diagnostics.push_back(trackName + ": " + what + " at $" + std::to_string(opAt));
            out.reachedEnd = true;
            ended = true;
            break;
        }

        // ---- the octave-up duplicates (all versions share the effect; widths differ) ---------------
        if (isOctaveUpOp(op, version)) {
            push(opAt, op, Category::Control, "OctaveUp", {}, 0, -1, 0);
            ++st.octave;
            continue;
        }

        switch (op) {
            case 0xc5:  // octave down
                push(opAt, op, Category::Control, "OctaveDown", {}, 0, -1, 0);
                --st.octave;
                break;
            case 0xc6:  // octave set
                push(opAt, op, Category::Control, "Octave", {o[0]}, 0, -1, 0);
                st.octave = o[0];
                break;
            case 0xc7:
                push(opAt, op, Category::Control, "Nop", {}, 0, -1, 0);
                break;
            case 0xc8:
                push(opAt, op, Category::Control, "NoiseFreq", {o[0]}, 0, -1, 0);
                break;
            case 0xc9:
                push(opAt, op, Category::Control, "NoiseOn", {}, 0, -1, 0);
                break;
            case 0xca:
                push(opAt, op, Category::Control, "NoiseOff", {}, 0, -1, 0);
                break;
            case 0xcb:
                push(opAt, op, Category::Control, "PitchModOn", {}, 0, -1, 0);
                break;
            case 0xcc:
                push(opAt, op, Category::Control, "PitchModOff", {}, 0, -1, 0);
                break;
            case 0xcf:  // tuning: int8 / 16 * 100 cents (the bridge converts; the landing is raw)
                push(opAt, op, Category::Control, "Tuning", {o[0]}, 0, -1, 0);
                break;
            case 0xd0: {  // END (handled above the switch only via this case — see below)
                push(opAt, op, Category::End, "End", {}, 0, -1, 0);
                out.reachedEnd = true;
                if (st.infinitePoint != 0 && !st.infiniteTaken) {
                    // The D7 point's one permitted pass (VGMTrans addLoopForever returns true
                    // while infiniteLoops <= numSequenceLoops — one loop render).
                    st.infiniteTaken = true;
                    if (!song.loopsForever) {
                        song.loopsForever = true;
                        song.loopAddress = st.infinitePoint;
                        song.loopTick = st.infinitePointTick;
                        song.loopEndTick = tick;
                    }
                    at = st.infinitePoint;
                    continue;
                }
                ended = true;
                break;
            }
            case 0xd1:  // tempo: BPM = 10000 / tempo (the bridge's law)
                push(opAt, op, Category::Tempo, "Tempo", {o[0]}, 0, -1, 0);
                break;
            case 0xd2:
            case 0xd3:
                if (version == SuzukiVersion::Sd3) {
                    // SD3 duplicates the loop-start command onto D2/D3 (loadEventMap:131-134).
                    startLoop(opAt, op, o[0]);
                    break;
                }
                push(opAt, op, Category::Control,
                     op == 0xd2 ? "Timer1Freq" : "Timer1FreqRel", {o[0]}, 0, -1, 0);
                break;
            case 0xd4:
                startLoop(opAt, op, o[0]);
                break;
            case 0xd5:  // loop end: repeat or pop (VGMTrans SuzukiSnesSeq.cpp:492-513)
                push(opAt, op, Category::Loop, "LoopEnd", {}, 0, -1, 0);
                if (st.loopLevel == 0) break;
                {
                    const int lev = st.loopLevel - 1;
                    if (st.loopRemaining[static_cast<std::size_t>(lev)] == 0) {
                        --st.loopLevel;  // last pass done
                    } else {
                        st.octave = st.loopOctave[static_cast<std::size_t>(lev)];  // restore
                        --st.loopRemaining[static_cast<std::size_t>(lev)];
                        at = st.loopStart[static_cast<std::size_t>(lev)];
                    }
                }
                break;
            case 0xd6:  // loop break: on the FINAL pass, skip to after the matching D5
                push(opAt, op, Category::Loop, "LoopBreak", {}, 0, -1, 0);
                if (st.loopLevel == 0) break;
                {
                    const int lev = st.loopLevel - 1;
                    if (st.loopRemaining[static_cast<std::size_t>(lev)] == 0) {
                        if (st.loopEndValid[static_cast<std::size_t>(lev)]) {
                            at = st.loopEnd[static_cast<std::size_t>(lev)];
                        } else {
                            song.diagnostics.push_back(
                                trackName + ": a loop break at $" + std::to_string(opAt) +
                                " could not find its matching loop end; the break was skipped "
                                "rather than jumped through a stale address");
                        }
                        --st.loopLevel;
                    }
                    // A non-final pass: no effect (VGMTrans SuzukiSnesSeq.cpp:523 reads
                    // `loopCount == 0` before it jumps).
                }
                break;
            case 0xd7:  // infinite loop point
                push(opAt, op, Category::Loop, "LoopPoint", {}, 0, -1, 0);
                st.infinitePoint = at;
                st.infinitePointTick = tick;
                break;
            case 0xd8:
                push(opAt, op, Category::Control, "AdsrDefault", {}, 0, -1, 0);
                break;
            case 0xd9:
                push(opAt, op, Category::Control, "AdsrAr", {o[0]}, 0, -1, 0);
                break;
            case 0xda:
                push(opAt, op, Category::Control, "AdsrDr", {o[0]}, 0, -1, 0);
                break;
            case 0xdb:
                push(opAt, op, Category::Control, "AdsrSl", {o[0]}, 0, -1, 0);
                break;
            case 0xdc:
                push(opAt, op, Category::Control, "AdsrSr", {o[0]}, 0, -1, 0);
                break;
            case 0xdd:  // duration rate: VGMTrans does not apply it to note lengths either
                push(opAt, op, Category::Control, "DurationRate", {o[0]}, 0, -1, 0);
                break;
            case 0xde:  // program change
                push(opAt, op, Category::Control, "ProgChange", {o[0]}, 0, -1, 0);
                st.nonPercussionProgram = o[0];
                break;
            case 0xdf:
                push(opAt, op, Category::Control, "NoiseFreqRel", {o[0]}, 0, -1, 0);
                break;
            case 0xe0:
                if (version == SuzukiVersion::Sd3) {
                    push(opAt, op, Category::Control, "Volume", {o[0]}, 0, -1, 0);
                } else if (version == SuzukiVersion::Smr) {
                    // MEASURED (SMRPG handler $128C): the operand is ORed into the track ADSR2
                    // under mask $E0 — the sustain LEVEL (top 3 bits), with the sustain rate
                    // cleared. VGMTrans's "unknown1" reading drops a real envelope command.
                    push(opAt, op, Category::Control, "SustainLevel", {o[0]}, 0, -1, 0);
                } else {
                    push(opAt, op, Category::Unknown, "Unknown", {o[0]}, 0, -1, 0);
                }
                break;
            case 0xe2:
                push(opAt, op, Category::Control, "Volume", {o[0]}, 0, -1, 0);
                break;
            case 0xe3:
                push(opAt, op, Category::Control, "VolumeRel", {o[0]}, 0, -1, 0);
                break;
            case 0xe4:
                push(opAt, op, Category::Control, "VolumeFade", {o[0], o[1]}, 0, -1, 0);
                break;
            case 0xe5:
                push(opAt, op, Category::Control, "Portamento", {o[0], o[1]}, 0, -1, 0);
                break;
            case 0xe6:
                push(opAt, op, Category::Control, "PortamentoToggle", {}, 0, -1, 0);
                break;
            case 0xe7:
                push(opAt, op, Category::Control, "Pan", {o[0]}, 0, -1, 0);
                break;
            case 0xe8:
                push(opAt, op, Category::Control, "PanFade", {o[0], o[1]}, 0, -1, 0);
                break;
            case 0xe9:
                push(opAt, op, Category::Control, "PanLfoOn", {o[0], o[1]}, 0, -1, 0);
                break;
            case 0xea:
                push(opAt, op, Category::Control, "PanLfoRestart", {}, 0, -1, 0);
                break;
            case 0xeb:
                push(opAt, op, Category::Control, "PanLfoOff", {}, 0, -1, 0);
                break;
            case 0xec:  // transpose absolute: int8 / 4 semitones, folded into later notes
                push(opAt, op, Category::Control, "TransposeAbs", {o[0]}, 0, -1, 0);
                st.transpose = static_cast<std::int8_t>(o[0]) / 4;
                break;
            case 0xed:  // transpose relative
                push(opAt, op, Category::Control, "TransposeRel", {o[0]}, 0, -1, 0);
                st.transpose += static_cast<std::int8_t>(o[0]) / 4;
                break;
            case 0xee:
                push(opAt, op, Category::Control, "PercOn", {}, 0, -1, 0);
                st.percussion = true;
                break;
            case 0xef:
                push(opAt, op, Category::Control, "PercOff", {}, 0, -1, 0);
                st.percussion = false;
                break;
            case 0xf0:
                push(opAt, op, Category::Control, "VibratoOn", {o[0], o[1]}, 0, -1, 0);
                break;
            case 0xf1:
                push(opAt, op, Category::Control, "VibratoOnDelay", {o[0], o[1], o[2]}, 0, -1, 0);
                break;
            case 0xf2:  // tempo relative: BPM = 10000 / (tempo + int8)
                push(opAt, op, Category::Tempo, "TempoRel", {o[0]}, 0, -1, 0);
                break;
            case 0xf3:
                push(opAt, op, Category::Control, "VibratoOff", {}, 0, -1, 0);
                break;
            case 0xf4:
                push(opAt, op, Category::Control, "TremoloOn", {o[0], o[1]}, 0, -1, 0);
                break;
            case 0xf5:
                push(opAt, op, Category::Control, "TremoloOnDelay", {o[0], o[1], o[2]}, 0, -1, 0);
                break;
            case 0xf6:  // SMR: MEASURED (main loop $0E15) — the operand arms a slide from the
                        // PREVIOUS key to the next note's key (the portamento trigger the note
                        // path consumes); SD3's octave-up duplicate was handled above.
                if (version == SuzukiVersion::Smr) {
                    push(opAt, op, Category::Control, "SlidePrev", {o[0]}, 0, -1, 0);
                } else {
                    push(opAt, op, Category::Unknown, "Unknown", {o[0]}, 0, -1, 0);
                }
                break;
            case 0xf7:
                push(opAt, op, Category::Control, "TremoloOff", {}, 0, -1, 0);
                break;
            case 0xf8:
                push(opAt, op, Category::Control, "SlurOn", {}, 0, -1, 0);
                break;
            case 0xf9:
                push(opAt, op, Category::Control, "SlurOff", {}, 0, -1, 0);
                break;
            case 0xfa:
                push(opAt, op, Category::Control, "EchoOn", {}, 0, -1, 0);
                break;
            case 0xfb:
                push(opAt, op, Category::Control, "EchoOff", {}, 0, -1, 0);
                break;
            case 0xfc: {
                // MEASURED (SMRPG handler $14F0 -> $15CE/$169C): the three operands configure
                // the S-DSP echo — EDL, EFB, and the EVOL source (scaled by a global, $36, in
                // the driver). NOT a track stop: the five SMRPG tracks that hit it today were
                // truncated by the old reading. SD3's call-SFX pair stopped above; BL's
                // octave-up duplicate hit the guard.
                if (version == SuzukiVersion::Smr) {
                    push(opAt, op, Category::Control, "EchoConfig", {o[0], o[1], o[2]}, 0, -1, 0);
                } else {
                    push(opAt, op, Category::Control, "OctaveUp", {}, 0, -1, 0);
                    ++st.octave;
                }
                break;
            }
            case 0xfd:  // non-SD3 (SMR's and BL's octave-up dups hit the guard)
                push(opAt, op, Category::Control, "OctaveUp", {}, 0, -1, 0);
                ++st.octave;
                break;
            case 0xfe:  // SMR: MEASURED (handler $1174): jump back to the loop start — a
                        // loop-repeat marker inside a D4..D5 body. SD3's octave-up dup hit
                        // the guard; BL/unknown land named.
                if (version == SuzukiVersion::Smr) {
                    push(opAt, op, Category::Loop, "LoopRepeat", {}, 0, -1, 0);
                } else {
                    push(opAt, op, Category::Unknown, "Unknown", {}, 0, -1, 0);
                }
                break;
            case 0xff:
                push(opAt, op, Category::Unknown, "Unknown", {}, 0, -1, 0);
                break;
            default:
                // Unreachable for a uint8 (every byte is classified above); kept so a future
                // width change lands as a named event instead of falling out of the walk.
                push(opAt, op, Category::Unknown, "Unknown", {}, 0, -1, 0);
                break;
        }
        if (ended) break;
    }

    if (out.events.size() >= options.maxTrackEvents) {
        return fail(base::Code::TrackOutOfRange,
                    "exceeded the event budget (" + std::to_string(options.maxTrackEvents) +
                        "); the walk was refused rather than truncated");
    }
    out.endTick = tick;
    out.loops = st.infiniteTaken;
    return result;
}

}  // namespace

base::Result<SuzukiSong> decodeSuzukiSpc(std::span<const std::uint8_t> spc,
                                         const SuzukiDecodeOptions& options) {
    // Container: 0x100 header + 0x10000 ARAM + 0x80 DSP registers, exactly what loadSpc reads.
    constexpr std::size_t kMinSize = 0x100 + 0x10000 + 0x80;
    if (spc.size() < kMinSize) {
        base::Result<SuzukiSong> r;
        r.error = {base::Code::CorruptHeader,
                   "the file is " + std::to_string(spc.size()) +
                       " bytes; an SPC snapshot is at least 66048"};
        return r;
    }
    const std::span<const std::uint8_t> aram = spc.subspan(0x100, kAramSize);
    const std::span<const std::uint8_t> dsp = spc.subspan(0x10100, 0x80);

    const SuzukiProbe probe = probeSuzukiSpc(aram);
    auto refuse = [&](base::Code code, std::string detail) {
        base::Result<SuzukiSong> r;
        r.error = {code, std::move(detail)};
        return r;
    };
    if (!probe.isSuzuki || !probe.reason.empty() ||
        (probe.version != SuzukiVersion::Sd3 && probe.version != SuzukiVersion::Smr)) {
        return refuse(base::Code::UnsupportedVersion,
                      probe.reason.empty() ? std::string(
                          "not a SuzukiSnes snapshot this build reads (SD3 / Super Mario RPG)")
                                           : probe.reason);
    }

    SuzukiSong song;
    song.version = probe.version;
    song.probe = probe;
    song.spcBytes.assign(spc.begin(), spc.end());

    // ---- the header: track pointers and the drum-kit block (VGMTrans SuzukiSnesSeq::parseHeader) ---
    //
    // SD3: 8 LE16 pointers at the sequence header, then the kit block at header+16.
    // BL/SMR: the kit block FIRST at the header (0..12 entries of 5 bytes, terminated by a byte
    // >= 0x80 — this corpus's SD3 kits are EMPTY, first byte $FF), then the 8 pointers.
    const std::uint32_t seqHeader = probe.seqHeaderAram;
    if (seqHeader == 0 || seqHeader >= kAramSize) {
        return refuse(base::Code::CorruptHeader,
                      "the Suzuki sequence header names ARAM $" + std::to_string(seqHeader) +
                          ", which is not readable");
    }
    std::uint32_t kitAt = 0;
    std::uint32_t ptrAt = 0;
    if (probe.version == SuzukiVersion::Sd3) {
        if (seqHeader + 17 > kAramSize) {
            return refuse(base::Code::CorruptHeader,
                          "the Suzuki pointer table / drum-kit block at $" +
                              std::to_string(seqHeader) + " runs past ARAM");
        }
        ptrAt = seqHeader;
        kitAt = seqHeader + 16;
    } else {
        kitAt = seqHeader;
    }
    for (;;) {
        if (kitAt + 1 > kAramSize) {
            return refuse(base::Code::CorruptHeader,
                          "the Suzuki drum-kit block at $" + std::to_string(seqHeader) +
                              " runs past ARAM without a terminator");
        }
        const std::uint8_t first = aram[kitAt];
        if (first >= 0x80) {
            ++kitAt;  // the terminator byte itself
            break;
        }
        if (kitAt + 5 > kAramSize) {
            return refuse(base::Code::CorruptHeader,
                          "a Suzuki drum-kit entry at $" + std::to_string(kitAt) +
                              " runs past ARAM");
        }
        if (song.drumKit.size() >= 128) {
            return refuse(base::Code::CorruptHeader,
                          "the Suzuki drum-kit block at $" + std::to_string(seqHeader) +
                              " holds more than 128 entries without a terminator");
        }
        SuzukiKitEntry entry;
        entry.noteIndex = aram[kitAt];
        entry.baseInstr = aram[kitAt + 1];
        entry.unityKey = aram[kitAt + 2];
        entry.volume = aram[kitAt + 3];
        entry.pan = aram[kitAt + 4];
        song.drumKit.push_back(entry);
        kitAt += 5;
    }
    if (probe.version != SuzukiVersion::Sd3) ptrAt = kitAt;
    if (ptrAt + 16 > kAramSize) {
        return refuse(base::Code::CorruptHeader,
                      "the Suzuki 8-track pointer table at $" + std::to_string(ptrAt) +
                          " runs past ARAM");
    }

    // ---- THE RUNTIME KIT: THE ZERO-PAGE TABLE THE DRIVER ACTUALLY READS -----------------------------
    //
    // The header kit block is only the LOAD-TIME source: the song-load routine (SD3's at $0482)
    // copies it into a zero-page table — base $75 on SD3, $6A on SMRPG, FOUR bytes per entry
    // [program, key, volume, pan] indexed by note noteIndex — and the percussion handler
    // (SD3 $0FA9, SMRPG $0FE9) reads THAT table per hit, applying every field. The header
    // parse above stands for the pointer-table walk and the diagnostic; the kit the driver
    // sounds is the snapshot's captured zero page. That is where SD3's drums live: every SD3
    // header kit is $FF-terminated and empty, while 58/79 snapshots carry live zero-page kits
    // (measured 2026-11-07). A snapshot captured before its kit was loaded (or a synthesised
    // cartridge image, whose SPC700 never ran) has a zeroed table — the header kit is the
    // fallback there, same as today's reading.
    {
        const std::uint32_t kitZp = probe.version == SuzukiVersion::Sd3 ? 0x75 : 0x6A;
        std::vector<SuzukiKitEntry> runtime;
        for (int slot = 0; slot < 12; ++slot) {
            const std::uint32_t at = kitZp + static_cast<std::uint32_t>(slot) * 4u;
            if (at + 4 > kAramSize) break;
            const std::uint8_t prog = aram[at];
            const std::uint8_t key = aram[at + 1];
            const std::uint8_t vol = aram[at + 2];
            const std::uint8_t pan = aram[at + 3];
            if (prog == 0 && key == 0 && vol == 0 && pan == 0) continue;
            SuzukiKitEntry entry;
            entry.noteIndex = static_cast<std::uint8_t>(slot);
            entry.baseInstr = prog;
            entry.unityKey = key;    // THE PITCH KEY the drum sounds at (not a unity key)
            entry.volume = vol;
            entry.pan = pan;
            runtime.push_back(entry);
        }
        if (!runtime.empty()) {
            if (!song.drumKit.empty()) {
                song.diagnostics.push_back(
                    "the header kit block names " + std::to_string(song.drumKit.size()) +
                    " entries but the snapshot's zero page carries " +
                    std::to_string(runtime.size()) +
                    "; the zero-page table is what the driver reads and is used");
            }
            song.drumKit = std::move(runtime);
        }
    }

    // ---- the instrument table (VGMTrans SuzukiSnesInstr.cpp:42-90, per-entry) ---------------------
    //
    // The reference STOPS building instruments at the first ADSR word of 0; this build refuses
    // each entry individually (SRCN in range, DIR start sane, ADSR word != 0, tuning word !=
    // $FFFF) — an order-independent rule, recorded in docs/134 §7.
    for (int program = 0; program < 0x80; ++program) {
        auto& inst = song.instruments[static_cast<std::size_t>(program)];
        const std::uint32_t srcnAt = static_cast<std::uint32_t>(probe.srcnTable) +
                                     static_cast<std::uint32_t>(program);
        if (srcnAt >= kAramSize) break;
        const std::uint8_t srcn = aram[srcnAt];
        inst.srcn = srcn;
        bool valid = srcn < kSuzukiSrcnCount;
        if (valid) {
            const std::uint32_t dirAt = static_cast<std::uint32_t>(probe.dirPage) + 4u * srcn;
            const std::uint32_t start = dirAt + 2 <= kAramSize ? rd16(aram, dirAt) : 0;
            valid = start >= 0x0100 && start >= probe.dirPage;
        }
        if (valid) {
            const std::uint32_t adsrAt = static_cast<std::uint32_t>(probe.adsrTable) + 2u * srcn;
            if (adsrAt + 1 >= kAramSize) {
                valid = false;
            } else {
                inst.adsr1 = aram[adsrAt];
                inst.adsr2 = aram[adsrAt + 1];
                valid = (static_cast<std::uint16_t>(inst.adsr1) | (inst.adsr2 << 8)) != 0;
            }
        } else if (static_cast<std::uint32_t>(probe.adsrTable) + 2u * srcn + 1 < kAramSize) {
            inst.adsr1 = aram[static_cast<std::uint32_t>(probe.adsrTable) + 2u * srcn];
            inst.adsr2 = aram[static_cast<std::uint32_t>(probe.adsrTable) + 2u * srcn + 1];
        }
        if (valid) {
            const std::uint32_t volAt = static_cast<std::uint32_t>(probe.volumeTable) + 2u * srcn;
            if (volAt >= kAramSize) {
                valid = false;
            } else {
                inst.volume = aram[volAt];
            }
        }
        if (valid) {
            const std::uint32_t tuneAt = static_cast<std::uint32_t>(probe.tuningTable) + 2u * srcn;
            if (tuneAt + 1 >= kAramSize) {
                valid = false;
            } else {
                inst.fine = aram[tuneAt];
                inst.coarse = static_cast<std::int8_t>(aram[tuneAt + 1]);
                // VGMTrans skips a $FFFF tuning entry (SuzukiSnesInstr.cpp:82-84).
                valid = !(inst.fine == 0xff && aram[tuneAt + 1] == 0xff);
            }
        }
        inst.valid = valid;
    }

    // ---- walk the tracks ---------------------------------------------------------------------------
    Sequence& seq = song.sequence;
    seq.driver = akao::SourceDriver::SuzukiSnes;
    seq.tracks.assign(8, Track{});
    std::size_t activeTracks = 0;
    for (int t = 0; t < 8; ++t) {
        const std::uint16_t ptr = rd16(aram, ptrAt + static_cast<std::uint32_t>(t) * 2);
        if (ptr == 0) continue;  // an inactive slot (VGMTrans creates no track for it)
        auto walked = decodeTrack(aram, probe.version, t, ptr, song, options);
        if (!walked.ok()) {
            base::Result<SuzukiSong> r;
            r.error = walked.error;
            return r;
        }
        Track& track = seq.tracks[static_cast<std::size_t>(t)];
        track.events = std::move(walked.value.events);
        track.endTick = walked.value.endTick;
        track.reachedEnd = walked.value.reachedEnd;
        track.loops = walked.value.loops;
        if (walked.value.hadDrum && !walked.value.hadNote) {
            track.voiceKind = akao::VoiceKind::Percussion;
        }
        ++activeTracks;
    }
    if (activeTracks == 0) {
        song.diagnostics.push_back(
            "the sequence header's eight track pointers are all zero — a snapshot with no song "
            "loaded (counted, not refused)");
    }

    // ---- metadata ---------------------------------------------------------------------------------
    seq.id = 0;
    seq.ppqn = akao::kPpqn;
    seq.noteCount = 0;
    for (const auto& track : seq.tracks) {
        for (const Event& e : track.events) {
            if (e.category == Category::Note) ++seq.noteCount;
        }
    }

    // The snapshot's DSP echo state, as every SNES import carries it — THE N-SPC READER'S
    // REGISTER LAW (ninspc_spc.cpp:1528-1535). This block used to read ESA ($6D) as the delay,
    // $6E as the feedback and ENDX ($7C) as the volume, with the enable flag inverted — none
    // of those registers is the echo's (EDL is $7D, EFB $0D, EVOL $2C, FLG bit 5 is
    // echo-write-DISABLE) — which is the "echo isn't playing back" defect whole.
    seq.snesEcho.present = true;
    seq.snesEcho.delay = dsp[0x7d] & 0x0f;           // EDL, low nibble
    seq.snesEcho.feedback = dsp[0x0d];               // EFB (signed byte kept raw)
    seq.snesEcho.volume = dsp[0x2c];                 // EVOL L (signed byte kept raw)
    for (int i = 0; i < 8; ++i) {
        seq.snesEcho.fir[static_cast<std::size_t>(i)] = dsp[0x0f + 0x10 * i];
    }
    seq.snesEcho.routingMask = dsp[0x4d];
    seq.snesEcho.enabled = (dsp[0x6c] & 0x20) == 0;  // FLG bit 5 = echo write DISABLE
    seq.snesEcho.source = std::string(suzukiVersionName(probe.version)) +
                          " snapshot DSP registers";
    // The loader's own DIR page (the pattern operand) against the live register — a mismatch is
    // recorded rather than silently preferred either way; the pattern page wins (it is what the
    // driver's `mov $f3,#$XX` writes).
    if (static_cast<std::uint16_t>(dsp[0x5d]) << 8 != probe.dirPage) {
        song.diagnostics.push_back(
            "the DSP DIR register names page $" +
            std::to_string(static_cast<unsigned>(dsp[0x5d]) << 8) +
            " but the loader writes page $" + std::to_string(probe.dirPage) +
            "; the loader's page is used");
    }

    song.diagnostics.insert(
        song.diagnostics.begin(),
        std::string("profile ") + suzukiVersionName(probe.version) + ": sequence header $" +
            std::to_string(seqHeader) + ", DIR page $" + std::to_string(probe.dirPage) +
            ", SRCN table $" + std::to_string(probe.srcnTable) + ", " +
            std::to_string(activeTracks) + " active track(s), " +
            std::to_string(song.drumKit.size()) + " drum kit entr(ies), " +
            std::to_string(seq.noteCount) + " note(s)");

    return base::Result<SuzukiSong>{std::move(song), base::Error{}};
}

int suzukiOperandWidth(std::uint8_t opcode, SuzukiVersion version) noexcept {
    return operandWidth(opcode, version);
}

std::span<const std::uint8_t> suzukiNoteDurationTable() noexcept { return kNoteDurTable; }

}  // namespace akseq::codec::snes
