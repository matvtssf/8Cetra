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
#include "akseq/codec/n64/n64_rom.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <span>
#include <string>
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

}  // namespace

int main() {
  std::printf(
      "n64_locate: synthetic SM64-shaped ROM locator (N5b-SM64) + refusals + fixture-gated real ROM\n");
  testHappyPath();
  testDecoys();
  testChainPreference();
  testRefusals();

  if (gFailures != 0) {
    std::printf("n64_locate: FAIL - %d check(s), %d failure(s) (synthetic section)\n", gChecks,
                gFailures);
    return 1;
  }
  const int realResult = runRealRomSection();
  if (realResult == 3) {
    std::printf(
        "n64_locate: PASS - %d synthetic check(s); real-ROM section SKIPPED (no AKSEQ_N64_DIR fixture)\n",
        gChecks);
    return 3;
  }
  if (realResult != 0 || gFailures != 0) {
    std::printf("n64_locate: FAIL - %d check(s), %d failure(s)\n", gChecks, gFailures);
    return 1;
  }
  std::printf("n64_locate: PASS - %d check(s), 0 failure(s)\n", gChecks);
  return 0;
}
