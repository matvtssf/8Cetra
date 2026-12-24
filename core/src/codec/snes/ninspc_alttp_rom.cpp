// Akao Sequencer — The Legend of Zelda: A Link to the Past (USA) cartridge reader.
//
// Measured against `ZeldaLTTPSNES/Legend of Zelda, The - A Link to the Past (USA).sfc` (1 MiB):
//   * Boot / Bank 1 IPL chain (9 blocks, entry $0800): uploads DIR ($3C00, 0x70), BRR ($4000,
//     0x7AA0), music instr + quantize/vol tables ($3D00, 0xAE), driver ($0800, 0xF9E), SFX block
//     ($17C0, 0x1090), 25x9B SFX instr table ($3E00, 0xE1), song 11 ($2880, 0x20C), Bank 1 songs
//     ($D000, 0x2DAE), songs 13/14 ($2B00, 0x688).
//   * Bank 2 (Dungeon) IPL chain (2 blocks): overlays $D000 (0x2CBF) and $2B00 (0x50C).
//   * Bank 3 (Ending/Credits) IPL chain (2 blocks): overlays $D000 (0x1060) and $2900 (0x1038).
//   * Three resident SFX pointer tables inside the $17C0 block: Set 1 ($17C0, 24 ids, companion
//     table $17FF -> 11 primary 2-voice pairs), Set 2 ($1820, 63 ids, companion table $189D ->
//     54 primary), Set 3 ($191C, 63 ids, companion table $1999 -> 51 primary). Total: 116 primary
//     SFX (multi-voice chains up to 5 simultaneous tracks, e.g. 3:0F -> 3:3C..3:3F, 3:1B -> 3:3A).

#include "akseq/codec/snes/ninspc_alttp_rom.h"

#include "akseq/codec/snes/ninspc_spc.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <string>
#include <vector>

