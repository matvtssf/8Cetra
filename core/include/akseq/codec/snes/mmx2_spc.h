// Akao Sequencer -- Mega Man X2 (Capcom SNES "V3") `.spc` / ROM reader.
//
// Decodes Mega Man X2 (Rockman X2, Capcom, 1994-12) into `SourceDriver::CapcomSnes` with raw
// stream opcodes and canonical event categories (see `docs/237-mmx2-capcom-snes-driver.md`).
//
// THE FORMAT (docs/237 §237.2-237.4, all measured against the 32-dump corpus in `MMX2SNES/`):
//   * ARAM `$0DD0`: sequence header = 8 x u16 BE track pointers (0 = absent);
//   * notes `$20-$FF`: keyIndex = b&$1F (0 = rest), length = 192 >> (7 - (b>>5)), dotted
//     `+len/2` (consumed per note), triplet `x2/3` (persists), key = (keyIndex-1) + octave*12
//     + (octaveUp ? 24 : 0); velocity is FIXED (the driver has no velocity events);
//   * commands `$00-$1F` with the operand widths VGMTrans's CapcomSnes reader uses for the
//     Mega Man X family; the whole 32-song corpus decodes with zero unknown events, and the
//     volume/pan curves and the 13-entry semitone pitch table (`$0D85`, C = `$10BE`) are
//     byte-verbatim in the driver image, which is the transplant receipt;
//   * THE DRIVER FOLLOWS ITS JUMPS, and so does the reader (docs/237 §237.5, the 2026-12-09
//     rewrite): repeat-until `$0E-$11` arms a per-slot counter on the first hit and jumps
//     while it is non-zero, repeat-break `$12-$15` exits on counter==1 applying its
//     attribute operand, and `$16` goto is unconditional. A jump back to already-decoded
//     bytes is THE SONG LOOP POINT (all repeats inside the song are unfolded; the outer
//     loop is not). The attribute word is ONE byte (octave field, `$08` octave-up, `$10`
//     dotted, `$20` triplet, `$40` slur, `$80` previous-slurred); `$04` writes
//     `(attrs & $97) | operand`. Two repeat-untils sharing a slot can re-arm each other
//     forever ("15 Dust Devil" t5, "21 Base of Operations" t2): the reader detects a
//     repeated (PC, counters, attrs) state, truncates there and reports it;
//   * instrument table at ARAM `$39C8`: 6-byte rows `srcn ADSR1 ADSR2 GAIN pitchHi pitchLo`;
//     S-DSP sample directory page `$39`.
//
// The landed model's note events carry `raw = { durationRate, slurred, continuation }`
// (the gate law's three inputs: gate = len * durationRate >> 8, slurred and
// continuation notes take the full length) so the playback bridge can convert without
// re-walking state. Transpose/octave/tuning are BAKED into each note's key at decode
// time; their source events stay in the model for fidelity and the bridge skips them
// (the Player reads the absolute key).

#pragma once

#include "akseq/base/error.h"
#include "akseq/codec/akao/akao_seq.h"

#include <cstdint>
#include <span>
#include <string>
#include <vector>

namespace akseq::codec::snes {

// THE ROM/ARAM GEOMETRY THE READER DEPENDS ON (docs/237 §237.2/237.3). All measured on the
// corpus; `probeMmx2Spc` re-derives the anchor addresses from the driver's own bytes so a
// relocated image is still recognised.
struct Mmx2Probe {
  bool isMmx2 = false;
  std::string reason;

  std::uint16_t bgmHeaderAram = 0x0DCF;   // the BGM-address constant minus one (loader $05A6)
  std::uint16_t seqHeaderAram = 0x0DD0;   // the 8 x u16 BE track pointers
  std::uint16_t instrTableAram = 0x39C8;  // 6-byte rows
  std::uint16_t dirPage = 0x39;           // DSP $5D << 8
};

// Probe 64 KiB ARAM (0x10000 bytes). Optionally pass 128-byte DSP registers to populate
// `dirPage` from $5D when the driver image carries it.
[[nodiscard]] Mmx2Probe probeMmx2Spc(std::span<const std::uint8_t> aram,
                                     std::span<const std::uint8_t> dsp = {});

struct Mmx2Song {
  akao::Sequence sequence;  // driver = SourceDriver::CapcomSnes

