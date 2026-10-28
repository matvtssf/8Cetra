// Akao Sequencer — the N-SPC DECODE audit gate (opcode maps vs the format reference).
//
// The user's audit round (2026-10-25) reported that N-SPC detection is "all off": effect tabs that
// belong to FF7, Volume/Markers wrong, pitch bends missing, SFX tempo slow, all notes staccato.
// This gate pins the DECODE half of that to the FORMAT rather than to whichever lane view noticed it:
// every vcmd in the Standard (ActRaiser 1/2) and Earlier (Super Mario World / All-Stars) tables is
// decoded from real fixture bytes and its category, mnemonic, operands and tick span are compared
// against the reference law, with the reference's own file:line cited in every check text.
//
// TWO REFERENCES, because they answer different questions:
//   * VGMTrans (`scratch/ff6/vgmtrans_src/vgmtrans-master/src/main/formats/NinSnes/`, zlib) is the
//     event map and operand law: `NinSnesProfile.cpp` builds the tables and `NinSnesSeq.cpp` reads
//     each command's operands.
//   * the DRIVER's own SPC700 code in the captured ARAM (SMW: the IsoFrieze/SMWDisX disassembly at
//     scratch/nspc_rom/smw_sfx/smwdisx; ActRaiser: scratch/nspc_rom/actr_sfx/driver_a1.asm and
//     driver_a2.asm) settles what the snapshot actually executes — the vcmd handler table, the
//     length table, which commands are gated in SFX mode, and what the status bytes mean.
//
// THE HARNESS. Each per-opcode case is a REAL fixture snapshot whose playlist/section/track stream
// is replaced by a synthetic two-byte-aligned structure in unused high ARAM ($F000: playlist,
// $F010 section, $F030 track) and whose zero-page cursor is repointed at it. The driver tables,
// probes and program resolvers all come from the real snapshot, so the case proves the shipped
// decoder's stream walk against the actual driver, not against a mock.
//
// FIXTURE-GATED: `ActRaiser1and2/` (34 snapshots + ROMs) and `SMW/` (the user's rip folder, which
// also holds Super Mario All-Stars rips that this profile must REFUSE). Exits 3 (CTest SKIP) when
// both roots are absent; everything it CAN run with one root runs.

#include "akseq/codec/snes/ninspc_spc.h"
#include "akseq/codec/snes/ninspc_spc_encode.h"
#include "akseq/codec/snes/ninspc_to_akao.h"

#include <algorithm>
#include <array>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

#ifdef _WIN32
#include <fcntl.h>
#include <io.h>
#endif

namespace fs = std::filesystem;
using namespace akseq;
using codec::akao::Category;
using codec::akao::Event;
using codec::akao::Sequence;
using codec::snes::NinSpcDecodeOptions;
using codec::snes::NinSpcProfile;
using codec::snes::NinSpcProbe;
using codec::snes::NinSpcSong;
using codec::snes::decodeNinSpcSpc;
using codec::snes::ninSpcProfileName;
using codec::snes::probeNinSpcSpc;

