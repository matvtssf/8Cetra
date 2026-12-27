// Akao Sequencer -- Konami N-SPC cartridge readers (Super Castlevania IV & TMNT IV).

#include "akseq/codec/snes/ninspc_konami_rom.h"

#include "akseq/codec/snes/konami_lzss.h"

#include <algorithm>
#include <array>
#include <cstdio>
#include <cstring>
#include <vector>

namespace akseq::codec::snes {
namespace {

constexpr std::size_t kAramSize = 0x10000u;
constexpr std::size_t kSpcSize = 0x100u + kAramSize + 0x80u;

[[nodiscard]] std::uint16_t rd16Le(std::span<const std::uint8_t> buf, std::size_t at) noexcept {
    return static_cast<std::uint16_t>(buf[at] | (static_cast<std::uint16_t>(buf[at + 1]) << 8));
}

[[nodiscard]] std::vector<std::uint8_t> wrapSpcSnapshot(std::span<const std::uint8_t> aram,
                                                        std::uint8_t dirPage,
                                                        const char* title,
                                                        const char* game) {
    std::vector<std::uint8_t> spc(kSpcSize, 0);
    static constexpr const char* kMagic = "SNES-SPC700 Sound File Data v0.30";
    std::memcpy(spc.data(), kMagic, 33);
    spc[0x21] = 0x1A;
    spc[0x22] = 0x1A;
    spc[0x23] = 0x1A;  // no ID666 tag? 0x1A means present
    spc[0x24] = 30;
    if (title != nullptr) {
        const std::size_t n = std::min<std::size_t>(std::strlen(title), 32);
        std::memcpy(spc.data() + 0x2E, title, n);
    }
    if (game != nullptr) {
        const std::size_t n = std::min<std::size_t>(std::strlen(game), 32);
        std::memcpy(spc.data() + 0x4E, game, n);
    }
    std::memcpy(spc.data() + 0x100, aram.data(), kAramSize);
    std::uint8_t* dsp = spc.data() + 0x10100;
    dsp[0x0C] = 0x7F;  // MVOL L
    dsp[0x1C] = 0x7F;  // MVOL R
    dsp[0x5D] = dirPage;
    dsp[0x6C] = 0x00;  // FLG (echo writes enabled, unmuted)
    return spc;
}

void writeSpcHeaderBytes(std::span<std::uint8_t> spc, std::uint16_t dest,
                         std::span<const std::uint8_t> payload) {
    if (dest < kAramSize) {
        const std::size_t n = std::min<std::size_t>(payload.size(), kAramSize - dest);
        std::memcpy(spc.data() + 0x100 + dest, payload.data(), n);
    }
}

[[nodiscard]] bool headerEquals(std::span<const std::uint8_t> buf,
                                std::initializer_list<std::uint8_t> prefix) noexcept {
    if (buf.size() < prefix.size()) return false;
    std::size_t i = 0;
    for (std::uint8_t b : prefix) {
        if (buf[i++] != b) return false;
    }
    return true;
}

[[nodiscard]] std::uint64_t fnv1a64(std::span<const std::uint8_t> bytes) noexcept {
    std::uint64_t h = 0xCBF29CE484222325ULL;
    for (std::uint8_t b : bytes) {
        h ^= static_cast<std::uint64_t>(b);
        h *= 0x100000001B3ULL;
    }
    return h;
}

// Evidence-based titles keyed on the 32-byte FNV-1a64 hash of the decompressed song header (docs/252).
// SCIV: derived from `KonamiSNES/cv4/*.spc` `$3C00..$3C1F` headers (USA rev, 34/35 unique matches).
[[nodiscard]] const char* scivSongTitleForHeader(std::span<const std::uint8_t> h, int idx) {
    (void)idx;
    if (h.size() < 32) return nullptr;
    switch (fnv1a64(h.subspan(0, 32))) {
        case 0x990EF950AD5117D1ULL: return "Prologue";
        case 0x206E0DBEF33908E3ULL: return "Theme of Simon";
        case 0x7826A0EAEE8B3CAAULL: return "Forest of Monsters";
        case 0xA1920CAEA752E99EULL: return "The Cave";
        case 0xCAE7AE2913E1AB7BULL: return "The Waterfalls";
        case 0x546AE42E3BFBEF60ULL: return "The Submerged City";
        case 0x16BFB7EC70EE9C01ULL: return "Rotating Room";
        case 0x0EE64EA0760BD3FDULL: return "Spinning Tower";
        case 0xBD18B81C6205F794ULL: return "In the Castle";
        case 0x51CC4076329E5FC6ULL: return "The Castle's Gate";
        case 0x3F6037867A1C9807ULL: return "Entrance Hall";
        case 0x7F629ED47E70D49FULL: return "Chandeliers";
        case 0x5C4F72F86B223230ULL: return "Pillared Corridor";
        case 0xF125F7300D5F5205ULL: return "Cellar";
        case 0x196C2FE3DA3AB0F4ULL: return "Treasury Room";
        case 0x3E25A867C9DA6B5BULL: return "Bloody Tears";
        case 0xE74CFFCC75F43512ULL: return "Vampire Killer";
        case 0xBD4E4F4F03F173D7ULL: return "Beginning";
        case 0x942469F696A6C33DULL: return "Room of Close Associates";
        case 0xA41EBFC83590F01FULL: return "Secret Room";
        case 0x4DD4E7E8AD7D42E8ULL: return "Boss 1";
        case 0xAA757ED8F8EFB44AULL: return "Boss 2";
        case 0xE100ED07047147D1ULL: return "Dracula Battle";
        case 0xAD4179EA083D9C2BULL: return "Demon Castle Dracula";
        case 0x4803DCEEBFF3EC6BULL: return "Dracula's Theme";
        case 0x9AB04C3B6B05B806ULL: return "Password";
        case 0x65EFE068F78C7F5CULL: return "Game Over";
        case 0x4940D96105A98096ULL: return "Map A";
        case 0x01BB4558FC9F450FULL: return "Map B";
        case 0xABE29B671F4D29F5ULL: return "Map C";
        case 0xF50E35BC45C5B9F1ULL: return "Map D";
        case 0xC1BD508433B6A8BBULL: return "Stage Clear";
        case 0x4BE4966C4DF5312FULL: return "Dracula's Death";
        case 0xEF168BB96A5EBAE9ULL: return "Ending";
        default: return nullptr;
    }
}

// TMNT IV: derived from `KonamiSNES/tmnt4/*.spc` `$3000..$301F` headers (USA rev).
[[nodiscard]] const char* tmnt4SongTitleForHeader(std::span<const std::uint8_t> h, int idx) {
    (void)idx;
    if (h.size() < 32) return nullptr;
    switch (fnv1a64(h.subspan(0, 32))) {
        case 0xF30F5AEDE3766484ULL: return "Big Apple, 3 A.M.";
        case 0xC56F022E57DBAD96ULL: return "Climactic Battle";
        case 0xC8E43BDBCEFE54A7ULL: return "All Clear!";
        case 0x4AA740312C66AC94ULL: return "Bummer...";
        case 0x1CA740E66674D34EULL: return "Alleycat Blues";
        case 0x7B1556923A1707F2ULL: return "Turtle Select";
        case 0x3E900CAF81737DE3ULL: return "Turtle Power";
        case 0x81D8293294622A02ULL: return "Sparring Match";
        case 0x289AC7C327AA6C91ULL: return "The Lady Liberty Vanishes";
        case 0x1E4209625798219AULL: return "Sewer Surfin'";
        case 0xD492E57206EF5CC7ULL: return "Prehistoric Turtlesaurus";
        case 0xDE629F286022C316ULL: return "Skull & Crossbones";
        case 0x1CF7DFE705A105FFULL: return "Bury My Shell at Wounded Knee";
        case 0xE74AC84E2AFD4698ULL: return "Neon Night-Riders";
        case 0xDB5416045E82CF68ULL: return "Star Base ~ Where No Turtle Has Gone Before";
        case 0x573559802D53018AULL: return "Technodrome ~ The Final Shell Shock";
        case 0x2EB9F501CC51F7C4ULL: return "Let's Do the Time Warp Again";
        case 0xC6BBE4556B69BBF6ULL: return "Bouncing Back";
        case 0x6F47178826DBEA66ULL: return "Signing Off";
        case 0x6F85337BD35F0BE6ULL: return "Flying High";
        case 0x8DD310153DB6A870ULL: return "Technodrome ~ Let's Kick Shell!";
        case 0xE7242C21B12C7BC5ULL: return "Warming Up";
        case 0x53951296EA5B2A6AULL: return "The Technodrome Appears";
        case 0x1B62F2478ACE705DULL: return "Turning Back the Clock";
        case 0x6E8DAF70222FCF96ULL: return "Going Up";
        case 0x7FBE0C4008912A3CULL: return "Thanks For the Memories";
        case 0x6FBFD0D1BC141698ULL: return "Shredder's Trump Card";
        case 0x47FF8525821CBBFDULL: return "Try Harder";
        case 0xCD80FC13EA4118CDULL: return "Eye of the Turtle";
        case 0x91A7DB041CFD99EDULL: return "In the Nick of Time";
        case 0x13565C6E62573029ULL: return "Under Pressure";
        default: return nullptr;
    }
}

[[nodiscard]] bool matchesBootPattern(std::span<const std::uint8_t> rom,
                                      std::size_t off,
                                      std::span<const std::uint8_t> pat) noexcept {
    return off + pat.size() <= rom.size() &&
           std::memcmp(rom.data() + off, pat.data(), pat.size()) == 0;
}

// Verify a booted ARAM is Konami N-SPC and populate songs/sfx.
[[nodiscard]] bool probeScivAt(std::span<const std::uint8_t> rom, NinSpcKonamiRomProbe& out) {
    // USA SCIV boot script @ 0x0B5F9: LZSS($7F80,$1C:8000) RAW($5000,$1D:AD35,$2F80) LZSS($0400,$1D:8000) FFFF
    static constexpr std::array<std::uint8_t, 14> kBootSig = {
        0x80, 0x7F, 0x00, 0x80, 0x1C, 0xFE, 0xFF, 0x00, 0x50, 0x35, 0xAD, 0x1D, 0x80, 0x2F};
    std::size_t bootOff = 0;
    bool found = false;
    if (matchesBootPattern(rom, 0x0B5F9u, kBootSig)) {
        bootOff = 0x0B5F9u;
        found = true;
    } else {
        // Fallback scan inside banks $00-$07 for the boot script sequence.
        const std::size_t limit = std::min<std::size_t>(rom.size(), 0x40000u);
        for (std::size_t p = 0; p + kBootSig.size() + 7 <= limit; ++p) {
            if (rom[p] == 0x80 && rom[p + 1] == 0x7F && rom[p + 5] == 0xFE &&
                rom[p + 6] == 0xFF && rom[p + 7] == 0x00 && rom[p + 8] == 0x50 &&
                rom[p + 14] == 0x00 && rom[p + 15] == 0x04) {
                bootOff = p;
                found = true;
                break;
            }
        }
    }
    if (!found) return false;

    std::vector<std::uint8_t> aram(kAramSize, 0);
    auto boot = runKonamiUploadScript(rom, bootOff, aram);
    if (!boot.ok()) return false;
    const NinSpcProbe probe = probeNinSpcSpc(aram);
    if (!probe.isNinSpc || probe.profile != NinSpcProfile::Konami ||
        probe.konamiSfxTableAram == 0) {
        return false;
    }

    // Locate the 7-byte song script run: `01 A0 00 3C [addrLo addrHi bank]`.
    std::size_t tblOff = 0;
    if (0x0B656u + 7 <= rom.size() && rd16Le(rom, 0x0B656u) == 0xA001u &&
        rd16Le(rom, 0x0B658u) == 0x3C00u) {
        tblOff = 0x0B656u;
    } else {
        const std::size_t scanStart = boot.value.endOffset;
        const std::size_t scanEnd = std::min<std::size_t>(rom.size(), scanStart + 0x200u);
        for (std::size_t p = scanStart; p + 7 <= scanEnd; ++p) {
            if (rd16Le(rom, p) == 0xA001u && rd16Le(rom, p + 2) == 0x3C00u) {
                tblOff = p;
                break;
            }
        }
    }
    if (tblOff == 0) return false;

    out.isScivRom = true;
    out.bootScriptOffset = static_cast<std::uint32_t>(bootOff);
    out.songTableOffset = static_cast<std::uint32_t>(tblOff);
    out.sfxTableAram = probe.konamiSfxTableAram;
    out.sfx = scanNinSpcKonamiSfx(aram, probe);

    for (int i = 0; i < 64; ++i) {
        const std::size_t at = tblOff + static_cast<std::size_t>(i) * 7u;
        if (at + 7 > rom.size()) break;
        if (rd16Le(rom, at) != 0xA001u) break;
        const std::uint16_t dest = rd16Le(rom, at + 2);
        const std::uint16_t srcAddr = rd16Le(rom, at + 4);
        const std::uint8_t srcBank = rom[at + 6];
        const std::size_t srcOff = konamiLoRomToFileOffset(srcAddr, srcBank);
        if (srcOff == static_cast<std::size_t>(-1) || srcOff >= rom.size()) break;

        NinSpcKonamiRomSong s;
        s.index = i;
        s.romOffset = static_cast<std::uint32_t>(at);
        s.destAram = dest;
        s.srcAddr = srcAddr;
        s.srcBank = srcBank;
        auto dec = konamiDecompressLzss(rom, srcOff, 32);
        const char* known = dec.ok() ? scivSongTitleForHeader(dec.value, i) : nullptr;
        if (known != nullptr) {
            s.title = known;
        } else {
            char buf[32];
            std::snprintf(buf, sizeof(buf), "Song %02d", i + 1);
            s.title = buf;
        }
        out.songs.push_back(std::move(s));
    }
    return !out.songs.empty();
}

[[nodiscard]] bool probeTmnt4At(std::span<const std::uint8_t> rom, NinSpcKonamiRomProbe& out) {
    // USA TMNT IV boot script @ 0x139BF:
    //   00 3E 47 A4 9F | 00 61 49 C7 9F | 02 7E 00 80 9E | 00 FE 4D E4 9F | 00 04 00 80 1F | FF
    std::size_t bootOff = 0;
    bool found = false;
    if (0x139BFu + 25 <= rom.size() && rd16Le(rom, 0x139BFu) == 0x3E00u &&
        rd16Le(rom, 0x139D3u) == 0xFE00u && rd16Le(rom, 0x139D8u) == 0x0400u) {
        bootOff = 0x139BFu;
        found = true;
    } else {
        // Fallback: look for TMNT4's 5-entry boot script signature (`00 FE .. .. 9F 00 04 .. .. 1F`).
        const std::size_t limit = std::min<std::size_t>(rom.size(), 0x40000u);
        for (std::size_t p = 15; p + 10 <= limit; ++p) {
            if (rom[p] == 0x00 && rom[p + 1] == 0xFE && (rom[p + 4] & 0x80u) != 0 &&
                rom[p + 5] == 0x00 && rom[p + 6] == 0x04 && (rom[p + 9] & 0x80u) == 0) {
                bootOff = p - 15;
                found = true;
                break;
            }
        }
    }
    if (!found) return false;

    std::vector<std::uint8_t> aram(kAramSize, 0);
    // TMNT IV boot script has 5 entries (25 bytes), terminated by single 0xFF.
    if (bootOff + 25 > rom.size()) return false;
    std::size_t p = bootOff;
    for (int op = 0; op < 5; ++op) {
        const std::uint16_t dest = rd16Le(rom, p);
        const std::uint16_t sa = rd16Le(rom, p + 2);
        const std::uint8_t sb = rom[p + 4];
        const std::size_t off = konamiLoRomToFileOffset(sa, sb);
        if (off == static_cast<std::size_t>(-1) || off + 2 > rom.size()) return false;
        if ((sb & 0x80u) != 0) {
            const std::size_t total = rd16Le(rom, off);
            if (total < 2 || off + total > rom.size() || dest + (total - 2) > kAramSize) {
                return false;
            }
            std::copy_n(rom.data() + off + 2, total - 2, aram.data() + dest);
        } else {
            auto dec = konamiDecompressLzss(rom, off, kAramSize - dest);
            if (!dec.ok()) return false;
            std::copy(dec.value.begin(), dec.value.end(), aram.begin() + dest);
        }
        p += 5;
    }

    const NinSpcProbe probe = probeNinSpcSpc(aram);
    if (!probe.isNinSpc || probe.profile != NinSpcProfile::Konami ||
        probe.konamiSfxTableAram == 0) {
        return false;
    }

    // TMNT IV song table: 3-byte [srcAddr:u16][srcBank:u8] entries uploading to ARAM $3000.
    std::size_t tblOff = 0x138E8u;
    if (tblOff + 3 > rom.size() || rd16Le(rom, tblOff) != 0x8000u) {
        return false;
    }

    out.isTmnt4Rom = true;
    out.bootScriptOffset = static_cast<std::uint32_t>(bootOff);
    out.songTableOffset = static_cast<std::uint32_t>(tblOff);
    out.sfxTableAram = probe.konamiSfxTableAram;
    out.sfx = scanNinSpcKonamiSfx(aram, probe);

    for (int i = 0; i < 48; ++i) {
        const std::size_t at = tblOff + static_cast<std::size_t>(i) * 3u;
        if (at + 3 > rom.size()) break;
        const std::uint16_t srcAddr = rd16Le(rom, at);
        const std::uint8_t srcBank = rom[at + 2];
        const std::uint8_t bank7 = static_cast<std::uint8_t>(srcBank & 0x7Fu);
        if (srcAddr < 0x8000u || bank7 < 0x18u || bank7 > 0x1Fu) break;
        const std::size_t srcOff = konamiLoRomToFileOffset(srcAddr, srcBank);
        if (srcOff == static_cast<std::size_t>(-1) || srcOff + 2 > rom.size()) break;

        NinSpcKonamiRomSong s;
        s.index = i;
        s.romOffset = static_cast<std::uint32_t>(at);
        s.destAram = 0x3000u;
        s.srcAddr = srcAddr;
        s.srcBank = srcBank;
        // In TMNT IV's song table, bit 7 of srcBank is the LoROM FastROM bank mirror ($9F = $1F),
        // NOT a raw-block flag; every song entry is LZSS-compressed.
        std::vector<std::uint8_t> head;
        auto dec = konamiDecompressLzss(rom, srcOff, 32);
        if (dec.ok()) head = std::move(dec.value);
        if (head.size() < 16) continue;
        // Validate it looks like a $3000 section/playlist header.
        const std::uint16_t w0 = rd16Le(head, 0);
        if (w0 < 0x3002u || w0 >= 0x3E00u) break;
        const char* known = tmnt4SongTitleForHeader(head, i);
        if (known != nullptr) {
            s.title = known;
        } else {
            char buf[32];
            std::snprintf(buf, sizeof(buf), "Song %02d", i + 1);
            s.title = buf;
        }
        out.songs.push_back(std::move(s));
    }
    return !out.songs.empty();
}

base::Result<std::vector<std::uint8_t>> buildBootAram(std::span<const std::uint8_t> rom,
                                                      const NinSpcKonamiRomProbe& probe) {
    std::vector<std::uint8_t> aram(kAramSize, 0);
    if (probe.isScivRom) {
        auto r = runKonamiUploadScript(rom, probe.bootScriptOffset, aram);
        if (!r.ok()) return {.error = r.error};
        return {.value = std::move(aram), .error = {}};
    }
    if (probe.isTmnt4Rom) {
        std::size_t p = probe.bootScriptOffset;
        for (int op = 0; op < 5; ++op) {
            if (p + 5 > rom.size()) {
                return {.error = {.code = base::Code::TooSmall,
                                  .detail = "tmnt4 boot script truncated"}};
            }
            const std::uint16_t dest = rd16Le(rom, p);
            const std::uint16_t sa = rd16Le(rom, p + 2);
            const std::uint8_t sb = rom[p + 4];
            const std::size_t off = konamiLoRomToFileOffset(sa, sb);
            if (off == static_cast<std::size_t>(-1) || off + 2 > rom.size()) {
                return {.error = {.code = base::Code::TrackOutOfRange,
                                  .detail = "tmnt4 boot block out of ROM bounds"}};
            }
            if ((sb & 0x80u) != 0) {
                const std::size_t total = rd16Le(rom, off);
                if (total < 2 || off + total > rom.size() || dest + (total - 2) > kAramSize) {
                    return {.error = {.code = base::Code::TooSmall,
                                      .detail = "tmnt4 raw block invalid"}};
                }
                std::copy_n(rom.data() + off + 2, total - 2, aram.data() + dest);
            } else {
                auto dec = konamiDecompressLzss(rom, off, kAramSize - dest);
                if (!dec.ok()) return {.error = dec.error};
                std::copy(dec.value.begin(), dec.value.end(), aram.begin() + dest);
            }
            p += 5;
        }
        return {.value = std::move(aram), .error = {}};
    }
    return {.error = {.code = base::Code::UnsupportedVersion,
                      .detail = "not a Konami N-SPC cartridge"}};
}

}  // namespace

NinSpcKonamiRomProbe probeNinSpcKonamiRom(std::span<const std::uint8_t> rom) {
    NinSpcKonamiRomProbe probe;
    if (rom.size() < 0x8000u) {
        probe.reason = "image smaller than a Super Famicom cartridge";
        return probe;
    }
    if (probeScivAt(rom, probe)) return probe;
    if (probeTmnt4At(rom, probe)) return probe;
    probe.reason = "no Konami N-SPC boot script (SCIV / TMNT IV) found in ROM";
    return probe;
}

base::Result<std::vector<std::uint8_t>> buildNinSpcKonamiRomSongSpc(
    std::span<const std::uint8_t> rom, const NinSpcKonamiRomProbe& probe, int songIndex) {
    if (songIndex < 0 || static_cast<std::size_t>(songIndex) >= probe.songs.size()) {
        return {.error = {.code = base::Code::NoSequence,
                          .detail = "konami n-spc rom: song index out of range"}};
    }
    auto aramRes = buildBootAram(rom, probe);
    if (!aramRes.ok()) return {.error = aramRes.error};
    auto& aram = aramRes.value;

    const NinSpcKonamiRomSong& song = probe.songs[static_cast<std::size_t>(songIndex)];
    const std::size_t srcOff = konamiLoRomToFileOffset(song.srcAddr, song.srcBank);
    if (srcOff == static_cast<std::size_t>(-1) || srcOff + 2 > rom.size()) {
        return {.error = {.code = base::Code::TrackOutOfRange,
                          .detail = "konami n-spc rom: song source out of ROM bounds"}};
    }
    // In TMNT IV's song table, bit 7 of srcBank is the LoROM FastROM mirror, not a RAW flag.
    auto dec = konamiDecompressLzss(rom, srcOff, kAramSize - song.destAram);
    if (!dec.ok()) return {.error = dec.error};
    std::copy(dec.value.begin(), dec.value.end(), aram.begin() + song.destAram);

    const NinSpcProbe spcProbe = probeNinSpcSpc(aram);
    // Both SCIV ($3C00) and TMNT IV ($3000) uploaded song blocks already begin with their
    // playlist (e.g. SCIV [0] `08 3C C8 00 00 3C 00 00` has w0=$3C08 <= $3C10 and IS a playlist,
    // not a section header). Point cursor directly at dest and zero baseZp if present.
    const std::uint16_t cursor = song.destAram;
    aram[spcProbe.cursorZp] = static_cast<std::uint8_t>(cursor & 0xFFu);
    aram[spcProbe.cursorZp + 1] = static_cast<std::uint8_t>((cursor >> 8) & 0xFFu);
    if (probe.isScivRom) {
        // SCIV `ptnIncSectionPtrGD3` reads base address from dp $4B.
        aram[0x4Bu] = 0x00u;
        aram[0x4Cu] = 0x00u;
    }

    auto spc = wrapSpcSnapshot(aram, 0xFEu, song.title.c_str(),
                               probe.isScivRom ? "Super Castlevania IV"
                                               : "TMNT IV: Turtles in Time");
    return {.value = std::move(spc), .error = {}};
}

base::Result<std::vector<std::uint8_t>> buildNinSpcKonamiRomSfxSpc(
    std::span<const std::uint8_t> rom, const NinSpcKonamiRomProbe& probe, int sfxIndex) {
    if (sfxIndex < 0 || static_cast<std::size_t>(sfxIndex) >= probe.sfx.size()) {
        return {.error = {.code = base::Code::NoSequence,
                          .detail = "konami n-spc rom: SFX index out of range"}};
    }
    auto aramRes = buildBootAram(rom, probe);
    if (!aramRes.ok()) return {.error = aramRes.error};
    auto baseSpc = wrapSpcSnapshot(aramRes.value, 0xFEu, "SFX",
                                   probe.isScivRom ? "Super Castlevania IV"
                                                   : "TMNT IV: Turtles in Time");
    return buildNinSpcKonamiSfxSpc(baseSpc, probe.sfx[static_cast<std::size_t>(sfxIndex)].headerAram);
}

}  // namespace akseq::codec::snes
