// Akao Sequencer — the N-SPC cartridge façade implementation. See the header for the contract.

#include "akseq/codec/snes/ninspc_cart.h"

#include "akseq/codec/snes/ninspc_actr_sfx.h"
#include "akseq/codec/snes/ninspc_smw_sfx.h"

#include <cstdio>
#include <string>
#include <utility>

namespace akseq::codec::snes {
namespace {

// A row's title is what is KNOWN about it: the soundtrack's fixture name for music, and — for an
// effect, which no N-SPC cartridge names — the id and the set that plays it. A title is a claim, and
// this build does not make one the cartridge does not support.
[[nodiscard]] std::string effectTitle(int setId, int sfxId) {
    char buffer[48];
    if (setId > 0) {
        std::snprintf(buffer, sizeof buffer, "Sound Effect %d:%02X", setId, sfxId & 0xFF);
    } else {
        std::snprintf(buffer, sizeof buffer, "Sound Effect %02X", sfxId & 0xFF);
    }
    return std::string(buffer);
}

[[nodiscard]] SnesImportSong musicRow(int index, const char* title, const char* driverId,
                                      std::uint32_t address, std::size_t length,
                                      bool addressIsAram) {
    SnesImportSong row;
    row.index = index;
    row.title = title != nullptr ? title : "";
    row.driverId = driverId;
    row.verified = true;
    row.address = address;
    row.length = length;
    row.addressIsAram = addressIsAram;
    return row;
}

}  // namespace

NinSpcCartProbe probeNinSpcCart(std::span<const std::uint8_t> rom) {
    NinSpcCartProbe probe;
    // THE MUSIC READERS' OWN PROBES decide: each claims the image by the driver's content. The
    // Quintet probes answer the game from their own anchors, and SMW's by its driver pattern plus
    // the stock list tree's bytes — so no image is claimed twice and a cartridge this build does not
    // read is refused with the last probe's sentence rather than by "nothing matched".
    NinSpcActrRomProbe actr = probeNinSpcActrRom(rom);
    if (actr.isActRaiserRom) {
        probe.game = actr.profile == NinSpcProfile::QuintetActR2 ? NinSpcCartGame::ActRaiser2
                                                                 : NinSpcCartGame::ActRaiser;
        probe.profile = actr.profile;
        probe.actr = std::move(actr);
        return probe;
    }
    NinSpcRomProbe smw = probeNinSpcSmwRom(rom);
    if (smw.isSmwRom) {
        probe.game = NinSpcCartGame::Smw;
        probe.profile = NinSpcProfile::Earlier;
        probe.smw = std::move(smw);
        return probe;
    }
    NinSpcAlttpRomProbe alttp = probeNinSpcAlttpRom(rom);
    if (alttp.isAlttpRom) {
        probe.game = NinSpcCartGame::Alttp;
        probe.profile = NinSpcProfile::Alttp;
        probe.alttp = std::move(alttp);
        return probe;
    }
    NinSpcKonamiRomProbe konami = probeNinSpcKonamiRom(rom);
    if (konami.isScivRom || konami.isTmnt4Rom) {
        probe.game = konami.isScivRom ? NinSpcCartGame::Sciv : NinSpcCartGame::Tmnt4;
        probe.profile = NinSpcProfile::Konami;
        probe.konami = std::move(konami);
        return probe;
    }
    if (rom.size() < 0x8000) {
        probe.reason = "the image is smaller than a Super Famicom cartridge";
    } else if (!actr.reason.empty()) {
        probe.reason = actr.reason;
    } else if (!smw.reason.empty()) {
        probe.reason = smw.reason;
    } else {
        probe.reason = "no N-SPC driver this build reads was found in the cartridge";
    }
    return probe;
}

const char* ninSpcCartDriverId(NinSpcCartGame game) noexcept {
    switch (game) {
        case NinSpcCartGame::ActRaiser: return "actraiser";
        case NinSpcCartGame::ActRaiser2: return "actraiser2";
        case NinSpcCartGame::Smw: return "smw";
        case NinSpcCartGame::Alttp: return "alttp";
        case NinSpcCartGame::Sciv:
        case NinSpcCartGame::Tmnt4: return "konaminspc";
        case NinSpcCartGame::None: break;
    }
    return "";
}

const char* ninSpcCartGameName(NinSpcCartGame game) noexcept {
    switch (game) {
        case NinSpcCartGame::ActRaiser: return "ActRaiser";
        case NinSpcCartGame::ActRaiser2: return "ActRaiser 2";
        case NinSpcCartGame::Smw: return "Super Mario World";
        case NinSpcCartGame::Alttp: return "The Legend of Zelda: A Link to the Past";
        case NinSpcCartGame::Sciv: return "Super Castlevania IV";
        case NinSpcCartGame::Tmnt4: return "TMNT IV: Turtles in Time";
        case NinSpcCartGame::None: break;
    }
    return "";
}

std::vector<SnesImportSong> listNinSpcCartSongs(std::span<const std::uint8_t> rom,
                                                const NinSpcCartProbe& probe) {
    (void)rom;  // the stock tables are complete; the image was validated by the probe
    std::vector<SnesImportSong> rows;
    const char* driverId = ninSpcCartDriverId(probe.game);
    if (probe.game == NinSpcCartGame::None) return rows;
    if (probe.game == NinSpcCartGame::Smw) {
        // The stock soundtrack's table (36 rows). The address a row carries is the playlist's ARAM
        // address: the song's bytes are uploaded into ARAM and that address is what the builder
        // writes the cursor with — a ROM offset here would be the list tree's, not the song's.
        for (std::size_t i = 0; i < ninSpcSmwRomSongCount(); ++i) {
            const NinSpcRomSong& song = ninSpcSmwRomSong(i);
            rows.push_back(musicRow(static_cast<int>(i), song.title, driverId, song.playlistAram, 0,
                                    true));
        }
        return rows;
    }
    if (probe.game == NinSpcCartGame::Alttp) {
        for (std::size_t i = 0; i < ninSpcAlttpRomSongCount(); ++i) {
            const NinSpcAlttpRomSong& song = ninSpcAlttpRomSong(i);
            rows.push_back(musicRow(static_cast<int>(i), song.title, driverId, song.playlistAram,
                                    0, true));
        }
        return rows;
    }
    if (probe.game == NinSpcCartGame::Sciv || probe.game == NinSpcCartGame::Tmnt4) {
        for (const NinSpcKonamiRomSong& song : probe.konami.songs) {
            rows.push_back(musicRow(song.index, song.title.c_str(), driverId, song.destAram, 0,
                                    true));
        }
        return rows;
    }
    // THE QUINTET GAMES: a song is a BLOCK the CPU uploads from the cartridge, so its source offset
    // and byte length are real ROM facts (the address is not an ARAM fact here — the block's
    // destination is the upload's, and the playlist pointer inside it is what the builder reads).
    const std::size_t count = ninSpcActrRomSongCount(probe.profile);
    for (std::size_t i = 0; i < count; ++i) {
        const NinSpcActrRomSong& song = ninSpcActrRomSong(probe.profile, i);
        rows.push_back(musicRow(static_cast<int>(i), song.title, driverId, song.romOffset,
                                song.length, song.romOffset == 0));
    }
    return rows;
}

std::vector<SnesImportSong> listNinSpcCartSoundEffects(std::span<const std::uint8_t> rom,
                                                       const NinSpcCartProbe& probe) {
    std::vector<SnesImportSong> rows;
    const char* driverId = ninSpcCartDriverId(probe.game);
    if (probe.game == NinSpcCartGame::None) return rows;
    if (probe.game == NinSpcCartGame::Smw) {
        for (const NinSpcSmwRomSfx& effect : listNinSpcSmwRomSoundEffects(rom)) {
            SnesImportSong row;
            row.index = effect.index;
            row.title = effectTitle(effect.setId, effect.sfxId);
            row.driverId = driverId;
            row.verified = true;
            row.address = effect.romOffset;
            row.length = effect.length;
            row.addressIsAram = effect.addressIsAram;
            rows.push_back(std::move(row));
        }
        return rows;
    }
    if (probe.game == NinSpcCartGame::Alttp) {
        for (const NinSpcAlttpRomSfx& effect : listNinSpcAlttpRomSoundEffects(rom)) {
            SnesImportSong row;
            row.index = effect.index;
            row.title = effectTitle(effect.setId, effect.sfxId);
            row.driverId = driverId;
            row.verified = true;
            row.address = effect.romOffset;
            row.length = effect.length;
            row.addressIsAram = effect.addressIsAram;
            rows.push_back(std::move(row));
        }
        return rows;
    }
    if (probe.game == NinSpcCartGame::Sciv || probe.game == NinSpcCartGame::Tmnt4) {
        for (const NinSpcKonamiSfx& effect : probe.konami.sfx) {
            SnesImportSong row;
            row.index = effect.index;
            row.title = effectTitle(0, effect.index);
            row.driverId = driverId;
            row.verified = true;
            row.address = effect.headerAram;
            row.length = 0;
            row.addressIsAram = true;
            rows.push_back(std::move(row));
        }
        return rows;
    }
    for (const NinSpcActrRomSfx& effect : listNinSpcActrRomSoundEffects(rom, probe.profile)) {
        SnesImportSong row;
        row.index = effect.index;
        row.title = effectTitle(0, effect.index);
        row.driverId = driverId;
        row.verified = true;
        row.address = effect.romOffset;
        row.length = effect.length;
        row.addressIsAram = effect.addressIsAram;
        rows.push_back(std::move(row));
    }
    return rows;
}

base::Result<std::vector<std::uint8_t>> buildNinSpcCartSongSpc(std::span<const std::uint8_t> rom,
                                                               const NinSpcCartProbe& probe,
                                                               int songIndex) {
    base::Result<std::vector<std::uint8_t>> result;
    if (songIndex < 0) {
        result.error = {base::Code::NoSequence, "N-SPC cartridge: a negative song index"};
        return result;
    }
    const std::size_t index = static_cast<std::size_t>(songIndex);
    switch (probe.game) {
        case NinSpcCartGame::Smw:
            if (index >= ninSpcSmwRomSongCount()) {
                result.error = {base::Code::NoSequence,
                                "N-SPC cartridge: song " + std::to_string(songIndex) +
                                    " is outside the Super Mario World table"};
                return result;
            }
            return buildNinSpcSmwRomSpc(rom, probe.smw.listRomBase,
                                        ninSpcSmwRomSong(index).playlistAram);
        case NinSpcCartGame::ActRaiser:
        case NinSpcCartGame::ActRaiser2:
            if (index >= ninSpcActrRomSongCount(probe.profile)) {
                result.error = {base::Code::NoSequence,
                                std::string("N-SPC cartridge: song ") + std::to_string(songIndex) +
                                    " is outside the " + ninSpcProfileName(probe.profile) +
                                    " table"};
                return result;
            }
            return buildNinSpcActrRomSpc(rom, probe.actr, index);
        case NinSpcCartGame::Alttp:
            if (index >= ninSpcAlttpRomSongCount()) {
                result.error = {base::Code::NoSequence,
                                "N-SPC cartridge: song " + std::to_string(songIndex) +
                                    " is outside the A Link to the Past table"};
                return result;
            }
            return buildNinSpcAlttpRomSpc(rom, probe.alttp, index);
        case NinSpcCartGame::Sciv:
        case NinSpcCartGame::Tmnt4:
            return buildNinSpcKonamiRomSongSpc(rom, probe.konami, songIndex);
        case NinSpcCartGame::None: break;
    }
    result.error = {base::Code::UnsupportedVersion,
                    probe.reason.empty() ? "N-SPC cartridge: no reader claims this image"
                                         : probe.reason};
    return result;
}

base::Result<std::vector<std::uint8_t>> buildNinSpcCartSfxSpc(std::span<const std::uint8_t> rom,
                                                              const NinSpcCartProbe& probe,
                                                              int sfxIndex) {
    base::Result<std::vector<std::uint8_t>> result;
    if (sfxIndex < 0) {
        result.error = {base::Code::NoSequence, "N-SPC cartridge: a negative sound-effect index"};
        return result;
    }
    switch (probe.game) {
        case NinSpcCartGame::Smw:
            return buildNinSpcSmwRomSfxSpc(rom, sfxIndex);
        case NinSpcCartGame::Alttp:
            return buildNinSpcAlttpRomSfxSpc(rom, sfxIndex);
        case NinSpcCartGame::Sciv:
        case NinSpcCartGame::Tmnt4:
            return buildNinSpcKonamiRomSfxSpc(rom, probe.konami, sfxIndex);
        case NinSpcCartGame::ActRaiser:
        case NinSpcCartGame::ActRaiser2:
            return buildNinSpcActrRomSfxSpc(rom, probe.profile, sfxIndex);
        case NinSpcCartGame::None: break;
    }
    result.error = {base::Code::UnsupportedVersion,
                    probe.reason.empty() ? "N-SPC cartridge: no reader claims this image"
                                         : probe.reason};
    return result;
}

}  // namespace akseq::codec::snes
