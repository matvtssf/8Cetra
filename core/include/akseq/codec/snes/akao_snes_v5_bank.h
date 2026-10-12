// Akao Sequencer — FF5 (AKAO SNES V3) instrument / sample BANK index.
//
// WHAT THIS IS, AND WHY IT IS A SEPARATE FILE FROM `akao_snes_v3.h`.
//
// `akao_snes_v3.h` decodes an FF5 SEQUENCE: notes, durations, loops, jumps. It reads the sample
// directory far enough to report a song's own ten slots, and it reads the instrument tables far
// enough to report their contents. What it does NOT do — because it is a sequence decoder — is
// resolve the chain the MAPPING MODAL actually needs:
//
//     a `$EA` program number  ->  the sample slot it selects  ->  the directory entry
//                             ->  the sample's bytes in ARAM  ->  that sample in the ROM
//
// This module answers that chain, and it carries the three corrections this project made to its
// own understanding of FF5's bank. They are stated here because each one was got wrong once.
//
// ---------------------------------------------------------------------------------------------
// CORRECTION 1 — THE PROGRAM NUMBER *IS* THE SAMPLE SLOT. THERE IS NO MAPPING TABLE.
// ---------------------------------------------------------------------------------------------
//
// The question asked was "does program p index slot 32+p, or is the mapping arbitrary?".
// Neither: `program == slot`, exactly, and the "32" is a property of the DATA, not of the mapping.
//
// Established from the driver's own dispatch, read out of the ROM rather than inferred:
//
//   The command dispatcher at ARAM $0588 is
//       $0588  A8 D2     SBC  A,#$D2
//       $058A  1C        ASL  A                    ; A = (cmd - $D2) * 2
//       $058B  FD        MOV  Y,A
//       $058C  F6 2C 18  MOV  A,$182C+Y            ; handler HIGH byte array
//       $058F  2D        PUSH A
//       $0590  F6 2B 18  MOV  A,$182B+Y            ; handler LOW byte array
//       $0593  2D        PUSH A
//       $0594  DD        MOV  A,Y
//       $0595  5C        LSR  A
//       $0596  FD        MOV  Y,A
//       $0597  F6 87 18  MOV  A,$1887+Y            ; per-command OPERAND COUNT
//
//   so the handler table is low bytes at $182B+2i / high bytes at $182C+2i with i = opcode - $D2,
//   and $EA's entry is $08F5. That handler's first four instructions are
//
//       $08F5  D4 5D     MOV  $5D+X,A              ; <-- THIS TRACK'S SAMPLE NUMBER (SRCN)
//       $08F7  1C        ASL  A                    ; A = program * 2
//       $08F8  FD        MOV  Y,A
//       $08F9  F6 00 1A  MOV  A,$1A00+Y            ; tuning word for this program
//
//   `MOV $5D+X,A` stores the operand UNCHANGED into the track's sample number. There is no
//   arithmetic between the operand and the SRCN, so `program == SRCN == directory slot`.
//
// The `$1887` operand-count table this module also exposes says `$EA` takes exactly 1 operand byte,
// which independently confirms the command's shape: it is a program change, not a data block.
//
// WHY THE PROGRAMS *LOOK* OFFSET. Measured over the corpus, the `$EA` operands are almost entirely
// 32..41 — the song's own slots — with a minority of 0..7 (the resident set). That is not
// `32 + p`; it is the game having loaded its per-song instruments into slots 32..41 and the
// sequence naming those slots directly. A song that says `$EA 33` plays slot 33, full stop.
//
// ---------------------------------------------------------------------------------------------
// CORRECTION 2 — THE SECOND DIRECTORY FIELD IS A LOOP ADDRESS, NOT A LENGTH.
// ---------------------------------------------------------------------------------------------
//
// 4-byte entries at ARAM $1B00, `(start, loop)` u16 LE. Measured over 1206 non-empty entries:
// 1106 put the field on a 9-byte BRR block boundary whose byte-0 LOOP flag is set, and 429 samples
// have no END block anywhere at all — for those there is no byte end for the field to name, and a
// 1530-byte pure-loop sample whose field equalled its own start would be ZERO bytes long.
//
// So `loop - start` is NOT a length. `sampleLengthBytes()` walks 9-byte BRR blocks from `start`
// until the block carrying the END flag, which is the only correct source for a length, and
// `loopIsRealLoopPoint()` reports whether the field is a usable loop address or parked at the end.
//
// ---------------------------------------------------------------------------------------------
// CORRECTION 3 — THE ROM SAMPLE IS TRUNCATED, NOT RE-ENCODED. CACHING ONE DECODE IS SAFE.
// ---------------------------------------------------------------------------------------------
//
// Three ROM samples load at DIFFERENT ARAM lengths in different songs:
//     $04BA8A  1242 / 1269 / 2295 bytes
//     $04C7BD  2295 / 3033
//     $04E73F   711 / 1530
// The shorter copy is an EXACT BYTE PREFIX of the longer in all four pairs (4/4, zero
// counterexamples), the copies agree byte-for-byte on their shared prefix across all 30/53/8 uses,
// and the block at each truncation point carries the LOOP flag. So FF5 truncates a prefix of the
// same encoding — it does not resample or re-encode. `Ff5BankSample::prefixOfLongerVariant` records
// this per sample so an importer can cache one decode per ROM address and reuse it.
// An earlier revision of this project's notes claimed the opposite ("breaks naive caching"); that
// was wrong and this module encodes the corrected behaviour.
//
// ---------------------------------------------------------------------------------------------
// ROM OFFSETS. This module uses FILE OFFSETS INTO THE `.sfc`, NOT SNES ADDRESSES.
// ---------------------------------------------------------------------------------------------
//
// `FF5SNES/Final Fantasy V (Japan).sfc` is 2,097,152 bytes with NO copier header, so file offset
// == ROM offset throughout. The cart is HiROM (internal header `FINAL FANTASY 5` at file `0xFFC0`,
// map-mode byte at `0xFFD5` == `$21`); if a SNES address is ever needed the conversion is
// `snes = ((file >> 16) & 0xFF) << 16 | (file & 0xFFFF)`, NOT the LoROM form.