  Mmx2Probe probe;
  std::string songName;

  struct Instrument {
    std::uint8_t srcn = 0;
    std::uint8_t adsr1 = 0;
    std::uint8_t adsr2 = 0;
    std::uint8_t gain = 0;
    std::uint16_t pitch = 0x0400;  // the DSP pitch register at table C (docs/237 §237.6)
    bool valid = false;
  };
  std::vector<Instrument> instruments;

  std::int32_t loopStartTick = -1;  // tick of the backward goto's destination
  std::int32_t loopEndTick = -1;    // tick of the backward goto itself
  // THE PER-TRACK LOOP FACTS. The Capcom V3 driver keeps one PC per voice, so each track
  // takes its OWN `$16` back-edge: tracks can loop from different ticks and even have
  // different intro lengths (measured: "09 Panzer des Drachens" track 3 closes at 4608
  // while the rest close at 3840). `loopStartTick`/`loopEndTick` above are the first
  // looping track (the song-level summary the hub shows); these two carry every track so
  // the playback bridge can put each track's 0xC8/0xC9 at its own ticks. Parallel to
  // `sequence.tracks`; -1 for a track that never loops (END or a bounded track).
  std::vector<std::int32_t> trackLoopStartTick;
  std::vector<std::int32_t> trackLoopEndTick;
  double headBpm = 156.25;          // 78.125 * (tempo/256) of the first $05, else the default
  std::uint8_t headTempoFieldHi = 0x02;  // the raw tempo field, for the report
  std::uint8_t headTempoFieldLo = 0x00;

