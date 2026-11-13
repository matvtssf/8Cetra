// Akao Sequencer — the SuzukiSnes (Square's SPC700 driver) `.spc` reader.
//
// The family this file serves is Square's own AKAO-offspring SPC700 engine, the one VGMTrans
// classifies `SuzukiSnes`: Seiken Densetsu 3 (SD3), Super Mario RPG (SMR/SMRPG), and Bahamut
// Lagoon (BL). SD3 and SMRPG are read; Bahamut Lagoon is refused BY NAME this round (no
// `BLSNES/` fixture set exists in this tree — a probe that answered "yes" could never be
// checked, so it answers with the game's name instead).
//
// THE USER'S ARCHITECTURE RULING (docs/132 section 1, applied to this family): an import lands
// with ITS OWN BYTES. `Sequence::driver` is `SourceDriver::SuzukiSnes` and every
// `Event::opcode` is the stream's own status byte — nothing here converts to FF7 opcodes; the
// playback bridge (`suzuki_to_akao.h`) is the only consumer that reinterprets.
//
// Format authority: VGMTrans `formats/SuzukiSnes/` (zlib), cited per claim in docs/134. Every
// detection pattern and structural read in the .cpp was measured against the 79 SD3 fixtures in
// `SD3SNES/` and the 103 SMRPG fixtures in `SMRPGSNES/` on 2026-10-23 before it shipped.

#pragma once

#include "akseq/base/error.h"
#include "akseq/codec/akao/akao_seq.h"

#include <array>
#include <cstdint>
#include <span>
#include <string>
#include <vector>

namespace akseq::codec::snes {

// The games' driver variants. `Bahamut` exists so the probe can NAME what it found; nothing
// decodes it this round (see the refusal in `decodeSuzukiSpc`).
enum class SuzukiVersion : std::uint8_t {
    Unknown = 0,
    Sd3,      // Seiken Densetsu 3 (79/79 corpus)
    Smr,      // Super Mario RPG (103/103 corpus)
    Bahamut,  // Bahamut Lagoon — detected, refused by name (no fixture set)
};

// The registry id the session targets: "sd3" / "smrpg" / "bahamut".
[[nodiscard]] const char* suzukiVersionId(SuzukiVersion version) noexcept;
// Display name for diagnostics.
[[nodiscard]] const char* suzukiVersionName(SuzukiVersion version) noexcept;

// Everything the probe learned about a snapshot's driver. The byte patterns live in the .cpp
// with their VGMTrans citations (`SuzukiSnesScanner.cpp`); this struct is the contract the rest
// of the build reads. Pure: the same ARAM always answers the same.
struct SuzukiProbe {
    bool isSuzuki = false;  // a Suzuki-family song-load pattern matched
    SuzukiVersion version = SuzukiVersion::Unknown;
    std::string reason;  // why not / why refused, whenever the decode must stop

