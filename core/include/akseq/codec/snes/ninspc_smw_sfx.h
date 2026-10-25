// Akao Sequencer — the N-SPC Super Mario World sound-effect reader from the cartridge.
//
// THE USER'S REQUEST (2026-10-25): "make the N-SPC drivers be able to load music and sound effects
// from the roms". docs/132 §9.2 recorded SMW's effects as the open half; the round closed it and
// the measured layout supersedes that section's starting line entirely:
//
//   the effects are NOT streams reloaded on demand. The cartridge stores ONE upload block at
//   ROM $70E46 whose image is ARAM $5570-$5FDA — the SFX instrument array (19 records of 9 bytes),
//   both SFX sequence pointer tables and all 94 effect streams, with the MUSIC instrument table at
//   its tail. All 65 SMW `.spc` fixtures carry that image byte-identical at ARAM $5570, so the
//   library is resident during music too; the old "delta $6F268 relative to ARAM $1F00" anchor was
//   a correlation into this same block. The list-tree words at ARAM $1380/$1390/$13A0 pointing at
//   $1Dxx are MUSIC (per-level song-table entries 10-13 — single-track jingles whose streams live
//   in the song upload region), not effect selectors. The .cpp records the table addresses, the
//   derived ROM offsets and the census.
//
// THE ENGINE, documented (SnesLab, `N-SPC Engine/Nintendo/Koji_Kondo/Prototype` and its
// `SFX Sequence Format` subpage; both are cited in the .cpp where their claim is used):
//
//   * the driver plays effects on fixed channels — SFX SEQUENCE SET 1 on channel 5, triggered by
//     CPUIO0 ($2140) ids $01-$7F (42 table entries); SFX SEQUENCE SET 2 on channel 7, triggered by
//     CPUIO3 ($2143) (52 table entries); and two hard-coded, parameterless effects on channel 8
//     (CPUIO1 jump / two-note) that are driver commands rather than table ids and are therefore not
//     rows of the list below;
//   * an effect is a HEADERLESS one-channel command stream: $00 end, $01-$7F note duration
//     (consuming zero, one or two following volume bytes below $80), $80-$C5 note, $C6-$CF
//     retrigger, $D0-$D9 percussion, $DA instrument (with the SET 2-only noise form
//     `$DA %1??xxxxx yy`), $DD note+pitch slide (4 operands), $EB pitch envelope (3 operands),
//     $FF restart (SET 1) / jump back one byte (SET 2);
//   * the instruments an effect names are NOT the music instrument table: an SFX instrument is a
//     record of direct S-DSP writes (VOLL, VOLR, PITCH, SRCN, ADSR1, ADSR2, GAIN) plus a pitch base.
//
// THE DELIVERY FORM is the one every other cartridge SFX reader in this build already uses
// (`buildRdSfxSpcFromRom`, `buildSnescartSfxSpcFromRom`): build the ARAM image the driver would run
// for the effect, hand it to `openSpcBytes`, and the ordinary N-SPC decode/bank/bridge/playback
// path does the rest. The synthetic song written into that image is what makes the existing decoder
// see a one-track song: the effect's stream TRANSLATED into the Earlier music dialect (its note and
// percussion commands are already the same bytes; retrigger/duration-volume/slide are rewritten into
// the music vcmd form), with the effect's SFX instruments converted into the music instrument
// table's own 5-byte slot layout and the DRIVER's own tables and sample bank left untouched.
// Every approximation (and its count) is named in the .cpp; there is no silent wrong mapping.

#pragma once

#include "akseq/base/error.h"

#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

namespace akseq::codec::snes {

// One sound effect the cartridge offers. `index` is THIS reader's handle (set * 256 + id, so the
// two sequence sets never collide) and is what `buildNinSpcSmwRomSfxSpc` takes back.
struct NinSpcSmwRomSfx {
    int index = 0;
    // The driver's own model: which CPUIO port plays it, so the row can say where it came from.
    int setId = 0;  // 1 = SFX Sequence Set 1 ($2140, channel 5), 2 = Set 2 ($2143, channel 7)
    int sfxId = 0;  // the id the game writes to that port
    std::uint32_t romOffset = 0;  // the stream's own ROM file offset (the truth for this cartridge)
    std::size_t length = 0;       // the walked stream length in bytes
    bool addressIsAram = false;   // false: `romOffset` really is a cartridge offset
};

// Which effects this cartridge offers. Empty is a legitimate answer (an image whose SFX tables are
// not found) and the caller then shows no effect rows rather than ones that cannot play.
[[nodiscard]] std::vector<NinSpcSmwRomSfx> listNinSpcSmwRomSoundEffects(
    std::span<const std::uint8_t> rom);

// Build the synthetic `.spc` that plays ONE effect through the ordinary N-SPC snapshot path.
// Fails with a named reason when the id is not listed or the stream cannot be translated/walked.
[[nodiscard]] base::Result<std::vector<std::uint8_t>> buildNinSpcSmwRomSfxSpc(
    std::span<const std::uint8_t> rom, int sfxIndex);

}  // namespace akseq::codec::snes
