// Akao Sequencer — Factor 5 MusyX in Star Wars: Rogue Squadron (N64).
//
// WHAT THIS READS. A raw Rogue Squadron .z64/.n64/.v64 image. The ROM's asset manifest contains
// sound/pool_SND (SoundMacro programs, ADSRs, 128-key maps, layers), sound/sdir_SND + sound/samp_SND
// (MusyX ADPCM samples), sound/proj_SND (SFX table and per-song MIDI setups) and sound/*_SNG
// (the sequence files). The input is turned into the central hub (HubScore + decoded PCM in an N64
// native bank), and a canonical AKAO-shaped model is emitted for the displays and the N64 MML writer.
//
// The format was established from MikeSemicolonD/RogueSquadron64Recomp, used with credit:
// https://github.com/MikeSemicolonD/RogueSquadron64Recomp (GPL-3.0). The executable only reads the
// user's ROM; no game bytes or reference code are embedded here.
//
// HONEST LIMITS. The import resolves each sequencer note through the source group -> program -> keymap/
// layer -> SoundMacro chain, runs the per-tick SoundMacro VM for every resolved voice, and flattens each
// StartSample into a hub note segment with its own instrument variant (sample, pitch, start volume and
// fitted effective envelope). The 28 opcodes used by the retail 330 macros are executed; controller
// records/LFO phases are tracked in VM state but time-varying per-voice lanes are still represented by
// the static vibrato and CC lanes. The manual's unused opcodes remain unsupported and are reported.
// The effect measurements in musyx_info.h are read from the exact macro commands.
#pragma once

#include "akseq/base/error.h"
#include "akseq/codec/n64/musyx_info.h"
#include "akseq/collection/song_catalog.h"
#include "akseq/config/driver.h"

#include <cstdint>
#include <memory>
#include <span>
#include <string>

namespace akseq::driver {
struct ImportedSong;
struct ImportOptions;
}  // namespace akseq::driver

namespace akseq::codec::n64 {

inline constexpr std::string_view kMusyxSourceDriverId = "n64musyx";

struct MusyxRomSummary {
  std::string sourceName = "Star Wars: Rogue Squadron (N64)";
  int songCount = 0;
  int sfxCount = 0;
  int sampleCount = 0;
  int macroCount = 0;
  int groupCount = 0;
};

// Cheap structural detector: N64 cartridge header + a Rogue asset manifest carrying the four MusyX files.
[[nodiscard]] bool looksLikeMusyxRom(std::span<const std::uint8_t> rom) noexcept;

[[nodiscard]] base::Result<MusyxRomSummary> summarizeMusyxRom(std::span<const std::uint8_t> rom);

// The two catalogue tabs. Music rows are the ROM song table's names (the _SNG assets); SFX rows are
// the 128 entries in proj_SND's type-1 section. `sourceIndex` is the row index in that tab.
[[nodiscard]] base::Result<collection::SongCatalog> musyxRomCatalogue(
    std::span<const std::uint8_t> rom);

// Import one music or sound-effect row. `sourceSlotKind` on the options selects the tab and
// `sourceSlot` is its row index. The result is hub-first (`hubProjectionProvided = true`).
[[nodiscard]] base::Result<driver::ImportedSong> importMusyxRom(
    std::span<const std::uint8_t> rom, const driver::ImportOptions& options,
    MusyxEffects* effects = nullptr);

// Decode one MusyX sample (256-byte coefficient book + 0x28-byte frames). Public for the synthetic
// decoder test; `frameCount` is the sdir entry's 24-bit sample count.
[[nodiscard]] std::vector<std::int16_t> decodeMusyxAdpcm(std::span<const std::uint8_t> samp,
                                                         std::uint32_t offset,
                                                         std::uint32_t frameCount);

}  // namespace akseq::codec::n64
