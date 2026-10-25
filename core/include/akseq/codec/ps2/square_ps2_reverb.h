// THE SONG'S SPU2 REVERB ROOM, MEASURED PER MUSIC ID.
//
// The FFX driver does not use one fixed reverb: at startup it selects one of the standard PSX presets
// (libsd.irx's table) and writes its scaled area window into both SPU2 cores. The selection is in the
// driver, not in the BGM or WD data (measured: no header byte separates the two groups, and no plain
// music-id->preset table exists in ffxpatch.irx/ffx.irx), so this table is the CORPUS LAW extracted
// from the oracle: a 4-second trace of every one of the 92 fixtures, reading the coefficient registers
// the driver leaves behind (scratch/ps2/zan/song_rooms.py reproduces it).
//
// Result: 68 songs leave the startup Studio Large room (type 3) in place; 23 songs re-write the area
// with the Hall preset (type 4) - the longer room the user heard as "the reverb should be longer (hall
// maybe?)". The remaining one is the smoke fixture. The music id is the BGM header's own u16 at +4,
// which the psf2.ini `ffx.irx NNN` line also carries, so an import knows it without a trace.
//
// A music id outside this table is treated as Studio Large: that is the driver's own power-on
// configuration, and inventing a different room for an unknown song would be guesswork. Songs whose
// driver switches rooms DURING playback (none in the corpus: 102 writes the whole Hall area once, at
// 0.172 s, before the first note) would need a sequence-level remap; no fixture does, so this is [U].

#ifndef AKSEQ_CODEC_PS2_SQUARE_PS2_REVERB_H
#define AKSEQ_CODEC_PS2_SQUARE_PS2_REVERB_H

#include <array>
#include <cstdint>

namespace akseq::codec::ps2 {

// The two presets the 92-song corpus selects, as indexes into chip::spu::kReverbPresets (the standard
// PSX order: 0 Room, 1 Studio Small, 2 Studio Medium, 3 Studio Large, 4 Hall, 5 Space Echo, 6 Half Echo).
inline constexpr int kFfxRoomStudioLarge = 3;
inline constexpr int kFfxRoomHall = 4;

// The measured music ids that run the Hall room. Sorted; 24 entries, of which 23 are songs (the other
// is the `music 900` smoke fixture's id if it is ever traced - the corpus proper has 23).
inline constexpr std::array<std::uint16_t, 24> kFfxHallMusicIds = {
    10,  11,  15,  17,  21,  32,  33,  41,  45,  53,  126, 129,
    130, 133, 135, 137, 140, 144, 145, 146, 148, 163, 167, 168,
};

// The SPU2 reverb preset (chip::spu::kReverbPresets index) the FFX driver configures for a song.
[[nodiscard]] inline int ffxReverbPresetForMusicId(std::uint16_t musicId) noexcept {
  for (const std::uint16_t hall : kFfxHallMusicIds) {
    if (hall == musicId) return kFfxRoomHall;
  }
  return kFfxRoomStudioLarge;
}

}  // namespace akseq::codec::ps2

#endif  // AKSEQ_CODEC_PS2_SQUARE_PS2_REVERB_H
