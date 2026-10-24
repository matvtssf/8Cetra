// Akao Sequencer - Radical Dreamers (SNES, 1996) read FROM THE CARTRIDGE, with no header to read.
//
// =============================================================================================
// THE IMAGE HAS NO SNES HEADER, SO IDENTITY IS THE DRIVER AND THE SONG TABLE, SEARCHED FOR
// =============================================================================================
//
// `RDSNES/BS Radical Dreamers - Le Tresor Interdit (Japan) [T-En by Demiforce v1.4] [n].sfc` is a
// headerless 2 MiB image: the standard SNES title area at $7FC0 is 65C816 code, so nothing in this file
// reads a header, a title or a filename to decide what the image is. It is identified structurally:
//
//   * the 60-byte BSGAME command-length table (ARAM $1864 == driver+0x1664, taken from every snapshot)
//     occurs EXACTLY ONCE in the image -> that is the driver's ROM base;
//   * the driver's own note ladder (driver+0x1E3B) and pitch table (driver+0x1DF5) are then verified at
//     the base the table gave, so a coincidental 60-byte match cannot pass;
//   * the 24 x 3-byte game song table occurs EXACTLY ONCE -> its address is the song table;
//   * all 24 table entries must resolve to length-prefixed V4 records whose length word, header, eight
//     track pointers and region arithmetic all agree.
//
// A non-RD image is refused BY NAME: `RdRomProbe::reason` says which of those tests failed.
//
// =============================================================================================
// THE STRUCTURE, every number measured (see `rd_rom_songs_generated.h` for the provenance)
// =============================================================================================
//
//   DRIVER   ROM 0x0D0BFC == ARAM $0200, 0x1FC0 bytes (ARAM $0200-$21C0). One ROM->ARAM delta.
//   SONG     ROM bank $CF (file offset 0x0F0000). One song is a RECORD:
//                u16 length (= 0x24 + span)
//                0x24-byte header: u16 romBase, u16 endAddr, 8 x u16 track pointers, 16 unknown bytes
//                span bytes of track region
//            and the game copies the WHOLE record to ARAM $2400, so the header lands at $2400 and the
//            track region at $2424. Header pointers are offsets inside bank $CF, i.e. the region's file
//            offset is 0x0F0000 + romBase.
//   GAME ID  [C] the game selects a song by `id * 3` into the 24-entry table at ROM 0x0D4208 and streams
//            the record to ARAM $2400 through APU command 3 (consumer disassembled at ROM 0x0D04D7).
//   SFX      the resident SFX bank is ROM 0x0D348D (length word 0x0C00 at 0x0D348B) loaded to ARAM
//            $3300: a 112-slot u16 pointer table at ARAM $3304 (0 = absent) and AKAO command streams
//            from $3700. 109 slots are populated on this image; every stream walks to an End opcode.
//
// =============================================================================================
// WHAT THIS MODULE DOES NOT CLAIM
// =============================================================================================
//
//   * NO TITLES COME FROM THE CARTRIDGE. The ROM has no song-name table [M]; the 24 titles are the
//     fixture naming convention (the soundtrack order the `RDSNES/` rips are named in) and each song's
//     generated row records that provenance plus the rip's ID666 text.
//   * THE AMBIENCE FIXTURES ARE MUSIC, NOT EFFECTS. All 24 - the 16 music tracks and the 8 "ambience"
//     loops - are records in the same bank, with the same header, track pointers and copy to $2400, so
//     they belong in the music list. This was an open question and this is the evidence that closed it.
//   * THE PER-SONG SAMPLE PACKETS ARE NOT RECONSTRUCTED. The seven RESIDENT BRR samples are in the ROM
//     (ARAM $3F00) and are carried by the synthesised image, so its bank covers S-DSP DIR slots 0-6; the
//     per-song packets the game uploads and the DIR entries it builds for them in WRAM from the tables at
//     ROM 0x0D408E / 0x0D4250 are [U] and are NOT claimed. `buildRdSpcFromRom` reports this explicitly.
//   * THE EFFECT-ID NUMBERING is the driver's own table order. The game's id -> effect mapping through
//     the APU port protocol is NOT traced [U], so rows are titled positionally (`Sound Effect NN`).
#pragma once

#include "akseq/base/error.h"
#include "akseq/codec/akao/akao_seq.h"
#include "akseq/codec/snes/akao_snes_import_driver.h"
#include "akseq/codec/snes/rd_rom_songs_generated.h"

