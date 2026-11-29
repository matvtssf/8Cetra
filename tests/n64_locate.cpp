// Akao Sequencer — N64 ROM audio locator tests (N5b-SM64): synthetic SM64-shaped ROMs, refusals, scoring.
//
// SYNTHETIC ONLY for the always-run part: every ROM here is built in the test from the documented structural
// law (docs/165 §2/§10) — an ALSeqFile chain (magic 1 .ctl / 2 .tbl / 3 gMusicData with tiny entry counts),
// tiny bank records with plausible 16-byte headers, tiny decodable sequence streams, and a gBankSetsData blob
// — so CI needs no game data. No game bytes are read or written by this file.
//
// WHAT THIS PINS (docs/168 N5 acceptance 2/4, docs/167 §167.8.2):
//   1. The happy path: locateSm64Set finds the chain by STRUCTURE, refuses to trust a decoy placed before it,
//      reports the exact blob offsets/sizes/counts, and builds the same N64SetImage shape the extracted path
//      builds (AudioTables descriptor payload with the four SM64 tables, one Sequence blob per entry, ctl as
//      Soundfont, tbl as SampleBank, provenance EngineTable). The image parses back and its bytes equal the
//      ROM slices.
//   2. Validation by decode: a decoy whose sequences start with 0x90 (startchannel to an out-of-stream
//      address) instead of the mutebhv command 0xD3 is refused with both validations on; with
//      `validateSequenceFirstCommand` and `validateByDecode` turned off, the same decoy is ACCEPTED — which
//      is the deliberate-break demonstration: those checks are exactly what rejects it.
//   3. The contiguous-chain preference: on a ROM carrying a scattered-but-valid set before a contiguous one,
//      the locator picks the contiguous set (later in the file) because padding costs score.
//   4. Refusals are named: no audio at all (BadSignature "no SM64 audio set located"), ctl-only / truncated
//      tbl / truncated sequences / corrupt bank headers / wrong bank-set totals / misaligned candidate
//      (CorruptHeader or BadSignature, detail names it), an image too small, and a non-normalised dump
//      (BadSignature). A truncation sweep proves the locator is total and never over-reads.
//   5. A fixture-gated real-ROM section: with AKSEQ_N64_DIR set (CMake define or environment) it probes,
//      normalises and locates the user's real SM64 ROM READ-ONLY, prints the blob list/counts, pins the
//      measured US chain offsets (docs/165 §2.5) when the ROM is the measured build, and exits 0; without a
//      fixture the target exits 3 (CTest SKIP) AFTER running every synthetic check above.
//
// Exit codes: 0 all checks passed (and the real fixture, when present, located); 1 a check failed; 3 no
// fixture directory/ROM, CTest SKIP.

#include "akseq/codec/n64/n64_locate.h"

#include "akseq/codec/n64/mml_abi.h"
#include "akseq/codec/n64/n64_import.h"
#include "akseq/codec/n64/n64_rom.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <span>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