#pragma once

#include "akseq/codec/snes/akao_snes_v1.h"  // SpcFile
#include "akseq/codec/snes/akao_snes_v3.h"  // Ff5Song, Ff5SampleDirectoryEntry

#include <array>
#include <cstddef>
#include <cstdint>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace akseq::codec::snes {

// --- the fixed shape of an FF5 sample directory (docs/44 §6, re-measured) --------------------

inline constexpr std::uint16_t kFf5DirAddress = 0x1B00;  // DSP $5D == $1B in 67/67 snapshots
inline constexpr int kFf5DirEntryBytes = 4;              // (start, loop) u16 LE
inline constexpr int kFf5DirResidentSlots = 8;           // 0..7, identical in every song
inline constexpr int kFf5DirFirstSongSlot = 32;          // 32..41, the song's own ten
inline constexpr int kFf5DirLastSongSlot = 41;
inline constexpr int kFf5DirLiveEntries = 42;            // 0..41; 42+ is uninitialised memory
inline constexpr int kFf5SongSampleCount = 10;           // exactly ten, in every song measured

// The instrument tables the `$EA` handler indexes with `program * 2`.
inline constexpr std::uint16_t kFf5TuningTableAddress = 0x1A00;
inline constexpr std::uint16_t kFf5AdsrTableAddress = 0x1A80;
// Each table is 128 bytes: 64 two-byte entries. Only some are populated, and WHICH ones are
// populated is itself the evidence for how programs are numbered (see Ff5InstrumentSlot).
inline constexpr int kFf5InstrumentSlotCount = 64;

// The `$EA` operand range that selects a song's own samples. Read from the corpus, not assumed:
// 714 of 775 observed operands fall here.
inline constexpr int kFf5FirstSongProgram = 32;
inline constexpr int kFf5LastSongProgram = 41;

// The dispatch tables, at the addresses the dispatcher's own code names ($0588 above).
inline constexpr std::uint16_t kFf5HandlerLowTableAddress = 0x182B;
inline constexpr std::uint16_t kFf5HandlerHighTableAddress = 0x182C;
inline constexpr std::uint16_t kFf5CommandCountTableAddress = 0x1887;
inline constexpr std::uint8_t kFf5InfoCommand = 0xEA;  // program change

// --- the program -> sample resolution -------------------------------------------------------

// How a `$EA` operand reaches a sample. The `kind` is the whole answer to "is there a mapping
// table?": there is none, and the enum says which range the operand fell in.
enum class Ff5ProgramKind : std::uint8_t {
  SongSample,   // 32..41 — the song's own slot; the normal case
  Resident,     // 0..7  — a resident sample; legal, seen in the corpus
  EmptySlot,    // 8..31 — the slot is $FFFF/$0000: the sequence named a slot that loaded nothing
  OutOfRange,   // anything else, including > 41 where the directory is not a table any more
};

[[nodiscard]] const char* ff5ProgramKindName(Ff5ProgramKind kind) noexcept;

