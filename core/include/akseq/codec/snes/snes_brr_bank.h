// Akao Sequencer -- THE SAMPLE BANK OF A GAME THIS BUILD HAS NO LIBRARY FOR.
//
// WHY THIS EXISTS. The per-game sample libraries in this tree (`ff5_sample_library_generated.h`,
// `ff6_sample_library_generated.h`, FF4's table plus `instruments.json`) are research artefacts for THREE
// cartridges. `probeFf6Rom` no longer requires the cartridge to be called FINAL FANTASY 6 (commit
// 053fd24), so a V4 image that is not FF6 -- Chrono Trigger, the fixture in this tree -- lists its songs
// and decodes them, and then has no samples at all: `buildFf6BankForImport` refuses by name because the
// song is not one of FF6's 77, so the import plays through the FF7 bank and every track is "Sine Wave
// Mid". That is the user's report: "non-FF music does load ... but the samples don't import".
//
// WHAT THE IMAGE DOES CARRY, MEASURED RATHER THAN ASSUMED. Nintendo's AKAO-era encoders (FF4, FF5, FF6 and
// Chrono Trigger alike) store a game's whole sample bank as a RUN OF RECORDS in the cartridge:
//
//     u16 LE  payload length in bytes (always a whole number of 9-byte BRR blocks)
//     bytes   that many BRR blocks; the LAST one carries the END flag
//
// A run is self-delimiting, so the bank is found by STRUCTURE and not by any per-game offset. Calibrated
// against the three carts this tree already knows (scratch/generic_bank/calib2.py, 2026-10-16):
//
//     FF4  22 records recovered; the cartridge has 22 instruments
//     FF6  63 records recovered; docs/49 records exactly 63 per-song records in the chain
//     FF5  33 records recovered; FF5's own 40-row library is the reference (it also has a separate
//          five-record SFX chain framed differently, which is why the count is not 40)
//     CT   62 records recovered, from one 0x7730D..0xA8ACC region; all 62 decode to loud PCM
//
// THE LOOP POINT IS NOT IN THE RECORD, and pretending otherwise is the one thing this header refuses to
// do. The BRR flag byte marks a looped sample (the END block's bit 1), but WHERE the loop begins is the
// DSP directory's loop address, which the game's loader builds at run time -- the same fact docs/49
// section 14.5ao records for FF6's slot map. FF4 keeps its loop offsets in a separate ROM table; the
// foreign image has no such table this build can identify. So `SnesBrrSample::loopOffset` is only set
// where the directory actually supplies it (the `.spc` route), and the bank builder CHOOOSES a loop start
// where it does not, saying so in its report rather than presenting the guess as data.
#pragma once

#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <vector>