namespace {

namespace base = akseq::base;
namespace n64 = akseq::codec::n64;

int gChecks = 0;
int gFailures = 0;

void check(bool ok, const std::string& what) {
  ++gChecks;
  if (ok) {
    std::printf("PASS %s\n", what.c_str());
  } else {
    std::printf("FAIL %s\n", what.c_str());
    ++gFailures;
  }
}

bool sameBytes(std::span<const std::uint8_t> a, std::span<const std::uint8_t> b) {
  return a.size() == b.size() && std::equal(a.begin(), a.end(), b.begin());
}

std::uint32_t align16(std::uint32_t value) { return (value + 15u) & ~15u; }

void putU16(std::vector<std::uint8_t>& bytes, std::size_t at, std::uint16_t value) {
  bytes[at + 0] = static_cast<std::uint8_t>(value >> 8);
  bytes[at + 1] = static_cast<std::uint8_t>(value & 0xFF);
}

void putU32(std::vector<std::uint8_t>& bytes, std::size_t at, std::uint32_t value) {
  bytes[at + 0] = static_cast<std::uint8_t>(value >> 24);
  bytes[at + 1] = static_cast<std::uint8_t>((value >> 16) & 0xFF);
  bytes[at + 2] = static_cast<std::uint8_t>((value >> 8) & 0xFF);
  bytes[at + 3] = static_cast<std::uint8_t>(value & 0xFF);
}

std::uint32_t readU32(const std::vector<std::uint8_t>& bytes, std::size_t at) {
  return (static_cast<std::uint32_t>(bytes[at]) << 24) |
         (static_cast<std::uint32_t>(bytes[at + 1]) << 16) |
         (static_cast<std::uint32_t>(bytes[at + 2]) << 8) | static_cast<std::uint32_t>(bytes[at + 3]);
}

// ---- synthetic SM64-shaped blobs (tiny counts; the STRUCTURE is the real law) --------------------------

constexpr std::uint16_t kBankCount = 2;
constexpr std::uint16_t kSequenceCount = 2;
constexpr int kBankSetAssignments = 3;  // sequence 0 -> banks {0,1}, sequence 1 -> bank {0}

std::vector<std::uint8_t> makeRomHeader() {
  std::vector<std::uint8_t> header(0x40, 0);
  header[0x00] = 0x80;
  header[0x01] = 0x37;
  header[0x02] = 0x12;
  header[0x03] = 0x40;
  putU32(header, 0x04, 0x0000000Fu);      // clock rate
  putU32(header, 0x08, 0x80001000u);      // entry point
  const std::string title = "SUPER MARIO 64";
  std::memcpy(header.data() + 0x20, title.data(), title.size());
  header[0x3B] = 'N';
  header[0x3C] = 'S';
  header[0x3D] = 'M';
  header[0x3E] = 'E';
  header[0x3F] = 0;
  return header;
}

// One 32-byte .ctl bank record: the 16-byte documented header (docs/165 §10.2) + 16 bytes of record data.
std::vector<std::uint8_t> makeBankRecord(std::uint32_t numInstruments, std::uint32_t numDrums,
                                         std::uint32_t date) {
  std::vector<std::uint8_t> record(32, 0);
  putU32(record, 0, numInstruments);
  putU32(record, 4, numDrums);
  putU32(record, 8, 0);  // sharedSampleBank
  putU32(record, 12, date);
  for (std::size_t i = 16; i < record.size(); ++i) {
    record[i] = static_cast<std::uint8_t>(0x40 + i);
  }
  return record;
}

std::vector<std::uint8_t> makeCtlBlob(bool corruptBankHeader) {
  const std::uint32_t header = align16(4u + 8u * kBankCount);  // 32
  std::vector<std::uint8_t> blob(header, 0);
  putU16(blob, 0, 1);  // magic .ctl
  putU16(blob, 2, kBankCount);
  putU32(blob, 4, header);
  putU32(blob, 8, 32);
  putU32(blob, 12, header + 32);
  putU32(blob, 16, 32);
  const std::uint32_t firstInstruments = corruptBankHeader ? 0xDEADBEEFu : 1u;
  const std::vector<std::uint8_t> bank0 = makeBankRecord(firstInstruments, 0, 0x19960214);
  const std::vector<std::uint8_t> bank1 = makeBankRecord(2, 1, 0x19960215);
  blob.insert(blob.end(), bank0.begin(), bank0.end());
  blob.insert(blob.end(), bank1.begin(), bank1.end());
  return blob;
}

std::vector<std::uint8_t> makeTblBlob() {
  const std::uint32_t header = align16(4u + 8u * kBankCount);  // 32
  std::vector<std::uint8_t> blob(header + 48, 0);  // entries cover 32..80
  putU16(blob, 0, 2);                              // magic .tbl
  putU16(blob, 2, kBankCount);
  putU32(blob, 4, header);       // bank 0 at 32, 32 bytes
  putU32(blob, 8, 32);
  putU32(blob, 12, header + 32);  // bank 1 at 64, 16 bytes
  putU32(blob, 16, 16);
  for (std::size_t i = header; i < blob.size(); ++i) {
    blob[i] = static_cast<std::uint8_t>(0xA0 + (i - header));
  }
  return blob;
}

// How a synthetic sequence stream should be damaged. The two failure modes are separate on purpose so the
// tests can prove WHICH validation rejects a decoy:
//   * WrongFirstButDecodable starts 0xD5 (seq_setmutescale) + end: a legal decode, but not the mutebhv command
//     0xD3 -> only the first-command check can reject it;
//   * GoodFirstUndecodable starts correctly (0xD3 mutebhv) then has seq_startchannel 0xFFFF: a branch target
//     outside the 16-byte stream, so the N1 walker refuses it with TrackOutOfRange -> only the decode check -> only the decode check can reject it.
enum class StreamKind { Good, WrongFirstButDecodable, GoodFirstUndecodable };

std::vector<std::uint8_t> makeSequenceStream(StreamKind kind, std::uint8_t muteValue) {
  std::vector<std::uint8_t> stream(16, 0);
  switch (kind) {
    case StreamKind::WrongFirstButDecodable:
      stream[0] = 0xD5;  // seq_setmutescale (decodable, wrong first command)
      stream[1] = 0x40;
      stream[2] = 0xFF;  // seq_end
      return stream;
    case StreamKind::GoodFirstUndecodable:
      stream[0] = 0xD3;  // seq_setmutebhv: the correct first command
      stream[1] = 0x60;
      stream[2] = 0x90;  // seq_startchannel, channel 0
      stream[3] = 0xFF;  // addr 0xFFFF: outside this 16-byte stream
      stream[4] = 0xFF;
      return stream;
    case StreamKind::Good:
      break;
  }
  stream[0] = 0xD3;  // seq_setmutebhv
  stream[1] = muteValue;
  stream[2] = 0xFF;  // seq_end
  return stream;
}

std::vector<std::uint8_t> makeSequencesBlob(StreamKind firstKind) {
  const std::uint32_t header = align16(4u + 8u * kSequenceCount);  // 32
  std::vector<std::uint8_t> blob(header + 32, 0);
  putU16(blob, 0, 3);  // magic gMusicData
  putU16(blob, 2, kSequenceCount);
  putU32(blob, 4, header);        // sequence 0 at 32, 16 bytes
  putU32(blob, 8, 16);
  putU32(blob, 12, header + 16);  // sequence 1 at 48, 16 bytes
  putU32(blob, 16, 16);
  const std::vector<std::uint8_t> first = makeSequenceStream(firstKind, 0x60);
  const std::vector<std::uint8_t> second = makeSequenceStream(StreamKind::Good, 0x40);
  std::copy(first.begin(), first.end(), blob.begin() + header);
  std::copy(second.begin(), second.end(), blob.begin() + header + 16);
  return blob;
}

// gBankSetsData: 2 u16 offsets (table first, records strictly ascending) then {u8 count; u8 ids[count]},
// zero-padded to 16 bytes exactly as the decomp's own writer does.
std::vector<std::uint8_t> makeBankSetsBlob() {
  const std::uint32_t tableBytes = 2u * kSequenceCount;  // 4
  const std::uint32_t record0 = tableBytes;              // count 2
  const std::uint32_t record1 = record0 + 1 + 2;        // count 1
  const std::uint32_t maxEnd = record1 + 1 + 1;
  const std::uint32_t size = align16(maxEnd);
  std::vector<std::uint8_t> blob(size, 0);
  putU16(blob, 0, static_cast<std::uint16_t>(record0));
  putU16(blob, 2, static_cast<std::uint16_t>(record1));
  blob[record0] = 2;
  blob[record0 + 1] = 0;
  blob[record0 + 2] = 1;
  blob[record1] = 1;
  blob[record1 + 1] = 0;
  return blob;
}

struct Blocks {
  std::vector<std::uint8_t> ctl;
  std::vector<std::uint8_t> tbl;
  std::vector<std::uint8_t> sequences;
  std::vector<std::uint8_t> bankSets;
};

Blocks makeBlocks(StreamKind firstKind, bool corruptBankHeader, bool corruptBankSets) {
  Blocks blocks;
  blocks.ctl = makeCtlBlob(corruptBankHeader);
  blocks.tbl = makeTblBlob();
  blocks.sequences = makeSequencesBlob(firstKind);
  blocks.bankSets = makeBankSetsBlob();
  if (corruptBankSets) {
    blocks.bankSets[0] = 0x00;  // first record offset no longer equals the 4-byte table start
    blocks.bankSets[1] = 0x02;
  }
  return blocks;
}

struct PlacedSet {
  std::vector<std::uint8_t> rom;
  std::uint32_t ctlOffset = 0;
  std::uint32_t tblOffset = 0;
  std::uint32_t sequenceOffset = 0;
  std::uint32_t bankSetsOffset = 0;
  std::uint32_t ctlSize = 0;
  std::uint32_t tblSize = 0;
  std::uint32_t sequencesSize = 0;
  std::uint32_t bankSetsSize = 0;
};

// Lay one complete set at `at`: [ctl][ctlPad][tbl][tblPad][sequences][bankSets], with the ROM header at 0.
PlacedSet placeSet(std::uint32_t at, const Blocks& blocks, std::uint32_t ctlPad, std::uint32_t tblPad) {
  PlacedSet placed;
  const std::uint32_t ctlAt = at;
  const std::uint32_t tblAt = ctlAt + static_cast<std::uint32_t>(blocks.ctl.size()) + ctlPad;
  const std::uint32_t sequencesAt = tblAt + static_cast<std::uint32_t>(blocks.tbl.size()) + tblPad;
  const std::uint32_t bankSetsAt = sequencesAt + static_cast<std::uint32_t>(blocks.sequences.size());
  const std::size_t total =
      static_cast<std::size_t>(bankSetsAt) + blocks.bankSets.size() + 0x40;  // trailing ROM tail
  placed.rom.assign(total, 0);
  const std::vector<std::uint8_t> header = makeRomHeader();
  std::copy(header.begin(), header.end(), placed.rom.begin());
  std::copy(blocks.ctl.begin(), blocks.ctl.end(), placed.rom.begin() + ctlAt);
  std::copy(blocks.tbl.begin(), blocks.tbl.end(), placed.rom.begin() + tblAt);
  std::copy(blocks.sequences.begin(), blocks.sequences.end(), placed.rom.begin() + sequencesAt);
  std::copy(blocks.bankSets.begin(), blocks.bankSets.end(), placed.rom.begin() + bankSetsAt);
  placed.ctlOffset = ctlAt;
  placed.tblOffset = tblAt;
  placed.sequenceOffset = sequencesAt;
  placed.bankSetsOffset = bankSetsAt;
  placed.ctlSize = static_cast<std::uint32_t>(blocks.ctl.size()) + ctlPad;
  placed.tblSize = static_cast<std::uint32_t>(blocks.tbl.size()) + tblPad;
  placed.sequencesSize = static_cast<std::uint32_t>(blocks.sequences.size());
  placed.bankSetsSize = static_cast<std::uint32_t>(blocks.bankSets.size());
  return placed;
}

// Same as placeSet but inserts a complete decoy set before the real one (decoy at 0x100, real at 0x400).
PlacedSet placeDecoyAndReal(const Blocks& decoyBlocks, const Blocks& realBlocks) {
  const PlacedSet decoy = placeSet(0x100, decoyBlocks, 0, 0);
  const PlacedSet real = placeSet(0x400, realBlocks, 0, 0);
  PlacedSet placed;
  placed.rom.assign(std::max(decoy.rom.size(), real.rom.size()) + 0x40, 0);
  std::copy(decoy.rom.begin(), decoy.rom.end(), placed.rom.begin());
  std::copy(real.rom.begin(), real.rom.end(), placed.rom.begin());  // header + decoy already identical
  std::copy(decoyBlocks.ctl.begin(), decoyBlocks.ctl.end(), placed.rom.begin() + decoy.ctlOffset);
  std::copy(decoyBlocks.tbl.begin(), decoyBlocks.tbl.end(), placed.rom.begin() + decoy.tblOffset);
  std::copy(decoyBlocks.sequences.begin(), decoyBlocks.sequences.end(),
            placed.rom.begin() + decoy.sequenceOffset);
  std::copy(decoyBlocks.bankSets.begin(), decoyBlocks.bankSets.end(),
            placed.rom.begin() + decoy.bankSetsOffset);
  std::copy(realBlocks.ctl.begin(), realBlocks.ctl.end(), placed.rom.begin() + real.ctlOffset);
  std::copy(realBlocks.tbl.begin(), realBlocks.tbl.end(), placed.rom.begin() + real.tblOffset);
  std::copy(realBlocks.sequences.begin(), realBlocks.sequences.end(),
            placed.rom.begin() + real.sequenceOffset);
  std::copy(realBlocks.bankSets.begin(), realBlocks.bankSets.end(),
            placed.rom.begin() + real.bankSetsOffset);
  placed.ctlOffset = real.ctlOffset;
  placed.tblOffset = real.tblOffset;
  placed.sequenceOffset = real.sequenceOffset;
  placed.bankSetsOffset = real.bankSetsOffset;
  placed.ctlSize = real.ctlSize;
  placed.tblSize = real.tblSize;
  placed.sequencesSize = real.sequencesSize;
  placed.bankSetsSize = real.bankSetsSize;
  return placed;
}

n64::N64Sm64LocateOptions syntheticOptions() {
  n64::N64Sm64LocateOptions options;
  options.bankTableEntries = static_cast<int>(kBankCount);
  options.sequenceTableEntries = static_cast<int>(kSequenceCount);
  options.bankSetAssignments = kBankSetAssignments;
  options.allowVariableCounts = false;
  return options;
}

// ---- assertion helpers --------------------------------------------------------------------------------

void expectRefusal(const std::string& what, const base::Result<n64::N64SetImage>& result,
                   base::Code expectedCode, const char* detailPart) {
  ++gChecks;
  const bool ok = !result.ok() && result.error.code == expectedCode &&
                  result.error.detail.find(detailPart) != std::string::npos;
  if (ok) {
    std::printf("PASS %s\n", what.c_str());
    return;
  }
  std::printf("FAIL %s: expected %s containing '%s', got %s '%s'\n", what.c_str(),
              base::codeName(expectedCode), detailPart, base::codeName(result.error.code),
              result.error.detail.c_str());
  ++gFailures;
}

void checkLocatedShape(const PlacedSet& placed, const n64::N64Sm64LocatedBlobs& located,
                       const std::string& label) {
  check(located.ctlOffset == placed.ctlOffset && located.ctlSize == placed.ctlSize,
        label + ": ctl offset/size " + std::to_string(located.ctlOffset) + "/" +
            std::to_string(located.ctlSize));
  check(located.tblOffset == placed.tblOffset && located.tblSize == placed.tblSize,
        label + ": tbl offset/size " + std::to_string(located.tblOffset) + "/" +
            std::to_string(located.tblSize));
  check(located.sequenceTableOffset == placed.sequenceOffset &&
            located.sequenceTableSize == placed.sequencesSize,
        label + ": sequence table offset/size");
  check(located.bankSetsOffset == placed.bankSetsOffset &&
            located.bankSetsSize == placed.bankSetsSize,
        label + ": bank-sets offset/size");
  check(located.bankCount == static_cast<int>(kBankCount) &&
            located.sequenceCount == static_cast<int>(kSequenceCount) &&
            located.bankSetAssignments == kBankSetAssignments,
        label + ": located counts 2 banks / 2 sequences / 3 assignments");
  check(located.ctlPadding == 0 && located.tblPadding == 0 && located.contiguousChain,
        label + ": contiguous chain with zero padding");
  check(located.score > 0, label + ": candidate score is positive");
}

// ---- synthetic happy path -----------------------------------------------------------------------------

void testHappyPath() {
  const PlacedSet placed = placeSet(0x400, makeBlocks(StreamKind::Good, false, false), 0, 0);
  const n64::N64Sm64LocateOptions options = syntheticOptions();
  std::string detail;
  n64::N64Sm64LocatedBlobs located;
  const auto result = n64::locateSm64Set(placed.rom, options, &detail, &located);
  if (!result.ok()) {
    check(false, "happy path: locate refused (" + std::string(base::codeName(result.error.code)) + ": " +
                     result.error.detail + ")");
    return;
  }
  check(result.ok(), "happy path: synthetic SM64-shaped ROM locates");
  checkLocatedShape(placed, located, "happy path");
  const n64::N64SetImage& image = result.value;
  check(image.abiHint == n64::MmlAbiId::Sm64, "happy path: set abi hint is Sm64");
  check(image.blobCount(n64::N64BlobKind::AudioTables) == 1 &&
            image.blobCount(n64::N64BlobKind::Sequence) == 2 &&
            image.blobCount(n64::N64BlobKind::Soundfont) == 1 &&
            image.blobCount(n64::N64BlobKind::SampleBank) == 1 &&
            image.blobCount(n64::N64BlobKind::EngineTable) == 1u,
        "happy path: set carries AudioTables x1, Sequence x2, Soundfont x1, SampleBank x1, EngineTable x1");
  check(sameBytes(image.blob(n64::N64BlobKind::Soundfont),
                  std::span<const std::uint8_t>(placed.rom.data() + placed.ctlOffset, placed.ctlSize)),
        "happy path: Soundfont blob is the located .ctl bytes");
  check(sameBytes(image.blob(n64::N64BlobKind::SampleBank),
                  std::span<const std::uint8_t>(placed.rom.data() + placed.tblOffset, placed.tblSize)),
        "happy path: SampleBank blob is the located .tbl bytes");
  {
    const std::span<const std::uint8_t> sequence0 = image.blob(n64::N64BlobKind::Sequence, 0);
    const std::vector<std::uint8_t> expected = makeSequencesBlob(StreamKind::Good);
    check(sameBytes(sequence0, std::span<const std::uint8_t>(expected.data() + 32, 16)),
          "happy path: Sequence blob 0 is gMusicData entry 0's bytes");
    const std::span<const std::uint8_t> sequence1 = image.blob(n64::N64BlobKind::Sequence, 1);
    check(sameBytes(sequence1, std::span<const std::uint8_t>(expected.data() + 48, 16)),
          "happy path: Sequence blob 1 is gMusicData entry 1's bytes");
  }
  check(detail.find("layout=sm64") != std::string::npos &&
            detail.find("source=rom") != std::string::npos &&
            detail.find("sequence_decode=decoded 2/2") != std::string::npos &&
            detail.find("chain=contiguous") != std::string::npos &&
            detail.find("bank_sets=") != std::string::npos,
        "happy path: report carries layout/source/decode/chain/bank-sets lines");
  check(image.locatorNote == detail, "happy path: image locatorNote is the same report");
  check(image.sourceName.find("SUPER MARIO 64") != std::string::npos,
        "happy path: source name carries the header title");

  // The descriptor payload: four SM64 tables with the ALSeqFile records and the raw bank-set bytes.
  const auto tables = n64::parseAudioTables(image.blob(n64::N64BlobKind::AudioTables));
  if (!tables.ok()) {
    check(false, "happy path: AudioTables blob does not parse (" + tables.error.detail + ")");
  } else {
    const std::vector<n64::N64DescriptorTable>& parsed = tables.value;
    const bool kindsOk = parsed.size() == 4 && parsed[0].kind == n64::N64DescriptorKind::Sm64CtlTable &&
                         parsed[1].kind == n64::N64DescriptorKind::Sm64TblTable &&
                         parsed[2].kind == n64::N64DescriptorKind::Sm64SequenceTable &&
                         parsed[3].kind == n64::N64DescriptorKind::Sm64BankSets;
    check(kindsOk, "happy path: descriptor tables are Sm64CtlTable/Sm64TblTable/Sm64SequenceTable/"
                   "Sm64BankSets");
    if (kindsOk) {
      check(parsed[0].entries.size() == 2u && parsed[1].entries.size() == 2u &&
                parsed[2].entries.size() == 2u,
            "happy path: descriptor record counts are 2/2/2");
      check(parsed[3].entries.empty() && parsed[3].aux.size() == placed.bankSetsSize,
            "happy path: Sm64BankSets table carries the raw bank-set bytes as aux");
      check(parsed[0].entries[0].romAddr == 32u && parsed[0].entries[0].size == 32u &&
                parsed[2].entries[0].romAddr == 32u && parsed[2].entries[0].size == 16u,
            "happy path: descriptor records carry the ALSeqFile pair verbatim");
    }
  }

  // The image is a valid N64S envelope that parses back with the same blob layout.
  const auto reparsed = n64::parseSetImage(image.bytes);
  check(reparsed.ok() && reparsed.value.abiHint == n64::MmlAbiId::Sm64 &&
            reparsed.value.blobCount(n64::N64BlobKind::Sequence) == 2u,
        "happy path: built set image parses back (N64S envelope, abi Sm64, 2 sequences)");

  // Determinism: same bytes in, identical image bytes out.
  const auto second = n64::locateSm64Set(placed.rom, options, nullptr, nullptr);
  check(second.ok() && second.value.bytes == image.bytes,
        "happy path: two locates of the same ROM build byte-identical images");
}

// ---- decoy tests --------------------------------------------------------------------------------------

void testDecoys() {
  // Decoy set A: decodable streams whose first command is 0xD5 (setmutescale) instead of the mutebhv 0xD3,
  // placed BEFORE the real set. Only the FIRST-COMMAND check can reject this one, so it is the specific
  // deliberate-break witness for that check.
  {
    const PlacedSet placed = placeDecoyAndReal(
        makeBlocks(StreamKind::WrongFirstButDecodable, false, false),
        makeBlocks(StreamKind::Good, false, false));
    const n64::N64Sm64LocateOptions options = syntheticOptions();
    n64::N64Sm64LocatedBlobs located;
    const auto result = n64::locateSm64Set(placed.rom, options, nullptr, &located);
    check(result.ok() && located.ctlOffset == placed.ctlOffset,
          "decoy: a decodable wrong-first-command decoy set is rejected; the real set is located");
    n64::N64Sm64LocateOptions firstCommandOff = options;
    firstCommandOff.validateSequenceFirstCommand = false;
    n64::N64Sm64LocatedBlobs unlocked;
    const auto accepted = n64::locateSm64Set(placed.rom, firstCommandOff, nullptr, &unlocked);
    check(accepted.ok() && unlocked.ctlOffset == 0x100,
          "decoy break: with the first-command check off the decodable decoy at 0x100 IS accepted (that check "
          "is what rejects it)");
  }
  // Decoy set B: streams that start 0x90 with an out-of-stream branch target (0xFFFF), placed BEFORE the real
  // set. Only the DECODE check can reject this one; sequence 0 of a set must decode.
  {
    const PlacedSet placed = placeDecoyAndReal(
        makeBlocks(StreamKind::GoodFirstUndecodable, false, false),
        makeBlocks(StreamKind::Good, false, false));
    const n64::N64Sm64LocateOptions options = syntheticOptions();
    n64::N64Sm64LocatedBlobs located;
    const auto result = n64::locateSm64Set(placed.rom, options, nullptr, &located);
    check(result.ok() && located.ctlOffset == placed.ctlOffset,
          "decoy: an undecodable decoy set is rejected by the decode validation; the real set is located");
    n64::N64Sm64LocateOptions decodeOff = options;
    decodeOff.validateByDecode = false;
    n64::N64Sm64LocatedBlobs unlocked;
    const auto accepted = n64::locateSm64Set(placed.rom, decodeOff, nullptr, &unlocked);
    check(accepted.ok() && unlocked.ctlOffset == 0x100,
          "decoy break: with the decode check off the undecodable decoy at 0x100 IS accepted (that check is "
          "what rejects it)");
  }
  // A decoy set whose .ctl first bank header is implausible, placed before the real set: rejected by the
  // bank-record-header validation.
  {
    const PlacedSet placed = placeDecoyAndReal(makeBlocks(StreamKind::Good, true, false),
                                               makeBlocks(StreamKind::Good, false, false));
    const n64::N64Sm64LocateOptions options = syntheticOptions();
    n64::N64Sm64LocatedBlobs located;
    const auto result = n64::locateSm64Set(placed.rom, options, nullptr, &located);
    check(result.ok() && located.ctlOffset == placed.ctlOffset,
          "decoy: an implausible bank-record header rejects the decoy .ctl; the real set is located");
  }
}

// ---- contiguous-chain preference ----------------------------------------------------------------------

void testChainPreference() {
  // A scattered but structurally valid set first, a contiguous set later: the contiguous chain must win
  // because padding costs score (the "prefer the contiguous-blob law" rule of docs/167 §167.8.2).
  const PlacedSet scatteredSet = placeSet(0x100, makeBlocks(StreamKind::Good, false, false), 0x80, 0x40);
  const PlacedSet contiguousSet = placeSet(0x500, makeBlocks(StreamKind::Good, false, false), 0, 0);
  PlacedSet placed;
  placed.rom.assign(std::max(scatteredSet.rom.size(), contiguousSet.rom.size()) + 0x40, 0);
  for (const PlacedSet* source : {&scatteredSet, &contiguousSet}) {
    std::copy(source->rom.begin(), source->rom.end(), placed.rom.begin());
  }
  const Blocks blocks = makeBlocks(StreamKind::Good, false, false);
  std::copy(blocks.ctl.begin(), blocks.ctl.end(), placed.rom.begin() + scatteredSet.ctlOffset);
  std::copy(blocks.tbl.begin(), blocks.tbl.end(), placed.rom.begin() + scatteredSet.tblOffset);
  std::copy(blocks.sequences.begin(), blocks.sequences.end(),
            placed.rom.begin() + scatteredSet.sequenceOffset);
  std::copy(blocks.bankSets.begin(), blocks.bankSets.end(),
            placed.rom.begin() + scatteredSet.bankSetsOffset);
  std::copy(blocks.ctl.begin(), blocks.ctl.end(), placed.rom.begin() + contiguousSet.ctlOffset);
  std::copy(blocks.tbl.begin(), blocks.tbl.end(), placed.rom.begin() + contiguousSet.tblOffset);
  std::copy(blocks.sequences.begin(), blocks.sequences.end(),
            placed.rom.begin() + contiguousSet.sequenceOffset);
  std::copy(blocks.bankSets.begin(), blocks.bankSets.end(),
            placed.rom.begin() + contiguousSet.bankSetsOffset);
  placed.ctlOffset = contiguousSet.ctlOffset;
  placed.ctlSize = contiguousSet.ctlSize;
  placed.tblOffset = contiguousSet.tblOffset;
  placed.tblSize = contiguousSet.tblSize;
  placed.sequenceOffset = contiguousSet.sequenceOffset;
  placed.sequencesSize = contiguousSet.sequencesSize;
  placed.bankSetsOffset = contiguousSet.bankSetsOffset;
  placed.bankSetsSize = contiguousSet.bankSetsSize;

  const n64::N64Sm64LocateOptions options = syntheticOptions();
  n64::N64Sm64LocatedBlobs located;
  const auto result = n64::locateSm64Set(placed.rom, options, nullptr, &located);
  check(result.ok() && located.ctlOffset == contiguousSet.ctlOffset &&
            located.ctlPadding == 0 && located.tblPadding == 0,
        "chain preference: the later contiguous set outranks the earlier scattered set");

  // A set whose padding exceeds the bound cannot be completed: the same ROM with a large pad refuses.
  const PlacedSet tooFar = placeSet(0x400, makeBlocks(StreamKind::Good, false, false), 0x200, 0);
  const auto refused = n64::locateSm64Set(tooFar.rom, options, nullptr, nullptr);
  check(!refused.ok() && refused.error.detail.find("no SM64 audio set located") != std::string::npos,
        "chain preference: padding beyond maxBlobPadding refuses (no complete validated set)");
  // Raising the bound accepts it, with the padding reported.
  n64::N64Sm64LocateOptions wide = options;
  wide.maxBlobPadding = 0x400;
  n64::N64Sm64LocatedBlobs wideLocated;
  const auto accepted = n64::locateSm64Set(tooFar.rom, wide, nullptr, &wideLocated);
  check(accepted.ok() && wideLocated.ctlPadding == 0x200,
        "chain preference: a raised maxBlobPadding accepts the padded set and reports the pad");
}

// ---- refusals -----------------------------------------------------------------------------------------

void testRefusals() {
  const n64::N64Sm64LocateOptions options = syntheticOptions();
  const PlacedSet good = placeSet(0x400, makeBlocks(StreamKind::Good, false, false), 0, 0);

  // Not an N64 image / too small.
  {
    const auto empty = n64::locateSm64Set({}, options, nullptr, nullptr);
    expectRefusal("refusal: empty image -> TooSmall", empty, base::Code::TooSmall,
                                    "cartridge header");
    const std::vector<std::uint8_t> four = {0x80, 0x37, 0x12, 0x40};
    const auto tiny = n64::locateSm64Set(four, options, nullptr, nullptr);
    expectRefusal("refusal: 4-byte image -> TooSmall", tiny, base::Code::TooSmall,
                                    "cartridge header");
    std::vector<std::uint8_t> swapped = good.rom;
    for (std::size_t i = 0; i + 1 < swapped.size(); i += 2) std::swap(swapped[i], swapped[i + 1]);
    const auto notNormalised = n64::locateSm64Set(swapped, options, nullptr, nullptr);
    expectRefusal("refusal: a .v64-order image is refused (normalise first)",
                                    notNormalised, base::Code::BadSignature, "not a normalised .z64");
  }

  // Nothing that looks like the audio chain.
  {
    std::vector<std::uint8_t> blank = makeRomHeader();
    blank.resize(0x1000, 0);
    const auto noAudio = n64::locateSm64Set(blank, options, nullptr, nullptr);
    expectRefusal("refusal: no audio chain -> BadSignature named",
                                    noAudio, base::Code::BadSignature, "no SM64 audio set located");
  }

  // Only a .ctl: no complete set.
  {
    std::vector<std::uint8_t> ctlOnly = makeRomHeader();
    ctlOnly.resize(0x400, 0);
    const Blocks blocks = makeBlocks(StreamKind::Good, false, false);
    ctlOnly.resize(0x400 + blocks.ctl.size(), 0);
    std::copy(blocks.ctl.begin(), blocks.ctl.end(), ctlOnly.begin() + 0x400);
    const auto result = n64::locateSm64Set(ctlOnly, options, nullptr, nullptr);
    expectRefusal("refusal: .ctl without .tbl/gMusicData -> CorruptHeader named",
                                    result, base::Code::CorruptHeader, "no SM64 audio set located");
  }

  // A corrupted bank header in the only candidate .ctl (its .tbl/gMusicData still validate, so the refusal
  // names the incomplete set rather than claiming the image is not SM64 at all).
  {
    const PlacedSet corrupt = placeSet(0x400, makeBlocks(StreamKind::Good, true, false), 0, 0);
    const auto result = n64::locateSm64Set(corrupt.rom, options, nullptr, nullptr);
    expectRefusal("refusal: implausible bank-record header -> no complete set",
                                    result, base::Code::CorruptHeader, "no SM64 audio set located");
  }

  // A corrupted bank-sets blob: the ctl/tbl/sequence tables validate but the set cannot complete.
  {
    const PlacedSet corrupt = placeSet(0x400, makeBlocks(StreamKind::Good, false, true), 0, 0);
    const auto result = n64::locateSm64Set(corrupt.rom, options, nullptr, nullptr);
    expectRefusal("refusal: bad gBankSetsData -> CorruptHeader naming the bank sets",
                                    result, base::Code::CorruptHeader, "bank sets");
  }

  // Truncations: every cut before the set is complete must refuse by name (never a half set, never an
  // over-read). The sweep is the totality check.
  {
    const std::size_t cuts[] = {0x10,   0x40,   0x80,            0x100,  0x200,
                                static_cast<std::size_t>(good.ctlOffset) + 8,
                                static_cast<std::size_t>(good.tblOffset) + 16,
                                static_cast<std::size_t>(good.sequenceOffset) + 8,
                                static_cast<std::size_t>(good.bankSetsOffset) + 8};
    bool allRefused = true;
    for (const std::size_t cut : cuts) {
      if (cut >= good.rom.size()) continue;
      const std::vector<std::uint8_t> truncated(good.rom.begin(),
                                                good.rom.begin() + static_cast<std::ptrdiff_t>(cut));
      const auto result = n64::locateSm64Set(truncated, options, nullptr, nullptr);
      if (result.ok()) allRefused = false;
    }
    check(allRefused, "refusal: a truncation sweep (10 cuts) never returns a half set or over-reads");
  }

  // A misaligned candidate start: the scan requires the 16-aligned ALSeqFile arrays.
  {
    const PlacedSet misaligned = placeSet(0x408, makeBlocks(StreamKind::Good, false, false), 0, 0);
    const auto result = n64::locateSm64Set(misaligned.rom, options, nullptr, nullptr);
    expectRefusal("refusal: a set whose arrays are not 16-aligned is not located",
                                    result, base::Code::BadSignature, "no SM64 audio set located");
  }

  // A misaligned record inside a candidate: the envelope rejects it, so no complete set exists.
  {
    std::vector<std::uint8_t> mutated = good.rom;
    // .ctl entry 1 starts at blob+12; add 8 to its stored offset (big-endian field at ctl+12).
    const std::uint32_t entry1 = readU32(mutated, static_cast<std::size_t>(good.ctlOffset) + 12);
    putU32(mutated, static_cast<std::size_t>(good.ctlOffset) + 12, entry1 + 8);
    const auto result = n64::locateSm64Set(mutated, options, nullptr, nullptr);
    expectRefusal("refusal: a non-16-aligned record offset rejects the .ctl candidate",
                                    result, base::Code::CorruptHeader, "no SM64 audio set located");
  }

  // Expected counts are enforced by the options (a wrong count finds nothing).
  {
    n64::N64Sm64LocateOptions wrongCounts = options;
    wrongCounts.bankTableEntries = static_cast<int>(kBankCount) + 1;
    const auto result = n64::locateSm64Set(good.rom, wrongCounts, nullptr, nullptr);
    expectRefusal("refusal: a wrong expected bank count finds no .ctl candidate",
                                    result, base::Code::CorruptHeader, "no SM64 audio set located");
  }

  // Truncated sequences blob specifically: the .ctl/.tbl locate but gMusicData is cut.
  {
    const std::vector<std::uint8_t> truncated(
        good.rom.begin(),
        good.rom.begin() + static_cast<std::ptrdiff_t>(good.sequenceOffset + 8));
    const auto result = n64::locateSm64Set(truncated, options, nullptr, nullptr);
    expectRefusal("refusal: gMusicData cut inside its header -> CorruptHeader named",
                                    result, base::Code::CorruptHeader, "no SM64 audio set located");
  }
}

void testVariableCountFallback() {
  // Structural variable-count fallback: default options (38/35/46) locate an unknown-title cartridge
  // carrying non-SM64 counts (4 banks, 3 sequences, 4 assignments) without hardcoded count gatekeeping.
  constexpr std::uint16_t banks = 4;
  constexpr std::uint16_t seqs = 3;
  const std::uint32_t bankHeaderBytes = align16(4u + 8u * banks);  // 4 + 32 = 36 -> 48
  const std::uint32_t seqHeaderBytes = align16(4u + 8u * seqs);    // 4 + 24 = 28 -> 32

  std::vector<std::uint8_t> ctl(bankHeaderBytes, 0);
  putU16(ctl, 0, 1);
  putU16(ctl, 2, banks);
  for (std::uint32_t i = 0; i < banks; ++i) {
    putU32(ctl, 4 + 8 * i, bankHeaderBytes + 32 * i);
    putU32(ctl, 8 + 8 * i, 32);
    const std::vector<std::uint8_t> rec = makeBankRecord(i + 1, 0, 0x19970301u + i);
    ctl.insert(ctl.end(), rec.begin(), rec.end());
  }

  std::vector<std::uint8_t> tbl(bankHeaderBytes + banks * 16, 0);
  putU16(tbl, 0, 2);
  putU16(tbl, 2, banks);
  for (std::uint32_t i = 0; i < banks; ++i) {
    putU32(tbl, 4 + 8 * i, bankHeaderBytes + 16 * i);
    putU32(tbl, 8 + 8 * i, 16);
  }

  std::vector<std::uint8_t> sequences(seqHeaderBytes + seqs * 16, 0);
  putU16(sequences, 0, 3);
  putU16(sequences, 2, seqs);
  for (std::uint32_t i = 0; i < seqs; ++i) {
    putU32(sequences, 4 + 8 * i, seqHeaderBytes + 16 * i);
    putU32(sequences, 8 + 8 * i, 16);
    const std::vector<std::uint8_t> stream = makeSequenceStream(StreamKind::Good, static_cast<std::uint8_t>(0x60 + i));
    std::copy(stream.begin(), stream.end(), sequences.begin() + seqHeaderBytes + 16 * i);
  }

  const std::uint32_t tblBytes = 2u * seqs;
  const std::uint32_t r0 = tblBytes;
  const std::uint32_t r1 = r0 + 3;  // count 2 + 2 ids
  const std::uint32_t r2 = r1 + 2;  // count 1 + 1 id
  const std::uint32_t bsSize = align16(r2 + 2);
  std::vector<std::uint8_t> bankSets(bsSize, 0);
  putU16(bankSets, 0, static_cast<std::uint16_t>(r0));
  putU16(bankSets, 2, static_cast<std::uint16_t>(r1));
  putU16(bankSets, 4, static_cast<std::uint16_t>(r2));
  bankSets[r0] = 2; bankSets[r0 + 1] = 0; bankSets[r0 + 2] = 1;
  bankSets[r1] = 1; bankSets[r1 + 1] = 2;
  bankSets[r2] = 1; bankSets[r2 + 1] = 3;

  const PlacedSet placed = placeSet(0x400, Blocks{ctl, tbl, sequences, bankSets}, 0, 0);
  std::vector<std::uint8_t> rom = placed.rom;
  std::fill(rom.begin() + 0x20, rom.begin() + 0x34, ' ');
  const std::string customTitle = "JOEBLOW 64";
  std::memcpy(rom.data() + 0x20, customTitle.data(), customTitle.size());
  rom[0x3B] = 'N'; rom[0x3C] = 'J'; rom[0x3D] = 'B'; rom[0x3E] = 'E';

  std::string detail;
  n64::N64Sm64LocatedBlobs located;
  const auto result = n64::locateSm64Set(rom, n64::N64Sm64LocateOptions{}, &detail, &located);
  check(result.ok(), "variable-count fallback: default options locate a 4-bank / 3-sequence EAD ROM");
  if (result.ok()) {
    check(located.bankCount == 4 && located.sequenceCount == 3 && located.bankSetAssignments == 4,
          "variable-count fallback: located counts match 4 banks / 3 sequences / 4 assignments");
    check(detail.find("table_counts=structural_variable_fallback") != std::string::npos,
          "variable-count fallback: provenance reports structural_variable_fallback");
  }
}

// ---- the fixture-gated real-ROM section ---------------------------------------------------------------

std::string environmentValue(const char* name) {
#ifdef _MSC_VER
  char* value = nullptr;
  std::size_t length = 0;
  if (_dupenv_s(&value, &length, name) != 0 || value == nullptr) return {};
  std::string text(value);
  std::free(value);
  return text;
#else
  const char* value = std::getenv(name);
  return value == nullptr ? std::string() : std::string(value);
#endif
}

std::string fixtureDirectory() {
#ifdef AKSEQ_N64_DIR
  return AKSEQ_N64_DIR;
#else
  return environmentValue("AKSEQ_N64_DIR");
#endif
}

std::vector<std::string> romFilesIn(const std::string& directory) {
  std::vector<std::string> files;
  std::error_code error;
  const std::filesystem::path root(directory);
  if (!std::filesystem::is_directory(root, error) || error) return files;
  const auto collect = [&files](const std::filesystem::path& dir) {
    std::error_code inner;
    for (std::filesystem::directory_iterator it(dir, inner), end; !inner && it != end;
         it.increment(inner)) {
      if (!it->is_regular_file(inner)) continue;
      const std::string extension = it->path().extension().string();
      if (extension == ".z64" || extension == ".v64" || extension == ".n64") {
        files.push_back(it->path().string());
      }
    }
  };
  collect(root);
  if (files.empty()) {
    const std::filesystem::path nested = root / "Mario64N64";
    if (std::filesystem::is_directory(nested, error) && !error) collect(nested);
  }
  std::sort(files.begin(), files.end());
  return files;
}

std::vector<std::uint8_t> readWholeFile(const std::string& path) {
  std::ifstream input(path, std::ios::binary | std::ios::ate);
  if (!input) return {};
  const std::streamoff size = input.tellg();
  if (size <= 0 || size > 64 * 1024 * 1024) return {};
  std::vector<std::uint8_t> bytes(static_cast<std::size_t>(size));
  input.seekg(0);
  input.read(reinterpret_cast<char*>(bytes.data()), static_cast<std::streamsize>(size));
  return input ? bytes : std::vector<std::uint8_t>{};
}

int runRealRomSection() {
  const std::string directory = fixtureDirectory();
  if (directory.empty()) {
    std::printf("SKIP real-ROM: AKSEQ_N64_DIR is not set\n");
    return 3;
  }
  const std::vector<std::string> files = romFilesIn(directory);
  if (files.empty()) {
    std::printf("SKIP real-ROM: no .z64/.v64/.n64 under %s\n", directory.c_str());
    return 3;
  }
  bool locatedAny = false;
  for (const std::string& path : files) {
    const std::vector<std::uint8_t> raw = readWholeFile(path);
    if (raw.empty()) {
      std::printf("SKIP real-ROM: %s is empty or larger than 64 MiB\n", path.c_str());
      continue;
    }
    const n64::N64RomProbe probe = n64::probeN64Rom(raw);
    if (probe.order == n64::N64RomOrder::Unknown) {
      std::printf("SKIP real-ROM: %s is not an N64 image\n", path.c_str());
      continue;
    }
    const std::vector<std::uint8_t> normalised = n64::normaliseN64Rom(raw, probe.order);
    const n64::N64Sm64LocateOptions options;  // the measured US structural expectations
    std::string detail;
    n64::N64Sm64LocatedBlobs located;
    const base::Result<n64::N64SetImage> result =
        n64::locateSm64Set(normalised, options, &detail, &located);
    if (!result.ok()) {
      std::printf("FAIL real-ROM %s (%s): %s\n", path.c_str(), probe.gameCode.c_str(),
                  result.error.detail.c_str());
      ++gFailures;
      ++gChecks;
      continue;
    }
    locatedAny = true;
    ++gChecks;
    std::printf("PASS real-ROM %s: %s \"%s\" version %d, %zu bytes\n", path.c_str(),
                probe.gameCode.c_str(), probe.title.c_str(), static_cast<int>(probe.version),
                normalised.size());
    std::printf(
        "  blobs: ctl=0x%X+%u tbl=0x%X+%u sequences=0x%X+%u bank_sets=0x%X+%u chain=contiguous "
        "score=%d\n",
        static_cast<unsigned>(located.ctlOffset), static_cast<unsigned>(located.ctlSize),
        static_cast<unsigned>(located.tblOffset), static_cast<unsigned>(located.tblSize),
        static_cast<unsigned>(located.sequenceTableOffset),
        static_cast<unsigned>(located.sequenceTableSize),
        static_cast<unsigned>(located.bankSetsOffset), static_cast<unsigned>(located.bankSetsSize),
        located.score);
    std::printf("  counts: banks=%d sequences=%d bank-set assignments=%d\n", located.bankCount,
                located.sequenceCount, located.bankSetAssignments);
    std::printf("  %s\n", detail.c_str());
    if (!result.value.locatorNote.empty() &&
        result.value.locatorNote.find("sequence_decode=decoded ") == std::string::npos) {
      std::printf("FAIL real-ROM: the located set was not validated by decoding its sequences\n");
      ++gFailures;
    }
    if (result.value.blobCount(n64::N64BlobKind::Sequence) !=
        static_cast<std::size_t>(located.sequenceCount)) {
      std::printf("FAIL real-ROM: set carries %zu Sequence blobs for %d sequences\n",
                  result.value.blobCount(n64::N64BlobKind::Sequence), located.sequenceCount);
      ++gFailures;
    }
    // The measured US build (docs/165 §2.1/§2.5): the locator must find exactly the documented chain.
    if (probe.gameCode == "NSME" && normalised.size() == 8388608u) {
      const bool measuredChain = located.ctlOffset == 0x57B720u && located.ctlSize == 97856u &&
                                 located.tblOffset == 0x593560u && located.tblSize == 2216704u &&
                                 located.sequenceTableOffset == 0x7B0860u &&
                                 located.sequenceTableSize == 114112u &&
                                 located.bankSetsOffset == 0x7CC620u;
      if (measuredChain) {
        std::printf("PASS real-ROM: blob offsets equal the docs/165 §2.5 measured US chain\n");
      } else {
        std::printf("FAIL real-ROM: located chain differs from docs/165 §2.5 (ctl=0x%X tbl=0x%X "
                    "sequences=0x%X bank_sets=0x%X)\n",
                    static_cast<unsigned>(located.ctlOffset),
                    static_cast<unsigned>(located.tblOffset),
                    static_cast<unsigned>(located.sequenceTableOffset),
                    static_cast<unsigned>(located.bankSetsOffset));
        ++gFailures;
      }
    }
  }
  if (!locatedAny) {
    std::printf("FAIL real-ROM: no SM64 audio set located in %s\n", directory.c_str());
    ++gFailures;
  }
  return gFailures == 0 ? 0 : 1;
}

// =========================================================================================================
// SYNTHETIC ZELDA64 (OCARINA OF TIME / MAJORA'S MASK) FIXTURE + LOCATOR CHECKS (increment N5b-Zelda64)
// =========================================================================================================
//
// Every byte here is built in the test from the documented structural law (docs/166 §2.2/§2.3/§2.4/§3.1-
// §3.5): a dmadata table of 16-byte entries, four audio segments with EXACT tiling (soundfont table sums to
// Audiobank, sequence table to Audioseq, sample-bank table to Audiotable), the AudioTables in a synthetic
// code segment at chosen (non-retail) offsets, a synthetic `gSequenceFontTable` in the code gap, one
// Yaz0-compressed segment (with a test-local all-literals encoder), and tiny decodable OoT `.aseq` blobs
// assembled from the SAME opcode tables the walker reads (the n64_seq.cpp discipline: a test cannot silently
// disagree with the decoder about an opcode). No game bytes are read or written by this section.

// ---- a few local helpers (the file's putU16/putU32/align16 above are big-endian already) --------------

std::uint16_t readU16be(const std::vector<std::uint8_t>& bytes, std::size_t at) {
  return static_cast<std::uint16_t>((static_cast<std::uint16_t>(bytes[at]) << 8) | bytes[at + 1]);
}

void putI16(std::vector<std::uint8_t>& bytes, std::size_t at, int value) {
  putU16(bytes, at, static_cast<std::uint16_t>(value));
}

// Yaz0 encoder for the fixtures: a valid all-literal stream (docs/166 §2.2's container; no back-references,
// so it is trivially correct and only needs to exercise the decompressor's literal + declared-size path).
std::vector<std::uint8_t> yaz0EncodeAllLiterals(std::span<const std::uint8_t> bytes) {
  std::vector<std::uint8_t> out;
  out.insert(out.end(), {'Y', 'a', 'z', '0'});
  const std::uint32_t size = static_cast<std::uint32_t>(bytes.size());
  out.push_back(static_cast<std::uint8_t>(size >> 24));
  out.push_back(static_cast<std::uint8_t>((size >> 16) & 0xFFu));
  out.push_back(static_cast<std::uint8_t>((size >> 8) & 0xFFu));
  out.push_back(static_cast<std::uint8_t>(size & 0xFFu));
  for (int i = 0; i < 8; ++i) out.push_back(0);
  std::size_t at = 0;
  while (at < bytes.size()) {
    const std::size_t count = std::min<std::size_t>(8, bytes.size() - at);
    std::uint8_t control = 0;
    for (std::size_t i = 0; i < count; ++i) control = static_cast<std::uint8_t>(control | (0x80u >> i));
    out.push_back(control);
    for (std::size_t i = 0; i < count; ++i) out.push_back(bytes[at + i]);
    at += count;
  }
  return out;
}

bool writeWholeFile(const std::filesystem::path& path, std::span<const std::uint8_t> bytes) {
  std::ofstream out(path, std::ios::binary | std::ios::trunc);
  if (!out) return false;
  out.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
  return static_cast<bool>(out);
}

// ---- synthetic OoT sequences, assembled from the ABI tables (docs/166 §5.1/§5.2/§5.3) ----------------

struct OotWriter {
  std::vector<std::uint8_t> bytes;
  std::uint32_t mark() const { return static_cast<std::uint32_t>(bytes.size()); }
  void put(std::uint8_t value) { bytes.push_back(value); }
  void put16(std::uint16_t value) {
    bytes.push_back(static_cast<std::uint8_t>(value >> 8));
    bytes.push_back(static_cast<std::uint8_t>(value & 0xFFu));
  }
  void var(std::uint16_t value) {
    if (value < 0x80u) {
      bytes.push_back(static_cast<std::uint8_t>(value));
    } else {
      bytes.push_back(static_cast<std::uint8_t>(0x80u | (value >> 8)));
      bytes.push_back(static_cast<std::uint8_t>(value & 0xFFu));
    }
  }
  void patch16(std::uint32_t at, std::uint32_t value) {
    bytes[at] = static_cast<std::uint8_t>((value >> 8) & 0xFFu);
    bytes[at + 1] = static_cast<std::uint8_t>(value & 0xFFu);
  }
};

const std::array<n64::MmlOpRule, 256>& ootTableFor(std::uint8_t section) {
  const n64::MmlAbi& abi = *n64::mmlAbi(n64::MmlAbiId::Oot);
  if (section == n64::kMmlSectionSequence) return abi.sequenceRules;
  if (section == n64::kMmlSectionChannel) return abi.channelRules;
  return abi.layerRules;
}

std::uint8_t ootOpcode(std::uint8_t section, const char* mnemonic) {
  const std::array<n64::MmlOpRule, 256>& table = ootTableFor(section);
  for (std::size_t i = 0; i < table.size(); ++i) {
    const n64::MmlOpRule& row = table[i];
    if ((row.sections & section) == 0) continue;
    if (std::strcmp(row.mnemonic, mnemonic) != 0) continue;
    if (row.inlineMask != 0 && (i & row.inlineMask) != 0) continue;
    return static_cast<std::uint8_t>(i);
  }
  return 0;
}

// One tiny but real OoT song: sequence script -> channel -> layer -> one note (docs/166 §4.1/§4.6). It is
// assembled from the ABI's own table, so a test and the walker cannot disagree about an opcode.
std::vector<std::uint8_t> makeOotSequence(std::uint8_t bpm, std::uint8_t velocity) {
  const std::uint8_t seq = n64::kMmlSectionSequence;
  const std::uint8_t chan = n64::kMmlSectionChannel;
  const std::uint8_t layer = n64::kMmlSectionLayer;
  OotWriter writer;
  writer.put(ootOpcode(seq, "mutebhv"));
  writer.put(0x60);
  writer.put(ootOpcode(seq, "mutescale"));
  writer.put(0x40);
  writer.put(ootOpcode(seq, "tempo"));
  writer.put(bpm);
  writer.put(ootOpcode(seq, "initchan"));
  writer.put16(0x0001);
  const std::uint32_t channelPatch = writer.mark();
  writer.put(ootOpcode(seq, "ldchan"));
  writer.put16(0);
  writer.put(ootOpcode(seq, "end"));
  const std::uint32_t channelStart = writer.mark();
  writer.put(ootOpcode(chan, "noshort"));
  writer.put(ootOpcode(chan, "instr"));
  writer.put(0x05);
  const std::uint32_t layerPatch = writer.mark();
  writer.put(ootOpcode(chan, "ldlayer"));
  writer.put16(0);
  writer.put(ootOpcode(chan, "delay"));
  writer.var(24);
  writer.put(ootOpcode(chan, "end"));
  const std::uint32_t layerStart = writer.mark();
  writer.put(ootOpcode(layer, "notedvg"));
  writer.var(12);
  writer.put(velocity);
  writer.put(128);
  writer.put(ootOpcode(layer, "end"));
  writer.patch16(channelPatch + 1, channelStart);
  writer.patch16(layerPatch + 1, layerStart);
  return writer.bytes;
}

std::vector<std::vector<std::uint8_t>> makeOotSequences() {
  return {makeOotSequence(120, 64), makeOotSequence(100, 80), makeOotSequence(140, 96)};
}

// ---- the synthetic Zelda64 audio set and its ROM container ---------------------------------------------

constexpr std::uint32_t kOotBootBytes = 0x2000;  // the raw first file: header + this ROM's dmadata table
constexpr std::uint32_t kOotDmadataAt = 0x100;   // a synthetic offset, deliberately not 0x7430
constexpr std::uint16_t kOotSoundfontFiles = 2;
constexpr std::uint32_t kOotSoundfontFileBytes = 0x20;
constexpr std::uint32_t kOotDecoySizeSum = 0x1234;  // tiles no fixture segment: the "does not tile" decoy

struct OotTableRow {
  std::uint32_t romAddr = 0;
  std::uint32_t size = 0;
  int medium = 2;       // MEDIUM_CART (docs/166 §3.1; the measured value for every real OoT entry)
  int cachePolicy = 2;
  int shortData1 = 0;
  int shortData2 = 0;
  int shortData3 = 0;
};

// A Zelda64 AudioTable: 16-byte header {s16 count; s16 unk; u32 romAddr; 8 zero pad} + 16-byte entries.
void writeOotAudioTable(std::vector<std::uint8_t>& code, std::size_t at,
                        const std::vector<OotTableRow>& rows) {
  putU16(code, at, static_cast<std::uint16_t>(rows.size()));
  putU16(code, at + 2, 0);
  putU32(code, at + 4, 0);
  for (std::size_t i = 0; i < rows.size(); ++i) {
    const std::size_t record = at + 16 + 16 * i;
    putU32(code, record, rows[i].romAddr);
    putU32(code, record + 4, rows[i].size);
    code[record + 8] = static_cast<std::uint8_t>(rows[i].medium);
    code[record + 9] = static_cast<std::uint8_t>(rows[i].cachePolicy);
    putI16(code, record + 10, rows[i].shortData1);
    putI16(code, record + 12, rows[i].shortData2);
    putI16(code, record + 14, rows[i].shortData3);
  }
}

std::vector<std::uint8_t> makeOotAudiobank() {
  std::vector<std::uint8_t> bank(kOotSoundfontFiles * kOotSoundfontFileBytes, 0);
  for (int file = 0; file < static_cast<int>(kOotSoundfontFiles); ++file) {
    const std::size_t at = static_cast<std::size_t>(file) * kOotSoundfontFileBytes;
    putU32(bank, at, 0x10);      // drumsPtrListPtr   (docs/166 §7.2)
    putU32(bank, at + 4, 0x10);  // sfxListPtr
    putU32(bank, at + 8, 0x10);  // instrumentsPtrListPtr
    for (std::size_t i = 12; i < kOotSoundfontFileBytes; ++i) {
      bank[at + i] = static_cast<std::uint8_t>(0x40 + file + i);
    }
  }
  return bank;
}

std::vector<std::uint8_t> makeOotAudiotable() {
  std::vector<std::uint8_t> bytes(0x50, 0);
  for (std::size_t i = 0; i < bytes.size(); ++i) bytes[i] = static_cast<std::uint8_t>(0x80 + (i & 0x3Fu));
  return bytes;
}

std::vector<OotTableRow> makeOotSoundfontRows() {
  std::vector<OotTableRow> rows;
  for (int i = 0; i < static_cast<int>(kOotSoundfontFiles); ++i) {
    OotTableRow row;
    row.romAddr = static_cast<std::uint32_t>(i) * kOotSoundfontFileBytes;
    row.size = kOotSoundfontFileBytes;
    row.cachePolicy = 2;
    row.shortData1 = (0 << 8) | 0xFF;  // normal bank 0, no DD bank (§3.2)
    row.shortData2 = (1 << 8) | 0;     // 1 instrument, 0 drums
    row.shortData3 = 0;
    rows.push_back(row);
  }
  return rows;
}

// The sequence table rows: three real blobs tiling Audioseq, plus ONE size-0 alias (index 1 -> entry 0),
// exactly the docs/166 §3.3 shape (OoT's real table has 109 real + an alias at 87 -> 40).
std::vector<OotTableRow> makeOotSequenceRows(const std::vector<std::vector<std::uint8_t>>& sequences,
                                             bool pointerOnly) {
  std::vector<OotTableRow> rows;
  if (pointerOnly) {
    for (int i = 0; i < 2; ++i) {
      OotTableRow alias;
      alias.size = 0;
      alias.cachePolicy = 2;
      rows.push_back(alias);
    }
    return rows;
  }
  std::uint32_t offset = 0;
  for (std::size_t i = 0; i < sequences.size(); ++i) {
    if (i == 1) {
      OotTableRow alias;
      alias.size = 0;
      alias.cachePolicy = 2;
      rows.push_back(alias);
    }
    OotTableRow row;
    row.romAddr = offset;
    row.size = static_cast<std::uint32_t>(sequences[i].size());
    row.cachePolicy = 2;
    rows.push_back(row);
    offset += static_cast<std::uint32_t>(sequences[i].size());
  }
  if (sequences.size() < 2) {
    OotTableRow alias;
    alias.size = 0;
    alias.cachePolicy = 2;
    rows.push_back(alias);
  }
  return rows;
}

// gSequenceFontTable: one u16 offset per sequence-table entry, then {u8 count; u8 ids[]} (docs/166 §3.4).
std::vector<std::uint8_t> makeOotFontList(std::size_t sequenceCount) {
  const std::uint32_t size =
      align16(static_cast<std::uint32_t>(2 * sequenceCount + 2));
  std::vector<std::uint8_t> list(size, 0);
  const std::uint32_t listOffset = static_cast<std::uint32_t>(2 * sequenceCount);
  for (std::size_t i = 0; i < sequenceCount; ++i) {
    putU16(list, 2 * i, static_cast<std::uint16_t>(listOffset));
  }
  list[listOffset] = 1;      // numFonts
  list[listOffset + 1] = 0;  // font id 0 (< the soundfont count)
  return list;
}

struct OotFixtureParts {
  std::vector<std::uint8_t> audiobank;
  std::vector<std::uint8_t> audioseq;
  std::vector<std::uint8_t> audiotable;
  std::vector<std::uint8_t> code;
  std::vector<std::uint8_t> fontList;
  std::vector<std::vector<std::uint8_t>> sequences;
  std::vector<OotTableRow> sequenceRows;
  std::uint32_t decoyCodeOffset = 0;
  std::uint32_t soundfontTableCodeOffset = 0;
  std::uint32_t fontListCodeOffset = 0;
  std::uint32_t sequenceTableCodeOffset = 0;
  std::uint32_t sampleBankTableCodeOffset = 0;
};

OotFixtureParts makeOotFixtureParts(const std::vector<std::vector<std::uint8_t>>& sequences,
                                    bool pointerOnlySequenceTable) {
  OotFixtureParts parts;
  parts.sequences = sequences;
  parts.audiobank = makeOotAudiobank();
  parts.audiotable = makeOotAudiotable();
  if (!pointerOnlySequenceTable) {
    for (const std::vector<std::uint8_t>& sequence : sequences) {
      parts.audioseq.insert(parts.audioseq.end(), sequence.begin(), sequence.end());
    }
  }
  parts.sequenceRows = makeOotSequenceRows(sequences, pointerOnlySequenceTable);
  parts.fontList = makeOotFontList(parts.sequenceRows.size());

  parts.decoyCodeOffset = 0;
  parts.soundfontTableCodeOffset = 0x40;
  parts.fontListCodeOffset = parts.soundfontTableCodeOffset + 16 + 16 * kOotSoundfontFiles;
  parts.sequenceTableCodeOffset =
      parts.fontListCodeOffset + static_cast<std::uint32_t>(parts.fontList.size());
  parts.sampleBankTableCodeOffset =
      parts.sequenceTableCodeOffset + 16 + 16 * static_cast<std::uint32_t>(parts.sequenceRows.size());
  const std::uint32_t codeSize = parts.sampleBankTableCodeOffset + 16 + 16 * 2;
  parts.code.assign(codeSize, 0);

  // The decoy FIRST: a well-formed soundfont-table-shaped candidate whose real sizes tile NO segment of
  // this ROM. A locator that finds tables by shape and trusts them would accept it; this one must not.
  std::vector<OotTableRow> decoy;
  {
    OotTableRow first;
    first.romAddr = 0;
    first.size = 0x100;
    OotTableRow second;
    second.romAddr = 0x100;
    second.size = kOotDecoySizeSum - 0x100;
    decoy.push_back(first);
    decoy.push_back(second);
  }
  writeOotAudioTable(parts.code, parts.decoyCodeOffset, decoy);

  writeOotAudioTable(parts.code, parts.soundfontTableCodeOffset, makeOotSoundfontRows());
  std::copy(parts.fontList.begin(), parts.fontList.end(),
            parts.code.begin() + static_cast<std::ptrdiff_t>(parts.fontListCodeOffset));
  writeOotAudioTable(parts.code, parts.sequenceTableCodeOffset, parts.sequenceRows);
  {
    std::vector<OotTableRow> sampleBankRows;
    OotTableRow real;
    real.romAddr = 0;
    real.size = static_cast<std::uint32_t>(parts.audiotable.size());
    real.cachePolicy = 4;  // CACHE_LOAD_EITHER_NOSYNC, measured for all OoT sample banks (§3.5)
    sampleBankRows.push_back(real);
    OotTableRow alias;
    alias.size = 0;
    alias.cachePolicy = 4;
    sampleBankRows.push_back(alias);
    writeOotAudioTable(parts.code, parts.sampleBankTableCodeOffset, sampleBankRows);
  }
  return parts;
}

struct OotSegmentSpec {
  std::vector<std::uint8_t> bytes;  // the DECOMPRESSED content
  bool yaz0 = false;
};

struct OotBuiltRom {
  std::vector<std::uint8_t> rom;
  int entries = 0;  // dmadata entries (the boot file included)
  std::vector<std::uint32_t> vromStart;
  std::vector<std::uint32_t> vromSize;
  std::vector<std::uint32_t> romStart;
  std::vector<bool> yaz0;
};

std::vector<std::uint8_t> makeOotRomHeader(const std::string& gameCode) {
  std::vector<std::uint8_t> header(0x40, 0);
  header[0x00] = 0x80;
  header[0x01] = 0x37;
  header[0x02] = 0x12;
  header[0x03] = 0x40;
  putU32(header, 0x04, 0x0000000Fu);       // clock rate
  putU32(header, 0x08, 0x80001000u);       // entry point
  const std::string title = "THE LEGEND OF ZELDA";
  std::memcpy(header.data() + 0x20, title.data(), title.size());
  std::memcpy(header.data() + 0x3B, gameCode.data(), 4);
  header[0x3F] = 1;
  return header;
}

// Lay a Zelda64 ROM out the way the retail build does: raw boot file at ROM 0 (it contains the header and
// this ROM's dmadata table), then the segment files in dmadata order, contiguous in ROM. Compressed segments
// are written as an all-literals Yaz0 stream; their dmadata romEnd marks the compressed span (docs/166 §2.2).
OotBuiltRom buildOotRom(const std::vector<OotSegmentSpec>& segments, const std::string& gameCode) {
  std::vector<std::vector<std::uint8_t>> stored;
  stored.reserve(segments.size());
  std::uint32_t romSize = kOotBootBytes;
  for (const OotSegmentSpec& segment : segments) {
    stored.push_back(segment.yaz0 ? yaz0EncodeAllLiterals(segment.bytes) : segment.bytes);
    romSize += static_cast<std::uint32_t>(stored.back().size());
  }
  romSize += 0x100;  // zero tail
  OotBuiltRom built;
  built.rom.assign(romSize, 0);
  built.entries = 1 + static_cast<int>(segments.size());
  const std::vector<std::uint8_t> header = makeOotRomHeader(gameCode);
  std::copy(header.begin(), header.end(), built.rom.begin());

  // Entry 0: the raw boot file [VROM 0, ROM 0), which contains the dmadata table itself.
  putU32(built.rom, kOotDmadataAt, 0);
  putU32(built.rom, kOotDmadataAt + 4, kOotBootBytes);
  putU32(built.rom, kOotDmadataAt + 8, 0);
  putU32(built.rom, kOotDmadataAt + 12, 0);
  std::uint32_t vrom = kOotBootBytes;
  std::uint32_t rom = kOotBootBytes;
  for (std::size_t i = 0; i < segments.size(); ++i) {
    const std::size_t at = kOotDmadataAt + 16 * (i + 1);
    const std::uint32_t size = static_cast<std::uint32_t>(segments[i].bytes.size());
    const std::uint32_t storedSize = static_cast<std::uint32_t>(stored[i].size());
    putU32(built.rom, at, vrom);
    putU32(built.rom, at + 4, vrom + size);
    putU32(built.rom, at + 8, rom);
    putU32(built.rom, at + 12, segments[i].yaz0 ? rom + storedSize : 0);
    std::copy(stored[i].begin(), stored[i].end(),
              built.rom.begin() + static_cast<std::ptrdiff_t>(rom));
    built.vromStart.push_back(vrom);
    built.vromSize.push_back(size);
    built.romStart.push_back(rom);
    built.yaz0.push_back(segments[i].yaz0);
    vrom += size;
    rom += storedSize;
  }
  // The all-zero terminator at kOotDmadataAt + 16 * entries is already zero.
  return built;
}

// One complete synthetic level: the parts and the ROM container holding them.
struct OotRomLevel {
  OotFixtureParts parts;
  OotBuiltRom rom;
};

OotRomLevel makeOotRomLevel(const std::vector<std::vector<std::uint8_t>>& sequences,
                            bool includeAudioseq = true, bool pointerOnlySequenceTable = false,
                            bool zeroCodeSegment = false, const std::string& gameCode = "CZLE") {
  OotRomLevel level;
  level.parts = makeOotFixtureParts(sequences, pointerOnlySequenceTable);
  std::vector<OotSegmentSpec> specs;
  specs.push_back(OotSegmentSpec{level.parts.audiobank, true});  // the one Yaz0-compressed audio segment
  if (includeAudioseq) specs.push_back(OotSegmentSpec{level.parts.audioseq, false});
  specs.push_back(OotSegmentSpec{level.parts.audiotable, false});
  if (zeroCodeSegment) {
    specs.push_back(OotSegmentSpec{std::vector<std::uint8_t>(level.parts.code.size(), 0), false});
  } else {
    specs.push_back(OotSegmentSpec{level.parts.code, false});
  }
  level.rom = buildOotRom(specs, gameCode);
  return level;
}

n64::N64OotLocateOptions syntheticOotOptions() {
  n64::N64OotLocateOptions options;
  options.minDmadataEntries = 3;  // the fixture has five files; the production default is 64
  options.expectedSequenceEntries = 4;
  options.expectedSoundfontEntries = 2;
  options.expectedSampleBankEntries = 2;
  return options;
}

// ---- the happy path ------------------------------------------------------------------------------------

void checkOotLocatedShape(const OotRomLevel& level, const n64::N64OotLocatedBlobs& located,
                          const std::string& label) {
  const OotFixtureParts& parts = level.parts;
  check(located.dmadataOffset == kOotDmadataAt, label + ": dmadata offset 0x100");
  check(located.dmadataEntries == level.rom.entries, label + ": dmadata entry count");
  check(located.dmadataYaz0Entries == 1 && located.dmadataRawEntries == level.rom.entries - 1,
        label + ": one Yaz0 + raw dmadata entry counts");
  check(located.audiobankId == 1 && located.audioseqId == 2 && located.audiotableId == 3 &&
            located.codeId == 4,
        label + ": audio segment dmadata ids 1/2/3/4");
  check(located.audiobankVromStart == level.rom.vromStart[0] &&
            located.audiobankSize == static_cast<std::uint32_t>(parts.audiobank.size()),
        label + ": Audiobank vrom start/size");
  check(located.audioseqVromStart == level.rom.vromStart[1] &&
            located.audioseqSize == static_cast<std::uint32_t>(parts.audioseq.size()),
        label + ": Audioseq vrom start/size");
  check(located.audiotableVromStart == level.rom.vromStart[2] &&
            located.audiotableSize == static_cast<std::uint32_t>(parts.audiotable.size()),
        label + ": Audiotable vrom start/size");
  check(located.codeId == 4 && located.codeVromStart == level.rom.vromStart[3] &&
            located.codeRomStart == level.rom.romStart[3] && !located.codeIsYaz0,
        label + ": code segment vrom/rom start (raw)");
  check(located.soundfontTableCodeOffset == parts.soundfontTableCodeOffset &&
            located.sequenceTableCodeOffset == parts.sequenceTableCodeOffset &&
            located.sampleBankTableCodeOffset == parts.sampleBankTableCodeOffset,
        label + ": AudioTable code offsets are the chosen ones (0x40/0x80/0xD0 layout)");
  check(located.soundfontTableEntries == 2 && located.sequenceTableEntries == 4 &&
            located.sampleBankTableEntries == 2,
        label + ": AudioTable counts 2/4/2");
  check(located.sequenceFontListCodeOffset == parts.fontListCodeOffset &&
            located.sequenceFontListSize == static_cast<std::uint32_t>(parts.fontList.size()),
        label + ": gSequenceFontTable is the code gap at the chosen offset");
  check(located.sequenceRealEntries == 3 && located.sequencePointerEntries == 1 &&
            located.sequenceBlobCount == 3,
        label + ": 3 real sequences + 1 alias, 3 blobs (the alias is not a fabricated song)");
  check(located.sequenceDecoded == 3 && located.sequenceDecodeFailed == 0,
        label + ": 3/3 located sequences decode");
  check(located.yaz0SegmentIds.size() == 1 && located.yaz0SegmentIds[0] == 1 &&
            located.yaz0BytesOut == parts.audiobank.size(),
        label + ": Yaz0 decompressed dmadata entry 1 and reported its bytes out");
  check(located.score > 0, label + ": quad score is positive");
  // The decoy at code+0 must NOT have won: the located tables are the real ones, not the first shape that
  // looked like a table (this is the "validated, not trusted" witness).
  check(located.soundfontTableCodeOffset == parts.soundfontTableCodeOffset &&
            located.soundfontTableCodeOffset != parts.decoyCodeOffset,
        label + ": the non-tiling decoy at code+0 is rejected; the real soundfont table at code+0x40 wins");
}

void testOotHappyPath() {
  std::printf("-- OoT synthetic: happy path --\n");
  const OotRomLevel level = makeOotRomLevel(makeOotSequences());
  const n64::N64OotLocateOptions options = syntheticOotOptions();
  std::string detail;
  n64::N64OotLocatedBlobs located;
  const auto result = n64::locateOotSet(level.rom.rom, options, &detail, &located);
  if (!result.ok()) {
    check(false, "OoT happy path: locate refused (" + std::string(base::codeName(result.error.code)) +
                     ": " + result.error.detail + ")");
    return;
  }
  check(true, "OoT happy path: synthetic OoT-shaped ROM locates");
  checkOotLocatedShape(level, located, "OoT happy path");
  const n64::N64SetImage& image = result.value;
  check(image.abiHint == n64::MmlAbiId::Oot, "OoT happy path: set abi hint is Oot");
  check(image.blobCount(n64::N64BlobKind::AudioTables) == 1u &&
            image.blobCount(n64::N64BlobKind::Sequence) == 3u &&
            image.blobCount(n64::N64BlobKind::Soundfont) == 1u &&
            image.blobCount(n64::N64BlobKind::SampleBank) == 1u &&
            image.blobCount(n64::N64BlobKind::EngineTable) == 1u,
        "OoT happy path: AudioTables x1, Sequence x3, Soundfont x1, SampleBank x1, EngineTable x1");
  check(sameBytes(image.blob(n64::N64BlobKind::Soundfont),
                  std::span<const std::uint8_t>(level.parts.audiobank.data(),
                                                level.parts.audiobank.size())),
        "OoT happy path: Soundfont blob is the DEcompressed Audiobank (proves the Yaz0 route)");
  check(sameBytes(image.blob(n64::N64BlobKind::SampleBank),
                  std::span<const std::uint8_t>(level.parts.audiotable.data(),
                                                level.parts.audiotable.size())),
        "OoT happy path: SampleBank blob is the Audiotable bytes");
  bool sequencesMatch = true;
  for (std::size_t i = 0; i < level.parts.sequences.size(); ++i) {
    const std::span<const std::uint8_t> blob = image.blob(n64::N64BlobKind::Sequence,
                                                          static_cast<int>(i));
    if (!sameBytes(blob, std::span<const std::uint8_t>(level.parts.sequences[i].data(),
                                                       level.parts.sequences[i].size()))) {
      sequencesMatch = false;
    }
  }
  check(sequencesMatch, "OoT happy path: every Sequence blob is the Audioseq slice (table order, alias skipped)");
  // Explicitly against the ROM bytes: Audioseq is raw in this fixture, so the ROM slice at
  // romStart(Audioseq) + entry.romAddr is exactly the located Sequence blob.
  bool sequencesMatchRomSlices = true;
  int sequenceBlobIndex = 0;
  for (const OotTableRow& row : level.parts.sequenceRows) {
    if (row.size == 0) continue;
    const std::size_t romOffset = static_cast<std::size_t>(level.rom.romStart[1]) + row.romAddr;
    const std::span<const std::uint8_t> romSlice(level.rom.rom.data() + romOffset, row.size);
    const std::span<const std::uint8_t> blob =
        image.blob(n64::N64BlobKind::Sequence, sequenceBlobIndex);
    if (!sameBytes(blob, romSlice)) sequencesMatchRomSlices = false;
    ++sequenceBlobIndex;
  }
  check(sequencesMatchRomSlices,
        "OoT happy path: every Sequence blob equals the ROM slice at Audioseq+entry.romAddr");

  const auto tables = n64::parseAudioTables(image.blob(n64::N64BlobKind::AudioTables));
  if (!tables.ok()) {
    check(false, "OoT happy path: AudioTables blob does not parse (" + tables.error.detail + ")");
  } else {
    const std::vector<n64::N64DescriptorTable>& parsed = tables.value;
    const bool kindsOk = parsed.size() == 4 &&
                         parsed[0].kind == n64::N64DescriptorKind::SoundfontTable &&
                         parsed[1].kind == n64::N64DescriptorKind::SequenceTable &&
                         parsed[2].kind == n64::N64DescriptorKind::SampleBankTable &&
                         parsed[3].kind == n64::N64DescriptorKind::SequenceFontList;
    check(kindsOk, "OoT happy path: descriptor tables are Soundfont/Sequence/SampleBank/SequenceFontList");
    if (kindsOk) {
      check(parsed[0].entries.size() == 2u && parsed[1].entries.size() == 4u &&
                parsed[2].entries.size() == 2u,
            "OoT happy path: descriptor record counts 2/4/2");
      check(parsed[3].entries.empty() && parsed[3].aux == level.parts.fontList,
            "OoT happy path: SequenceFontList table carries the raw gSequenceFontTable aux");
      const n64::N64DescriptorEntry& soundfont0 = parsed[0].entries[0];
      check(soundfont0.romAddr == 0u && soundfont0.size == kOotSoundfontFileBytes &&
                soundfont0.medium == 2 && soundfont0.cachePolicy == 2 &&
                soundfont0.shortData1 == 0x00FF && soundfont0.shortData2 == 0x0100,
            "OoT happy path: soundfont record carries the AudioTableEntry fields verbatim");
      const n64::N64DescriptorEntry& alias = parsed[1].entries[1];
      check(alias.size == 0u && alias.romAddr == 0u,
            "OoT happy path: the size-0 alias is preserved in the descriptor table, not expanded");
    }
  }

  const auto reparsed = n64::parseSetImage(image.bytes);
  check(reparsed.ok() && reparsed.value.abiHint == n64::MmlAbiId::Oot &&
            reparsed.value.blobCount(n64::N64BlobKind::Sequence) == 3u,
        "OoT happy path: built set image parses back (N64S envelope, abi Oot, 3 sequences)");
  check(detail.find("layout=oot") != std::string::npos &&
            detail.find("source=rom") != std::string::npos &&
            detail.find("abi=oot") != std::string::npos &&
            detail.find("dmadata=0x100") != std::string::npos &&
            detail.find("audio_segments=Audiobank id=1") != std::string::npos &&
            detail.find("Audioseq id=2") != std::string::npos &&
            detail.find("Audiotable id=3") != std::string::npos &&
            detail.find("code id=4") != std::string::npos &&
            detail.find("sequence_decode=decoded 3/3") != std::string::npos &&
            detail.find("sequences=3 real of 4 entries") != std::string::npos &&
            detail.find("aliases=1->0") != std::string::npos &&
            detail.find("sequence_font_list code+0x70 [16 bytes]") != std::string::npos &&
            detail.find("Yaz0") != std::string::npos &&
            detail.find("(1->0)") == std::string::npos,
        "OoT happy path: report carries layout/abi/dmadata/segments/decode/aliases/Yaz0 lines");
  check(image.locatorNote == detail, "OoT happy path: image locatorNote is the same report");
  check(image.sourceName.find("THE LEGEND OF ZELDA") != std::string::npos,
        "OoT happy path: source name carries the header title");

  const auto second = n64::locateOotSet(level.rom.rom, options, nullptr, nullptr);
  check(second.ok() && second.value.bytes == image.bytes,
        "OoT happy path: two locates of the same ROM build byte-identical images");

  // Expected counts (version data) may be supplied; they rank, they never locate: a wrong expectation still
  // locates, so the report can print a delta rather than refusing a real cartridge.
  n64::N64OotLocateOptions wrongCounts = options;
  wrongCounts.expectedSequenceEntries = 99;
  wrongCounts.expectedSoundfontEntries = 7;
  const auto stillLocated = n64::locateOotSet(level.rom.rom, wrongCounts, nullptr, nullptr);
  check(stillLocated.ok(), "OoT happy path: wrong expected counts only rank (the tiling still locates)");
}

// ---- ROM-located set vs the equivalent extracted set: same image, same import -------------------------

bool sameTrackStreams(const n64::N64Import& a, const n64::N64Import& b) {
  if (a.sequence.tracks.size() != b.sequence.tracks.size()) return false;
  for (std::size_t t = 0; t < a.sequence.tracks.size(); ++t) {
    const auto& left = a.sequence.tracks[t].events;
    const auto& right = b.sequence.tracks[t].events;
    if (left.size() != right.size()) return false;
    for (std::size_t i = 0; i < left.size(); ++i) {
      if (left[i].tick != right[i].tick || left[i].opcode != right[i].opcode ||
          left[i].operand != right[i].operand) {
        return false;
      }
    }
  }
  return true;
}

// Scratch directory for the extracted-equivalence fixture. The OS temp area is tried first; when the test
// process is sandboxed (only the workspace is writable), the process working directory is the fallback. The
// name is unique per process because tests can run concurrently (ctest and a manual run share the machine).
std::filesystem::path makeOotScratchDirectory(std::string* note) {
  std::error_code ec;
  const auto unique = std::chrono::steady_clock::now().time_since_epoch().count();
  const std::string name =
      "akseq_n64_oot_locate_" + std::to_string(static_cast<long long>(unique));
  const auto prepare = [](const std::filesystem::path& root) -> bool {
    std::error_code inner;
    std::filesystem::create_directories(root / "segments", inner);
    if (!inner) std::filesystem::create_directories(root / "seq", inner);
    return !inner;
  };
  const std::filesystem::path tempRoot = std::filesystem::temp_directory_path(ec) / name;
  if (!ec && prepare(tempRoot)) return tempRoot;
  const std::filesystem::path cwd = std::filesystem::current_path(ec);
  if (ec) return {};
  const std::filesystem::path localRoot = cwd / name;
  if (!prepare(localRoot)) return {};
  if (note != nullptr) *note = "scratch directory: " + localRoot.string();
  return localRoot;
}

void testOotExtractedEquivalence() {
  std::printf("-- OoT synthetic: ROM-located set vs the extracted-directory set --\n");
  const OotRomLevel level = makeOotRomLevel(makeOotSequences());
  const n64::N64OotLocateOptions options = syntheticOotOptions();
  const auto located = n64::locateOotSet(level.rom.rom, options, nullptr, nullptr);
  if (!located.ok()) {
    check(false, "OoT equivalence: locate refused");
    return;
  }
  // Write the equivalent extracted-directory layout the Zelda64 loader recognises (n64_set.h's role table)
  // into a private scratch directory: segments/{Audiobank,Audioseq,Audiotable,code}, the font list file, and
  // one seq/seq_<id>.aseq per REAL sequence-table entry (the alias has no file, exactly like the census).
  std::string scratchNote;
  const std::filesystem::path root = makeOotScratchDirectory(&scratchNote);
  if (root.empty()) {
    check(false, "OoT equivalence: cannot create a scratch directory for the extracted fixture");
    return;
  }
  std::error_code ec;
  const std::filesystem::path segmentsDir = root / "segments";
  const std::filesystem::path seqDir = root / "seq";
  bool wrote = true;
  const auto writeFixtureFile = [&wrote](const std::filesystem::path& path,
                                         std::span<const std::uint8_t> bytes) {
    if (!wrote) return;
    wrote = writeWholeFile(path, bytes);
    if (!wrote) std::printf("  (equivalence: cannot write %s)\n", path.string().c_str());
  };
  writeFixtureFile(segmentsDir / "Audiobank", level.parts.audiobank);
  writeFixtureFile(segmentsDir / "Audioseq", level.parts.audioseq);
  writeFixtureFile(segmentsDir / "Audiotable", level.parts.audiotable);
  writeFixtureFile(segmentsDir / "code", level.parts.code);
  writeFixtureFile(segmentsDir / "sequence_font_table.bin", level.parts.fontList);
  if (wrote) {
    for (std::size_t i = 0; i < level.parts.sequenceRows.size() && wrote; ++i) {
      const OotTableRow& row = level.parts.sequenceRows[i];
      if (row.size == 0) continue;
      const std::string name = "seq_" + std::to_string(i) + ".aseq";
      const std::span<const std::uint8_t> bytes(level.parts.audioseq.data() + row.romAddr, row.size);
      writeFixtureFile(seqDir / name, bytes);
    }
  }
  if (!wrote) {
    check(false, "OoT equivalence: cannot write the extracted fixture");
    std::filesystem::remove_all(root, ec);
    return;
  }
  std::string extractedDetail;
  const auto extracted = n64::buildSetFromExtractedFiles(root, n64::MmlAbiId::Oot, &extractedDetail);
  check(extracted.ok(), "OoT equivalence: the extracted-directory layout loads as a set");
  if (extracted.ok()) {
    const n64::N64SetImage& fromRom = located.value;
    const n64::N64SetImage& fromFiles = extracted.value;
    check(fromRom.abiHint == fromFiles.abiHint && fromFiles.abiHint == n64::MmlAbiId::Oot,
          "OoT equivalence: both routes resolve the oot ABI");
    check(fromRom.blobCount(n64::N64BlobKind::Sequence) ==
              fromFiles.blobCount(n64::N64BlobKind::Sequence),
          "OoT equivalence: both routes carry the same Sequence blob count");
    const n64::N64BlobKind kinds[] = {n64::N64BlobKind::AudioTables, n64::N64BlobKind::Soundfont,
                                      n64::N64BlobKind::SampleBank};
    bool payloadsEqual = true;
    for (const n64::N64BlobKind kind : kinds) {
      if (!sameBytes(fromRom.blob(kind), fromFiles.blob(kind))) payloadsEqual = false;
    }
    for (std::size_t i = 0; i < fromRom.blobCount(n64::N64BlobKind::Sequence) &&
                               fromRom.blobCount(n64::N64BlobKind::Sequence) ==
                                   fromFiles.blobCount(n64::N64BlobKind::Sequence);
         ++i) {
      if (!sameBytes(fromRom.blob(n64::N64BlobKind::Sequence, static_cast<int>(i)),
                     fromFiles.blob(n64::N64BlobKind::Sequence, static_cast<int>(i)))) {
        payloadsEqual = false;
      }
    }
    check(payloadsEqual,
          "OoT equivalence: AudioTables/Soundfont/SampleBank/Sequence payloads are byte-identical "
          "between the ROM-located and extracted sets");

    n64::N64ImportOptions importOptions;
    importOptions.sequenceIndex = 0;
    const auto importedRom = n64::importN64Set(fromRom, importOptions);
    const auto importedFiles = n64::importN64Set(fromFiles, importOptions);
    check(importedRom.ok() && importedFiles.ok(),
          "OoT equivalence: both sets import through importN64Set");
    if (importedRom.ok() && importedFiles.ok()) {
      const n64::N64Import& a = importedRom.value;
      const n64::N64Import& b = importedFiles.value;
      check(a.abi == n64::MmlAbiId::Oot && b.abi == n64::MmlAbiId::Oot,
            "OoT equivalence: both imports resolve oot");
      check(a.hasBank == b.hasBank, "OoT equivalence: both imports have the same bank state");
      check(a.stats.keptTracks == b.stats.keptTracks && a.stats.notes == b.stats.notes &&
                a.stats.emittedEvents == b.stats.emittedEvents &&
                a.stats.decode.commands == b.stats.decode.commands,
            "OoT equivalence: identical keptTracks/notes/emittedEvents/decode.commands");
      check(sameTrackStreams(a, b), "OoT equivalence: identical event streams (tick/opcode/operand)");
      check(!a.sequence.tracks.empty() && a.stats.notes > 0,
            "OoT equivalence: the imported model is non-empty (tracks>0, notes>0)");
    }
  }
  std::filesystem::remove_all(root, ec);
}

// ---- refusals: every incomplete/faked set is refused by name, never a half set --------------------------

void expectOotRefusal(const std::string& what, const base::Result<n64::N64SetImage>& result,
                      base::Code expectedCode, const std::string& first,
                      const std::string& second = {}) {
  ++gChecks;
  const bool ok = !result.ok() && result.error.code == expectedCode &&
                  result.error.detail.find(first) != std::string::npos &&
                  (second.empty() || result.error.detail.find(second) != std::string::npos);
  if (ok) {
    std::printf("PASS %s\n", what.c_str());
    return;
  }
  std::printf("FAIL %s: expected %s containing '%s'%s, got %s '%s'\n", what.c_str(),
              base::codeName(expectedCode), first.c_str(),
              second.empty() ? "" : (" and '" + second + "'").c_str(), base::codeName(result.error.code),
              result.error.detail.c_str());
  ++gFailures;
}

void testOotRefusals() {
  std::printf("-- OoT synthetic: refusals --\n");
  const n64::N64OotLocateOptions options = syntheticOotOptions();
  const OotRomLevel good = makeOotRomLevel(makeOotSequences());

  {
    const auto empty = n64::locateOotSet({}, options, nullptr, nullptr);
    expectOotRefusal("OoT refusal: empty image -> TooSmall", empty, base::Code::TooSmall,
                     "cartridge header");
    std::vector<std::uint8_t> swapped = good.rom.rom;
    for (std::size_t i = 0; i + 1 < swapped.size(); i += 2) std::swap(swapped[i], swapped[i + 1]);
    const auto notNormalised = n64::locateOotSet(swapped, options, nullptr, nullptr);
    expectOotRefusal("OoT refusal: a .v64-order image is refused (normalise first)", notNormalised,
                     base::Code::BadSignature, "not a normalised .z64");
  }

  // A cartridge that is not a Zelda64 title: no dmadata table AND a non-Zelda64 game code -> BadSignature
  // naming the arbitration. (A ROM whose game code is unknown but which DOES carry the structure locates:
  // the dmadata + AudioTable quad is stronger evidence than the header text — docs/166 §2.1.)
  {
    std::vector<std::uint8_t> blank = makeOotRomHeader("NSME");
    blank.resize(0x1000, 0);
    const auto result = n64::locateOotSet(blank, options, nullptr, nullptr);
    expectOotRefusal("OoT refusal: a non-Zelda64 cartridge is refused by name", result,
                     base::Code::BadSignature, "not an OoT/MM cartridge");
  }
  // A Zelda64 game code with no usable dmadata table -> CorruptHeader naming the missing table.
  {
    std::vector<std::uint8_t> blank = makeOotRomHeader("CZLE");
    blank.resize(0x4000, 0);
    const auto result = n64::locateOotSet(blank, options, nullptr, nullptr);
    expectOotRefusal("OoT refusal: no plausible dmadata table -> CorruptHeader", result,
                     base::Code::CorruptHeader, "dmadata");
  }
  // A corrupted dmadata entry: the chain law (each file starts where the previous one ended) is what fails,
  // and the refusal names the table and the entry.
  {
    OotRomLevel broken = good;
    const std::uint32_t entry2RomStartAt = kOotDmadataAt + 16 * 2 + 8;
    putU32(broken.rom.rom, entry2RomStartAt, readU32(broken.rom.rom, entry2RomStartAt) + 4);
    const auto result = n64::locateOotSet(broken.rom.rom, options, nullptr, nullptr);
    expectOotRefusal("OoT refusal: a truncated/corrupt dmadata table is named", result,
                     base::Code::CorruptHeader, "truncated/corrupt");
  }
  // A Yaz0 stream whose declared (decompressed) size disagrees with dmadata's vromEnd-vromStart is refused;
  // both a too-small and a too-large declaration are covered (the decompressor returns too few bytes or the
  // stream ends early, and the locator's own size check names the entry).
  {
    OotRomLevel bad = good;
    const std::uint32_t audiobankRomStart = bad.rom.romStart[0];
    const std::uint32_t declared = readU32(bad.rom.rom, audiobankRomStart + 4);
    putU32(bad.rom.rom, audiobankRomStart + 4, declared - 8);
    const auto result = n64::locateOotSet(bad.rom.rom, options, nullptr, nullptr);
    expectOotRefusal("OoT refusal: Yaz0 declared size smaller than dmadata's size is refused", result,
                     base::Code::CorruptHeader, "Yaz0");
  }
  {
    OotRomLevel bad = good;
    const std::uint32_t audiobankRomStart = bad.rom.romStart[0];
    const std::uint32_t declared = readU32(bad.rom.rom, audiobankRomStart + 4);
    putU32(bad.rom.rom, audiobankRomStart + 4, declared + 8);
    const auto result = n64::locateOotSet(bad.rom.rom, options, nullptr, nullptr);
    expectOotRefusal("OoT refusal: Yaz0 declared size larger than dmadata's size is refused", result,
                     base::Code::CorruptHeader, "Yaz0");
  }
  {
    OotRomLevel bad = good;
    bad.rom.rom[bad.rom.romStart[0]] = 'X';  // break the "Yaz0" magic
    const auto result = n64::locateOotSet(bad.rom.rom, options, nullptr, nullptr);
    expectOotRefusal("OoT refusal: a segment that is not a Yaz0 stream is named", result,
                     base::Code::CorruptHeader, "Yaz0");
  }
  // A missing audio segment: the sequence table's real sizes tile nothing, and the refusal names the missing
  // Audioseq (the walk is validated, not trusted).
  {
    const OotRomLevel missing = makeOotRomLevel(makeOotSequences(), /*includeAudioseq=*/false);
    const auto result = n64::locateOotSet(missing.rom.rom, options, nullptr, nullptr);
    expectOotRefusal("OoT refusal: a missing Audioseq segment is refused by name", result,
                     base::Code::CorruptHeader, "no consistent AudioTable quad", "Audioseq");
  }
  // No AudioTables in the code segment at all: no consistent quad.
  {
    const OotRomLevel noTables =
        makeOotRomLevel(makeOotSequences(), true, false, /*zeroCodeSegment=*/true);
    const auto result = n64::locateOotSet(noTables.rom.rom, options, nullptr, nullptr);
    expectOotRefusal("OoT refusal: a code segment with no AudioTables -> no consistent quad", result,
                     base::Code::CorruptHeader, "no consistent AudioTable quad");
  }
  // Sequences that START with the measured 0xD3 but do not decode: the N1 walker validation is what rejects
  // them. Turning `validateByDecode` off accepts the same fixture — the deliberate-break witness.
  {
    std::vector<std::vector<std::uint8_t>> undecodable;
    for (std::size_t i = 0; i < 3; ++i) {
      undecodable.push_back(std::vector<std::uint8_t>{0xD3, 0x60, 0x90, 0xFF, 0xFF});
    }
    const OotRomLevel level = makeOotRomLevel(undecodable);
    const auto result = n64::locateOotSet(level.rom.rom, options, nullptr, nullptr);
    expectOotRefusal("OoT refusal: 0xD3-first sequences that do not decode are refused", result,
                     base::Code::CorruptHeader, "no consistent AudioTable quad", "does not decode");
    n64::N64OotLocateOptions decodeOff = options;
    decodeOff.validateByDecode = false;
    const auto accepted = n64::locateOotSet(level.rom.rom, decodeOff, nullptr, nullptr);
    check(accepted.ok(),
          "OoT break: with the decode validation off the same undecodable fixture IS accepted (that check "
          "rejects it)");
    n64::N64OotLocateOptions firstOff = options;
    firstOff.validateSequenceFirstCommand = false;
    const auto stillRefused = n64::locateOotSet(level.rom.rom, firstOff, nullptr, nullptr);
    expectOotRefusal("OoT refusal: the decode check alone rejects the undecodable set", stillRefused,
                     base::Code::CorruptHeader, "does not decode");
  }
  // A decodable stream whose first command is not 0xD3: the measured first-command law is what rejects it.
  {
    std::vector<std::vector<std::uint8_t>> wrongFirst;
    for (std::size_t i = 0; i < 3; ++i) {
      wrongFirst.push_back(std::vector<std::uint8_t>{0xD5, 0x40, 0xFF});
    }
    const OotRomLevel level = makeOotRomLevel(wrongFirst);
    const auto result = n64::locateOotSet(level.rom.rom, options, nullptr, nullptr);
    expectOotRefusal("OoT refusal: a decodable stream that does not start 0xD3 is refused", result,
                     base::Code::CorruptHeader, "no consistent AudioTable quad",
                     "not the mutebhv command 0xD3");
    n64::N64OotLocateOptions firstOff = options;
    firstOff.validateSequenceFirstCommand = false;
    const auto accepted = n64::locateOotSet(level.rom.rom, firstOff, nullptr, nullptr);
    check(accepted.ok(),
          "OoT break: with the first-command validation off the same decodable fixture IS accepted (that "
          "check rejects it)");
  }
  // A consistent quad whose sequence table has ZERO real entries (all size-0 aliases): NoSequence, never a
  // set of fabricated empty songs.
  {
    const OotRomLevel zeroReal = makeOotRomLevel({}, true, /*pointerOnlySequenceTable=*/true);
    const auto result = n64::locateOotSet(zeroReal.rom.rom, options, nullptr, nullptr);
    expectOotRefusal("OoT refusal: a sequence table with zero real entries -> NoSequence", result,
                     base::Code::NoSequence, "zero real entries");
  }
  // Totality: a truncation sweep never returns a half set and never over-reads.
  {
    const std::size_t cuts[] = {0x10, 0x40, 0x80, 0x100, 0x140, 0x160, 0x2000, 0x2000 + 8};
    bool allRefused = true;
    for (const std::size_t cut : cuts) {
      if (cut >= good.rom.rom.size()) continue;
      const std::vector<std::uint8_t> truncated(
          good.rom.rom.begin(), good.rom.rom.begin() + static_cast<std::ptrdiff_t>(cut));
      const auto result = n64::locateOotSet(truncated, options, nullptr, nullptr);
      if (result.ok()) allRefused = false;
    }
    check(allRefused, "OoT refusal: a truncation sweep (8 cuts) never returns a half set");
  }
}

// ---- the fixture-gated real OoT ROM section (AKSEQ_N64_DIR = the repository root) -----------------------

int runOotRealRomSection() {
  const std::string directory = fixtureDirectory();
  if (directory.empty()) {
    std::printf("SKIP real-ROM: AKSEQ_N64_DIR is not set\n");
    return 3;
  }
  std::error_code ec;
  const std::filesystem::path root(directory);
  std::filesystem::path romPath = root / "Zelda64N64" /
                                  "Legend of Zelda, The - Ocarina of Time (USA) (Rev A).n64";
  bool found = !ec && std::filesystem::is_regular_file(romPath, ec) && !ec;
  if (!found) {
    romPath.clear();
    const std::filesystem::path zeldaDir = root / "Zelda64N64";
    if (!ec && std::filesystem::is_directory(zeldaDir, ec) && !ec) {
      for (std::filesystem::directory_iterator it(zeldaDir, ec), end; !ec && it != end;
           it.increment(ec)) {
        if (!it->is_regular_file(ec)) continue;
        const std::string extension = it->path().extension().string();
        if (extension == ".z64" || extension == ".v64" || extension == ".n64") {
          romPath = it->path();
          found = true;
          break;
        }
      }
    }
  }
  if (!found) {
    std::printf("SKIP real-ROM: no Zelda64 .z64/.v64/.n64 under %s\\Zelda64N64\n", directory.c_str());
    return 3;
  }
  const std::vector<std::uint8_t> raw = readWholeFile(romPath.string());
  if (raw.empty()) {
    check(false, "real OoT ROM: cannot read " + romPath.string());
    return 1;
  }
  const n64::N64RomProbe probe = n64::probeN64Rom(raw);
  if (probe.order == n64::N64RomOrder::Unknown) {
    check(false, "real OoT ROM: not an N64 image");
    return 1;
  }
  const std::vector<std::uint8_t> normalised = n64::normaliseN64Rom(raw, probe.order);
  std::printf("  fixture: %s (%zu bytes, dump order %d, game code %s, version %d)\n",
              romPath.filename().string().c_str(), raw.size(),
              static_cast<int>(probe.order), probe.gameCode.c_str(),
              static_cast<int>(probe.version));
  const n64::N64OotLocateOptions options;  // PRODUCTION DEFAULTS: no retail offset, no tuned count
  std::string detail;
  n64::N64OotLocatedBlobs located;
  const auto result = n64::locateOotSet(normalised, options, &detail, &located);
  if (!result.ok()) {
    check(false, "real OoT ROM: locateOotSet refused (" + std::string(base::codeName(result.error.code)) +
                     ": " + result.error.detail + ")");
    return gFailures == 0 ? 0 : 1;
  }
  check(true, "real OoT ROM: locateOotSet located the audio set");
  std::printf("  dmadata: offset=0x%X entries=%d yaz0=%d raw=%d decompressed=0x%X\n",
              static_cast<unsigned>(located.dmadataOffset), located.dmadataEntries,
              located.dmadataYaz0Entries, located.dmadataRawEntries,
              static_cast<unsigned>(located.decompressedImageBytes));
  std::printf(
      "  segments: Audiobank id=%d vrom=0x%X+%u; Audioseq id=%d vrom=0x%X+%u; Audiotable id=%d "
      "vrom=0x%X+%u; code id=%d vrom=0x%X+%u (Yaz0=%d rom=0x%X)\n",
      located.audiobankId, static_cast<unsigned>(located.audiobankVromStart),
      static_cast<unsigned>(located.audiobankSize), located.audioseqId,
      static_cast<unsigned>(located.audioseqVromStart), static_cast<unsigned>(located.audioseqSize),
      located.audiotableId, static_cast<unsigned>(located.audiotableVromStart),
      static_cast<unsigned>(located.audiotableSize), located.codeId,
      static_cast<unsigned>(located.codeVromStart), static_cast<unsigned>(located.codeSize),
      located.codeIsYaz0 ? 1 : 0, static_cast<unsigned>(located.codeRomStart));
  std::printf(
      "  audio tables: soundfont code+0x%X [%d], sequence code+0x%X [%d], samplebank code+0x%X [%d], "
      "font list code+0x%X [%u bytes]\n",
      static_cast<unsigned>(located.soundfontTableCodeOffset), located.soundfontTableEntries,
      static_cast<unsigned>(located.sequenceTableCodeOffset), located.sequenceTableEntries,
      static_cast<unsigned>(located.sampleBankTableCodeOffset), located.sampleBankTableEntries,
      static_cast<unsigned>(located.sequenceFontListCodeOffset),
      static_cast<unsigned>(located.sequenceFontListSize));
  std::printf("  sequences: %d real of %d entries (%d size-0 aliases), %d blobs, decode %d/%d\n",
              located.sequenceRealEntries, located.sequenceTableEntries,
              located.sequencePointerEntries, located.sequenceBlobCount, located.sequenceDecoded,
              located.sequenceRealEntries);
  std::printf("  report:\n%s", detail.c_str());

  // PIN THE MEASURED BUILD. These numbers are VERSION DATA (docs/166 §2.3/§2.4/§3.5, measured on the user's
  // OoT NTSC 1.1 / USA Rev A cartridge = this fixture), not format constants; another Zelda64 revision may
  // differ legitimately, so the pin applies to this game code + image size and a different ROM only prints
  // the measured delta. The values here are what this fixture actually measures (verified 2026-11-09).
  const bool isMeasuredNtsc11 = probe.gameCode == "CZLE" && normalised.size() == 33554432u;
  if (isMeasuredNtsc11) {
    check(located.dmadataOffset == 0x7430u && located.dmadataEntries == 1510 &&
              located.dmadataYaz0Entries == 1456 && located.dmadataRawEntries == 54 &&
              located.decompressedImageBytes == 0x347F000u,
          "real OoT ntsc-1.1: dmadata 0x7430, 1510 entries, 1456 Yaz0, decompressed 0x347F000");
    check(located.audiobankId == 3 && located.audioseqId == 4 && located.audiotableId == 5 &&
              located.codeId == 27,
          "real OoT ntsc-1.1: audio segment dmadata ids 3(Audiobank)/4(Audioseq)/5(Audiotable)/27(code)");
    check(located.audiobankVromStart == 0xD390u && located.audiobankSize == 117328u &&
              located.audioseqVromStart == 0x29DE0u && located.audioseqSize == 325264u &&
              located.audiotableVromStart == 0x79470u && located.audiotableSize == 4590288u &&
              located.codeVromStart == 0xA87000u && located.codeSize == 1064688u,
          "real OoT ntsc-1.1: segment sizes/offsets match docs/166 §2.3 (117328/325264/4590288/1064688)");
    check(located.soundfontTableCodeOffset == 0x102860u && located.soundfontTableEntries == 38 &&
              located.sequenceTableCodeOffset == 0x102C90u && located.sequenceTableEntries == 110 &&
              located.sampleBankTableCodeOffset == 0x103380u &&
              located.sampleBankTableEntries == 7 &&
              located.sequenceFontListCodeOffset == 0x102AD0u &&
              located.sequenceFontListSize == 448u,
          "real OoT ntsc-1.1: AudioTable code offsets/counts and the 448-byte font list match docs/166 "
          "§2.4/§3.5");
    check(located.sequenceRealEntries == 109 && located.sequencePointerEntries == 1 &&
              located.sequenceBlobCount == 109,
          "real OoT ntsc-1.1: 109 real sequences + the single alias (not packed as a song)");
    check(detail.find("aliases=87->40") != std::string::npos,
          "real OoT ntsc-1.1: the report names the 87->40 NA_BGM_FILE_SELECT alias");
    check(located.sequenceDecoded >= 1 &&
              located.sequenceDecodeFailed ==
                  located.sequenceRealEntries - located.sequenceDecoded,
          "real OoT ntsc-1.1: the decode tally accounts for every real sequence (no silent drop)");
  } else {
    std::printf("  note: ROM is not the measured OoT ntsc-1.1 (USA Rev A) build; the measured values above "
                "are printed, not pinned (version data, docs/166 §2.4)\n");
  }

  // ---- end-to-end: the located set imports through importN64Set (the point of this increment) ----------
  const n64::N64SetImage& set = result.value;
  int importedCount = 0;
  int refusedCount = 0;
  int firstMusicIndex = -1;
  int firstTracks = 0;
  int firstNotes = 0;
  std::string firstRefusal;
  std::string bankReason;
  for (int index = 0; index < located.sequenceBlobCount; ++index) {
    n64::N64ImportOptions importOptions;
    importOptions.sequenceIndex = index;
    const auto imported = n64::importN64Set(set, importOptions);
    if (!imported.ok()) {
      ++refusedCount;
      if (firstRefusal.empty()) {
        firstRefusal = "blob " + std::to_string(index) + ": " +
                       std::string(base::codeName(imported.error.code)) + ": " +
                       imported.error.detail;
      }
      continue;
    }
    ++importedCount;
    const n64::N64Import& value = imported.value;
    if (firstMusicIndex < 0 && !value.sequence.tracks.empty() && value.stats.notes > 0) {
      firstMusicIndex = index;
      firstTracks = static_cast<int>(value.sequence.tracks.size());
      firstNotes = value.stats.notes;
      bankReason.clear();
      for (const std::string& line : value.stats.diagnostics) {
        if (line.find("bank: EMPTY (degraded:") != std::string::npos) {
          bankReason = line;
          break;
        }
      }
      if (bankReason.empty()) {
        for (const std::string& line : value.stats.diagnostics) {
          if (line.find("bank: transcode:") != std::string::npos ||
              line.find("bank: Zelda64 set:") != std::string::npos) {
            bankReason = line;
            break;
          }
        }
      }
      check(value.abi == n64::MmlAbiId::Oot, "real OoT import: the resolved ABI is oot");
      check(value.versionText.find("oot ABI") != std::string::npos,
            "real OoT import: versionText names the oot ABI");
      // THE BANK STATE IS READ FROM THE TREE, NOT ASSUMED. This increment's scope is the locator; the Zelda64
      // soundfont transcode is a separate increment and it has LANDED in this checkout (the parallel N2b
      // work), so the honest check is that whatever state is reported is NAMED and coherent: a degraded
      // import says why, and a built bank is a real bank (articulations), never a half-built one. When that
      // increment is absent/disabled, `hasBank == false` and the named degraded line is asserted instead.
      if (!value.hasBank) {
        check(!value.bankLabel.empty() && value.bankLabel.find("EMPTY") != std::string::npos,
              "real OoT import: hasBank == false is reported as an EMPTY (degraded) bank label");
        check(!bankReason.empty() && bankReason.find("Zelda64") != std::string::npos,
              "real OoT import: the degraded bank carries its NAMED reason");
      } else {
        check(!value.bankLabel.empty() && value.bankLabel.find("EMPTY") == std::string::npos,
              "real OoT import: the built bank's label names it (not an EMPTY placeholder)");
        check(value.stats.bankArticulations > 0 &&
                  value.bank.articulations.size() ==
                      static_cast<std::size_t>(value.stats.bankArticulations),
              "real OoT import: hasBank == true is a REAL bank (articulations > 0)");
      }
      std::printf(
          "  import: first non-empty music sequence is set blob %d (%zu track(s), %d note(s)); %s "
          "(hasBank=%d, %d articulation(s))\n",
          index, value.sequence.tracks.size(), value.stats.notes, bankReason.c_str(),
          value.hasBank ? 1 : 0, value.stats.bankArticulations);
    }
  }
  std::printf("  imports: %d of %d located sequences import; %d refused", importedCount,
              located.sequenceBlobCount, refusedCount);
  if (!firstRefusal.empty()) std::printf(" (first refusal: %s)", firstRefusal.c_str());
  std::printf("\n");
  check(importedCount > 0, "real OoT import: located sequences import through importN64Set");
  check(firstMusicIndex >= 0 && firstTracks > 0 && firstNotes > 0,
        "real OoT import: the first non-empty music sequence imports to a non-empty model (tracks>0, "
        "notes>0)");
  return gFailures == 0 ? 0 : 1;
}

// ---- the fixture-gated real MAJORA'S MASK ROM section (AKSEQ_N64_DIR = the repository root) ---------------
//
// MM's dmadata carries 17 zero-fill (SYMS) rows in the MIDDLE of the table (idx 8/9/21 plus 14 small subfile
// markers) whose romStart == romEnd == 0xFFFFFFFF and whose VROM ranges are real (zeros in the decompressed
// image). The previous walk skipped such a row WITHOUT advancing the VROM cursor, so the next entry looked
// 647,776 bytes away and the whole cartridge was refused ("entry 10: a VROM gap of 647776 bytes ..."). This
// section pins the fixed walk end to end: 1552-entry table, 17 zero-fill rows, audio segments idx 3/4/5, code
// idx 31, the 41/128/3 AudioTables and the 528-byte font list, and an import of a real MM song.
int runMmRealRomSection() {
  const std::string directory = fixtureDirectory();
  if (directory.empty()) {
    std::printf("SKIP real-MM-ROM: AKSEQ_N64_DIR is not set\n");
    return 3;
  }
  std::error_code ec;
  const std::filesystem::path mmDir = std::filesystem::path(directory) / "zelda64_mm_n64";
  if (!std::filesystem::is_directory(mmDir, ec) || ec) {
    std::printf("SKIP real-MM-ROM: no zelda64_mm_n64 folder under %s\n", directory.c_str());
    return 3;
  }
  std::filesystem::path romPath;
  for (std::filesystem::directory_iterator it(mmDir, ec), end; !ec && it != end; it.increment(ec)) {
    if (!it->is_regular_file(ec)) continue;
    const std::string extension = it->path().extension().string();
    if (extension == ".z64" || extension == ".v64" || extension == ".n64") {
      romPath = it->path();
      break;
    }
  }
  if (romPath.empty()) {
    std::printf("SKIP real-MM-ROM: no .z64/.v64/.n64 under %s\n", mmDir.string().c_str());
    return 3;
  }
  const std::vector<std::uint8_t> raw = readWholeFile(romPath.string());
  if (raw.empty()) {
    check(false, "real MM ROM: cannot read " + romPath.string());
    return 1;
  }
  const n64::N64RomProbe probe = n64::probeN64Rom(raw);
  if (probe.order == n64::N64RomOrder::Unknown) {
    check(false, "real MM ROM: not an N64 image");
    return 1;
  }
  const std::vector<std::uint8_t> normalised = n64::normaliseN64Rom(raw, probe.order);
  std::printf("  fixture: %s (%zu bytes, dump order %d, game code %s, version %d)\n",
              romPath.filename().string().c_str(), raw.size(),
              static_cast<int>(probe.order), probe.gameCode.c_str(),
              static_cast<int>(probe.version));
  const n64::N64OotLocateOptions options;  // PRODUCTION DEFAULTS: no retail offset, no tuned count
  std::string detail;
  n64::N64OotLocatedBlobs located;
  const auto result = n64::locateOotSet(normalised, options, &detail, &located);
  if (!result.ok()) {
    check(false, "real MM ROM: locateOotSet refused (" + std::string(base::codeName(result.error.code)) +
                     ": " + result.error.detail + ")");
    return gFailures == 0 ? 0 : 1;
  }
  check(true, "real MM ROM: locateOotSet located the audio set (dmadata zero-fill rows accepted)");
  check(result.value.abiHint == n64::MmlAbiId::Mm,
        "real MM ROM: the NZS* game code selects the Mm ABI");
  std::printf("  dmadata: offset=0x%X entries=%d yaz0=%d raw=%d zero-fill=%d decompressed=0x%X\n",
              static_cast<unsigned>(located.dmadataOffset), located.dmadataEntries,
              located.dmadataYaz0Entries, located.dmadataRawEntries, located.dmadataZeroFillEntries,
              static_cast<unsigned>(located.decompressedImageBytes));
  std::printf(
      "  segments: Audiobank id=%d vrom=0x%X+%u; Audioseq id=%d vrom=0x%X+%u; Audiotable id=%d "
      "vrom=0x%X+%u; code id=%d vrom=0x%X+%u (Yaz0=%d rom=0x%X)\n",
      located.audiobankId, static_cast<unsigned>(located.audiobankVromStart),
      static_cast<unsigned>(located.audiobankSize), located.audioseqId,
      static_cast<unsigned>(located.audioseqVromStart), static_cast<unsigned>(located.audioseqSize),
      located.audiotableId, static_cast<unsigned>(located.audiotableVromStart),
      static_cast<unsigned>(located.audiotableSize), located.codeId,
      static_cast<unsigned>(located.codeVromStart), static_cast<unsigned>(located.codeSize),
      located.codeIsYaz0 ? 1 : 0, static_cast<unsigned>(located.codeRomStart));
  std::printf(
      "  audio tables: soundfont code+0x%X [%d], sequence code+0x%X [%d], samplebank code+0x%X [%d], "
      "font list code+0x%X [%u bytes]\n",
      static_cast<unsigned>(located.soundfontTableCodeOffset), located.soundfontTableEntries,
      static_cast<unsigned>(located.sequenceTableCodeOffset), located.sequenceTableEntries,
      static_cast<unsigned>(located.sampleBankTableCodeOffset), located.sampleBankTableEntries,
      static_cast<unsigned>(located.sequenceFontListCodeOffset),
      static_cast<unsigned>(located.sequenceFontListSize));
  std::printf("  sequences: %d real of %d entries (%d size-0 aliases), %d blobs, decode %d/%d\n",
              located.sequenceRealEntries, located.sequenceTableEntries,
              located.sequencePointerEntries, located.sequenceBlobCount, located.sequenceDecoded,
              located.sequenceRealEntries);
  std::printf("  report:\n%s", detail.c_str());

  // PIN THE MEASURED BUILD: MM n64-us (USA), game code NZSE, 32 MiB. These are VERSION DATA (docs/166 §2.4's
  // MM column plus this round's measurements of the user's cartridge), so a different revision only prints
  // the delta instead of failing.
  const bool isMeasuredN64Us = probe.gameCode == "NZSE" && normalised.size() == 33554432u;
  if (isMeasuredN64Us) {
    check(located.dmadataOffset == 0x1A500u && located.dmadataEntries == 1552 &&
              located.dmadataYaz0Entries == 1513 && located.dmadataRawEntries == 22 &&
              located.dmadataZeroFillEntries == 17 &&
              located.decompressedImageBytes == 0x2EE8000u,
          "real MM n64-us: dmadata 0x1A500, 1552 entries, 1513 Yaz0, 22 raw, 17 zero-fill, image 0x2EE8000");
    check(located.audiobankId == 3 && located.audioseqId == 4 && located.audiotableId == 5 &&
              located.codeId == 31,
          "real MM n64-us: audio segment dmadata ids 3(Audiobank)/4(Audioseq)/5(Audiotable)/31(code)");
    check(located.audiobankVromStart == 0x020700u && located.audiobankSize == 156656u &&
              located.audioseqVromStart == 0x046AF0u && located.audioseqSize == 332928u &&
              located.audiotableVromStart == 0x097F70u && located.audiotableSize == 5539696u &&
              located.codeVromStart == 0xB3C000u && located.codeSize == 1303776u,
          "real MM n64-us: segment sizes/offsets match docs/166 §2.4 (156656/332928/5539696/1303776)");
    check(located.soundfontTableCodeOffset == 0x13B6C0u && located.soundfontTableEntries == 41 &&
              located.sequenceTableCodeOffset == 0x13BB70u && located.sequenceTableEntries == 128 &&
              located.sampleBankTableCodeOffset == 0x13C380u && located.sampleBankTableEntries == 3 &&
              located.sequenceFontListCodeOffset == 0x13B960u &&
              located.sequenceFontListSize == 528u,
          "real MM n64-us: AudioTable code offsets/counts and the 528-byte font list match docs/166 §2.4");
    check(located.sequenceRealEntries == 123 && located.sequencePointerEntries == 5 &&
              located.sequenceBlobCount == 123,
          "real MM n64-us: 123 real sequences + 5 pointer aliases (not packed as songs)");
    check(detail.find("aliases=35->22,40->24,86->60,96->87,97->81") != std::string::npos,
          "real MM n64-us: the report names the five MM sequence aliases");
    check(detail.find("17 zero-fill") != std::string::npos,
          "real MM n64-us: the report names the 17 dmadata zero-fill rows");
    check(detail.find("audio_tables_discovery=structural: entry-size sums equal the segment sizes") !=
              std::string::npos,
          "real MM n64-us: the report names the STRUCTURAL AudioTable discovery and its size-sum evidence");
    check(located.sequenceDecoded >= 1 &&
              located.sequenceDecodeFailed == located.sequenceRealEntries - located.sequenceDecoded,
          "real MM n64-us: the decode tally accounts for every real sequence (no silent drop)");
  } else {
    std::printf("  note: ROM is not the measured MM n64-us (USA) build; the measured values above are "
                "printed, not pinned (version data, docs/166 §2.4)\n");
  }

  // ---- end to end: an MM song imports through importN64Set --------------------------------------------
  const n64::N64SetImage& set = result.value;
  int importedCount = 0;
  int firstMusicIndex = -1;
  int firstTracks = 0;
  int firstNotes = 0;
  for (int index = 0; index < located.sequenceBlobCount; ++index) {
    n64::N64ImportOptions importOptions;
    importOptions.sequenceIndex = index;
    const auto imported = n64::importN64Set(set, importOptions);
    if (!imported.ok()) continue;
    ++importedCount;
    const n64::N64Import& value = imported.value;
    if (firstMusicIndex < 0 && !value.sequence.tracks.empty() && value.stats.notes > 0) {
      firstMusicIndex = index;
      firstTracks = static_cast<int>(value.sequence.tracks.size());
      firstNotes = value.stats.notes;
      check(value.abi == n64::MmlAbiId::Mm, "real MM import: the resolved ABI is mm");
      std::printf("  import: first non-empty music sequence is set blob %d (%d track(s), %d note(s))\n",
                  index, firstTracks, firstNotes);
    }
  }
  check(importedCount > 0, "real MM import: located sequences import through importN64Set");
  check(firstMusicIndex >= 0 && firstTracks > 0 && firstNotes > 0,
        "real MM import: the first non-empty music sequence imports to a non-empty model");
  return gFailures == 0 ? 0 : 1;
}

}  // namespace

