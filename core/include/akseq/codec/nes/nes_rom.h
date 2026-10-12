// Reading an iNES ROM: which Final Fantasy is it, and what does one of its songs look like?
//
// This is the piece the open dialogue needs. The registry (`nes_drivers.h`) says WHERE each game's
// tables are; this says which game an actual file is, and then decodes a song out of it end to end:
// bank -> that game's decoder -> the document model (`nes_hub.h`) -> the AKAO sequence the existing
// player reads (`nes_to_akao.h`).
//
// IDENTIFICATION IS BY TABLE SIGNATURE, NOT BY FILE NAME OR HEADER TEXT. iNES headers carry an
// optional title that most commercial dumps leave blank, and a user may have renamed the file to
// anything. What cannot be renamed is the driver: FF1's pointer table (the Prelude's own five words)
// plus its envelope patterns, FF2's duration table plus its header pointer table, FF3's frequency
// and noise tables. Each is a fixed byte string at a fixed address inside its bank, which is what
// `scratch/nes/validate_ff*_nsf.py` already proves against real images.

#pragma once

#include "akseq/codec/nes/nes_hub.h"
#include "akseq/codec/nes/nes_to_akao.h"

#include <array>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace akseq::codec::nes {

// The iNES container's own facts (not the music's).
struct INesHeader {
  bool valid = false;
  int prgBanks16k = 0;
  int chrBanks8k = 0;
  int mapper = 0;
  bool hasTrainer = false;
  std::string detail;
};

[[nodiscard]] INesHeader parseINesHeader(std::span<const std::uint8_t> rom) noexcept;

// Which game the image is, or "unknown".
enum class NesGame : std::uint8_t { Unknown = 0, Ff1 = 1, Ff2 = 2, Ff3 = 3 };

[[nodiscard]] const char* nesGameId(NesGame game) noexcept;  // "ff1"/"ff2"/"ff3"/"unknown"

// What was found in an image, with the evidence rather than just a verdict.
struct NesRomProbe {
  INesHeader header;
  NesGame game = NesGame::Unknown;
  std::string detail;
  // How many songs the game's own table holds (24 for FF1, 31 for FF2, 65 for FF3), or 0 when the
  // image is not one of the three.
  int songCount = 0;
  // The file offset of the bank the engine's tables were found in.
  std::uint32_t engineBankFileOffset = 0;
};

[[nodiscard]] NesRomProbe probeNesRom(std::span<const std::uint8_t> rom);

// One song decoded out of a ROM, all the way to the AKAO sequence.
struct NesRomSong {
  bool ok = false;
  NesGame game = NesGame::Unknown;
  int songNumber = 0;
  std::string error;
  std::string detail;
  // The sequence the player/editor can open. `driver` is Akao: this is already the target form.
  akseq::codec::akao::Sequence sequence;
  // THE ADSR THE SOURCE'S OWN ENVELOPES IMPLY, per bank voice, when the source has one. FF3's noise
  // channel is shaped by the driver's stepped ASR envelope (`hubTally`/the hub's own report says which),
  // and the user's instruction is that this fadeout belongs in the ARTICULATION rather than in a run of
  // sequence `Volume` events. Empty entries mean "no envelope of its own": the bank keeps the neutral
  // full-sustain default and the sequence's volume events do the shaping, as before. Indexed by
  // `NesVoiceIndex` (nes_bank.h).
  std::array<std::optional<std::array<std::uint8_t, 8>>, 8> voiceAdsrFields{};
  // The RMS level error of each fitted envelope against the driver's own curve (0..1), so a caller can
  // report the fit instead of claiming it. -1 where nothing was fitted.
  std::array<double, 8> voiceAdsrMiss = {-1, -1, -1, -1, -1, -1, -1, -1};
  // The tallies from the two stages, so a UI can say what the import cost.
  NesImportTally hubTally;
  NesTargetTally targetTally;
};

// Decode song `songNumber` (0-based, the engine's own numbering) from `rom`. A song whose channels
// live in more than one bank (FF3 spreads them over five) is read from the bank that holds its
// header, which is where its streams are: the header's own words are bank-relative.
//
// `options` IS HOW AN IMPORT BECOMES A MAPPED IMPORT. It carries the target driver's own capabilities and —
// the part the mapper needs — `NesTargetOptions::programMap`, the NES program -> output driver program table
// built from `nes_mapping.h`. The default is empty, so every existing caller keeps the replace behaviour
// exactly: the sequence is emitted against the NES bank's own numbers.
[[nodiscard]] NesRomSong decodeNesRomSong(std::span<const std::uint8_t> rom, int songNumber,
                                          const NesTargetOptions& options = NesTargetOptions{});

}  // namespace akseq::codec::nes
