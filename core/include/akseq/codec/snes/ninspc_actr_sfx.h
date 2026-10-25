// Akao Sequencer — the N-SPC ActRaiser / ActRaiser 2 sound-effect reader from the cartridge.
//
// THE USER'S REQUEST (2026-10-25): "make the N-SPC drivers be able to load music and sound effects
// from the roms". This is the Quintet half of the sound-effect work; `ninspc_actr_rom.h` is the
// music half and `ninspc_smw_sfx.h` is Super Mario World's.
//
// THE MEASURED STARTING LINE (2026-10-25): both games have a RESIDENT, verbatim sound-effect
// bank, uploaded by the game's own APU upload script ([length16][dest16][payload] blocks), and the
// streams inside it are the driver's STANDARD music command language:
//
//   * ActRaiser 1 — the bank at ARAM $2400 comes from ROM 0x032C6C (upload block at 0x032C68,
//     length 0x068B), is byte-identical in all 19 fixtures, and its 40-word table has a header word
//     (pointing at the table itself) followed by 39 effect streams: every one walks to $00 with the
//     Standard vcmd widths and sounds 1..96 notes.
//   * ActRaiser 2 — its bank had NOT been located before this round. It is at ARAM $1400, uploaded
//     from ROM 0x0E30F3 (block at 0x0E30EF, length 0x06FE), byte-identical in all 15 fixtures, the
//     same 40-word table shape and the same 39 streams (the two games' effects are reworked
//     counterparts of each other). The driver's own start routine indexes the tables
//     (`mov A,$2400+X` / `mov A,$1400+X`); ids 1..39 are the populated entries, word 0 is the
//     header, and entry ids equal the driver's table indexes.
//
// The driver's `$E0` handler has an explicit SFX branch selected by zero page $34: it does NOT add
// the BGM program base ($11FF on ActRaiser 1) and does NOT apply ActRaiser 2's $0FE0 program
// lookup, so SFX programs index the instrument table directly (measured: every effect names
// programs 0..11, which are the boot script's twelve resident drum slots). The synthetic snapshot
// therefore carries the SFX-path state ($34=$FF, $39=$5F=0, $11FF=0; an identity $0FE0 window on
// ActRaiser 2) and the ordinary decoder resolves the same instrument numbers the driver would.
//
// THE DELIVERY FORM is the same as `ninspc_smw_sfx.h`: a synthetic `.spc` the ordinary N-SPC
// snapshot path opens (`openSpcBytes`), so bank/bridge/playback come free. The image contains the
// driver, the boot blocks (instrument table, DIR page, whole SFX bank), the samples the effects'
// instruments need (rebuilt from the cartridge's BRR record chain + sample-order table), and a
// one-section song whose track 0 is the effect's own stream. No translation step exists because
// the streams ARE the music dialect — measured, not assumed.

#pragma once

#include "akseq/base/error.h"
#include "akseq/codec/snes/ninspc_spc.h"

#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <vector>

namespace akseq::codec::snes {

// One sound effect the cartridge offers. `index` is THIS reader's handle (the driver's own table
// index, never a music song index) and is what `buildNinSpcActrRomSfxSpc` takes back.
struct NinSpcActrRomSfx {
    int index = 0;
    NinSpcProfile profile = NinSpcProfile::Unknown;
    std::uint32_t romOffset = 0;  // the stream's own ROM file offset
    std::size_t length = 0;       // the walked/uploaded byte length
    bool addressIsAram = false;   // false: `romOffset` really is a cartridge offset
};

// Which effects this cartridge offers, for the given profile. Empty is a legitimate answer and the
// caller then shows no effect rows rather than ones that cannot play.
[[nodiscard]] std::vector<NinSpcActrRomSfx> listNinSpcActrRomSoundEffects(
    std::span<const std::uint8_t> rom, NinSpcProfile profile);

// Build the synthetic `.spc` that plays ONE effect through the ordinary N-SPC snapshot path.
// Fails with a named reason when the id is not listed or the effect cannot be assembled/decoded.
[[nodiscard]] base::Result<std::vector<std::uint8_t>> buildNinSpcActrRomSfxSpc(
    std::span<const std::uint8_t> rom, NinSpcProfile profile, int sfxIndex);

}  // namespace akseq::codec::snes
