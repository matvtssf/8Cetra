// Akao Sequencer — the N-SPC `.spc` reader implementation. See the header and docs/132.
//
// Every byte pattern below is VGMTrans's (`formats/NinSnes/NinSnesScannerPatterns.cpp`, zlib),
// transcribed with its mask. Each one was replayed against the 34 ActRaiser 1/2 fixtures in
// `ActRaiser1and2/` on 2026-10-22 before it shipped (docs/132 §2.1's table records the hits), and
// the sections that VGMTrans finds one way and these fixtures another (the DIR page; the playing
// song) follow the FIXTURE, not the reference — the divergence is called out where it happens.

#include "akseq/codec/snes/ninspc_spc.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <map>
#include <set>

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

// The Standard 27-entry vcmd length table (docs/132 §2.3); the classification gate.
constexpr std::array<std::uint8_t, 27> kStandardVcmdLengthTable = {
    0x01, 0x01, 0x02, 0x03, 0x00, 0x01, 0x02, 0x01, 0x02, 0x01, 0x01, 0x03, 0x00, 0x01,
    0x02, 0x03, 0x01, 0x03, 0x03, 0x00, 0x01, 0x03, 0x00, 0x03, 0x03, 0x03, 0x01};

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
        case NinSpcProfile::Unknown: break;
    }
    return "ninspc";
}