  // Diagnostics: which facts did not project (echo presets, portamento, SFX rows...).
  std::vector<std::string> report;
};

// Decode a complete .spc snapshot (66,048+ bytes; the ARAM image is the container).
[[nodiscard]] base::Result<Mmx2Song> decodeMmx2Spc(std::span<const std::uint8_t> spcBytes);

// ---------------------------------------------------------------------------
// THE CARTRIDGE ROUTE (docs/237 §237.8)
// ---------------------------------------------------------------------------

// One browsable row of the cartridge's song region (banks $89-$8B).
struct Mmx2RomSong {
  std::uint32_t fileOffset = 0;    // offset of the 16-byte header inside the ROM image
  std::uint32_t snesAddress = 0;   // LoROM SNES address (bank:offset), for the report
  bool loops = false;
};

// Scan banks $89-$8B for valid V3 sequence blocks. A block is valid when all eight track
// pointers land inside a window that decodes (every present track reaches end or its loop
// point) — the same validity rule the census's ROM scan uses.
[[nodiscard]] base::Result<std::vector<Mmx2RomSong>> scanMmx2RomSongs(
    std::span<const std::uint8_t> romBytes);

// Decode one ROM song: maps the sequence block into ARAM at $0DC0 and decodes it there.
// The BANK is NOT part of a song: the cartridge's shared instrument table / DIR / BRR rows
// live at their own ROM offsets and `decodeMmx2RomSong` carries them via `instruments` with
// ROM-backed `sampleFileOffsets` for the bank builder.
struct Mmx2RomSongData {
  Mmx2Song song;
  // Per-instrument DIR facts read from the ROM's directory region: file offset of the BRR
  // row start and loop address (0 = none). Empty for the .spc route (the snapshot carries
  // its own ARAM).
  std::vector<std::uint32_t> sampleFileOffsets;
  std::vector<std::uint32_t> sampleRomLoops;
};
[[nodiscard]] base::Result<Mmx2RomSongData> decodeMmx2RomSong(
    std::span<const std::uint8_t> romBytes, std::uint32_t headerFileOffset);

// ---------------------------------------------------------------------------
// THE ROM'S SHARED SAMPLE BANK (docs/237 §237.8)
// ---------------------------------------------------------------------------
//
// The cartridge stores the bank as a packed block (DIR entries, the 42 x 6 instrument
// rows, then the BRR data), NOT at its ARAM addresses: in the MMX2 USA image the DIR
// window sits at ROM 0x4A7C7, the table at 0x4A873 and the first BRR byte (ARAM $3AF4) at
// 0x4A97F. The finder locates that block STRUCTURALLY (42 valid rows, the 43 DIR entries
// immediately before them, the BRR data immediately after) so a revised image works without
// a hard-coded offset.
struct Mmx2RomBank {
  bool found = false;
  std::string why;
  std::uint32_t dirRomOffset = 0;    // the DIR entry bytes (43 x 4 in this image)
  std::uint32_t dirEntries = 0;
  std::uint32_t instrRomOffset = 0;  // 42 x 6 instrument rows
  std::uint32_t brrRomOffset = 0;    // the first BRR byte, whose ARAM address is $3AF4
  std::uint32_t brrBytes = 0;
};
[[nodiscard]] Mmx2RomBank locateMmx2RomBank(std::span<const std::uint8_t> romBytes);

// Build a 64 KiB ARAM-shaped image carrying the ROM's shared bank at the .spc geometry
// (DIR $3900, rows $39C8, BRR $3AF4), so the ONE bank builder reads a ROM song's bank.
[[nodiscard]] base::Result<std::vector<std::uint8_t>> mmx2RomBankAramImage(
    std::span<const std::uint8_t> romBytes, const Mmx2RomBank& bank);

// THE SYNTHESISED SNAPSHOT (the FF5/N-SPC ROM routes' shape): a complete `.spc` image for one
// cartridge song — the 256-byte header, the probe anchors the driver-image scan needs, the
// song's upload block at $0DC0, and the ROM's located bank at the .spc geometry. It opens
// through the ordinary `openSpcBytes` path, so the decode, bank, bridge and playback are the
// same code an SPC snapshot runs (docs/237 §237.8).
[[nodiscard]] base::Result<std::vector<std::uint8_t>> buildMmx2RomSongSpc(
    std::span<const std::uint8_t> romBytes, std::uint32_t headerFileOffset);

// ---------------------------------------------------------------------------
// THE SFX CLUSTER (docs/237 §237.8)
// ---------------------------------------------------------------------------
//
// `$89:$8C34` holds the game's one-shot table: N increasing 16-bit pointers into the driver's
// shared blob, each block being the same 8-pointer header as a song but with LITTLE-ENDIAN
// pointers — tracks 1-7 are single `$17` (END) bytes and track 0 is the stream that carries the
// effect's own program/notes. Measured: 27 blocks over $1972-$1FD9, track 0 at $1910-$1F50.
struct Mmx2RomSfxBlock {
  std::uint32_t aramBase = 0;   // the block's own ARAM address (its header's location)
  std::uint32_t romOffset = 0;  // where that byte lives in the cartridge
};
[[nodiscard]] base::Result<std::vector<Mmx2RomSfxBlock>> locateMmx2RomSfx(
    std::span<const std::uint8_t> romBytes);

// A snapshot for one SFX block: the shared blob at its ARAM addresses, a synthetic 8-pointer
// header at $0DD0 (big-endian, pointing at the block's own track addresses) so the ORDINARY
// decode reads the effect, plus the anchors, the shared bank and the measured DSP state.
[[nodiscard]] base::Result<std::vector<std::uint8_t>> buildMmx2RomSfxSpc(
    std::span<const std::uint8_t> romBytes, std::uint32_t aramBase);

// LAW: BPM = 78.125 * (tempo/256) — T0 ticks at 8000 Hz / (32768/tempo), PPQN 48
// (docs/237 §237.6, verified against the boot write of T0 target $40 at tempo $0200).
[[nodiscard]] constexpr double mmx2BpmFor(std::uint16_t tempoField) noexcept {
  if (tempoField == 0) return 0.0;
  return 78.125 * (static_cast<double>(tempoField) / 256.0);
}

// THE 13-ENTRY SEMITONE PITCH TABLE at driver `$0D85` (docs/237 §237.6, byte-verbatim):
// ratios are per-semitone (each step = 2^(1/12)), `$10BE` is the table's C.
inline constexpr std::uint16_t kMmx2SemitonePitchTable[13] = {
    0x085F, 0x08DE, 0x0965, 0x09F4, 0x0A8C, 0x0B2C, 0x0BD6,
    0x0C8B, 0x0D4A, 0x0E14, 0x0EEA, 0x0FCD, 0x10BE};

[[nodiscard]] inline constexpr std::uint16_t mmx2SemitonePitch(std::size_t index) noexcept {
  return kMmx2SemitonePitchTable[index < 13 ? index : 12];
}

}  // namespace akseq::codec::snes
