// Akao Sequencer — ONE N-SPC CARTRIDGE INTERFACE, so every N-SPC game is reached the same way.
//
// THE USER'S REQUEST (2026-10-25): "make the N-SPC drivers be able to load music and sound effects
// from the roms". The family has three profiles and three cartridges — ActRaiser, ActRaiser 2 and
// Super Mario World — and each game's ROM reader is its own file (`ninspc_actr_rom`,
// `ninspc_actr_sfx`, `ninspc_smw_sfx`, `ninspc_rom`). This header is the ONE surface the application
// asks, exactly as `akao_snes_import_driver.h` is for the AKAO SNES family: which game is this
// image, which songs does it hold, which effects, and what snapshot plays one.
//
// WHY A SEPARATE FAÇADE AND NOT A `SnesImportDriver` ROW. An N-SPC import lands with ITS OWN BYTES
// (`SourceDriver::NinSnes`, docs/132 §1) — the sequence is not an AKAO model, and the ordinary
// SNES-import contract (`decodeRomSong` returning an AKAO `Sequence`) cannot carry what the N-SPC
// session needs: the snapshot itself, because the bank builder, the bridge and the output writer
// all read the driver's own ARAM. So an N-SPC ROM row resolves to a synthetic `.spc` that the ONE
// snapshot path opens (`openSpcBytes`), which is the same delivery form the Radical Dreamers and
// Suzuki cartridge readers already use. Everything else — the Song List rows, the two tabs, the
// catalog — is the shape the shell already consumes (`SnesImportSong`).
//
// THE SNAPSHOT PATH IS THE CONTRACT, and it is single-sourced on purpose: a song or an effect
// assembled from a cartridge is decoded, banked, bridged and played by exactly the code a `.spc`
// file's song is. There is no second decoder for the ROM route.

#pragma once

#include "akseq/base/error.h"
#include "akseq/codec/snes/akao_snes_import_driver.h"
#include "akseq/codec/snes/ninspc_actr_rom.h"
#include "akseq/codec/snes/ninspc_alttp_rom.h"
#include "akseq/codec/snes/ninspc_konami_rom.h"
#include "akseq/codec/snes/ninspc_rom.h"
#include "akseq/codec/snes/ninspc_spc.h"

#include <cstdint>
#include <span>
#include <string>
#include <vector>

namespace akseq::codec::snes {

// Which N-SPC cartridge an image is, by content. `None` means no N-SPC reader claims it.
enum class NinSpcCartGame : std::uint8_t {
    None = 0,
    ActRaiser = 1,
    ActRaiser2 = 2,
    Smw = 3,
    Alttp = 4,
    Sciv = 5,
    Tmnt4 = 6,
};

struct NinSpcCartProbe {
    NinSpcCartGame game = NinSpcCartGame::None;
    NinSpcProfile profile = NinSpcProfile::Unknown;
    std::string reason;  // why not, when game is None
    // The game-specific probe, valid only when `game` names that game.
    NinSpcActrRomProbe actr;
    NinSpcRomProbe smw;
    NinSpcAlttpRomProbe alttp;
    NinSpcKonamiRomProbe konami;
};

// Probe a cartridge image for the N-SPC family. Pure; the same bytes always answer the same.
// Order is ActRaiser, ActRaiser 2, Super Mario World — each probe claims the image by the driver's
// own CONTENT (a byte pattern and the measured layout anchors), never by file name or extension.
[[nodiscard]] NinSpcCartProbe probeNinSpcCart(std::span<const std::uint8_t> rom);

// The driver id these rows belong to: "actraiser", "actraiser2", "smw" (the ids the config
// catalogue, the default output target and the Song List use). "" for None.
[[nodiscard]] const char* ninSpcCartDriverId(NinSpcCartGame game) noexcept;

// A human label for the cartridge, for the status bar and an import error. "ActRaiser",
// "ActRaiser 2", "Super Mario World"; "" for None. Untranslated like every format identifier (the
// status line places it in a localised sentence).
[[nodiscard]] const char* ninSpcCartGameName(NinSpcCartGame game) noexcept;

// The MUSIC tab: the stock soundtrack's songs, in the game's own order. `index` is this façade's
// handle (the position, which the song builder takes back); `address` is the playlist's ARAM
// address (the only address that is TRUE for a song that the CPU uploads into ARAM).
[[nodiscard]] std::vector<SnesImportSong> listNinSpcCartSongs(std::span<const std::uint8_t> rom,
                                                             const NinSpcCartProbe& probe);

// The SOUND EFFECTS tab: the driver's own populated effect rows. A game whose effects this build
// cannot read answers empty, and the caller shows its "no sound effects detected" message rather
// than a list that cannot play. Sound effects use the DRIVER's own table index space, never a music
// song index.
[[nodiscard]] std::vector<SnesImportSong> listNinSpcCartSoundEffects(
    std::span<const std::uint8_t> rom, const NinSpcCartProbe& probe);

// The synthetic `.spc` that plays ONE music row through the ordinary N-SPC snapshot path.
[[nodiscard]] base::Result<std::vector<std::uint8_t>> buildNinSpcCartSongSpc(
    std::span<const std::uint8_t> rom, const NinSpcCartProbe& probe, int songIndex);

// The synthetic `.spc` that plays ONE effect row through the same path.
[[nodiscard]] base::Result<std::vector<std::uint8_t>> buildNinSpcCartSfxSpc(
    std::span<const std::uint8_t> rom, const NinSpcCartProbe& probe, int sfxIndex);

}  // namespace akseq::codec::snes
