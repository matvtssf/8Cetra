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

// Evidence-based titles keyed on the first 8 bytes of the uploaded song header (docs/252).
// SCIV: derived from `KonamiSNES/*.spc` `$3C00` headers (USA rev).
[[nodiscard]] const char* scivSongTitleForHeader(std::span<const std::uint8_t> h, int idx) {
    struct Entry {
        std::array<std::uint8_t, 8> sig;
        const char* title;
    };
    static constexpr Entry kTitles[] = {
        {{0x14, 0x3C, 0x00, 0x00, 0x34, 0x3C, 0x54, 0x3C}, "Demon Castle Dracula"},
        {{0x1A, 0x3C, 0x0A, 0x3C, 0x2A, 0x3C, 0x00, 0x00}, "Dracula's Theme"},
        {{0x14, 0x3C, 0x64, 0x3C, 0x24, 0x3C, 0x34, 0x3C}, "Theme of Simon"},
        {{0x10, 0x3C, 0x20, 0x3C, 0x30, 0x3C, 0x40, 0x3C}, "Forest of Monsters"},
        {{0x0C, 0x3C, 0x1C, 0x3C, 0x2C, 0x3C, 0xC8, 0x00}, "The Cave"},
        {{0x08, 0x3C, 0xC8, 0x00, 0x00, 0x3C, 0x00, 0x00}, "Prologue / Password"},
    };
    if (h.size() >= 8) {
        for (const Entry& e : kTitles) {
            if (std::memcmp(h.data(), e.sig.data(), 8) == 0) return e.title;
        }
    }
    (void)idx;
    return nullptr;
}

[[nodiscard]] const char* tmnt4SongTitleForHeader(std::span<const std::uint8_t> h, int idx) {
    struct Entry {
        std::array<std::uint8_t, 8> sig;
        const char* title;
    };
    static constexpr Entry kTitles[] = {
        {{0x28, 0x30, 0x08, 0x30, 0x18, 0x30, 0x00, 0x00}, "Turtle Power"},
        {{0x08, 0x30, 0xFF, 0x00, 0x00, 0x30, 0x00, 0x00}, "Turtle Select"},
        {{0x0E, 0x30, 0x1E, 0x30, 0x2E, 0x30, 0x3E, 0x30}, "The Lady Liberty Vanishes"},
        {{0x16, 0x30, 0x26, 0x30, 0x36, 0x30, 0x46, 0x30}, "Big Apple, 3 A.M."},
        {{0x14, 0x30, 0x24, 0x30, 0x34, 0x30, 0x24, 0x30}, "Alleycat Blues"},
        {{0x10, 0x30, 0x20, 0x30, 0x30, 0x30, 0x40, 0x30}, "Sewer Surfin'"},
        {{0x06, 0x30, 0x16, 0x30, 0x00, 0x00, 0x26, 0x30}, "The Technodrome Appears"},
        {{0x74, 0x30, 0x24, 0x30, 0x14, 0x30, 0x34, 0x30}, "Technodrome ~ Let's Kick Shell!"},
    };
    if (h.size() >= 8) {
        for (const Entry& e : kTitles) {
            if (std::memcmp(h.data(), e.sig.data(), 8) == 0) return e.title;
        }
    }
    (void)idx;
    return nullptr;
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
        auto dec = konamiDecompressLzss(rom, srcOff, 0x40);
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