    std::uint16_t seqHeaderAram = 0;   // the sequence header the song-load pattern names ($2000)
    // THE PATTERN HIT the version was detected from. The driver's post-upload song-start section sits at this
    // offset + 9 in BOTH versions (measured 79/79 SD3 and 103/103 SMRPG, 2026-11-15): SD3 entry $0394 for the
    // common $038B hit, SMRPG $03A4 for its $039B hit. Exposed so a re-encoder computes the redirect instead of
    // hard-coding it.
    std::uint16_t songLoadPatternOffset = 0;
    std::uint16_t dirPage = 0;         // DSP $5D << 8, read from the ptnLoadDIR operand
    std::uint16_t srcnTable = 0;       // program -> SRCN byte
    std::uint16_t volumeTable = 0;     // SRCN -> volume byte (stride 2, byte +0)
    std::uint16_t adsrTable = 0;       // SRCN -> ADSR1/ADSR2 pair (stride 2)
    std::uint16_t tuningTable = 0;     // SRCN -> fine (+0) / coarse (+1) pair (stride 2)
    std::uint16_t vcmdLengthTable = 0; // the BL dispatcher's table; byte[+56] == 4 -> SMR
};

// The status byte's operand width (docs/134 §4) and the 13-entry note-duration ladder. Exposed for the writer, so
// the encoder and the decoder read the SAME law and cannot desync.
[[nodiscard]] int suzukiOperandWidth(std::uint8_t opcode, SuzukiVersion version) noexcept;
[[nodiscard]] std::span<const std::uint8_t> suzukiNoteDurationTable() noexcept;

// Probe a snapshot's ARAM (exactly 0x10000 bytes).
[[nodiscard]] SuzukiProbe probeSuzukiSpc(std::span<const std::uint8_t> aram);

// One drum-kit entry, the header's 5-byte record:
// [noteIndex, baseInstr, unityKey, volume, pan] — pan >= 0x80 means "do not change".
// An EMPTY kit (this corpus's SD3 snapshots: first byte $FF) yields zero entries.
struct SuzukiKitEntry {
    std::uint8_t noteIndex = 0;
    std::uint8_t baseInstr = 0;
    std::uint8_t unityKey = 0;
    std::uint8_t volume = 0;
    std::uint8_t pan = 0;
};

// One decoded snapshot. The sequence is the landed source-byte model; the maps answer "what
// does this program number sound" for the bank builder, the bridge and the UI.
struct SuzukiSong {
    akao::Sequence sequence;  // driver = SourceDriver::SuzukiSnes; opcodes = source bytes

    SuzukiVersion version = SuzukiVersion::Unknown;
    // The probe's table addresses (SRCN/volume/ADSR/tuning, DIR page): the bank builder reads
    // them from here so decode and bank cannot disagree about where the tables live.
    SuzukiProbe probe;

    // PROGRAM 0..0x7F -> the table facts the snapshot carries (tables indexed by SRCN).
    // `valid` is the per-entry rule (SRCN in range, DIR entry sane, ADSR word != 0, tuning word
    // != $FFFF); an invalid program gets no bank row and a program change to it is tallied.
    struct Instrument {
        std::uint8_t srcn = 0;
        std::uint8_t adsr1 = 0;
        std::uint8_t adsr2 = 0;
        std::uint8_t volume = 0;
        std::uint8_t fine = 0;    // tuning byte +0 (VGMTrans Instr.cpp's order; docs/134 §9)
        std::int8_t coarse = 0;   // tuning byte +1, signed
        bool valid = false;
    };
    std::array<Instrument, 0x80> instruments{};

    std::vector<SuzukiKitEntry> drumKit;

    // THE INFINITE LOOP (D7 point -> END), recorded by the first track that closes one.
    // `loopTick` is the point's tick (the bridge's loopStartTick); `loopEndTick` is the tick of
    // the END that jumped back — the bridge's loopEndTick. 0 = no infinite loop (-1 ticks).
    bool loopsForever = false;
    std::uint32_t loopAddress = 0;  // ARAM address of the D7 point
    std::int32_t loopTick = -1;
    std::int32_t loopEndTick = -1;

    // The source snapshot's own bytes (the export's byte-preservation source).
    std::vector<std::uint8_t> spcBytes;

    // Every approximation, named (the diagnostics channel the other families use).
    std::vector<std::string> diagnostics;
};

struct SuzukiDecodeOptions {
    // The maximum event budget per track before the walker refuses it.
    std::size_t maxTrackEvents = 200000;
};

// Decode the song out of an `.spc` snapshot (the full file bytes, header included). Fails with
// a NAMED reason when the probe refuses (including "Bahamut Lagoon"), the header does not
// parse, or a track runs past ARAM — a desync is the detector, exactly as every other family's
// contract states.
[[nodiscard]] base::Result<SuzukiSong> decodeSuzukiSpc(std::span<const std::uint8_t> spc,
                                                      const SuzukiDecodeOptions& options = {});

}  // namespace akseq::codec::snes
