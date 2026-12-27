// Akao Sequencer — the N-SPC `.spc` reader implementation. See the header and docs/132.
//
// Every byte pattern below is VGMTrans's (`formats/NinSnes/NinSnesScannerPatterns.cpp`, zlib),
// transcribed with its mask. Each one was replayed against the 34 ActRaiser 1/2 fixtures in
// `ActRaiser1and2/` on 2026-10-22 before it shipped (docs/132 §2.1's table records the hits), and
// the sections that VGMTrans finds one way and these fixtures another (the DIR page; the playing
// song) follow the FIXTURE, not the reference — the divergence is called out where it happens.

#include "akseq/codec/snes/ninspc_spc.h"

// `ninSpcTempoPeriodFor`: the measured N-SPC tempo law, for the engine's INITIAL tempo. The bridge
// owns that law and the decode must express the driver's initial value in the same period form, or
// the two would disagree about what a head tempo means.
#include "akseq/codec/snes/ninspc_to_akao.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <map>
#include <set>
#include <string_view>

namespace akseq::codec::snes {
namespace {

using akseq::codec::akao::Category;
using akseq::codec::akao::Event;
using akseq::codec::akao::Sequence;
using akseq::codec::akao::Track;

constexpr std::size_t kAramSize = 0x10000;

[[nodiscard]] std::uint16_t rd16(std::span<const std::uint8_t> aram, std::uint32_t at) {
    if (at + 1 >= aram.size()) return 0;
    return static_cast<std::uint16_t>(aram[at] | (aram[at + 1] << 8));
}

// A VGMTrans BytePattern: bytes with an 'x'/'?' mask. `pat`/`mask` must be the same length.
struct Pattern {
    const char* bytes;
    const char* mask;
    std::size_t size;
    // The pattern's name, for the probe's refusal sentence.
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

// --- the patterns this round needs (docs/132 §3) ---------------------------------------------
//
// Standard family: the section-pointer read loop, the vcmd branch/jump pair and the two Quintet
// instrument handlers. Earlier: SMW's jump/length pair and its song-list init. `ptnIncSectionPtr`
// carries the zero-page cursor address in byte 3; `ptnInitSectionPtr` the song-list address.

constexpr Pattern kPtnIncSectionPtr{
    "\x8d\x00\xf7\x00\x3a\x00\x2d\xf7\x00\x3a\x00\xfd\xae",
    "xxx?x?xx?x?xx", 13, "section-ptr loop"};

constexpr Pattern kPtnBranchForVcmdReadahead{
    "\x68\xef\xf0\x29\x68\xe0\x90\x30\x6d\xfd\xae\x96\xb2\x0a",
    "x?x?x?x?xxxx??", 14, "vcmd branch (readahead)"};

constexpr Pattern kPtnJumpToVcmd{
    "\x1c\xfd\xf6\x00\x0a\x2d\xf6\x00\x0a\x2d\xdd\x5c\xfd\xf6\x00\x0b",
    "xxx??xx??xxxxx??", 16, "vcmd jump table"};

constexpr Pattern kPtnJumpToVcmdSmw{
    "\x1c\x5d\xe8\x00\x1f\x00\x00", "xxxxx??", 7, "SMW vcmd jump table"};

constexpr Pattern kPtnReadVcmdLengthSmw{
    "\x68\xda\x90\x0a\x6d\xfd\xae\x60\x96\x00\x00\xfd\x2f\xe3",
    "x?xxxxxx" "x??xx?", 14, "SMW vcmd length table"};

constexpr Pattern kPtnInstrVcmdActr{
    "\xd5\x15\x02\xeb\x34\xd0\x0f\xfd\x10\x06\x80\xa8\xca\x60\x84\x5f"
    "\x60\x85\x00\x00\x2f\x09\xfd\x10\x06\x80\xa8\xca\x60\x84\x39",
    "x??x?x?x" "x?xxxxx?" "xx??x?xx" "?xxxxx?", 31, "ActRaiser vcmd $E0 handler"};

constexpr Pattern kPtnInstrVcmdActr2{
    "\xd5\x15\x02\xeb\x34\xd0\x11\xfd\x10\x06\x80\xa8\xca\x60\x84\x5f"
    "\x4d\x5d\xf5\x00\x00\xce\x2f\x09\xfd\x10\x06\x80\xa8\xca\x60\x84\x39",
    "x??x?x?x" "xxxxxxx?" "xxx??xxx" "xxxxxxxx" "?", 33, "ActRaiser 2 vcmd $E0 handler"};

constexpr Pattern kPtnInitSectionPtr{
    "\xf5\x00\x38\xfd\xf5\x00\x38\xda\x00",
    "x??xx??xx", 9, "song-list init"};

constexpr Pattern kPtnInitSectionPtrSmw{
    "\x1c\xfd\xf6\x00\x00\x5e\x13\xc4\x00\xf6\x00\x00\xc4\x00",
    "xxx??xxx" "??xx", 14, "SMW song-list init"};

constexpr Pattern kPtnLoadInstrTableAddress{
    "\x8d\x06\xcf\xda\x10\x60\x98\x00\x10\x98\x00\x11",
    "xxxx?xx?" "?x??", 12, "instrument-table load"};

constexpr Pattern kPtnLoadInstrTableAddressSmw{
    "\x8d\x05\x8f\x00\x14\x8f\x00\x15\xcf\x7a\x14\xda\x14",
    "xxx??x??" "xx?x?", 13, "SMW instrument-table load"};

// ---- SUPER METROID'S OWN THREE PATTERNS (measured on all 36 snapshots) -------------------------
//
// THE $FA-$FE HANDLER BLOCK. VGMTrans's `ptnRD1VCmd_FA_FE` (NinSnesScannerPatterns.cpp:591),
// transcribed with its mask: $FA's `mov $5f,a / ret` (the percussion base), $FB's `call $18f1 / ret`
// (skip two bytes), $FC's `inc a / mov $0400+x,a / ret`, $FD's `inc a` and $FE's
// `mov $1b,a / jmp $1750`. It is what makes the profile nameable rather than "some driver whose
// length table happens to be 31 entries long".
constexpr Pattern kPtnRd1VcmdFaFe{
    "\xc4\x5f\x6f\x3f\xf1\x18\x6f\xbc\xd5\x00\x04\x6f\xbc\xc4\x1b\x5f\x50\x17",
    "x?xx??xx" "x??xxx?x" "??", 18, "RD1 $FA-$FE handler block"};

// THE NOTE-PARAM DISPATCH, WHICH NAMES THE QUANTIZE AND VOLUME TABLES. VGMTrans's
// `ptnDispatchNoteYI` shape: `push a; xcn a; and a,#$07; mov y,a; mov a,$quantize+y; mov $0201+x,a;
// pop a; and a,#$0F; mov y,a; mov a,$volume+y; mov $0210+x,a`. The quantize table is the word at
// +6 and the volume table the word at +16; measured at $5800 / $5808 in every snapshot, and their
// contents are NOT the canonical Standard set (see `NinSpcProbe::noteTablesFromAram`).
constexpr Pattern kPtnDispatchNoteTables{
    "\x2d\x9f\x28\x07\xfd\xf6\x00\x00\xd5\x00\x00\xae\x28\x0f\xfd\xf6\x00\x00\xd5\x00\x00",
    "xxxxxx??" "x??xxxxx" "??x??", 21, "note quantize/volume table dispatch"};

// THE SONG LOADER, WHICH NAMES THE SONG-NUMBER CELL AND THE SONG TABLE. Super Metroid's
// `loadNewMusicTrack` at $1740: `mov $04,a` (the song number), then `asl a; mov x,a;
// mov a,$581F+x; mov y,a; mov a,$581E+x; movw $40,ya`. The cell is byte 1; the table's high
// address is the word at +5 and its low address the word at +9 ($581F / $581E, so song 1 reads
// $5820).
constexpr Pattern kPtnSongLoader{
    "\xc4\x00\x1c\x5d\xf5\x00\x00\xfd\xf5\x00\x00\xda\x40",
    "x?xxx??x" "x??xx", 13, "song-number loader"};

// A LINK TO THE PAST'S RESIDENT 9-BYTE SFX INSTRUMENT LOADER (`ARAM $1751`):
// `mov y,#$09; mul ya; mov x,a; movw ya,$03c2; mov $12,#$08; mov a,$3e00+x`.
// Identifies the ALttP Standard-base driver cleanly without confusing it with SMAS or Quintet.
constexpr Pattern kPtnSfxInstrLoadAlttp{
    "\x8d\x09\xcf\x5d\xec\xc2\x03\x8f\x08\x12\xf5\x00\x3e",
    "xxxxxxxxxxxxx", 13, "ALttP SFX instrument loader"};

// ---- KONAMI N-SPC PATTERNS (Super Castlevania IV, TMNT IV; docs/252 §252.3) ------------------
// VGMTrans `ptnIncSectionPtrGD3`: SCIV @ $0724, adds base address stored at zp byte +16.
constexpr Pattern kPtnIncSectionPtrKonami{
    "\x8d\x00\xf7\x40\x3a\x40\x2d\xf7\x40\xf0\x08\x3a\x40\xfd\xae\x7a\x4b",
    "xxx?x?xx?x?x?xxx?", 17, "Konami section-ptr loop"};

// Standard `mov a,(dp)+y; incw dp; mov y,a; mov a,(dp)+y; incw dp` (TMNT IV @ $0756).
constexpr Pattern kPtnIncSectionPtrKonamiTmnt{
    "\x8d\x00\xf7\x40\x3a\x40\x2d\xf7\x40\x3a\x40\xfd\xae",
    "xxx?x?xx?x?xx", 13, "Konami TMNT4 section-ptr loop"};

// VGMTrans `ptnInstrVCmdGD3`: SCIV @ $0AE9, TMNT IV @ $0A74. Names tuning table low/high.
constexpr Pattern kPtnInstrVcmdKonami{
    "\xd5\x11\x02\xfd\x30\x15\x2d\x4d\x5d\xf5\x73\x0a\xfd\xf5\x87\x0a"
    "\xce\xd5\x91\x03\xdd\xd5\x90\x03\xae",
    "x??xx?xxxx??xx??xx??xx??x", 25, "Konami instrument tuning handler"};

// Konami note-table dispatch (2-byte dp form used by TMNT IV: `d4 xx` at +8 instead of `d5 xx xx`).
constexpr Pattern kPtnDispatchNoteTablesDp{
    "\x2d\x9f\x28\x07\xfd\xf6\x00\x00\xd4\x00\xae\x28\x0f\xfd\xf6\x00\x00\xd5\x00\x00",
    "xxxxxx??x?xxxxx??x??", 20, "Konami note quantize/volume table dispatch (dp)"};

// Konami instrument-table load (`mov y,#6; mul ya; movw dp,ya; clrc; adc dp,#lo; adc dp+1,#hi`).
constexpr Pattern kPtnLoadInstrTableAddressKonami{
    "\x8d\x06\xcf\xda\x14\x60\x98\x00\x14\x98\x00\x15",
    "xxxx?xx??x??", 12, "Konami instrument-table load"};

// Konami N-SPC 28-entry ($E0..$FB) vcmd operand length table (SCIV @ $0DE4, TMNT IV @ $0D28).
constexpr std::array<std::uint8_t, 28> kKonamiVcmdLengthTable = {
    1, 1, 2, 3, 2, 0, 3, 1, 2, 1, 1, 3, 0, 1, 2, 3, 1, 3, 3, 0, 1, 3, 0, 3, 3, 3, 1, 3};
constexpr std::array<std::uint8_t, 31> kKonamiVcmdLengthTableFull = {
    1, 1, 2, 3, 2, 0, 3, 1, 2, 1, 1, 3, 0, 1, 2, 3, 1, 3, 3, 0, 1, 3, 0, 3, 3, 3, 1, 3, 0, 0, 0};

// THE EARLIER DIALECT'S PERCUSSION RECORD POINTER (2026-10-25 follow-up): the driver's percussion
// path sets the SAME dp $14/$15 pointer pair to a constant and indexes 6-byte records by slot.
// SPC700 `MOV dp,#imm` is encoded imm-first (`8F imm dp`), so the pointer build is
// `8F lo 14 8F hi 15` — the melodic instrument load above is the same shape with the table's own
// address. The base is accepted only when it sits above the melodic table at a 5-byte integer
// offset (the melodic rows are 5-byte slots) and its records name SRCNs inside the DIR.
constexpr Pattern kPtnPercRecordPointerSmw{
    "\x8f\x00\x14\x8f\x00\x15",
    "x?xx?x", 6, "SMW percussion-record pointer"};

// The Standard 27-entry vcmd length table (docs/132 §2.3); the classification gate.
constexpr std::array<std::uint8_t, 27> kStandardVcmdLengthTable = {
    0x01, 0x01, 0x02, 0x03, 0x00, 0x01, 0x02, 0x01, 0x02, 0x01, 0x01, 0x03, 0x00, 0x01,
    0x02, 0x03, 0x01, 0x03, 0x03, 0x00, 0x01, 0x03, 0x00, 0x03, 0x03, 0x03, 0x01};

// SUPER METROID'S OWN TABLE: the canonical 27 plus the driver's four extra commands ($FB takes two
// operand bytes, $FC/$FD/$FE none). Read out of the snapshot's own table at $1BA0 and byte-equal in
// all 36 snapshots (the probe requires it, so this constant is a checked fact rather than a guess).
constexpr std::array<std::uint8_t, 31> kRd1VcmdLengthTable = {
    0x01, 0x01, 0x02, 0x03, 0x00, 0x01, 0x02, 0x01, 0x02, 0x01, 0x01, 0x03, 0x00, 0x01,
    0x02, 0x03, 0x01, 0x03, 0x03, 0x00, 0x01, 0x03, 0x00, 0x03, 0x03, 0x03, 0x01,
    0x02, 0x00, 0x00, 0x00};

// The canonical note tables (docs/132 §2.3, VGMTrans `NinSnesProfile.cpp:54-78`). The fixtures'
// dispatch code resolves to the Standard set; SMW's are the Earlier set.
constexpr std::array<std::uint8_t, 16> kVolumeTableStandard = {
    0x19, 0x33, 0x4c, 0x66, 0x72, 0x7f, 0x8c, 0x99, 0xa5, 0xb2, 0xbf, 0xcc, 0xd8, 0xe5, 0xf2, 0xfc};
constexpr std::array<std::uint8_t, 8> kDurRateTableStandard = {
    0x33, 0x66, 0x7f, 0x99, 0xb2, 0xcc, 0xe5, 0xfc};
constexpr std::array<std::uint8_t, 21> kPanTableStandard = {
    0x00, 0x01, 0x03, 0x07, 0x0d, 0x15, 0x1e, 0x29, 0x34, 0x42, 0x51,
    0x5e, 0x67, 0x6e, 0x73, 0x77, 0x7a, 0x7c, 0x7d, 0x7e, 0x7f};
constexpr std::array<std::uint8_t, 16> kVolumeTableEarlier = {
    0x08, 0x12, 0x1b, 0x24, 0x2c, 0x35, 0x3e, 0x47, 0x51, 0x5a, 0x62, 0x6b, 0x7d, 0x8f, 0xa1, 0xb3};
constexpr std::array<std::uint8_t, 8> kDurRateTableEarlier = {
    0x33, 0x66, 0x80, 0x99, 0xb3, 0xcc, 0xe6, 0xff};

// The Standard status layout (docs/132 §2.3). Earlier's differs (§2.6).
struct StatusLayout {
    std::uint8_t tie;
    std::uint8_t rest;
    std::uint8_t percussionMin;
    std::uint8_t percussionMax;
    std::uint8_t noteMax;
    std::uint8_t vcmdBase;  // $E0 Standard, $DA Earlier
};
constexpr StatusLayout kStandardStatus{0xC8, 0xC9, 0xCA, 0xDF, 0xC7, 0xE0};
constexpr StatusLayout kEarlierStatus{0xC6, 0xC7, 0xD0, 0xD9, 0xC5, 0xDA};
[[nodiscard]] const StatusLayout& statusFor(NinSpcProfile profile) {
    return profile == NinSpcProfile::Earlier ? kEarlierStatus : kStandardStatus;
}

}  // namespace

const char* ninSpcProfileId(NinSpcProfile profile) noexcept {
    switch (profile) {
        case NinSpcProfile::Earlier: return "smw";
        case NinSpcProfile::QuintetActR: return "actraiser";
        case NinSpcProfile::QuintetActR2: return "actraiser2";
        case NinSpcProfile::Smas: return "smas";
        case NinSpcProfile::SuperMetroid: return "supermetroid";
        case NinSpcProfile::Alttp: return "alttp";
        case NinSpcProfile::Konami: return "konaminspc";
        case NinSpcProfile::Unknown: break;
    }
    return "ninspc";
}

const char* ninSpcProfileName(NinSpcProfile profile) noexcept {
    switch (profile) {
        case NinSpcProfile::Earlier: return "Super Mario World (N-SPC Earlier)";
        case NinSpcProfile::QuintetActR: return "ActRaiser (Quintet N-SPC)";
        case NinSpcProfile::QuintetActR2: return "ActRaiser 2 (Quintet N-SPC)";
        case NinSpcProfile::Smas: return "Super Mario All-Stars (N-SPC Standard)";
        case NinSpcProfile::SuperMetroid: return "Super Metroid (Nintendo RD1 N-SPC)";
        case NinSpcProfile::Alttp: return "A Link to the Past (N-SPC Standard)";
        case NinSpcProfile::Konami: return "Konami N-SPC";
        case NinSpcProfile::Unknown: break;
    }
    return "N-SPC (unknown profile)";
}

NinSpcProbe probeNinSpcSpc(std::span<const std::uint8_t> aram) {
    NinSpcProbe probe;
    if (aram.size() < kAramSize) {
        probe.reason = "ARAM is smaller than 64 KiB";
        return probe;
    }

    // ---- Konami N-SPC probe (SCIV / TMNT IV / Gradius III; docs/252 §252.3) ---------------------
    const std::int32_t konamiInstr = findPattern(aram, kPtnInstrVcmdKonami);
    const std::int32_t konamiInc = findPattern(aram, kPtnIncSectionPtrKonami);
    const std::int32_t konamiJump = findPattern(aram, kPtnJumpToVcmd);
    if (konamiJump >= 0 && (konamiInstr >= 0 || konamiInc >= 0)) {
        // Konami indexes the length table without subtracting $E0 first: rawBase + 0x60 ($E0 - $80).
        const std::uint16_t rawLenBase = rd16(aram, static_cast<std::uint32_t>(konamiJump) + 14);
        const std::uint16_t lenTable = static_cast<std::uint16_t>(rawLenBase + 0x60u);
        if (lenTable + kKonamiVcmdLengthTable.size() <= kAramSize &&
            std::memcmp(aram.data() + lenTable, kKonamiVcmdLengthTable.data(),
                        kKonamiVcmdLengthTable.size()) == 0) {
            probe.isNinSpc = true;
            probe.profile = NinSpcProfile::Konami;
            probe.vcmdLengthTableAram = lenTable;
            probe.firstVcmd = 0xE0;
            if (konamiInc >= 0) {
                probe.cursorZp = aram[static_cast<std::size_t>(konamiInc) + 3];
                const std::uint8_t baseZp = aram[static_cast<std::size_t>(konamiInc) + 16];
                probe.konamiBaseAddress = rd16(aram, baseZp);
            } else {
                const std::int32_t tmntInc = findPattern(aram, kPtnIncSectionPtrKonamiTmnt);
                probe.cursorZp = tmntInc >= 0 ? aram[static_cast<std::size_t>(tmntInc) + 3] : 0x40;
                probe.konamiBaseAddress = 0;
            }
            if (konamiInstr >= 0) {
                const std::uint16_t lo = rd16(aram, static_cast<std::uint32_t>(konamiInstr) + 10);
                const std::uint16_t hi = rd16(aram, static_cast<std::uint32_t>(konamiInstr) + 14);
                if (hi > lo && hi - lo <= 0x7Fu && hi + (hi - lo) <= kAramSize) {
                    probe.konamiTuningTableAram = lo;
                    probe.konamiTuningTableSize = static_cast<std::uint8_t>(hi - lo);
                }
            }
            const std::int32_t loadK = findPattern(aram, kPtnLoadInstrTableAddressKonami);
            if (loadK >= 0) {
                probe.instrTableAram = static_cast<std::uint16_t>(
                    aram[static_cast<std::size_t>(loadK) + 7] |
                    (aram[static_cast<std::size_t>(loadK) + 10] << 8));
            }
            probe.instrSlotBytes = 6;
            // Read note quantize/volume tables from dispatch code when present (SCIV: $1151/$1159, TMNT4: $10A8/$10B0).
            const std::int32_t notes3 = findPattern(aram, kPtnDispatchNoteTables);
            const std::int32_t notes2 = findPattern(aram, kPtnDispatchNoteTablesDp);
            if (notes3 >= 0) {
                const std::uint16_t qTbl = rd16(aram, static_cast<std::uint32_t>(notes3) + 6);
                const std::uint16_t vTbl = rd16(aram, static_cast<std::uint32_t>(notes3) + 16);
                if (qTbl + 8 <= kAramSize && vTbl + 16 <= kAramSize) {
                    for (std::size_t i = 0; i < 8; ++i) probe.durRateTable[i] = aram[qTbl + i];
                    for (std::size_t i = 0; i < 16; ++i) probe.volumeTable[i] = aram[vTbl + i];
                    probe.noteTablesFromAram = true;
                }
            } else if (notes2 >= 0) {
                const std::uint16_t qTbl = rd16(aram, static_cast<std::uint32_t>(notes2) + 6);
                const std::uint16_t vTbl = rd16(aram, static_cast<std::uint32_t>(notes2) + 15);
                if (qTbl + 8 <= kAramSize && vTbl + 16 <= kAramSize) {
                    for (std::size_t i = 0; i < 8; ++i) probe.durRateTable[i] = aram[qTbl + i];
                    for (std::size_t i = 0; i < 16; ++i) probe.volumeTable[i] = aram[vTbl + i];
                    probe.noteTablesFromAram = true;
                }
            }
            if (!probe.noteTablesFromAram) {
                probe.volumeTable = kVolumeTableStandard;
                probe.durRateTable = kDurRateTableStandard;
            }
            probe.panTable = kPanTableStandard;
            probe.percussionStatusMin = kStandardStatus.percussionMin;
            probe.percussionStatusMax = kStandardStatus.percussionMax;
            probe.percussionBaseZp = 0x5F;
            probe.percussionBase = aram[0x5F];
            probe.sfxPercussionBase = aram[0x39];

            // Structurally locate resident SFX pointer table (SCIV: $116B, TMNT IV: $1100).
            std::uint16_t bestSfx = 0;
            int bestCount = 0;
            for (std::uint32_t base = 0x1080; base + 30 < 0x1380; ++base) {
                int count = 0;
                for (int i = 0; i < 200; ++i) {
                    const std::uint32_t at = base + static_cast<std::uint32_t>(i) * 2u;
                    if (at + 2 > 0x1400) break;
                    const std::uint16_t ptr = rd16(aram, at);
                    if (ptr < 0x1200 || ptr >= 0x3C00) break;
                    const std::uint16_t t0 = rd16(aram, ptr);
                    if (!(t0 > ptr && t0 <= ptr + 16 && t0 < 0x4000)) break;
                    ++count;
                }
                if (count > bestCount) {
                    bestCount = count;
                    bestSfx = static_cast<std::uint16_t>(base);
                }
            }
            if (bestCount >= 16) {
                probe.konamiSfxTableAram = bestSfx;
            }
            // Note: fallback song table scan uses $11BE/$12A7 when cursor is 0.
            return probe;
        }
    }

    // ---- the family gate: the Standard family's section-pointer loop ----------------------------
    const std::int32_t inc = findPattern(aram, kPtnIncSectionPtr);
    if (inc < 0) {
        probe.reason = "no N-SPC section-pointer loop found";
        return probe;
    }
    probe.isNinSpc = true;
    probe.cursorZp = aram[static_cast<std::size_t>(inc) + 3];

    // ---- the vcmd dispatch, Standard first, then SMW's Earlier pair ------------------------------
    const std::int32_t branch = findPattern(aram, kPtnBranchForVcmdReadahead);
    const std::uint8_t firstVcmd = branch >= 0 ? aram[static_cast<std::size_t>(branch) + 5] : 0;

    const std::int32_t jump = findPattern(aram, kPtnJumpToVcmd);
    if (jump >= 0 && firstVcmd == 0xE0) {
        // addressTable = short(jump+7) + (firstVcmd*2 & 0xff); lengthTable = short(jump+14) + (fvc&0x7f)
        const std::uint16_t addrTable = static_cast<std::uint16_t>(
            rd16(aram, static_cast<std::uint32_t>(jump) + 7) + ((firstVcmd * 2) & 0xff));
        const std::uint16_t lenTable = static_cast<std::uint16_t>(
            rd16(aram, static_cast<std::uint32_t>(jump) + 14) + (firstVcmd & 0x7f));
        const bool lengthsMatch = addrTable + 27 <= kAramSize && lenTable >= addrTable + 54 &&
                                  std::memcmp(aram.data() + lenTable, kStandardVcmdLengthTable.data(),
                                              kStandardVcmdLengthTable.size()) == 0;
        if (!lengthsMatch) {
            probe.reason =
                "the vcmd length table does not match the Standard N-SPC set (a Konami/HAL/TOSE/"
                "RD-class driver this build does not support)";
            return probe;
        }

        // ---- classify within the Standard base (docs/132 §3, VGMTrans classifyStandardProfile) ----
        const bool canonicalLayout = static_cast<std::uint32_t>(addrTable) + 54 == lenTable;
        if (canonicalLayout) {
            if (findPattern(aram, kPtnInstrVcmdActr) >= 0) {
                probe.profile = NinSpcProfile::QuintetActR;
                const std::int32_t actr = findPattern(aram, kPtnInstrVcmdActr);
                // `adc a,$11ff` at pattern offset 17: the BGM base's address, then its value.
                const std::uint16_t bgmBaseAddr =
                    rd16(aram, static_cast<std::uint32_t>(actr) + 18);
                probe.bgmProgramBase = bgmBaseAddr < kAramSize ? aram[bgmBaseAddr] : 0;
                probe.percussionBaseZp = 0x5F;
                probe.percussionBase = aram[0x5F];
                probe.sfxPercussionBase = aram[0x39];
            } else if (findPattern(aram, kPtnInstrVcmdActr2) >= 0) {
                probe.profile = NinSpcProfile::QuintetActR2;
                const std::int32_t actr2 = findPattern(aram, kPtnInstrVcmdActr2);
                // `mov a,$0FE0+x` at pattern offset 18-20: the lookup table's address.
                probe.programLookupAram = rd16(aram, static_cast<std::uint32_t>(actr2) + 19);
                probe.percussionBaseZp = 0x5F;
                probe.percussionBase = aram[0x5F];
                probe.sfxPercussionBase = aram[0x39];
            } else if (findPattern(aram, kPtnSfxInstrLoadAlttp) >= 0) {
                // A LINK TO THE PAST (USA): canonical 27-entry Standard N-SPC with the driver's own
                // quantize/volume tables ($3D96/$3D9E) and song loader ($CFFE, cell $04).
                const std::int32_t notes = findPattern(aram, kPtnDispatchNoteTables);
                const std::int32_t loader = findPattern(aram, kPtnSongLoader);
                if (notes < 0 || loader < 0) {
                    probe.reason =
                        "an ALttP N-SPC driver whose note-table dispatch or song loader was not "
                        "found";
                    return probe;
                }
                const std::uint16_t quantizeTable =
                    rd16(aram, static_cast<std::uint32_t>(notes) + 6);
                const std::uint16_t volumeTable =
                    rd16(aram, static_cast<std::uint32_t>(notes) + 16);
                if (quantizeTable + 8 > kAramSize || volumeTable + 16 > kAramSize) {
                    probe.reason = "an ALttP N-SPC driver whose note tables lie outside ARAM";
                    return probe;
                }
                const std::uint16_t tableLow = rd16(aram, static_cast<std::uint32_t>(loader) + 9);
                const std::uint16_t tableHigh = rd16(aram, static_cast<std::uint32_t>(loader) + 5);
                if (tableHigh != tableLow + 1 || tableLow + 2 > kAramSize) {
                    probe.reason =
                        "an ALttP N-SPC driver whose song-table address pair is not consecutive";
                    return probe;
                }
                probe.profile = NinSpcProfile::Alttp;
                probe.percussionBaseZp = 0x5F;
                probe.percussionBase = aram[0x5F];
                probe.sfxPercussionBase = aram[0x39];
                for (std::size_t i = 0; i < probe.durRateTable.size(); ++i) {
                    probe.durRateTable[i] = aram[quantizeTable + i];
                }
                for (std::size_t i = 0; i < probe.volumeTable.size(); ++i) {
                    probe.volumeTable[i] = aram[volumeTable + i];
                }
                probe.noteTablesFromAram = true;
                probe.songNumberZp = aram[static_cast<std::uint32_t>(loader) + 1];
                probe.songTableAram = tableLow;
                // Do NOT set initialTempoOperand here: source_byte_projection replaces tick-0
                // stream tempos with headTempoPeriod, which would override every ALttP song's
                // own $E7 tempo with a constant rate. All 33 ALttP songs carry $E7.
            } else {
                // SUPER MARIO ALL-STARS: the Standard dispatch shape (jump table at the canonical
                // layout, the canonical 27-entry length table) with NEITHER Quintet instrument
                // handler. That is the All-Stars driver's own measured signature (nspc-smw,
                // 2026-10-25: jump ARAM $0A06, lenTable $0D0D byte-equal to the Standard set,
                // instruction table $3D00, 6-byte Standard slots, DIR page $3C). The music it plays
                // is the Standard vcmd/status law; there is no game-specific handler to key on, and
                // an image that does not match this shape still falls through to the named refusal
                // below because the length-table/layout gate above is what admits it.
                probe.profile = NinSpcProfile::Smas;
                probe.percussionBaseZp = 0x5F;
                probe.percussionBase = aram[0x5F];
                probe.sfxPercussionBase = aram[0x39];
            }
        } else if (static_cast<std::uint32_t>(addrTable) + 62 == lenTable &&
                   lenTable + kRd1VcmdLengthTable.size() <= kAramSize &&
                   std::memcmp(aram.data() + lenTable, kRd1VcmdLengthTable.data(),
                               kRd1VcmdLengthTable.size()) == 0 &&
                   findPattern(aram, kPtnRd1VcmdFaFe) >= 0) {
            // ---- SUPER METROID (Nintendo RD1): the Standard law with four more commands ---------
            //
            // The address table is 31 words (62 bytes) from the length table instead of 27, and the
            // length table's own tail is $FB = 2 operand bytes, $FC/$FD/$FE = none. The $FA-$FE
            // handler block is what names the profile: another driver with 31 entries is refused by
            // name below rather than decoded by a near miss.
            const std::int32_t notes = findPattern(aram, kPtnDispatchNoteTables);
            const std::int32_t loader = findPattern(aram, kPtnSongLoader);
            if (notes < 0 || loader < 0) {
                probe.reason =
                    "an RD1 N-SPC driver whose note-table dispatch or song loader was not found";
                return probe;
            }
            probe.profile = NinSpcProfile::SuperMetroid;
            probe.percussionBaseZp = 0x5F;
            probe.percussionBase = aram[0x5F];
            probe.sfxPercussionBase = aram[0x39];
            // THE DRIVER'S OWN NOTE TABLES, from the addresses its dispatch code names. They are
            // NOT the canonical Standard set: the quantize table is 32 65 7F 98 B2 CB E5 FC and the
            // volume table 19 32 4C 65 72 7F 8C 98 A5 B2 BF CB D8 E5 F2 FC (what VGMTrans calls the
            // "Intelli" values), so assuming the Standard ones would mistime and mis-level every
            // note by up to two units in 256.
            const std::uint16_t quantizeTable = rd16(aram, static_cast<std::uint32_t>(notes) + 6);
            const std::uint16_t volumeTable = rd16(aram, static_cast<std::uint32_t>(notes) + 16);
            if (quantizeTable + 8 > kAramSize || volumeTable + 16 > kAramSize) {
                probe.reason = "an RD1 N-SPC driver whose note tables lie outside ARAM";
                return probe;
            }
            for (std::size_t i = 0; i < probe.durRateTable.size(); ++i) {
                probe.durRateTable[i] = aram[quantizeTable + i];
            }
            for (std::size_t i = 0; i < probe.volumeTable.size(); ++i) {
                probe.volumeTable[i] = aram[volumeTable + i];
            }
            probe.noteTablesFromAram = true;
            // THE ENGINE'S OWN SONG NUMBER AND SONG TABLE (see `NinSpcProbe::songNumberZp`).
            probe.songNumberZp = aram[static_cast<std::size_t>(loader) + 1];
            const std::uint16_t tableLow = rd16(aram, static_cast<std::uint32_t>(loader) + 9);
            const std::uint16_t tableHigh = rd16(aram, static_cast<std::uint32_t>(loader) + 5);
            if (tableHigh != tableLow + 1 || tableLow + 2 > kAramSize) {
                probe.reason = "an RD1 N-SPC driver whose song-table address pair is not consecutive";
                return probe;
            }
            probe.songTableAram = tableLow;
            // `mov !musicTempo+1,#$20` in the engine's track initialisation: 62.5 music ticks a
            // second before the stream's first `$E7`. Two of the 36 snapshots carry no `$E7` at all.
            probe.initialTempoOperand = 0x20;
        } else {
            probe.reason =
                "a non-canonical Standard N-SPC vcmd layout this build does not support";
            return probe;
        }

        const std::int32_t load = findPattern(aram, kPtnLoadInstrTableAddress);
        if (load < 0) {
            probe.reason = "the instrument-table load pattern was not found";
            return probe;
        }
        std::uint16_t table = static_cast<std::uint16_t>(
            aram[static_cast<std::size_t>(load) + 7] |
            (aram[static_cast<std::size_t>(load) + 10] << 8));
        // VGMTrans: a 0 first word means the table starts one slot in (Scanner.cpp:629-632). Super
        // Metroid's table is a FIXED base the handler adds to (`$6C00 + A*6`), so the adjustment
        // would move every row by one slot; measured, its first word is never $0000 (SRCN 0 with
        // ADSR1 $FF), so the rule is skipped for that profile rather than left to fire by accident.
        if (probe.profile != NinSpcProfile::SuperMetroid && table + 4 <= kAramSize &&
            rd16(aram, table) == 0) {
            table = static_cast<std::uint16_t>(table + 4);
        }
        probe.instrTableAram = table;
        probe.instrSlotBytes = 6;
        probe.vcmdLengthTableAram = lenTable;
        probe.firstVcmd = firstVcmd;
        probe.percussionStatusMin = kStandardStatus.percussionMin;
        probe.percussionStatusMax = kStandardStatus.percussionMax;
        if (!probe.noteTablesFromAram) {
            probe.volumeTable = kVolumeTableStandard;
            probe.durRateTable = kDurRateTableStandard;
        }
        probe.panTable = kPanTableStandard;
        return probe;
    }

    // ---- the Earlier (SMW) chain ----------------------------------------------------------------
    const std::int32_t jumpSmw = findPattern(aram, kPtnJumpToVcmdSmw);
    const std::int32_t lenSmw = findPattern(aram, kPtnReadVcmdLengthSmw);
    if (jumpSmw >= 0 && lenSmw >= 0) {
        // No SMW fixture exists in this tree; the reads follow VGMTrans Scanner.cpp:302-313 with
        // the first vcmd the readahead pattern names ($DA on SMW). Every claim here is [C] and
        // the tests SKIP until a fixture lands (docs/132 §6).
        // THE SONG-LIST INIT IS NOT REQUIRED. The playing song is located from the zero-page
        // cursor (the same locator the Quintet games use), so a driver whose init code uses a
        // shape VGMTrans's `ptnInitSectionPtrSMW` does not match is still readable — MEASURED on
        // the 100 Super Mario World rips of `I:/music work/spc/smw`: `jumpSMW`, `lenSMW` and
        // `loadSMW` hit at the same offsets in every file, and `initSMW` matched in none of the
        // first six. Requiring it refused the whole corpus.
        const std::uint8_t smwFirst = firstVcmd != 0 ? firstVcmd : 0xDA;
        const std::int32_t load = findPattern(aram, kPtnLoadInstrTableAddressSmw);
        if (load < 0) {
            probe.reason = "an Earlier-generation N-SPC driver whose instrument table was not found";
            return probe;
        }
        probe.profile = NinSpcProfile::Earlier;
        // THE LENGTH TABLE THE DRIVER ITSELF READS, exactly as Standard's probe does: VGMTrans's
        // `ptnReadVcmdLengthSMW` names it as `short(offset+9) + firstVoiceCmd`. A HAND-WRITTEN
        // width array is what refused 20 of the user's 100 Super Mario World rips with "unknown
        // vcmd $F9/$F4/$FF": those bytes are legal commands whose widths differ from the array.
        probe.firstVcmd = smwFirst;
        const std::uint16_t lenTable = static_cast<std::uint16_t>(
            rd16(aram, static_cast<std::uint32_t>(lenSmw) + 9) + smwFirst);
        probe.vcmdLengthTableAram = lenTable;
        probe.instrTableAram = static_cast<std::uint16_t>(
            aram[static_cast<std::size_t>(load) + 3] |
            (aram[static_cast<std::size_t>(load) + 6] << 8));
        probe.instrSlotBytes = 5;
        // THE PERCUSSION RECORD TABLE (2026-10-25 follow-up): a SECOND `MOV $14,$15` pointer build
        // appears in the driver's percussion handler (`8F lo 14 8F hi 15`) and points at the 6-byte
        // drum records. Accept it only when it sits above the melodic table at a whole-5-byte offset
        // (the melodic rows are 5-byte slots: the two tables are contiguous) and the records are
        // inside ARAM.
        {
            const std::int32_t perc = findPattern(aram, kPtnPercRecordPointerSmw);
            if (perc >= 0) {
                const std::uint16_t recordBase = static_cast<std::uint16_t>(
                    aram[static_cast<std::size_t>(perc) + 1] |
                    (aram[static_cast<std::size_t>(perc) + 4] << 8));
                if (recordBase > probe.instrTableAram && recordBase + 6 <= kAramSize &&
                    (recordBase - probe.instrTableAram) % 5 == 0) {
                    probe.percussionRecordAram = recordBase;
                    probe.percussionRecordBytes = 6;
                }
            }
        }
        probe.percussionStatusMin = kEarlierStatus.percussionMin;
        probe.percussionStatusMax = kEarlierStatus.percussionMax;
        probe.volumeTable = kVolumeTableEarlier;
        probe.durRateTable = kDurRateTableEarlier;
        probe.panTable = kPanTableStandard;
        (void)smwFirst;
        return probe;
    }

    probe.reason = "N-SPC dispatch code was found but neither the Standard nor the Earlier "
                   "dispatch pair matched";
    return probe;
}

// ---- the playing-song locator (docs/132 §2.2) --------------------------------------------------

namespace {

// A section pointer is real when the 16 bytes at the target read as eight track words that are
// either $0000 (inactive) or point into sane ARAM, with at least one active. This is the check
// that keeps the backward walk from running through sample data.
[[nodiscard]] bool looksLikeSection(std::span<const std::uint8_t> aram, std::uint16_t section) {
    if (section < 0x0100 || section + 16 > kAramSize) return false;
    int active = 0;
    for (int t = 0; t < 8; ++t) {
        const std::uint16_t w = rd16(aram, static_cast<std::uint16_t>(section + t * 2));
        if (w == 0x0000) continue;
        if (w < 0x0100 || w >= 0xfff0) return false;
        // A TRACK'S STREAM FOLLOWS ITS SECTION HEADER. This is the false-start filter that
        // Super Mario World's rips need: measured on "12a Athletic", a word in ordinary song data
        // reads as a section whose eight pointers are sample data and every one sits BELOW it.
        // (The four ActRaiser songs that appeared to regress under this rule did so because of a
        // width table being read with the wrong dialect convention at the same time — corrected;
        // the rule itself is clean on all 34 ActRaiser snapshots.)
        if (w <= section) return false;
        ++active;
    }
    // NOTE ON A FALSE START THAT IS NOT FILTERED HERE. Super Mario World "12a Athletic" resolves to
    // a word whose neighbours look like a section of sample-data pointers, so the backward walk
    // starts one step early and the first section desyncs. Two stricter forms were tried and both
    // cost MORE than they fixed — requiring every pointer above the header and requiring at least
    // one both rejected real sections (four ActRaiser songs regressed) — so the rule stays the
    // original word-shape check and the affected files are named in the gate's refusal list.
    return active > 0;
}

}  // namespace

namespace {

// A section pointer is real when ... (shared with the song-list scan below).
bool playlistLooksValid(std::span<const std::uint8_t> aram, std::uint16_t pl,
                        int& sectionCount) {
    sectionCount = 0;
    std::uint16_t at = pl;
    for (int guard = 0; guard < 40; ++guard) {
        if (at < 0x0100 || at + 2 > kAramSize) return false;
        const std::uint16_t w = rd16(aram, at);
        if (w == 0x0000) return sectionCount > 0;
        if (w <= 0x00ff) {
            const std::uint16_t dest = rd16(aram, at + 2);
            return sectionCount > 0 && (dest & 0x0100) != 0 && dest < 0xfff0;
        }
        if (!looksLikeSection(aram, w)) return false;
        ++sectionCount;
        at = static_cast<std::uint16_t>(at + 2);
    }
    return sectionCount > 0;
}

// THE SONG LIST, FOUND STRUCTURALLY (for captures whose cursor never started - the Super Mario
// World "Nintendo Logo" rip is taken on the boot screen with the whole soundtrack loaded and
// $40/$41 still zero). A song list is a run of >= 3 consecutive words each pointing at a valid
// playlist; the strongest run wins. This is the same data the driver walks; nothing is invented.
bool findSongListByStructure(std::span<const std::uint8_t> aram, std::uint16_t* listAddr) {
    std::uint16_t best = 0;
    int bestEntries = 0;
    for (std::uint32_t L = 0x0100; L + 2 <= kAramSize; L += 2) {
        int entries = 0;
        std::uint32_t at = L;
        for (int guard = 0; guard < 64; ++guard) {
            if (at + 2 > kAramSize) break;
            const std::uint16_t w = rd16(aram, at);
            if (w == 0x0000 || w <= 0x00ff) break;
            int sections = 0;
            if (!playlistLooksValid(aram, w, sections)) break;
            ++entries;
            at += 2;
        }
        if (entries > bestEntries) {
            bestEntries = entries;
            best = static_cast<std::uint16_t>(L);
            if (entries >= 8) break;  // a strong list; good enough
        }
    }
    if (bestEntries >= 3) {
        *listAddr = best;
        return true;
    }
    return false;
}

}  // namespace

bool locateNinSpcPlaylist(std::span<const std::uint8_t> aram, const NinSpcProbe& probe,
                          NinSpcPlaylist* out, std::string* reason) {
    out->items.clear();
    out->containsCursor = false;
    out->loopToIndex = 0xFFFFFFFF;
    std::uint16_t cursor = rd16(aram, probe.cursorZp);
    out->usedSongListFallback = false;

    // ---- THE ENGINE'S OWN SONG NUMBER, when the profile has one (Super Metroid) -----------------
    //
    // `loadNewMusicTrack` sets the tracker pointer to `[$songTableAram + song * 2]`, and the song
    // number is still in the driver's `cpuIo0_write` cell. That is the engine's own answer, and on
    // this driver it is the only correct one: the song table and the trackers share one ARAM region,
    // so the backward walk below steps into the table and reads table entries as sections. MEASURED
    // on `09 Wrecked Ship.spc` (real tracker $582C; the entries at $5828/$582A each pass the
    // eight-pointer section test) and on every other snapshot in the corpus.
    bool engineStart = false;
    std::uint32_t start = 0;
    if (probe.songTableAram != 0 && probe.songNumberZp != 0) {
        std::uint8_t song = aram[probe.songNumberZp];
        if (song == 0) {
            // NOTHING WAS PLAYING (measured on `92 Unused Jingle.spc`: song cell 0, cursor $FFFF).
            // The block's song table is still in ARAM, so its first song is the engine's own
            // "song 1" — named in the decode's diagnostics rather than presented as the capture.
            song = 1;
            out->usedSongListFallback = true;
        }
        const std::uint32_t entry = probe.songTableAram + 2u * song;
        if (entry + 2 <= kAramSize) {
            const std::uint16_t tracker = rd16(aram, entry);
            if (tracker >= 0x0100 && tracker < 0xfff0) {
                start = tracker;
                engineStart = true;
            }
        }
    }

    // The cursor walk may land past the section pointer on a Konami `0x0000` terminator (e.g.
    // TMNT4 `99 ''...''.spc` captures where `cursor` sits on section 0 right after `00 00`).
    if (probe.profile == NinSpcProfile::Konami && !engineStart &&
        cursor >= 0x0104 && cursor + 2 <= kAramSize &&
        rd16(aram, static_cast<std::uint16_t>(cursor - 2)) == 0x0000u &&
        looksLikeSection(aram, static_cast<std::uint16_t>(cursor + probe.konamiBaseAddress))) {
        const std::uint16_t prevEntry = static_cast<std::uint16_t>(cursor - 4);
        const std::uint16_t prevSec = rd16(aram, prevEntry);
        if (looksLikeSection(aram, static_cast<std::uint16_t>(prevSec + probe.konamiBaseAddress))) {
            cursor = prevEntry;
        }
    }

    if (!engineStart) {
        // A CURSOR OF $0 MEANS NO SONG WAS EVER STARTED (the Super Mario World "Nintendo Logo" rip is
        // taken on the boot screen with the whole soundtrack already uploaded). The capture still
        // holds the game's song list, so the locator falls back to its first entry instead of
        // refusing - the user's "the damn nintendo logo doesn't play".
        if (cursor < 0x0100) {
            std::uint16_t list = 0;
            if (findSongListByStructure(aram, &list)) {
                cursor = rd16(aram, list);
                out->usedSongListFallback = true;
            }
        }

        // ---- backward: the playlist start is the first entry the cursor's run can reach ---------
        //
        // From the cursor, the previous entry sits at -2 (a section word) or -4 (a jump: count word
        // at -4, destination word at -2). Both are validated; the first position where neither holds
        // is the start. The cursor itself must be a plausible entry address (even relative to the
        // run).
        start = cursor;
        for (int guard = 0; guard < 0x4000; ++guard) {
            const std::uint32_t p = start >= 0x0100 ? start - 2 : 0;
            const std::uint32_t q = start >= 0x0104 ? start - 4 : 0;
            bool stepped = false;
            if (p >= 0x0100 && p + 2 <= kAramSize) {
                const std::uint16_t w = rd16(aram, p);
                // THE SELF-REFERENCE GUARD. A word whose "section pointer" targets the very run we
                // are walking (ActRaiser 1: the song list's own entries validate as sections because
                // their words are section pointers too) is the PLAYLIST, not a section — stepping
                // there walks the walk. The measured case: "03 Descent", whose cursor $1204 sits one
                // entry into a playlist at $1202, with the song list's $1202 entry immediately below.
                if (w >= 0x0100 && w > start && looksLikeSection(aram, static_cast<std::uint16_t>(w))) {
                    start = p;
                    stepped = true;
                }
            }
            if (!stepped && q >= 0x0100 && q + 4 <= kAramSize) {
                const std::uint16_t count = rd16(aram, q);
                const std::uint16_t dest = rd16(aram, q + 2);
                // A jump word is <= $00FF and points somewhere sane; its destination is the word at
                // start-2, which must be a valid playlist position.
                if (count != 0 && count <= 0x00ff && (dest & 0x0100) != 0 && dest < 0xfff0 &&
                    dest <= start - 2) {
                    start = q;
                    stepped = true;
                }
            }
            if (!stepped) break;
        }
    }
    if (start < 0x0100 || start >= 0xfff0) {
        if (reason) {
            *reason = "the section cursor $" + std::to_string(cursor) +
                      " does not sit in any readable playlist";
        }
        return false;
    }

    // ---- forward: collect the entries ------------------------------------------------------------
    auto collectFrom = [&](std::uint16_t from) {
        out->items.clear();
        out->loopToIndex = 0xFFFFFFFF;
        out->containsCursor = false;
        std::uint16_t at = from;
        for (int guard = 0; guard < 256; ++guard) {
            if (at < 0x0100 || at + 2 > kAramSize) break;
            const std::uint16_t w = rd16(aram, at);
            NinSpcPlaylist::Item item;
            item.entryAram = at;
            item.startTick = -1;  // the locator does not know the timeline; the decoder stamps it
            if (w == 0x0000) {
                out->items.push_back(item);
                break;  // end of song
            }
            if (w <= 0x00ff) {
                item.jumpCount = w;
                item.jumpDest = rd16(aram, at + 2);
                out->items.push_back(item);
                if (at + 4 > kAramSize) break;
                // The jump is the playlist's last entry; record the resume index when the
                // destination is inside this same playlist.
                if (item.jumpDest >= from && item.jumpDest <= at) {
                    out->loopToIndex = (item.jumpDest - from) / 2;
                }
                at = static_cast<std::uint16_t>(at + 4);
                break;  // a jump consumes the tail; the playlist ends here
            }
            item.sectionAram = w;
            out->items.push_back(item);
            if (at == cursor) out->containsCursor = true;
            at = static_cast<std::uint16_t>(at + 2);
        }
    };
    collectFrom(static_cast<std::uint16_t>(start));

    // THE JUMP DESTINATION CAN PROVE THE BACKWARD WALK STOPPED ONE ENTRY LATE.
    //
    // A looping playlist's jump names the position playback resumes from, and when that position
    // lies BEFORE the first entry this walk collected, the collected list is missing entries: the
    // backward step refused a genuine section because the self-reference guard requires the
    // candidate section to sit ABOVE the playlist (`w > start`), which real song data need not do.
    // MEASURED (2026-10-25 audit): Super Mario World "37b Cast List (Looped)" cursor $161E, jump
    // $FF -> $161C. The entry at $161C is section $152C, whose tracks live below the playlist, so
    // the walk kept $161E, dropped the intro section AND reported no loop point
    // (loopToIndex = none). Extending to the destination and re-walking recovers both.
    //
    // The extension is only taken when EVERY skipped word is itself a valid section pointer - i.e.
    // the destination really is a playlist position of this playlist, not an unrelated address.
    // A profile whose start came from the ENGINE'S OWN SONG NUMBER does not take it: that start is
    // the driver's own answer, and this extension would walk it backwards into the song table.
    if (!engineStart && !out->items.empty()) {
        for (const NinSpcPlaylist::Item& item : out->items) {
            if (item.jumpCount == 0 || item.jumpDest >= start || item.jumpDest < 0x0100) continue;
            if ((start - item.jumpDest) % 2 != 0) break;
            bool allEntries = true;
            for (std::uint32_t entry = item.jumpDest; entry < start; entry += 2) {
                const std::uint16_t w = rd16(aram, entry);
                if (w < 0x0100 || !looksLikeSection(aram, w)) {
                    allEntries = false;
                    break;
                }
            }
            if (!allEntries) break;
            start = item.jumpDest;
            collectFrom(static_cast<std::uint16_t>(start));
            break;
        }
    }
    out->containsCursor = false;
    for (const auto& item : out->items) {
        if (item.entryAram == cursor) out->containsCursor = true;
    }
    out->startAram = static_cast<std::uint16_t>(start);
    out->cursorAram = cursor;
    if (out->items.empty() || out->items.front().sectionAram == 0) {
        if (reason) {
            *reason = "the playlist at $" + std::to_string(start) + " holds no section";
        }
        return false;
    }
    return true;
}

// ---- the decoder -------------------------------------------------------------------------------

namespace {

struct TrackState {
    std::uint8_t duration = 1;    // the note-param span, in ticks (the reference's own default)
    std::uint8_t rateIndex = 7;   // the duration-rate table index (max = full length)
    std::uint8_t velIndex = 15;   // the velocity table index
    std::uint8_t tuning = 0;      // per-track fine tuning ($F4), in 1/256 semitone
    int transpose = 0;            // per-track, folded into keys
    bool alive = false;
};

// VGMTrans's sounded-length law (docs/132 §2.3).
[[nodiscard]] int soundedTicks(const TrackState& st, const NinSpcProbe& probe) {
    const int span = st.duration;
    const int rate = probe.durRateTable[st.rateIndex & 7];
    int sounded = (span * rate) >> 8;
    sounded = std::clamp(sounded, 1, std::max(1, span - 2));
    return sounded;
}

struct DecodeError {
    std::string detail;
};

// One section's eight slots, decoded with the caller's persistent state. Events land in
// `events[slot]` with LOCAL ticks (0 at the section start); the caller shifts them.
struct SectionEvents {
    std::array<std::vector<Event>, 8> bySlot{};
    std::size_t unknownSkips = 0;
    std::vector<Event>& operator[](std::size_t i) { return bySlot[i]; }
    const std::vector<Event>& operator[](std::size_t i) const { return bySlot[i]; }
    std::size_t size() const { return bySlot.size(); }
};

[[nodiscard]] base::Result<SectionEvents> decodeSection(std::span<const std::uint8_t> aram,
                                                        const NinSpcProbe& probe,
                                                        const StatusLayout& status,
                                                        std::uint16_t sectionAram,
                                                        std::array<TrackState, 8>& state,
                                                        int& globalTranspose,
                                                        const NinSpcDecodeOptions& options) {
    SectionEvents out;
    std::size_t unknownSkips = 0;
    for (int slot = 0; slot < 8; ++slot) {
        const std::uint16_t ptr = rd16(aram, static_cast<std::uint16_t>(sectionAram + slot * 2));
        if ((ptr & 0xff00) == 0) continue;  // inactive slot
        TrackState& st = state[slot];
        st.alive = true;
        std::vector<Event>& events = out[static_cast<std::size_t>(slot)];
        std::uint32_t at = ptr;
        std::int32_t tick = 0;
        // The driver's pattern-loop state: ONE level, exactly like the hardware (the return
        // address and count are single zero-page cells).
        std::uint16_t loopReturn = 0;
        std::uint16_t loopStart = 0;
        int loopCount = 0;
        // Konami N-SPC inline repeat loop ($E5 start / $E6 end with times, volDelta, pitchDelta).
        std::uint32_t konamiLoopStart = 0;
        int konamiLoopCount = 0;
        int konamiLoopPitch256 = 0;
        int konamiLoopVol = 0;
        int lastEmittedKonamiFine = 0;
        const bool isKonami = probe.profile == NinSpcProfile::Konami;
        const std::uint16_t konamiBase = isKonami ? probe.konamiBaseAddress : 0;
        // THE LAST FEW EVENTS, for the refusal message. A desync is diagnosed by what PRECEDED the
        // unknown byte: the widths that moved the cursor are the candidates, and a bare "unknown
        // vcmd at $XXXX" cannot say which one. The ring travels in the error text.
        std::array<std::string, 6> walk;
        std::size_t walkCount = 0;
        auto noteWalk = [&](std::uint32_t addr, std::uint8_t byte, int width) {
            char line[32];
            std::snprintf(line, sizeof(line), "$%04X:%02X+%d", addr, byte, width);
            walk[walkCount % walk.size()] = line;
            ++walkCount;
        };
        auto walkText = [&]() {
            std::string out;
            const std::size_t shown = std::min<std::size_t>(walkCount, walk.size());
            for (std::size_t i = 0; i < shown; ++i) {
                const std::size_t index = (walkCount - shown + i) % walk.size();
                if (!out.empty()) out += " ";
                out += walk[index];
            }
            return out;
        };

        auto push = [&](std::uint32_t opAt, std::uint8_t opcode, Category cat, const char* mnemonic,
                        std::initializer_list<std::uint8_t> raw, std::int32_t deltaTicks,
                        int key, std::int32_t span, std::int32_t sounded) {
            (void)span;  // the caller's span is already carried by deltaTicks at the note site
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
            } else if (e.operandBytes == 2) {
                e.operand = e.raw[0] | (e.raw[1] << 8);
            } else if (e.operandBytes == 3) {
                e.operand = e.raw[0] | (e.raw[1] << 8);
            }
            e.deltaTime = deltaTicks;
            e.duration = sounded;
            e.key = key;
            events.push_back(e);
            tick += deltaTicks;
        };

        while (events.size() < options.maxTrackEvents) {
            if (at >= kAramSize) {
                return base::Result<SectionEvents>{ {}, base::Error{
                    base::Code::TrackOutOfRange,
                    "track " + std::to_string(slot + 1) + " ran past ARAM at $" +
                        std::to_string(at)}};
            }
            const std::uint32_t opAt = at;
            const std::uint8_t op = aram[at];
            ++at;

            if (op == 0x00) {
                // END: the pattern's last pass returns to the call site; otherwise the track ends.
                if (loopCount > 0) {
                    --loopCount;
                    at = loopCount > 0 ? loopStart : loopReturn;
                    // The pass boundary is an execution fact, not a source byte; nothing lands.
                    continue;
                }
                push(opAt, 0x00, Category::End, "End", {}, 0, -1, 0, 0);
                break;
            }
            if (op < 0x80) {
                // NOTE PARAM: the stateful duration (+ optional rate/velocity) byte. The range is
                // $01-$7F — VGMTrans's `noteMin` bound — NOT "everything below the tie byte",
                // which would swallow the whole $80-$C7 note range and desync every track.
                const std::uint8_t duration = op;
                if (at < kAramSize && aram[at] <= 0x7f) {
                    const std::uint8_t qv = aram[at++];
                    st.rateIndex = (qv >> 4) & 7;
                    st.velIndex = qv & 15;
                    push(opAt, op, Category::Control, "NoteParam", {qv}, 0, -1, duration, 0);
                } else {
                    push(opAt, op, Category::Control, "NoteParam", {}, 0, -1, duration, 0);
                }
                st.duration = duration;
                continue;
            }
            if (op <= status.noteMax) {
                int coarseShift = 0;
                if (isKonami) {
                    const int combinedFine256 = static_cast<int>(st.tuning) + konamiLoopPitch256;
                    coarseShift = combinedFine256 >= 0
                                      ? (combinedFine256 / 256)
                                      : -(((-combinedFine256) + 255) / 256);
                    const int effFine = combinedFine256 - coarseShift * 256;
                    if (effFine != lastEmittedKonamiFine) {
                        push(opAt, static_cast<std::uint8_t>(status.vcmdBase + 0x14),
                             Category::Control, "Tuning",
                             {static_cast<std::uint8_t>(effFine)}, 0, -1, 0, 0);
                        lastEmittedKonamiFine = effFine;
                    }
                }
                const int noteKey = 24 + (op - 0x80) + st.transpose + globalTranspose + coarseShift;
                const int span = st.duration;
                const int sounded = soundedTicks(st, probe);
                noteWalk(opAt, op, 0);
                push(opAt, op, Category::Note, "Note", {}, span, std::clamp(noteKey, 0, 191), span,
                     sounded);
                continue;
            }
            if (op == status.tie) {
                const int span = st.duration;
                noteWalk(opAt, op, 0);
                push(opAt, op, Category::Tie, "Tie", {}, span, -1, span, soundedTicks(st, probe));
                continue;
            }
            if (op == status.rest) {
                push(opAt, op, Category::Rest, "Rest", {}, st.duration, -1, 0, 0);
                continue;
            }
            // THE EARLIER DIALECT'S WIDER REST RANGE, $C8-$CF.
            //
            // The reference's status layout only names `noteMax + 2` as the rest ($C7 for Earlier,
            // NinSnesProfile.cpp:118-119), but the SMW driver's own dispatch treats EVERY byte in
            // $C6..$CF as a silent, full-duration event: `HandleVCmd` (bank_0E.asm:131-136) returns
            // without keying for `CMP A,#$C6; BCC note` .. `CMP A,#$D0; BCS percussion`, and the
            // caller then arms the duration counter from the note-param byte (bank_0E.asm:1079-1093),
            // so each one delays exactly one note duration. SnesLab's N-SPC/Prototype page states the
            // same: "$C6 Tie, $C7-$CF Rest". The shipped decode dropped $C8-$CF as a ZERO-TIME
            // unknown skip, which pulled every later event on that track earlier by one duration per
            // byte (measured: 06 Forest of Illusion, 8 x $CF, 25 ticks of timeline lost; they were
            // also the ONLY "unmapped Earlier vcmd" skips left in the 64-file SMW corpus).
            if (probe.profile == NinSpcProfile::Earlier && op > status.tie && op < status.percussionMin) {
                push(opAt, op, Category::Rest, "Rest", {}, st.duration, -1, 0, 0);
                continue;
            }
            if (op >= status.percussionMin && op <= status.percussionMax) {
                const int slotIndex = op - status.percussionMin;
                const int span = st.duration;
                const int sounded = soundedTicks(st, probe);
                // DRUM KEYS: the driver's own pitch law, measured (2026-10-25 follow-up, the user's
                // "SPC: the crash plays an octave too high"). The percussion path sets Y=$A4 and then
                // `mov A,Y; and A,#$7F; adc A,$50; adc A,$02F0+X` — i.e. the pitch class is 0x24 (36)
                // plus the transposes, NOT 60+slot: the slot only selects the instrument. VGMTrans's
                // own note index is the same number (0x24 + logical - percussionBase = 36 + slot for
                // the Earlier dialect; Standard adds the 12-slot BGM base, 48 + slot). The shipped
                // decode used 60 + slot, which played every drum 12 semitones sharp on Standard (the
                // crash cymbal case) and is the wrong relation on Earlier too. The bank's drum rows
                // use the SAME base as their natural key, so the row sounds at its recorded rate.
                const int percussionKeyBase =
                    (probe.profile == NinSpcProfile::Earlier ||
                     probe.profile == NinSpcProfile::SuperMetroid) ? 36 : 48;
                noteWalk(opAt, op, 0);
                push(opAt, op, Category::Note, "Percussion", {}, span,
                     percussionKeyBase + slotIndex, span, sounded);
                continue;
            }

            // ---- vcmds ------------------------------------------------------------------------------
            const std::uint8_t v = op - status.vcmdBase;
            std::uint8_t o[3] = {0, 0, 0};
            auto readOperands = [&](int n) -> bool {
                for (int i = 0; i < n; ++i) {
                    if (at >= kAramSize) return false;
                    o[i] = aram[at++];
                }
                return true;
            };
            // Operand widths. Standard's table is the one the probe verified byte for byte;
            // Earlier's comes from `applyEarlierSeqDialect` (docs/132 §2.6): $DA program change
            // through $F2 echo-volume fade, 25 commands, and NOT the same widths.
            static constexpr std::array<std::uint8_t, 25> kEarlierWidths = {
                1, 1, 2, 3, 3, 0, 1, 2, 1, 2, 1, 3, 0, 1, 2, 3, 1, 3, 3, 0, 1, 3, 0, 3, 3};
            static constexpr std::array<std::uint8_t, 27> kStandardWidths = kStandardVcmdLengthTable;
            const bool earlier = probe.profile == NinSpcProfile::Earlier;
            // SUPER METROID'S 31-ENTRY TABLE: the canonical 27 plus $FB (2 operand bytes) and
            // $FC/$FD/$FE (none). The probe verified it byte for byte against the snapshot's own
            // table, so this is the driver's table and not a hand-written guess.
            const bool rd1 = probe.profile == NinSpcProfile::SuperMetroid;
            auto canonical = earlier ? std::span<const std::uint8_t>(kEarlierWidths)
                                     : (rd1 ? std::span<const std::uint8_t>(kRd1VcmdLengthTable)
                                            : (isKonami
                                                   ? std::span<const std::uint8_t>(
                                                         kKonamiVcmdLengthTableFull)
                                                   : std::span<const std::uint8_t>(
                                                         kStandardWidths)));
            // The driver's table wins when the probe located it: it is what the hardware reads.
            std::span<const std::uint8_t> driverWidths;
            if (probe.vcmdLengthTableAram != 0 &&
                probe.vcmdLengthTableAram + 0x40 <= kAramSize) {
                driverWidths = aram.subspan(probe.vcmdLengthTableAram, 0x40);
            }
            const auto widthOf = [&](std::size_t index) -> int {
                // THE CANONICAL TABLE FOR THE PROFILE. The driver's own table is recorded in the
                // probe (and its Standard form is verified byte-equal), but reading it as the
                // authority at decode time cost more than it bought: Super Mario World's is
                // `02 02 03 04 04 ...` (WHOLE instruction lengths, so the operand count is one
                // less), and using it without that conversion dropped the corpus from 61 of 66 to
                // 38. The corrected Earlier table below matches it entry for entry once converted
                // ($ED takes no operand), so the canonical set IS the driver's table.
                return index < canonical.size() ? canonical[index] : -1;
            };
            if (widthOf(v) < 0) {
                // $F3-$FF IS OUTSIDE THE EARLIER DIALECT'S COMMAND SPACE. The driver's own length
                // table (VCmdLens, ARAM $0FC2 = the probe's `vcmdLengthTableAram`) has 25 entries
                // for $DA-$F2 only; the two commands it does space for but cannot execute are $DD
                // and $ED, both `dw $0000` in its jump table (VCmdPtrs, bank_0E.asm:1510-1535).
                // $DD is the generic Earlier pitch slide (VGMTrans keeps it mapped) and $ED the
                // unreachable pitch-envelope-off (decoded as Unassigned below).
                //
                // An Earlier byte beyond $F2 is a stream this profile cannot interpret. The skip is
                // ONE byte and COUNTED, which is deliberately less destructive than the oracle: an
                // unmapped status byte ENDS the track in VGMTrans (`readEvent` sets
                // continueReading=false, NinSnesSeq.cpp:1005-1011). MEASURED, 2026-10-25 audit: the
                // 64 decodable Super Mario World snapshots contain ZERO such bytes; the "unmapped
                // Earlier vcmd" skips the old gate reported were the $C8-$CF REST range decoded as
                // unknown (fixed above), so this branch is a guard, not a measured corpus event.
                // STANDARD still refuses: its map is complete, so a byte outside it means the
                // profile itself is wrong.
                if (earlier) {
                    ++unknownSkips;
                    push(opAt, op, Category::Unknown, "Unknown", {}, 0, -1, 0, 0);
                    continue;
                }
                char hex[8];
                std::snprintf(hex, sizeof(hex), "%02X", op);
                return base::Result<SectionEvents>{ {}, base::Error{
                    base::Code::UndefinedOpcode,
                    "track " + std::to_string(slot + 1) + ": unknown vcmd $" + hex + " at $" +
                        std::to_string(opAt) + " (walk: " + walkText() + ")"}};
            }
            const int width = widthOf(v);
            if (width >= 0) noteWalk(opAt, op, width);
            if (!readOperands(width)) {
                return base::Result<SectionEvents>{ {}, base::Error{
                    base::Code::TrackOutOfRange,
                    "track " + std::to_string(slot + 1) + ": vcmd operands ran past ARAM"}};
            }
            if (earlier) {
                // THE EARLIER DIALECT'S OWN COMMAND MEANINGS (docs/132 §2.6, VGMTrans
                // `applyEarlierSeqDialect`). The slot numbers are NOT Standard's: $DD is the
                // PITCH SLIDE here (Standard's $F9), $E4 is the GLOBAL transpose (Standard's
                // $E9), and vibrato/echo sit at different slots. Everything that differs is
                // named in the mnemonic, so the bridge and the writer read the same events.
                switch (v) {
                    case 0x00: push(opAt, op, Category::Control, "ProgramChange", {o[0]}, 0, -1, 0, 0); break;
                    case 0x01: push(opAt, op, Category::Control, "Pan", {o[0]}, 0, -1, 0, 0); break;
                    case 0x02: push(opAt, op, Category::Control, "PanFade", {o[0], o[1]}, 0, -1, 0, 0); break;
                    case 0x03: push(opAt, op, Category::Control, "PitchSlide", {o[0], o[1], o[2]}, 0, -1, 0, 0); break;
                    case 0x04: push(opAt, op, Category::Control, "VibratoOn", {o[0], o[1], o[2]}, 0, -1, 0, 0); break;
                    case 0x05: push(opAt, op, Category::Control, "VibratoOff", {}, 0, -1, 0, 0); break;
                    case 0x06: push(opAt, op, Category::Control, "MasterVolume", {o[0]}, 0, -1, 0, 0); break;
                    case 0x07: push(opAt, op, Category::Control, "MasterVolumeFade", {o[0], o[1]}, 0, -1, 0, 0); break;
                    case 0x08: push(opAt, op, Category::Tempo, "Tempo", {o[0]}, 0, -1, 0, 0); break;
                    case 0x09: push(opAt, op, Category::Tempo, "TempoFade", {o[0], o[1]}, 0, -1, 0, 0); break;
                    case 0x0a:
                        globalTranspose = static_cast<std::int8_t>(o[0]);
                        push(opAt, op, Category::Control, "GlobalTranspose", {o[0]}, 0, -1, 0, 0);
                        break;
                    case 0x0b: push(opAt, op, Category::Control, "TremoloOn", {o[0], o[1], o[2]}, 0, -1, 0, 0); break;
                    case 0x0c: push(opAt, op, Category::Control, "TremoloOff", {}, 0, -1, 0, 0); break;
                    case 0x0d: push(opAt, op, Category::Control, "Volume", {o[0]}, 0, -1, 0, 0); break;
                    case 0x0e: push(opAt, op, Category::Control, "VolumeFade", {o[0], o[1]}, 0, -1, 0, 0); break;
                    case 0x0f: {
                        const std::uint16_t dest = static_cast<std::uint16_t>(o[0] | (o[1] << 8));
                        loopReturn = static_cast<std::uint16_t>(at);
                        loopStart = dest;
                        loopCount = o[2];
                        push(opAt, op, Category::Loop, "Call", {o[0], o[1], o[2]}, 0, -1, 0, 0);
                        at = dest;
                        break;
                    }
                    case 0x10: push(opAt, op, Category::Control, "VibratoFade", {o[0]}, 0, -1, 0, 0); break;
                    case 0x11: push(opAt, op, Category::Control, "PitchEnvelopeTo", {o[0], o[1], o[2]}, 0, -1, 0, 0); break;
                    case 0x12: push(opAt, op, Category::Control, "PitchEnvelopeFrom", {o[0], o[1], o[2]}, 0, -1, 0, 0); break;
                    case 0x13:
                        // $ED: this dialect's own length table gives it NO operand (measured —
                        // the hand table's phantom byte desynced streams), and VGMTrans leaves
                        // the slot unassigned. A zero-operand event lands; NOTHING is invented.
                        push(opAt, op, Category::Control, "Unassigned", {}, 0, -1, 0, 0);
                        break;
                    case 0x14: push(opAt, op, Category::Control, "Tuning", {o[0]}, 0, -1, 0, 0); break;
                    case 0x15: push(opAt, op, Category::Control, "EchoOn", {o[0], o[1], o[2]}, 0, -1, 0, 0); break;
                    case 0x16: push(opAt, op, Category::Control, "EchoOff", {}, 0, -1, 0, 0); break;
                    case 0x17: push(opAt, op, Category::Control, "EchoParam", {o[0], o[1], o[2]}, 0, -1, 0, 0); break;
                    case 0x18: push(opAt, op, Category::Control, "EchoVolumeFade", {o[0], o[1], o[2]}, 0, -1, 0, 0); break;
                    default:
                        // UNREACHABLE BY CONSTRUCTION: every v < kEarlierWidths.size() has a case
                        // above, and v >= that size was handled by the width guard. Kept as a
                        // refusal so a future table edit cannot silently fall through.
                        ++unknownSkips;
                        push(opAt, op, Category::Unknown, "Unknown", {}, 0, -1, 0, 0);
                        break;
                }
                continue;
            }
            switch (v) {
                case 0x00:  // program change
                    push(opAt, op, Category::Control, "ProgramChange", {o[0]}, 0, -1, 0, 0);
                    break;
                case 0x01:  // pan
                    push(opAt, op, Category::Control, "Pan", {o[0]}, 0, -1, 0, 0);
                    break;
                case 0x02:  // pan fade
                    push(opAt, op, Category::Control, "PanFade", {o[0], o[1]}, 0, -1, 0, 0);
                    break;
                case 0x03:  // vibrato on
                    push(opAt, op, Category::Control, "VibratoOn", {o[0], o[1], o[2]}, 0, -1, 0, 0);
                    break;
                case 0x04:  // vibrato off (Konami: 2-byte unknown)
                    if (isKonami) {
                        push(opAt, op, Category::Control, "KonamiUnknownE4", {o[0], o[1]}, 0, -1,
                             0, 0);
                    } else {
                        push(opAt, op, Category::Control, "VibratoOff", {}, 0, -1, 0, 0);
                    }
                    break;
                case 0x05:  // master volume (Konami: 0-byte LoopStart)
                    if (isKonami) {
                        konamiLoopStart = at;
                        konamiLoopCount = 0;
                        konamiLoopPitch256 = 0;
                        konamiLoopVol = 0;
                        push(opAt, op, Category::Loop, "KonamiLoopStart", {}, 0, -1, 0, 0);
                    } else {
                        push(opAt, op, Category::Control, "MasterVolume", {o[0]}, 0, -1, 0, 0);
                    }
                    break;
                case 0x06:  // master volume fade (Konami: 3-byte LoopEnd [times, volDelta, pitchDelta])
                    if (isKonami) {
                        const int times = o[0];
                        push(opAt, op, Category::Loop, "KonamiLoopEnd", {o[0], o[1], o[2]}, 0, -1,
                             0, 0);
                        if (times == 0) {
                            // Infinite loop inside track: stop unrolling so the decoder terminates.
                            push(at, 0x00, Category::End, "End", {}, 0, -1, 0, 0);
                            at = kAramSize;
                            return base::Result<SectionEvents>{std::move(out), base::Error{}};
                        }
                        if (konamiLoopStart != 0) {
                            ++konamiLoopCount;
                            if (konamiLoopCount < times) {
                                konamiLoopVol += static_cast<int>(static_cast<std::int8_t>(o[1]));
                                konamiLoopPitch256 +=
                                    static_cast<int>(static_cast<std::int8_t>(o[2])) * 16;
                                (void)konamiLoopVol;
                                at = konamiLoopStart;
                            } else {
                                konamiLoopCount = 0;
                                konamiLoopPitch256 = 0;
                                konamiLoopVol = 0;
                                if (lastEmittedKonamiFine != static_cast<int>(st.tuning)) {
                                    push(opAt, static_cast<std::uint8_t>(status.vcmdBase + 0x14),
                                         Category::Control, "Tuning", {st.tuning}, 0, -1, 0, 0);
                                    lastEmittedKonamiFine = static_cast<int>(st.tuning);
                                }
                            }
                        }
                    } else {
                        push(opAt, op, Category::Control, "MasterVolumeFade", {o[0], o[1]}, 0, -1,
                             0, 0);
                    }
                    break;
                case 0x07:  // tempo
                    push(opAt, op, Category::Tempo, "Tempo", {o[0]}, 0, -1, 0, 0);
                    break;
                case 0x08:  // tempo fade (Konami: 2-byte nop)
                    if (isKonami) {
                        push(opAt, op, Category::Control, "KonamiNop", {o[0], o[1]}, 0, -1, 0, 0);
                    } else {
                        push(opAt, op, Category::Tempo, "TempoFade", {o[0], o[1]}, 0, -1, 0, 0);
                    }
                    break;
                case 0x09:  // global transpose (Konami: 1-byte nop)
                    if (isKonami) {
                        push(opAt, op, Category::Control, "KonamiNop", {o[0]}, 0, -1, 0, 0);
                        break;
                    }
                    // THE COMMAND TAKES EFFECT AT ITS OWN POSITION, as on the driver: the A1/A2
                    // `$E9` handler is `mov $50,A` (A1 driver $08CE; A2 $0989), and the note
                    // handler reads it per note (`adc A,$50` at A1 $04DA), so notes AFTER the
                    // command on any voice are transposed and notes before it are not.
                    globalTranspose = static_cast<std::int8_t>(o[0]);
                    push(opAt, op, Category::Control, "GlobalTranspose", {o[0]}, 0, -1, 0, 0);
                    break;
                case 0x0a:  // transpose (per track; Earlier has no such vcmd — its $0A is vibrato fade)
                    if (probe.profile == NinSpcProfile::Earlier) {
                        push(opAt, op, Category::Control, "VibratoFade", {o[0]}, 0, -1, 0, 0);
                    } else {
                        st.transpose = static_cast<std::int8_t>(o[0]);
                        push(opAt, op, Category::Control, "Transpose", {o[0]}, 0, -1, 0, 0);
                    }
                    break;
                case 0x0b:  // tremolo on
                    push(opAt, op, Category::Control, "TremoloOn", {o[0], o[1], o[2]}, 0, -1, 0, 0);
                    break;
                case 0x0c:  // tremolo off
                    push(opAt, op, Category::Control, "TremoloOff", {}, 0, -1, 0, 0);
                    break;
                case 0x0d:  // volume
                    push(opAt, op, Category::Control, "Volume", {o[0]}, 0, -1, 0, 0);
                    break;
                case 0x0e:  // volume fade
                    push(opAt, op, Category::Control, "VolumeFade", {o[0], o[1]}, 0, -1, 0, 0);
                    break;
                case 0x0f: {  // call: the pattern loop
                    const std::uint16_t rawDest =
                        static_cast<std::uint16_t>(o[0] | (o[1] << 8));
                    const std::uint16_t dest = static_cast<std::uint16_t>(rawDest + konamiBase);
                    const int times = o[2];
                    loopReturn = static_cast<std::uint16_t>(at);
                    loopStart = dest;
                    loopCount = times;
                    push(opAt, op, Category::Loop, "Call", {o[0], o[1], o[2]}, 0, -1, 0, 0);
                    at = dest;
                    break;
                }
                case 0x10:  // vibrato fade (Standard); Earlier: pitch slide lives at $DD
                    push(opAt, op, Category::Control, "VibratoFade", {o[0]}, 0, -1, 0, 0);
                    break;
                case 0x11:  // pitch envelope (to)
                    push(opAt, op, Category::Control, "PitchEnvelopeTo", {o[0], o[1], o[2]}, 0, -1, 0, 0);
                    break;
                case 0x12:  // pitch envelope (from)
                    push(opAt, op, Category::Control, "PitchEnvelopeFrom", {o[0], o[1], o[2]}, 0, -1, 0, 0);
                    break;
                case 0x13:  // pitch envelope off (Standard only)
                    push(opAt, op, Category::Control, "PitchEnvelopeOff", {}, 0, -1, 0, 0);
                    break;
                case 0x14:  // tuning (Standard); Earlier: echo on lives at $EF
                    st.tuning = o[0];
                    if (isKonami) lastEmittedKonamiFine = static_cast<int>(o[0]);
                    push(opAt, op, Category::Control, "Tuning", {o[0]}, 0, -1, 0, 0);
                    break;
                case 0x15:  // echo on (Standard); Earlier: echo off; Konami: unknown 3B
                    if (isKonami) {
                        push(opAt, op, Category::Control, "KonamiUnknown", {o[0], o[1], o[2]}, 0, -1, 0, 0);
                    } else {
                        push(opAt, op, Category::Control, "EchoOn", {o[0], o[1], o[2]}, 0, -1, 0, 0);
                    }
                    break;
                case 0x16:  // echo off (Standard); Earlier: echo parameters; Konami: unknown 1B
                    if (isKonami) {
                        push(opAt, op, Category::Control, "KonamiUnknown", {o[0]}, 0, -1, 0, 0);
                    } else {
                        push(opAt, op, Category::Control, "EchoOff", {}, 0, -1, 0, 0);
                    }
                    break;
                case 0x17:  // echo parameters (Standard); Earlier: echo volume fade; Konami: unknown 3B
                    if (isKonami) {
                        push(opAt, op, Category::Control, "KonamiUnknown", {o[0], o[1], o[2]}, 0, -1, 0, 0);
                    } else {
                        push(opAt, op, Category::Control, "EchoParam", {o[0], o[1], o[2]}, 0, -1, 0, 0);
                    }
                    break;
                case 0x18:  // echo volume fade (Standard); Konami: unknown 3B
                    if (isKonami) {
                        push(opAt, op, Category::Control, "KonamiUnknown", {o[0], o[1], o[2]}, 0, -1, 0, 0);
                    } else {
                        push(opAt, op, Category::Control, "EchoVolumeFade", {o[0], o[1], o[2]}, 0, -1, 0, 0);
                    }
                    break;
                case 0x19:  // pitch slide (Standard)
                    push(opAt, op, Category::Control, "PitchSlide", {o[0], o[1], o[2]}, 0, -1, 0, 0);
                    break;
                case 0x1a:  // percussion patch base (Standard)
                    push(opAt, op, Category::Control, "PercussionBase", {o[0]}, 0, -1, 0, 0);
                    break;
                case 0x1b:  // $FB: RD1 skips 2B; Konami is 3B ADSR/GAIN [adsr1, adsr2, gain]
                case 0x1c:  // $FC: RD1 skips; Konami nop
                case 0x1d:  // $FD: RD1 stops SFX; Konami nop
                case 0x1e:  // $FE: RD1 resumes SFX; Konami nop
                    if (isKonami) {
                        if (v == 0x1b) {
                            push(opAt, op, Category::Control, "KonamiAdsrAndGain",
                                 {o[0], o[1], o[2]}, 0, -1, 0, 0);
                        } else {
                            push(opAt, op, Category::Control, "KonamiNop", {}, 0, -1, 0, 0);
                        }
                        break;
                    }
                    if (rd1) {
                        // THE DRIVER'S FOUR EXTRA COMMANDS. They are MAPPED commands, so they are
                        // NAMED and not counted as unknown skips: the playlist-start validation reads
                        // that count as "this is data, not a playlist". Every one of them is
                        // documented in the engine source as unused by any Super Metroid track, so
                        // what matters here is that the stream stays in sync.
                        const char* name = v == 0x1b ? "SkipBytes"
                                           : v == 0x1c ? "SkipNewNotes"
                                           : v == 0x1d ? "StopSfxAndNotes"
                                                       : "ResumeSfxAndNotes";
                        if (v == 0x1b) {
                            push(opAt, op, Category::Control, name, {o[0], o[1]}, 0, -1, 0, 0);
                        } else {
                            push(opAt, op, Category::Control, name, {}, 0, -1, 0, 0);
                        }
                        break;
                    }
                    return base::Result<SectionEvents>{ {}, base::Error{
                        base::Code::UndefinedOpcode,
                        "track " + std::to_string(slot + 1) + ": vcmd slot $" +
                            std::to_string(v) + " is not part of this profile's command set"}};
                default:
                    return base::Result<SectionEvents>{ {}, base::Error{
                        base::Code::UndefinedOpcode,
                        "track " + std::to_string(slot + 1) + ": vcmd slot $" +
                            std::to_string(v) + " is not part of this profile's command set"}};
            }
        }
        if (events.size() >= options.maxTrackEvents) {
            return base::Result<SectionEvents>{
                {}, base::Error{base::Code::TrackOutOfRange,
                                "track " + std::to_string(slot + 1) +
                                    " exceeded the event budget; the walk was refused rather "
                                    "than truncated"}};
        }
    }
    // THE SKIP COUNT MUST REACH THE CALLER: it is the diagnostics line below AND the signal the
    // playlist-start validation reads (a located playlist whose leading "sections" decode with
    // unmapped bytes is data, not a playlist). Without this assignment both were silently dead.
    out.unknownSkips = unknownSkips;
    return base::Result<SectionEvents>{std::move(out), base::Error{}};
}

}  // namespace

base::Result<NinSpcSong> decodeNinSpcSpc(std::span<const std::uint8_t> spc,
                                         const NinSpcDecodeOptions& options) {
    // Container: 0x100 header + 0x10000 ARAM + 0x80 DSP registers, exactly what loadSpc reads.
    constexpr std::size_t kMinSize = 0x100 + 0x10000 + 0x80;
    if (spc.size() < kMinSize) {
        base::Result<NinSpcSong> r;
        r.error = {base::Code::CorruptHeader,
                   "the file is " + std::to_string(spc.size()) +
                       " bytes; an SPC snapshot is at least 66048"};
        return r;
    }
    const std::span<const std::uint8_t> aram = spc.subspan(0x100, kAramSize);
    const std::span<const std::uint8_t> dsp = spc.subspan(0x10100, 0x80);

    NinSpcProbe probe = probeNinSpcSpc(aram);
    if (!probe.isNinSpc || probe.profile == NinSpcProfile::Unknown) {
        base::Result<NinSpcSong> r;
        r.error = {base::Code::UnsupportedVersion,
                   probe.reason.empty() ? "not an N-SPC snapshot this build reads" : probe.reason};
        return r;
    }
    // The DIR page comes from the snapshot's own DSP register — the authority (docs/132 §2.1).
    probe.dirPage = static_cast<std::uint16_t>((dsp[0x5d] & 0xff) << 8);
    // The DIR's own entry count (the percussion records' SRCNs are validated against it, and the
    // Earlier table split is bounded by the record base). Counted from the directory's starts.
    if (probe.dirPage != 0) {
        int dirEntries = 0;
        for (int e = 0; e < 0x40; ++e) {
            const std::size_t at =
                probe.dirPage + 4u * static_cast<std::size_t>(e);
            if (at + 4 > kAramSize) break;
            const std::uint32_t start = rd16(aram, static_cast<std::uint32_t>(at));
            const std::uint32_t loop = rd16(aram, static_cast<std::uint32_t>(at) + 2);
            // $FFFF IS THE DIR'S END PADDING (SMW: entries 0..19 real, 20+ $FFFF). Without this a
            // padding entry "parsed" as a legal start (0xFFFF < 64 KiB) and the count became 64.
            if (start < 0x100 || start >= kAramSize || start == 0xFFFF || loop == 0xFFFF) break;
            ++dirEntries;
        }
        probe.dirEntryCount = static_cast<std::uint8_t>(dirEntries);
    }

    NinSpcSong song;
    song.probe = probe;
    song.spcBytes.assign(spc.begin(), spc.end());

    std::string locateReason;
    if (!locateNinSpcPlaylist(aram, probe, &song.playlist, &locateReason)) {
        base::Result<NinSpcSong> r;
        r.error = {base::Code::CorruptHeader,
                   locateReason.empty() ? "the playing song could not be located" : locateReason};
        return r;
    }

    // ---- the instrument table, indexed by LOGICAL program ---------------------------------------
    const StatusLayout& status = statusFor(probe.profile);
    // THE PROFILE'S PROGRAM RESOLVER (docs/132 section 2.4). The `$0FE0` lookup case needs the
    // ARAM, so the resolver lives here rather than as a free function: the decode is the only
    // caller that resolves, and it bakes the answer into `logicalForByte` for everyone else.
    auto resolveLogical = [&](std::uint8_t instrumentByte) -> int {
        const StatusLayout& st = statusFor(probe.profile);
        if (instrumentByte >= 0x80) {
            int logical = (instrumentByte - st.percussionMin) + probe.percussionBase;
            if (probe.profile == NinSpcProfile::QuintetActR) {
                logical += probe.bgmProgramBase;
            } else if (probe.profile == NinSpcProfile::QuintetActR2 &&
                       probe.programLookupAram != 0 &&
                       logical + probe.programLookupAram < kAramSize) {
                const std::uint8_t mapped =
                    aram[probe.programLookupAram + static_cast<std::size_t>(logical)];
                if (mapped == 0xff) return -1;  // a hole: the driver keys nothing
                return mapped;
            }
            return logical;
        }
        if (probe.profile == NinSpcProfile::QuintetActR) return instrumentByte + probe.bgmProgramBase;
        if (probe.profile == NinSpcProfile::QuintetActR2 && probe.programLookupAram != 0 &&
            instrumentByte + probe.programLookupAram < kAramSize) {
            const std::uint8_t mapped =
                aram[probe.programLookupAram + static_cast<std::size_t>(instrumentByte)];
            if (mapped == 0xff) return -1;
            return mapped;
        }
        return instrumentByte;
    };

    song.instruments.assign(0x80, {});
    // THE MELODIC TABLE'S REAL SIZE, when the Earlier driver also has a percussion record table:
    // the two tables are contiguous, so the melodic rows are exactly (recordBase - tableBase) / 5
    // slots (SMW: 19). Rows past that are the record bytes read at the wrong stride — parsing them
    // as instruments invented melodic programs from drum ADSR bytes (their SRCNs look legal), which
    // is the class of "wrong sample" the user heard. Those rows are marked holes (unreachable).
    int melodicLogicalMax = 0x80;
    if (probe.profile == NinSpcProfile::Earlier && probe.percussionRecordAram > probe.instrTableAram) {
        const int rows = (static_cast<int>(probe.percussionRecordAram) -
                          static_cast<int>(probe.instrTableAram)) /
                         static_cast<int>(probe.instrSlotBytes);
        if (rows > 0 && rows < 0x80) melodicLogicalMax = rows;
    }
    for (int logical = 0; logical < 0x80; ++logical) {
        auto& slot = song.instruments[static_cast<std::size_t>(logical)];
        if (logical >= melodicLogicalMax) {
            slot.hole = true;
            continue;
        }
        const std::size_t base =
            probe.instrTableAram + static_cast<std::size_t>(logical) * probe.instrSlotBytes;
        if (base + probe.instrSlotBytes > kAramSize) break;
        slot.srcn = aram[base];
        slot.adsr1 = aram[base + 1];
        slot.adsr2 = aram[base + 2];
        slot.gain = aram[base + 3];
        const std::uint8_t hi = aram[base + 4];
        slot.pitchScale = probe.profile == NinSpcProfile::Earlier
                              ? static_cast<std::uint16_t>(static_cast<int>(static_cast<std::int8_t>(hi)) * 256 & 0xffff)
                              : static_cast<std::uint16_t>((hi << 8) | aram[base + 5]);
        if (probe.profile == NinSpcProfile::Konami && probe.konamiTuningTableAram != 0 &&
            logical < probe.konamiTuningTableSize) {
            const std::uint32_t coarseAt =
                probe.konamiTuningTableAram + static_cast<std::uint32_t>(logical);
            const std::uint32_t fineAt = coarseAt + probe.konamiTuningTableSize;
            if (fineAt < kAramSize) {
                slot.hasKonamiTuning = true;
                slot.konamiCoarse = static_cast<std::int8_t>(aram[coarseAt]);
                slot.konamiFine = aram[fineAt];
            }
        }
        slot.used = !(slot.srcn == 0 && slot.adsr1 == 0 && slot.gain == 0);
    }
    // ---- THE EARLIER DIALECT'S PERCUSSION RECORDS, in slot order (2026-10-25 follow-up) --------
    //
    // The driver's percussion path indexes these 6-byte records by (note byte - $D0); they are the
    // real drum instruments. A record whose SRCN falls outside the DIR is not a record: parsing
    // stops there (SMW's 9 records end exactly at the upload block's end).
    if (probe.percussionRecordAram != 0) {
        const int percussionSlots =
            statusFor(probe.profile).percussionMax - statusFor(probe.profile).percussionMin + 1;
        for (int s = 0; s < percussionSlots; ++s) {
            const std::size_t at =
                probe.percussionRecordAram + static_cast<std::size_t>(s) * probe.percussionRecordBytes;
            NinSpcSong::PercussionRecord record;
            if (at + probe.percussionRecordBytes > kAramSize) {
                song.percussionRecords.push_back(record);  // invalid: the slot keeps the previous program
                continue;
            }
            record.srcn = aram[at];
            record.adsr1 = aram[at + 1];
            record.adsr2 = aram[at + 2];
            record.gain = aram[at + 3];
            record.pitchWord =
                static_cast<std::uint16_t>((aram[at + 4] << 8) | aram[at + 5]);
            const bool srcnOk = probe.dirEntryCount == 0
                                    ? record.srcn != 0xff
                                    : record.srcn < probe.dirEntryCount;
            record.valid = srcnOk;
            song.percussionRecords.push_back(record);
        }
    }
    // QuintetActR2's lookup marks its holes.
    if (probe.profile == NinSpcProfile::QuintetActR2 && probe.programLookupAram != 0) {
        for (int logical = 0; logical < 0x80; ++logical) {
            const std::size_t at = probe.programLookupAram + static_cast<std::size_t>(logical);
            if (at >= kAramSize) break;
            if (aram[at] == 0xff) song.instruments[static_cast<std::size_t>(logical)].hole = true;
        }
    }

    // ---- walk the playlist: sections in order, per-slot state persisting across them -------------
    Sequence& seq = song.sequence;
    seq.driver = akao::SourceDriver::NinSnes;

    // One full playlist pass: 8 model tracks on a shared tick timeline.
    struct Walk {
        Sequence sequence;  // driver + 8 tracks; events stamped with absolute ticks
        std::int32_t endTick = 0;
        std::size_t unknownSkips = 0;
        std::size_t cutEvents = 0;      // events past the section boundary (never played)
        std::size_t clampedEvents = 0;  // notes shortened at the section boundary
        bool anyNote = false;
        std::array<char, 8> slotHadNote{};
        std::array<char, 8> slotHadDrum{};
    };
    auto runWalk = [&](NinSpcPlaylist& playlist) -> base::Result<Walk> {
        Walk out;
        Sequence& walkSeq = out.sequence;
        walkSeq.driver = akao::SourceDriver::NinSnes;
        walkSeq.tracks.assign(8, Track{});
        for (int slot = 0; slot < 8; ++slot) {
            walkSeq.tracks[static_cast<std::size_t>(slot)].voiceKind = akao::VoiceKind::Melodic;
        }
        std::array<TrackState, 8> state{};
        int globalTranspose = 0;
        std::int32_t baseTick = 0;
        for (std::size_t index = 0; index < playlist.items.size(); ++index) {
            NinSpcPlaylist::Item& item = playlist.items[index];
            item.startTick = baseTick;
            if (item.sectionAram == 0) break;  // end / jump consumed the walk
            // THE GLOBAL TRANSPOSE IS STATE THE DRIVER READS PER NOTE, not a per-section constant:
            // A1/A2 `$E9` = `mov $50,A` (drivers $08CE/$0989) and the note handler adds it at note
            // time (A1 `$04DA`); SMW `$E4` = `mov MasterTranspose,A` with the same per-note add
            // (bank_0E.asm $04C3). decodeSection takes it BY REFERENCE and applies it at the
            // command's own position; the value it leaves is the next section's starting value.
            //
            // ORDERING LIMIT (named, not hidden): sections are walked slot by slot, so a `$E9`/
            // `$E4` carried by one slot is seen by the later slots of the same section even for
            // their notes before the command's tick - the hardware applies it from that tick on
            // every voice. MEASURED, 2026-10-25 audit: no corpus song uses any transpose command
            // (0 `$E9`, 0 `$EA`, 0 `$E4` across 34 ActRaiser + 64 SMW snapshots), so the ordering
            // is a documented approximation with no measured corpus effect.
            auto section = decodeSection(aram, probe, status, item.sectionAram, state,
                                         globalTranspose, options);
            if (!section.ok()) {
                base::Result<Walk> r;
                r.error = section.error;
                return r;
            }
            out.unknownSkips += section.value.unknownSkips;
            // THE SECTION ENDS WHEN THE FIRST ACTIVE TRACK REACHES $00 - NOT WHEN THE LAST DOES.
            //
            // This is the driver's own advance rule: the SMW driver's per-voice loop reads the next
            // playlist word from the FIRST voice that hits $00 with a zero repeat counter
            // (bank_0E.asm APU_0C57-0C7A -> APU_0C01), and that load REPLACES every voice's
            // pattern pointer, so a voice still sounding is cut at the boundary. VGMTrans states
            // the same law: NinSnesSeq.cpp:570-590 EVENT_END calls `parentSeq.deactivateAllTracks()`
            // and, in MIDI mode, `limitPrevDurNoteEnd()` - i.e. the earliest track END ends the
            // section and the sounding notes are shortened to it.
            //
            // The shipped decode took the MAX over tracks ("until every active track reaches $00",
            // docs/132 §2.2, which was wrong), so every section ran on until its longest track -
            // and the tracks' longer streams played material the hardware never reaches. MEASURED,
            // 2026-10-25 audit: SMW "02 Title" 20304 ticks (173 s at its own $E2 3C = 146.48 BPM)
            // vs VGMTrans's MIDI 4960 ticks (42.3 s) and vs 4968 under this rule; ActRaiser
            // "Opening" 7776 vs VGMTrans 6238 and vs 6240 under this rule. That over-count is the
            // user's "sequences are repeating themselves" and the transport's 172 s Title.
            std::int32_t span = 0;
            int endSlot = -1;
            for (int slot = 0; slot < 8; ++slot) {
                const auto& events = section.value[static_cast<std::size_t>(slot)];
                if (events.empty()) continue;
                std::int32_t end = 0;
                for (const Event& e : events) {
                    end = std::max(end, e.tick + std::max(e.deltaTime, 0));
                }
                if (endSlot < 0 || end < span) {
                    span = end;
                    endSlot = slot;  // the voice whose $00 advances the playlist
                }
            }
            // Shift into the model tracks with the boundary applied: an event at or after the
            // section end is never reached (the next section rewrites the track pointer), and a
            // note/tie still sounding at the end is shortened to it (VGMTrans's
            // limitPrevDurNoteEnd). Both are COUNTED in the diagnostics, never dropped silently.
            for (int slot = 0; slot < 8; ++slot) {
                for (Event e : section.value[static_cast<std::size_t>(slot)]) {
                    // INCLUSIVE at the boundary tick: the first track's own $00 sits exactly there
                    // and must survive as the model's End; a longer track's event at the same tick
                    // is a 1-tick approximation (the hardware may or may not process it depending
                    // on voice order) and is clamped below.
                    if (e.tick > span ||
                        (e.tick == span && slot > endSlot && e.category != Category::End)) {
                        ++out.cutEvents;
                        continue;
                    }
                    if (e.category == Category::Note) {
                        out.anyNote = true;
                        if (e.mnemonic[0] == 'P') out.slotHadDrum[static_cast<std::size_t>(slot)] = 1;
                        else out.slotHadNote[static_cast<std::size_t>(slot)] = 1;
                    }
                    if (e.deltaTime > 0 && e.tick + e.deltaTime > span) {
                        e.deltaTime = span - e.tick;
                        if ((e.category == Category::Note || e.category == Category::Tie) &&
                            e.duration > e.deltaTime) {
                            e.duration = e.deltaTime;
                        }
                        ++out.clampedEvents;
                    } else if ((e.category == Category::Note || e.category == Category::Tie) &&
                               e.tick + e.duration > span) {
                        e.duration = span - e.tick;
                        ++out.clampedEvents;
                    }
                    e.tick += baseTick;
                    walkSeq.tracks[static_cast<std::size_t>(slot)].events.push_back(e);
                }
            }
            baseTick += span;
        }
        out.endTick = baseTick;
        for (int slot = 0; slot < 8; ++slot) {
            walkSeq.tracks[static_cast<std::size_t>(slot)].endTick = baseTick;
            walkSeq.tracks[static_cast<std::size_t>(slot)].reachedEnd = true;
            walkSeq.tracks[static_cast<std::size_t>(slot)].loops =
                playlist.loopToIndex != 0xFFFFFFFF;
            if (out.slotHadDrum[slot] && !out.slotHadNote[slot]) {
                walkSeq.tracks[static_cast<std::size_t>(slot)].voiceKind =
                    akao::VoiceKind::Percussion;
            }
        }
        return base::Result<Walk>{std::move(out), base::Error{}};
    };

    base::Result<Walk> walked = runWalk(song.playlist);
    if (!walked.ok()) {
        base::Result<NinSpcSong> r;
        r.error = walked.error;
        return r;
    }
    // A LOCATED PLAYLIST THAT DECODES WITH UNMAPPED BYTES IS ONE ENTRY (OR MORE) TOO EARLY.
    //
    // The backward walk extends the playlist as far back as the section-pointer shape allows, and an
    // ordinary song-data word can satisfy that shape. MEASURED (2026-10-25 audit), three Super Mario
    // World fixtures: "06 Forest of Illusion" (cursor $1376, walk started at $136E), "20 Bonus Game
    // Clear" and "27 Fortress Clear" - their extra leading "sections" are data tables, and decoding
    // them produced the only unknown-opcode bytes left in the 64-file corpus ($F9/$FD/$FE, the exact
    // bytes the old gate reported as "unmapped Earlier vcmd"). The driver plays these songs from the
    // real playlist, so a candidate start that decodes CLEAN (no unknown opcode, at least one note)
    // is the truthful one; the adjustment is named in the diagnostics, never silent.
    if (walked.value.unknownSkips > 0 && song.playlist.items.size() > 2) {
        for (std::size_t skip = 1; skip + 1 < song.playlist.items.size(); ++skip) {
            if (song.playlist.items[skip].sectionAram == 0) break;
            NinSpcPlaylist candidate = song.playlist;
            candidate.items.erase(candidate.items.begin(),
                                  candidate.items.begin() + static_cast<std::ptrdiff_t>(skip));
            candidate.startAram = candidate.items.front().entryAram;
            candidate.loopToIndex = 0xFFFFFFFF;
            candidate.containsCursor = false;
            for (std::size_t i = 0; i < candidate.items.size(); ++i) {
                const NinSpcPlaylist::Item& item = candidate.items[i];
                if (item.entryAram == candidate.cursorAram) candidate.containsCursor = true;
                if (item.jumpCount != 0 && item.jumpDest >= candidate.startAram &&
                    item.jumpDest <= item.entryAram) {
                    candidate.loopToIndex = static_cast<std::uint32_t>(
                        (item.jumpDest - candidate.startAram) / 2);
                }
            }
            base::Result<Walk> trial = runWalk(candidate);
            if (!trial.ok() || trial.value.unknownSkips != 0 || !trial.value.anyNote) continue;
            song.playlist = candidate;
            walked = std::move(trial);
            song.diagnostics.push_back(
                "playlist start adjusted from $" +
                [](std::uint32_t v) {
                    char hex[8];
                    std::snprintf(hex, sizeof(hex), "%04X", v);
                    return std::string(hex);
                }(song.playlist.startAram) +
                " (the walk's first entries decode with unmapped Earlier bytes - they are data, "
                "not sections; the cursor and the playlist jump bracket the real run)");
            break;
        }
    }
    seq = std::move(walked.value.sequence);
    const std::int32_t baseTick = walked.value.endTick;
    const std::size_t unknownSkipsTotal = walked.value.unknownSkips;
    const bool anyNote = walked.value.anyNote;
    const std::array<char, 8>& slotHadNote = walked.value.slotHadNote;
    const std::array<char, 8>& slotHadDrum = walked.value.slotHadDrum;

    // ---- THE SONG'S OWN $FA PERCUSSION PATCH BASE ------------------------------------------------
    //
    // THE USER'S "drums playing a trumpet" (2026-10-25 follow-up). The driver keeps the percussion
    // base in zp $5F and `$FA` writes it (`A1 $09EB: mov Y,$34; bne +3; mov $5F,A` — music mode
    // only). A SNAPSHOT taken mid-song already has that value in ARAM, so the snapshot route read 5
    // for ActRaiser "01 Opening" — but the ROM assembly has NOT run the song yet, so zp $5F is 0 and
    // every drum slot resolved to (slot + 0 + $11FF) = rows 12.., i.e. onto the MELODIC instruments:
    // exactly the trumpet the user heard where the crash cymbal belongs. The song's own $FA is in
    // the decoded stream, so use its first value as THE base for the slot maps; the snapshot value
    // remains the fallback for a stream whose $FA was played before the capture started. A song that
    // changes the base mid-stream is counted, not silently flattened.
    {
        std::int32_t firstTick = std::numeric_limits<std::int32_t>::max();
        int firstBase = static_cast<int>(probe.percussionBase);
        bool sawBase = false;
        int distinctBases = 0;
        int lastSeen = -1;
        for (const Track& track : seq.tracks) {
            for (const Event& e : track.events) {
                if (e.mnemonic == nullptr || std::string_view(e.mnemonic) != "PercussionBase" ||
                    e.operandBytes < 1) {
                    continue;
                }
                if (!sawBase || e.tick < firstTick) {
                    firstTick = e.tick;
                    firstBase = static_cast<int>(e.raw[0]);
                    sawBase = true;
                }
                if (static_cast<int>(e.raw[0]) != lastSeen) {
                    lastSeen = static_cast<int>(e.raw[0]);
                    ++distinctBases;
                }
            }
        }
        if (sawBase) {
            probe.percussionBase = static_cast<std::uint8_t>(firstBase);
            song.probe = probe;
            if (distinctBases > 1) {
                seq.diagnostics.push_back(
                    "the song changes its $FA percussion base " + std::to_string(distinctBases) +
                    " times; the first value (" + std::to_string(firstBase) +
                    ") is used for the drum-slot maps");
            }
        }
    }

    // ---- program maps: what each program and drum slot sounds ------------------------------------
    //
    // The bank builder appends melodic rows for every USED logical program (in order) and one row
    // per percussion slot; these tables are the single source both it and the bridge read.
    std::vector<int> melodicPrograms;
    for (int logical = 0; logical < 0x80; ++logical) {
        if (song.instruments[static_cast<std::size_t>(logical)].hole) continue;
        // Only programs the sequence can reach, plus the ones the table proves used, get rows —
        // but the map must answer for any program a re-encode might name, so every non-hole,
        // non-empty slot maps.
        if (!song.instruments[static_cast<std::size_t>(logical)].used &&
            std::find(melodicPrograms.begin(), melodicPrograms.end(), logical) == melodicPrograms.end()) {
            continue;
        }
        melodicPrograms.push_back(logical);
    }
    // And the programs the sequence actually names (their $E0 bytes), so a sparse table still maps.
    for (const auto& track : seq.tracks) {
        for (const Event& e : track.events) {
            if (e.opcode == status.vcmdBase + 0x00) {  // program change
                const int logical = resolveLogical(e.raw[0]);
                if (logical >= 0 && logical < 0x80 &&
                    std::find(melodicPrograms.begin(), melodicPrograms.end(), logical) == melodicPrograms.end()) {
                    melodicPrograms.push_back(logical);
                }
            }
        }
    }
    std::sort(melodicPrograms.begin(), melodicPrograms.end());
    // The raw-byte resolver table, baked for the bridge and the reports (docs/132 header note).
    song.logicalForByte.fill(-1);
    for (int byte = 0; byte < 256; ++byte) {
        const int logical = resolveLogical(static_cast<std::uint8_t>(byte));
        song.logicalForByte[static_cast<std::size_t>(byte)] = static_cast<std::int16_t>(logical);
    }
    const std::size_t melodicRows = melodicPrograms.size();
    // KEYED BY LOGICAL PROGRAM: programMap[p] is the bank articulation index that sounds program
    // p (-1 = none). The bank builder appends its rows in `melodicPrograms` order, then one row
    // per percussion slot, so both sides of the map agree by construction.
    song.programMap.assign(0x80, -1);
    for (std::size_t i = 0; i < melodicPrograms.size(); ++i) {
        const int logical = melodicPrograms[i];
        if (logical >= 0 && logical < 0x80) {
            song.programMap[static_cast<std::size_t>(logical)] = static_cast<std::int32_t>(i);
        }
    }
    const int slots = status.percussionMax - status.percussionMin + 1;
    // One drum row per REAL slot, in slot order; a lookup hole ($FF — the driver keys nothing)
    // maps to -1 and the bridge keeps the previous program there, exactly as on hardware.
    std::int32_t nextDrumRow = static_cast<std::int32_t>(melodicRows);
    for (int s = 0; s < slots; ++s) {
        const int percByte = status.percussionMin + s;
        const int logical = song.logicalForByte[static_cast<std::size_t>(percByte)];
        if (logical < 0) {
            song.slotToArticulation.push_back(-1);
            continue;
        }
        song.slotToArticulation.push_back(nextDrumRow++);
    }

    // ---- metadata ---------------------------------------------------------------------------------
    seq.id = 0;
    seq.ppqn = akao::kPpqn;
    // ---- THE DRIVER'S OWN PER-NOTE PITCH CURVE AND INITIAL TEMPO (Super Metroid) ----------------
    //
    // `playNote` bends the driver's note value before the pitch table, and the track
    // initialisation writes `musicTempo = $2000` before the stream's first `$E7`. Both are facts
    // about the DRIVER rather than about the stream, so they ride on the model: the hub projection
    // and the playback bridge read `ninspcNoteCurve`, and the hub's native path reads
    // `headTempoPeriod` (the bridge takes it as its head tempo when the caller has none - which is
    // exactly the two snapshots that carry no `$E7` at all).
    if (probe.profile == NinSpcProfile::SuperMetroid || probe.profile == NinSpcProfile::Konami) {
        seq.ninspcNoteCurve = 1;
    }
    if (probe.initialTempoOperand != 0) {
        seq.headTempoPeriod = ninSpcTempoPeriodFor(probe.initialTempoOperand);
    }
    for (int slot = 0; slot < 8; ++slot) {
        auto& track = seq.tracks[static_cast<std::size_t>(slot)];
        track.endTick = baseTick;
        track.reachedEnd = true;  // the playlist loop, not a track-end byte, closes the song
        track.loops = song.playlist.loopToIndex != 0xFFFFFFFF;
        if (slotHadDrum[slot] && !slotHadNote[slot]) {
            track.voiceKind = akao::VoiceKind::Percussion;
        }
    }
    seq.noteCount = 0;
    for (const auto& track : seq.tracks) {
        for (const Event& e : track.events) {
            if (e.category == Category::Note) ++seq.noteCount;
        }
    }

    // The snapshot's DSP echo state, as every SNES import carries it.
    //
    // THE S-DSP REGISTER MAP (the authoritative offsets, not the driver's zero-page mirrors; the
    // .spc container's 0x80-byte DSP block IS the S-DSP register file):
    //   EFB   = $0D        (signed 8-bit feedback, -128..127)
    //   EVOL L= $2C , EVOL R = $3C   (signed 8-bit echo volume)
    //   KON   = $4C , KOFF   = $5C
    //   FLG   = $6C        (bit 5 = ECHO WRITE **DISABLE**: echo runs when the bit is CLEAR)
    //   ENDX  = $7C
    //   PMON  = $2D , NON    = $3D , EON = $4D
    //   DIR   = $5D , ESA    = $6D (echo buffer start address) , EDL = $7D (delay, low nibble)
    //   FIR coefficients at $0F, $1F, ... $7F
    // The shipped decode read EDL from $6D (ESA), EFB from $6E (a voice register), EVOL from $7C
    // (ENDX) and inverted the FLG bit — so the DOCUMENT carried a nonsense baseline on every
    // N-SPC song (measured and hardware-confirmed 2026-10-25 with Mesen: Opening runs FLG=$00,
    // EON=$7F, EVOL 48/48, EDL=2 (32 ms), EFB=$A6 (-90), ESA=$EF).
    //
    // THE CAPTURE IS STILL ONLY THE BASELINE: the song's own $F5/$F6/$F7/$F8 (Standard) /
    // $EF-$F2 (Earlier) commands decide what is heard, and they are applied below with the SAME
    // law the playback bridge applies (one law, stated in both files): $F5 EON=signed EVOL L/R,
    // $F6 echo off, $F7 EDL low nibble + SIGNED EFB + FIR index, $F8 EVOL target WITHOUT forcing
    // enable. EFB and EVOL are kept UNSIGNED-MASKED (raw byte = two's complement) because the
    // hardware register is signed: $A6 is -90, not 38.
    seq.snesEcho.present = true;
    seq.snesEcho.delay = dsp[0x7d] & 0x0f;      // EDL, low nibble
    seq.snesEcho.feedback = dsp[0x0d];          // EFB (signed byte kept raw)
    seq.snesEcho.volume = dsp[0x2c];            // EVOL L (signed byte kept raw)
    for (int i = 0; i < 8; ++i) {
        seq.snesEcho.fir[static_cast<std::size_t>(i)] = dsp[0x0f + 0x10 * i];
    }
    seq.snesEcho.routingMask = dsp[0x4d];       // EON
    seq.snesEcho.enabled = (dsp[0x6c] & 0x20) == 0;  // FLG bit 5 = echo write DISABLE
    seq.snesEcho.source = std::string(ninSpcProfileName(probe.profile)) + " snapshot DSP registers";

    // ---- THE SONG'S OWN ECHO COMMANDS, APPLIED TO THE LANDED DOCUMENT ---------------------------
    //
    // The document (not only the bridge's playback copy) must carry what the song HEARS: the UI's
    // Song Info echo rows read `Sequence::snesEcho`, and the bridge's application of the same
    // commands starts from this field — applying the identical law twice is idempotent (each
    // command is an absolute write), which is asserted by the audit gate.
    //
    // The law is the bridge's own (ninspc_to_akao.cpp's $F5/$F6/$F7/$F8 case), in the SAME order:
    // track by track, event order within a track. Hardware applies them in interleaved tick order;
    // a stream that issues competing echo commands from different voices at different ticks would
    // see a different last-writer, but the corpus's echo setup is a single $F5/$F7 prologue per
    // song (measured: 23 $F5, 22 $F7, 0 $F6, 0 $F8 in the 34 ActRaiser music snapshots), so the
    // order is unobservable there. Kept track-then-event to be exactly the bridge's sequence.
    bool ar2EvolTimerScale = false;
    if (probe.profile == NinSpcProfile::QuintetActR2) {
        static constexpr Pattern kPtnAr2MvolSub{
            "\xDD\x80\xA8\x1E\xFD\xE8\x00\xDA\x58", "xxxxxxxxx", 9, "ar2_mvol_sub"};
        if (findPattern(aram, kPtnAr2MvolSub) >= 0) {
            seq.ninspcMasterVolSubtract = 0x1E;
        }
        static constexpr Pattern kPtnAr2EvolScale{
            "\xEB\x61\xE4\x31\xCF\xE8\xC0\xCF\xCB\x6B", "xxxxxxxxxx", 10, "ar2_evol_scale"};
        ar2EvolTimerScale = findPattern(aram, kPtnAr2EvolScale) >= 0 && aram[0x31] != 0;
    }
    auto scaleAr2Evol = [&](std::uint8_t rawEvol) noexcept -> std::uint8_t {
        if (!ar2EvolTimerScale) return rawEvol;
        const int signedEvol = static_cast<int>(static_cast<std::int8_t>(rawEvol));
        const int step1 = (signedEvol * static_cast<int>(aram[0x31])) >> 8;
        const int step2 = (step1 * 0xC0) >> 8;
        return static_cast<std::uint8_t>(step2 & 0xFF);
    };

    bool echoCommandsSeen = false;
    int echoFirSubstitutions = 0;
    for (const auto& track : seq.tracks) {
        for (const Event& e : track.events) {
            if (e.category != Category::Control || e.mnemonic == nullptr) continue;
            const std::string_view mnemonic(e.mnemonic);
            if (mnemonic == "EchoOn") {
                // $F5 EON, EVOL L, EVOL R: the send becomes live (FLG write bit is cleared by the
                // driver's handler), EON is the mask, EVOL L is the signed byte the document keeps.
                seq.snesEcho.present = true;
                seq.snesEcho.enabled = true;
                seq.snesEcho.routingMask = e.raw[0];
                seq.snesEcho.volume = scaleAr2Evol(e.raw[1]);
                echoCommandsSeen = true;
            } else if (mnemonic == "EchoOff") {
                seq.snesEcho.present = true;
                seq.snesEcho.enabled = false;
                seq.snesEcho.routingMask = 0;
                echoCommandsSeen = true;
            } else if (mnemonic == "EchoParam") {
                // $F7 EDL (low nibble), EFB (SIGNED - $A6 is -90), FIR table index.
                seq.snesEcho.present = true;
                seq.snesEcho.delay = static_cast<std::uint8_t>(e.raw[0] & 0x0f);
                seq.snesEcho.feedback = e.raw[1];
                if (e.raw[2] != 0) ++echoFirSubstitutions;
                echoCommandsSeen = true;
            } else if (mnemonic == "EchoVolumeFade") {
                // $F8 targets EVOL; it does NOT touch the echo-write enable bit.
                seq.snesEcho.present = true;
                seq.snesEcho.volume = scaleAr2Evol(e.raw[1]);
                echoCommandsSeen = true;
            }
        }
    }
    if (echoCommandsSeen) {
        seq.snesEcho.source =
            "the song's N-SPC echo commands ($F5/$F6/$F7/$F8 Standard, $EF-$F2 Earlier) applied "
            "to the snapshot's captured DSP state";
        song.diagnostics.push_back(
            std::string("echo: enabled=") + (seq.snesEcho.enabled ? "true" : "false") +
            " EON=$" + std::to_string(seq.snesEcho.routingMask) + " EDL=" +
            std::to_string(seq.snesEcho.delay) + " EFB=" + std::to_string(seq.snesEcho.feedback) +
            " EVOL=" + std::to_string(seq.snesEcho.volume) +
            " (the song's own commands; the FIR coefficients are kept from the snapshot because a "
            "FIR table index names driver code the snapshot does not carry" +
            std::string(echoFirSubstitutions > 0 ? ", " + std::to_string(echoFirSubstitutions) +
                                                       " index substitution(s) counted"
                                                 : "") +
            ")");
    }

    // ---- THE PLAYLIST LOOP AS A MARKER, so the Markers tab can show a real N-SPC loop --------
    //
    // The landed model deliberately carries no SYNTHETIC loop EVENTS (docs/132 §4: every event's
    // opcode is a source byte; the bridge inserts the model's 0xC8/0xC9 pair itself). Markers are
    // not events, so the decode can state where the driver's playlist jump goes without touching
    // the source-byte contract. `loopToIndex` is the item the jump resumes from; the driver reads
    // the playlist cursor as a word address, so the loop start tick is that item's startTick.
    if (song.playlist.loopToIndex != 0xFFFFFFFF &&
        song.playlist.loopToIndex < song.playlist.items.size()) {
        const NinSpcPlaylist::Item& loopItem = song.playlist.items[song.playlist.loopToIndex];
        if (loopItem.startTick >= 0) {
            char desc[120];
            std::snprintf(desc, sizeof(desc), "N-SPC playlist jump resumes at $%04X (item %u)",
                          static_cast<unsigned>(loopItem.entryAram),
                          static_cast<unsigned>(song.playlist.loopToIndex));
            seq.markers.push_back(akao::SequenceMarker{loopItem.startTick, "Loop Start", desc});
            std::snprintf(desc, sizeof(desc), "the playlist's last entry at tick %d; playback wraps "
                                             "to the loop start",
                          static_cast<int>(baseTick));
            seq.markers.push_back(akao::SequenceMarker{baseTick, "Loop End", desc});
        }
    }

    if (walked.value.cutEvents > 0 || walked.value.clampedEvents > 0) {
        song.diagnostics.push_back(
            std::to_string(walked.value.cutEvents) +
            " event(s) past a section's first-track end were not decoded (the driver's next "
            "playlist entry replaces every voice's pointer there, so the hardware never plays them) "
            "and " + std::to_string(walked.value.clampedEvents) +
            " sounding note(s) were shortened to the section end (VGMTrans's "
            "limitPrevDurNoteEnd, NinSnesSeq.cpp:576-580)");
    }
    if (unknownSkipsTotal > 0) {
        song.diagnostics.push_back(
            std::to_string(unknownSkipsTotal) +
            " unmapped Earlier vcmd byte(s) skipped (the oracle's own behaviour); a stream that "
            "sounds wrong after an unmapped byte is this skip desyncing, named here");
    }
    song.diagnostics.push_back(
        std::string("profile ") + ninSpcProfileName(probe.profile) + ": cursor $" +
        std::to_string(song.playlist.cursorAram) + ", playlist $" +
        std::to_string(song.playlist.startAram) + ", " +
        std::to_string(song.playlist.items.size()) + " playlist entr(ies), instrument table $" +
        std::to_string(probe.instrTableAram) + ", DIR page $" +
        std::to_string(probe.dirPage));
    if (probe.profile == NinSpcProfile::SuperMetroid || probe.profile == NinSpcProfile::Alttp) {
        // WHAT THE LOCATOR USED, because this profile's answer is the engine's own and not the
        // cursor walk every other N-SPC profile uses.
        song.diagnostics.push_back(
            std::string("the tracker was located from the engine's song number (cell $") +
            std::to_string(probe.songNumberZp) + " = " +
            std::to_string(aram[probe.songNumberZp]) + ", table $" +
            std::to_string(probe.songTableAram) + "); the note quantize/volume tables were read "
            "from the driver's own addresses, and the initial tempo ($" +
            std::to_string(probe.initialTempoOperand) + ") rides on the document");
        if (song.playlist.usedSongListFallback) {
            song.diagnostics.push_back(
                "no song was playing in this capture (the song-number cell is 0): the block's "
                "song 1 was opened instead, so this is that song and not necessarily the one the "
                "capture was taken from");
        }
    }
    (void)anyNote;
    return base::Result<NinSpcSong>{std::move(song), base::Error{}};
}

std::vector<NinSpcKonamiSfx> scanNinSpcKonamiSfx(std::span<const std::uint8_t> aram,
                                                  const NinSpcProbe& probe) {
    std::vector<NinSpcKonamiSfx> out;
    if (aram.size() < kAramSize || probe.profile != NinSpcProfile::Konami ||
        probe.konamiSfxTableAram == 0) {
        return out;
    }
    const std::uint32_t base = probe.konamiSfxTableAram;
    for (int i = 0; i < 256; ++i) {
        const std::uint32_t at = base + static_cast<std::uint32_t>(i) * 2u;
        if (at + 2 > kAramSize) break;
        const std::uint16_t ptr = rd16(aram, at);
        if (ptr < 0x1200 || ptr >= 0x3C00) break;
        const std::uint16_t t0 = rd16(aram, ptr);
        if (!(t0 > ptr && t0 <= ptr + 16 && t0 < 0x4000)) break;
        const int tracks = std::clamp<int>(static_cast<int>(t0 - ptr) / 2, 1, 8);
        out.push_back(NinSpcKonamiSfx{i, ptr, tracks});
    }
    return out;
}

base::Result<std::vector<std::uint8_t>> buildNinSpcKonamiSfxSpc(
    std::span<const std::uint8_t> baseSpc, std::uint16_t sfxHeaderAram) {
    constexpr std::size_t kMinSize = 0x100 + 0x10000 + 0x80;
    if (baseSpc.size() < kMinSize) {
        return {.error = {.code = base::Code::CorruptHeader,
                          .detail = "konami n-spc sfx: base SPC smaller than 66048 bytes"}};
    }
    std::vector<std::uint8_t> out(baseSpc.begin(), baseSpc.end());
    std::span<std::uint8_t> aram(out.data() + 0x100, kAramSize);
    const NinSpcProbe probe = probeNinSpcSpc(aram);
    if (!probe.isNinSpc || probe.profile != NinSpcProfile::Konami) {
        return {.error = {.code = base::Code::UnsupportedVersion,
                          .detail = "konami n-spc sfx: base SPC is not Konami N-SPC"}};
    }
    if (sfxHeaderAram < 0x0100 || sfxHeaderAram + 2 >= kAramSize) {
        return {.error = {.code = base::Code::TrackOutOfRange,
                          .detail = "konami n-spc sfx: header address out of ARAM bounds"}};
    }
    const std::uint16_t t0 = rd16(aram, sfxHeaderAram);
    if (!(t0 > sfxHeaderAram && t0 <= sfxHeaderAram + 16 && t0 < kAramSize)) {
        return {.error = {.code = base::Code::CorruptHeader,
                          .detail = "konami n-spc sfx: invalid SFX section header"}};
    }
    const int tracks = std::clamp<int>(static_cast<int>(t0 - sfxHeaderAram) / 2, 1, 8);
    // Stage a synthetic 8-word section header + 2-word playlist in the song area ($3C10/$3C20)
    // without touching driver code or resident samples.
    const std::uint16_t stageSection = 0x3C20;
    const std::uint16_t stagePlaylist = 0x3C10;
    for (int t = 0; t < 8; ++t) {
        const std::uint16_t tp = (t < tracks)
                                     ? rd16(aram, sfxHeaderAram + static_cast<std::uint32_t>(t) * 2u)
                                     : 0;
        aram[stageSection + static_cast<std::size_t>(t) * 2u] = static_cast<std::uint8_t>(tp & 0xFFu);
        aram[stageSection + static_cast<std::size_t>(t) * 2u + 1u] =
            static_cast<std::uint8_t>((tp >> 8) & 0xFFu);
    }
    aram[stagePlaylist] = static_cast<std::uint8_t>(stageSection & 0xFFu);
    aram[stagePlaylist + 1] = static_cast<std::uint8_t>((stageSection >> 8) & 0xFFu);
    aram[stagePlaylist + 2] = 0x00;
    aram[stagePlaylist + 3] = 0x00;
    aram[probe.cursorZp] = static_cast<std::uint8_t>(stagePlaylist & 0xFFu);
    aram[probe.cursorZp + 1] = static_cast<std::uint8_t>((stagePlaylist >> 8) & 0xFFu);
    const std::int32_t konamiInc = findPattern(aram, kPtnIncSectionPtrKonami);
    if (konamiInc >= 0) {
        const std::uint8_t baseZp = aram[static_cast<std::size_t>(konamiInc) + 16];
        aram[baseZp] = 0x00;
        aram[baseZp + 1] = 0x00;
    }
    return {.value = std::move(out), .error = {}};
}

}  // namespace akseq::codec::snes