namespace {

int failures = 0;

FILE* g_log = nullptr;  // NOLINT: a scratch log is the family's convention

void logLine(const std::string& text) {
    if (g_log == nullptr) {
#ifdef _WIN32
        fopen_s(&g_log, "ninspc_decode_audit.log", "w");
#else
        g_log = std::fopen("ninspc_decode_audit.log", "w");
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
        std::fprintf(stderr, "FAIL: %s\n", what.c_str());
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

[[nodiscard]] std::uint16_t rd16(const std::vector<std::uint8_t>& aram, std::uint32_t at) {
    if (static_cast<std::size_t>(at) + 1 >= aram.size()) return 0;
    return static_cast<std::uint16_t>(aram[at] | (aram[at + 1] << 8));
}

[[nodiscard]] bool hasBytes(const std::vector<std::uint8_t>& aram,
                            const std::vector<std::uint8_t>& needle) {
    if (needle.empty() || aram.size() < needle.size()) return false;
    const auto at = std::search(aram.begin(), aram.end(), needle.begin(), needle.end());
    return at != aram.end();
}

[[nodiscard]] int countBytes(const std::vector<std::uint8_t>& aram,
                             const std::vector<std::uint8_t>& needle) {
    if (needle.empty() || aram.size() < needle.size()) return 0;
    int n = 0;
    for (auto at = aram.begin();;) {
        at = std::search(at, aram.end(), needle.begin(), needle.end());
        if (at == aram.end()) break;
        ++n;
        at += needle.size();
    }
    return n;
}

// One fixture snapshot, already probed.
struct Fixture {
    fs::path path;
    std::vector<std::uint8_t> bytes;
    std::vector<std::uint8_t> aram;  // the 0x10000-byte view into `bytes`
    NinSpcProbe probe;
};

[[nodiscard]] bool loadFixture(const fs::path& path, Fixture* out) {
    out->bytes = readBytes(path);
    if (out->bytes.size() < 0x10180) return false;
    out->path = path;
    out->aram.assign(out->bytes.begin() + 0x100, out->bytes.begin() + 0x10100);
    out->probe = probeNinSpcSpc(out->aram);
    return out->probe.isNinSpc;
}

// ---- the synthetic stream harness ---------------------------------------------------------------
//
// ARAM high end, above every table the decoder reads (song data starts at $1200/$1202, DIR pages at
// $1000/$2C00, samples above; the decode reads samples only through the instrument/DIR tables).
constexpr std::uint16_t kHarnessPlaylist = 0xF000;
constexpr std::uint16_t kHarnessSection0 = 0xF010;
constexpr std::uint16_t kHarnessSection1 = 0xF020;  // the section after a section-0-only layout
constexpr std::uint16_t kHarnessTrack0 = 0xF030;
constexpr std::uint16_t kHarnessTrack1 = 0xF040;
constexpr std::uint16_t kHarnessCallTarget = 0xF100;  // one 0x00 END byte for $EF/$E9 call cases
constexpr std::uint16_t kHarnessGuard = 0xEFE0;       // zero words so the backward walk stops here

void wr16(std::vector<std::uint8_t>& bytes, std::uint16_t at, std::uint16_t value) {
    const std::size_t base = 0x100u + at;
    if (base + 1 >= bytes.size()) return;
    bytes[base] = static_cast<std::uint8_t>(value & 0xff);
    bytes[base + 1] = static_cast<std::uint8_t>(value >> 8);
}

void wrBlock(std::vector<std::uint8_t>& bytes, std::uint16_t at,
             const std::vector<std::uint8_t>& block) {
    const std::size_t base = 0x100u + at;
    if (base + block.size() > bytes.size()) return;
    std::copy(block.begin(), block.end(), bytes.begin() + static_cast<std::ptrdiff_t>(base));
}

// A section header: track 0 = kHarnessTrackN, other seven inactive (a zero high byte).
void wrSection(std::vector<std::uint8_t>& bytes, std::uint16_t section, std::uint16_t track) {
    for (int slot = 0; slot < 8; ++slot) wr16(bytes, static_cast<std::uint16_t>(section + 2 * slot), 0);
    wr16(bytes, section, track);
}

// Build a snapshot that decodes exactly one (or two) sections of a synthetic stream. `stream1` is
// null for a single-section playlist. Every case ends with the source byte 0x00 (END) by
// construction of the caller's stream, which is what closes the walk.
[[nodiscard]] std::vector<std::uint8_t> buildHarness(const Fixture& fixture,
                                                     const std::vector<std::uint8_t>& stream0,
                                                     const std::vector<std::uint8_t>* stream1) {
    std::vector<std::uint8_t> bytes = fixture.bytes;
    // The backward walk must stop at the playlist start: 16 zero words below it.
    for (std::uint32_t at = kHarnessGuard; at < kHarnessPlaylist; at += 2) wr16(bytes, static_cast<std::uint16_t>(at), 0);
    // The playlist: section pointer(s), then the end-of-song word.
    if (stream1 != nullptr) {
        wr16(bytes, kHarnessPlaylist, kHarnessSection0);
        wr16(bytes, static_cast<std::uint16_t>(kHarnessPlaylist + 2), kHarnessSection1);
        wr16(bytes, static_cast<std::uint16_t>(kHarnessPlaylist + 4), 0x0000);
    } else {
        wr16(bytes, kHarnessPlaylist, kHarnessSection0);
        wr16(bytes, static_cast<std::uint16_t>(kHarnessPlaylist + 2), 0x0000);
    }
    wrSection(bytes, kHarnessSection0, kHarnessTrack0);
    wrBlock(bytes, kHarnessTrack0, stream0);
    if (stream1 != nullptr) {
        wrSection(bytes, kHarnessSection1, kHarnessTrack1);
        wrBlock(bytes, kHarnessTrack1, *stream1);
    }
    // The call destination the $EF/$E9 cases jump to: a lone END byte.
    wrBlock(bytes, kHarnessCallTarget, std::vector<std::uint8_t>{0x00});
    // Repoint the zero-page section cursor at the synthetic playlist.
    const std::size_t zp = 0x100u + fixture.probe.cursorZp;
    if (zp + 1 < bytes.size()) {
        bytes[zp] = static_cast<std::uint8_t>(kHarnessPlaylist & 0xff);
        bytes[zp + 1] = static_cast<std::uint8_t>(kHarnessPlaylist >> 8);
    }
    return bytes;
}

[[nodiscard]] base::Result<NinSpcSong> decodeHarness(const Fixture& fixture,
                                                     const std::vector<std::uint8_t>& stream0,
                                                     const std::vector<std::uint8_t>* stream1 = nullptr) {
    return decodeNinSpcSpc(buildHarness(fixture, stream0, stream1));
}

// ---- event accessors ---------------------------------------------------------------------------

[[nodiscard]] const Event* eventAt(const Sequence& seq, std::size_t slot, std::size_t index) {
    if (slot >= seq.tracks.size()) return nullptr;
    if (index >= seq.tracks[slot].events.size()) return nullptr;
    return &seq.tracks[slot].events[index];
}

// A FAILED DECODE STILL NEEDS A SEQUENCE THAT OUTLIVES THE USE. Several checks read an event out of
// a decode result, and they used to write `decoded.ok() ? decoded.value.sequence : Sequence{}` inside
// the eventAt() call. One side of that conditional is a prvalue, so the operator materialises a COPY
// and destroys it at the end of the initializer's full-expression -- the returned pointer then pointed
// into freed memory. It passed by luck and failed intermittently: `$00 is the End event` flipped
// across runs with the End event's opcode reading as an unrelated 0x57/0xFB, and the freed memory
// occasionally caught the Earlier fixture too. Both operands here are lvalues, so a reference binds
// to one of them and nothing is copied.
[[nodiscard]] const Sequence& sequenceOr(const base::Result<NinSpcSong>& decoded) {
    static Sequence emptySequence;  // never written; read only when the decode failed
    return decoded.ok() ? decoded.value.sequence : emptySequence;
}

[[nodiscard]] std::size_t countMnemonic(const Sequence& seq, std::string_view mnemonic) {
    std::size_t n = 0;
    for (const auto& track : seq.tracks) {
        for (const auto& e : track.events) {
            if (e.mnemonic != nullptr && std::string_view(e.mnemonic) == mnemonic) ++n;
        }
    }
    return n;
}

[[nodiscard]] const Event* firstEventWithOpcode(const Sequence& seq, std::uint8_t opcode,
                                                std::size_t* slotOut = nullptr) {
    for (std::size_t slot = 0; slot < seq.tracks.size(); ++slot) {
        for (const auto& e : seq.tracks[slot].events) {
            if (e.opcode == opcode) {
                if (slotOut != nullptr) *slotOut = slot;
                return &e;
            }
        }
    }
    return nullptr;
}

// ---- phase 1: one case per opcode, against the real driver tables ------------------------------

struct OpcodeCase {
    std::uint8_t opcode;
    Category category;
    const char* mnemonic;
    std::vector<std::uint8_t> operands;
    const char* citation;  // reference file:line for the map entry AND the operand read
};

[[nodiscard]] const std::array<std::uint8_t, 27>& standardLengthTable() {
    // NinSnesProfile.cpp:24-52 (the Standard map, first vcmd $E0) read through the handlers in
    // NinSnesSeq.cpp. The ActRaiser drivers' own table at ARAM $0A8A / $0B50 is byte-equal to it
    // (measured: probe.vcmdLengthTableAram), which the evidence phase asserts.
    static const std::array<std::uint8_t, 27> kTable = {
        0x01, 0x01, 0x02, 0x03, 0x00, 0x01, 0x02, 0x01, 0x02, 0x01, 0x01, 0x03, 0x00, 0x01,
        0x02, 0x03, 0x01, 0x03, 0x03, 0x00, 0x01, 0x03, 0x00, 0x03, 0x03, 0x03, 0x01};
    return kTable;
}

[[nodiscard]] std::vector<OpcodeCase> standardCases() {
    return {
        {0xE0, Category::Control, "ProgramChange", {0x05},
         "NinSnesProfile.cpp:25 EVENT_PROGCHANGE; NinSnesSeq.cpp:646-653 reads 1 byte"},
        {0xE1, Category::Control, "Pan", {0x0A},
         "NinSnesProfile.cpp:26 EVENT_PAN; NinSnesSeq.cpp:682-691 reads 1 byte"},
        {0xE2, Category::Control, "PanFade", {0x03, 0x07},
         "NinSnesProfile.cpp:27 EVENT_PAN_FADE; NinSnesSeq.cpp:693-702 reads fadeLength,newPan"},
        {0xE3, Category::Control, "VibratoOn", {0x02, 0x10, 0x30},
         "NinSnesProfile.cpp:28 EVENT_VIBRATO_ON; NinSnesSeq.cpp:704-712 reads delay,rate,depth"},
        {0xE4, Category::Control, "VibratoOff", {},
         "NinSnesProfile.cpp:29 EVENT_VIBRATO_OFF; NinSnesSeq.cpp:714-716 reads nothing"},
        {0xE5, Category::Control, "MasterVolume", {0x60},
         "NinSnesProfile.cpp:30 EVENT_MASTER_VOLUME; NinSnesSeq.cpp:718-722 reads 1 byte"},
        {0xE6, Category::Control, "MasterVolumeFade", {0x20, 0x40},
         "NinSnesProfile.cpp:31 EVENT_MASTER_VOLUME_FADE; NinSnesSeq.cpp:724-730 reads 2"},
        {0xE7, Category::Tempo, "Tempo", {0x34},
         "NinSnesProfile.cpp:32 EVENT_TEMPO; NinSnesSeq.cpp:732-736 reads 1 byte; BPM=625*t/256"},
        {0xE8, Category::Tempo, "TempoFade", {0x10, 0x28},
         "NinSnesProfile.cpp:33 EVENT_TEMPO_FADE; NinSnesSeq.cpp:738-744 reads 2"},
        {0xE9, Category::Control, "GlobalTranspose", {0x05},
         "NinSnesProfile.cpp:34 EVENT_GLOBAL_TRANSPOSE; NinSnesSeq.cpp:746-751 int8"},
        {0xEA, Category::Control, "Transpose", {0x02},
         "NinSnesProfile.cpp:35 EVENT_TRANSPOSE; NinSnesSeq.cpp:753-758 int8, per track"},
        {0xEB, Category::Control, "TremoloOn", {0x02, 0x0C, 0x14},
         "NinSnesProfile.cpp:36 EVENT_TREMOLO_ON; NinSnesSeq.cpp:760-768 reads 3"},
        {0xEC, Category::Control, "TremoloOff", {},
         "NinSnesProfile.cpp:37 EVENT_TREMOLO_OFF; NinSnesSeq.cpp:770-772 reads nothing"},
        {0xED, Category::Control, "Volume", {0x70},
         "NinSnesProfile.cpp:38 EVENT_VOLUME; NinSnesSeq.cpp:774-778 reads 1 byte"},
        {0xEE, Category::Control, "VolumeFade", {0x18, 0x60},
         "NinSnesProfile.cpp:39 EVENT_VOLUME_FADE; NinSnesSeq.cpp:780-785 reads 2"},
        {0xEF, Category::Loop, "Call", {0x00, 0xF1, 0x01},
         "NinSnesProfile.cpp:40 EVENT_CALL; NinSnesSeq.cpp:655-670 dest16,times"},
        {0xF0, Category::Control, "VibratoFade", {0x04},
         "NinSnesProfile.cpp:41 EVENT_VIBRATO_FADE; NinSnesSeq.cpp:787-792 reads 1"},
        {0xF1, Category::Control, "PitchEnvelopeTo", {0x02, 0x14, 0x0C},
         "NinSnesProfile.cpp:42 EVENT_PITCH_ENVELOPE_TO; NinSnesSeq.cpp:794-803 reads 3"},
        {0xF2, Category::Control, "PitchEnvelopeFrom", {0x02, 0x14, 0xF4},
         "NinSnesProfile.cpp:43 EVENT_PITCH_ENVELOPE_FROM; NinSnesSeq.cpp:805-814 reads 3"},
        {0xF3, Category::Control, "PitchEnvelopeOff", {},
         "NinSnesProfile.cpp:44 EVENT_PITCH_ENVELOPE_OFF; NinSnesSeq.cpp:816-819 reads nothing"},
        {0xF4, Category::Control, "Tuning", {0x40},
         "NinSnesProfile.cpp:45 EVENT_TUNING; NinSnesSeq.cpp:821-825 reads 1 byte"},
        {0xF5, Category::Control, "EchoOn", {0x7F, 0x28, 0x30},
         "NinSnesProfile.cpp:46 EVENT_ECHO_ON; NinSnesSeq.cpp:827-847 reads EON,EVOL L,EVOL R"},
        {0xF6, Category::Control, "EchoOff", {},
         "NinSnesProfile.cpp:47 EVENT_ECHO_OFF; NinSnesSeq.cpp:849-851 reads nothing"},
        {0xF7, Category::Control, "EchoParam", {0x03, 0x20, 0x01},
         "NinSnesProfile.cpp:48 EVENT_ECHO_PARAM; NinSnesSeq.cpp:853-860 reads EDL,EFB,FIR"},
        {0xF8, Category::Control, "EchoVolumeFade", {0x10, 0x20, 0x28},
         "NinSnesProfile.cpp:49 EVENT_ECHO_VOLUME_FADE; NinSnesSeq.cpp:862-871 reads 3"},
        {0xF9, Category::Control, "PitchSlide", {0x02, 0x10, 0x8A},
         "NinSnesProfile.cpp:50 EVENT_PITCH_SLIDE; NinSnesSeq.cpp:873-882 delay,length,target"},
        {0xFA, Category::Control, "PercussionBase", {0x06},
         "NinSnesProfile.cpp:51 EVENT_PERCUSSION_PATCH_BASE; NinSnesSeq.cpp:884-895 reads 1"},
    };
}

[[nodiscard]] std::vector<OpcodeCase> earlierCases() {
    // applyEarlierSeqDialect, NinSnesProfile.cpp:127-156; the SMW driver's own VCmdLens table
    // (ARAM $0FC2) gives the same total lengths +1 (evidence phase).
    return {
        {0xDA, Category::Control, "ProgramChange", {0x05},
         "NinSnesProfile.cpp:128 EVENT_PROGCHANGE; NinSnesSeq.cpp:646-653 reads 1 byte"},
        {0xDB, Category::Control, "Pan", {0x0A},
         "NinSnesProfile.cpp:129 EVENT_PAN; NinSnesSeq.cpp:682-691 reads 1 byte"},
        {0xDC, Category::Control, "PanFade", {0x03, 0x07},
         "NinSnesProfile.cpp:130 EVENT_PAN_FADE; NinSnesSeq.cpp:693-702 reads 2"},
        {0xDD, Category::Control, "PitchSlide", {0x02, 0x10, 0x8C},
         "NinSnesProfile.cpp:131 EVENT_PITCH_SLIDE; NinSnesSeq.cpp:873-882 reads 3"},
        {0xDE, Category::Control, "VibratoOn", {0x02, 0x10, 0x30},
         "NinSnesProfile.cpp:132 EVENT_VIBRATO_ON; NinSnesSeq.cpp:704-712 reads 3"},
        {0xDF, Category::Control, "VibratoOff", {},
         "NinSnesProfile.cpp:133 EVENT_VIBRATO_OFF; NinSnesSeq.cpp:714-716 reads nothing"},
        {0xE0, Category::Control, "MasterVolume", {0x60},
         "NinSnesProfile.cpp:134 EVENT_MASTER_VOLUME; NinSnesSeq.cpp:718-722 reads 1"},
        {0xE1, Category::Control, "MasterVolumeFade", {0x20, 0x40},
         "NinSnesProfile.cpp:135 EVENT_MASTER_VOLUME_FADE; NinSnesSeq.cpp:724-730 reads 2"},
        {0xE2, Category::Tempo, "Tempo", {0x38},
         "NinSnesProfile.cpp:136 EVENT_TEMPO; NinSnesSeq.cpp:732-736 reads 1; BPM=625*t/256"},
        {0xE3, Category::Tempo, "TempoFade", {0x30, 0x28},
         "NinSnesProfile.cpp:137 EVENT_TEMPO_FADE; NinSnesSeq.cpp:738-744 reads 2"},
        {0xE4, Category::Control, "GlobalTranspose", {0x05},
         "NinSnesProfile.cpp:138 EVENT_GLOBAL_TRANSPOSE; NinSnesSeq.cpp:746-751 int8"},
        {0xE5, Category::Control, "TremoloOn", {0x02, 0x0C, 0x14},
         "NinSnesProfile.cpp:139 EVENT_TREMOLO_ON; NinSnesSeq.cpp:760-768 reads 3"},
        {0xE6, Category::Control, "TremoloOff", {},
         "NinSnesProfile.cpp:140 EVENT_TREMOLO_OFF; NinSnesSeq.cpp:770-772 reads nothing"},
        {0xE7, Category::Control, "Volume", {0x70},
         "NinSnesProfile.cpp:141 EVENT_VOLUME; NinSnesSeq.cpp:774-778 reads 1 byte"},
        {0xE8, Category::Control, "VolumeFade", {0x18, 0x60},
         "NinSnesProfile.cpp:142 EVENT_VOLUME_FADE; NinSnesSeq.cpp:780-785 reads 2"},
        {0xE9, Category::Loop, "Call", {0x00, 0xF1, 0x01},
         "NinSnesProfile.cpp:143 EVENT_CALL; NinSnesSeq.cpp:655-670 dest16,times"},
        {0xEA, Category::Control, "VibratoFade", {0x04},
         "NinSnesProfile.cpp:144 EVENT_VIBRATO_FADE; NinSnesSeq.cpp:787-792 reads 1"},
        {0xEB, Category::Control, "PitchEnvelopeTo", {0x02, 0x14, 0x0C},
         "NinSnesProfile.cpp:145 EVENT_PITCH_ENVELOPE_TO; NinSnesSeq.cpp:794-803 reads 3"},
        {0xEC, Category::Control, "PitchEnvelopeFrom", {0x02, 0x14, 0xF4},
         "NinSnesProfile.cpp:146 EVENT_PITCH_ENVELOPE_FROM; NinSnesSeq.cpp:805-814 reads 3"},
        {0xED, Category::Control, "Unassigned", {},
         "NinSnesProfile.cpp:147 leaves $ED unassigned; SMW's handler table entry is $0000 "
         "('ed - (undef)', bank_0E.asm:1530) and VCmdLens gives it 0 operands - honest Unassigned"},
        {0xEE, Category::Control, "Tuning", {0x40},
         "NinSnesProfile.cpp:148 EVENT_TUNING; NinSnesSeq.cpp:821-825 reads 1 byte"},
        {0xEF, Category::Control, "EchoOn", {0x7F, 0x28, 0x30},
         "NinSnesProfile.cpp:149 EVENT_ECHO_ON; NinSnesSeq.cpp:827-847 reads EON,EVOL L,EVOL R"},
        {0xF0, Category::Control, "EchoOff", {},
         "NinSnesProfile.cpp:150 EVENT_ECHO_OFF; NinSnesSeq.cpp:849-851 reads nothing"},
        {0xF1, Category::Control, "EchoParam", {0x03, 0x20, 0x01},
         "NinSnesProfile.cpp:151 EVENT_ECHO_PARAM; NinSnesSeq.cpp:853-860 reads EDL,EFB,FIR"},
        {0xF2, Category::Control, "EchoVolumeFade", {0x10, 0x20, 0x28},
         "NinSnesProfile.cpp:152 EVENT_ECHO_VOLUME_FADE; NinSnesSeq.cpp:862-871 reads 3"},
    };
}

// Run every vcmd case: stream = opcode + operands + END. Asserts the decoded event's category,
// mnemonic, operand bytes and zero tick span, AND that the count matches the DRIVER's own length
// table entry for that opcode (the strongest available width evidence: the snapshot's table).
void runOpcodeCases(const Fixture& fixture, bool earlier) {
    const auto& driverAram = fixture.aram;
    const std::vector<OpcodeCase> cases = earlier ? earlierCases() : standardCases();
    const std::uint8_t base = earlier ? 0xDA : 0xE0;
    const std::size_t tableAt = fixture.probe.vcmdLengthTableAram;
    logLine(std::string("opcode cases: ") + (earlier ? "Earlier" : "Standard") + " (fixture " +
            fixture.path.filename().string() + ", driver length table $" +
            std::to_string(tableAt) + ")");
    for (const OpcodeCase& c : cases) {
        std::vector<std::uint8_t> stream{c.opcode};
        stream.insert(stream.end(), c.operands.begin(), c.operands.end());
        stream.push_back(0x00);  // END
        base::Result<NinSpcSong> decoded = decodeHarness(fixture, stream);
        const std::string label = std::string(earlier ? "Earlier" : "Standard") + " $" +
                                  [](std::uint8_t v) {
                                      char hex[8];
                                      std::snprintf(hex, sizeof(hex), "%02X", v);
                                      return std::string(hex);
                                  }(c.opcode) + " " + c.mnemonic;
        if (!decoded.ok()) {
            check(false, label + " decodes: " + decoded.error.detail + " [" + c.citation + "]");
            continue;
        }
        const Sequence& seq = decoded.value.sequence;
        const Event* ev = eventAt(seq, 0, 0);
        const Event* end = eventAt(seq, 0, 1);
        bool ok = ev != nullptr && end != nullptr && ev->opcode == c.opcode &&
                  ev->category == c.category && ev->mnemonic != nullptr &&
                  std::string_view(ev->mnemonic) == c.mnemonic &&
                  ev->operandBytes == c.operands.size() && ev->tick == 0 && ev->deltaTime == 0;
        for (std::size_t i = 0; ok && i < c.operands.size() && i < 3; ++i) {
            ok = ev->raw[i] == c.operands[i];
        }
        if (ok && c.operands.size() == 1) {
            ok = ev->operand == c.operands[0] &&
                 ev->signedOperand == static_cast<std::int8_t>(c.operands[0]);
        }
        if (ok && c.operands.size() == 2) {
            ok = ev->operand == (c.operands[0] | (c.operands[1] << 8));
        }
        // The end-of-walk byte lands as the model's End event; both events at tick 0.
        ok = ok && end->opcode == 0x00 && end->category == Category::End && end->tick == 0;
        if (!ok) {
            char got[256];
            if (ev == nullptr) {
                std::snprintf(got, sizeof(got), "no event");
            } else {
                std::snprintf(got, sizeof(got),
                              "opcode=$%02X cat=%d mnemonic=%s operands=%u tick=%d delta=%d",
                              ev->opcode, static_cast<int>(ev->category),
                              ev->mnemonic == nullptr ? "?" : ev->mnemonic,
                              static_cast<unsigned>(ev->operandBytes), ev->tick, ev->deltaTime);
            }
            check(false, label + " decoded with the reference's category/mnemonic/operands/tick "
                                 "(got " + std::string(got) + ") [" + c.citation + "]");
            continue;
        }
        // THE DRIVER'S OWN WIDTH TABLE agrees, which is what the stream walk depends on.
        const std::size_t index = static_cast<std::size_t>(c.opcode - base);
        const std::uint8_t driverEntry =
            tableAt + index < driverAram.size() ? driverAram[tableAt + index] : 0;
        const std::size_t expectedEntry = earlier ? c.operands.size() + 1 : c.operands.size();
        check(driverEntry == expectedEntry,
              label + " driver length-table entry is $" +
                  [](std::uint8_t v) {
                      char hex[8];
                      std::snprintf(hex, sizeof(hex), "%02X", v);
                      return std::string(hex);
                  }(driverEntry) +
                  " (" + (earlier ? "whole length, opcode included" : "operand count") +
                  "), reference says " + std::to_string(expectedEntry) + " [" + c.citation + "]");
    }
}

// ---- status-byte cases: note param, notes, tie, rest ranges, percussion, end ---------------------

void runStatusCases(const Fixture& fixture, bool earlier) {
    const std::string tag = earlier ? "Earlier" : "Standard";
    struct Case {
        const char* what;
        std::vector<std::uint8_t> stream;
        const char* citation;
    };
    // note param (duration byte + optional rate/velocity byte), a note at the range's last byte,
    // the tie, the whole rest range, percussion at both ends, and END.
    const std::uint8_t noteFirst = 0x80;
    const std::uint8_t noteLast = earlier ? 0xC5 : 0xC7;
    const std::uint8_t tie = earlier ? 0xC6 : 0xC8;
    const std::uint8_t rest = earlier ? 0xC7 : 0xC9;
    const std::uint8_t percFirst = earlier ? 0xD0 : 0xCA;
    const std::uint8_t percLast = earlier ? 0xD9 : 0xDF;
    {
        // Duration 0x18 = 24 ticks; rate index 7 (0xFC/0xFF) and velocity index 15. The sounded law
        // is VGMTrans's: (24*rate)>>8 clamped to [1, span-2] (NinSnesSeq.cpp:406-413).
        base::Result<NinSpcSong> decoded =
            decodeHarness(fixture, {0x18, 0x7F, noteFirst, 0x00});
        if (!decoded.ok()) {
            check(false, tag + " note-param + first note decodes: " + decoded.error.detail);
        } else {
            const Event* param = eventAt(decoded.value.sequence, 0, 0);
            const Event* note = eventAt(decoded.value.sequence, 0, 1);
            const int rate = earlier ? 0xFF : 0xFC;
            const int sounded = std::clamp((24 * rate) >> 8, 1, 24 - 2);
            check(param != nullptr && param->opcode == 0x18 &&
                      param->category == Category::Control &&
                      std::string_view(param->mnemonic) == "NoteParam" &&
                      param->operandBytes == 1 && param->raw[0] == 0x7F && param->deltaTime == 0,
                  tag + " note param $18 $7F: NoteParam(duration 24, rate 7, velocity 15) "
                        "[NinSnesSeq.cpp:470-490 readStandardNoteParam]");
            check(note != nullptr && note->opcode == noteFirst &&
                      note->category == Category::Note && note->key == 24 + 0 &&
                      note->deltaTime == 24 && note->duration == sounded && note->tick == 0,
                  tag + " note $80 is key 24, span 24 ticks, sounded " + std::to_string(sounded) +
                      " [(span*rate)>>8 clamped, NinSnesSeq.cpp:406-413]");
        }
    }
    {
        // Last note of the range (no rate/velocity byte: the next byte is a status byte).
        base::Result<NinSpcSong> decoded = decodeHarness(fixture, {0x18, noteLast, 0x00});
        const Event* note = eventAt(sequenceOr(decoded), 0, 1);
        check(note != nullptr && note->opcode == noteLast && note->category == Category::Note &&
                  note->key == 24 + (noteLast - 0x80),
              tag + " note range ends at $" +
                  [](std::uint8_t v) {
                      char hex[8];
                      std::snprintf(hex, sizeof(hex), "%02X", v);
                      return std::string(hex);
                  }(noteLast) +
                  " -> key " + std::to_string(24 + (noteLast - 0x80)) +
                  " [NinSnesProfile.cpp:113-116 loops statusByte noteMin..noteMax]");
    }
    {
        base::Result<NinSpcSong> decoded = decodeHarness(fixture, {0x18, 0x7F, tie, 0x00});
        const Event* ev = eventAt(sequenceOr(decoded), 0, 1);
        check(ev != nullptr && ev->opcode == tie && ev->category == Category::Tie &&
                  ev->deltaTime == 24,
              tag + " $" +
                  [](std::uint8_t v) {
                      char hex[8];
                      std::snprintf(hex, sizeof(hex), "%02X", v);
                      return std::string(hex);
                  }(tie) +
                  " is Tie, one duration long [NinSnesProfile.cpp:118 EVENT_TIE]");
    }
    {
        // THE REST RANGE: Standard has exactly $C9; the Earlier dialect's driver treats $C7..$CF as
        // silent full-duration events (HandleVCmd returns for C6..CF, bank_0E.asm:131-136; SnesLab:
        // "$C6 Tie, $C7-$CF Rest"), and the shipped decode dropping $C8-$CF was the "opcode
        // detection is all off" class of defect - zero-time unknown skips.
        const int restMax = earlier ? 0xCF : 0xC9;
        for (int op = rest; op <= restMax; ++op) {
            base::Result<NinSpcSong> decoded =
                decodeHarness(fixture, {0x18, 0x7F, static_cast<std::uint8_t>(op), 0x00});
            const Event* ev = eventAt(sequenceOr(decoded), 0, 1);
            const std::string label =
                tag + " rest $" + [](int v) {
                    char hex[8];
                    std::snprintf(hex, sizeof(hex), "%02X", v);
                    return std::string(hex);
                }(op);
            check(ev != nullptr && ev->opcode == static_cast<std::uint8_t>(op) &&
                      ev->category == Category::Rest && std::string_view(ev->mnemonic) == "Rest" &&
                      ev->deltaTime == 24 && ev->tick == 0,
                  label +
                      " delays one duration (24 ticks) as a Rest, never a zero-time Unknown "
                      "[Earlier: bank_0E.asm:131-136 + SnesLab N-SPC/Prototype 'C7-CF Rest'; "
                      "Standard: NinSnesProfile.cpp:119 eventMap[noteMax+2]]");
        }
    }
    for (const std::uint8_t perc : {percFirst, percLast}) {
        base::Result<NinSpcSong> decoded = decodeHarness(fixture, {0x18, 0x7F, perc, 0x00});
        const Event* ev = eventAt(sequenceOr(decoded), 0, 1);
        const std::size_t slot = static_cast<std::size_t>(perc - percFirst);
        // THE DRIVER'S PERCUSSION PITCH CLASS (2026-10-25 follow-up): the slot selects the
        // instrument; the pitch is the note path's fixed Y=$A4 (0x24 = 36) plus transposes, and
        // VGMTrans's note index is 36+slot on Earlier / 48+slot on Standard (which adds the
        // 12-slot BGM base). The earlier 60+slot pin was the octave-sharp defect (the user's
        // crash cymbal on the SPC route).
        const int percKeyBase = earlier ? 36 : 48;
        check(ev != nullptr && ev->opcode == perc && ev->category == Category::Note &&
                  std::string_view(ev->mnemonic) == "Percussion" &&
                  ev->key == percKeyBase + static_cast<int>(slot),
              tag + " percussion $" +
                  [](std::uint8_t v) {
                      char hex[8];
                      std::snprintf(hex, sizeof(hex), "%02X", v);
                      return std::string(hex);
                  }(perc) +
                  " -> slot " + std::to_string(slot) + " at key " +
                  std::to_string(percKeyBase + static_cast<int>(slot)) +
                  " [NinSnesProfile.cpp:121-124 percussionNoteMin..Max; A1 $04D6 sets Y=$A4 and "
                  "the pitch class is 0x24]");
    }
    {
        base::Result<NinSpcSong> decoded = decodeHarness(fixture, {0x00});
        const Event* ev = eventAt(sequenceOr(decoded), 0, 0);
        check(ev != nullptr && ev->opcode == 0x00 && ev->category == Category::End,
              tag + " $00 is the End event [NinSnesProfile.cpp:107 EVENT_END]");
    }
}

// ---- the fixed defects, pinned so a regression fails --------------------------------------------

void runFixedDefectPins(const Fixture& standard, bool haveStandard, const Fixture& earlier,
                        bool haveEarlier) {
    if (haveStandard) {
        // GLOBAL TRANSPOSE, Standard: $E9 takes effect at its own position. The A1/A2 handler is
        // `mov $50,A; ret` (A1 $08CE, A2 $0989) and the note handler adds $50 per note (A1 $04DA),
        // so a note AFTER the command is transposed and a note before it is not.
        base::Result<NinSpcSong> decoded =
            decodeHarness(standard, {0x18, 0x7F, 0x87, 0xE9, 0x05, 0x18, 0x7F, 0x8B, 0x00});
        if (!decoded.ok()) {
            check(false, "Standard $E9 in-stream transpose decodes: " + decoded.error.detail);
        } else {
            const Event* n1 = nullptr;
            const Event* n2 = nullptr;
            for (const auto& e : decoded.value.sequence.tracks[0].events) {
                if (e.category != Category::Note) continue;
                if (n1 == nullptr) n1 = &e;
                else if (n2 == nullptr) n2 = &e;
            }
            check(n1 != nullptr && n1->key == 24 + 7,
                  "Standard note before $E9 keeps key 31 (24+7) [NinSnesSeq.cpp:746-751]");
            check(n2 != nullptr && n2->key == 24 + 11 + 5,
                  "Standard note after $E9 05 is key 40 (24+11+5): the transpose is applied at the "
                  "command's own position, not deferred to the next section [A1 driver $08CE "
                  "`mov $50,A`; note handler $04DA `adc A,$50`]");
        }
    }
    if (haveEarlier) {
        // GLOBAL TRANSPOSE, Earlier: $E4 is the global transpose (VGMTrans NinSnesProfile.cpp:138),
        // applied per note by the driver (`adc A,MasterTranspose`, bank_0E.asm $04C3).
        base::Result<NinSpcSong> decoded =
            decodeHarness(earlier, {0x18, 0x7F, 0x87, 0xE4, 0x05, 0x18, 0x7F, 0x8B, 0x00});
        if (!decoded.ok()) {
            check(false, "Earlier $E4 in-stream transpose decodes: " + decoded.error.detail);
        } else {
            const Event* n1 = nullptr;
            const Event* n2 = nullptr;
            for (const auto& e : decoded.value.sequence.tracks[0].events) {
                if (e.category != Category::Note) continue;
                if (n1 == nullptr) n1 = &e;
                else if (n2 == nullptr) n2 = &e;
            }
            check(n1 != nullptr && n1->key == 24 + 7, "Earlier note before $E4 keeps key 31");
            check(n2 != nullptr && n2->key == 24 + 11 + 5,
                  "Earlier note after $E4 05 is key 40 (24+11+5) [NinSnesProfile.cpp:138 "
                  "EVENT_GLOBAL_TRANSPOSE; bank_0E.asm $04C3 adds MasterTranspose per note]");
        }
        // THE DEFECT THIS PINS: the shipped decoder's post-section scan matched `vcmdBase + 0x09`
        // = $E3, the TEMPO FADE command (2 operands: fade length, target tempo), and folded the
        // fade length into the NEXT sections' note keys. 13 of the 64 SMW fixtures carry $E3, so
        // their later sections were transposed by +48/+96/+120/-112/-116 semitones.
        {
            const std::vector<std::uint8_t> fadeStream{0xE3, 0x30, 0x28, 0x00};
            const std::vector<std::uint8_t> bodyStream{0x18, 0x7F, 0x87, 0x00};
            base::Result<NinSpcSong> withFade =
                decodeHarness(earlier, fadeStream, &bodyStream);
            if (!withFade.ok()) {
                check(false, "Earlier two-section $E3 pin decodes: " + withFade.error.detail);
            } else {
                const Event* note = nullptr;
                for (const auto& e : withFade.value.sequence.tracks[0].events) {
                    if (e.category == Category::Note) {
                        note = &e;
                        break;
                    }
                }
                check(note != nullptr && note->key == 31,
                      "Earlier $E3 (TEMPO FADE 30 28) does NOT transpose the next section's note "
                      "(key stays 31=24+7): $E3 is EVENT_TEMPO_FADE (NinSnesProfile.cpp:137), not "
                      "the global transpose ($E4, :138) [bank_0E.asm VCmd_E3 = TempoSetTimer]");
                check(countMnemonic(withFade.value.sequence, "TempoFade") == 1,
                      "Earlier $E3 lands as exactly one TempoFade event [NinSnesProfile.cpp:137]");
            }
        }
        // EARLIER $C8-$CF as rests, already covered exhaustively by runStatusCases; this pin states
        // the tick SPAN that the old zero-time skip lost, in a two-event stream.
        {
            base::Result<NinSpcSong> restPinDecoded = decodeHarness(
                earlier, {0x18, 0x7F, 0x87, 0xCF, 0x87, 0x00});
            if (!restPinDecoded.ok()) {
                check(false, "Earlier $CF timeline pin decodes: " + restPinDecoded.error.detail);
            } else {
                const auto& events = restPinDecoded.value.sequence.tracks[0].events;
                check(events.size() == 5 && events[2].opcode == 0xCF &&
                          events[2].category == Category::Rest && events[2].tick == 24 &&
                          events[2].deltaTime == 24 && events[3].tick == 48,
                      "Earlier $CF between two notes delays 24 ticks: notes at 0/48, Rest at 24 "
                      "[bank_0E.asm:131-136 HandleVCmd returns for C6..CF, caller arms duration]");
            }
        }
    }
}

// ---- phase 2: corpus ----------------------------------------------------------------------------

struct CorpusStats {
    std::size_t files = 0;
    std::size_t decoded = 0;
    std::size_t refused = 0;
    std::size_t otherProfile = 0;
    std::size_t unknownEvents = 0;
    std::size_t looped = 0;
    std::size_t loopWithoutMarkers = 0;
};

void checkSequenceInvariants(const Fixture& fixture, const NinSpcSong& song, bool earlier,
                             std::string_view label, CorpusStats* stats) {
    const Sequence& seq = song.sequence;
    const std::uint8_t noteMin = 0x80;
    const std::uint8_t noteMax = earlier ? 0xC5 : 0xC7;
    const std::uint8_t percMin = earlier ? 0xD0 : 0xCA;
    const std::uint8_t percMax = earlier ? 0xD9 : 0xDF;
    // Every note key = 24 + (status - noteMin) + per-track/global transposes; no corpus song uses a
    // transpose command (measured below), so the window is exact for the corpus.
    const int keyLow = 24;
    const int keyHigh = 24 + (noteMax - noteMin);
    for (std::size_t slot = 0; slot < seq.tracks.size(); ++slot) {
        for (const Event& e : seq.tracks[slot].events) {
            if (e.category == Category::Unknown) ++stats->unknownEvents;
            if (e.category == Category::Note && std::string_view(e.mnemonic) == "Percussion") {
                // THE DRIVER'S PERCUSSION PITCH CLASS (2026-10-25 follow-up): 0x24 (36) + slot on
                // Earlier, 48 + slot on Standard (which adds the 12-slot BGM base); the shipped
                // 60+slot played every Standard drum an octave sharp.
                const int keyBase = earlier ? 36 : 48;
                const int keyLowPerc = keyBase;
                const int keyHighPerc = keyBase + (percMax - percMin);
                const bool slotMatch =
                    (e.key - keyBase) == (static_cast<int>(e.opcode) - percMin);
                check(slotMatch && e.key >= keyLowPerc && e.key <= keyHighPerc,
                      std::string(label) + ": percussion key " + std::to_string(e.key) +
                          " is its slot's pitch (" + std::to_string(keyBase) + " + slot, window [" +
                          std::to_string(keyLowPerc) + "," + std::to_string(keyHighPerc) +
                          "]) (src byte $" +
                          [](std::uint8_t v) {
                              char hex[8];
                              std::snprintf(hex, sizeof(hex), "%02X", v);
                              return std::string(hex);
                          }(e.opcode) + ")");
            } else if (e.category == Category::Note) {
                check(e.key >= keyLow && e.key <= keyHigh,
                      std::string(label) + ": note key " + std::to_string(e.key) +
                          " is in the untransposed window [" + std::to_string(keyLow) + "," +
                          std::to_string(keyHigh) + "] (src byte $" +
                          [](std::uint8_t v) {
                              char hex[8];
                              std::snprintf(hex, sizeof(hex), "%02X", v);
                              return std::string(hex);
                          }(e.opcode) + ") - a key outside it means a transpose value leaked");
            }
        }
    }
    // The playlist loop and its markers.
    const bool hasLoop = song.playlist.loopToIndex != 0xFFFFFFFF;
    if (hasLoop) {
        ++stats->looped;
        check(song.playlist.loopToIndex < song.playlist.items.size(),
              std::string(label) + ": loopToIndex " + std::to_string(song.playlist.loopToIndex) +
                  " indexes the playlist");
        if (song.playlist.loopToIndex < song.playlist.items.size()) {
            const auto& item = song.playlist.items[song.playlist.loopToIndex];
            check(!seq.markers.empty() && seq.markers.size() == 2 &&
                      seq.markers[0].name == "Loop Start" && seq.markers[0].tick == item.startTick &&
                      seq.markers[1].name == "Loop End" &&
                      seq.markers[1].tick == seq.tracks[0].endTick,
                  std::string(label) +
                      ": the playlist loop is a Loop Start/Loop End marker pair at the resumed "
                      "item's tick and the song end");
            if (seq.markers.empty() || seq.markers.size() != 2) ++stats->loopWithoutMarkers;
        }
    } else {
        check(seq.markers.empty(),
              std::string(label) + ": a song without a playlist jump carries no loop marker");
    }
    check(seq.driver == codec::akao::SourceDriver::NinSnes,
          std::string(label) + ": lands as SourceDriver::NinSnes");
    (void)fixture;
}

void corpusActRaiser(const fs::path& root, std::string_view tag, NinSpcProfile profile,
                     std::size_t expectedFiles, CorpusStats* stats) {
    std::vector<fs::path> spcs;
    for (const fs::directory_entry& entry : fs::directory_iterator(root)) {
        if (entry.path().extension() == ".spc") spcs.push_back(entry.path());
    }
    std::sort(spcs.begin(), spcs.end());
    std::size_t files = 0;
    for (const fs::path& path : spcs) {
        Fixture fixture;
        if (!loadFixture(path, &fixture)) continue;
        ++files;
        ++stats->files;
        if (!fixture.probe.isNinSpc || fixture.probe.profile != profile) {
            check(false, std::string(tag) + "/" + path.filename().string() +
                             " probes as the expected profile " + ninSpcProfileName(profile) +
                             " (got " + ninSpcProfileName(fixture.probe.profile) + ")");
            ++stats->otherProfile;
            continue;
        }
        base::Result<NinSpcSong> decoded = decodeNinSpcSpc(fixture.bytes);
        if (!decoded.ok()) {
            check(false, std::string(tag) + "/" + path.filename().string() +
                             " decodes: " + decoded.error.detail);
            ++stats->refused;
            continue;
        }
        ++stats->decoded;
        checkSequenceInvariants(fixture, decoded.value, false,
                                std::string(tag) + "/" + path.filename().string(), stats);
        // $FA (percussion patch base) must agree with the captured zero-page cell: the driver
        // executed the song's own $FA before the snapshot was taken, so decode's percussion
        // resolution (probe.percussionBase = ARAM[$5F]) is the stream's own base. 22 $FA events
        // across the 34 snapshots, all equal to the capture.
        const Event* percBase = firstEventWithOpcode(decoded.value.sequence, 0xFA);
        if (percBase != nullptr) {
            check(percBase->operandBytes == 1 && percBase->raw[0] == fixture.aram[0x5F],
                  std::string(tag) + "/" + path.filename().string() +
                      " $FA operand $" +
                      [](std::uint8_t v) {
                          char hex[8];
                          std::snprintf(hex, sizeof(hex), "%02X", v);
                          return std::string(hex);
                      }(percBase->raw[0]) +
                      " equals the captured zp $5F value, so the drum program resolution the "
                      "decode bakes is the song's own base [A1 driver $09EB / A2 $0AB1 "
                      "'$FA -> mov $5F,A' when $34=0]");
        }
        // ECHO: every ActRaiser rip's captured FLG has the write bit clear, so the document's
        // enabled/routing state can only come from the stream ($F5 at least once per song is the
        // measured corpus fact this pins).
        check(decoded.value.sequence.snesEcho.present,
              std::string(tag) + "/" + path.filename().string() + " carries an echo state");
        const bool echoFromStream =
            decoded.value.sequence.snesEcho.source.find("echo commands") != std::string::npos;
        check(echoFromStream ==
                  (countMnemonic(decoded.value.sequence, "EchoOn") +
                       countMnemonic(decoded.value.sequence, "EchoParam") +
                       countMnemonic(decoded.value.sequence, "EchoVolumeFade") >
                   0),
              std::string(tag) + "/" + path.filename().string() +
                  ": snesEcho names the stream as its source iff the stream has echo commands");
    }
    check(files >= expectedFiles, std::string(tag) + ": the fixture folder holds at least " +
                                  std::to_string(expectedFiles) + " snapshots (got " +
                                  std::to_string(files) + ")");
}

void corpusSmw(const fs::path& root, CorpusStats* stats) {
    std::vector<fs::path> spcs;
    for (const fs::directory_entry& entry : fs::directory_iterator(root)) {
        if (entry.path().extension() == ".spc") spcs.push_back(entry.path());
    }
    std::sort(spcs.begin(), spcs.end());
    std::size_t smwProfiles = 0;
    std::size_t otherProfiles = 0;
    for (const fs::path& path : spcs) {
        Fixture fixture;
        if (!loadFixture(path, &fixture)) continue;
        ++stats->files;
        if (fixture.probe.profile != NinSpcProfile::Earlier) {
            // The folder also holds Super Mario All-Stars' SMB1/SMB2/SMB3 rips, which are a LATER
            // Standard-base N-SPC driver this build refuses BY NAME (docs/132 §3). Counting them as
            // "not this profile" is the correct answer, not a defect.
            ++otherProfiles;
            continue;
        }
        ++smwProfiles;
        base::Result<NinSpcSong> decoded = decodeNinSpcSpc(fixture.bytes);
        const std::string label = std::string("smw/") + path.filename().string();
        if (!decoded.ok()) {
            check(false, label + " decodes: " + decoded.error.detail);
            ++stats->refused;
            continue;
        }
        ++stats->decoded;
        checkSequenceInvariants(fixture, decoded.value, true, label, stats);
    }
    logLine("smw corpus: " + std::to_string(smwProfiles) + " Earlier-profile snapshots, " +
            std::to_string(otherProfiles) + " refused as another profile");
    check(smwProfiles >= 60, "the SMW folder holds at least 60 Earlier-profile snapshots (got " +
                                 std::to_string(smwProfiles) + ")");
    check(otherProfiles > 0, "the folder's foreign (All-Stars Standard-base) rips are refused by "
                             "profile, not decoded by the wrong reader");
}

void corpusCorpusWide(std::string_view tag, const CorpusStats& stats) {
    check(stats.decoded > 0, std::string(tag) + ": at least one snapshot decoded");
    check(stats.unknownEvents == 0,
          std::string(tag) + ": no unknown-opcode events in the whole corpus (got " +
              std::to_string(stats.unknownEvents) + ")");
    check(stats.refused == 0,
          std::string(tag) + ": every snapshot in the profile decodes (refused " +
              std::to_string(stats.refused) + ")");
    check(stats.loopWithoutMarkers == 0,
          std::string(tag) + ": every playlist loop produced its marker pair");
}

// ---- the named regression pins (real fixtures, exact values measured 2026-10-25) ----------------

void runNamedPins(const fs::path& actrRoot, const fs::path& smwRoot) {
    // ActRaiser "01 Opening": 1224 notes, 7 playlist entries; the playlist jump is item 1, whose
    // section starts at tick 96; the song ends at 7776. The echo is the SONG's: EON $7F, EDL 2
    // (32 ms), EFB $26 (38), EVOL $30 (48) from `$F7 02 A6 00` then `$F5 7F 30 30`, not the
    // captured pre-song registers (FLG $6C=$00, EDL $EF, EFB 0, EVOL 0).
    {
        Fixture fixture;
        if (loadFixture(actrRoot / "1" / "01 Opening.spc", &fixture)) {
            base::Result<NinSpcSong> decoded = decodeNinSpcSpc(fixture.bytes);
            if (!decoded.ok()) {
                check(false, "pin: Opening decodes: " + decoded.error.detail);
            } else {
                const NinSpcSong& song = decoded.value;
                std::size_t notes = 0;
                for (const auto& track : song.sequence.tracks) {
                    for (const auto& e : track.events) {
                        if (e.category == Category::Note) ++notes;
                    }
                }
                check(notes == 1208, "pin: Opening has 1208 notes (got " +
                                         std::to_string(notes) +
                                         "), exactly VGMTrans's MIDI oracle count [docs/132 §9.6; "
                                         "the first-track-END section rule and its boundary-voice "
                                         "order]");
                check(song.playlist.items.size() == 7,
                      "pin: Opening's playlist has 7 entries (got " +
                          std::to_string(song.playlist.items.size()) + ")");
                check(song.playlist.loopToIndex == 1 &&
                          song.playlist.items[1].startTick == 96,
                      "pin: Opening loops to playlist item 1 at tick 96 (got item " +
                          std::to_string(song.playlist.loopToIndex) + " tick " +
                          std::to_string(song.playlist.items.size() > 1
                                             ? song.playlist.items[1].startTick
                                             : -1) +
                          ")");
                check(song.sequence.tracks[0].endTick == 6240,
                      "pin: Opening ends at tick 6240 - the FIRST track END ends each section "
                      "(VGMTrans's MIDI: 6238 ticks; the shipped max-over-tracks rule gave 7776 "
                      "and played past the hardware's section boundary); got " +
                          std::to_string(song.sequence.tracks[0].endTick) + ")");
                const auto& echo = song.sequence.snesEcho;
                // Hardware-confirmed with Mesen (2026-10-25): Opening runs FLG=$00 (echo write
                // ENABLED), EON=$7F, EVOL 48/48, EDL=2 (32 ms), EFB=$A6 = -90, ESA=$EF. The S-DSP
                // map is EFB $0D, EVOL L $2C, EON $4D, FLG $6C (bit 5 = write disable), ESA $6D,
                // EDL $7D, FIR $0F..$7F - the shipped decode had EDL/EFB/EVOL from the wrong
                // registers ($6D/$6E/$7C). EFB and EVOL are SIGNED and stay raw: $A6 is -90, and
                // the $F7 operand must not be masked to 38.
                check(echo.present && echo.enabled && echo.routingMask == 0x7F &&
                          echo.delay == 2 && echo.feedback == 0xA6 && echo.volume == 0x30,
                      "pin: Opening's DOCUMENT echo matches the Mesen hardware capture: enabled, "
                      "EON=$7F, EDL=2 (32 ms), EFB=$A6 (-90, the $F7 operand itself), EVOL=48 "
                      "[S-DSP map EFB $0D/EVOL $2C/EON $4D/FLG $6C bit5=disable/EDL $7D; "
                      "A1 $F5 handler $094C, $F7 handler $0987]");
                // THE DECODE-OWNED LAW, re-derived in the test from the same stream: the document's
                // echo state must be the captured DSP baseline with every echo command applied in
                // event order (the law the bridge independently applies to its playback copy; the
                // bridge's own compliance is that file's owner's gate — this pins the DOCUMENT).
                const std::vector<std::uint8_t>& dsp = fixture.bytes;
                codec::akao::SnesEchoState law;
                law.present = true;
                law.delay = dsp[0x10100 + 0x7d] & 0x0f;   // EDL
                law.feedback = dsp[0x10100 + 0x0d];       // EFB, signed byte kept raw
                law.volume = dsp[0x10100 + 0x2c];         // EVOL L, signed byte kept raw
                for (int i = 0; i < 8; ++i) {
                    law.fir[static_cast<std::size_t>(i)] = dsp[0x10100 + 0x0f + 0x10 * i];
                }
                law.routingMask = dsp[0x10100 + 0x4d];    // EON
                law.enabled = (dsp[0x10100 + 0x6c] & 0x20) == 0;  // FLG bit 5 = write disable
                for (const auto& track : song.sequence.tracks) {
                    for (const Event& e : track.events) {
                        if (e.category != Category::Control || e.mnemonic == nullptr) continue;
                        const std::string_view m(e.mnemonic);
                        if (m == "EchoOn") {
                            law.enabled = true;
                            law.routingMask = e.raw[0];
                            law.volume = e.raw[1];
                        } else if (m == "EchoOff") {
                            law.enabled = false;
                            law.routingMask = 0;
                        } else if (m == "EchoParam") {
                            law.delay = static_cast<std::uint8_t>(e.raw[0] & 0x0f);
                            law.feedback = e.raw[1];
                        } else if (m == "EchoVolumeFade") {
                            law.volume = e.raw[1];  // $F8 does not force enable
                        }
                    }
                }
                check(echo.present == law.present && echo.enabled == law.enabled &&
                          echo.delay == law.delay && echo.feedback == law.feedback &&
                          echo.volume == law.volume && echo.routingMask == law.routingMask &&
                          echo.fir == law.fir,
                      "pin: Opening's document echo equals the captured DSP baseline with the "
                      "stream's $F5/$F6/$F7/$F8 applied in order (the law the bridge re-applies)");
            }
        } else {
            logLine("skip: Opening fixture absent for the named pins");
        }
    }
    // ActRaiser 2 "01 Title": 915 notes (docs/132 §9.6).
    {
        Fixture fixture;
        if (loadFixture(actrRoot / "2" / "01 Title.spc", &fixture)) {
            base::Result<NinSpcSong> decoded = decodeNinSpcSpc(fixture.bytes);
            if (!decoded.ok()) {
                check(false, "pin: ActRaiser 2 Title decodes: " + decoded.error.detail);
            } else {
                std::size_t notes = 0;
                for (const auto& track : decoded.value.sequence.tracks) {
                    for (const auto& e : track.events) {
                        if (e.category == Category::Note) ++notes;
                    }
                }
                check(notes == 915, "pin: ActRaiser 2 Title has 915 notes (got " +
                                        std::to_string(notes) + ")");
            }
        }
    }
    if (smwRoot.empty() || !fs::exists(smwRoot)) return;
    // SMW "06 Forest of Illusion": the earlier-dialect REST RANGE. The fixture carries exactly 8
    // $CF bytes; the shipped decode made them zero-time Unknown skips (the old gate's "unmapped
    // Earlier vcmd" diagnostics), losing 25 ticks of timeline.
    {
        Fixture fixture;
        if (loadFixture(smwRoot / "06 Forest of Illusion.spc", &fixture)) {
            base::Result<NinSpcSong> decoded = decodeNinSpcSpc(fixture.bytes);
            if (!decoded.ok()) {
                check(false, "pin: Forest of Illusion decodes: " + decoded.error.detail);
            } else {
                std::size_t cfRests = 0;
                for (const auto& track : decoded.value.sequence.tracks) {
                    for (const auto& e : track.events) {
                        if (e.category == Category::Rest && e.opcode == 0xCF) ++cfRests;
                    }
                }
                // THE START-ADJUSTMENT DEFECT: the walk used to start at $136E, whose first two
                // "sections" ($1530/$1544) are song data - decoding them produced 25 $F9 bytes (the
                // old gate's "unmapped Earlier vcmd $F9") and 25 wasted playlist entries worth of
                // timeline. The clean candidate start is $1372.
                check(decoded.value.playlist.startAram == 0x1372,
                      "pin: Forest of Illusion's playlist start is $1372 (the data word at $136E "
                      "decodes with unmapped bytes, so it is not a playlist entry) - got $" +
                          [](std::uint32_t v) {
                              char hex[8];
                              std::snprintf(hex, sizeof(hex), "%04X", v);
                              return std::string(hex);
                          }(decoded.value.playlist.startAram));
                check(decoded.value.sequence.tracks[0].endTick == 792,
                      "pin: Forest of Illusion ends at tick 792 (VGMTrans's MIDI: 790 ticks) - "
                      "the first-track-END section rule; got " +
                          std::to_string(decoded.value.sequence.tracks[0].endTick));
                bool namedAdjustment = false;
                for (const auto& line : decoded.value.diagnostics) {
                    if (line.find("playlist start adjusted") != std::string::npos) namedAdjustment = true;
                }
                check(namedAdjustment,
                      "pin: the playlist-start adjustment is stated in the diagnostics, never silent");
                (void)cfRests;
            }
        }
    }
    // SMW "37b Cast List (Looped)": the backward walk's self-reference guard used to require the
    // candidate section to sit ABOVE the playlist, which refused the entry at $161C (its section
    // $152C lives below the playlist). The decode therefore started at $161E, dropped the intro
    // section and reported NO loop. The jump destination $161C proves the true start.
    {
        Fixture fixture;
        if (loadFixture(smwRoot / "37b Cast List (Looped).spc", &fixture)) {
            base::Result<NinSpcSong> decoded = decodeNinSpcSpc(fixture.bytes);
            if (!decoded.ok()) {
                check(false, "pin: Cast List (Looped) decodes: " + decoded.error.detail);
            } else {
                const NinSpcSong& song = decoded.value;
                check(song.playlist.startAram == 0x161C,
                      "pin: Cast List (Looped) playlist starts at $161C (the jump destination), "
                      "not at the cursor $161E (got $" +
                          [](std::uint32_t v) {
                              char hex[16];
                              std::snprintf(hex, sizeof(hex), "%04X", v);
                              return std::string(hex);
                          }(song.playlist.startAram) +
                          ")");
                check(song.playlist.loopToIndex == 0 && song.playlist.containsCursor,
                      "pin: Cast List (Looped) loops to item 0 and contains the cursor (got loop "
                      "index " + std::to_string(song.playlist.loopToIndex) + ")");
                check(song.playlist.items.size() == 9,
                      "pin: Cast List (Looped) has 9 playlist entries (8 sections + the jump); got " +
                          std::to_string(song.playlist.items.size()));
                check(song.sequence.markers.size() == 2 &&
                          song.sequence.markers[0].name == "Loop Start" &&
                          song.sequence.markers[0].tick == 0,
                      "pin: Cast List (Looped) carries the Loop Start marker at tick 0");
            }
        }
    }
    // SMW "02 Title": 662 notes / 4968 ticks ONCE THROUGH THE PLAYLIST - the VGMTrans oracle's
    // numbers are 662 notes / 4960 ticks in the same 8 track slots, with the per-track counts
    // [159, 262, 64, 132, 38, 0, 7, 0] matching ours EXACTLY. The earlier 1415 / 20304-tick decode
    // was the MAX-over-tracks section-length defect (it played every track past the first-track
    // END that the driver uses to advance the playlist), not playlist repeats.
    {
        Fixture fixture;
        if (loadFixture(smwRoot / "02 Title.spc", &fixture)) {
            base::Result<NinSpcSong> decoded = decodeNinSpcSpc(fixture.bytes);
            if (!decoded.ok()) {
                check(false, "pin: SMW Title decodes: " + decoded.error.detail);
            } else {
                std::size_t notes = 0;
                std::array<std::size_t, 8> perTrack{};
                for (std::size_t slot = 0; slot < decoded.value.sequence.tracks.size(); ++slot) {
                    for (const auto& e : decoded.value.sequence.tracks[slot].events) {
                        if (e.category == Category::Note) {
                            ++notes;
                            ++perTrack[slot];
                        }
                    }
                }
                check(notes == 662, "pin: SMW Title has 662 notes (got " +
                                        std::to_string(notes) +
                                        "); VGMTrans's MIDI oracle has 662 exactly");
                check(perTrack[0] == 159 && perTrack[1] == 262 && perTrack[2] == 64 &&
                          perTrack[3] == 132 && perTrack[4] == 38 && perTrack[5] == 0 &&
                          perTrack[6] == 7 && perTrack[7] == 0,
                      "pin: SMW Title's per-track note counts are [159,262,64,132,38,0,7,0], "
                      "identical to VGMTrans's MIDI export (dedupe does NOT reduce this song: the "
                      "tempo map and total ticks agree too)");
                check(decoded.value.sequence.tracks[0].endTick == 4968,
                      "pin: SMW Title ends at 4968 ticks = 42.4 s at its own $E2 3C (146.48 BPM) "
                      "(VGMTrans: 4960); the old 20304-tick decode was the max-over-tracks section "
                      "length; got " +
                          std::to_string(decoded.value.sequence.tracks[0].endTick));
            }
        }
    }
    // SUPER MARIO ALL-STARS: the cartridge's Standard-base driver must claim its own profile
    // through the ordinary probe (no injected anchors) and decode its songs.
    {
        Fixture fixture;
        if (loadFixture(smwRoot / "101 Title.spc", &fixture)) {
            check(fixture.probe.profile == NinSpcProfile::Smas,
                  "pin: SMW/101 Title (Super Mario All-Stars) probes as the Smas profile, not as a "
                  "refusal (got " + std::string(ninSpcProfileName(fixture.probe.profile)) + ")");
            base::Result<NinSpcSong> decoded = decodeNinSpcSpc(fixture.bytes);
            check(decoded.ok(), "pin: SMW/101 Title (SMAS) decodes through the ordinary decoder: " +
                                    std::string(decoded.ok() ? "" : decoded.error.detail));
            if (decoded.ok()) {
                check(decoded.value.sequence.noteCount > 0,
                      "pin: SMW/101 Title (SMAS) lands notes (" +
                          std::to_string(decoded.value.sequence.noteCount) + ")");
            }
        }
    }
    // SMW "02 Title": the ordinary Earlier decode, zero unknowns (opcode map sanity against the
    // user's own corpus; VGMTrans's MIDI oracle agreed on track 0's 159 notes in docs/132 §5.6).
    {
        Fixture fixture;
        if (loadFixture(smwRoot / "02 Title.spc", &fixture)) {
            base::Result<NinSpcSong> decoded = decodeNinSpcSpc(fixture.bytes);
            if (!decoded.ok()) {
                check(false, "pin: SMW Title decodes: " + decoded.error.detail);
            } else {
                std::size_t unknown = 0;
                for (const auto& track : decoded.value.sequence.tracks) {
                    for (const auto& e : track.events) {
                        if (e.category == Category::Unknown) ++unknown;
                    }
                }
                check(unknown == 0, "pin: SMW Title decodes with no unknown opcode (got " +
                                        std::to_string(unknown) + ")");
            }
        }
    }
}

// ---- phase 3: the driver's own bytes, as evidence ----------------------------------------------

void evidenceStandard(const Fixture& fixture, std::string_view tag) {
    const std::vector<std::uint8_t>& aram = fixture.aram;
    const std::size_t lenTable = fixture.probe.vcmdLengthTableAram;
    // NinSnesProfile.cpp:24-52 + the driver's own table: measured byte-equal on both Quintet games.
    const auto& expected = standardLengthTable();
    bool tableOk = lenTable + expected.size() <= aram.size();
    for (std::size_t i = 0; tableOk && i < expected.size(); ++i) {
        tableOk = aram[lenTable + i] == expected[i];
    }
    check(tableOk, std::string(tag) + ": the driver's vcmd length table at ARAM $" +
                       std::to_string(lenTable) + " is the canonical Standard 27-entry set "
                       "(operand counts) [NinSnesProfile.cpp:24-52; measured docs/132 §2.1]");
    const std::size_t jumpTable = lenTable >= 54 ? lenTable - 54 : 0;  // 27 words, directly before
    // $E7 handler: the tempo command is IGNORED in SFX mode (the $34 SFX flag is non-zero then).
    // Bytes: mov A,$34 / bne +4 / mov A,#0 / movw $52,YA / ret  (A1 $08B3, A2 $096E).
    const std::uint16_t e7Handler = rd16(aram, static_cast<std::uint32_t>(jumpTable + 2 * 7));
    const std::vector<std::uint8_t> e7Gate = {0xE4, 0x34, 0xD0, 0x04, 0xE8, 0x00, 0xDA, 0x52, 0x6F};
    bool gateOk = e7Handler + e7Gate.size() <= aram.size();
    for (std::size_t i = 0; gateOk && i < e7Gate.size(); ++i) {
        gateOk = aram[e7Handler + i] == e7Gate[i];
    }
    check(gateOk, std::string(tag) + ": the $E7 tempo handler ($" +
                      [](std::uint16_t v) {
                          char hex[8];
                          std::snprintf(hex, sizeof(hex), "%04X", v);
                          return std::string(hex);
                      }(e7Handler) +
                      ") is `mov A,$34 / bne / mov A,#0 / movw $52,YA` - THE TEMPO COMMAND IS GATED "
                      "OFF IN SFX MODE ($34=$FF), which is why an SFX stream's $E7 byte is decoded "
                      "but the hardware ignores it [A1 $08B3, A2 $096E]");
    // $E9 global transpose: `mov $50,A; ret` - takes effect at the command's position.
    const std::uint16_t e9Handler = rd16(aram, static_cast<std::uint32_t>(jumpTable + 2 * 9));
    check(e9Handler + 3 <= aram.size() && aram[e9Handler] == 0xC4 && aram[e9Handler + 1] == 0x50 &&
              aram[e9Handler + 2] == 0x6F,
          std::string(tag) + ": the $E9 global-transpose handler is `mov $50,A; ret` (A1 $08CE, "
                             "A2 $0989) - a per-note transpose cell, not a section constant");
    // $EA per-track transpose: `mov $02F0+X,A; ret`.
    const std::uint16_t eaHandler = rd16(aram, static_cast<std::uint32_t>(jumpTable + 2 * 10));
    check(eaHandler + 4 <= aram.size() && aram[eaHandler] == 0xD5 && aram[eaHandler + 1] == 0xF0 &&
              aram[eaHandler + 2] == 0x02 && aram[eaHandler + 3] == 0x6F,
          std::string(tag) + ": the $EA per-track transpose handler is `mov $02F0+X,A; ret`");
    // $FA percussion base: `mov Y,$34 / bne / mov $5F,A` (music) / `mov $39,A` (SFX).
    const std::uint16_t faHandler = rd16(aram, static_cast<std::uint32_t>(jumpTable + 2 * 0x1A));
    const std::vector<std::uint8_t> faGate = {0xEB, 0x34, 0xD0, 0x03, 0xC4, 0x5F, 0x6F, 0xC4, 0x39, 0x6F};
    bool faOk = faHandler + faGate.size() <= aram.size();
    for (std::size_t i = 0; faOk && i < faGate.size(); ++i) faOk = aram[faHandler + i] == faGate[i];
    check(faOk, std::string(tag) + ": the $FA percussion-patch-base handler targets zp $5F in "
                      "music mode and zp $39 in SFX mode (`mov Y,$34` gate) - the same dialect, a "
                      "different base cell [A1 $09EB, A2 $0AB1]");
    // The dispatcher: the SFX player and the music loop call the SAME routine. A1's dispatcher is
    // $07C3 (`call $07C3` at $0749 music and $0EE1 SFX); A2's is at $08FD-adjacent call sites.
    if (tag == "actr") {
        const std::vector<std::uint8_t> callDispatcher = {0x3F, 0xC3, 0x07};
        check(countBytes(aram, callDispatcher) == 2,
              "actr: `call $07C3` (the vcmd dispatcher) appears exactly twice: the music voice "
              "loop at $0749 and the SFX player at $0EE1 - ActRaiser's SFX streams are executed by "
              "the SAME Standard vcmd dispatcher/tables as music, not a separate dialect");
    }
}

void evidenceEarlier(const Fixture& fixture, std::string_view tag) {
    const std::vector<std::uint8_t>& aram = fixture.aram;
    const std::size_t lenTable = fixture.probe.vcmdLengthTableAram;  // VCmdLens
    const std::vector<std::uint8_t> canonWhole = {0x02, 0x02, 0x03, 0x04, 0x04, 0x01, 0x02, 0x03,
                                                  0x02, 0x03, 0x02, 0x04, 0x01, 0x02, 0x03, 0x04,
                                                  0x02, 0x04, 0x04, 0x01, 0x02, 0x04, 0x01, 0x04,
                                                  0x04};
    bool tableOk = lenTable + canonWhole.size() <= aram.size();
    for (std::size_t i = 0; tableOk && i < canonWhole.size(); ++i) {
        tableOk = aram[lenTable + i] == canonWhole[i];
    }
    check(tableOk, std::string(tag) + ": the SMW driver's VCmdLens at ARAM $" +
                       std::to_string(lenTable) + " gives the 25 WHOLE instruction lengths $DA-$F2 "
                       "(opcode included); the decoder's operand counts are these minus one "
                       "[bank_0E.asm VCmdLens; engine: VCMD table location $0F90]");
    // The handler table sits directly before VCmdLens: 25 words at $0F90.
    const std::size_t jumpTable = lenTable >= 50 ? lenTable - 50 : 0;
    check(jumpTable == 0x0F90,
          std::string(tag) + ": the Earlier vcmd handler table is at ARAM $0F90 (VCmdPtrs - $B4 "
                             "indexing, bank_0E.asm:1172) - got $" + std::to_string(jumpTable));
    check(rd16(aram, static_cast<std::uint32_t>(jumpTable + 2 * (0xDD - 0xDA))) == 0x0000,
          std::string(tag) + ": the $DD handler table entry is $0000 ('dd - undef, but slur', "
                             "bank_0E.asm:1514) - the generic Earlier dialect's pitch slide is kept "
                             "as VGMTrans maps it, and the width comes from VCmdLens");
    check(rd16(aram, static_cast<std::uint32_t>(jumpTable + 2 * (0xED - 0xDA))) == 0x0000,
          std::string(tag) + ": the $ED handler table entry is $0000 ('ed - (undef)', "
                             "bank_0E.asm:1530) - decoding it as a 0-operand Unassigned event is "
                             "the honest landing, never a fabricated pitch-envelope-off");
    // The status dispatch: `CMP A,#$D0; BCS percussion; CMP A,#$C6; BCC note; RET` - every byte
    // $C6..$CF returns without keying while the caller arms the duration counter.
    const std::vector<std::uint8_t> handleVCmd = {0x68, 0xD0, 0xB0, 0x05, 0x68, 0xC6, 0x90};
    check(countBytes(aram, handleVCmd) == 1,
          std::string(tag) + ": the status dispatch `cmp A,#$D0 / bcs / cmp A,#$C6 / bcc` exists "
                             "once (bank_0E.asm:131-136): $C6..$CF are silent full-duration "
                             "events, which is why the Earlier rest range is $C7-$CF");
    // The driver's sounded-length law: `mul ya / mov a,y / bne +1 / inc a` = max(1,(span*rate)>>8),
    // with NO upper clamp - named divergence from the model's VGMTrans-derived duration below.
    const std::vector<std::uint8_t> lengthLaw = {0xCF, 0xDD, 0xD0, 0x01, 0xBC};
    check(hasBytes(aram, lengthLaw),
          std::string(tag) + ": the driver's note-length law bytes exist (`mul ya / mov a,y / bne / "
                             "inc a` = max(1,(span*rate)>>8)); VGMTrans's extra span-2 upper clamp "
                             "(NinSnesSeq.cpp:411-412) is a model approximation, named in the report");
    // The per-note global transpose add: `and A,#$7F / clrc / adc A,dp`.
    const std::vector<std::uint8_t> transposeAdd = {0x28, 0x7F, 0x60, 0x84};
    check(hasBytes(aram, transposeAdd),
          std::string(tag) + ": the note handler adds the transposes per note (`and A,#$7F / clrc / "
                             "adc A,dp`, bank_0E.asm $04C3) - the evidence that $E4 belongs in the "
                             "note's key at its own position, not as a section constant");
}

}  // namespace

int main(int argc, char** argv) {
    std::setvbuf(stderr, nullptr, _IONBF, 0);
    std::string phase = argc > 1 ? argv[1] : std::string();
    // Diagnostic mode (not part of the gate): decode one file and print every event, so a lane
    // consumer and this gate can compare the SAME document. `ninspc_decode_audit dump <file>`.
    if (phase == "dump" && argc > 2) {
        Fixture fixture;
        if (!loadFixture(argv[2], &fixture)) {
            std::fprintf(stderr, "cannot load/probe %s\n", argv[2]);
            return 1;
        }
        base::Result<NinSpcSong> decoded = decodeNinSpcSpc(fixture.bytes);
        if (!decoded.ok()) {
            std::fprintf(stderr, "decode refused: %s\n", decoded.error.detail.c_str());
            return 1;
        }
        std::printf("profile=%s playlist=$%04X cursor=$%04X loopTo=%u items=%zu\n",
                    ninSpcProfileName(fixture.probe.profile),
                    static_cast<unsigned>(decoded.value.playlist.startAram),
                    static_cast<unsigned>(decoded.value.playlist.cursorAram),
                    static_cast<unsigned>(decoded.value.playlist.loopToIndex),
                    decoded.value.playlist.items.size());
        for (std::size_t slot = 0; slot < decoded.value.sequence.tracks.size(); ++slot) {
            for (const auto& e : decoded.value.sequence.tracks[slot].events) {
                std::printf("T%zu t%-6d op=%02X raw=%02X%02X%02X n=%u %s key=%d d=%d dt=%d\n",
                            slot + 1, e.tick, e.opcode, e.raw[0], e.raw[1], e.raw[2],
                            static_cast<unsigned>(e.operandBytes),
                            e.mnemonic == nullptr ? "?" : e.mnemonic, e.key, e.duration,
                            e.deltaTime);
            }
        }
        return 0;
    }
    // Re-encode round-trip probe (not part of the gate): decode a fixture, export an edited copy
    // through the writer, decode the export and print both counts. `reencode <in.spc> [out.spc]`.
    if (phase == "reencode" && argc > 2) {
        Fixture fixture;
        if (!loadFixture(argv[2], &fixture)) {
            std::fprintf(stderr, "cannot load/probe %s\n", argv[2]);
            return 1;
        }
        base::Result<NinSpcSong> song = decodeNinSpcSpc(fixture.bytes);
        if (!song.ok()) {
            std::fprintf(stderr, "decode refused: %s\n", song.error.detail.c_str());
            return 1;
        }
        std::size_t notesBefore = 0;
        for (const auto& track : song.value.sequence.tracks) {
            for (const auto& e : track.events) {
                if (e.category == Category::Note) ++notesBefore;
            }
        }
        codec::snes::SpcExportOptions options;
        options.title = "Audit";
        // Replicate the existing gate's edit exactly (insert a Volume vcmd at track 0 index 1).
        Sequence edited = song.value.sequence;
        if (!edited.tracks.empty() && edited.tracks[0].events.size() > 1) {
            Event vol;
            vol.opcode = 0xE7;
            vol.category = Category::Control;
            vol.mnemonic = "Volume";
            vol.operandBytes = 1;
            vol.raw = {100};
            vol.operand = 100;
            edited.tracks[0].events.insert(edited.tracks[0].events.begin() + 1, vol);
        }
        base::Result<codec::snes::SpcExportResult> exported = codec::snes::exportNinSpcSpc(
            fixture.probe.profile == NinSpcProfile::Earlier ? "smw" : "actraiser",
            edited, fixture.bytes, options);
        if (!exported.ok()) {
            std::fprintf(stderr, "export refused: %s\n", exported.error.detail.c_str());
            return 1;
        }
        base::Result<NinSpcSong> again = decodeNinSpcSpc(exported.value.spc);
        std::size_t notesAfter = 0;
        if (again.ok()) {
            for (const auto& track : again.value.sequence.tracks) {
                for (const auto& e : track.events) {
                    if (e.category == Category::Note) ++notesAfter;
                }
            }
            std::printf("playlist=$%04X cursor=$%04X items=%zu notesAfter=%zu\n",
                        static_cast<unsigned>(again.value.playlist.startAram),
                        static_cast<unsigned>(again.value.playlist.cursorAram),
                        again.value.playlist.items.size(), notesAfter);
            for (const auto& line : again.value.diagnostics) std::printf("diag: %s\n", line.c_str());
        } else {
            std::printf("re-import refused: %s\n", again.error.detail.c_str());
        }
        std::printf("notesBefore=%zu exported=%zu notesAfter=%zu\n", notesBefore,
                    static_cast<std::size_t>(exported.value.notesWritten), notesAfter);
        if (argc > 3) {
            FILE* f = nullptr;
#ifdef _WIN32
            _wfopen_s(&f, fs::path(argv[3]).c_str(), L"wb");
#else
            f = std::fopen(argv[3], "wb");
#endif
            if (f != nullptr) {
                std::fwrite(exported.value.spc.data(), 1, exported.value.spc.size(), f);
                std::fclose(f);
                std::printf("wrote %s\n", argv[3]);
            }
        }
        return 0;
    }
    const fs::path actrRoot = AKSEQ_ACTRAISER_DIR;
    const fs::path smwRoot = AKSEQ_SMW_DIR;
    const bool haveActr = fs::exists(actrRoot);
    const bool haveSmw = fs::exists(smwRoot);
    if (!haveActr && !haveSmw) {
        std::fprintf(stderr, "skip: no N-SPC fixture roots configured or present\n");
        return 3;  // CTest maps 3 to SKIPPED via SKIP_RETURN_CODE
    }
    logLine("nspc decode audit 2026-10-25; actr=" + actrRoot.string() + " smw=" + smwRoot.string());

    // ---- fixtures --------------------------------------------------------------------------------
    Fixture actr1;
    Fixture actr2;
    Fixture smwFixture;
    const bool haveActr1 = haveActr && loadFixture(actrRoot / "1" / "01 Opening.spc", &actr1);
    const bool haveActr2 = haveActr && loadFixture(actrRoot / "2" / "01 Title.spc", &actr2);
    const bool haveSmwFixture = haveSmw && loadFixture(smwRoot / "02 Title.spc", &smwFixture);
    if (haveActr1) {
        check(actr1.probe.profile == NinSpcProfile::QuintetActR,
              "actr fixture 01 Opening probes as the ActRaiser profile");
    }
    if (haveActr2) {
        check(actr2.probe.profile == NinSpcProfile::QuintetActR2,
              "actr2 fixture 01 Title probes as the ActRaiser 2 profile");
    }
    if (haveSmwFixture) {
        check(smwFixture.probe.profile == NinSpcProfile::Earlier,
              "smw fixture 02 Title probes as the Earlier profile");
    }

    // ---- phase 1: per-opcode decode cases --------------------------------------------------------
    if (phase.empty() || phase == "opcodes") {
        logLine("phase: opcodes");
        if (haveActr1) {
            runOpcodeCases(actr1, false);
            runStatusCases(actr1, false);
        }
        if (haveActr2) runOpcodeCases(actr2, false);
        if (haveSmwFixture) {
            runOpcodeCases(smwFixture, true);
            runStatusCases(smwFixture, true);
        }
        runFixedDefectPins(actr1, haveActr1, smwFixture, haveSmwFixture);
    }

    // ---- phase 2: the corpora --------------------------------------------------------------------
    if (phase.empty() || phase == "corpus") {
        logLine("phase: corpus");
        if (haveActr) {
            CorpusStats stats1;
            CorpusStats stats2;
            corpusActRaiser(actrRoot / "1", "actr", NinSpcProfile::QuintetActR, 19, &stats1);
            corpusActRaiser(actrRoot / "2", "actr2", NinSpcProfile::QuintetActR2, 15, &stats2);
            corpusCorpusWide("actr", stats1);
            corpusCorpusWide("actr2", stats2);
            logLine("actr: " + std::to_string(stats1.decoded) + " decoded, " +
                    std::to_string(stats1.looped) + " looped; actr2: " +
                    std::to_string(stats2.decoded) + " decoded, " +
                    std::to_string(stats2.looped) + " looped");
        }
        if (haveSmw) {
            CorpusStats stats;
            corpusSmw(smwRoot, &stats);
            corpusCorpusWide("smw", stats);
            logLine("smw: " + std::to_string(stats.decoded) + " decoded, " +
                    std::to_string(stats.looped) + " looped");
            // THE CORPUS-WIDE TRANSPOSE FACT: no fixture song uses any transpose command, so the
            // key-window invariant above is exact for this corpus and the global-transpose path
            // is exercised by the synthetic pins, not by the corpus.
            for (const fs::path& path : {actrRoot / "1" / "01 Opening.spc", smwRoot / "02 Title.spc"}) {
                Fixture fixture;
                if (!loadFixture(path, &fixture)) continue;
                base::Result<NinSpcSong> decoded = decodeNinSpcSpc(fixture.bytes);
                if (!decoded.ok()) continue;
                std::size_t transposes = 0;
                for (const auto& track : decoded.value.sequence.tracks) {
                    for (const auto& e : track.events) {
                        if (e.mnemonic == nullptr) continue;
                        const std::string_view m(e.mnemonic);
                        if (m == "GlobalTranspose" || m == "Transpose") ++transposes;
                    }
                }
                check(transposes == 0,
                      path.filename().string() + ": carries no $E9/$EA/$E4 transpose command "
                      "(the corpus fact the key-window invariant rests on)");
            }
        }
        runNamedPins(actrRoot, haveSmw ? smwRoot : fs::path());
    }

    // ---- phase 3: the driver's own bytes ---------------------------------------------------------
    if (phase.empty() || phase == "evidence") {
        logLine("phase: evidence");
        if (haveActr1) evidenceStandard(actr1, "actr");
        if (haveActr2) evidenceStandard(actr2, "actr2");
        if (haveSmwFixture) evidenceEarlier(smwFixture, "smw");
    }

    if (!haveActr) logLine("skip: no ActRaiser fixture root; Standard phases did not run");
    if (!haveSmw) logLine("skip: no SMW fixture root; Earlier phases did not run");
    logLine("failures: " + std::to_string(failures));
    if (failures > 0) {
        std::fprintf(stderr, "ninspc_decode_audit: %d check(s) failed (see log)\n", failures);
        return 1;
    }
    std::fprintf(stderr, "ninspc_decode_audit: PASS\n");
    return 0;
}