#include <array>
#include <cstdint>
#include <span>
#include <string>
#include <vector>

namespace akseq::codec::snes {

// WHAT THE PROBE FOUND, as facts rather than a bool: "not a V4 image at all" and "a V4 image whose driver
// moved" are different problems, and a caller that only gets a bool cannot tell them apart.
struct RdRomProbe {
  bool isRdRom = false;
  // ROM file offset of the driver image whose first byte becomes ARAM $0200. 0 when not located.
  std::uint32_t driverRomBase = 0;
  // ROM file offset of the 24 x 3-byte song table. 0 when not located.
  std::uint32_t songTableRom = 0;
  // ROM file offset of the first record's length word (the records are one contiguous block).
  std::uint32_t songsBlockRom = 0;
  std::size_t songCount = 0;
  // THE CARTRIDGE'S INTERNAL TITLE, kept as a FACT ABOUT THIS IMAGE and never as the probe's test. It is
  // the Demiforce patch's title ("RADICAL DREAMERS 1.4"), which is exactly why detection must not use it.
  std::string title;
  std::string reason;
};

// Can this build read the music in this image? Never throws; a foreign image comes back with
// `isRdRom == false` and a reason naming the test that failed.
[[nodiscard]] RdRomProbe probeRdRom(std::span<const std::uint8_t> rom);

// ONE SONG, in the order the song list shows it.
struct RdRomSong {
  // The soundtrack order of the `RDSNES/` rips (01..24): this is the LIST order, so the first row is
  // song 01 and the last is song 24. The cartridge names no songs, so this order is the fixture
  // convention (recorded per row in `titleSource`).
  int fixtureNumber = 0;
  // THE GAME'S OWN SONG ID: the index into the 24 x 3-byte table. `buildRdSpcFromRom` takes this back.
  int recordIndex = 0;
  std::string title;
  std::string titleSource;
  // The fixture filename this record was matched to, byte for byte; empty for a hand-built image with no
  // fixture provenance.
  std::string fixtureName;
  // The record's length word (u16 = 0x24 + span), the 0x24-byte header that follows it, and the region.
  std::uint32_t recordRom = 0;
  std::uint32_t headerRom = 0;
  std::uint32_t regionRom = 0;
  std::uint32_t span = 0;
  std::uint16_t romBase = 0;
  std::uint16_t endAddr = 0;
  std::array<std::uint16_t, 8> trackPointers{};
  // False when the IMAGE's own copy of this record is not the record the generated table describes
  // (a modified image) - the row is still listed, with the caveat, rather than hidden.
  bool verified = true;
  std::string caveat;
};

// THE SONGS THIS IMAGE OFFERS, in fixture order (01..24). Empty for an image `probeRdRom` refuses.
[[nodiscard]] std::vector<RdRomSong> rdSongsForImage(std::span<const std::uint8_t> rom);

// The song at `row` (0-based, in the order `rdSongsForImage` returns). False when the row is outside the
// list, so a caller cannot walk off the end of a foreign image's song set.
[[nodiscard]] bool rdRomSongAt(std::span<const std::uint8_t> rom, std::size_t row, RdRomSong* out);

// THE ARAM IMAGE FOR ONE RECORD: 65536 bytes with the driver at $0200, the resident blocks at the
// addresses they occupy in every snapshot, and the record at $2400 / $2424. This is the same assembly
// `buildRdSpcFromRom` writes into its container, exposed so a caller (and the test) can decode it
// through `decodeFf6AramSong` without going through a `.spc`.
[[nodiscard]] base::Result<std::vector<std::uint8_t>> buildRdRomAramImage(
    std::span<const std::uint8_t> rom, int recordIndex, std::string* detail = nullptr);

// A REAL, COMPLETE `.spc` FOR ONE RECORD: 65,920 bytes, signature and all, so the ONE snapshot path
// (`openSpcBytes` -> the AKAO V4 decoder) can open a cartridge song exactly as it opens a dump.
//
// WHAT IS SYNTHESISED RATHER THAN CAPTURED, all from measured deltas:
//   * the driver image, ROM 0x0D0BFC -> ARAM $0200 (a fresh boot's bytes, which is what the cartridge
//     holds; the snapshots' runtime-patched copies are NOT copied);
//   * the record, verbatim, at ARAM $2400 (header) and $2424 (track region);
//   * the resident blocks listed in `kRdRomResidentBlocks`: the SFX bank, the instrument/tuning block,
//     the seven resident BRR samples and the static 15-entry sample-directory prefix;
//   * the S-DSP register file from `kRdRomDspConstants`: the registers that are identical in all 24
//     snapshots, i.e. the driver's boot profile. Everything else (per-voice ADSR/GAIN, KON/ENDX, echo
//     selection) is per-song runtime state and stays zero rather than being claimed as this song's.
//   * PC = 0, this project's provenance marker for a synthesised image (see `buildFf5SpcFromRom`): a
//     real dump always has a non-zero PC, so the byte distinguishes the two inputs.
//
// `detail`, when given, receives the paragraph a caller can show: what was copied, from where, and what
// is explicitly NOT included (the per-song sample packets).
[[nodiscard]] base::Result<std::vector<std::uint8_t>> buildRdSpcFromRom(
    std::span<const std::uint8_t> rom, int recordIndex, std::string* detail = nullptr);

// The decoder-level twin of the route above: the SAME ARAM assembly, decoded to the FF7-shaped model
// with `decodeFf6AramSongToFf7` instead of going through a container. A caller that wants a Sequence
// without materialising a `.spc` uses this; the shell uses `buildRdSpcFromRom` (one path for all inputs).
[[nodiscard]] base::Result<akseq::codec::akao::Sequence> decodeRdRomSongToFf7(
    std::span<const std::uint8_t> rom, int recordIndex);

// =============================================================================================
// THE SOUND-EFFECT BANK (docs/124's second tab, docs/127's method)
// =============================================================================================
//
// RD's effects are NOT songs and have no header: the driver's resident bank at ARAM $3300 holds a
// 112-slot u16 pointer table at $3304 (0 = absent slot) and the AKAO command streams those pointers
// name, from $3700. The bank is in the cartridge at ROM 0x0D348D (0xC00 bytes, length word 0x0C00 at
// 0x0D348B) and is byte-identical in all 24 snapshots, i.e. uploaded at boot [M].
//
// Rows are `SnesImportSong` - the SAME public row type the music list uses - because the second tab shows
// the same columns. `index` is the driver's slot id; `address` is the stream's real ROM file offset and
// `length` the bytes the driver walks. Titles are positional (`Sound Effect NN`) because the cartridge
// names no effects.
[[nodiscard]] std::vector<SnesImportSong> listRdSoundEffects(std::span<const std::uint8_t> rom);

// A REAL `.spc` FOR ONE EFFECT, built the same way as `buildRdSpcFromRom` so the shell keeps ONE path:
// the driver image, the resident blocks, the SFX bank at ARAM $3300, and then a FABRICATED 0x24-byte song
// header at $2400 whose first track pointer resolves to the effect's stream, which is copied to $2424.
// The synthesized header's own window fields are synthetic (base $2424, end $2424 + length): the BSGAME
// decoder resolves a track as `$2424 + (pointer - base)`, so `base = pointer = $2424` is the identity.
//
// `effectRow` is the row's `index` from `listRdSoundEffects` (the driver's slot id), NOT a dense row
// number - slots with no pointer are absent and have no row. `detail`, when given, receives the same kind
// of paragraph `buildRdSpcFromRom` writes, including the fact that the bank carries DIR slots 0-6 only.
[[nodiscard]] base::Result<std::vector<std::uint8_t>> buildRdSfxSpcFromRom(
    std::span<const std::uint8_t> rom, int effectRow, std::string* detail = nullptr);

// Decode one effect to the FF7-shaped sequence the rest of the application consumes: assemble the ARAM
// image, place the effect's stream as a one-track song at $2424 with a synthetic header at $2400, and
// run the SAME BSGAME walk the music route uses. A stream that does not terminate inside the bank is
// refused with a reason rather than truncated silently.
//
// The effect keeps its source program numbers unless the caller supplies a mapping (`replaceSoundbank`
// is turned on when `options.instrumentMapping` is empty, the same rule the FF4/5/6 effect paths use), so
// it is heard on the cartridge's resident samples rather than arranged onto FF7 programs.
[[nodiscard]] base::Result<akseq::codec::akao::Sequence> decodeRdRomSoundEffect(
    std::span<const std::uint8_t> rom, int sfxIndex, const SnesImportOptions& options = {});

}  // namespace akseq::codec::snes
