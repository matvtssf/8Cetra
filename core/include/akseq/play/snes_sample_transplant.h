// Akao Sequencer -- CROSS-SNES SAMPLE TRANSPLANT: the SOURCE game's used samples, as their ORIGINAL BRR
// bytes, carried into the TARGET driver's unedited `.spc` snapshot.
//
// THE RULE. The user's report of 2026-10-19 and the conversion rule it establishes: "SNES -> different SNES:
// PRESERVE THE SOURCE GAME'S SAMPLE SET. Playback must use the SOURCE game's bank ... never the target's
// library". For an EXPORT that means the file is the TARGET driver's snapshot carrying the USED SOURCE
// samples' ORIGINAL BRR bytes:
//
//   * ONLY the samples the sequence actually sounds -- no whole-library dump;
//   * the payload copied BYTE FOR BYTE from the source image (NO BRR decode/re-encode: `docs/88` section 10.4
//     and the user's "unmodified samples must keep their ORIGINAL BRR bytes");
//   * transplanted into the target base snapshot's ARAM, with the target driver's own S-DSP directory
//     entries rewritten to point at the copies -- at the SOURCE sample-slot number where the target's
//     addressable slot window allows it, otherwise at the lowest free slot, with every remap reported;
//   * inside the 64 KiB ARAM / echo budget: a set that cannot fit is REFUSED with the byte counts named,
//     because silently shipping the target game's samples (or a partial bank with no word about it) is the
//     failure this module exists to prevent.
//
// WHY IT CANNOT LIVE IN `codec::snes`: the program -> sample join is `AkaoBank`'s (`programMap`, filled by
// the four per-game builders), and `play` already depends on `codec`, so the dependency has to point that
// way. The export path calls this from `driver::encodeSnesSnapshot` (`builtin_outputs.cpp`), which is the
// layer that holds both.
//
// WHAT IT DOES NOT DO. It never writes a driver, never touches the driver image, its tables, the zero page
// or the base's own song bytes, and it never re-encodes a sample. It writes: the copied BRR payloads, the
// S-DSP directory entries those copies are addressed by, and zeroes the target's other assignable entries
// so no program the sequence does not name can still reach the target game's own samples.
//
// SAME-GAME EXPORT DOES NOT RUN THIS. A source and target of the same game keeps the base snapshot's bank
// byte for byte; `tests/ff4_free_space.cpp` and `tests/ff4_sample_bytes.cpp` gate that.
#pragma once

#include "akseq/codec/akao/akao_seq.h"
#include "akseq/play/akao_bank.h"

#include <cstddef>
#include <cstdint>
#include <map>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace akseq::play {

// ONE transplant operation: a source sample that a program the sequence sounds selects, and where it went.
struct SnesTransplantSample {
  int program = 0;             // the model's ProgramChange operand the source bank answers
  int sourceSlot = -1;         // the SOURCE game's sample slot for that program (-1 when the source's model
                              // programs are sample ids rather than directory slots: FF4, and any foreign bank)
  int targetSlot = 0;          // the TARGET driver's S-DSP directory entry the copy is addressed by
  std::uint32_t sourceOffset = 0;  // payload offset in `sourceImage`
  std::uint32_t bytes = 0;         // payload length, copied verbatim
  std::uint32_t targetAddress = 0; // ARAM address of the copy
  std::uint32_t loopAddress = 0;   // the directory's loop address (== targetAddress for a one-shot)
  bool loopRecorded = false;       // the source image recorded where the loop begins
  bool identitySlot = false;       // targetSlot == sourceSlot (the "same slot number" case)
};

