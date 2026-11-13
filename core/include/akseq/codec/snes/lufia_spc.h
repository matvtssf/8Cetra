// Akao Sequencer -- Neverland SNES (Lufia 1 `SFC` & Lufia II `S2C`) `.spc` reader.
//
// Decodes Lufia & the Fortress of Doom (USA) (`SFC` at ARAM $2800) and Lufia II: Rise of the
// Sinistrals (USA) (`S2C` at ARAM $4400) directly into `SourceDriver::LufiaSnes` with raw
// stream opcodes and canonical event categories (see `docs/179-lufia-snes-audio-drivers.md`).

#pragma once

#include "akseq/base/error.h"
#include "akseq/codec/akao/akao_seq.h"

#include <array>
#include <cstdint>
#include <span>
#include <string>
#include <vector>

namespace akseq::codec::snes {

enum class LufiaVersion : std::uint8_t {
  Unknown = 0,
  Lufia1,  // SFC @ $2800
  Lufia2,  // S2C @ $4400
};

[[nodiscard]] const char* lufiaVersionId(LufiaVersion version) noexcept;
[[nodiscard]] const char* lufiaVersionName(LufiaVersion version) noexcept;

struct LufiaProbe {
  bool isLufia = false;
  LufiaVersion version = LufiaVersion::Unknown;
  std::string reason;

  std::uint16_t seqHeaderAram = 0;   // $2800 (L1) or $4400 (L2)
  std::uint16_t loadSongAram = 0;    // $16C3/$16B1 (L1) or $356E (L2)
  std::uint16_t instrTableAram = 0;  // $6100 (L1) or $08D2 (L2)
  std::uint16_t percTableAram = 0;   // $1F62 (L1) or $3C10 (L2)
  std::uint16_t firPresetTableAram = 0;  // $1F25 (L1) or $3FDD (L2)
  std::uint16_t dirPage = 0;         // DSP $5D << 8
  // "27 Underground Market.spc" is the one corpus snapshot whose WHOLE driver image (code, call targets and
  // every data table) was relocated 0x12 bytes lower in ARAM - its load-song entry is $16B1, its
  // instrument/percussion/FIR tables are at -0x12, while the `SFC` header, the playlists and the driver's
  // absolute RAM variables ($02xx/$03xx) stay put (docs/183 section 7 item 7). The negative value is the
  // delta applied to the driver-table bases.
  std::int16_t driverShift = 0;
};

// Probe 64 KiB ARAM (0x10000 bytes). Optionally pass 128-byte DSP registers to populate `dirPage`.
[[nodiscard]] LufiaProbe probeLufiaSpc(std::span<const std::uint8_t> aram,
                                       std::span<const std::uint8_t> dsp = {});

struct LufiaSong {
  akao::Sequence sequence;  // driver = SourceDriver::LufiaSnes

  LufiaVersion version = LufiaVersion::Unknown;
  LufiaProbe probe;

  std::string songName;
  std::uint8_t initialTimer0 = 0x48;
  std::array<std::uint8_t, 8> trackEntryBytes{};

  struct Instrument {
    std::uint8_t srcn = 0;
    std::uint8_t adsr1 = 0;
    std::uint8_t adsr2 = 0;
    std::uint8_t tuneFrac = 0;
    std::uint8_t tuneInt = 0;
    bool valid = false;
  };
  std::vector<Instrument> instruments;

  struct PercEntry {
    std::uint8_t note = 0;
    std::uint8_t prog = 0;
    std::uint8_t pan = 0x40;
    std::uint16_t pitch = 0x1000;
    bool valid = false;
  };
  std::vector<PercEntry> percussion;

  std::int32_t loopStartTick = -1;
  std::int32_t loopEndTick = -1;
};

[[nodiscard]] base::Result<LufiaSong> decodeLufiaSpc(std::span<const std::uint8_t> spcBytes);

}  // namespace akseq::codec::snes

