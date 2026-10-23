// Akao Sequencer — FF4 effect .spc export STRAIGHT FROM THE ROM STREAMS.
//
// WHY THIS EXISTS. `exportSnesSpc` writes the CONVERTED MODEL: it re-encodes the effect as FF4 commands
// from our FF7-shaped sequence. That path necessarily loses the commands the FF7 model cannot represent
// verbatim - `$DC VolumeEnvelope` presets (the S-DSP ADSR/GAIN setup), the exact one-shot `$D6` arm, pan
// fades - so the exported file sounds different from the cartridge in an accurate SPC player. The user
// asked for the sound effects "straight from the ROM", which is what this is: copy the effect bank and the
// effect's own command streams into the app's supplied reference snapshot, point the eight track pointers
// at them, and leave every byte the driver will execute untouched.
//
// THE SONG-START LOADER in the base snapshot (located by `ff4_spc_encode.cpp`) reads the eight pointers at
// ARAM $2000 into dp $02..$11 and resets per-track state, exactly as the music path needs; the streams then
// run through the driver's own command handlers. The effect stream bytes are the cartridge's, so `$DC`,
// `$D6`, pan and envelope behaviour are the game's.
//
// WHAT THIS DOES NOT DO: run the game's `$15AD` effect-start routine (which also sets driver flags and the
// EON/NON/PMON shadows). The music-path loader gives the streams the same per-track state the songs use;
// the remaining difference from a real in-game trigger is stated here rather than hidden.
#pragma once

#include <cstdint>
#include <span>
#include <string>
#include <vector>

namespace akseq::codec::snes {

// The ROM addresses this format uses (docs/127 section 4): the 128-entry effect table and the command bank
// the driver copies to ARAM $B300.
inline constexpr std::uint32_t kFf4EffectTableRom = 0x0239CC;
inline constexpr std::uint32_t kFf4EffectBankRom = 0x022258;
inline constexpr std::uint16_t kFf4EffectBankAram = 0xB300;
inline constexpr std::uint32_t kFf4EffectBankBytes = 0x1700;
inline constexpr std::uint16_t kFf4SongHeaderAram = 0x2000;

// The cartridge's own command streams for one effect, already cut at their End bytes. Empty on a bad index
// or a malformed table/stream; `detail` says which.
struct Ff4RawEffect {
  std::vector<std::vector<std::uint8_t>> streams;
  std::string detail;
};

[[nodiscard]] Ff4RawEffect readFf4EffectRawStreams(std::span<const std::uint8_t> rom, int effectIndex);

// Patch an exported `.spc` (produced by `exportSnesSpc`, whose container + song-start loader we reuse) so it
// plays the effect's ROM streams: the bank is copied to ARAM $B300, the streams to a free ARAM region, and
// the header pointers at $2000 set. Returns false with `detail` on a malformed input.
[[nodiscard]] bool patchFf4SpcWithRawEffect(std::vector<std::uint8_t>& spc,
                                           std::span<const std::uint8_t> rom, int effectIndex,
                                           std::string* detail = nullptr);

}  // namespace akseq::codec::snes