struct SnesTransplantOptions {
  // The TARGET output driver's id: "ff4", "ff5" or "ff6". Its S-DSP slot window and song floor come from the
  // driver's own measured layout (see `targetDirectoryWindow` in the .cpp).
  std::string_view targetDriverId;
  // The SOURCE game whose sample slots the model's program numbers address: "ff4", "ff5" or "ff6". The
  // transplant only runs for a DIFFERENT target; the caller enforces that.
  std::string_view sourceGameId;
  // The image that carries the source game's packed BRR records: the source `.spc` snapshot when the song
  // came from one, otherwise the source cartridge. The source bank's `sourceBrrOffset` values are offsets
  // into THESE bytes (or, when they do not validate, the snapshot's own directory answers instead).
  std::span<const std::uint8_t> sourceImage{};
  // "rom" or "spc". Empty asks the module to decide by the image's own shape (size + container signature).
  std::string_view sourceImageKind;
  // The SOURCE game's bank: `programMap` joins the model's programs to its rows, and each row carries the
  // source image offset/length of its ORIGINAL BRR payload (`AkaoArticulation::sourceBrrOffset`/`Bytes`).
  // Null is allowed only for a snapshot route where the source directory itself names the bytes.
  const AkaoBank* sourceBank = nullptr;
  // The caller's own program map (model program -> target slot), normally the inverse of the mapping the
  // import applied. Entries that land inside the target's addressable slot window are HONOURED; every other
  // used program is assigned here. Empty is the ordinary cross-SNES case.
  std::map<int, int> programMap;
  // The most tracks the writer will carry (the S-DSP's eight voices). Programs used only by tracks beyond
  // this are not transplanted, because they are not written either.
  int maxTracks = 8;
  // TRUE for arranged target-bank exports: also populate the target driver's per-slot tuning / envelope
  // tables (FF6 `$1A00`/`$1A80`, FF4 `$FF00`, FF5 `$1A00`) for every transplanted slot so slots outside the
  // base snapshot's original song window do not inherit `$FFFF` tuning or `0xFF/0xFF` instant-silence ADSR.
  // Default false keeps existing cross-SNES and same-game ROM exports byte-identical to their base tables.
  bool writeTargetSlotTables = false;
};

struct SnesTransplantResult {
  // The target base snapshot with the copies written and the directory edited: exact `.spc` container bytes
  // (0x10180), ready to hand to `codec::snes::exportSnesSpc` as its base. Empty on failure.
  std::vector<std::uint8_t> baseSpc;
  // The model program -> target directory slot map the WRITER must use, merged with the caller's own entries.
  // This is what makes the written `ProgramChange` operands address the transplanted copies.
  std::map<int, int> programMap;
  std::vector<SnesTransplantSample> samples;
  std::size_t bytesCopied = 0;
  std::size_t slotsAssigned = 0;
  std::size_t slotsZeroed = 0;
  std::size_t remappedSlots = 0;
  std::size_t sharedSamples = 0;     // programs that resolved to a sample already copied
  std::size_t loopsFromImage = 0;
  std::size_t loopsFromStart = 0;
  std::size_t bytesReclaimed = 0;    // target bank bytes the copies sit on (the target's own song samples)
  std::vector<std::string> diagnostics;
  // EMPTY on success. On failure the base snapshot is untouched and this says why: an unsourceable program, a
  // slot window that cannot hold the song's distinct samples, or a byte budget that does not fit.
  std::string error;
  [[nodiscard]] bool ok() const noexcept { return error.empty(); }
};

// THE ONE ENTRY POINT. Reads `targetBaseSpc`, the model `sequence` (already baked for the target), and the
// caller's source image/bank options; returns the edited base bytes plus the program map the writer needs.
// NOTHING is written on failure.
[[nodiscard]] SnesTransplantResult transplantSnesSamples(std::span<const std::uint8_t> targetBaseSpc,
                                                         const codec::akao::Sequence& sequence,
                                                         const SnesTransplantOptions& options);

// THE TARGET'S ADDRESSABLE SAMPLE-SLOT WINDOW, as (firstSlot, slotCount), for a driver id. Exposed because the
// export path and its tests both need to name the window rather than duplicate it: an S-DSP directory is 256
// entries, but each of these drivers keeps its song's own samples in a measured sub-range and its resident
// boot samples in 0..7 (docs/24 section 1.3 for FF4, docs/44 section 6 for FF5, docs/49 for FF6). Returns
// false for an id this module does not handle.
[[nodiscard]] bool snesTargetDirectoryWindow(std::string_view targetDriverId, int* firstSlot, int* slotCount);

}  // namespace akseq::play