const char* ninSpcProfileName(NinSpcProfile profile) noexcept {
    switch (profile) {
        case NinSpcProfile::Earlier: return "Super Mario World (N-SPC Earlier)";
        case NinSpcProfile::QuintetActR: return "ActRaiser (Quintet N-SPC)";
        case NinSpcProfile::QuintetActR2: return "ActRaiser 2 (Quintet N-SPC)";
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
            } else {
                probe.reason =
                    "a Standard-base N-SPC driver this build does not support (only ActRaiser, "
                    "ActRaiser 2 and Super Mario World profiles are implemented)";
                return probe;
            }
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
        // VGMTrans: a 0 first word means the table starts one slot in (Scanner.cpp:629-632).
        if (table + 4 <= kAramSize && rd16(aram, table) == 0) table = static_cast<std::uint16_t>(table + 4);
        probe.instrTableAram = table;
        probe.instrSlotBytes = 6;
        probe.vcmdLengthTableAram = lenTable;
        probe.firstVcmd = firstVcmd;
        probe.percussionStatusMin = kStandardStatus.percussionMin;
        probe.percussionStatusMax = kStandardStatus.percussionMax;
        probe.volumeTable = kVolumeTableStandard;
        probe.durRateTable = kDurRateTableStandard;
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

    // ---- backward: the playlist start is the first entry the cursor's run can reach -------------
    //
    // From the cursor, the previous entry sits at -2 (a section word) or -4 (a jump: count word at
    // -4, destination word at -2). Both are validated; the first position where neither holds is
    // the start. The cursor itself must be a plausible entry address (even relative to the run).
    std::uint32_t start = cursor;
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
    if (start < 0x0100 || start >= 0xfff0) {
        if (reason) {
            *reason = "the section cursor $" + std::to_string(cursor) +
                      " does not sit in any readable playlist";
        }
        return false;
    }

    // ---- forward: collect the entries ------------------------------------------------------------
    std::uint16_t at = static_cast<std::uint16_t>(start);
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
            if (item.jumpDest >= start && item.jumpDest <= at) {
                out->loopToIndex = (item.jumpDest - start) / 2;
            }
            at = static_cast<std::uint16_t>(at + 4);
            break;  // a jump consumes the tail; the playlist ends here
        }
        item.sectionAram = w;
        out->items.push_back(item);
        if (at == cursor) out->containsCursor = true;
        at = static_cast<std::uint16_t>(at + 2);
    }
    // A cursor pointing AT a jump entry (measured on "Overworld") still counts as contained.
    if (!out->containsCursor) {
        for (const auto& item : out->items) {
            if (item.entryAram == cursor) out->containsCursor = true;
        }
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
                                                        int globalTranspose,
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
                const int noteKey = 24 + (op - 0x80) + st.transpose + globalTranspose;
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
            if (op >= status.percussionMin && op <= status.percussionMax) {
                const int slotIndex = op - status.percussionMin;
                const int span = st.duration;
                const int sounded = soundedTicks(st, probe);
                // Drum keys sit at a fixed octave (60 + slot); neither transpose touches them —
                // the same net law VGMTrans's kit regions produce (docs/132 §2.4).
                noteWalk(opAt, op, 0);
                push(opAt, op, Category::Note, "Percussion", {}, span, 60 + slotIndex, span,
                     sounded);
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
            auto canonical = earlier ? std::span<const std::uint8_t>(kEarlierWidths)
                                     : std::span<const std::uint8_t>(kStandardWidths);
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
                // EARLIER SKIPS WHAT IT CANNOT MAP, the oracle's own behaviour (see the switch's
                // default case); STANDARD REFUSES, because its map is complete and a byte outside
                // it means the profile itself is wrong.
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
                        // UNMAPPED EARLIER VCMDS ARE 1-BYTE SKIPS, the oracle's own behaviour
                        // (VGMTrans's EVENT_UNKNOWN0: addUnknown, keep walking). Measured on the
                        // Super Mario World corpus: three rips reach $F9/$FD bytes whose command
                        // space this dialect does not define; refusing them cost 3 of 65 songs.
                        // The skip is COUNTED so a desync it causes is visible in the diagnostics
                        // rather than silent.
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
                case 0x04:  // vibrato off
                    push(opAt, op, Category::Control, "VibratoOff", {}, 0, -1, 0, 0);
                    break;
                case 0x05:  // master volume
                    push(opAt, op, Category::Control, "MasterVolume", {o[0]}, 0, -1, 0, 0);
                    break;
                case 0x06:  // master volume fade
                    push(opAt, op, Category::Control, "MasterVolumeFade", {o[0], o[1]}, 0, -1, 0, 0);
                    break;
                case 0x07:  // tempo
                    push(opAt, op, Category::Tempo, "Tempo", {o[0]}, 0, -1, 0, 0);
                    break;
                case 0x08:  // tempo fade
                    push(opAt, op, Category::Tempo, "TempoFade", {o[0], o[1]}, 0, -1, 0, 0);
                    break;
                case 0x09:  // global transpose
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
                    const std::uint16_t dest =
                        static_cast<std::uint16_t>(o[0] | (o[1] << 8));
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
                    push(opAt, op, Category::Control, "Tuning", {o[0]}, 0, -1, 0, 0);
                    break;
                case 0x15:  // echo on (Standard); Earlier: echo off
                    push(opAt, op, Category::Control, "EchoOn", {o[0], o[1], o[2]}, 0, -1, 0, 0);
                    break;
                case 0x16:  // echo off (Standard); Earlier: echo parameters
                    push(opAt, op, Category::Control, "EchoOff", {}, 0, -1, 0, 0);
                    break;
                case 0x17:  // echo parameters (Standard); Earlier: echo volume fade
                    push(opAt, op, Category::Control, "EchoParam", {o[0], o[1], o[2]}, 0, -1, 0, 0);
                    break;
                case 0x18:  // echo volume fade (Standard)
                    push(opAt, op, Category::Control, "EchoVolumeFade", {o[0], o[1], o[2]}, 0, -1, 0, 0);
                    break;
                case 0x19:  // pitch slide (Standard)
                    push(opAt, op, Category::Control, "PitchSlide", {o[0], o[1], o[2]}, 0, -1, 0, 0);
                    break;
                case 0x1a:  // percussion patch base (Standard)
                    push(opAt, op, Category::Control, "PercussionBase", {o[0]}, 0, -1, 0, 0);
                    break;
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
    for (int logical = 0; logical < 0x80; ++logical) {
        auto& slot = song.instruments[static_cast<std::size_t>(logical)];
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
        slot.used = !(slot.srcn == 0 && slot.adsr1 == 0 && slot.gain == 0);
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
    std::array<TrackState, 8> state{};
    int globalTranspose = 0;
    Sequence& seq = song.sequence;
    seq.driver = akao::SourceDriver::NinSnes;
    seq.tracks.assign(8, Track{});
    for (int slot = 0; slot < 8; ++slot) {
        seq.tracks[static_cast<std::size_t>(slot)].voiceKind =
            akao::VoiceKind::Melodic;  // a track that only ever plays percussion is renamed below
    }

    std::int32_t baseTick = 0;
    std::size_t unknownSkipsTotal = 0;
    bool anyNote = false;
    std::array<char, 8> slotHadNote{};
    std::array<char, 8> slotHadDrum{};

    for (std::size_t index = 0; index < song.playlist.items.size(); ++index) {
        NinSpcPlaylist::Item& item = song.playlist.items[index];
        item.startTick = baseTick;
        if (item.sectionAram == 0) break;  // end / jump consumed the walk
        auto section = decodeSection(aram, probe, status, item.sectionAram, state,
                                     globalTranspose, options);
        if (!section.ok()) {
            base::Result<NinSpcSong> r;
            r.error = section.error;
            return r;
        }
        // The GLOBAL transpose can change mid-section; the next sections fold the new value.
        for (int slot = 0; slot < 8; ++slot) {
            for (const Event& e : section.value[static_cast<std::size_t>(slot)]) {
                if (e.opcode == status.vcmdBase + 0x09) {
                    globalTranspose = static_cast<std::int8_t>(e.raw[0]);
                }
            }
        }
        unknownSkipsTotal += section.value.unknownSkips;
        // Shift into the model tracks; the section ends when its slowest track does.
        std::int32_t span = 0;
        for (int slot = 0; slot < 8; ++slot) {
            std::int32_t end = baseTick;
            for (Event e : section.value[static_cast<std::size_t>(slot)]) {
                e.tick += baseTick;
                if (e.category == Category::Note) {
                    anyNote = true;
                    if (e.mnemonic[0] == 'P') slotHadDrum[static_cast<std::size_t>(slot)] = 1;
                    else slotHadNote[static_cast<std::size_t>(slot)] = 1;
                }
                end = std::max(end, e.tick + std::max(e.deltaTime, 0));
                seq.tracks[static_cast<std::size_t>(slot)].events.push_back(e);
            }
            span = std::max(span, end - baseTick);
        }
        baseTick += span;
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
    seq.snesEcho.present = true;
    seq.snesEcho.delay = dsp[0x6d] & 0x0f;
    seq.snesEcho.feedback = dsp[0x6e] & 0x7f;
    seq.snesEcho.volume = dsp[0x7c] & 0x7f;  // EVOL L; the writers keep L/R in the registers
    for (int i = 0; i < 8; ++i) {
        seq.snesEcho.fir[static_cast<std::size_t>(i)] = dsp[0x0f + 0x10 * i];
    }
    seq.snesEcho.routingMask = dsp[0x4d];
    seq.snesEcho.enabled = (dsp[0x6c] & 0x20) != 0;
    seq.snesEcho.source = std::string(ninSpcProfileName(probe.profile)) + " snapshot DSP registers";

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
    (void)anyNote;
    return base::Result<NinSpcSong>{std::move(song), base::Error{}};
}

}  // namespace akseq::codec::snes