// One `$EA` operand resolved through the directory. `slot == program` ALWAYS — that equality is the
// finding, so it is exposed as a field rather than left implicit in the code.
struct Ff5ProgramSample {
  std::uint8_t program = 0;
  int slot = -1;                       // == program when the operand is in range at all
  Ff5ProgramKind kind = Ff5ProgramKind::OutOfRange;
  bool slotLoaded = false;             // the directory entry points at a real sample
  std::uint16_t aramStart = 0;
  std::uint16_t loopAddress = 0;
  std::uint32_t lengthBytes = 0;        // END-walk: bytes to the block that ends the LOOP
  // THE LOADED EXTENT, which is a DIFFERENT number. `lengthBytes` answers "where does the loop
  // terminate"; this answers "how much did the song load", measured as the span to the next
  // present directory slot (the resident slots tile exactly that way). They agree for a
  // whole-sample loop and differ for a looped tail. Conflating them is what made two of this
  // project's own probes disagree, so both are reported.
  std::uint32_t loadedExtentBytes = 0;
  bool brrEndFound = false;
  bool loopIsRealLoopPoint = false;     // true when `loopAddress` is inside the sample, not parked
};

// Resolve one program number against a directory read from `spc`.
[[nodiscard]] Ff5ProgramSample ff5ResolveProgram(const SpcFile& spc, std::uint8_t program);

// Resolve every `$EA` operand a decoded song actually contains, in track order, deduplicated by
// program and sorted ascending. This is the list the mapping modal shows for a song.
[[nodiscard]] std::vector<Ff5ProgramSample> ff5ResolveSongPrograms(const SpcFile& spc,
                                                                   const Ff5Song& song);

// Every `$EA` operand in the song, in track then stream order, NOT deduplicated — so a caller can
// see the order instruments are switched in rather than only the set.
[[nodiscard]] std::vector<std::uint8_t> ff5SongProgramOperands(const Ff5Song& song);

// --- the instrument tables ------------------------------------------------------------------

// One slot of the tuning / ADSR tables, keyed by the program number that indexes it.
struct Ff5InstrumentSlot {
  int program = 0;
  std::uint16_t tuning = 0;      // $1A00 + 2*program
  std::uint8_t adsr1 = 0;        // $1A80 + 2*program
  std::uint8_t adsr2 = 0;
  bool tuningIsSentinel = false; // $FFFF: nothing loaded into this slot
  bool adsrIsSentinel = false;   // $FF,$FF
  // The VGMTrans pitch law applied to `tuning`, in semitones relative to unity. Reported as a
  // CONVENIENCE with the law named, because the law is VGMTrans's and not this project's
  // measurement; see the header comment of the .cpp for the arithmetic.
  double tuningSemitones = 0.0;
};

[[nodiscard]] std::vector<Ff5InstrumentSlot> ff5InstrumentSlots(const SpcFile& spc);

// The programs whose tuning entry is NOT the $FFFF sentinel. Measured to be exactly
// {0..7} ∪ {32..41} in every one of the 67 real snapshots — which is the independent evidence that
// the game numbers its per-song programs 32..41.
[[nodiscard]] std::vector<int> ff5PopulatedPrograms(const SpcFile& spc);

// THE ONE ODDITY, NAMED RATHER THAN AVERAGED AWAY. Tuning slot 4 reads `$0000` while slots 0-3 and
// 5-7 read `$A0E0`, in every song. A zero word means "no pitch multiplier" rather than a multiplier
// of zero; feeding `$0000` through the VGMTrans law divides by nothing usable.
[[nodiscard]] bool ff5TuningSlot4IsZeroInEverySong() noexcept;  // measured true; see .cpp
[[nodiscard]] std::uint16_t ff5TuningSlot4Value() noexcept;      // $0000

// --- the ROM bank ---------------------------------------------------------------------------

// The FF5 ROM's global sample bank, indexed by CONTENT because docs/44 §6.2 establishes there is
// no ROM song table and no ROM sample directory: the only place a song's sample set is enumerated
// is the live ARAM directory. So a ROM-side lookup has to match bytes.
struct Ff5BankSample {
  std::uint32_t romOffset = 0;      // FILE offset into the .sfc
  std::uint32_t lengthBytes = 0;    // as loaded in the snapshot that named it
  int usedBySongCount = 0;
  // True when some OTHER song loads this same ROM address at a different length, and the shorter
  // copy is a byte prefix of the longer. Only ever set for the three known variants; it exists so a
  // caller can see the truncation directly instead of trusting a comment.
  bool prefixOfLongerVariant = false;
};

// A bank discovered by matching every loaded sample of every supplied snapshot against the ROM.
struct Ff5BankIndex {
  std::vector<Ff5BankSample> samples;   // sorted by romOffset, deduplicated
  int songsScanned = 0;
  int samplesMatched = 0;
  int samplesUnmatched = 0;             // loaded ARAM bytes not found in the ROM by content
  // The ARAM length each ROM sample is known to load at, ascending. More than one entry means the
  // song truncates it rather than re-encoding it (CORRECTION 3).
  std::map<std::uint32_t, std::vector<std::uint32_t>> lengthsByRomOffset;
};

