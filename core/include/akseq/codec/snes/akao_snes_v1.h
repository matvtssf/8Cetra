// Akao Sequencer — SNES AKAO Version 1 (Final Fantasy IV / FF2us) decoder and converter.
//
// Reads native Super Famicom / SNES ROMs (unheadered or headered), parses the song catalog and
// sequence bytecode, and converts to the canonical akseq::codec::akao::Sequence representation
// running under the FF7 driver model.

#pragma once

#include "akseq/base/error.h"
#include "akseq/codec/akao/akao_seq.h"

#include <cstdint>
#include <map>
#include <span>
#include <string>
#include <vector>

namespace akseq::codec::snes {

struct SnesRomInfo {
  bool valid = false;
  std::string title;
  std::uint32_t crc32 = 0;
  std::size_t songCount = 0;
  std::size_t sampleCount = 0;
  bool isHeadered = false;
};

struct SnesSongEntry {
  int index = 0;
  std::string title;
  std::uint32_t romOffset = 0;
  std::size_t length = 0;
  std::vector<int> sampleIds;
};

struct SnesConvertOptions {
  // Instrument mapping: FF4 instrument ID (1..22) -> FF7 program (0..127)
  std::map<int, int> instrumentMapping;
  // Convert GAIN swells / volume envelope ramps to 0xA9 Expression Fades
  bool convertSwellsToExpressionFade = true;
  // PSX SPU Reverb preset: default 7 (Echo / Delay)
  int reverbType = 7;
};

// Probe and validate an SNES ROM image.
[[nodiscard]] SnesRomInfo probeSnesRom(std::span<const std::uint8_t> romBytes);

// List all song routines available in the ROM.
[[nodiscard]] std::vector<SnesSongEntry> listSnesSongs(std::span<const std::uint8_t> romBytes);

// Decode an FF4 SNES song by index and convert to an FF7 AKAO Sequence.
[[nodiscard]] base::Result<akseq::codec::akao::Sequence> decodeSnesSongToFf7(
    std::span<const std::uint8_t> romBytes,
    int songIndex,
    const SnesConvertOptions& options = {});

// Standard display titles for FF4's 70 song indices.
[[nodiscard]] std::string defaultTitleForFf4Song(int songIndex);

}  // namespace akseq::codec::snes