namespace akseq::codec::snes {

// ONE SAMPLE, located in whatever image the extractor was handed.
struct SnesBrrSample {
  // Byte offset of the BRR PAYLOAD in the image passed in. For a cartridge record the sixteen-bit length
  // prefix sits two bytes before this; the payload is what a decoder reads.
  std::uint32_t offset = 0;
  // The payload's length, a whole number of 9-byte BRR blocks, END block included.
  std::uint32_t lengthBytes = 0;
  // WHERE THE LOOP BEGINS, as a byte offset into this payload. MEANINGFUL ONLY when `loopIsRecorded` is
  // true: a `.spc` snapshot's DSP directory states it, a cartridge record does not.
  std::uint32_t loopOffset = 0;
  // WHETHER THE SAMPLE LOOPS. From the END block's loop flag on the cartridge route (what the hardware
  // reads -- docs/24 section 12), and from the directory convention on the snapshot route, where
  // `loop == start` means NO loop and `loop >= end` means parked at the end (also no loop).
  std::uint8_t hasLoop = 0;
  // Whether `loopOffset` came from the image rather than from a guess. False on the cartridge route.
  std::uint8_t loopIsRecorded = 0;
  // The snapshot DIR slot this sample came from (-1 when unknown, which is every cartridge record). The slot
  // is the hardware PROGRAM: two slots can name the SAME start address (a second loop view or an alias), so a
  // rebuild keyed on the start address alone cannot say which slot a row belongs to. Carrying the slot here is
  // what lets the slot bank give every program its own row.
  std::int32_t dirSlot = -1;
};

// WHAT THE EXTRACTOR FOUND, with the facts the import report needs to state rather than imply.
struct SnesBrrBank {
  std::vector<SnesBrrSample> samples;
  // The image region the records occupy. 0/0 when `samples` is empty.
  std::uint32_t firstOffset = 0;
  std::uint32_t lastEnd = 0;
  // HOW MANY MULTI-RECORD RUNS WERE FOUND inside the chosen region. A region is anchored by at least one
  // run of this many records, which is what stops a 2-record coincidence in graphics data from being read
  // as a sample bank; the count is reported so a bank that came from one short run is visible.
  std::size_t runCount = 0;
  // "rom-records" or "spc-directory", for the report line.
  const char* source = "";
};

// =============================================================================
// THE CARTRIDGE ROUTE
// =============================================================================
//
// Finds the game's sample bank by the record structure above, with these rules, each of which is a
// measured decision rather than a preference:
//
//   * A RECORD IS VALID only if its u16 length is a non-zero multiple of 9 with room for at least two
//     blocks, the END flag is set on the LAST block and on NO earlier block, and every block header's
//     shift field is a legal hardware value. An earlier draft also demanded shift <= 12; MEASURED, that
//     rejected real records -- FF6 lost two samples and CT lost four, all of them using shift 13, which
//     the S-DSP treats as 12 (chip/spu_brr semantics). Every 4-bit shift field is legal, so the filter is
//     gone.
//   * A RUN IS A CHAIN OF ADJACENT RECORDS. This is the discriminator that makes the scan usable: a
//     lone u16 that happens to look like a length occurs everywhere in a 4 MiB image, but two or more
//     records back-to-back occur only in the packed bank. Runs shorter than `kMinRunRecords` are
//     discarded.
//   * RUNS WITHIN `kRegionGapBytes` OF EACH OTHER ARE ONE REGION, and every valid record INSIDE a region
//     is kept -- not only the records that chain. MEASURED, this is what makes the counts come out right:
//     FF6's chain is interrupted by data between groups, and CT's by four records with shift 13.
//   * THE LARGEST REGION BY PAYLOAD BYTES WINS. A cartridge can hold more than one packed audio block
//     (SFX banks, voice sets); the game's instrument bank is the largest, and taking only it keeps junk
//     from a small coincidental block out of the bank.
//   * FEWER THAN `kMinSamples` RECORDS IN THAT REGION IS A REFUSAL, not a bank. A game with no such chain
//     gets the FF7 bank with a stated reason rather than a handful of noise read as instruments.
inline constexpr std::size_t kMinRunRecords = 3;
inline constexpr std::uint32_t kRegionGapBytes = 0x4000;
inline constexpr std::size_t kMinSamples = 4;

[[nodiscard]] SnesBrrBank extractSnesBrrBankFromRom(std::span<const std::uint8_t> rom);

// =============================================================================
// THE SNAPSHOT ROUTE, WHICH IS EXACT WHERE IT APPLIES
// =============================================================================
//
// A `.spc` holds 64 KiB of ARAM plus the DSP's 128 registers, so the sample directory the hardware reads is
// IN THE FILE: register $5D (`DIR`) names its page, and each 4-byte entry is (start, loop) in ARAM. This route
// is used when no cartridge is open -- the Open modal's own `.spc` entry -- and it needs no per-game knowledge
// at all: the loop points, the loop flags and the lengths are the snapshot's own.
//
// THREE THINGS THE RAW DIRECTORY CANNOT BE TAKEN AT FACE VALUE FOR, all measured on this tree's snapshots
// (scratch/generic_bank/ff5_chain*.py, and the 2026-10-25 census):
//
//   * THE SLOTS A GAME DOES NOT USE ARE NOT ZEROED. FF5's driver writes 42 entries and leaves the rest of the
//     page holding whatever was there; reading all 256 slots "successfully" walked 210 of them, most landing in
//     the echo ring, and produced 37 instruments where the song loads 18.
//   * THE ECHO RING IS NOT SAMPLE DATA. Register $6D (`ESA`) names the echo buffer's page; any entry whose
//     stream would run into that region is rejected, which is what removes the ring's false walks.
//   * ONLY SLOTS THE HARDWARE CAN ADDRESS ARE SAMPLES. The S-DSP's SRCN operand is six bits (slots 0..63) and
//     the AKAO V3/V4 drivers use slots 0..47 at most (V3 addresses 0..42), so an entry above slot 47 is page
//     debris: measured, the old longest-chain selector pulled slots 98/165/219 out of FF6 "102 The Mines of
//     Narshe"'s directory page and called them samples.
//
// TWO SCOPES, because the directory means two different things to two different callers:
//
//   * `PackedChain` -- one contiguous run of samples anchored on the loader's back-to-back copies. The
//     longest such chain, with entries that begin inside an accepted sample skipped as a second loop view.
//     MEASURED: 18 samples for FF5 "101 Ahead on our Way", 10 for "218 The Silent Beyond". This is what a
//     caller with per-song evidence (the CT/BSGAME slot banks) expects, and `ct_snes` pins that parity.
//   * `AllProgramSlots` -- EVERY slot in 0..47 the directory names with a valid BRR stream. MEASURED DEFECT
//     this exists for (2026-10-25): the chain anchored on the run packed flush behind the boot block, so 10 of
//     68 FF5 and 22 of 84 FF6 snapshots -- whose music samples sit behind a gap in ARAM -- built a bank with
//     only the eight resident SFX slots, and `program % articulationCount()` then played the wrong sample
//     instead of silence. FF5 "Pirates Ahoy!" and FF6 "The Phantom Forest" are the measured cases
//     (scratch/spc-parity/bank-census-*.json). Entries that begin inside an accepted sample are KEPT here:
//     a second loop view is its own SRCN slot with its own loop point, and dropping it left that program
//     without a row.
//
// Fails empty on a short or malformed snapshot, and when the directory resolves to fewer than
// `kMinRunRecords` samples (a snapshot with no instrument bank is not one this can serve).
enum class SpcDirectoryScope {
  PackedChain,
  AllProgramSlots,
};

// `lastProgramSlot` is the highest DIR slot THIS GAME'S DRIVER can address as a program: the AKAO V3 family
// (FF5, SD2) reaches 0..41, V4 (FF6) 0..47. It is IGNORED by `PackedChain` (the chain says what it says), and
// it is what stops a stale page entry above the driver's range from becoming a bank row: MEASURED, two FF5
// snapshots (`123 Run!`, `233 Piano Lesson 8`) hold 0x5555 filler in slots 42..47 that walks to a valid END.
[[nodiscard]] SnesBrrBank extractSnesBrrBankFromSpc(
    std::span<const std::uint8_t> spc, SpcDirectoryScope scope = SpcDirectoryScope::PackedChain,
    std::uint16_t lastProgramSlot = 47u,
    // A RESIDENT `loop == start` ENTRY LOOPS when the END block carries the repeat bit (2026-11-08).
    // FF5's eight resident slots carry exactly that shape on every snapshot and the hardware replays the
    // whole sample (measured: SFX3 in The Battle's intro sustains on spcplay, and our unlooped encoding
    // clicked). FF6/CT keep the default false: docs/49's recorded reading for their song sections is
    // `loop == start` = no loop, and their cartridge/snapshot parity is pinned byte-identical on it.
    bool residentLoopAtStartLoops = false);

}  // namespace akseq::codec::snes
