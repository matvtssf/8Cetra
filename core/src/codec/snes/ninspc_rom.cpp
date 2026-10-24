// Akao Sequencer — the N-SPC `.spc` reader: Super Mario World cartridge support.
// See the header for the contract and the measured cartridge map; docs/132 §9 is the record.

#include "akseq/codec/snes/ninspc_rom.h"

#include "akseq/codec/snes/ninspc_spc.h"

#include "akseq/base/error.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <optional>
#include <utility>

namespace akseq::codec::snes {
namespace {

// The stock song-list tree's root, as uploaded: the game's own 13-entry list at ARAM $1360 plus
// the driver's jump/end terminator. This byte sequence is what the probe anchors on — the list
// content is the game's soundtrack order, so it is stable across dumps of the same soundtrack
// (the stock USA ROM and the All-Stars SMW both carry it; a hack that reorders its music refuses
// here rather than misreading). Found in this workspace's fixture at ROM $718B5 with the list
// at ARAM $1360.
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

// The DSP directory's first entries, as uploaded (SRCN 0-3's start/loop pointers): the probe for
// the sample bank's ROM region. Read from the fixture's DSP $5D = $80.
constexpr std::uint8_t kSmwDirHead[16] = {0x00, 0x81, 0x24, 0x81, 0x3F, 0x81, 0x63, 0x81,
                                          0x7E, 0x81, 0x68, 0x82, 0x83, 0x82, 0xAC, 0x83};
constexpr std::uint16_t kDirPageAram = 0x8000;

// The stock driver's DSP register block, as uploaded (the snapshot's own registers — the songs
// override the echo state through their own commands, as every N-SPC import does). 128 bytes.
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

// A song's playlist sits in the list tree's address band; its sections and streams may live
// anywhere between there and the sample bank.
constexpr std::uint16_t kPlaylistLo = 0x13A8;
constexpr std::uint16_t kPlaylistHi = 0x1D00;
constexpr std::uint16_t kAramEnd = 0xFFF0;

[[nodiscard]] std::uint16_t rd16(std::span<const std::uint8_t> bytes, std::size_t at) {
    if (at + 1 >= bytes.size()) return 0;
    return static_cast<std::uint16_t>(bytes[at] | (bytes[at + 1] << 8));
}

// The playlist-structure walk, over ROM bytes at `base + address` — the same shape rules the
// `.spc` reader's locator applies, with the section range covering the whole music area (a
// song's streams may sit anywhere between the list region and the top of ARAM).
struct RegionValidator {
    std::span<const std::uint8_t> rom;
    std::uint32_t base;

