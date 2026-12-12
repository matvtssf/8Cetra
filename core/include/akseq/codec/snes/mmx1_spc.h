// Akao Sequencer -- Mega Man X1 (Capcom SNES "V3") `.spc` / ROM reader.
//
// Mega Man X (Rockman X, Capcom, 1993-12) runs the same in-house SPC700 engine VGMTrans
// calls CAPCOMSNES_V3: the note lengths, attribute word, key-offset table, volume/pan
// curves, 13-entry semitone table and $0E-$16 jump semantics are byte-identical to the
// Mega Man X2 driver (docs/237), only shifted a few bytes in the image. The difference is
// WHERE the engine keeps things:
//
//   * BGM upload address $0DAF -> sequence header $0DB0      (MMX2: $0DCF/$0DD0)
//   * instrument table $47AC, 43 six-byte rows              (MMX2: $39C8, 42 rows)
//   * sample directory page $47 (DIR table at $4700)        (MMX2: page $39)
//   * first BRR byte $48AE                                  (MMX2: $3AF4)
//   * songs are blocks in ROM banks $8A-$8B (33 measured)   (MMX2: banks $89-$8B)
//   * the SFX are a RESIDENT bank uploaded with the driver: a big-endian 16-bit table at
//     ARAM $1C02 (164 entries, entry 0 null) whose blocks are
//     `[priority][8 big-endian track pointers]`, unused tracks pointing at $17 bytes.
//
// The cartridge stores the shared bank PACKED at ROM 0x4B652 (DIR, rows, BRR), not at its
// ARAM addresses. `locateMmx1RomBank` recovers that block structurally.
//
// The landed model is the same `Mmx2Song` shape (SourceDriver::CapcomSnes bytes), so the
// existing Capcom bridge (`mmx2ToAkao`), bank builder and S-DSP engine laws apply unchanged.

#pragma once

#include "akseq/base/error.h"
#include "akseq/codec/snes/mmx2_spc.h"

#include <cstdint>
#include <span>
#include <string>
#include <vector>

namespace akseq::codec::snes {

// THE ADDRESSES THE READER DEPENDS ON (measured against the USA Rev 1 cartridge and the
// live driver image; docs/238 §238.2/§238.3).
struct Mmx1Probe {
  bool isMmx1 = false;
  std::string reason;

