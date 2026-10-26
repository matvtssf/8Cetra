// Akao Sequencer — the Super Mario All-Stars cartridge reader implementation.
// See the header for the measured contract; docs/132 section 9 is the round's record.

#include "akseq/codec/snes/ninspc_smas_rom.h"

#include "akseq/codec/snes/ninspc_spc.h"

#include "akseq/base/error.h"

#include <algorithm>
#include <cstring>
#include <vector>

namespace akseq::codec::snes {
namespace {

// ---- THE MEASURED ANCHORS (stock USA image, 2026-10-25) --------------------------------------
//
// Every block is found by its own CONTENT; nothing is located by the cartridge's file format, so a
// dump with the same data reads the same. The ARAM destinations and the two driver pieces'
// lengths are the game loader's own measured map: the driver is uploaded in two pieces (a 0x340
// byte tail at the end of one ROM bank and a 0x1DC0 byte block elsewhere), the instrument table is
// a 0x9C byte block at ARAM $3D00 (where the driver's `$E0` handler instruction names it), and the
// five song batches are single-descriptor blocks landing at ARAM $C000.
constexpr std::uint8_t kDriverPatternA[16] = {0x20, 0xCD, 0xCF, 0xBD, 0xE8, 0x00, 0x5D, 0xAF,
                                              0xC8, 0xE0, 0xD0, 0xFB, 0xCD, 0x00, 0xD5, 0x00};
constexpr std::uint16_t kDriverAramA = 0x0500;
constexpr std::uint16_t kDriverLenA = 0x0340;
constexpr std::uint8_t kDriverPatternB[16] = {0xCC, 0xC8, 0x03, 0xEB, 0x26, 0xF0, 0x05, 0x2D,
                                              0x3F, 0xA9, 0x13, 0xAE, 0xCD, 0x00, 0xC9, 0xCA};
constexpr std::uint16_t kDriverAramB = 0x0840;
constexpr std::uint16_t kDriverLenB = 0x1DC0;

constexpr std::uint8_t kInstrTablePattern[16] = {0x00, 0xFE, 0x6A, 0xB8, 0x05, 0xF0, 0x01, 0xFA,
                                                 0x6A, 0xB8, 0x02, 0xF0, 0x02, 0xFA, 0x6A, 0xB8};
constexpr std::uint16_t kInstrTableAram = 0x3D00;
constexpr std::uint16_t kInstrTableLen = 0x009C;

constexpr std::uint8_t kDirHead[16] = {0x00, 0x40, 0x1B, 0x40, 0x36, 0x40, 0x51, 0x40,
                                       0x36, 0x40, 0x51, 0x40, 0x6C, 0x40, 0x4D, 0x41};
constexpr std::uint16_t kDirPageAram = 0x3C00;

// The five song upload blocks, each identified by its first 24 payload bytes. The block's
// descriptor immediately precedes the payload, so its length is the cartridge's own.
constexpr std::uint8_t kSongBlockPatterns[5][24] = {
    {0x04, 0xC0, 0x96, 0xC2, 0x1E, 0xC0, 0x0E, 0xC0, 0xFF, 0x00, 0x06, 0xC0,
     0x00, 0x00, 0x2E, 0xC0, 0xE1, 0xC0, 0x19, 0xC1, 0x7F, 0xC1, 0xE6, 0xC1},
    {0xAC, 0xE1, 0x2A, 0xC0, 0x5F, 0xC8, 0x92, 0xE5, 0x42, 0xE8, 0x8B, 0xCC,
     0x8B, 0xCC, 0x12, 0xCF, 0x4D, 0xDD, 0x09, 0xDE, 0xD4, 0xDE, 0x7F, 0xE0},
    {0x3F, 0xCC, 0x3F, 0xCC, 0x3F, 0xCC, 0xA3, 0xD4, 0x9A, 0xDB, 0xF5, 0xD8,
     0xB5, 0xE2, 0x35, 0xDA, 0x5D, 0xCA, 0xD9, 0xCA, 0x0E, 0xC2, 0xA2, 0xC1},
    {0x24, 0xC2, 0xC5, 0xC6, 0x00, 0xCC, 0x54, 0xDE, 0xE8, 0xCE, 0x7E, 0xD3,
     0x75, 0xC1, 0x05, 0xD6, 0xB7, 0xD7, 0x88, 0xD8, 0x05, 0xD9, 0xBC, 0xD9},
    {0xCF, 0xC0, 0x36, 0xC8, 0xF8, 0xCA, 0x03, 0xCC, 0x37, 0xCE, 0xFD, 0xCF,
     0x20, 0xC0, 0xB1, 0xD2, 0xBD, 0xD3, 0xFC, 0xD4, 0xC6, 0xD5, 0x52, 0xD7},
};
constexpr std::uint16_t kSongBlockAram = 0xC000;

// The measured percussion base (ZP $5F) of the All-Stars driver, identical in every rip; the
// Standard-base probe reads the same live cell the ActRaiser branch does.
constexpr std::uint16_t kPercussionBaseZp = 0x005F;
constexpr std::uint8_t kPercussionBase = 0x1A;

// The stock driver's DSP register block, taken from the "101 Title" capture (the runtime state a
// snapshot of the driver's own world carries; the songs override the echo state with their own
// commands). 128 bytes.
constexpr std::uint8_t kSmasDspBlock[0x80] = {
    0x12, 0x12, 0x21, 0x03, 0x05, 0xA9, 0x6A, 0xB8, 0x00, 0x00, 0x00, 0x00, 0x60, 0x32, 0x00, 0x7F,
    0x1F, 0x1F, 0x8F, 0x01, 0x00, 0xFE, 0x6A, 0xB8, 0x00, 0x00, 0x00, 0x00, 0x60, 0x00, 0x00, 0x00,
    0x25, 0x25, 0xF3, 0x07, 0x12, 0x8F, 0xED, 0xB8, 0x00, 0x00, 0x00, 0x00, 0x3C, 0x00, 0x00, 0x00,
    0x0E, 0x1D, 0xE4, 0x08, 0x00, 0xFE, 0x6A, 0xB8, 0x00, 0x00, 0x00, 0x00, 0x3C, 0x00, 0x00, 0x00,
    0x09, 0x34, 0xB5, 0x04, 0x00, 0xFE, 0x6A, 0xB8, 0x00, 0x00, 0x00, 0x00, 0x45, 0xD9, 0x00, 0x00,
    0x24, 0x24, 0xEE, 0x07, 0x03, 0xAE, 0x2F, 0xB8, 0x00, 0x00, 0x00, 0x00, 0x00, 0x3C, 0x00, 0x00,
    0x25, 0x25, 0xEF, 0x0F, 0x08, 0x8C, 0xE0, 0x70, 0x00, 0x00, 0x00, 0x00, 0x00, 0x2C, 0x00, 0x00,
    0x08, 0x04, 0xEF, 0x0F, 0x09, 0x0E, 0x6A, 0x40, 0x00, 0x00, 0x00, 0x00, 0x80, 0x02, 0x00, 0x00,
};

[[nodiscard]] std::uint16_t rd16(std::span<const std::uint8_t> bytes, std::size_t at) {
    if (at + 1 >= bytes.size()) return 0;
    return static_cast<std::uint16_t>(bytes[at] | (bytes[at + 1] << 8));
}

[[nodiscard]] std::int32_t findPattern(std::span<const std::uint8_t> rom,
                                       const std::uint8_t* pattern, std::size_t size) {
    const auto it = std::search(rom.begin(), rom.end(), pattern, pattern + size);
    return it == rom.end() ? -1 : static_cast<std::int32_t>(it - rom.begin());
}

// A verbatim upload block of the game's own loader, `[u16 length][u16 ARAM destination][payload]`.
struct UploadBlock {
    std::uint32_t payloadRom = 0;
    std::uint16_t aramDest = 0;
    std::uint16_t length = 0;
};

// A descriptor chain: `[u16 length][u16 dest][payload]` blocks terminated by a zero length.
// Returns false when the bytes at `at` are not such a chain.
[[nodiscard]] bool readChain(std::span<const std::uint8_t> rom, std::uint32_t at,
                             std::vector<UploadBlock>* out) {
    out->clear();
    for (int guard = 0; guard < 32; ++guard) {
        if (static_cast<std::size_t>(at) + 4 > rom.size()) return false;
        const std::uint16_t length = rd16(rom, at);
        const std::uint16_t dest = rd16(rom, static_cast<std::size_t>(at) + 2);
        if (length == 0) return !out->empty();  // the loader's terminator
        if (length < 4 || dest < 0x0100 || dest == 0xFFFF ||
            static_cast<std::uint32_t>(dest) + length > 0x10000 ||
            static_cast<std::size_t>(at) + 4 + length > rom.size()) {
            return false;
        }
        UploadBlock block;
        block.payloadRom = at + 4;
        block.aramDest = dest;
        block.length = length;
        out->push_back(block);
        at += 4u + length;
    }
    return false;
}

// One song upload block, resolved from its content pattern: the descriptor immediately before the
// payload gives the block's length (the cartridge's own word).
struct SongBlock {
    std::uint32_t payloadRom = 0;
    std::uint16_t length = 0;
    std::uint16_t tag = 0;  // the block's first word: the song table's content signature
};

[[nodiscard]] bool resolveSongBlocks(std::span<const std::uint8_t> rom,
                                     std::vector<SongBlock>* out) {
    out->clear();
    for (const auto& pattern : kSongBlockPatterns) {
        const std::int32_t hit = findPattern(rom, pattern, sizeof(pattern));
        if (hit < 4) return false;
        const std::uint32_t payload = static_cast<std::uint32_t>(hit);
        const std::uint16_t length = rd16(rom, payload - 4);
        const std::uint16_t dest = rd16(rom, static_cast<std::size_t>(payload) - 2);
        if (dest != kSongBlockAram || length < sizeof(pattern) ||
            static_cast<std::uint32_t>(payload) + length > rom.size()) {
            return false;
        }
        SongBlock block;
        block.payloadRom = payload;
        block.length = length;
        block.tag = rd16(rom, payload);
        out->push_back(block);
    }
    return !out->empty();
}

// Copy one block into the assembled ARAM image (bounds were validated by the chain reader).
void copyBlock(std::span<const std::uint8_t> rom, std::span<std::uint8_t> aram,
               std::uint32_t payloadRom, std::uint16_t aramDest, std::uint16_t length) {
    if (static_cast<std::size_t>(aramDest) + length > aram.size()) return;
    if (static_cast<std::size_t>(payloadRom) + length > rom.size()) return;
    std::memcpy(aram.data() + aramDest, rom.data() + payloadRom, length);
}

struct Anchors {
    std::uint32_t driverRomA = 0;
    std::uint32_t driverRomB = 0;
    std::uint32_t instrTableRom = 0;
    std::uint32_t dirRom = 0;
    std::vector<UploadBlock> sampleChain;
    std::vector<SongBlock> songBlocks;
};

// Resolve every content anchor the cartridge must carry. `reason` names the first missing one.
[[nodiscard]] bool resolveAnchors(std::span<const std::uint8_t> rom, Anchors* anchors,
                                  std::string* reason) {
    const auto fail = [reason](const char* what) {
        if (reason != nullptr) *reason = what;
        return false;
    };
    const std::int32_t driverA = findPattern(rom, kDriverPatternA, sizeof(kDriverPatternA));
    if (driverA < 0) return fail("the All-Stars sound driver image was not found in the cartridge");
    const std::int32_t driverB = findPattern(rom, kDriverPatternB, sizeof(kDriverPatternB));
    if (driverB < 0) return fail("the All-Stars sound driver image's second block was not found");
    const std::int32_t instr = findPattern(rom, kInstrTablePattern, sizeof(kInstrTablePattern));
    if (instr < 0) return fail("the All-Stars music instrument table was not found");
    const std::int32_t dir = findPattern(rom, kDirHead, sizeof(kDirHead));
    if (dir < 4) return fail("the All-Stars sample directory was not found");
    anchors->driverRomA = static_cast<std::uint32_t>(driverA);
    anchors->driverRomB = static_cast<std::uint32_t>(driverB);
    anchors->instrTableRom = static_cast<std::uint32_t>(instr);
    anchors->dirRom = static_cast<std::uint32_t>(dir);
    // The sample chain: the directory block's descriptor sits immediately before the directory
    // payload, and the chain also names the BRR bank that follows it.
    if (!readChain(rom, anchors->dirRom - 4, &anchors->sampleChain)) {
        return fail("the All-Stars sample directory's upload descriptor chain was not found");
    }
    if (anchors->sampleChain.empty() || anchors->sampleChain.front().payloadRom != anchors->dirRom ||
        anchors->sampleChain.front().aramDest != kDirPageAram) {
        return fail("the All-Stars sample directory's upload descriptor does not start at the "
                    "directory page");
    }
    if (!resolveSongBlocks(rom, &anchors->songBlocks)) {
        return fail("the All-Stars song upload blocks were not found");
    }
    if (anchors->songBlocks.size() != 5) {
        return fail("the All-Stars cartridge does not carry the five song upload blocks this "
                    "build reads");
    }
    return true;
}

}  // namespace

NinSpcSmasRomProbe probeNinSpcSmasRom(std::span<const std::uint8_t> rom) {
    NinSpcSmasRomProbe probe;
    if (rom.size() < 0x10000) {
        probe.reason = "the image is smaller than a Super Famicom cartridge";
        return probe;
    }
    Anchors anchors;
    if (!resolveAnchors(rom, &anchors, &probe.reason)) return probe;
    // Every table row's block tag must name one of the resolved blocks, or the song table does not
    // belong to this image (and a fabricated list would be worse than a refusal).
    for (std::size_t i = 0; i < ninSpcSmasRomSongCount(); ++i) {
        const NinSpcSmasRomSong& row = ninSpcSmasRomSong(i);
        const bool found = std::any_of(anchors.songBlocks.begin(), anchors.songBlocks.end(),
                                       [&row](const SongBlock& block) {
                                           return block.tag == row.blockTag;
                                       });
        if (!found) {
            probe.reason = "the cartridge's song upload blocks do not carry this build's song "
                           "table — a soundtrack this build does not read";
            return probe;
        }
    }
    probe.isSmasRom = true;
    probe.driverRomA = anchors.driverRomA;
    probe.driverRomB = anchors.driverRomB;
    probe.sampleDirRom = anchors.dirRom;
    probe.songBlocks = static_cast<std::uint32_t>(anchors.songBlocks.size());
    probe.songCount = ninSpcSmasRomSongCount();
    return probe;
}

std::size_t ninSpcSmasRomSongCount() { return 95; }

const NinSpcSmasRomSong& ninSpcSmasRomSong(std::size_t index) {
    // THE SONG TABLE, measured from the 99 All-Stars rips in `SMW/` (2026-10-25): the section
    // cursor each capture holds, the upload block that was resident (its first word), the rip's
    // code (provenance for the title) and the game it belongs to. The four rips whose capture
    // holds no playing song (cursor $0000: the Nintendo logo and the two intro chatters, plus one
    // screen-transition capture) are deliberately NOT rows — a row that opens nothing is worse
    // than a named absence.
    static constexpr NinSpcSmasRomSong kSongs[] = {
        {0xC008, 0xC004, 4, 0, "Title"},
        {0xC29A, 0xC004, 5, 0, "Game Select"},
        {0xC008, 0xC004, 7, 0, "Screen Up"},
        {0xEC70, 0xE1AC, 101, 1, "Title"},
        {0xC02E, 0xE1AC, 102, 1, "Overworld"},
        {0xE081, 0xE1AC, 103, 1, "Course Clear"},
        {0xDC7C, 0xE1AC, 104, 1, "Going Underground"},
        {0xCC8F, 0xE1AC, 105, 1, "Underworld"},
        {0xCF16, 0xE1AC, 106, 1, "Castle"},
        {0xE596, 0xE1AC, 107, 1, "King Bowser"},
        {0xC863, 0xE1AC, 108, 1, "Swimming"},
        {0xE846, 0xE1AC, 109, 1, "Last Battle"},
        {0xDED6, 0xE1AC, 110, 1, "World Clear"},
        {0xD234, 0xE1AC, 111, 1, "Ending"},
        {0xE1B0, 0xE1AC, 112, 1, "Bonus"},
        {0xDA4C, 0xC224, 113, 1, "Invincible"},
        {0xDD53, 0xE1AC, 114, 1, "Time Up Warning"},
        {0xDD51, 0xE1AC, 115, 1, "Player Down"},
        {0xDE0B, 0xE1AC, 116, 1, "Game Over"},
        {0xF1BE, 0xE1AC, 117, 2, "Lost Levels Title"},
        {0xD897, 0xE1AC, 118, 2, "Lost Levels Ending"},
        {0xE1B2, 0xE1AC, 119, 1, "Overworld (Hurry Up)"},
        {0xCC8F, 0xE1AC, 120, 1, "Underworld (Hurry Up)"},
        {0xCF16, 0xE1AC, 121, 1, "Castle (Hurry Up)"},
        {0xC863, 0xE1AC, 122, 1, "Swimming (Hurry Up)"},
        {0xE596, 0xE1AC, 123, 1, "King Bowser (Hurry Up)"},
        {0xE846, 0xE1AC, 124, 1, "Last Battle (Hurry Up)"},
        {0xE1B0, 0xE1AC, 125, 1, "Bonus (Hurry Up)"},
        {0xD0B9, 0xE1AC, 126, 1, "Invincible (Hurry Up)"},
        {0xE588, 0xCC3F, 201, 3, "Title"},
        {0xD4A7, 0xCC3F, 202, 3, "Player Select"},
        {0xD4A7, 0xCC3F, 203, 3, "Overworld"},
        {0xD4A7, 0xCC3F, 204, 3, "Underworld"},
        {0xDBA0, 0xCC3F, 205, 3, "Subspace"},
        {0xC1A4, 0xCC3F, 206, 3, "Power Up Fanfare"},
        {0xD4A7, 0xCC3F, 207, 3, "Birdo"},
        {0xD4A7, 0xCC3F, 208, 3, "Victory"},
        {0xD4A7, 0xCC3F, 209, 3, "World Clear"},
        {0xD4A7, 0xCC3F, 210, 3, "Bonus Game"},
        {0xE2B9, 0xCC3F, 211, 3, "Wart"},
        {0xC303, 0xCC3F, 212, 3, "Ending"},
        {0xDA4C, 0xC224, 213, 3, "Invincible"},
        {0xD4A7, 0xCC3F, 214, 3, "Warp"},
        {0xD4A7, 0xCC3F, 215, 3, "Player Down"},
        {0xD4A7, 0xCC3F, 216, 3, "Game Over"},
        {0xE8E6, 0xC224, 301, 4, "Title"},
        {0xC83A, 0xC0CF, 302, 4, "Grass Land"},
        {0xCAFC, 0xC0CF, 303, 4, "Desert Land"},
        {0xCC07, 0xC0CF, 304, 4, "Ocean Land"},
        {0xCE3B, 0xC0CF, 305, 4, "Giant Land"},
        {0xCFFF, 0xC0CF, 306, 4, "Sky Land"},
        {0xD2B5, 0xC0CF, 307, 4, "Ice Land"},
        {0xD3C1, 0xC0CF, 308, 4, "Pipe Land"},
        {0xD500, 0xC0CF, 309, 4, "Dark Land"},
        {0xD5CA, 0xC0CF, 310, 4, "Warp Zone"},
        {0xD944, 0xC0CF, 311, 4, "Music Box"},
        {0xC6C7, 0xC224, 312, 4, "Overworld"},
        {0xC226, 0xC224, 313, 4, "Athletic"},
        {0xCC8F, 0xE1AC, 314, 4, "Underworld"},
        {0xD170, 0xC0CF, 315, 4, "In the Clouds"},
        {0xCC04, 0xC224, 316, 4, "Swimming"},
        {0xD9BE, 0xC224, 317, 4, "Course Clear"},
        {0xE134, 0xC224, 318, 4, "Enemy Battle"},
        {0xD609, 0xC224, 319, 4, "Fortress"},
        {0xDBC9, 0xC224, 320, 4, "King's Chamber"},
        {0xDC9C, 0xC224, 321, 4, "Airship"},
        {0xE470, 0xC224, 322, 4, "Boss Battle"},
        {0xD907, 0xC224, 323, 4, "Fireworks"},
        {0xDFC7, 0xC224, 324, 4, "World Clear"},
        {0xF3B2, 0xC224, 325, 4, "Princess' Message"},
        {0xF300, 0xC224, 326, 4, "Message From Bowser"},
        {0xCEEA, 0xC224, 327, 4, "The Evil King Bowser"},
        {0xE82A, 0xC224, 328, 4, "Defeat of Bowser"},
        {0xDFC9, 0xC224, 329, 4, "Chamber Open"},
        {0xC0D1, 0xC0CF, 330, 4, "Ending"},
        {0xD756, 0xC0CF, 331, 4, "Toad's House"},
        {0xD8C5, 0xC0CF, 332, 4, "Bonus Game"},
        {0xC024, 0xC0CF, 333, 4, "Bonus Win"},
        {0xEFCB, 0xC224, 334, 4, "Battle Mode"},
        {0xDA4C, 0xC224, 335, 4, "Invincible"},
        {0xDD53, 0xE1AC, 336, 4, "Time Up Warning"},
        {0xD7B9, 0xC224, 337, 4, "Player Down"},
        {0xD88A, 0xC224, 338, 4, "Game Over"},
        {0xC6C7, 0xC224, 339, 4, "Overworld (Hurry Up)"},
        {0xC226, 0xC224, 340, 4, "Athletic (Hurry Up)"},
        {0xD382, 0xC224, 341, 4, "Underworld (Hurry Up)"},
        {0xC034, 0xC224, 342, 4, "In the Clouds (Hurry Up)"},
        {0xCC04, 0xC224, 343, 4, "Swimming (Hurry Up)"},
        {0xE134, 0xC224, 344, 4, "Enemy Battle (Hurry Up)"},
        {0xD609, 0xC224, 345, 4, "Fortress (Hurry Up)"},
        {0xDC9C, 0xC224, 346, 4, "Airship (Hurry Up)"},
        {0xE470, 0xC224, 347, 4, "Boss Battle (Hurry Up)"},
        {0xCEEA, 0xC224, 348, 4, "The Evil King Bowser (Hurry Up)"},
        {0xDE58, 0xC224, 349, 4, "Toad's House (Hurry Up)"},
        {0xDA4C, 0xC224, 350, 4, "Invincible (Hurry Up)"},
    };
    return kSongs[std::min(index, std::size(kSongs) - 1)];
}

base::Result<std::vector<std::uint8_t>> buildNinSpcSmasRomSpc(
    std::span<const std::uint8_t> rom, const NinSpcSmasRomProbe& probe, std::size_t songIndex) {
    base::Result<std::vector<std::uint8_t>> result;
    const auto refuse = [&result](const std::string& detail) {
        result.error = {base::Code::UnsupportedVersion, detail};
        return result;
    };
    if (!probe.isSmasRom) {
        return refuse(probe.reason.empty() ? "not a Super Mario All-Stars cartridge this build "
                                             "reads"
                                           : probe.reason);
    }
    if (songIndex >= ninSpcSmasRomSongCount()) {
        return refuse("song index " + std::to_string(songIndex) + " is outside the All-Stars "
                                                                   "soundtrack");
    }
    Anchors anchors;
    std::string reason;
    if (!resolveAnchors(rom, &anchors, &reason)) return refuse(reason);

    const NinSpcSmasRomSong& row = ninSpcSmasRomSong(songIndex);
    const auto blockIt = std::find_if(anchors.songBlocks.begin(), anchors.songBlocks.end(),
                                      [&row](const SongBlock& block) {
                                          return block.tag == row.blockTag;
                                      });
    if (blockIt == anchors.songBlocks.end()) {
        return refuse("the upload block that carries '" + std::string(row.title) +
                      "' was not found in the cartridge");
    }

    constexpr std::size_t kHeaderSize = 0x100;
    constexpr std::size_t kAramSize = 0x10000;
    constexpr std::size_t kDspSize = 0x80;
    std::vector<std::uint8_t> spc(kHeaderSize + kAramSize + kDspSize, 0xFF);
    std::memcpy(spc.data(), "SNES-SPC700 Sound File Data v0.30", 33);
    spc[0x21] = 0x1A;
    spc[0x22] = 0x1A;
    spc[0x23] = 0x1A;
    const std::span<std::uint8_t> aram(spc.data() + kHeaderSize, kAramSize);
    // The cartridge's own driver image, instrument table, sample directory + BRR bank, and the
    // song's upload block. No bytes are synthesized: the fixture carries exactly these blocks.
    copyBlock(rom, aram, anchors.driverRomA, kDriverAramA, kDriverLenA);
    copyBlock(rom, aram, anchors.driverRomB, kDriverAramB, kDriverLenB);
    copyBlock(rom, aram, anchors.instrTableRom, kInstrTableAram, kInstrTableLen);
    for (const UploadBlock& block : anchors.sampleChain) {
        copyBlock(rom, aram, block.payloadRom, block.aramDest, block.length);
    }
    copyBlock(rom, aram, blockIt->payloadRom, kSongBlockAram, blockIt->length);
    // The zero-page state the decode reads: the captured section cursor, and the driver's
    // percussion base (ZP $5F) for the program resolver.
    aram[0x40] = static_cast<std::uint8_t>(row.playlistAram & 0xFF);
    aram[0x41] = static_cast<std::uint8_t>(row.playlistAram >> 8);
    aram[kPercussionBaseZp] = kPercussionBase;
    std::memcpy(spc.data() + kHeaderSize + kAramSize, kSmasDspBlock, kDspSize);

    // THE ACCEPTANCE TEST: the composed image must decode through the ordinary snapshot reader.
    // The SMAS profile claim landed (ninspc_spc.cpp, 2026-10-25), so a refusal here is a REAL decode
    // refusal and must say so — NOT the old "probe is a follow-up" placeholder, which would hide a
    // stream this build cannot read behind a limit that no longer exists.
    //
    // THREE STOCK RIPS ARE NAMED LIMITS, and the measured reason is the CAPTURE, not this
    // assembly: rip 114 and 336 ("Time Up Warning") and 329 ("Chamber Open") hold a section cursor
    // that does not point at a playlist — the words at the pointed address are not section headers
    // (their "track pointers" land outside the ARAM song window), so the decoder walks into sample
    // and directory bytes and meets $FF, outside the driver's 27-command table. The same decoder
    // refuses the RIP ITSELF with the same message (the gate asserts that), which is why these rows
    // are listed and refused by name rather than dropped or papered over.
    const base::Result<NinSpcSong> decoded = decodeNinSpcSpc(spc);
    if (!decoded.ok()) {
        return refuse("the All-Stars image for '" + std::string(row.title) +
                      "' assembled from the cartridge, but the shared N-SPC decode refused it: " +
                      decoded.error.detail);
    }
    if (decoded.value.sequence.noteCount == 0) {
        return refuse("the All-Stars image for '" + std::string(row.title) +
                      "' assembled but decoded to no notes");
    }
    result.value = std::move(spc);
    return result;
}

}  // namespace akseq::codec::snes