    [[nodiscard]] std::uint16_t rd(std::uint16_t aram) const {
        const std::size_t at = base + aram;
        if (at + 1 >= rom.size()) return 0;
        return static_cast<std::uint16_t>(rom[at] | (rom[at + 1] << 8));
    }
    [[nodiscard]] bool looksLikeSection(std::uint16_t sec) const {
        if (sec < kPlaylistLo || sec >= kAramEnd) return false;
        const std::size_t rr = base + sec;
        if (rr + 16 > rom.size()) return false;
        int active = 0;
        for (int t = 0; t < 8; ++t) {
            const std::uint16_t w = rd(static_cast<std::uint16_t>(sec + t * 2));
            if (w == 0) continue;
            if (w < kPlaylistLo || w >= kAramEnd || w <= sec) return false;
            ++active;
        }
        return active > 0;
    }
    [[nodiscard]] bool validPlaylist(std::uint16_t playlist) const {
        if (playlist < kPlaylistLo || playlist >= kPlaylistHi) return false;
        // THE WALK STARTS AT THE PLAYLIST, not at the region base: `rd` adds the base, so the
        // offset here must be the playlist's own address (the first version started at 0 and
        // validated whatever bytes sat at each base — every garbage base "validated" every
        // song, and the real regions read as absent).
        std::size_t at = playlist;
        int sections = 0;
        for (int guard = 0; guard < 64; ++guard) {
            const std::uint16_t w = rd(static_cast<std::uint16_t>(at));
            if (w == 0) return sections > 0;
            if (w <= 0x00FF) {
                const std::uint16_t dest = rd(static_cast<std::uint16_t>(at + 2));
                return sections > 0 && dest >= 0x0100 && dest < kAramEnd;
            }
            if (!looksLikeSection(w)) return false;
            ++sections;
            at += 2;
        }
        return sections > 0;
    }
};

// THE SONG REGIONS, DERIVED. A region base is a ROM offset B such that at least one table song's
// playlist structure validates at B. The scan walks every even offset (the blocks are
// word-aligned) and keeps the bases that validate — the fixture measured THREE (docs/132 §9),
// but nothing here assumes that count. Each song then resolves to the first base that takes it,
// with the list root's own region tried first (the list region and the first songs upload
// together).
[[nodiscard]] std::vector<std::uint32_t> deriveRegions(
    std::span<const std::uint8_t> rom, std::uint32_t listDelta, std::size_t songCount) {
    // THE BASES THAT VALIDATE, SCORED BY HOW MANY TABLE SONGS THEY TAKE. A real upload region
    // validates a whole group of the soundtrack's songs; a coincidental base inside ordinary
    // data validates one or two repetitive playlists — so the count is the discriminator, and
    // the strongest bases are tried first when a song resolves.
    std::vector<std::pair<std::uint32_t, int>> scored;
    auto scoreOf = [&](std::uint32_t base) {
        RegionValidator v{rom, base};
        int count = 0;
        for (std::size_t i = 0; i < songCount; ++i) {
            count += v.validPlaylist(ninSpcSmwRomSong(i).playlistAram) ? 1 : 0;
        }
        return count;
    };
    // THE SCAN WINDOW: a region only needs room for its song content ($13A8 to the sample
    // page) — the first scan bound required a full 64 KB window and CUT REGION B OFF ENTIRELY
    // (the stock region B sits at $71B7A, where $FFF0-$71B7A exceeds the fixture ROM's tail).
    // Each region's own copy checks its bounds; the sample bank comes from its own region.
    constexpr std::uint32_t kRegionSpan = 0x8000;
    if (listDelta + kRegionSpan <= rom.size()) {
        const int count = scoreOf(listDelta);
        if (count > 0) scored.emplace_back(listDelta, count);
    }
    for (std::uint32_t base = 0; base + kRegionSpan <= rom.size(); base += 2) {
        if (base == listDelta) continue;
        // THE CHEAP PRE-FILTER: most bases fail the very first playlist test, so the full
        // scoring pass only runs for the few candidates that validate anything at all.
        RegionValidator v{rom, base};
        bool any = false;
        for (std::size_t i = 0; i < songCount && !any; ++i) {
            any = v.validPlaylist(ninSpcSmwRomSong(i).playlistAram);
        }
        if (!any) continue;
        const int count = scoreOf(base);
        if (count > 0) scored.emplace_back(base, count);
        // NO CAP HERE. The stock fixture has ~11,000 coincidental single-playlist bases before
        // the real regions appear (the first scan cap cut region B off entirely); the scoring
        // is what separates them — a real region validates a whole group of songs, a
        // coincidental base validates one or two.
    }
    std::stable_sort(scored.begin(), scored.end(),
                     [](const auto& a, const auto& b) { return a.second > b.second; });
    std::vector<std::uint32_t> regions;
    for (const auto& [base, count] : scored) regions.push_back(base);
    return regions;
}


// ONE assembly attempt: the ARAM image for a song from a given region base.
[[nodiscard]] std::optional<std::vector<std::uint8_t>> assembleSmwRomSpc(
    std::span<const std::uint8_t> rom, std::uint32_t songDelta, std::uint32_t listDelta,
    std::uint32_t driverDelta, std::uint32_t sampleDelta, std::uint16_t playlistAram) {
    constexpr std::size_t kHeaderSize = 0x100;
    constexpr std::size_t kAramSize = 0x10000;
    constexpr std::size_t kDspSize = 0x80;
    std::vector<std::uint8_t> spc(kHeaderSize + kAramSize + kDspSize, 0);
    // THE CONTAINER HEADER, because the bank builder's snapshot reader checks the signature. The
    // standard SPC header: the 33-byte signature, the 1A 1A 1A marker, version words, and zeros —
    // everything the readers touch (ARAM and DSP) is filled below.
    std::memcpy(spc.data(), "SNES-SPC700 Sound File Data v0.30", 33);
    spc[0x21] = 0x1A;
    spc[0x22] = 0x1A;
    spc[0x23] = 0x1A;
    std::span<std::uint8_t> aram(spc.data() + kHeaderSize, kAramSize);
    auto copy = [&](std::uint16_t lo, std::uint16_t hi, std::uint32_t delta) {
        const std::size_t span = static_cast<std::size_t>(hi - lo);
        const std::size_t src = delta + lo;
        if (src + span > rom.size()) return false;
        std::memcpy(aram.data() + lo, rom.data() + src, span);
        return true;
    };
    // the driver, then the list tree, then the song's own block, then the samples. The song's
    // block copy is last for the addresses it owns; the list tree and the driver fill the rest.
    if (!copy(0x0400, kListRootAram, driverDelta)) return std::nullopt;   // driver code and data
    if (!copy(kListRootAram, 0x1400, listDelta)) return std::nullopt;     // the list tree
    if (!copy(0x1400, kDirPageAram, songDelta)) return std::nullopt;      // the song's blocks
    if (!copy(kDirPageAram, kAramEnd - 0x0100, sampleDelta)) return std::nullopt;
    // the zero-page cursor: the song's playlist, so the reader's own locator finds it
    aram[0x40] = static_cast<std::uint8_t>(playlistAram & 0xFF);
    aram[0x41] = static_cast<std::uint8_t>(playlistAram >> 8);
    // the DSP registers, as uploaded
    std::memcpy(spc.data() + kHeaderSize + kAramSize, kSmwDspBlock, kDspSize);
    // THE INSTRUMENT TABLE. The driver reads it at its own constant address (the probe's
    // instrument-table pattern answers where), and the game copies it there from the upload
    // block's $12C7 — just below the song list — at load time. The table is SHARED across the
    // whole soundtrack (verified: every fixture's $5F46 content matches the same ROM bytes,
    // across all three song regions), so this copy is per-image, not per-song. Without it the
    // slots' SRCNs read stream bytes and nothing decodes — the first ROM-route round's
    // "none of the instrument slots decoded to a playable sample".
    {
        const NinSpcProbe probe = probeNinSpcSpc(aram);
        constexpr std::uint16_t kTableUploadAram = 0x12C7;
        const std::size_t tableSpan = kListRootAram - kTableUploadAram;
        const std::size_t src = listDelta + kTableUploadAram;
        if (probe.isNinSpc && probe.instrTableAram != 0 &&
            src + tableSpan <= rom.size() &&
            probe.instrTableAram + tableSpan <= kAramSize) {
            std::memcpy(aram.data() + probe.instrTableAram, rom.data() + src, tableSpan);
        }
    }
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
    const auto driverFind = [&]() {
        for (std::size_t i = 0; i + sizeof(kSmwDriverPattern) <= rom.size(); ++i) {
            bool ok = true;
            for (std::size_t j = 0; j < sizeof(kSmwDriverPattern); ++j) {
                if (kSmwDriverMask[j] != 0 && rom[i + j] != kSmwDriverPattern[j]) {
                    ok = false;
                    break;
                }
            }
            if (ok) return static_cast<std::int32_t>(i);
        }
        return -1;
    };
    if (driverFind() < 0) {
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
    probe.isSmwRom = true;
    probe.listRomBase =
        static_cast<std::uint32_t>(rootIt - rom.begin()) - kListRootAram;
    return probe;
}

std::size_t ninSpcSmwRomSongCount() { return 36; }

const NinSpcRomSong& ninSpcSmwRomSong(std::size_t index) {
    static constexpr NinSpcRomSong kSongs[] = {
        {0x13B0, "09 Star Road"},
        {0x13DC, "08 Valley of Bowser"},
        {0x1418, "04 Wandering the Plains"},
        {0x1442, "03 Yoshi's Island"},
        {0x146C, "05 Vanilla Dome"},
        {0x1490, "16a Fortress"},
        {0x14AA, "02 Title"},
        {0x14BE, "36 The Yoshis are Home"},
        {0x14F4, "37a Cast List"},
        {0x1530, "07 Bowser's Castle Emerges"},
        {0x1544, "10a Special World"},
        {0x1552, "17a P-Switch"},
        {0x15A6, "29 Game Over"},
        {0x15DE, "28 Player Down"},
        {0x15F2, "24 Course Clear"},
        {0x1618, "12a Athletic"},
        {0x161E, "37b Cast List (Looped)"},
        {0x16C6, "14a Swimming"},
        {0x1772, "13a Underground"},
        {0x17DA, "15a Haunted House"},
        {0x18AA, "11a Overworld"},
        {0x1956, "18a Invincible"},
        {0x196E, "26 Secret Exit!"},
        {0x1982, "25 Fade Out!"},
        {0x1996, "19a Bonus Game"},
        {0x1A24, "22 Egg is Rescued"},
        {0x1A38, "23 World Clear"},
        {0x1A5E, "30b The Evil King Bowser (Intro)"},
        {0x1A62, "30a The Evil King Bowser"},
        {0x1B34, "30c Bowser's Last Attack"},
        {0x1B64, "30d Bowser's Last Attack (Faster)"},
        {0x1B94, "31a Bowser Zoom"},
        {0x1BBA, "32 Peach's Item"},
        {0x1BCE, "33 Bowser Defeated"},
        {0x1BF6, "34 Princess Peach is Rescued"},
    };
    return kSongs[std::min(index, std::size(kSongs) - 1)];
}

base::Result<std::vector<std::uint8_t>> buildNinSpcSmwRomSpc(
    std::span<const std::uint8_t> rom, std::uint32_t listRomBase, std::uint16_t playlistAram) {
    constexpr std::size_t kHeaderSize = 0x100;
    constexpr std::size_t kAramSize = 0x10000;
    constexpr std::size_t kDspSize = 0x80;

    base::Result<std::vector<std::uint8_t>> result;
    const std::uint32_t listDelta = listRomBase - kListRootAram;
    const std::vector<std::uint32_t> regions =
        deriveRegions(rom, listDelta, ninSpcSmwRomSongCount());

    // ---- the driver and the sample directory (region-independent) ----
    const auto driverHit = [&] {
        for (std::size_t i = 0; i + sizeof(kSmwDriverPattern) <= rom.size(); ++i) {
            bool ok = true;
            for (std::size_t j = 0; j < sizeof(kSmwDriverPattern); ++j) {
                if (kSmwDriverMask[j] != 0 && rom[i + j] != kSmwDriverPattern[j]) {
                    ok = false;
                    break;
                }
            }
            if (ok) return static_cast<std::int32_t>(i);
        }
        return -1;
    }();
    const auto dirHit = [&] {
        const auto it = std::search(rom.begin(), rom.end(), kSmwDirHead,
                                    kSmwDirHead + sizeof(kSmwDirHead));
        return it == rom.end() ? -1 : static_cast<std::int32_t>(it - rom.begin());
    }();
    if (driverHit < 0 || dirHit < 0) {
        result.error = {base::Code::UnsupportedVersion,
                        "the driver image or the sample directory was not found in the cartridge (driver " +
                            std::to_string(driverHit) + ", dir " + std::to_string(dirHit) + ")"};
        return result;
    }
    const std::uint32_t driverDelta = static_cast<std::uint32_t>(driverHit) - kDriverPatternAram;
    const std::uint32_t sampleDelta = static_cast<std::uint32_t>(dirHit) - kDirPageAram;

    // ---- THE REGION THAT DECODES, not merely the first that validates. A base a few bytes off
    // the true one can validate a repetitive playlist's structure (the walk lands on shifted
    // bytes that still parse), and its assembly then decodes garbage — measured on Valley of
    // Bowser, which "validated" at trueBase+4. The acceptance test is therefore the song's own
    // decode: assemble from each candidate region in score order and keep the first image that
    // decodes with notes. The assembly is a few block copies and the decode is bounded.
    std::optional<std::vector<std::uint8_t>> accepted;
    for (const std::uint32_t songDelta : regions) {
        if (!RegionValidator{rom, songDelta}.validPlaylist(playlistAram)) continue;
        const bool fits = songDelta + 0x1400 <= rom.size() &&
                          songDelta + kDirPageAram + 0x4000 <= rom.size();
        if (!fits) continue;
        auto attempt = assembleSmwRomSpc(rom, songDelta, listDelta, driverDelta, sampleDelta,
                                         playlistAram);
        if (!attempt) continue;
        base::Result<NinSpcSong> decoded = decodeNinSpcSpc(attempt.value());
        if (decoded.ok() && decoded.value.sequence.noteCount > 0) {
            accepted = std::move(attempt);
            break;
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