namespace akseq::codec::snes {
namespace {

constexpr std::size_t kSpcHeaderSize = 0x100;
constexpr std::size_t kAramSize = 0x10000;
constexpr std::size_t kDspSize = 0x80;
constexpr std::size_t kSpcSize = kSpcHeaderSize + kAramSize + kDspSize;

// Content anchors (never hardcoded ROM offsets).
constexpr std::uint8_t kAlttpDirHead[16] = {
    0x00, 0x40, 0x12, 0x40, 0x48, 0x40, 0x63, 0x40,
    0xF2, 0x47, 0x95, 0x53, 0x95, 0x53, 0xB0, 0x53};
constexpr std::uint16_t kDirPageAram = 0x3C00;
constexpr std::uint16_t kDirLen = 0x0070;

constexpr std::uint8_t kAlttpBank2Anchor[16] = {
    0x46, 0xD0, 0xEC, 0xDB, 0x3A, 0xE1, 0x31, 0xE4,
    0xF9, 0xE6, 0x1E, 0xE9, 0x0B, 0xEC, 0xD1, 0xF1};
constexpr std::size_t kBank2AnchorOffset = 0x1E;

constexpr std::uint8_t kAlttpBank3Anchor[16] = {
    0x46, 0xD0, 0x00, 0x29, 0xFD, 0xD2, 0x00, 0x00,
    0x66, 0xD0, 0x56, 0xD0, 0x56, 0xD0, 0x76, 0xD0};
constexpr std::size_t kBank3AnchorOffset = 0x3E;

// Resident SFX block geometry (ARAM $17C0, length 0x1090).
constexpr std::uint16_t kSfxBlockAram = 0x17C0;
constexpr std::uint16_t kSfxInstrTableAram = 0x3E00;
constexpr std::size_t kSfxInstrCount = 25;
constexpr std::size_t kSfxInstrBytes = 9;
constexpr std::uint16_t kMusicInstrTableAram = 0x3D00;
constexpr std::uint16_t kMusicVolTableAram = 0x3D9E;
constexpr std::uint16_t kSongTableAram = 0xD000;
constexpr std::uint16_t kSfxStreamLo = 0x1A18;
constexpr std::uint16_t kSfxStreamHi = 0x2850;
constexpr std::uint16_t kSilentSfxAram = 0x284F;

struct SfxTableSpec {
    int setId;
    std::uint16_t baseAram;
    int count;
    std::uint16_t companionBaseAram;  // 1-indexed companion ID table ($17FF/$189D/$1999)
};
constexpr std::array<SfxTableSpec, 3> kSfxTables = {{
    {1, 0x17C0, 24, 0x17FF},
    {2, 0x1820, 63, 0x189D},
    {3, 0x191C, 63, 0x1999},
}};

// Synthetic one-track song placement for SFX playback (replaces Bank 1 song region $D000..$DFFF).
constexpr std::uint16_t kSynthClearLo = 0xD000;
constexpr std::uint16_t kSynthClearHi = 0xE000;
constexpr std::uint16_t kSynthPlaylistAram = 0xD100;
constexpr std::uint16_t kSynthSectionAram = 0xD108;  // leaves 8 bytes for looping playlist [sec, 0x00FF, pl]
constexpr std::uint16_t kSynthStreamAram = 0xD120;

// Standard 21-entry N-SPC pan table.
constexpr std::array<std::uint8_t, 21> kStandardPan = {
    0x00, 0x01, 0x03, 0x07, 0x0D, 0x15, 0x1E, 0x29, 0x34, 0x42, 0x51,
    0x5E, 0x67, 0x6E, 0x73, 0x77, 0x7A, 0x7C, 0x7D, 0x7E, 0x7F};
constexpr std::uint8_t kCentrePanIndex = 10;

// Fallback "Intelli" volume table (read from ARAM $3D9E when present).
constexpr std::array<std::uint8_t, 16> kDefaultVolTable = {
    0x19, 0x32, 0x4C, 0x65, 0x72, 0x7F, 0x8C, 0x98,
    0xA5, 0xB2, 0xBF, 0xCB, 0xD8, 0xE5, 0xF2, 0xFC};

// 33 unique songs across Banks 1..3 (song ID 24 duplicates ID 18 at $E13A).
constexpr std::array<NinSpcAlttpRomSong, 33> kSongs = {{
    {1, 1, 0xD036, "Title Screen"},
    {2, 1, 0xD0FF, "Overworld"},
    {3, 1, 0xD86A, "Beginning of the Journey"},
    {4, 1, 0xDCA7, "Rabbit Link"},
    {5, 1, 0xDEE5, "Forest of Mystery"},
    {6, 1, 0xE36A, "Seal of Seven Maidens"},
    {7, 1, 0xE8DC, "Kakariko Village"},
    {8, 1, 0xEE11, "Dimensional Shift"},
    {9, 1, 0xEF6D, "Dark World"},
    {10, 1, 0xF813, "Pulling the Master Sword"},
    {11, 1, 0x2880, "Select Screen"},
    {12, 1, 0xF8F6, "Soldiers of Kakariko Village"},
    {13, 1, 0x2B00, "Dark Mountain Forest"},
    {14, 1, 0x2FA6, "Guessing Game House"},
    {15, 1, 0xFAFA, "Dark World Intro"},
    {16, 2, 0xD046, "Hyrule Castle"},
    {17, 2, 0xDBEC, "Light World Dungeon"},
    {18, 2, 0xE13A, "Cave"},
    {19, 2, 0xE431, "Boss Clear Fanfare"},
    {20, 2, 0xE6F9, "Sanctuary Dungeon"},
    {21, 2, 0xE91E, "Boss Battle"},
    {22, 2, 0xEC0B, "Dark World Dungeon"},
    {23, 2, 0xF1D1, "Fortune Teller"},
    {25, 2, 0xF304, "Princess Zelda's Rescue"},
    {26, 2, 0xF580, "Meeting the Maidens"},
    {27, 2, 0xF909, "The Goddess Appears"},
    {28, 2, 0xFB6A, "Priest of the Dark Order"},
    {29, 2, 0x2B00, "Release of Ganon"},
    {30, 2, 0x2F59, "Ganon's Message"},
    {31, 2, 0x2BB3, "Prince of Darkness"},
    {32, 3, 0xD046, "Power of the Gods"},
    {33, 3, 0x2900, "Epilogue ~ Beautiful Hyrule"},
    {34, 3, 0xD2FD, "Staff Roll"},
}};

struct UploadBlock {
    std::uint32_t payloadRom = 0;
    std::uint16_t aramDest = 0;
    std::uint16_t length = 0;
};

[[nodiscard]] std::uint16_t rd16(std::span<const std::uint8_t> bytes, std::size_t at) {
    if (at + 1 >= bytes.size()) return 0;
    return static_cast<std::uint16_t>(bytes[at] | (bytes[at + 1] << 8));
}

void wr16(std::span<std::uint8_t> bytes, std::size_t at, std::uint16_t v) {
    if (at + 1 >= bytes.size()) return;
    bytes[at] = static_cast<std::uint8_t>(v & 0xFF);
    bytes[at + 1] = static_cast<std::uint8_t>((v >> 8) & 0xFF);
}

[[nodiscard]] std::vector<UploadBlock> readUploadChain(std::span<const std::uint8_t> rom,
                                                       std::uint32_t at) {
    std::vector<UploadBlock> blocks;
    for (int guard = 0; guard < 32; ++guard) {
        if (static_cast<std::size_t>(at) + 4 > rom.size()) return {};
        const std::uint16_t length = rd16(rom, at);
        const std::uint16_t dest = rd16(rom, static_cast<std::size_t>(at) + 2);
        if (length == 0) return blocks;
        if (length < 4 || dest < 0x0100 || dest == 0xFFFF ||
            static_cast<std::uint32_t>(dest) + length > kAramSize ||
            static_cast<std::size_t>(at) + 4 + length > rom.size()) {
            return {};
        }
        blocks.push_back(UploadBlock{at + 4, dest, length});
        at += 4u + length;
    }
    return {};
}

[[nodiscard]] std::int32_t findBytes(std::span<const std::uint8_t> haystack,
                                     const std::uint8_t* needle, std::size_t len) {
    if (len == 0 || haystack.size() < len) return -1;
    const auto it = std::search(haystack.begin(), haystack.end(), needle, needle + len);
    return it == haystack.end() ? -1 : static_cast<std::int32_t>(it - haystack.begin());
}

[[nodiscard]] std::int32_t findSongBankChain(std::span<const std::uint8_t> rom,
                                             const std::uint8_t* anchor, std::size_t anchorLen,
                                             std::size_t anchorOffset) {
    std::size_t pos = 0;
    while (pos + anchorLen <= rom.size()) {
        const auto sub = rom.subspan(pos);
        const std::int32_t rel = findBytes(sub, anchor, anchorLen);
        if (rel < 0) return -1;
        const std::size_t hit = pos + static_cast<std::size_t>(rel);
        if (hit >= anchorOffset + 4) {
            const std::uint32_t chainStart =
                static_cast<std::uint32_t>(hit - anchorOffset - 4);
            const std::uint16_t dest = rd16(rom, chainStart + 2);
            if (dest == kSongTableAram) {
                const auto chain = readUploadChain(rom, chainStart);
                if (!chain.empty() && chain.front().aramDest == kSongTableAram) {
                    return static_cast<std::int32_t>(chainStart);
                }
            }
        }
        pos = hit + 1;
    }
    return -1;
}

void applyChain(std::span<const std::uint8_t> rom, std::span<std::uint8_t> aram,
                const std::vector<UploadBlock>& chain) {
    for (const UploadBlock& blk : chain) {
        if (static_cast<std::size_t>(blk.aramDest) + blk.length > aram.size()) continue;
        if (static_cast<std::size_t>(blk.payloadRom) + blk.length > rom.size()) continue;
        std::memcpy(aram.data() + blk.aramDest, rom.data() + blk.payloadRom, blk.length);
    }
}

void initSpcHeaderAndDsp(std::vector<std::uint8_t>& spc) {
    std::memcpy(spc.data(), "SNES-SPC700 Sound File Data v0.30", 33);
    spc[0x21] = 0x1A;
    spc[0x22] = 0x1A;
    spc[0x23] = 0x1A;
    spc[0x25] = 0x00;  // PC = $0800
    spc[0x26] = 0x08;
    spc[0x2B] = 0xFF;  // SP = $FF
    std::uint8_t* dsp = spc.data() + kSpcHeaderSize + kAramSize;
    std::memset(dsp, 0, kDspSize);
    dsp[0x0C] = 0x60;  // MVOLL
    dsp[0x1C] = 0x60;  // MVOLR
    dsp[0x5D] = 0x3C;  // DIR page ($3C00)
    dsp[0x6C] = 0x20;  // FLG (mute off, echo write disabled until stream enables it)
    dsp[0x6D] = 0x02;  // ESA
}

[[nodiscard]] const UploadBlock* findBlockByDest(const std::vector<UploadBlock>& chain,
                                                 std::uint16_t dest) {
    for (const UploadBlock& blk : chain) {
        if (blk.aramDest == dest) return &blk;
    }
    return nullptr;
}

[[nodiscard]] bool walkSfxStream(std::span<const std::uint8_t> aram, std::uint16_t start,
                                 std::size_t* outLen, int* outNotes) {
    if (start < kSfxStreamLo || start >= kSfxStreamHi || start == kSilentSfxAram) return false;
    std::size_t pos = start;
    int notes = 0;
    for (std::size_t guard = 0; guard < 512; ++guard) {
        if (pos >= kSfxStreamHi) return false;
        const std::uint8_t b = aram[pos];
        if (b == 0x00 || b == 0xFF) {
            if (outLen != nullptr) *outLen = pos + 1 - start;
            if (outNotes != nullptr) *outNotes = notes;
            return notes > 0;
        }
        if (b < 0x80) {
            ++pos;
            for (int v = 0; v < 2; ++v) {
                if (pos < kSfxStreamHi && aram[pos] < 0x80) {
                    ++pos;
                } else {
                    break;
                }
            }
            continue;
        }
        if (b <= 0xC7) {
            ++notes;
            ++pos;
            continue;
        }
        if (b == 0xC8 || b == 0xC9) {
            ++pos;
            continue;
        }
        if (b == 0xE0) {
            if (pos + 1 >= kSfxStreamHi) return false;
            pos += (aram[pos + 1] & 0x80) != 0 ? 3 : 2;
            continue;
        }
        if (b == 0xF9) {
            if (pos + 4 >= kSfxStreamHi) return false;
            ++notes;
            pos += 5;
            continue;
        }
        if (b == 0xF1) {
            if (pos + 3 >= kSfxStreamHi) return false;
            pos += 4;
            continue;
        }
        return false;
    }
    return false;
}

[[nodiscard]] std::uint8_t nearestVolIndex(const std::array<std::uint8_t, 16>& table, int dspVol) {
    const int target = std::clamp(dspVol * 2, 0, 255);
    std::uint8_t bestIdx = 0;
    int bestDiff = 1000;
    for (std::size_t i = 0; i < table.size(); ++i) {
        const int diff = std::abs(static_cast<int>(table[i]) - target);
        if (diff < bestDiff) {
            bestDiff = diff;
            bestIdx = static_cast<std::uint8_t>(i);
        }
    }
    return bestIdx;
}

[[nodiscard]] std::uint8_t nearestPanIndex(int volL, int volR) {
    const int sum = volL + volR;
    if (sum <= 0 || volL == volR) return kCentrePanIndex;
    const int rightTarget = (volR * 127 + sum / 2) / sum;
    std::uint8_t bestIdx = kCentrePanIndex;
    int bestDiff = 1000;
    for (std::size_t i = 0; i < kStandardPan.size(); ++i) {
        const int diff = std::abs(static_cast<int>(kStandardPan[i]) - rightTarget);
        if (diff < bestDiff) {
            bestDiff = diff;
            bestIdx = static_cast<std::uint8_t>(i);
        }
    }
    return bestIdx;
}

[[nodiscard]] std::vector<int> collectSfxChain(std::span<const std::uint8_t> aram,
                                               const SfxTableSpec& spec, int startId) {
    std::vector<int> chain;
    int cur = startId;
    for (int guard = 0; guard < 8 && cur >= 1 && cur <= spec.count; ++guard) {
        if (std::find(chain.begin(), chain.end(), cur) != chain.end()) break;
        const std::uint16_t ptr =
            rd16(aram, spec.baseAram + static_cast<std::size_t>(cur - 1) * 2);
        std::size_t walkedLen = 0;
        int walkedNotes = 0;
        if (!walkSfxStream(aram, ptr, &walkedLen, &walkedNotes)) break;
        chain.push_back(cur);
        const std::size_t compAddr = spec.companionBaseAram + static_cast<std::size_t>(cur);
        if (compAddr >= aram.size()) break;
        const int next = aram[compAddr];
        if (next == 0 || next > spec.count) break;
        cur = next;
    }
    return chain;
}

struct TranslatedSfxVoice {
    std::vector<std::uint8_t> body;
    int ticks = 0;
    bool looped = false;
};

[[nodiscard]] TranslatedSfxVoice translateSfxVoice(
    std::span<const std::uint8_t> aram, std::uint16_t start,
    const std::array<std::uint8_t, 16>& volTable,
    const std::array<std::pair<int, int>, kSfxInstrCount>& sfxInstrVols) {
    TranslatedSfxVoice out;
    out.body.reserve(192);
    int curDur = 0;
    int curVolL = 0x70;
    int curVolR = 0x70;
    std::uint8_t curPan = kCentrePanIndex;
    bool emittedNoteParam = false;
    std::size_t pos = start;

    for (std::size_t guard = 0; guard < 512 && pos < kSfxStreamHi; ++guard) {
        const std::uint8_t b = aram[pos];
        if (b == 0x00) break;
        if (b == 0xFF) {
            out.looped = true;
            break;
        }
        if (b < 0x80) {
            curDur = b;
            ++pos;
            std::vector<int> vols;
            for (int v = 0; v < 2; ++v) {
                if (pos < kSfxStreamHi && aram[pos] < 0x80) {
                    vols.push_back(aram[pos++]);
                } else {
                    break;
                }
            }
            if (vols.size() == 1) {
                curVolL = vols[0];
                curVolR = vols[0];
            } else if (vols.size() == 2) {
                curVolL = vols[0];
                curVolR = vols[1];
            }
            const std::uint8_t newPan = nearestPanIndex(curVolL, curVolR);
            if (newPan != curPan) {
                out.body.push_back(0xE1);
                out.body.push_back(newPan);
                curPan = newPan;
            }
            out.body.push_back(static_cast<std::uint8_t>(curDur));
            if (!vols.empty() || !emittedNoteParam) {
                const int peak = std::max(curVolL, curVolR);
                const std::uint8_t velIdx = nearestVolIndex(volTable, peak);
                out.body.push_back(static_cast<std::uint8_t>(0x70 | (velIdx & 0x0F)));
                emittedNoteParam = true;
            }
            continue;
        }
        if (b <= 0xC7) {
            // Companion voices use vol == 0 as silent lead-in delays (e.g. 3:3A `0e 00 b7`).
            out.body.push_back((curVolL == 0 && curVolR == 0) ? 0xC9 : b);
            out.ticks += curDur;
            ++pos;
            continue;
        }
        if (b == 0xC8 || b == 0xC9) {
            out.body.push_back(b);
            out.ticks += curDur;
            ++pos;
            continue;
        }
        if (b == 0xE0) {
            if (pos + 1 >= kSfxStreamHi) break;
            std::uint8_t instByte = aram[pos + 1];
            if ((instByte & 0x80) != 0) {
                if (pos + 2 >= kSfxStreamHi) break;
                instByte = aram[pos + 2];
                pos += 3;
            } else {
                pos += 2;
            }
            out.body.push_back(0xE0);
            out.body.push_back(instByte);
            if (instByte < kSfxInstrCount) {
                curVolL = sfxInstrVols[instByte].first;
                curVolR = sfxInstrVols[instByte].second;
                const std::uint8_t newPan = nearestPanIndex(curVolL, curVolR);
                if (newPan != curPan) {
                    out.body.push_back(0xE1);
                    out.body.push_back(newPan);
                    curPan = newPan;
                }
            }
            continue;
        }
        if (b == 0xF9) {
            if (pos + 4 >= kSfxStreamHi) break;
            if (curVolL == 0 && curVolR == 0) {
                out.body.push_back(0xC9);
            } else {
                const std::uint8_t startNote = aram[pos + 1];
                const std::uint8_t delay = aram[pos + 2];
                const std::uint8_t len = aram[pos + 3];
                const std::uint8_t target = aram[pos + 4];
                out.body.push_back(startNote);
                out.body.push_back(0xF9);
                out.body.push_back(delay);
                out.body.push_back(len);
                out.body.push_back(target);
            }
            out.ticks += curDur;
            pos += 5;
            continue;
        }
        if (b == 0xF1) {
            if (pos + 3 >= kSfxStreamHi) break;
            // ALttP's SFX $F1 calls $0EAB (Standard music $F9 target-note slide) and then JMP $16C0
            // to advance one full duration step while holding/sliding the current note. Emit Tie
            // (0xC8) BEFORE $F9 so source_byte_projection anchors the slide to that tie's start.
            const std::uint8_t delay = aram[pos + 1];
            const std::uint8_t len = aram[pos + 2];
            const std::uint8_t target = aram[pos + 3];
            out.body.push_back(0xC8);
            out.body.push_back(0xF9);
            out.body.push_back(delay);
            out.body.push_back(len);
            out.body.push_back(target);
            out.ticks += curDur;
            pos += 4;
            continue;
        }
        ++pos;
    }
    return out;
}

void appendRestTicks(std::vector<std::uint8_t>& dst, int ticks) {
    int rem = ticks;
    while (rem > 0) {
        const int chunk = std::min(rem, 127);
        dst.push_back(static_cast<std::uint8_t>(chunk));
        dst.push_back(0xC9);
        rem -= chunk;
    }
}

}  // namespace

NinSpcAlttpRomProbe probeNinSpcAlttpRom(std::span<const std::uint8_t> rom) {
    NinSpcAlttpRomProbe probe;
    if (rom.size() < 0x8000) {
        probe.reason = "the image is smaller than a Super Famicom cartridge";
        return probe;
    }
    const std::int32_t dirHit = findBytes(rom, kAlttpDirHead, sizeof(kAlttpDirHead));
    if (dirHit < 4) {
        probe.reason = "the A Link to the Past sample directory was not found";
        return probe;
    }
    const std::uint32_t bootStart = static_cast<std::uint32_t>(dirHit - 4);
    if (rd16(rom, bootStart) != kDirLen || rd16(rom, bootStart + 2) != kDirPageAram) {
        probe.reason = "the A Link to the Past boot upload header does not match";
        return probe;
    }
    const std::vector<UploadBlock> boot = readUploadChain(rom, bootStart);
    if (boot.size() < 9 || findBlockByDest(boot, kSfxBlockAram) == nullptr ||
        findBlockByDest(boot, kSfxInstrTableAram) == nullptr ||
        findBlockByDest(boot, kMusicInstrTableAram) == nullptr ||
        findBlockByDest(boot, kSongTableAram) == nullptr) {
        probe.reason = "the A Link to the Past boot upload chain is incomplete";
        return probe;
    }
    const std::int32_t bank2Start =
        findSongBankChain(rom, kAlttpBank2Anchor, sizeof(kAlttpBank2Anchor), kBank2AnchorOffset);
    if (bank2Start < 0) {
        probe.reason = "the A Link to the Past dungeon music bank was not found";
        return probe;
    }
    const std::int32_t bank3Start =
        findSongBankChain(rom, kAlttpBank3Anchor, sizeof(kAlttpBank3Anchor), kBank3AnchorOffset);
    if (bank3Start < 0) {
        probe.reason = "the A Link to the Past ending music bank was not found";
        return probe;
    }
    const UploadBlock* sfxBlk = findBlockByDest(boot, kSfxBlockAram);
    probe.isAlttpRom = true;
    probe.bootChainRom = bootStart;
    probe.bank2ChainRom = static_cast<std::uint32_t>(bank2Start);
    probe.bank3ChainRom = static_cast<std::uint32_t>(bank3Start);
    probe.sfxBlockRom = sfxBlk != nullptr ? sfxBlk->payloadRom : 0;
    probe.songCount = kSongs.size();
    return probe;
}

std::size_t ninSpcAlttpRomSongCount() { return kSongs.size(); }

const NinSpcAlttpRomSong& ninSpcAlttpRomSong(std::size_t index) {
    return kSongs[std::min(index, kSongs.size() - 1)];
}

base::Result<std::vector<std::uint8_t>> buildNinSpcAlttpRomSpc(
    std::span<const std::uint8_t> rom, const NinSpcAlttpRomProbe& probe, std::size_t songIndex) {
    base::Result<std::vector<std::uint8_t>> result;
    const auto refuse = [&result](const std::string& detail) {
        result.error = {base::Code::UnsupportedVersion, detail};
        return result;
    };
    if (!probe.isAlttpRom) {
        return refuse(probe.reason.empty() ? "not an A Link to the Past cartridge this build reads"
                                           : probe.reason);
    }
    if (songIndex >= kSongs.size()) {
        return refuse("song index " + std::to_string(songIndex) +
                      " is outside the A Link to the Past soundtrack");
    }
    const NinSpcAlttpRomSong& row = kSongs[songIndex];
    const std::vector<UploadBlock> boot = readUploadChain(rom, probe.bootChainRom);
    if (boot.empty()) return refuse("the A Link to the Past boot upload chain could not be read");

    std::vector<std::uint8_t> spc(kSpcSize, 0);
    initSpcHeaderAndDsp(spc);
    const std::span<std::uint8_t> aram(spc.data() + kSpcHeaderSize, kAramSize);
    applyChain(rom, aram, boot);

    if (row.bank == 2) {
        const std::vector<UploadBlock> bank2 = readUploadChain(rom, probe.bank2ChainRom);
        if (bank2.empty()) {
            return refuse("the A Link to the Past dungeon music bank could not be read");
        }
        applyChain(rom, aram, bank2);
    } else if (row.bank == 3) {
        const std::vector<UploadBlock> bank3 = readUploadChain(rom, probe.bank3ChainRom);
        if (bank3.empty()) {
            return refuse("the A Link to the Past ending music bank could not be read");
        }
        applyChain(rom, aram, bank3);
    }

    aram[0x04] = row.songId;
    wr16(aram, 0x40, row.playlistAram);
    aram[0x5F] = 0x1A;

    const base::Result<NinSpcSong> decoded = decodeNinSpcSpc(spc);
    if (!decoded.ok()) {
        return refuse("the A Link to the Past image for '" + std::string(row.title) +
                      "' assembled, but the shared N-SPC decode refused it: " +
                      decoded.error.detail);
    }
    if (decoded.value.sequence.noteCount == 0) {
        return refuse("the A Link to the Past image for '" + std::string(row.title) +
                      "' assembled but decoded to no notes");
    }
    result.value = std::move(spc);
    return result;
}

std::vector<NinSpcAlttpRomSfx> listNinSpcAlttpRomSoundEffects(std::span<const std::uint8_t> rom) {
    std::vector<NinSpcAlttpRomSfx> rows;
    const NinSpcAlttpRomProbe probe = probeNinSpcAlttpRom(rom);
    if (!probe.isAlttpRom) return rows;
    const std::vector<UploadBlock> boot = readUploadChain(rom, probe.bootChainRom);
    const UploadBlock* sfxBlk = findBlockByDest(boot, kSfxBlockAram);
    if (sfxBlk == nullptr) return rows;

    std::vector<std::uint8_t> aram(kAramSize, 0);
    applyChain(rom, aram, boot);

    for (const SfxTableSpec& spec : kSfxTables) {
        std::vector<bool> isCompanion(static_cast<std::size_t>(spec.count) + 1, false);
        for (int i = 1; i <= spec.count; ++i) {
            const std::size_t compAddr = spec.companionBaseAram + static_cast<std::size_t>(i);
            if (compAddr < aram.size()) {
                const int target = aram[compAddr];
                if (target >= 1 && target <= spec.count) {
                    isCompanion[static_cast<std::size_t>(target)] = true;
                }
            }
        }
        for (int i = 0; i < spec.count; ++i) {
            const int id = i + 1;
            if (isCompanion[static_cast<std::size_t>(id)]) continue;
            const std::uint16_t ptr = rd16(aram, spec.baseAram + static_cast<std::size_t>(i) * 2);
            std::size_t length = 0;
            int notes = 0;
            if (!walkSfxStream(aram, ptr, &length, &notes)) continue;
            NinSpcAlttpRomSfx row;
            row.setId = spec.setId;
            row.sfxId = id;
            row.index = spec.setId * 256 + row.sfxId;
            row.romOffset = sfxBlk->payloadRom + static_cast<std::uint32_t>(ptr - kSfxBlockAram);
            row.length = length;
            row.addressIsAram = false;
            rows.push_back(row);
        }
    }
    return rows;
}

base::Result<std::vector<std::uint8_t>> buildNinSpcAlttpRomSfxSpc(
    std::span<const std::uint8_t> rom, int sfxIndex) {
    base::Result<std::vector<std::uint8_t>> result;
    const auto refuse = [&result](const std::string& detail) {
        result.error = {base::Code::UnsupportedVersion, detail};
        return result;
    };
    const int setId = sfxIndex / 256;
    const int sfxId = sfxIndex % 256;
    const SfxTableSpec* spec = nullptr;
    for (const SfxTableSpec& candidate : kSfxTables) {
        if (candidate.setId == setId) {
            spec = &candidate;
            break;
        }
    }
    if (spec == nullptr || sfxId < 1 || sfxId > spec->count) {
        return refuse("ALttP sound-effect index " + std::to_string(sfxIndex) + " is invalid");
    }

    const NinSpcAlttpRomProbe probe = probeNinSpcAlttpRom(rom);
    if (!probe.isAlttpRom) {
        return refuse(probe.reason.empty() ? "not an A Link to the Past cartridge this build reads"
                                           : probe.reason);
    }
    const std::vector<UploadBlock> boot = readUploadChain(rom, probe.bootChainRom);
    if (boot.empty()) return refuse("the A Link to the Past boot upload chain could not be read");

    std::vector<std::uint8_t> spc(kSpcSize, 0);
    initSpcHeaderAndDsp(spc);
    const std::span<std::uint8_t> aram(spc.data() + kSpcHeaderSize, kAramSize);
    applyChain(rom, aram, boot);

    const std::vector<int> chain = collectSfxChain(aram, *spec, sfxId);
    if (chain.empty()) {
        return refuse("ALttP sound effect " + std::to_string(setId) + ":" +
                      std::to_string(sfxId) + " is silent or not a walkable stream");
    }

    // Read the driver's own volume table before overwriting any song region.
    std::array<std::uint8_t, 16> volTable = kDefaultVolTable;
    if (kMusicVolTableAram + volTable.size() <= kAramSize) {
        std::memcpy(volTable.data(), aram.data() + kMusicVolTableAram, volTable.size());
    }

    // Copy the 25x9-byte SFX instrument table ($3E00) into the 25x6-byte Standard music table
    // ($3D00): [SRCN, ADSR1, ADSR2, GAIN, pitch_mul, 0x00]. Preserve $3D96+ (quantize/vol tables).
    std::array<std::pair<int, int>, kSfxInstrCount> sfxInstrVols{};
    for (std::size_t i = 0; i < kSfxInstrCount; ++i) {
        const std::size_t src = kSfxInstrTableAram + i * kSfxInstrBytes;
        const std::size_t dst = kMusicInstrTableAram + i * 6;
        if (src + kSfxInstrBytes > kAramSize || dst + 6 > kAramSize) break;
        sfxInstrVols[i] = {aram[src + 0], aram[src + 1]};
        aram[dst + 0] = aram[src + 4];  // SRCN
        aram[dst + 1] = aram[src + 5];  // ADSR1
        aram[dst + 2] = aram[src + 6];  // ADSR2
        aram[dst + 3] = aram[src + 7];  // GAIN
        aram[dst + 4] = aram[src + 8];  // pitch_mul
        aram[dst + 5] = 0x00;           // pitch_sub
    }

    // Translate every voice in the companion chain into Standard N-SPC track streams.
    std::vector<TranslatedSfxVoice> voices;
    voices.reserve(chain.size());
    int maxTicks = 0;
    bool anyLooped = false;
    for (int vid : chain) {
        const std::uint16_t vStart =
            rd16(aram, spec->baseAram + static_cast<std::size_t>(vid - 1) * 2);
        TranslatedSfxVoice voice = translateSfxVoice(aram, vStart, volTable, sfxInstrVols);
        maxTicks = std::max(maxTicks, voice.ticks);
        anyLooped = anyLooped || voice.looped;
        voices.push_back(std::move(voice));
    }

    // Install synthetic playlist/section/streams in the overwritten Bank 1 song region ($D000..$DFFF).
    // Shorter voices are extended (looping bodies repeat while they fit) and padded with rests so
    // N-SPC's shortest-track section termination never truncates longer companion voices.
    std::memset(aram.data() + kSynthClearLo, 0, kSynthClearHi - kSynthClearLo);
    wr16(aram, kSongTableAram, kSynthPlaylistAram);
    wr16(aram, kSynthPlaylistAram, kSynthSectionAram);
    if (anyLooped) {
        wr16(aram, kSynthPlaylistAram + 2, 0x00FF);
        wr16(aram, kSynthPlaylistAram + 4, kSynthPlaylistAram);
    } else {
        wr16(aram, kSynthPlaylistAram + 2, 0x0000);
    }

    std::size_t writeAram = kSynthStreamAram;
    for (std::size_t v = 0; v < voices.size(); ++v) {
        const TranslatedSfxVoice& voice = voices[v];
        std::vector<std::uint8_t> track;
        track.reserve(voice.body.size() + 32);
        if (v == 0) {
            // Master volume max ($E5 FF), ALttP hardware SFX clock ($E7 38 = 136.72 BPM at 48 PPQN).
            track.push_back(0xE5);
            track.push_back(0xFF);
            track.push_back(0xE7);
            track.push_back(0x38);
        }
        // Track volume max ($ED FF).
        track.push_back(0xED);
        track.push_back(0xFF);
        track.insert(track.end(), voice.body.begin(), voice.body.end());
        int curTicks = voice.ticks;
        if (voice.looped && voice.ticks > 0) {
            while (curTicks + voice.ticks <= maxTicks) {
                track.insert(track.end(), voice.body.begin(), voice.body.end());
                curTicks += voice.ticks;
            }
        }
        if (curTicks < maxTicks) {
            appendRestTicks(track, maxTicks - curTicks);
        }
        track.push_back(0x00);  // End of track

        if (writeAram + track.size() > kSynthClearHi) {
            return refuse("ALttP sound effect streams exceed the synthetic ARAM window");
        }
        wr16(aram, kSynthSectionAram + v * 2, static_cast<std::uint16_t>(writeAram));
        std::memcpy(aram.data() + writeAram, track.data(), track.size());
        writeAram += track.size();
    }

    aram[0x04] = 1;
    wr16(aram, 0x40, kSynthPlaylistAram);
    aram[0x5F] = 0x1A;

    const base::Result<NinSpcSong> decoded = decodeNinSpcSpc(spc);
    if (!decoded.ok()) {
        return refuse("ALttP sound effect " + std::to_string(setId) + ":" +
                      std::to_string(sfxId) + " failed decode: " + decoded.error.detail);
    }
    if (decoded.value.sequence.noteCount == 0) {
        return refuse("ALttP sound effect " + std::to_string(setId) + ":" +
                      std::to_string(sfxId) + " decoded to no notes");
    }
    result.value = std::move(spc);
    return result;
}

}  // namespace akseq::codec::snes