  std::uint16_t bgmHeaderAram = 0x0DAF;   // the loader's BGM constant (header = +1)
  std::uint16_t seqHeaderAram = 0x0DB0;   // the 8 x u16 BE track pointers
  std::uint16_t instrTableAram = 0x47AC;  // 43 six-byte rows
  std::uint16_t dirPage = 0x47;           // DSP $5D << 8
  std::uint16_t sfxTableAram = 0x1C02;    // the resident SFX pointer table
};

// Probe a 64 KiB ARAM image. The discriminator is the V3 loader's fixed BGM constant
// ($0DAF anchored by the driver's own `MOV $A0,#$AF` / `MOV $A1,#$0D` pair) plus the
// instrument-table constant $47AC; MMX2's $0DCF/$39C8 image does not match.
[[nodiscard]] Mmx1Probe probeMmx1Spc(std::span<const std::uint8_t> aram,
                                     std::span<const std::uint8_t> dsp = {});

// The cartridge's song name for a 16-byte sequence header, from the SPC rip's own titles
// (every one of the 33 scanned blocks matches exactly one snapshot header). nullptr when
// the header is not one of the measured blocks.
[[nodiscard]] const char* mmx1SongNameForHeader(std::span<const std::uint8_t> header) noexcept;

// The landed song is the same model MMX2 uses (the sequence bytes are the driver's).
using Mmx1Song = Mmx2Song;

// Decode a complete .spc snapshot through the probe.
[[nodiscard]] base::Result<Mmx1Song> decodeMmx1Spc(std::span<const std::uint8_t> spcBytes);

// Decode a 64 KiB ARAM image whose song header sits at $0DB0 (the snapshot / synthesised
// route, no probe requirement). `dirPage` is the DSP DIR page (0x47 for MMX1).
[[nodiscard]] base::Result<Mmx1Song> decodeMmx1Aram(std::span<const std::uint8_t> aram,
                                                    std::uint8_t dirPage = 0x47);

// ---------------------------------------------------------------------------
// THE CARTRIDGE ROUTE
// ---------------------------------------------------------------------------

struct Mmx1RomSong {
  std::uint32_t fileOffset = 0;   // offset of the 16-byte header inside the ROM image
  std::uint32_t snesAddress = 0;  // LoROM bank:offset, for the report
  bool loops = false;             // every track ends in a backward goto
};

// Scan banks $8A-$8B for the 33 sequence blocks. A block is valid when all eight track
// pointers are non-zero, non-decreasing, land in the song window, and EVERY track decodes
// to its end or its loop point (the same validity rule the census uses).
[[nodiscard]] base::Result<std::vector<Mmx1RomSong>> scanMmx1RomSongs(
    std::span<const std::uint8_t> romBytes);

// The cartridge's packed shared bank: 43 DIR entries (172 bytes), 43 six-byte instrument
// rows, then the BRR data. Found structurally so a revised image still works.
struct Mmx1RomBank {
  bool found = false;
  std::string why;
  std::uint32_t dirRomOffset = 0;
  std::uint32_t dirEntries = 0;
  std::uint32_t instrRomOffset = 0;
  std::uint32_t brrRomOffset = 0;
  std::uint32_t brrBytes = 0;
};
[[nodiscard]] Mmx1RomBank locateMmx1RomBank(std::span<const std::uint8_t> romBytes);

// A 64 KiB ARAM image carrying the ROM bank at the snapshot geometry (DIR $4700, rows
// $47AC, BRR $48AE).
[[nodiscard]] base::Result<std::vector<std::uint8_t>> mmx1RomBankAramImage(
    std::span<const std::uint8_t> romBytes, const Mmx1RomBank& bank);

// A complete `.spc` image for one cartridge song: the 256-byte header, the song block at
// $0DB0, the packed bank at $4700/$47AC/$48AE, the resident SFX bank at $1C00 (the driver
// image is not needed for the decode, but the image stays a valid SPC container) and the
// measured boot DSP state. `openSpcBytes` then runs the ONE snapshot path.
[[nodiscard]] base::Result<std::vector<std::uint8_t>> buildMmx1RomSongSpc(
    std::span<const std::uint8_t> romBytes, std::uint32_t headerFileOffset);

// The same build with the bank already located (the song-list route opens many rows and
// scans the 1.5 MiB image once, not once per row).
[[nodiscard]] base::Result<std::vector<std::uint8_t>> buildMmx1RomSongSpc(
    std::span<const std::uint8_t> romBytes, std::uint32_t headerFileOffset,
    const Mmx1RomBank& bank);

// ---------------------------------------------------------------------------
// THE RESIDENT SFX BANK
// ---------------------------------------------------------------------------

struct Mmx1RomSfxBlock {
  std::uint32_t aramBase = 0;   // the block's priority byte (its ARAM address)
  std::uint32_t romOffset = 0;  // where that byte lives in the cartridge
  std::uint8_t priority = 0;
};

// Locate the resident SFX bank and its big-endian table. The table is a run of strictly
// increasing 16-bit pointers in [$1C02, $1D50); entry 0 is null and the blocks live
// contiguously after the table.
[[nodiscard]] base::Result<std::vector<Mmx1RomSfxBlock>> locateMmx1RomSfx(
    std::span<const std::uint8_t> romBytes);

// A snapshot for one SFX block: the resident bank at its ARAM addresses, a synthetic
// 8-pointer header at $0DB0 so the ordinary decode reads the effect, and the shared bank.
[[nodiscard]] base::Result<std::vector<std::uint8_t>> buildMmx1RomSfxSpc(
    std::span<const std::uint8_t> romBytes, std::uint32_t aramBase);

// The same build with the bank already located.
[[nodiscard]] base::Result<std::vector<std::uint8_t>> buildMmx1RomSfxSpc(
    std::span<const std::uint8_t> romBytes, std::uint32_t aramBase, const Mmx1RomBank& bank);

// BPM = 78.125 * (tempoField / 256), the same law as MMX2 ($05, PPQN 48).
[[nodiscard]] constexpr double mmx1BpmFor(std::uint16_t tempoField) noexcept {
  return mmx2BpmFor(tempoField);
}

}  // namespace akseq::codec::snes
