// Akao Sequencer -- the cross-SNES sample transplant. See `snes_sample_transplant.h` for what it promises and
// why it lives in `play` rather than in the codec.
//
// THE SHAPE OF THE WORK, in order, because each step's decision bounds the next:
//
//   1. WHAT THE SEQUENCE SOUNDS. Walk the model's first `maxTracks` tracks and record every program number a
//      NOTE is written under. A program change with no note after it does not use a sample, and a note before
//      the track's first program change plays the driver's DEFAULT slot, which no program number names --
//      both facts are counted and reported rather than papered over.
//   2. WHERE THAT INSTRUMENT'S BYTES ARE IN THE SOURCE GAME'S IMAGE. The source bank's `programMap` joins a
//      model program to its articulation, and the articulation carries the source image payload offset and
//      length (`AkaoArticulation::sourceBrrOffset`/`Bytes`, populated by every SNES bank builder). When the
//      bank cannot answer -- an auto bank built from a `.spc`, whose rows are the snapshot's packed chain in
//      address order rather than slot order -- the SOURCE SNAPSHOT'S OWN DIRECTORY answers for FF5/FF6,
//      whose `$EA`/`$DC` program operand IS the sample slot. FF4's model programs are sample ids, not
//      directory slots, so an FF4 source needs its cartridge; that is named, not guessed around.
//   3. WHERE THE COPY GOES IN THE TARGET. Each driver keeps its song's samples in a measured directory window
//      and its eight resident boot samples in 0..7 (the constants below carry the document reference). The
//      copies go where the SOURCE slot number allows it (the identity remap the user's rule asks for) and
//      otherwise to the lowest free window slot, and the writer is handed the resulting program -> slot map
//      so the operands it emits address exactly these entries.
//   4. WHICH ARAM BYTES. The target snapshot's own sample directory is walked to find the sample bank's
//      extent; the region from the bank's first sample up to the echo ring is available, minus the eight
//      resident samples. That is what lets a cross-SNES export carry the source bank at all: the target
//      snapshot's own SONG samples are not addressed by the exported song any more, so their bytes are the
//      only room large enough -- and the copies overwrite them rather than shipping them alongside.
//   5. WRITE NOTHING UNLESS EVERYTHING IS DECIDED. Every refusal (unsourceable program, slot window, byte
//      budget) returns an empty base and the byte counts; the caller refuses the export. A partial transplant
//      that silently leaves some tracks playing the target's samples is the exact failure this module exists
//      to prevent.

#include "akseq/play/snes_sample_transplant.h"

#include "akseq/codec/snes/akao_snes_v1.h"  // the .spc container layout: kSpcAramOffset, kSpcMinSize
#include "akseq/codec/snes/snes_spc.h"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <map>
#include <optional>
#include <utility>

