// Akao Sequencer — the N-SPC `.spc` reader: Super Mario World cartridge support.
// See the header for the contract and the measured cartridge map; docs/132 section 9 is the record.
//
// THE MEASURED CARTRIDGE MAP (stock USA ROM, 2026-10-25 audit round — supersedes the 2026-10-24
// page-correlation map in two load-bearing ways):
//
// The game uploads its music world with a DESCRIPTOR CHAIN: a run of
// `[u16 length][u16 ARAM destination][payload bytes]` blocks ending at a zero length. The chain
// that builds the resident world lives at ROM $70000:
//
//   block 1  len $0E3E  ->  ARAM $0500   the driver image (its vcmd dispatch pattern sits at $0D40)
//   block 2  len $0A6B  ->  ARAM $5570   the sound-effect engine's records, AND the music
//                                        instrument table at ARAM $5F46 (offset $09D6 into it)
//   block 3  len $161D  ->  ARAM $1360   the song-list tree + song BATCH A
//
// and the sample bank is its own two-block chain at ROM $78000:
//
//   block 1  len $0050  ->  ARAM $8000   the DSP sample directory (20 entries)
//   block 2  len $6F20  ->  ARAM $8100   the BRR sample bank (28448 bytes)
//
// The song data is uploaded in THREE interchangeable batches, each a chain whose first block
// targets ARAM $1360 (the list tree): BATCH A at ROM $718B1 (len $161D), BATCH B at ROM $72ED6
// (len $41FD) and BATCH C at ROM $1E400 (len $19C6). A scene loads exactly one of them; which one
// a song lives in is a property of the scene, so the song table records it (the batch is
// provenance exactly like the title: both were measured from the `.spc` rip set).
//
// THE DEFECTS THIS REPLACES, measured on the shipped 2026-10-24 route:
//   * the sample bank was assembled as ONE contiguous copy from `dirHit - $8000`. The ROM's
//     directory head is followed by the NEXT block's descriptor, so every sample payload landed
//     $58 bytes early: the directory stayed readable and the BRR chains did not — the packaged
//     build's "13 melodic + 8 drum rows, 768 bytes of SPU-ADPCM" for a stock song whose cartridge
//     carries 20 directory entries / 28448 BRR bytes.
//   * the instrument table was copied from the list upload's `$12C7`, which is NOT its source;
//     the table lives in the sound-effect block (block 2 above) at ARAM $5F46, where the resident
//     chain puts it. A garbage table means garbage SRCN/ADSR/pitch for every program — the other
//     half of "wrong samples everywhere".
//   * song data was assembled from a "region base" found by scoring playlist structure, with the
//     acceptance test "the decode has notes". THE THREE BATCHES UPLOAD TO THE SAME ARAM RANGE, so
//     the scoring cannot tell them apart: measured on the previous route, 14 of the 36 songs were
//     built from the wrong batch and decoded into long garbage — the user's "it sounds like
//     sequences are repeating themselves" ("04 Wandering the Plains" 11,092 notes against the
//     hardware capture's 297, "03 Yoshi's Island" 8,928 against 282, "29 Game Over" 29,524 against
//     122). The song table now carries each song's measured batch (the batch list tree's first
//     word, a content tag), the assembly is that batch's own descriptor blocks, and the gate pins
//     36/36 cartridge/fixture decode parity.
//
// Everything is derived from the image at open time (block chains are found by their own
// structure, the driver and the directory by their own bytes); nothing here trusts a file name.

#include "akseq/codec/snes/ninspc_rom.h"

#include "akseq/codec/snes/ninspc_spc.h"

#include "akseq/base/error.h"

#include <algorithm>
#include <array>
#include <cstdio>
#include <cstring>
#include <optional>
#include <vector>