int main() {
  std::printf(
      "n64_locate: synthetic SM64 + OoT(-shaped) ROM locators + refusals + fixture-gated real ROMs\n");
  testHappyPath();
  testDecoys();
  testChainPreference();
  testRefusals();
  testVariableCountFallback();
  testOotHappyPath();
  testOotExtractedEquivalence();
  testOotRefusals();

  if (gFailures != 0) {
    std::printf("n64_locate: FAIL - %d check(s), %d failure(s) (synthetic section)\n", gChecks,
                gFailures);
    return 1;
  }
  const std::string fixture = fixtureDirectory();
  if (fixture.empty()) {
    std::printf(
        "n64_locate: PASS - %d synthetic check(s); real-ROM section SKIPPED (no AKSEQ_N64_DIR fixture)\n",
        gChecks);
    return 3;
  }
  const int sm64Real = runRealRomSection();
  const int ootReal = runOotRealRomSection();
  const int mmReal = runMmRealRomSection();
  if (sm64Real == 1 || ootReal == 1 || mmReal == 1 || gFailures != 0) {
    std::printf("n64_locate: FAIL - %d check(s), %d failure(s)\n", gChecks, gFailures);
    return 1;
  }
  if (sm64Real == 3 && ootReal == 3 && mmReal == 3) {
    std::printf(
        "n64_locate: PASS - %d synthetic check(s); real-ROM sections SKIPPED (no fixture ROM under %s)\n",
        gChecks, fixture.c_str());
    return 3;
  }
  std::printf("n64_locate: PASS - %d check(s), 0 failure(s)\n", gChecks);
  return 0;
}