namespace akseq::play {
namespace {

namespace snes = akseq::codec::snes;
using codec::akao::Category;
using codec::akao::Event;
using codec::akao::Sequence;

constexpr std::uint8_t kProgramChange = 0xA1;  // the model's FF7-shaped ProgramChange opcode (docs/77)
constexpr std::uint32_t kUnsetEntryLow = 0x0000;
constexpr std::uint32_t kUnsetEntryHigh = 0xFFFF;
constexpr std::uint32_t kBrrBlockBytes = 9;
constexpr std::uint32_t kBrrMinPayload = 2 * kBrrBlockBytes;  // two blocks: the shortest a sample can be
constexpr std::uint32_t kResidentSampleSlots = 8;             // 0..7 in every one of the three drivers

std::string dec(std::size_t value) { return std::to_string(value); }

std::string aramText(std::uint32_t address) {
  char buffer[16];
  std::snprintf(buffer, sizeof buffer, "$%04X", static_cast<unsigned>(address & 0xFFFFu));
  return std::string(buffer);
}

std::string hex2(int value) {
  char buffer[8];
  std::snprintf(buffer, sizeof buffer, "$%02X", static_cast<unsigned>(value & 0xFF));
  return std::string(buffer);
}

// =============================================================================
// THE TARGET DRIVER'S OWN LAYOUT, MEASURED RATHER THAN ASSUMED
// =============================================================================
//
// `firstSlot`/`slotCount` are the S-DSP directory entries each driver keeps its SONG's samples in, so a
// program operand the writer emits addresses an entry this module is allowed to point somewhere new:
//
//   FF4  entries 0x40..0x4F (16).  docs/24 section 1.3 / 4.0: the driver's per-song sample manifest is a
//        16-entry continuation of the S-DSP directory at $1F00. The resident boot samples are 0..7.
//   FF5  entries 8..41 (34).      docs/44 section 6: the song's own ten entries are 32..41 ($1AC0's envelope
//        table's range); the directory page holds 42 slots in 67/67 snapshots (`kFf5DirAddress`), and the
//        resident set is 0..7. 8..31 are entries no measured snapshot loads, so they are free to assign.
//   FF6  entries 8..47 (40).      docs/49: the driver writes `$DC`'s operand straight into SRCN and the
//        per-song slot map spans programs 0..47 (`kFf6SlotSpan`); 0..7 are the eight resident streams every
//        snapshot has (`ff6_sample_library_generated.h`).
//
// `songFloor` is the lowest ARAM address the driver's own zero page / song data occupies, used only as a
// sanity bound: the sample bank must START above the song, so a base whose directory claims otherwise is
// refused rather than written into.
struct TargetFacts {
  int firstSlot = 0;
  int slotCount = 0;
  std::uint32_t songFloor = 0;
  const char* label = "";
  int residentSlotCount = 8;
};

bool targetFactsFor(std::string_view id, TargetFacts* out) {
  if (id == "ff4") {
    *out = {0x40, 16, 0x2000u, "FF4 (AKAO SNES V1)", 8};
    return true;
  }
  if (id == "ff5") {
    *out = {8, 34, 0x1C00u, "FF5 (AKAO SNES V3)", 8};
    return true;
  }
  if (id == "ff6") {
    *out = {8, 40, 0x1C24u, "FF6 (AKAO SNES V4)", 8};
    return true;
  }
  if (id == "ct") {
    // Measured across 92 CT SPCs: resident slots 0..8 at $4700..$4901, slot 16 PWM at $1DC2 untouched,
    // assignable song slots 32..63, free ARAM $4901..$C900.
    *out = {32, 32, 0x2024u, "Chrono Trigger (AKAO SNES V4-CT)", 9};
    return true;
  }
  if (id == "rd") {
    // Measured across 24 RD SPCs: resident slots 0..6 at $3F00..$475E, slot 16 PWM at $204C and garbage
    // slot 48 at $00FF both avoided, assignable song slots 32..47, free ARAM $475E..$B900.
    *out = {32, 16, 0x2424u, "Radical Dreamers (AKAO SNES V4-BSGAME)", 8};
    return true;
  }
  return false;
}

// =============================================================================
// READING A BRR STREAM OUT OF A SNAPSHOT'S OWN ARAM
// =============================================================================
//
// The directory gives a start, never an end, so the END flag (header bit 0) is what terminates the walk --
// the same rule `codec::snes::extractSnesBrrBankFromSpc` uses. The echo ring is the stop: a slot the game
// never wrote can point into it and "walk" to a plausible END inside the previous moment's echo
// (`snes_brr_bank.h` records the measurement: 210 of 256 slots did).
struct WalkedSample {
  std::uint32_t start = 0;
  std::uint32_t length = 0;
  std::uint32_t endFlag = 0;  // the terminating block's header byte
  bool complete = false;
};

bool walkAramSample(std::span<const std::uint8_t> aram, std::uint32_t start, std::uint32_t stop,
                    WalkedSample* out) {
  if (start == kUnsetEntryLow || start == kUnsetEntryHigh) return false;
  if (start >= stop || start >= aram.size()) return false;
  std::uint32_t pos = start;
  std::uint32_t blocks = 0;
  while (pos + kBrrBlockBytes <= aram.size() && pos < stop) {
    const std::uint8_t header = aram[pos];
    pos += kBrrBlockBytes;
    ++blocks;
    if ((header & 1u) != 0u) {
      if (pos > stop) return false;  // the END block itself runs into the echo ring: not a sample
      out->start = start;
      out->length = blocks * kBrrBlockBytes;
      out->endFlag = header;
      out->complete = true;
      return true;
    }
    if (blocks > 0x2000u) return false;  // ~64 KiB of blocks: not a sample
  }
  return false;
}

// A PAYLOAD IS A SAMPLE only when it is a whole number of blocks and the LAST block carries the END flag
// while no earlier one does -- the same structural rule the cartridge extractor applies to a record. This
// is what stops a source offset that is off by a byte from being copied as though it were sample data.
bool payloadIsWellFormed(std::span<const std::uint8_t> payload) {
  if (payload.size() < kBrrMinPayload) return false;
  if (payload.size() % kBrrBlockBytes != 0) return false;
  const std::size_t blocks = payload.size() / kBrrBlockBytes;
  for (std::size_t b = 0; b < blocks; ++b) {
    const bool end = (payload[b * kBrrBlockBytes] & 1u) != 0u;
    if (b + 1u == blocks) {
      if (!end) return false;
    } else if (end) {
      return false;
    }
  }
  return true;
}

// =============================================================================
// WHAT THE SEQUENCE ACTUALLY SOUNDS
// =============================================================================
//
// "Only the samples the sequence uses" is not "every ProgramChange event": a change with no note under it
// selects an instrument nothing plays, and a NOTE before the track's first program change sounds the
// driver's default slot, which no program number can name. Both are counted so the report can state them.
struct UsageScan {
  std::map<int, std::size_t> notesByProgram;  // program -> notes written under it
  std::size_t notesBeforeAnyProgram = 0;
  std::size_t tracksWithNotesBeforeProgram = 0;
  std::size_t tracksWalked = 0;
};

void scanUsage(const Sequence& sequence, int maxTracks, UsageScan* out) {
  const int available = static_cast<int>(sequence.tracks.size());
  const int tracks = std::max(0, std::min(maxTracks, available));
  for (int t = 0; t < tracks; ++t) {
    int program = -1;
    std::size_t beforeProgram = 0;
    for (const Event& event : sequence.tracks[static_cast<std::size_t>(t)].events) {
      if (event.opcode == kProgramChange) {
        program = static_cast<int>(event.raw[0]);
        continue;
      }
      if (event.category != Category::Note) continue;
      if (program < 0) {
        ++out->notesBeforeAnyProgram;
        ++beforeProgram;
        continue;
      }
      ++out->notesByProgram[program];
    }
    if (beforeProgram > 0) ++out->tracksWithNotesBeforeProgram;
    ++out->tracksWalked;
  }
}

// =============================================================================
// THE SOURCE IMAGE
// =============================================================================
enum class ImageKind : std::uint8_t { None, Rom, Snapshot };

ImageKind decideImageKind(std::string_view given, std::span<const std::uint8_t> image) {
  const auto shapeSaysSnapshot = [&image]() {
    if (image.empty() || image.size() < snes::kSpcMinSize) return false;
    return snes::SpcSnapshot::fromBytes(image).ok();
  };
  if (given == "rom") {
    // A CALLER THAT SAID "rom" BUT HANDED A SNAPSHOT IS CORRECTED, NOT REFUSED: the two images cannot be
    // confused by size (every cartridge this family runs on is >= 1 MiB, every `.spc` is 65,920 bytes), so the
    // shape is the stronger fact. The transplant's own report names which reader ran.
    if (image.size() < 0x100000u && shapeSaysSnapshot()) return ImageKind::Snapshot;
    return ImageKind::Rom;
  }
  if (given == "spc") {
    if (image.size() >= 0x100000u && !shapeSaysSnapshot()) return ImageKind::Rom;
    return ImageKind::Snapshot;
  }
  if (!given.empty()) return ImageKind::None;
  // EMPTY ASKS THE IMAGE: a full `.spc` container validates structurally; a cartridge is >= 1 MiB and is
  // what the ROM extractor itself requires (`extractSnesBrrBankFromRom`).
  if (shapeSaysSnapshot()) return ImageKind::Snapshot;
  if (image.size() >= 0x100000u) return ImageKind::Rom;
  return ImageKind::None;
}

// ONE SOURCE SAMPLE, as this module will copy it.
struct SourceSample {
  std::uint32_t offset = 0;      // payload offset in the source image
  std::uint32_t length = 0;      // payload bytes, copied verbatim
  std::uint32_t loopOffset = 0;  // BRR byte offset of the loop start inside the payload
  bool loopRecorded = false;     // the source recorded where the loop begins
  int bankArticulation = -1;     // source bank articulation index when resolved via bank
  std::string provenance;        // where it was read from, for the report
};

// THE SOURCE BANK'S ANSWER: model program -> articulation -> the source image payload.
//
// `programMap` is the join the bank builders fill (`programMap[sample id]` for FF4, `[program]` for FF5/FF6,
// per song). A bank with an empty map (the auto bank) cannot answer, and neither can a row whose
// `sourceBrrOffset` is 0 -- FF5's library rows for samples that live only in ARAM carry it. Both are
// reported rather than treated as offset 0.
struct BankResolution {
  bool attempted = false;
  bool resolved = false;
  std::string why;  // why the bank could not answer
};

bool isAkaoSnesGameId(std::string_view id) {
  return id == "ff4" || id == "ff5" || id == "ff6" || id == "ct" || id == "rd";
}

BankResolution resolveViaBank(const SnesTransplantOptions& options, int program, SourceSample* out) {
  BankResolution result;
  const AkaoBank* bank = options.sourceBank;
  if (bank == nullptr) return result;
  const bool strictAkaoMap = options.sourceGameId.empty() || isAkaoSnesGameId(options.sourceGameId);
  if (bank->programMap.empty() && strictAkaoMap) {
    result.why = "the source bank carries no program map";
    return result;
  }
  result.attempted = true;
  std::int32_t articulation = -1;
  if (program >= 0 && static_cast<std::size_t>(program) < bank->programMap.size()) {
    articulation = bank->programMap[static_cast<std::size_t>(program)];
  }
  if ((articulation < 0 || static_cast<std::size_t>(articulation) >= bank->articulations.size()) &&
      !strictAkaoMap && !bank->articulations.empty()) {
    articulation = static_cast<std::int32_t>(bank->articulationForProgram(program));
  }
  if (articulation < 0 || static_cast<std::size_t>(articulation) >= bank->articulations.size()) {
    result.why = "the source bank's program map has no row for program " + dec(static_cast<std::size_t>(program));
    return result;
  }
  const AkaoArticulation& row = bank->articulations[static_cast<std::size_t>(articulation)];
  if (row.sourceBrrOffset == 0 || row.sourceBrrBytes < kBrrMinPayload) {
    // CHRONO TRIGGER'S PWM PULSE, NAMED RATHER THAN REFUSED AS AN ANONYMOUS ROW. Instrument 16's sample is
    // the 45-byte pulse the DRIVER keeps at ARAM $1DC2 and rewrites while the music plays (docs/94 section
    // 6). A `.spc` capture holds one real duty frame and carries its file offset, so a cross-SNES export
    // transplants it verbatim. A CARTRIDGE holds only the driver's unmodulated template -- MEASURED on
    // CTSNES/Chrono Trigger (USA).sfc at ROM 0x74087 (driver image base 0x724C5 + $1BC2, immediately after
    // the 14-byte note ladder): 02 0000000000000000 c27777777777777777 ... c37777777777777777, i.e. one
    // silent BRR block and a four-block loop of CONSTANT 28672, which decodes to a DC level, not to any
    // pulse the music sounds. Copying that would be exactly the "garbage" this module must not write, so
    // the row is named with the route that does have the bytes.
    const bool ctPwmRow = row.sourceDirSlot == 16u && row.sourceBrrBytes == 45u;
    result.why =
        ctPwmRow
            ? "Chrono Trigger's driver-resident PWM pulse (instrument 16): a CARTRIDGE holds only the "
              "driver's unmodulated template, not a played duty, so there are no original BRR bytes to "
              "copy; export this song from its CTSNES/*.spc snapshot (which has the captured pulse) or map "
              "program 16 in the mapping modal"
            : "its bank row carries no source-image location (the sample exists only in ARAM)";
    return result;
  }
  const std::uint64_t end = static_cast<std::uint64_t>(row.sourceBrrOffset) + row.sourceBrrBytes;
  if (end > options.sourceImage.size()) {
    result.why = "its bank row's source offset " + aramText(row.sourceBrrOffset) + " (+" +
                 dec(row.sourceBrrBytes) + " byte(s)) lies outside the " +
                 dec(options.sourceImage.size()) + "-byte source image";
    return result;
  }
  const std::span<const std::uint8_t> payload(options.sourceImage.data() + row.sourceBrrOffset,
                                              row.sourceBrrBytes);
  if (!payloadIsWellFormed(payload)) {
    result.why = "its bank row's source payload at offset " + dec(row.sourceBrrOffset) +
                 " is not a whole number of BRR blocks ending in an END block";
    return result;
  }
  out->offset = row.sourceBrrOffset;
  out->length = row.sourceBrrBytes;
  out->loopOffset = row.sourceBrrLoop;
  out->loopRecorded = row.sourceBrrLoop > 0 && row.sourceBrrLoop < row.sourceBrrBytes;
  out->bankArticulation = static_cast<int>(articulation);
  out->provenance = "the source bank's row for the program";
  result.resolved = true;
  return result;
}

// THE SOURCE SNAPSHOT'S OWN DIRECTORY, for FF5/FF6. Their `ProgramChange` operand is the SAMPLE SLOT, so a
// program number indexes the source snapshot's DSP directory directly -- the arena the driver loaded that
// instrument into -- and the directory's loop address is the recorded one. This route needs neither a
// cartridge nor a bank.
BankResolution resolveViaSnapshotDirectory(const SnesTransplantOptions& options, ImageKind kind,
                                           std::string_view sourceGame, int program, SourceSample* out) {
  BankResolution result;
  if (kind != ImageKind::Snapshot) {
    result.why = "the source image is not a snapshot";
    return result;
  }
  if (sourceGame != "ff5" && sourceGame != "ff6" && sourceGame != "ct" && sourceGame != "rd") {
    result.why = std::string(sourceGame) +
                 " sequence programs are sample ids, not directory slots, so a snapshot cannot say which "
                 "slot holds a program's sample; the source game's cartridge is required";
    return result;
  }
  const auto parsed = snes::SpcSnapshot::fromBytes(options.sourceImage);
  if (!parsed.ok()) {
    result.why = "the source snapshot could not be read (" + parsed.error.detail + ")";
    return result;
  }
  const auto aram = parsed.value.aram();
  const auto dsp = parsed.value.dsp();
  const std::uint32_t directoryBase = static_cast<std::uint32_t>(dsp[0x5Du]) << 8;
  const std::uint32_t echoBase = static_cast<std::uint32_t>(dsp[0x6Du]) << 8;
  const std::uint32_t stop = echoBase != 0u ? echoBase : 0x10000u;
  if (directoryBase + 4u * 256u > aram.size()) {
    result.why = "the source snapshot's DSP directory page is outside its ARAM";
    return result;
  }
  if (program < 0 || program > 255) {
    result.why = "program " + dec(static_cast<std::size_t>(program)) + " is not a directory slot";
    return result;
  }
  const std::size_t entry = static_cast<std::size_t>(directoryBase) + 4u * static_cast<std::size_t>(program);
  const std::uint32_t start = static_cast<std::uint32_t>(aram[entry] | (aram[entry + 1u] << 8));
  const std::uint32_t loop = static_cast<std::uint32_t>(aram[entry + 2u] | (aram[entry + 3u] << 8));
  WalkedSample walked;
  if (!walkAramSample(aram, start, stop, &walked)) {
    result.why = "the source snapshot's directory slot " + dec(static_cast<std::size_t>(program)) +
                 " does not point at a BRR stream that ends before the echo ring";
    return result;
  }
  out->offset = static_cast<std::uint32_t>(snes::kSpcAramOffset) + walked.start;
  out->length = walked.length;
  // THE DIRECTORY'S CONVENTION (`snes_brr_bank.h`): a loop inside the stream is a loop, `loop == start`
  // means no loop, `loop >= end` means parked at the end. The END block's own loop bit has to agree, exactly
  // as the hardware reads it.
  const bool endFlagLoops = (walked.endFlag & 2u) != 0u;
  const std::uint32_t end = walked.start + walked.length;
  if (endFlagLoops && loop > walked.start && loop < end) {
    out->loopOffset = loop - walked.start;
    out->loopRecorded = true;
  } else {
    out->loopOffset = 0;
    out->loopRecorded = false;
  }
  out->provenance = "the source snapshot's own DSP directory slot " + dec(static_cast<std::size_t>(program));
  result.resolved = true;
  return result;
}

// =============================================================================
// FREE ARAM: THE TARGET SNAPSHOT'S OWN SAMPLE DIRECTORY SAYS WHAT IS OCCUPIED
// =============================================================================
//
// The samples are placed in the target's SAMPLE BANK REGION: from the first start any of the driver's own
// directory windows name, up to the echo ring. Inside that region the eight RESIDENT samples (slots 0..7)
// stay untouched -- every snapshot needs them -- and every other byte is the target's own per-song sample
// bank, which the exported sequence no longer addresses (its programs are being re-pointed at the source
// copies), so it is the only room a cross-SNES export can use.
struct AddressRange {
  std::uint32_t start = 0;
  std::uint32_t end = 0;  // exclusive
};

struct BaseLayout {
  std::vector<AddressRange> occupied;     // the resident set: never written
  std::vector<AddressRange> targetSamples;  // the base's own per-song samples: reclaimable
  std::uint32_t bankStart = 0;
  std::uint32_t stop = 0;  // one past the last writable address (the echo ring, or 64 KiB)
  std::uint32_t echoBase = 0;
  std::uint32_t directoryBase = 0;
};

}  // namespace

bool snesTargetDirectoryWindow(std::string_view targetDriverId, int* firstSlot, int* slotCount) {
  TargetFacts facts;
  if (!targetFactsFor(targetDriverId, &facts)) return false;
  if (firstSlot != nullptr) *firstSlot = facts.firstSlot;
  if (slotCount != nullptr) *slotCount = facts.slotCount;
  return true;
}

namespace {

std::optional<BaseLayout> readBaseLayout(const snes::SpcSnapshot& base, const TargetFacts& facts,
                                         std::string* why) {
  BaseLayout layout;
  const auto aram = base.aram();
  const auto dsp = base.dsp();
  layout.directoryBase = static_cast<std::uint32_t>(dsp[0x5Du]) << 8;
  layout.echoBase = static_cast<std::uint32_t>(dsp[0x6Du]) << 8;
  layout.stop = layout.echoBase != 0u ? layout.echoBase : 0x10000u;
  if (layout.directoryBase + 4u * 256u > aram.size()) {
    *why = "its DSP directory page (register $5D = " +
           aramText(static_cast<std::uint32_t>(dsp[0x5Du]) << 8) + ") lies outside its ARAM";
    return std::nullopt;
  }

  const auto entryStart = [&](int slot) {
    const std::size_t at =
        static_cast<std::size_t>(layout.directoryBase) + 4u * static_cast<std::size_t>(slot);
    return static_cast<std::uint32_t>(aram[at] | (aram[at + 1u] << 8));
  };

  // THE TRUSTED SLOTS: the resident set and the target driver's own song window. Slots outside those ranges
  // are whatever the driver left there -- measured, most point into the echo ring (snes_brr_bank.h) -- so
  // they are neither "occupied" nor "free": ignoring them is what keeps a stale entry from shrinking the
  // region, and walking them is what would let one claim the driver image is free.
  std::vector<int> trusted;
  for (int slot = 0; slot < facts.residentSlotCount; ++slot) trusted.push_back(slot);
  for (int slot = facts.firstSlot; slot < facts.firstSlot + facts.slotCount; ++slot) trusted.push_back(slot);

  std::vector<WalkedSample> walked;
  for (const int slot : trusted) {
    const std::uint32_t start = entryStart(slot);
    WalkedSample sample;
    if (!walkAramSample(aram, start, layout.stop, &sample)) continue;
    walked.push_back(sample);
    AddressRange range{sample.start, sample.start + sample.length};
    if (slot < facts.residentSlotCount) {
      layout.occupied.push_back(range);
    } else {
      layout.targetSamples.push_back(range);
    }
  }
  if (walked.empty()) {
    *why = "its sample directory names no BRR stream in the range it trusts (resident slots 0..7 and window " +
           dec(static_cast<std::size_t>(facts.firstSlot)) + ".." +
           dec(static_cast<std::size_t>(facts.firstSlot + facts.slotCount - 1)) + ")";
    return std::nullopt;
  }
  layout.bankStart = walked.front().start;
  for (const WalkedSample& sample : walked) layout.bankStart = std::min(layout.bankStart, sample.start);
  if (layout.bankStart < facts.songFloor) {
    *why = "its first sample starts at " + aramText(layout.bankStart) + ", below this driver's own song/data "
           "floor " + aramText(facts.songFloor) +
           "; the sample bank and the driver's data cannot be told apart there, so nothing is written";
    return std::nullopt;
  }
  if (layout.bankStart >= layout.stop) {
    *why = "its first sample start " + aramText(layout.bankStart) + " is at or above the echo ring " +
           aramText(layout.stop) + ", so there is no room below the echo to place a sample";
    return std::nullopt;
  }
  std::sort(layout.occupied.begin(), layout.occupied.end(),
            [](const AddressRange& a, const AddressRange& b) { return a.start < b.start; });
  std::sort(layout.targetSamples.begin(), layout.targetSamples.end(),
            [](const AddressRange& a, const AddressRange& b) { return a.start < b.start; });
  return layout;
}

std::uint32_t alignUp16(std::uint32_t value) { return (value + 15u) & ~15u; }

}  // namespace

SnesTransplantResult transplantSnesSamples(std::span<const std::uint8_t> targetBaseSpc,
                                           const codec::akao::Sequence& sequence,
                                           const SnesTransplantOptions& options) {
  SnesTransplantResult result;
  const auto fail = [&result](std::string why) -> SnesTransplantResult& {
    result.error = std::move(why);
    result.baseSpc.clear();
    result.samples.clear();
    result.programMap.clear();
    result.diagnostics.clear();
    return result;
  };

  TargetFacts facts;
  if (!targetFactsFor(options.targetDriverId, &facts)) {
    return fail("sample transplant: '" + std::string(options.targetDriverId) +
                "' is not a supported AKAO SNES output driver (ff4, ff5, ff6, ct, rd)");
  }
  const auto baseParsed = snes::SpcSnapshot::fromBytes(targetBaseSpc);
  if (!baseParsed.ok()) {
    return fail("sample transplant: the target base snapshot could not be read (" +
                baseParsed.error.detail + ")");
  }
  std::string layoutWhy;
  const auto layout = readBaseLayout(baseParsed.value, facts, &layoutWhy);
  if (!layout.has_value()) {
    return fail("sample transplant: the target base snapshot cannot take a transplanted bank: " + layoutWhy);
  }
  const ImageKind imageKind = decideImageKind(options.sourceImageKind, options.sourceImage);
  if (options.sourceImage.empty() || imageKind == ImageKind::None) {
    return fail("sample transplant: the source game's sample image was not supplied (or is neither a "
                "cartridge nor an .spc snapshot), so the source samples cannot be read; refusing rather "
                "than exporting the target game's samples");
  }

  // ---- 1. WHAT THE SEQUENCE SOUNDS ------------------------------------------------------------------
  UsageScan usage;
  scanUsage(sequence, options.maxTracks, &usage);
  if (usage.notesByProgram.empty()) {
    return fail("sample transplant: the sequence writes no note under any program change, so there is no "
                "source sample to place (a note before its track's first program change plays the driver's "
                "default slot, which no source image can address); refusing rather than exporting the "
                "target game's samples");
  }

  // ---- 2. SOURCE SAMPLES ---------------------------------------------------------------------------
  struct PlannedSample {
    SourceSample source;
    int firstProgram = 0;
    int sourceSlot = -1;
    int targetSlot = 0;
    bool identitySlot = false;
    std::uint32_t address = 0;
    std::uint32_t loopAddress = 0;
    bool loops = false;
  };
  std::vector<PlannedSample> planned;
  std::map<std::pair<std::uint32_t, std::uint32_t>, std::size_t> bySourcePayload;  // one copy per payload
  std::map<int, std::size_t> plannedIndexByProgram;  // EVERY sounded program -> the sample it selects
  std::vector<std::string> resolveDiagnostics;
  std::size_t unsourceable = 0;

  for (const auto& [program, notes] : usage.notesByProgram) {
    // CT and RD keep their driver-resident PWM pulse at slot 16 outside the assignable song window;
    // on same-game ROM exports the base snapshot already holds that live slot, so leave it intact.
    if (options.sourceGameId == options.targetDriverId &&
        (options.targetDriverId == "ct" || options.targetDriverId == "rd") && program == 16 &&
        options.sourceBank != nullptr) {
      const std::size_t artIdx = options.sourceBank->articulationForProgram(program);
      if (artIdx < options.sourceBank->articulations.size()) {
        const AkaoArticulation& art = options.sourceBank->articulations[artIdx];
        if (art.sourceDirSlot == 16u && art.sourceBrrOffset == 0) {
          result.programMap[16] = 16;
          continue;
        }
      }
    }
    // Same-game Arrange/ROM exports: synthetic noise-key-split rows carry no BRR offset (they hold
    // a 50 KB playback WAV). Pass them straight through to the base row's resident DIR slot instead.
    if (options.sourceGameId == options.targetDriverId && options.sourceBank != nullptr) {
      const std::size_t artIdx = options.sourceBank->articulationForProgram(program);
      const int splitIdx = options.sourceBank->noiseSplitIndexForArticulation(artIdx);
      if (splitIdx >= 0 &&
          static_cast<std::size_t>(splitIdx) < options.sourceBank->noiseKeySplits.size()) {
        const AkaoBank::NoiseKeySplit& split =
            options.sourceBank->noiseKeySplits[static_cast<std::size_t>(splitIdx)];
        if (split.baseArticulation >= 0 &&
            static_cast<std::size_t>(split.baseArticulation) <
                options.sourceBank->articulations.size()) {
          const std::uint16_t baseSlot =
              options.sourceBank->articulations[static_cast<std::size_t>(split.baseArticulation)]
                  .sourceDirSlot;
          if (baseSlot != 0xFFFFu && baseSlot < static_cast<std::uint16_t>(facts.residentSlotCount)) {
            result.programMap[program] = static_cast<int>(baseSlot);
            continue;
          }
        }
      }
    }
    SourceSample source;
    const BankResolution viaBank = resolveViaBank(options, program, &source);
    BankResolution viaSnapshot;
    if (!viaBank.resolved) {
      viaSnapshot = resolveViaSnapshotDirectory(options, imageKind, options.sourceGameId, program, &source);
    }
    if (!viaBank.resolved && !viaSnapshot.resolved) {
      ++unsourceable;
      const std::string bankWhy = viaBank.attempted ? " (" + viaBank.why + ")" : "";
      resolveDiagnostics.push_back("program " + dec(static_cast<std::size_t>(program)) + " (" + dec(notes) +
                                   " note(s)): " + (viaSnapshot.why.empty() ? viaBank.why : viaSnapshot.why) +
                                   bankWhy);
      continue;
    }
    const auto key = std::make_pair(source.offset, source.length);
    const auto existing = bySourcePayload.find(key);
    if (existing != bySourcePayload.end()) {
      // TWO PROGRAMS, ONE SAMPLE: the slot is shared, so the writer emits the same target slot for both and
      // the bytes are copied once. That is the target driver's own model (a directory entry per sample).
      plannedIndexByProgram[program] = existing->second;
      ++result.sharedSamples;
      continue;
    }
    PlannedSample sample;
    sample.source = source;
    sample.firstProgram = program;
    // THE SOURCE SLOT NUMBER, when the model's programs ARE the source game's slots (FF5/FF6/CT/RD). FF4's model
    // programs are sample ids resolved through the song's manifest, so there is no slot number to keep and
    // the report says so.
    sample.sourceSlot = (options.sourceGameId == "ff5" || options.sourceGameId == "ff6" ||
                         options.sourceGameId == "ct" || options.sourceGameId == "rd")
                            ? program
                            : -1;
    planned.push_back(std::move(sample));
    plannedIndexByProgram[program] = planned.size() - 1u;
    bySourcePayload.emplace(key, planned.size() - 1u);
  }
  if (unsourceable > 0) {
    std::string why = "sample transplant: " + dec(unsourceable) + " program(s) this sequence sounds cannot be "
                      "sourced from the supplied image, so the export would either play the target game's "
                      "samples or silence; refusing. Details:";
    for (const std::string& line : resolveDiagnostics) why += " " + line + ";";
    return fail(std::move(why));
  }

  // ---- 3. TARGET DIRECTORY SLOTS -------------------------------------------------------------------
  //
  // PRIORITY: the caller's own program map (honoured only inside the driver's addressable window), then the
  // SOURCE slot number (the identity the user's rule asks for: "at the source sample-slot numbers when
  // possible"), then the lowest free window slot. Every non-identity assignment is reported.
  std::vector<bool> taken(static_cast<std::size_t>(facts.slotCount), false);
  std::size_t remapped = 0;
  for (PlannedSample& sample : planned) {
    std::optional<int> chosen;
    const auto supplied = options.programMap.find(sample.firstProgram);
    if (supplied != options.programMap.end()) {
      const int slot = supplied->second;
      if (slot >= facts.firstSlot && slot < facts.firstSlot + facts.slotCount &&
          !taken[static_cast<std::size_t>(slot - facts.firstSlot)]) {
        chosen = slot;
      }
    }
    if (!chosen.has_value()) {
      const int identity = sample.sourceSlot >= 0 ? sample.sourceSlot : sample.firstProgram;
      if (identity >= facts.firstSlot && identity < facts.firstSlot + facts.slotCount &&
          !taken[static_cast<std::size_t>(identity - facts.firstSlot)]) {
        chosen = identity;
      }
    }
    if (!chosen.has_value()) {
      for (int slot = facts.firstSlot; slot < facts.firstSlot + facts.slotCount; ++slot) {
        if (taken[static_cast<std::size_t>(slot - facts.firstSlot)]) continue;
        chosen = slot;
        break;
      }
    }
    if (!chosen.has_value()) {
      return fail("sample transplant: this sequence sounds " + dec(planned.size()) +
                  " distinct sample(s), but " + facts.label + " addresses only " +
                  dec(static_cast<std::size_t>(facts.slotCount)) + " song sample slots (directory " +
                  dec(static_cast<std::size_t>(facts.firstSlot)) + ".." +
                  dec(static_cast<std::size_t>(facts.firstSlot + facts.slotCount - 1)) +
                  "); the remaining " +
                  dec(planned.size() - static_cast<std::size_t>(facts.slotCount)) +
                  " sample(s) have nowhere to go, so nothing was written");
    }
    sample.targetSlot = *chosen;
    taken[static_cast<std::size_t>(sample.targetSlot - facts.firstSlot)] = true;
    sample.identitySlot = sample.sourceSlot >= 0 && sample.targetSlot == sample.sourceSlot;
    if (!sample.identitySlot) ++remapped;
  }

  // ---- 4. PLACEMENT --------------------------------------------------------------------------------
  //
  // The writable region: the target's sample bank extent, minus the eight resident samples. Each copy starts
  // on a 16-byte boundary (the S-DSP's own sample alignment convention) and takes its payload length; the
  // next copy starts after it, aligned again.
  std::vector<AddressRange> free;
  {
    std::uint32_t cursor = layout->bankStart;
    for (const AddressRange& resident : layout->occupied) {
      if (resident.end <= cursor) continue;
      if (resident.start <= cursor) {
        cursor = std::max(cursor, resident.end);
        continue;
      }
      if (resident.start > cursor) free.push_back({cursor, resident.start});
      cursor = std::max(cursor, resident.end);
    }
    if (cursor < layout->stop) free.push_back({cursor, layout->stop});
  }
  std::size_t availableBytes = 0;
  for (const AddressRange& range : free) availableBytes += range.end - range.start;

  std::size_t neededBytes = 0;
  for (const PlannedSample& sample : planned) neededBytes += alignUp16(sample.source.length);
  if (neededBytes > availableBytes) {
    return fail("sample transplant: " + dec(neededBytes) + " byte(s) of source BRR do not fit the target "
                "snapshot's free ARAM: the region a sample bank may use is " + aramText(layout->bankStart) +
                ".." + aramText(layout->stop - 1u) + " (" + dec(availableBytes) + " usable byte(s) after the "
                "eight resident samples), and the echo ring at " + aramText(layout->echoBase) + " cannot be "
                "moved; refusing rather than exporting the target game's samples");
  }
  for (PlannedSample& sample : planned) {
    bool placed = false;
    for (AddressRange& range : free) {
      const std::uint32_t address = alignUp16(range.start);
      if (static_cast<std::uint64_t>(address) + sample.source.length > range.end) continue;
      sample.address = address;
      range.start = alignUp16(address + sample.source.length);
      placed = true;
      break;
    }
    if (!placed) {
      return fail("sample transplant: the target snapshot's free ARAM is too fragmented for " +
                  dec(sample.source.length) + " contiguous byte(s) at ARAM " + aramText(layout->bankStart) +
                  ".." + aramText(layout->stop - 1u) + " (" + dec(availableBytes) +
                  " byte(s) in total); refusing rather than writing a partial bank");
    }
    const std::span<const std::uint8_t> payload(options.sourceImage.data() + sample.source.offset,
                                                sample.source.length);
    const std::uint8_t endHeader = payload[payload.size() - kBrrBlockBytes];
    sample.loops = (endHeader & 2u) != 0u;
    if (sample.loops && sample.source.loopRecorded && sample.source.loopOffset > 0) {
      // THE LOOP ADDRESS IS A BRR BLOCK ADDRESS: round a recorded offset down to a whole block, which is the
      // same rule the source bank builders' own loop reads use (`docs/24` section 1.2's loop table).
      const std::uint32_t blockAligned = (sample.source.loopOffset / kBrrBlockBytes) * kBrrBlockBytes;
      sample.loopAddress = sample.address + blockAligned;
      ++result.loopsFromImage;
    } else {
      // NO RECORDED LOOP START (a cartridge record does not store one; only FF4's separate loop table, the
      // FF5/FF6 libraries and a snapshot's directory do). The END block's own loop bit still asks the
      // hardware to repeat, so the copy loops from its beginning and the report says so rather than
      // presenting a chosen offset as measured.
      sample.loopAddress = sample.address;
      ++result.loopsFromStart;
    }
  }

  // ---- 5. THE WRITE, ON A COPY, IN ONE PASS ---------------------------------------------------------
  std::vector<std::uint8_t> edited(targetBaseSpc.begin(), targetBaseSpc.end());
  const std::size_t aramBase = snes::kSpcAramOffset;
  for (const PlannedSample& sample : planned) {
    std::memcpy(edited.data() + aramBase + sample.address,
                options.sourceImage.data() + sample.source.offset, sample.source.length);
    const std::size_t entry =
        aramBase + static_cast<std::size_t>(layout->directoryBase) + 4u * static_cast<std::size_t>(sample.targetSlot);
    edited[entry] = static_cast<std::uint8_t>(sample.address & 0xFFu);
    edited[entry + 1u] = static_cast<std::uint8_t>((sample.address >> 8) & 0xFFu);
    edited[entry + 2u] = static_cast<std::uint8_t>(sample.loopAddress & 0xFFu);
    edited[entry + 3u] = static_cast<std::uint8_t>((sample.loopAddress >> 8) & 0xFFu);
  }

  // For arranged target-bank / CT / RD exports, populate per-slot tuning / envelope tables so newly
  // assigned slots do not inherit the base snapshot's `$FFFF` tuning or filler envelope bytes.
  std::size_t targetTableEntriesWritten = 0;
  if (options.writeTargetSlotTables) {
    for (const PlannedSample& sample : planned) {
      const AkaoArticulation* art = nullptr;
      if (options.sourceBank != nullptr && sample.source.bankArticulation >= 0 &&
          static_cast<std::size_t>(sample.source.bankArticulation) <
              options.sourceBank->articulations.size()) {
        art = &options.sourceBank->articulations[static_cast<std::size_t>(sample.source.bankArticulation)];
      }
      const std::uint16_t tune =
          (art != nullptr && art->hasSourceTuningWord) ? art->sourceTuningWord : 0x0000u;
      const std::uint8_t adsr1 =
          (art != nullptr && art->hasSourceAdsr) ? art->sourceAdsr1 : 0xFFu;
      const std::uint8_t adsr2 =
          (art != nullptr && art->hasSourceAdsr) ? art->sourceAdsr2 : 0xE0u;
      if (options.targetDriverId == "ff6") {
        const std::size_t tuneAt = aramBase + 0x1A00u + 2u * static_cast<std::size_t>(sample.targetSlot);
        edited[tuneAt] = static_cast<std::uint8_t>(tune & 0xFFu);
        edited[tuneAt + 1u] = static_cast<std::uint8_t>((tune >> 8) & 0xFFu);
        const std::size_t adsrAt = aramBase + 0x1A80u + 2u * static_cast<std::size_t>(sample.targetSlot);
        edited[adsrAt] = adsr1;
        edited[adsrAt + 1u] = adsr2;
        ++targetTableEntriesWritten;
      } else if (options.targetDriverId == "ff4") {
        const std::size_t tuneAt = aramBase + 0xFF00u + static_cast<std::size_t>(sample.targetSlot);
        edited[tuneAt] = static_cast<std::uint8_t>(tune & 0xFFu);
        ++targetTableEntriesWritten;
      } else if (options.targetDriverId == "ff5") {
        const std::size_t tuneAt = aramBase + 0x1A00u + 2u * static_cast<std::size_t>(sample.targetSlot);
        edited[tuneAt] = static_cast<std::uint8_t>(tune & 0xFFu);
        edited[tuneAt + 1u] = static_cast<std::uint8_t>((tune >> 8) & 0xFFu);
        if (sample.targetSlot >= 32 && sample.targetSlot <= 41) {
          const std::size_t adsrAt =
              aramBase + 0x1AC0u + 2u * static_cast<std::size_t>(sample.targetSlot - 32);
          edited[adsrAt] = adsr1;
          edited[adsrAt + 1u] = adsr2;
        }
        ++targetTableEntriesWritten;
      } else if (options.targetDriverId == "ct") {
        const std::size_t tuneAt = aramBase + 0x1F00u + 2u * static_cast<std::size_t>(sample.targetSlot);
        edited[tuneAt] = static_cast<std::uint8_t>(tune & 0xFFu);
        edited[tuneAt + 1u] = static_cast<std::uint8_t>((tune >> 8) & 0xFFu);
        const std::size_t adsrAt = aramBase + 0x1F80u + 2u * static_cast<std::size_t>(sample.targetSlot);
        edited[adsrAt] = adsr1;
        edited[adsrAt + 1u] = adsr2;
        ++targetTableEntriesWritten;
      } else if (options.targetDriverId == "rd") {
        const std::size_t tuneAt = aramBase + 0x2300u + 2u * static_cast<std::size_t>(sample.targetSlot);
        edited[tuneAt] = static_cast<std::uint8_t>(tune & 0xFFu);
        edited[tuneAt + 1u] = static_cast<std::uint8_t>((tune >> 8) & 0xFFu);
        const std::size_t adsrAt = aramBase + 0x2380u + 2u * static_cast<std::size_t>(sample.targetSlot);
        edited[adsrAt] = adsr1;
        edited[adsrAt + 1u] = adsr2;
        ++targetTableEntriesWritten;
      }
    }
  }

  // THE TARGET'S OWN SAMPLES, NOT JUST ITS BYTES. Every assignable slot the sequence did not name is pointed
  // at nothing once the base's song bank is partly overwritten: leaving a stale entry there would let a
  // program the song never writes still select one of the target game's samples (or a half-overwritten one).
  std::size_t zeroed = 0;
  for (int slot = facts.firstSlot; slot < facts.firstSlot + facts.slotCount; ++slot) {
    if (taken[static_cast<std::size_t>(slot - facts.firstSlot)]) continue;
    const std::size_t entry =
        aramBase + static_cast<std::size_t>(layout->directoryBase) + 4u * static_cast<std::size_t>(slot);
    if (edited[entry] == 0u && edited[entry + 1u] == 0u) continue;
    edited[entry] = 0u;
    edited[entry + 1u] = 0u;
    edited[entry + 2u] = 0u;
    edited[entry + 3u] = 0u;
    ++zeroed;
  }

  // HOW MUCH OF THE TARGET'S OWN BANK THE COPIES SIT ON, so the report can say the target's samples were
  // replaced rather than joined by a second library.
  std::size_t reclaimed = 0;
  for (const PlannedSample& sample : planned) {
    const AddressRange copy{sample.address, sample.address + sample.source.length};
    for (const AddressRange& target : layout->targetSamples) {
      const std::uint32_t overlapStart = std::max(copy.start, target.start);
      const std::uint32_t overlapEnd = std::min(copy.end, target.end);
      if (overlapEnd > overlapStart) reclaimed += overlapEnd - overlapStart;
    }
  }

  // ---- 6. THE REPORT -------------------------------------------------------------------------------
  result.samples.clear();
  for (const PlannedSample& sample : planned) {
    SnesTransplantSample out;
    out.program = sample.firstProgram;
    out.sourceSlot = sample.sourceSlot;
    out.targetSlot = sample.targetSlot;
    out.sourceOffset = sample.source.offset;
    out.bytes = sample.source.length;
    out.targetAddress = sample.address;
    out.loopAddress = sample.loopAddress;
    out.loopRecorded = sample.source.loopRecorded;
    out.identitySlot = sample.identitySlot;
    result.samples.push_back(out);
  }
  // EVERY sounded program gets its target slot, including the ones that share an already-copied sample, so the
  // operands the writer emits address exactly the entries this module wrote.
  for (const auto& [program, index] : plannedIndexByProgram) {
    result.programMap[program] = planned[index].targetSlot;
  }
  // The caller's own entries for programs the sequence does not sound are kept, so the writer's behaviour
  // for them is exactly what the caller asked for.
  for (const auto& [program, slot] : options.programMap) {
    if (result.programMap.count(program) == 0u) result.programMap[program] = slot;
  }

  result.bytesCopied = 0;
  for (const PlannedSample& sample : planned) result.bytesCopied += sample.source.length;
  result.slotsAssigned = planned.size();
  result.slotsZeroed = zeroed;
  result.remappedSlots = remapped;
  result.bytesReclaimed = reclaimed;

  {
    // THE LABEL SAYS WHICH CASE RAN. "same-game ROM" is the bug-3 identity half: the base snapshot is a
    // DIFFERENT song of the same game, so its bank must be replaced by the song's own used samples. A
    // cross-SNES export replaces a different game's bank. A reader of the export report must be able to tell
    // the two apart without guessing from the file name.
    const bool sameGame = options.sourceGameId == options.targetDriverId;
    std::string line = (sameGame ? "same-game ROM sample transplant: " : "cross-SNES sample transplant: ") +
                       dec(planned.size()) + " source sample(s), " +
                       dec(result.bytesCopied) + " byte(s) of ORIGINAL BRR copied verbatim (" +
                       (imageKind == ImageKind::Rom ? "cartridge" : "snapshot") +
                       " -> " + facts.label + " base at ARAM " + aramText(layout->bankStart) + ".." +
                       aramText(layout->stop - 1u) + "), " + dec(result.programMap.size()) +
                       " program(s) re-addressed, " + dec(zeroed) + " unused target slot(s) cleared, " +
                       dec(reclaimed) + " byte(s) of the target's own song bank replaced by the copies; "
                       "no sample was decoded or re-encoded";
    if (sameGame) {
      line += " (the base snapshot belongs to another song of this game, so its bank was not this song's)";
    }
    result.diagnostics.push_back(std::move(line));
  }
  if (remapped > 0) {
    std::string line = "sample transplant slots: " + dec(remapped) +
                       " sample(s) could not keep their source slot number and were remapped, so the "
                       "written program operands are the TARGET directory slots;";
    for (const PlannedSample& sample : planned) {
      if (sample.identitySlot) continue;
      line += " program " + dec(static_cast<std::size_t>(sample.firstProgram)) + " -> slot " +
              dec(static_cast<std::size_t>(sample.targetSlot));
      if (sample.sourceSlot >= 0) {
        line += " (source slot " + dec(static_cast<std::size_t>(sample.sourceSlot)) + ")";
      } else {
        line += " (the source model addresses sample ids, which are not directory slots)";
      }
      line += ";";
    }
    result.diagnostics.push_back(std::move(line));
  }
  if (result.sharedSamples > 0) {
    result.diagnostics.push_back("sample transplant: " + dec(result.sharedSamples) +
                                 " further program(s) resolve to an already-copied sample and share its "
                                 "directory slot");
  }
  if (result.loopsFromImage > 0 || result.loopsFromStart > 0) {
    result.diagnostics.push_back(
        "sample transplant loops: " + dec(result.loopsFromImage) + " loop start(s) read from the source image, " +
        dec(result.loopsFromStart) +
        " looped sample(s) whose record carries no loop address (they repeat from the sample's beginning, "
        "which the report states rather than presenting a chosen offset as measured)");
  }
  if (usage.notesBeforeAnyProgram > 0) {
    result.diagnostics.push_back(
        "sample transplant: " + dec(usage.notesBeforeAnyProgram) + " note(s) in " +
        dec(usage.tracksWithNotesBeforeProgram) +
        " track(s) sound BEFORE their track's first program change, so they play the target driver's default "
        "slot and no source sample can be placed for them");
  }
  {
    std::string line = "sample transplant: target directory window " + dec(static_cast<std::size_t>(facts.firstSlot)) +
                       ".." + dec(static_cast<std::size_t>(facts.firstSlot + facts.slotCount - 1)) + " of " +
                       facts.label + ", echo ring at " + aramText(layout->echoBase) + ", " +
                       dec(availableBytes) + " byte(s) usable for a bank";
    result.diagnostics.push_back(std::move(line));
  }
  if (targetTableEntriesWritten > 0) {
    result.diagnostics.push_back("sample transplant tables: wrote " + dec(targetTableEntriesWritten) +
                                 " per-slot tuning/envelope table entr(y/ies) for " + facts.label);
  }

  result.baseSpc = std::move(edited);
  result.error.clear();
  return result;
}

}  // namespace akseq::play