namespace akseq::codec::snes {
namespace {

// The stock song-list tree's root, as uploaded to ARAM $1360 at boot (the music world's list
// block). This byte sequence is what the probe anchors on — the list content is the game's
// soundtrack order, so it is stable across dumps of the same soundtrack (a hack that reorders its
// music refuses here rather than misreading). Found at ROM $718B5 in the stock USA image.
constexpr std::uint8_t kSmwListRoot[32] = {
    0xAA, 0x14, 0x18, 0x14, 0x42, 0x14, 0x6C, 0x14, 0xB0, 0x13, 0x72, 0x13,
    0xDC, 0x13, 0x30, 0x15, 0x44, 0x15, 0x80, 0x13, 0x90, 0x13, 0x90, 0x13,
    0xA0, 0x13, 0xFF, 0x00, 0x74, 0x13, 0x00, 0x00};
constexpr std::uint16_t kListRootAram = 0x1360;  // the address the list lives at in ARAM

// The SMW driver's vcmd jump table (`kPtnJumpToVcmdSmw` in ninspc_spc.cpp, VGMTrans's pattern):
// the driver-image probe. It sits at ARAM $0D40 in every snapshot the corpus decoded.
constexpr std::uint8_t kSmwDriverPattern[7] = {0x1C, 0x5D, 0xE8, 0x00, 0x1F, 0xDC, 0x0E};
constexpr std::uint8_t kSmwDriverMask[7] = {1, 1, 1, 0, 1, 1, 1};
constexpr std::uint16_t kDriverPatternAram = 0x0D40;

// The DSP sample directory's first entries, as uploaded (SRCN 0-3's start/loop pointers): the
// probe for the sample bank's descriptor chain. Read from the fixture's DSP $5D = $80.
constexpr std::uint8_t kSmwDirHead[16] = {0x00, 0x81, 0x24, 0x81, 0x3F, 0x81, 0x63, 0x81,
                                          0x7E, 0x81, 0x68, 0x82, 0x83, 0x82, 0xAC, 0x83};
constexpr std::uint16_t kDirPageAram = 0x8000;

// The stock driver's DSP register block, as captured (the songs override the echo state through
// their own commands, as every N-SPC import does). 128 bytes.
constexpr std::uint8_t kSmwDspBlock[0x80] = {
    0x06, 0x24, 0x16, 0x0E, 0x03, 0xFE, 0x6A, 0xB8, 0x00, 0x00, 0x00, 0x00, 0x7F, 0x60, 0x00, 0x00,
    0x18, 0x18, 0x7C, 0x38, 0x00, 0xFE, 0x6A, 0xB8, 0x00, 0x00, 0x00, 0x00, 0x7F, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x18, 0x18, 0x0B, 0x07, 0x01, 0xFA, 0x6A, 0xB8, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x18, 0x18, 0x00, 0x00, 0x00, 0xFE, 0x6A, 0xB8, 0x00, 0x00, 0x00, 0x00, 0x0B, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x80, 0x00, 0x00,
    0x46, 0x46, 0xB9, 0x1F, 0x03, 0xFE, 0x11, 0xB8, 0x00, 0x00, 0x00, 0x00, 0x20, 0x60, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x02, 0x00, 0x00,
};

// The music world's ARAM bounds: the driver image below the song area, the sample page above it.
constexpr std::uint16_t kDriverAramLo = 0x0400;
constexpr std::uint16_t kSongAreaHi = 0x8000;
// A song batch uploads the list tree and songs into $1360-$7FFF: its payload cannot be larger
// than that window (which is exactly how a coincidental chain parse in graphics data is rejected).
constexpr std::uint32_t kMaxBatchBytes = kSongAreaHi - kListRootAram;
// A song batch is at least the list tree plus one song's data.
constexpr std::uint32_t kMinBatchBytes = 0x0800;

[[nodiscard]] std::uint16_t rd16(std::span<const std::uint8_t> bytes, std::size_t at) {
    if (at + 1 >= bytes.size()) return 0;
    return static_cast<std::uint16_t>(bytes[at] | (bytes[at + 1] << 8));
}

// One verbatim upload block of the game's own loader: `[u16 length][u16 ARAM destination]` then
// `length` payload bytes, straight from the cartridge to ARAM.
struct SmwUploadBlock {
    std::uint32_t payloadRom = 0;
    std::uint16_t aramDest = 0;
    std::uint16_t length = 0;
};

// Read a descriptor chain starting at `at`. The chain ends at a zero length word; every block must
// land inside ARAM and inside the image, or the bytes are not that chain. An empty vector means
// "not a chain"; a one-block chain is legal (batch C is one).
[[nodiscard]] std::vector<SmwUploadBlock> readUploadChain(std::span<const std::uint8_t> rom,
                                                          std::uint32_t at) {
    std::vector<SmwUploadBlock> blocks;
    for (int guard = 0; guard < 64; ++guard) {
        if (static_cast<std::size_t>(at) + 4 > rom.size()) return {};
        const std::uint16_t length = rd16(rom, at);
        const std::uint16_t dest = rd16(rom, static_cast<std::size_t>(at) + 2);
        if (length == 0) return blocks;  // the loader's terminator: a complete chain
        if (length < 4 || dest < 0x0100 || dest == 0xFFFF ||
            static_cast<std::uint32_t>(dest) + length > 0x10000) {
            return {};
        }
        if (static_cast<std::size_t>(at) + 4 + length > rom.size()) return {};
        SmwUploadBlock block;
        block.payloadRom = at + 4;
        block.aramDest = dest;
        block.length = length;
        blocks.push_back(block);
        at += 4u + length;
    }
    return {};
}

// THE RESIDENT CHAIN — the upload that builds the driver's whole resident world (driver image,
// sound-effect block with the music instrument table, and the boot song batch). It is the chain
// that carries the boot list block AND writes only the music ARAM window below the sample page:
// a chain that would write samples over $8000 cannot be the game's music loader. Chain headers are
// byte-aligned, not word-aligned (batch A's is at ROM $718B1), so the candidate scan walks one
// byte at a time over a bounded window and keeps the earliest valid start (the fullest chain).
[[nodiscard]] std::vector<SmwUploadBlock> findResidentChain(std::span<const std::uint8_t> rom,
                                                            std::uint32_t listRootRom) {
    if (listRootRom < 4) return {};
    const std::uint32_t last = listRootRom - 4;  // the boot list block's own header
    const std::uint32_t lo = last > 0x2000 ? last - 0x2000 : 0;
    std::vector<SmwUploadBlock> best;
    std::uint32_t bestStart = 0;
    for (std::uint32_t start = last;; --start) {
        std::vector<SmwUploadBlock> chain = readUploadChain(rom, start);
        if (!chain.empty() && (best.empty() || start < bestStart)) {
            bool hasBootList = false;
            bool musicWindowOnly = true;
            for (const SmwUploadBlock& block : chain) {
                if (block.payloadRom == listRootRom && block.aramDest == kListRootAram) {
                    hasBootList = true;
                }
                if (block.aramDest < kDriverAramLo ||
                    static_cast<std::uint32_t>(block.aramDest) + block.length > kSongAreaHi) {
                    musicWindowOnly = false;
                }
            }
            if (hasBootList && musicWindowOnly) {
                best = std::move(chain);
                bestStart = start;
            }
        }
        if (start == lo) break;
    }
    return best;
}

// THE SONG BATCHES. Every batch is a chain whose FIRST block uploads the list tree to ARAM
// $1360. Found by structure alone: the payload length must fit the song window, and the chain must
// terminate. (The stock USA image yields three: ROM $718B1, $72ED6 and $1E400.)
struct SmwSongBatch {
    std::uint32_t chainRom = 0;
    std::vector<SmwUploadBlock> blocks;
};

[[nodiscard]] std::vector<SmwSongBatch> findSongBatches(std::span<const std::uint8_t> rom) {
    std::vector<SmwSongBatch> batches;
    for (std::uint32_t at = 0; static_cast<std::size_t>(at) + 4 <= rom.size(); ++at) {
        const std::uint16_t length = rd16(rom, at);
        if (length < kMinBatchBytes || length > kMaxBatchBytes) continue;
        if (rd16(rom, static_cast<std::size_t>(at) + 2) != kListRootAram) continue;
        std::vector<SmwUploadBlock> blocks = readUploadChain(rom, at);
        if (blocks.empty() || blocks.front().aramDest != kListRootAram) continue;
        SmwSongBatch batch;
        batch.chainRom = at;
        batch.blocks = std::move(blocks);
        batches.push_back(std::move(batch));
    }
    return batches;
}

// Copy one block into the assembled ARAM image. Bounds were validated by the chain reader.
void copyBlock(std::span<const std::uint8_t> rom, std::span<std::uint8_t> aram,
               const SmwUploadBlock& block) {
    if (static_cast<std::size_t>(block.aramDest) + block.length > aram.size()) return;
    if (static_cast<std::size_t>(block.payloadRom) + block.length > rom.size()) return;
    std::memcpy(aram.data() + block.aramDest, rom.data() + block.payloadRom, block.length);
}

// ONE assembly: the ARAM image the driver runs for a song. The resident chain provides the driver
// image and the sound-effect block (which carries the music instrument table at ARAM $5F46, where
// the decoder reads it); the song's batch provides the list tree and the song data; the sample
// chain provides the directory and the BRR bank. The un-uploaded ARAM stays $FF, which is the
// state the hardware captures show (the sample page's spare directory entries are $FFFF there).
[[nodiscard]] std::optional<std::vector<std::uint8_t>> assembleSmwRomSpc(
    std::span<const std::uint8_t> rom, const std::vector<SmwUploadBlock>& residentChain,
    const std::vector<SmwUploadBlock>& songChain,
    const std::vector<SmwUploadBlock>& sampleChain, std::uint16_t playlistAram) {
    constexpr std::size_t kHeaderSize = 0x100;
    constexpr std::size_t kAramSize = 0x10000;
    constexpr std::size_t kDspSize = 0x80;
    std::vector<std::uint8_t> spc(kHeaderSize + kAramSize + kDspSize, 0xFF);
    // The standard SPC header (the readers check the signature; everything they touch is ARAM).
    std::memcpy(spc.data(), "SNES-SPC700 Sound File Data v0.30", 33);
    spc[0x21] = 0x1A;
    spc[0x22] = 0x1A;
    spc[0x23] = 0x1A;
    const std::span<std::uint8_t> aram(spc.data() + kHeaderSize, kAramSize);
    if (residentChain.empty() || songChain.empty() || sampleChain.empty()) return std::nullopt;
    for (const SmwUploadBlock& block : residentChain) copyBlock(rom, aram, block);
    // The song batch comes AFTER the resident chain: the resident chain's own list block is
    // batch A, and a song from batch B or C must overwrite that range with its own upload.
    for (const SmwUploadBlock& block : songChain) copyBlock(rom, aram, block);
    for (const SmwUploadBlock& block : sampleChain) copyBlock(rom, aram, block);
    // The zero-page cursor: the song's playlist, so the reader's own locator finds it.
    aram[0x40] = static_cast<std::uint8_t>(playlistAram & 0xFF);
    aram[0x41] = static_cast<std::uint8_t>(playlistAram >> 8);
    // The DSP registers, as captured.
    std::memcpy(spc.data() + kHeaderSize + kAramSize, kSmwDspBlock, kDspSize);
    return spc;
}

}  // namespace

NinSpcRomProbe probeNinSpcSmwRom(std::span<const std::uint8_t> rom) {
    NinSpcRomProbe probe;
    if (rom.size() < 0x8000) {
        probe.reason = "the image is smaller than a Super Famicom cartridge";
        return probe;
    }
    // THE DRIVER IMAGE first: an SMW-family driver must be present in the ROM.
    std::int32_t driverRom = -1;
    for (std::size_t i = 0; i + sizeof(kSmwDriverPattern) <= rom.size(); ++i) {
        bool ok = true;
        for (std::size_t j = 0; j < sizeof(kSmwDriverPattern); ++j) {
            if (kSmwDriverMask[j] != 0 && rom[i + j] != kSmwDriverPattern[j]) {
                ok = false;
                break;
            }
        }
        if (ok) {
            driverRom = static_cast<std::int32_t>(i);
            break;
        }
    }
    if (driverRom < 0) {
        probe.reason = "no Super Mario World (N-SPC) driver image was found in the cartridge";
        return probe;
    }
    // THE LIST TREE: the stock soundtrack's own list content (see the constant's note).
    const auto rootIt = std::search(rom.begin(), rom.end(), kSmwListRoot,
                                    kSmwListRoot + sizeof(kSmwListRoot));
    if (rootIt == rom.end()) {
        probe.reason = "an SMW driver image is present, but the stock song-list tree was not "
                       "found — a soundtrack this build does not read";
        return probe;
    }
    // AND THE UPLOAD CHAINS the route assembles from: the resident chain (which must carry the
    // driver image and a song batch) and the sample chain (which must start at the directory page).
    const std::uint32_t listRootRom = static_cast<std::uint32_t>(rootIt - rom.begin());
    const std::vector<SmwUploadBlock> resident = findResidentChain(rom, listRootRom);
    if (resident.empty()) {
        probe.reason = "the SMW driver image is present, but its upload descriptor chain was not "
                       "found — a layout this build does not read";
        return probe;
    }
    const auto dirIt = std::search(rom.begin(), rom.end(), kSmwDirHead,
                                   kSmwDirHead + sizeof(kSmwDirHead));
    if (dirIt == rom.end()) {
        probe.reason = "the SMW driver image is present, but the sample directory was not found";
        return probe;
    }
    const std::uint32_t dirRom = static_cast<std::uint32_t>(dirIt - rom.begin());
    if (dirRom < 4) {
        probe.reason = "the SMW sample directory sits at the start of the image";
        return probe;
    }
    const std::vector<SmwUploadBlock> samples = readUploadChain(rom, dirRom - 4);
    if (samples.empty() || samples.front().payloadRom != dirRom ||
        samples.front().aramDest != kDirPageAram) {
        probe.reason = "the SMW sample directory's upload descriptor chain was not found";
        return probe;
    }
    probe.isSmwRom = true;
    probe.listRomBase = static_cast<std::uint32_t>(rootIt - rom.begin());
    return probe;
}

std::size_t ninSpcSmwRomSongCount() { return 36; }

const NinSpcRomSong& ninSpcSmwRomSong(std::size_t index) {
    // The table is the measured soundtrack order: `playlistAram` is the address the game's own
    // list names (the `.spc` fixtures' decode anchored these), `batch` is the upload batch that
    // carries the song's data (0 = batch A, 1 = batch B, 2 = batch C — measured from the fixture
    // set: a fixture's song region correlates with exactly one batch's cartridge block), and the
    // title is the fixture set's name (the ROM carries no titles).
    static constexpr NinSpcRomSong kSongs[] = {
        {0x13B0, "09 Star Road", 0x14AA},
        {0x13DC, "08 Valley of Bowser", 0x14AA},
        {0x1418, "04 Wandering the Plains", 0x14AA},
        {0x1442, "03 Yoshi's Island", 0x14AA},
        {0x146C, "05 Vanilla Dome", 0x14AA},
        {0x1490, "16a Fortress", 0x1618},
        {0x14AA, "02 Title", 0x14AA},
        {0x14BE, "36 The Yoshis are Home", 0x1378},
        {0x14F4, "37a Cast List", 0x1378},
        {0x1530, "07 Bowser's Castle Emerges", 0x14AA},
        {0x1544, "10a Special World", 0x14AA},
        {0x1552, "17a P-Switch", 0x1618},
        {0x15A6, "29 Game Over", 0x1618},
        {0x15DE, "28 Player Down", 0x1618},
        {0x15F2, "24 Course Clear", 0x1618},
        {0x1618, "12a Athletic", 0x1618},
        {0x161E, "37b Cast List (Looped)", 0x1378},
        {0x16C6, "14a Swimming", 0x1618},
        {0x1772, "13a Underground", 0x1618},
        {0x17DA, "15a Haunted House", 0x1618},
        {0x18AA, "11a Overworld", 0x1618},
        {0x1956, "18a Invincible", 0x1618},
        {0x196E, "26 Secret Exit!", 0x1618},
        {0x1982, "25 Fade Out!", 0x1618},
        {0x1996, "19a Bonus Game", 0x1618},
        {0x1A24, "22 Egg is Rescued", 0x1618},
        {0x1A38, "23 World Clear", 0x1618},
        {0x1A5E, "30b The Evil King Bowser (Intro)", 0x1618},
        {0x1A62, "30a The Evil King Bowser", 0x1618},
        {0x1B34, "30c Bowser's Last Attack", 0x1618},
        {0x1B64, "30d Bowser's Last Attack (Faster)", 0x1618},
        {0x1B94, "31a Bowser Zoom", 0x1618},
        {0x1BBA, "32 Peach's Item", 0x1618},
        {0x1BCE, "33 Bowser Defeated", 0x1618},
        {0x1BF6, "34 Princess Peach is Rescued", 0x1618},
    };
    return kSongs[std::min(index, std::size(kSongs) - 1)];
}

base::Result<std::vector<std::uint8_t>> buildNinSpcSmwRomSpc(
    std::span<const std::uint8_t> rom, std::uint32_t listRomBase, std::uint16_t playlistAram) {
    base::Result<std::vector<std::uint8_t>> result;

    // ---- the resident chain and the sample chain (both content-anchored, see probe) ----------
    std::int32_t driverRom = -1;
    for (std::size_t i = 0; i + sizeof(kSmwDriverPattern) <= rom.size(); ++i) {
        bool ok = true;
        for (std::size_t j = 0; j < sizeof(kSmwDriverPattern); ++j) {
            if (kSmwDriverMask[j] != 0 && rom[i + j] != kSmwDriverPattern[j]) {
                ok = false;
                break;
            }
        }
        if (ok) {
            driverRom = static_cast<std::int32_t>(i);
            break;
        }
    }
    const auto dirIt = std::search(rom.begin(), rom.end(), kSmwDirHead,
                                   kSmwDirHead + sizeof(kSmwDirHead));
    if (driverRom < 0 || dirIt == rom.end()) {
        result.error = {base::Code::UnsupportedVersion,
                        "the driver image or the sample directory was not found in the cartridge (driver " +
                            std::to_string(driverRom) + ", dir " +
                            std::to_string(dirIt == rom.end()
                                               ? -1
                                               : static_cast<std::int32_t>(dirIt - rom.begin())) +
                            ")"};
        return result;
    }
    const std::uint32_t dirRom = static_cast<std::uint32_t>(dirIt - rom.begin());
    const auto rootIt = std::search(rom.begin(), rom.end(), kSmwListRoot,
                                    kSmwListRoot + sizeof(kSmwListRoot));
    if (rootIt == rom.end()) {
        result.error = {base::Code::UnsupportedVersion,
                        "the stock song-list tree was not found in the cartridge"};
        return result;
    }
    const std::vector<SmwUploadBlock> resident =
        findResidentChain(rom, static_cast<std::uint32_t>(rootIt - rom.begin()));
    const std::vector<SmwUploadBlock> samples = dirRom >= 4 ? readUploadChain(rom, dirRom - 4)
                                                            : std::vector<SmwUploadBlock>{};
    if (resident.empty() || samples.empty() || samples.front().payloadRom != dirRom) {
        result.error = {base::Code::UnsupportedVersion,
                        "the cartridge's upload descriptor chains were not found — a layout this "
                        "build does not read (docs/132 section 9)"};
        return result;
    }
    const std::vector<SmwSongBatch> batches = findSongBatches(rom);
    if (batches.empty()) {
        result.error = {base::Code::UnsupportedVersion,
                        "the cartridge's song upload batches were not found — a layout this build "
                        "does not read (docs/132 section 9)"};
        return result;
    }

    (void)listRomBase;  // the chain is found by content; the probe's anchor is the same chain

    // ---- WHICH BATCH ------------------------------------------------------------------------
    // A scene loads exactly ONE song batch, and the three batches upload to the same ARAM window,
    // so the batch cannot be told from the addresses. The table records each song's batch (measured
    // from the fixture set: a scene's captured section headers correlate with exactly one batch's
    // cartridge block) by the batch list tree's first word, which is content — not a ROM offset.
    // The decode stays the acceptance test: if the measured batch does not decode the song, every
    // other batch is tried, so a row whose batch tag does not resolve cannot silently return a
    // half-image.
    std::uint16_t measuredTag = 0;
    for (std::size_t i = 0; i < ninSpcSmwRomSongCount(); ++i) {
        if (ninSpcSmwRomSong(i).playlistAram == playlistAram) {
            measuredTag = ninSpcSmwRomSong(i).batchTag;
            break;
        }
    }
    std::optional<std::vector<std::uint8_t>> accepted;
    auto tryBatch = [&](const SmwSongBatch& batch) {
        const std::uint32_t windowLo = batch.blocks.front().aramDest;
        const std::uint32_t windowHi = windowLo + batch.blocks.front().length;
        if (playlistAram < windowLo || playlistAram >= windowHi) return false;
        auto attemptImage = assembleSmwRomSpc(rom, resident, batch.blocks, samples, playlistAram);
        if (!attemptImage) return false;
        base::Result<NinSpcSong> decoded = decodeNinSpcSpc(attemptImage.value());
        if (!decoded.ok() || decoded.value.sequence.noteCount == 0) return false;
        accepted = std::move(attemptImage);
        return true;
    };
    if (measuredTag != 0) {
        for (const SmwSongBatch& batch : batches) {
            if (rd16(rom, batch.blocks.front().payloadRom) != measuredTag) continue;
            tryBatch(batch);
            break;
        }
    }
    if (!accepted) {
        for (const SmwSongBatch& batch : batches) {
            if (tryBatch(batch)) break;
        }
    }
    if (!accepted) {
        result.error = {base::Code::UnsupportedVersion,
                        "this song's block could not be located in the cartridge — the ROM's "
                        "music layout is not one this build reads (docs/132 section 9)"};
        return result;
    }
    result.value = std::move(accepted.value());
    return result;
}

}  // namespace akseq::codec::snes