// Build the index. `rom` is the whole `.sfc`; `snapshots` are decoded SpcFile structs.
[[nodiscard]] Ff5BankIndex buildFf5BankIndex(std::span<const std::uint8_t> rom,
                                             const std::vector<SpcFile>& snapshots);

// --- the per-song manifest -------------------------------------------------------------------

// What one song loaded, slot by slot, with the ROM address of each sample when it could be found.
struct Ff5SongSampleEntry {
  int slot = 0;                      // 32..41
  std::uint16_t aramStart = 0;
  std::uint16_t loopAddress = 0;
  std::uint32_t lengthBytes = 0;     // END-walk: bytes to the block that ends the loop
  std::uint32_t loadedExtentBytes = 0;  // span to the next present slot -- the loaded amount
  std::uint32_t blockCount = 0;
  bool brrEndFound = false;
  bool loopIsRealLoopPoint = false;
  std::optional<std::uint32_t> romOffset;  // absent when the ARAM copy was not found in the ROM
  std::vector<std::uint8_t> aramBytes;     // the loaded bytes; the ROM match is verified against these
};

struct Ff5SongSampleManifest {
  std::string title;
  std::vector<Ff5SongSampleEntry> samples;   // exactly kFf5SongSampleCount entries
  std::vector<std::uint8_t> programs;        // distinct $EA operands, ascending
  int residentSlotsPresent = 0;              // always 8 in a real snapshot
};

[[nodiscard]] Ff5SongSampleManifest buildFf5SongManifest(const SpcFile& spc, const Ff5Song& song,
                                                         std::span<const std::uint8_t> rom);

// --- the bridge to the mapping modal --------------------------------------------------------

// WHAT THE MAPPING MODAL NEEDS, in the one shape it actually consumes.
//
// `ui/io_dialogs.h`'s `InstrumentMappingResult` carries `std::map<int,int> mapping` (SOURCE program
// -> TARGET program) and `std::map<int,int> transpose` (source program -> semitones). This struct
// is the SOURCE side of both, for one FF5 song:
//   * `sourcePrograms` is the exact set of `$EA` operands the song contains — so the modal lists the
//     instruments the song uses and not all 64 table slots. For FF5 a source program IS its slot
//     (`ff5ResolveProgram`), so the modal's row key is the program number directly.
//   * `transposeSemitones` is keyed by the same programs and comes from the tuning table, which is
//     what `transpose` wants. REPORTED AS A DOUBLE because the law is logarithmic; the caller rounds
//     for an integer map.
//   * `sampleByProgram` is the resolved sample, so a row can show the ARAM/ROM address and length.
struct Ff5MappingSource {
  std::vector<std::uint8_t> sourcePrograms;                 // ascending, deduplicated
  std::map<int, double> transposeSemitones;                 // program -> semitones from $1A00
  std::map<int, Ff5ProgramSample> sampleByProgram;
  // True when every source program in the song resolves to a loaded sample. False means the song
  // names a slot that loaded nothing, and the modal should say so rather than show a silent row.
  bool allResolve = false;
  // TRUE WHEN THE SONG SELECTS NO PROGRAM AND THESE ROWS ARE ITS LOADED SLOTS INSTEAD. "The Fierce Battle"
  // issues no $EA at all, so without a fallback the modal would have no rows and would never open -- the
  // user could not map anything. Kept as a flag so a caller can tell a song that chooses its instruments
  // from one that leaves them to the default, rather than the two being indistinguishable.
  bool usedFallback = false;
};

[[nodiscard]] Ff5MappingSource buildFf5MappingSource(const SpcFile& spc, const Ff5Song& song);

// --- helpers exposed for tests --------------------------------------------------------------

// Walk 9-byte BRR blocks from `start` until a block with the END flag (bit 0). Returns the end
// address (exclusive) and whether an END was found. This is the ONLY correct source of a length;
// see CORRECTION 2.
struct Ff5BrrWalk {
  std::uint16_t end = 0;
  std::uint32_t blocks = 0;
  bool foundEnd = false;
  bool sawLoopFlag = false;  // bit 1 on any block before the end
};
[[nodiscard]] Ff5BrrWalk ff5WalkBrr(const SpcFile& spc, std::uint16_t start,
                                    int maxBlocks = 4096);

// True when the directory's second field is a usable loop address: it lies inside [start, end).
[[nodiscard]] bool ff5LoopIsRealLoopPoint(std::uint16_t start, std::uint16_t loop,
                                          std::uint16_t brrEnd, bool brrEndFound) noexcept;

// The VGMTrans pitch law, exposed so a test can check the arithmetic rather than a value.
// `pitchScale = (t1 + t2/256)` (or `t1/256` when t1's high bit is set), semitones = 12*log2(scale).
[[nodiscard]] double ff5TuningSemitones(std::uint16_t tuningWord) noexcept;

}  // namespace akseq::codec::snes
