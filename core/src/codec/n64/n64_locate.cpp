// Akao Sequencer — Nintendo 64 ROM audio locator: Super Mario 64 (implementation).
//
// THE FOUR BLOBS ARE FOUND BY STRUCTURE, NEVER BY OFFSET. This file contains no retail ROM address and no
// version table; it scans the normalised image for ALSeqFile headers of the three documented kinds (s16
// magic 1/.ctl, 2/.tbl, 3/gMusicData), validates each candidate's envelope, tiling, 16-alignment and record
// headers, validates the located sequences by decoding them, and then chooses the best COMPLETE set, with
// the linker's contiguous-array law (ctl_end == tbl_start, tbl_end == gMusicData_start, gBankSetsData after)
// as the preferred evidence (docs/165 §2.3, docs/167 §167.8.2). Anything that cannot be completed is refused
// by name, never returned as a half set.
//
// The `[?]`-free measured laws used (docs/165 §2, §10; docs/170 §7): .ctl/.tbl are ALSeqFiles of 38 entries;
// gMusicData is an ALSeqFile of 35 entries whose blobs tile it exactly; every sequence starts 0xD3; the bank
// record header's 4th word is a BCD date; gBankSetsData is 35 u16 offsets followed by {u8 count; u8 ids}*
// records (46 ids total) zero-padded to align16(max record end) by the decomp's own writer.
//
// Note on the blob sizes: the ALSeqFile headers carry entry spans, not the array sizes. The winning
// candidate's sizes come from the NEXT blob's start (the contiguous chain), which is exactly how the linker
// laid the four arrays out; a candidate accepted without adjacency uses align16(needed end) and says so in
// the report.

#include "akseq/codec/n64/n64_locate.h"

#include "akseq/codec/n64/mml_seq.h"
#include "akseq/codec/n64/n64_rom.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <limits>
#include <string>
#include <utility>
#include <vector>

namespace akseq::codec::n64 {
namespace {

// The ALSeqFile `s16 revision` field is used as a TYPE MAGIC (docs/165 §2.3): 1 .ctl, 2 .tbl, 3 gMusicData.
constexpr std::uint16_t kMagicCtl = 1;
constexpr std::uint16_t kMagicTbl = 2;
constexpr std::uint16_t kMagicSequences = 3;

// The measured first command of every SM64 sequence: DRAM `seq_setmutebhv` (docs/165 §2.3, §6.1).
constexpr std::uint8_t kSequenceFirstCommand = 0xD3;

// Sanity bounds before a count can drive a loop or an allocation.
constexpr std::uint32_t kMaxTableEntries = 1024;
constexpr std::uint32_t kMaxBankCount = 256;
constexpr std::uint32_t kMaxInstrumentsPerBank = 256;
constexpr std::uint32_t kMaxDrumsPerBank = 256;

std::uint16_t readU16(std::span<const std::uint8_t> bytes, std::size_t offset) noexcept {
  return static_cast<std::uint16_t>((static_cast<std::uint32_t>(bytes[offset]) << 8) |
                                    static_cast<std::uint32_t>(bytes[offset + 1]));
}

std::uint32_t readU32(std::span<const std::uint8_t> bytes, std::size_t offset) noexcept {
  return (static_cast<std::uint32_t>(bytes[offset]) << 24) |
         (static_cast<std::uint32_t>(bytes[offset + 1]) << 16) |
         (static_cast<std::uint32_t>(bytes[offset + 2]) << 8) |
         static_cast<std::uint32_t>(bytes[offset + 3]);
}

std::uint32_t align16(std::uint32_t value) noexcept { return (value + 15u) & ~15u; }

std::string hexText(std::uint32_t value) {
  char buffer[16] = {};
  std::snprintf(buffer, sizeof(buffer), "0x%X", static_cast<unsigned>(value));
  return buffer;
}

// A candidate table's kind. The values are the ALSeqFile `s16 revision` TYPE MAGIC (docs/165 §2.3): 1 .ctl,
// 2 .tbl, 3 gMusicData — so the same byte is both the kind tag and the header's first field.
enum class TableKind : std::uint8_t { Ctl = 1, Tbl = 2, Sequences = 3 };

const char* tableKindName(TableKind kind) noexcept {
  switch (kind) {
    case TableKind::Ctl: return ".ctl";
    case TableKind::Tbl: return ".tbl";
    case TableKind::Sequences: return "gMusicData";
  }
  return "table";
}

// One `{s32 offset; u32 len}` ALSeqData record; `offset` is relative to the ALSeqFile's own base (docs/165
// §2.3: alSeqFileNew adds the blob base).
struct AlEntry {
  std::uint32_t offset = 0;
  std::uint32_t size = 0;
};

// One validated ALSeqFile candidate. `neededEnd` is the blob-relative end of the last byte any entry uses; an
// asset size may be larger (the linker's array padding, measured ctl +64 / tbl +16).
struct Candidate {
  TableKind kind = TableKind::Ctl;
  std::uint32_t offset = 0;  // absolute image offset of the ALSeqFile
  std::uint32_t headerBytes = 0;
  std::uint32_t neededEnd = 0;
  std::vector<AlEntry> entries;
  int score = 0;
  // Decode validation of the sequences candidate (`validateByDecode`). Cached because every set combination
  // that uses this candidate would otherwise decode the same sequences again. Sequence 0 must decode; a
  // per-sequence refusal beyond that is counted and reported (a decoder/format edge on one song is a
  // per-song failure the importer names, not evidence that the whole set is not MML — docs/168 §168.8
  // acceptance 4 "every located song imports or is named").
  bool decodeChecked = false;
  bool decodeOk = false;
  int decodeDecodedCount = 0;
  int decodeFailedCount = 0;
  std::string decodeDetail;
};

// The BCD date the build writes into a bank record's 16-byte header (docs/165 §10.2). It is provenance, not
// runtime data, but a plausible BCD date is a very strong discriminator: random bytes almost never encode
// 1990-01-01..2030-12-31 in packed BCD.
bool plausibleBcdDate(std::uint32_t value) noexcept {
  for (int k = 0; k < 8; ++k) {
    if (((value >> (4 * k)) & 0xF) > 9) return false;
  }
  return value >= 0x19900101u && value <= 0x20301231u;
}

// Validate one candidate ALSeqFile at `at` (which the scanner only proposes when magic+count already match).
// Every failure is named in `why`; the caller records candidates that pass and may report the reasons the
// others did not.
bool parseAlSeqCandidate(std::span<const std::uint8_t> rom, std::uint32_t at, TableKind kind,
                         int expectedCount, const N64Sm64LocateOptions& options, Candidate* out,
                         std::string* why) {
  if (expectedCount <= 0 || static_cast<std::uint32_t>(expectedCount) > kMaxTableEntries) {
    *why = "expected entry count " + std::to_string(expectedCount) + " is outside 1.." +
           std::to_string(kMaxTableEntries);
    return false;
  }
  if (static_cast<std::uint64_t>(at) + 4 > rom.size()) {
    *why = "header past the image end";
    return false;
  }
  const std::uint16_t magic = readU16(rom, at);
  if (magic != static_cast<std::uint16_t>(kind)) {
    *why = "magic " + std::to_string(magic) + " is not " + std::to_string(static_cast<int>(kind));
    return false;
  }
  const std::uint16_t count = readU16(rom, at + 2);
  const std::size_t countSize = static_cast<std::size_t>(expectedCount);
  if (count != static_cast<std::uint16_t>(expectedCount)) {
    *why = "entry count " + std::to_string(count) + " is not " + std::to_string(expectedCount);
    return false;
  }
  const std::uint32_t headerBytes = align16(static_cast<std::uint32_t>(4u + 8u * countSize));
  if (static_cast<std::uint64_t>(at) + headerBytes > rom.size()) {
    *why = "aligned header of " + std::to_string(headerBytes) + " bytes is past the image end";
    return false;
  }

  Candidate candidate;
  candidate.kind = kind;
  candidate.offset = at;
  candidate.headerBytes = headerBytes;
  candidate.entries.reserve(countSize);

  std::uint64_t lastEnd = headerBytes;
  for (std::size_t i = 0; i < countSize; ++i) {
    const std::uint32_t entryOffset = readU32(rom, at + 4 + 8 * i);
    const std::uint32_t entrySize = readU32(rom, at + 8 + 8 * i);
    const std::string entryText = "entry " + std::to_string(i);
    if (entryOffset % 16 != 0) {
      *why = entryText + " offset " + hexText(entryOffset) + " is not 16-aligned";
      return false;
    }
    if (entrySize == 0 || entrySize % 16 != 0) {
      *why = entryText + " size " + std::to_string(entrySize) + " is not a positive multiple of 16";
      return false;
    }
    if (entryOffset < headerBytes) {
      *why = entryText + " offset " + hexText(entryOffset) + " starts inside the " +
             std::to_string(headerBytes) + "-byte header";
      return false;
    }
    if (static_cast<std::uint64_t>(at) + entryOffset + entrySize > rom.size()) {
      *why = entryText + " span " + hexText(entryOffset) + "+" + std::to_string(entrySize) +
             " is past the image end";
      return false;
    }
    if (i == 0 && entryOffset != headerBytes) {
      *why = "first entry offset " + hexText(entryOffset) + " is not the aligned header end " +
             hexText(headerBytes);
      return false;
    }
    candidate.entries.push_back(AlEntry{entryOffset, entrySize});
    lastEnd = std::max<std::uint64_t>(lastEnd, static_cast<std::uint64_t>(entryOffset) + entrySize);
  }
  if (lastEnd > std::numeric_limits<std::uint32_t>::max()) {
    *why = "entries end past 4 GiB";
    return false;
  }
  candidate.neededEnd = static_cast<std::uint32_t>(lastEnd);

  switch (kind) {
    case TableKind::Ctl: {
      // 38 bank records tile the blob from the header to its end (docs/165 §2.3/§10.2).
      for (std::size_t i = 1; i < candidate.entries.size(); ++i) {
        if (candidate.entries[i].offset !=
            candidate.entries[i - 1].offset + candidate.entries[i - 1].size) {
          *why = ".ctl records do not tile: entry " + std::to_string(i) + " starts at " +
                 hexText(candidate.entries[i].offset) + ", previous ends at " +
                 hexText(candidate.entries[i - 1].offset + candidate.entries[i - 1].size);
          return false;
        }
      }
      for (std::size_t i = 0; i < candidate.entries.size(); ++i) {
        const std::uint32_t record = at + candidate.entries[i].offset;
        const std::uint32_t numInstruments = readU32(rom, record);
        const std::uint32_t numDrums = readU32(rom, record + 4);
        const std::uint32_t shared = readU32(rom, record + 8);
        const std::uint32_t date = readU32(rom, record + 12);
        if (numInstruments > kMaxInstrumentsPerBank || numDrums > kMaxDrumsPerBank || shared > 1 ||
            !plausibleBcdDate(date)) {
          *why = "bank record " + std::to_string(i) + " header is implausible (numInstruments=" +
                 std::to_string(numInstruments) + ", numDrums=" + std::to_string(numDrums) +
                 ", sharedSampleBank=" + std::to_string(shared) + ", date=" + hexText(date) + ")";
          return false;
        }
      }
      candidate.score = 30 + 10 + 10;  // envelope + tiling + record headers
      break;
    }
    case TableKind::Tbl: {
      // 38 sample-bank entries; shared banks repeat entries and need not be sorted (docs/165 §10.3), so only
      // the in-bounds, aligned envelope is validated here.
      candidate.score = 30;
      break;
    }
    case TableKind::Sequences: {
      // The 35 sequence blobs tile gMusicData exactly, and every blob starts with the SEQ script's first
      // command, `seq_setmutebhv` (docs/165 §2.3).
      for (std::size_t i = 1; i < candidate.entries.size(); ++i) {
        if (candidate.entries[i].offset !=
            candidate.entries[i - 1].offset + candidate.entries[i - 1].size) {
          *why = "sequence entries do not tile: entry " + std::to_string(i) + " starts at " +
                 hexText(candidate.entries[i].offset) + ", previous ends at " +
                 hexText(candidate.entries[i - 1].offset + candidate.entries[i - 1].size);
          return false;
        }
      }
      if (options.validateSequenceFirstCommand) {
        for (std::size_t i = 0; i < candidate.entries.size(); ++i) {
          const std::uint8_t first = rom[at + candidate.entries[i].offset];
          if (first != kSequenceFirstCommand) {
            *why = "sequence " + std::to_string(i) + " starts 0x" + hexText(first) +
                   ", not the mutebhv command 0xD3";
            return false;
          }
        }
      }
      candidate.score = 30 + 10 + (options.validateSequenceFirstCommand ? 10 : 0);
      break;
    }
  }
  *out = std::move(candidate);
  return true;
}

// The gBankSetsData blob (docs/165 §2.4): 35 u16 offsets (table first, so the first offset is 2*count), then
// per sequence {u8 count; u8 bankIds[count]}; the decomp's writer zero-pads to align16(max record end). No
// magic, so the record structure (offsets ascending and in range, ids below the bank count, the measured
// assignment total) is the validation.
struct BankSetsInfo {
  std::uint32_t offset = 0;
  std::uint32_t size = 0;
  int assignments = 0;
  int score = 0;
};

bool parseBankSets(std::span<const std::uint8_t> rom, std::uint32_t at, int sequenceCount, int bankCount,
                   const N64Sm64LocateOptions& options, bool enforceAssignmentCount, BankSetsInfo* out,
                   std::string* why) {
  if (sequenceCount <= 0 || bankCount <= 0) {
    *why = "no bank/sequence count to validate the bank sets against";
    return false;
  }
  const std::uint32_t tableBytes = static_cast<std::uint32_t>(2 * sequenceCount);
  if (static_cast<std::uint64_t>(at) + tableBytes > rom.size()) {
    *why = "bank-sets offset table at " + hexText(at) + " is past the image end";
    return false;
  }
  std::vector<std::uint32_t> offsets(static_cast<std::size_t>(sequenceCount), 0);
  for (int i = 0; i < sequenceCount; ++i) {
    const std::uint32_t recordOffset = readU16(rom, at + static_cast<std::size_t>(2 * i));
    if (i == 0 && recordOffset != tableBytes) {
      *why = "first bank-set record is at " + hexText(recordOffset) + ", not after the " +
             std::to_string(tableBytes) + "-byte offset table";
      return false;
    }
    if (i > 0 && recordOffset <= offsets[static_cast<std::size_t>(i - 1)]) {
      *why = "bank-set offsets are not strictly ascending at sequence " + std::to_string(i);
      return false;
    }
    if (recordOffset >= options.maxBankSetsBytes) {
      *why = "bank-set record offset " + hexText(recordOffset) + " is implausibly large";
      return false;
    }
    offsets[static_cast<std::size_t>(i)] = recordOffset;
  }

  int assignments = 0;
  std::uint32_t maxEnd = tableBytes;
  for (int i = 0; i < sequenceCount; ++i) {
    const std::uint32_t recordOffset = offsets[static_cast<std::size_t>(i)];
    if (static_cast<std::uint64_t>(at) + recordOffset + 1 > rom.size()) {
      *why = "bank-set record " + std::to_string(i) + " is past the image end";
      return false;
    }
    const std::uint32_t count = rom[static_cast<std::size_t>(at) + recordOffset];
    if (count == 0 || count > static_cast<std::uint32_t>(bankCount)) {
      *why = "sequence " + std::to_string(i) + " has bank-set count " + std::to_string(count) +
             " outside 1.." + std::to_string(bankCount);
      return false;
    }
    const std::uint32_t recordEnd = recordOffset + 1 + count;
    if (static_cast<std::uint64_t>(at) + recordEnd > rom.size()) {
      *why = "sequence " + std::to_string(i) + "'s bank-set record is past the image end";
      return false;
    }
    for (std::uint32_t k = 1; k <= count; ++k) {
      const std::uint32_t bankId = rom[static_cast<std::size_t>(at) + recordOffset + k];
      if (bankId >= static_cast<std::uint32_t>(bankCount)) {
        *why = "sequence " + std::to_string(i) + "'s bank id " + std::to_string(bankId) +
               " is not below the bank count " + std::to_string(bankCount);
        return false;
      }
    }
    assignments += static_cast<int>(count);
    maxEnd = std::max(maxEnd, recordEnd);
  }
  if (enforceAssignmentCount && assignments != options.bankSetAssignments) {
    *why = "bank-sets total " + std::to_string(assignments) + " bank assignment(s), expected " +
           std::to_string(options.bankSetAssignments);
    return false;
  }
  const std::uint32_t size = align16(maxEnd);
  if (size > options.maxBankSetsBytes) {
    *why = "bank-sets blob of " + std::to_string(size) + " bytes is implausibly large";
    return false;
  }
  if (static_cast<std::uint64_t>(at) + size > rom.size()) {
    *why = "bank-sets blob of " + std::to_string(size) + " bytes is past the image end";
    return false;
  }
  for (std::uint32_t k = maxEnd; k < size; ++k) {
    if (rom[static_cast<std::size_t>(at) + k] != 0) {
      *why = "bank-sets padding byte at +" + std::to_string(k) + " is not zero";
      return false;
    }
  }

  out->offset = at;
  out->size = size;
  out->assignments = assignments;
  out->score = 40;
  return true;
}

// Decode every located sequence through the N1 walker (docs/167 §167.8.2's "validated by decoding it"). The
// walker is the format's own law: it must accept the set. Sequence 0 (the always-resident SFX program) has to
// decode for the candidate to be accepted; any OTHER per-sequence refusal is counted and reported rather
// than rejecting a real game's whole audio set, because the importer's contract is per song ("every located
// song imports or is named", docs/168 §168.8 acceptance 4).
bool decodeLocatedSequences(std::span<const std::uint8_t> rom, Candidate* candidate) {
  MmlDecodeOptions decodeOptions;
  int decoded = 0;
  int failed = 0;
  bool firstSequenceDecoded = false;
  std::string firstFailure;
  for (std::size_t i = 0; i < candidate->entries.size(); ++i) {
    const AlEntry& entry = candidate->entries[i];
    const std::uint8_t* begin = rom.data() + candidate->offset + entry.offset;
    decodeOptions.length = entry.size;
    MmlDecodeStats stats;
    const auto sequence = decodeMmlSequence(
        std::span<const std::uint8_t>(begin, static_cast<std::size_t>(entry.size)), MmlAbiId::Sm64,
        decodeOptions, &stats);
    if (sequence.ok()) {
      ++decoded;
      if (i == 0) firstSequenceDecoded = true;
    } else {
      ++failed;
      if (firstFailure.empty()) {
        firstFailure = "sequence " + std::to_string(i) + " at " +
                       hexText(candidate->offset + entry.offset) + " does not decode: " +
                       codeName(sequence.error.code) + ": " + sequence.error.detail;
      }
    }
  }
  candidate->decodeChecked = true;
  candidate->decodeDecodedCount = decoded;
  candidate->decodeFailedCount = failed;
  candidate->decodeOk = firstSequenceDecoded && decoded > 0;
  candidate->decodeDetail = "decoded " + std::to_string(decoded) + "/" +
                            std::to_string(candidate->entries.size()) + " sequence(s)";
  if (failed > 0) {
    candidate->decodeDetail +=
        ", " + std::to_string(failed) + " refused (first: " + firstFailure + ")";
  }
  return candidate->decodeOk;
}

// The scan: one pass over the 16-aligned positions (the ALSeqFile arrays are 16-aligned in the build), with
// the cheap magic+count filter first. Candidate vectors are bounded so a garbage image cannot exhaust memory.
struct ScanOutcome {
  std::vector<Candidate> ctl;
  std::vector<Candidate> tbl;
  std::vector<Candidate> sequences;
  int rawHits[3] = {0, 0, 0};
};

ScanOutcome scanAlSeqFiles(std::span<const std::uint8_t> rom, const N64Sm64LocateOptions& options,
                           bool strictCounts) {
  const std::size_t hardCap = strictCounts ? 64 : 256;
  ScanOutcome outcome;
  std::string ignored;
  for (std::uint64_t at = 0; at + 4 <= rom.size(); at += 16) {
    const std::uint16_t magic = readU16(rom, static_cast<std::size_t>(at));
    const std::uint16_t count = readU16(rom, static_cast<std::size_t>(at + 2));
    TableKind kind = TableKind::Ctl;
    int expected = 0;
    std::size_t kindIndex = 0;
    if (strictCounts) {
      if (magic == kMagicCtl && count == static_cast<std::uint16_t>(options.bankTableEntries)) {
        kind = TableKind::Ctl;
        expected = options.bankTableEntries;
        kindIndex = 0;
      } else if (magic == kMagicTbl && count == static_cast<std::uint16_t>(options.bankTableEntries)) {
        kind = TableKind::Tbl;
        expected = options.bankTableEntries;
        kindIndex = 1;
      } else if (magic == kMagicSequences &&
                 count == static_cast<std::uint16_t>(options.sequenceTableEntries)) {
        kind = TableKind::Sequences;
        expected = options.sequenceTableEntries;
        kindIndex = 2;
      } else {
        continue;
      }
    } else {
      if (magic == kMagicCtl && count >= 1 && count <= kMaxBankCount) {
        kind = TableKind::Ctl;
        expected = static_cast<int>(count);
        kindIndex = 0;
      } else if (magic == kMagicTbl && count >= 1 && count <= kMaxBankCount) {
        kind = TableKind::Tbl;
        expected = static_cast<int>(count);
        kindIndex = 1;
      } else if (magic == kMagicSequences && count >= 1 && count <= kMaxTableEntries) {
        kind = TableKind::Sequences;
        expected = static_cast<int>(count);
        kindIndex = 2;
      } else {
        continue;
      }
    }
    ++outcome.rawHits[kindIndex];
    std::vector<Candidate>& target = kind == TableKind::Ctl   ? outcome.ctl
                                     : kind == TableKind::Tbl ? outcome.tbl
                                                              : outcome.sequences;
    if (target.size() >= hardCap) continue;
    Candidate candidate;
    if (parseAlSeqCandidate(rom, static_cast<std::uint32_t>(at), kind, expected, options, &candidate,
                            &ignored)) {
      target.push_back(std::move(candidate));
    }
  }
  const auto rank = [](const Candidate& a, const Candidate& b) {
    if (a.score != b.score) return a.score > b.score;
    return a.offset < b.offset;
  };
  std::sort(outcome.ctl.begin(), outcome.ctl.end(), rank);
  std::sort(outcome.tbl.begin(), outcome.tbl.end(), rank);
  std::sort(outcome.sequences.begin(), outcome.sequences.end(), rank);
  const std::size_t cap = static_cast<std::size_t>(
      std::max<int>(options.maxCandidatesPerKind, strictCounts ? 1 : 64));
  if (outcome.ctl.size() > cap) outcome.ctl.resize(cap);
  if (outcome.tbl.size() > cap) outcome.tbl.resize(cap);
  if (outcome.sequences.size() > cap) outcome.sequences.resize(cap);
  return outcome;
}

struct LocatedSet {
  const Candidate* ctl = nullptr;
  const Candidate* tbl = nullptr;
  const Candidate* sequences = nullptr;
  std::uint32_t ctlSize = 0;
  std::uint32_t tblSize = 0;
  std::uint32_t ctlPadding = 0;
  std::uint32_t tblPadding = 0;
  BankSetsInfo bankSets{};
  int score = 0;
  bool contiguousChain = false;
};

// Score a complete candidate set: the blob validations plus the linker's adjacency law. Padding costs a point
// per 16 bytes, so a contiguous chain always outranks a scattered lookalike of the same shape.
int scoreSet(const Candidate& ctl, const Candidate& tbl, const Candidate& sequences,
             const BankSetsInfo& bankSets, std::uint32_t ctlPadding, std::uint32_t tblPadding) {
  return ctl.score + tbl.score + sequences.score + bankSets.score -
         static_cast<int>(ctlPadding / 16) - static_cast<int>(tblPadding / 16);
}

// The candidate combination search. The three blob kinds are tried in chain order (ctl before tbl before
// sequences) and a pair is only considered when each blob fits entirely before the next one's start and the
// linker padding between them is inside `maxBlobPadding` — the structural evidence the arrays were laid out
// together. `bestFailure` keeps the closest bank-sets failure for the refusal detail; the sequences candidate
// carries its decode result (validated once, above).
bool findBestSet(std::span<const std::uint8_t> rom, const N64Sm64LocateOptions& options,
                 const ScanOutcome& scan, bool strictCounts, LocatedSet* best,
                 std::string* bestFailure) {
  bool found = false;
  for (const Candidate& ctl : scan.ctl) {
    for (const Candidate& tbl : scan.tbl) {
      if (tbl.entries.size() != ctl.entries.size()) continue;
      if (tbl.offset <= ctl.offset) continue;
      const std::uint32_t ctlSize = tbl.offset - ctl.offset;
      if (ctlSize < ctl.neededEnd) continue;
      if (ctlSize % 16 != 0) continue;
      const std::uint32_t ctlPadding = ctlSize - ctl.neededEnd;
      if (ctlPadding > options.maxBlobPadding) continue;
      for (const Candidate& sequences : scan.sequences) {
        if (sequences.offset <= tbl.offset) continue;
        if (options.validateByDecode && !sequences.decodeOk) continue;
        const std::uint32_t tblSize = sequences.offset - tbl.offset;
        if (tblSize < tbl.neededEnd) continue;
        if (tblSize % 16 != 0) continue;
        const std::uint32_t tblPadding = tblSize - tbl.neededEnd;
        if (tblPadding > options.maxBlobPadding) continue;
        BankSetsInfo bankSets;
        std::string why;
        const std::uint32_t bankSetsOffset = sequences.offset + sequences.neededEnd;
        if (!parseBankSets(rom, bankSetsOffset, static_cast<int>(sequences.entries.size()),
                           static_cast<int>(ctl.entries.size()), options, strictCounts, &bankSets,
                           &why)) {
          if (bestFailure->empty()) *bestFailure = "bank sets at " + hexText(bankSetsOffset) + ": " + why;
          continue;
        }
        LocatedSet candidate;
        candidate.ctl = &ctl;
        candidate.tbl = &tbl;
        candidate.sequences = &sequences;
        candidate.ctlSize = ctlSize;
        candidate.tblSize = tblSize;
        candidate.ctlPadding = ctlPadding;
        candidate.tblPadding = tblPadding;
        candidate.bankSets = bankSets;
        candidate.score = scoreSet(ctl, tbl, sequences, bankSets, ctlPadding, tblPadding);
        candidate.contiguousChain = true;
        if (!found || candidate.score > best->score) {
          *best = candidate;
          found = true;
        }
      }
    }
  }
  return found;
}

std::string provenanceText(const N64RomProbe& probe, std::span<const std::uint8_t> rom,
                           const N64Sm64LocateOptions& options, const ScanOutcome& scan,
                           const LocatedSet& set) {
  const std::string& title = probe.title;
  std::string text;
  text += "layout=sm64\n";
  text += "source=rom\n";
  text += "abi=sm64\n";
  text += "rom_bytes=" + std::to_string(rom.size()) + "\n";
  text += "game_code=" + probe.gameCode + "\n";
  text += "rom_title=" + title + "\n";
  text += "rom_version=" + std::to_string(probe.version) + "\n";
  text += "scan=ctl " + std::to_string(scan.rawHits[0]) + " raw/" + std::to_string(scan.ctl.size()) +
          " validated; tbl " + std::to_string(scan.rawHits[1]) + " raw/" +
          std::to_string(scan.tbl.size()) + " validated; sequences " + std::to_string(scan.rawHits[2]) +
          " raw/" + std::to_string(scan.sequences.size()) + " validated\n";
  text += "ctl=" + std::to_string(set.ctlSize) + " bytes at " + hexText(set.ctl->offset) + ", " +
          std::to_string(set.ctl->entries.size()) + " bank records (" +
          std::to_string(set.ctlPadding) + " trailing bytes)\n";
  text += "tbl=" + std::to_string(set.tblSize) + " bytes at " + hexText(set.tbl->offset) + ", " +
          std::to_string(set.tbl->entries.size()) + " sample-bank entries (" +
          std::to_string(set.tblPadding) + " trailing bytes)\n";
  text += "sequences=" + std::to_string(set.sequences->neededEnd) + " bytes at " +
          hexText(set.sequences->offset) + ", " + std::to_string(set.sequences->entries.size()) +
          " blobs (tiled; first command 0xD3" +
          (options.validateSequenceFirstCommand ? " validated" : " NOT validated") + ")\n";
  text += "sequence_decode=" +
          (set.sequences->decodeChecked ? set.sequences->decodeDetail : std::string("skipped")) + "\n";
  text += "bank_sets=" + std::to_string(set.bankSets.size) + " bytes at " +
          hexText(set.bankSets.offset) + ", " + std::to_string(set.bankSets.assignments) +
          " bank assignment(s)\n";
  text += std::string("chain=") + (set.contiguousChain ? "contiguous" : "scattered") + " (ctl pad " +
          std::to_string(set.ctlPadding) + ", tbl pad " + std::to_string(set.tblPadding) + ")\n";
  text += "score=" + std::to_string(set.score) + "\n";
  return text;
}

std::string sourceNameFor(const N64RomProbe& probe) {
  const std::string base = probe.title.empty() ? probe.gameCode : probe.title;
  if (base.empty()) return "rom: unknown N64 image";
  return "rom: " + base;
}

}  // namespace

Result<N64SetImage> locateSm64Set(std::span<const std::uint8_t> normalisedRom,
                                  const N64Sm64LocateOptions& options, std::string* detail,
                                  N64Sm64LocatedBlobs* blobs) {
  const auto failResult = [](Code code, std::string text) {
    Result<N64SetImage> result;
    result.error.code = code;
    result.error.detail = std::move(text);
    result.error.offset = 0;
    return result;
  };
  if (normalisedRom.size() < 0x40) {
    return failResult(Code::TooSmall, "ROM image is " + std::to_string(normalisedRom.size()) +
                                          " bytes; shorter than the 0x40-byte cartridge header");
  }
  const N64RomProbe probe = probeN64Rom(normalisedRom);
  if (probe.order != N64RomOrder::Z64) {
    return failResult(Code::BadSignature,
                      std::string("not a normalised .z64 image (probe order value ") +
                          std::to_string(static_cast<int>(probe.order)) +
                          "); normalise the user's dump with normaliseN64Rom first");
  }

  const auto validateScanSequences = [&](ScanOutcome* targetScan, std::string* failureOut) {
    if (!options.validateByDecode) return;
    for (Candidate& candidate : targetScan->sequences) {
      const bool decodable = decodeLocatedSequences(normalisedRom, &candidate);
      if (!decodable && failureOut->empty()) *failureOut = candidate.decodeDetail;
      // A set that decodes all sequences is the most likely real one; a set with per-sequence refusals is
      // still accepted (sequence 0 decoded) but ranked below a clean one.
      candidate.score -= std::min(candidate.decodeFailedCount, 5);
    }
  };

  ScanOutcome scan = scanAlSeqFiles(normalisedRom, options, /*strictCounts=*/true);
  std::string decodeFailure;
  validateScanSequences(&scan, &decodeFailure);
  LocatedSet best;
  std::string scanFailure;
  bool usedFallbackCounts = false;
  bool found = findBestSet(normalisedRom, options, scan, /*strictCounts=*/true, &best, &scanFailure);
  if (!found && options.allowVariableCounts) {
    ScanOutcome fallbackScan = scanAlSeqFiles(normalisedRom, options, /*strictCounts=*/false);
    std::string fallbackDecodeFailure;
    std::string fallbackScanFailure;
    validateScanSequences(&fallbackScan, &fallbackDecodeFailure);
    LocatedSet fallbackBest;
    if (findBestSet(normalisedRom, options, fallbackScan, /*strictCounts=*/false, &fallbackBest,
                    &fallbackScanFailure)) {
      scan = std::move(fallbackScan);
      found = findBestSet(normalisedRom, options, scan, /*strictCounts=*/false, &best, &fallbackScanFailure);
      usedFallbackCounts = found;
    } else {
      if (decodeFailure.empty()) decodeFailure = std::move(fallbackDecodeFailure);
      if (scanFailure.empty()) scanFailure = std::move(fallbackScanFailure);
    }
  }
  if (!found) {
    std::string text = "no SM64 audio set located: " + std::to_string(scan.ctl.size()) +
                       " .ctl candidate(s), " + std::to_string(scan.tbl.size()) + " .tbl candidate(s), " +
                       std::to_string(scan.sequences.size()) + " sequence-table candidate(s)";
    if (!decodeFailure.empty()) text += "; sequence decode: " + decodeFailure;
    if (!scanFailure.empty()) text += "; " + scanFailure;
    text += " (searched 16-aligned ALSeqFile headers magic 1/2/3 with counts " +
            std::to_string(options.bankTableEntries) + "/" + std::to_string(options.bankTableEntries) +
            "/" + std::to_string(options.sequenceTableEntries) + ")";
    if (scan.ctl.empty() && scan.tbl.empty() && scan.sequences.empty()) {
      return failResult(Code::BadSignature, text);
    }
    return failResult(Code::CorruptHeader, text);
  }

  // Build the descriptor tables exactly as the extracted SM64 loader does (n64_set.cpp's buildSm64Set): the
  // two bank-record tables and the sequence table carry the ALSeqFile records verbatim, and the raw
  // gBankSetsData is the aux payload of its own table.
  std::vector<N64DescriptorTable> tables;
  tables.reserve(4);
  N64DescriptorTable ctlTable;
  ctlTable.kind = N64DescriptorKind::Sm64CtlTable;
  for (const AlEntry& entry : best.ctl->entries) {
    N64DescriptorEntry record;
    record.romAddr = entry.offset;
    record.size = entry.size;
    ctlTable.entries.push_back(record);
  }
  tables.push_back(std::move(ctlTable));
  N64DescriptorTable tblTable;
  tblTable.kind = N64DescriptorKind::Sm64TblTable;
  for (const AlEntry& entry : best.tbl->entries) {
    N64DescriptorEntry record;
    record.romAddr = entry.offset;
    record.size = entry.size;
    tblTable.entries.push_back(record);
  }
  tables.push_back(std::move(tblTable));
  N64DescriptorTable sequenceTable;
  sequenceTable.kind = N64DescriptorKind::Sm64SequenceTable;
  for (const AlEntry& entry : best.sequences->entries) {
    N64DescriptorEntry record;
    record.romAddr = entry.offset;
    record.size = entry.size;
    sequenceTable.entries.push_back(record);
  }
  tables.push_back(std::move(sequenceTable));
  N64DescriptorTable bankSetsTable;
  bankSetsTable.kind = N64DescriptorKind::Sm64BankSets;
  bankSetsTable.aux.assign(normalisedRom.begin() + best.bankSets.offset,
                           normalisedRom.begin() + best.bankSets.offset + best.bankSets.size);
  tables.push_back(std::move(bankSetsTable));

  const auto descriptorPayload = serializeAudioTables(tables, MmlAbiId::Sm64);
  if (!descriptorPayload.ok()) {
    return failResult(descriptorPayload.error.code, "locateSm64Set: " + descriptorPayload.error.detail);
  }

  std::string provenance = provenanceText(probe, normalisedRom, options, scan, best);
  provenance += std::string("table_counts=") +
                (usedFallbackCounts ? "structural_variable_fallback\n" : "exact_configured\n");

  std::vector<N64SetInput> inputs;
  inputs.reserve(best.sequences->entries.size() + 4);
  inputs.push_back(N64SetInput{N64BlobKind::AudioTables, "audio_tables", *descriptorPayload});
  for (std::size_t i = 0; i < best.sequences->entries.size(); ++i) {
    const AlEntry& entry = best.sequences->entries[i];
    char name[24] = {};
    std::snprintf(name, sizeof(name), "sequence_%02X", static_cast<unsigned>(i));
    inputs.push_back(N64SetInput{
        N64BlobKind::Sequence, name,
        normalisedRom.subspan(static_cast<std::size_t>(best.sequences->offset) + entry.offset, entry.size)});
  }
  inputs.push_back(
      N64SetInput{N64BlobKind::Soundfont, "sound_data.ctl", normalisedRom.subspan(best.ctl->offset, best.ctlSize)});
  inputs.push_back(N64SetInput{N64BlobKind::SampleBank, "sound_data.tbl",
                               normalisedRom.subspan(best.tbl->offset, best.tblSize)});
  const std::vector<std::uint8_t> provenanceBytes(provenance.begin(), provenance.end());
  inputs.push_back(N64SetInput{N64BlobKind::EngineTable, "provenance", provenanceBytes});

  Result<N64SetImage> located =
      buildSetImage(inputs, MmlAbiId::Sm64, sourceNameFor(probe), provenance);
  if (!located.ok()) {
    return failResult(located.error.code, "locateSm64Set: " + located.error.detail);
  }

  if (blobs != nullptr) {
    N64Sm64LocatedBlobs info;
    info.ctlOffset = best.ctl->offset;
    info.ctlSize = best.ctlSize;
    info.tblOffset = best.tbl->offset;
    info.tblSize = best.tblSize;
    info.sequenceTableOffset = best.sequences->offset;
    info.sequenceTableSize = best.sequences->neededEnd;
    info.bankSetsOffset = best.bankSets.offset;
    info.bankSetsSize = best.bankSets.size;
    info.bankCount = static_cast<int>(best.ctl->entries.size());
    info.sequenceCount = static_cast<int>(best.sequences->entries.size());
    info.bankSetAssignments = best.bankSets.assignments;
    info.ctlPadding = best.ctlPadding;
    info.tblPadding = best.tblPadding;
    info.contiguousChain = best.contiguousChain;
    info.score = best.score;
    *blobs = info;
  }
  if (detail != nullptr) *detail = provenance;
  return located;
}

// =========================================================================================================
// ZELDA64 (OCARINA OF TIME / MAJORA'S MASK) LOCATOR IMPLEMENTATION
// =========================================================================================================
//
// Three stages, each a pure function of the bytes plus what the previous stage proved:
//   1. findDmadata     — the ROM's own file table, by its 16-byte entry structure and the two measured
//                        chain laws: the decompressed VROM ranges are non-overlapping and ascending, and the
//                        ROM spans are contiguous (each file starts where the previous one ended). The list
//                        ends at an all-zero entry (docs/166 §2.2). No offset is assumed.
//   2. the code-segment AudioTable walk — decompress the segments in dmadata order (Yaz0 where the entry says
//                        so, validating the decompressed size against vromEnd-vromStart), scan each for
//                        AudioTable-shaped headers (docs/166 §3.1), and resolve the QUAD from tiling: the
//                        soundfont table's real sizes must equal one decompressed segment's size, the
//                        sequence table's another's, the sample-bank table's a third's, all distinct; the
//                        font list must be the validated code gap between the soundfont and sequence
//                        tables (docs/166 §3.4/§3.5). Candidate contents are validated before tiling trusts
//                        them: every real sequence starts 0xD3 and decodes with the N1 walker; every
//                        soundfont file's three header offsets stay inside its file.
//   3. build the `N64SetImage` exactly as the Zelda64 extraction loader builds it (n64_set.cpp's
//                        buildZeldaDescriptorTables + buildZeldaSet), so the importer cannot tell the routes
//                        apart (docs/167 §167.2.8, docs/168 §168.11.1). The alias/pointer entries are NOT
//                        packed as songs; their count and index->target are in the report.

namespace {

// dmadata's zero-fill (SYMS) marker: a row whose romStart == romEnd == 0xFFFFFFFF owns no ROM bytes. Its VROM
// range is real (the decompressed image is zeros there) and it may appear in the MIDDLE of the table, not only
// at the end — measured on Majora's Mask n64-us (17 such rows: idx 8/9/21 plus 14 small subfile markers).
constexpr std::uint32_t kOotSymsWord = 0xFFFFFFFFu;
constexpr std::uint8_t kOotSequenceFirstCommand = 0xD3;  // every real OoT/MM sequence starts `mutebhv` (§1)
constexpr int kOotCartMedium = 2;  // MEDIUM_CART, measured for every real OoT AudioTable entry (§3.1)
constexpr std::uint32_t kOotMaxAudioTableEntries = 4096;
constexpr int kOotMinPartialChainEntries = 2;  // enough to name a truncated table in the refusal
constexpr int kOotMinQuadTables = 3;            // three AudioTables; the font list is the fourth item

int readSignedHalf(std::span<const std::uint8_t> bytes, std::size_t offset) noexcept {
  const std::uint32_t raw = readU16(bytes, offset);
  return raw < 0x8000u ? static_cast<int>(raw) : static_cast<int>(raw) - 0x10000;
}

std::string hexByte(std::uint8_t value) {
  char buffer[8] = {};
  std::snprintf(buffer, sizeof(buffer), "0x%02X", static_cast<unsigned>(value));
  return buffer;
}

// `CZL*` = Ocarina of Time, `NZS*` = Majora's Mask (the two decomp README version tables' codes). Used only
// to pick the ABI and to name the "not an OoT/MM cartridge" refusal; the locator itself is structural.
bool isZelda64GameCode(const std::string& code) noexcept {
  if (code.size() < 4) return false;
  if (code.compare(0, 3, "CZL") == 0) return true;
  if (code.compare(0, 3, "NZS") == 0) return true;
  return false;
}

const char* ootAbiName(MmlAbiId abi) noexcept {
  switch (abi) {
    case MmlAbiId::Sm64: return "sm64";
    case MmlAbiId::Oot: return "oot";
    case MmlAbiId::Mm: return "mm";
    case MmlAbiId::Conker: return "conker";
    case MmlAbiId::GoldenEye: return "goldeneye";
    case MmlAbiId::BanjoKazooie: return "banjo-kazooie";
    case MmlAbiId::Dk64: return "dk64";
    case MmlAbiId::BanjoTooie: return "banjo-tooie";
    case MmlAbiId::Unknown: break;
  }
  return "unknown";
}

enum class OotRole : std::uint8_t { Soundfont = 0, Sequence = 1, SampleBank = 2 };

const char* ootRoleTableName(OotRole role) noexcept {
  switch (role) {
    case OotRole::Soundfont: return "soundfont";
    case OotRole::Sequence: return "sequence";
    case OotRole::SampleBank: return "sample-bank";
  }
  return "table";
}

const char* ootRoleSegmentName(OotRole role) noexcept {
  switch (role) {
    case OotRole::Soundfont: return "Audiobank";
    case OotRole::Sequence: return "Audioseq";
    case OotRole::SampleBank: return "Audiotable";
  }
  return "segment";
}

// ---- stage 1: dmadata (docs/166 §2.2) -------------------------------------------------------------------

struct OotDmaEntry {
  std::uint32_t vromStart = 0;
  std::uint32_t vromEnd = 0;
  std::uint32_t romStart = 0;
  std::uint32_t romEnd = 0;  // != 0 => the ROM span [romStart, romEnd) is a Yaz0 stream
  // romStart == romEnd == 0xFFFFFFFF: a zero-fill (SYMS) row. It occupies its VROM range in the decompressed
  // image (filled with zeros) and owns NO ROM bytes, so it advances the VROM cursor but never the ROM cursor
  // (docs/166 §2.2; MM n64-us has 17 of them, in the middle of the table as well as at the end).
  bool zeroFill = false;

  [[nodiscard]] std::uint32_t decompressedSize() const noexcept { return vromEnd - vromStart; }
  [[nodiscard]] bool compressed() const noexcept { return !zeroFill && romEnd != 0; }
};

struct OotDmadata {
  std::uint32_t offset = 0;
  std::vector<OotDmaEntry> entries;
  int yaz0Entries = 0;
  int rawEntries = 0;
  int zeroFillEntries = 0;
  std::uint32_t decompressedBytes = 0;
};

// Validate one candidate dmadata chain at `at`. Every failure names the entry and the field, so a corrupt
// table's refusal is actionable. `attempted` receives how many entries validated before the failure.
bool validateOotDmadataChain(std::span<const std::uint8_t> rom, std::uint32_t at,
                             const N64OotLocateOptions& options, OotDmadata* out, int* attempted,
                             std::string* why) {
  std::vector<OotDmaEntry> entries;
  std::uint64_t vromCursor = 0;
  std::uint64_t romCursor = 0;
  for (std::uint32_t i = 0; i < options.maxDmadataEntries; ++i) {
    const std::uint64_t pos = static_cast<std::uint64_t>(at) + 16ull * i;
    if (pos + 16ull > rom.size()) {
      *attempted = static_cast<int>(i);
      *why = "the table runs past the image end after " + std::to_string(i) + " entries";
      return false;
    }
    const std::size_t p = static_cast<std::size_t>(pos);
    const std::uint32_t vromStart = readU32(rom, p);
    const std::uint32_t vromEnd = readU32(rom, p + 4);
    const std::uint32_t romStart = readU32(rom, p + 8);
    const std::uint32_t romEnd = readU32(rom, p + 12);
    if (vromStart == 0 && vromEnd == 0 && romStart == 0 && romEnd == 0) {
      *attempted = static_cast<int>(entries.size());
      if (entries.size() < static_cast<std::size_t>(std::max(options.minDmadataEntries, 1))) {
        *why = "only " + std::to_string(entries.size()) + " entries before the zero terminator (" +
               std::to_string(options.minDmadataEntries) + " required)";
        return false;
      }
      out->offset = at;
      out->entries = std::move(entries);
      out->yaz0Entries = 0;
      out->rawEntries = 0;
      out->zeroFillEntries = 0;
      for (const OotDmaEntry& entry : out->entries) {
        if (entry.zeroFill) {
          ++out->zeroFillEntries;
        } else if (entry.compressed()) {
          ++out->yaz0Entries;
        } else {
          ++out->rawEntries;
        }
      }
      // The decompressed image is addressed up to the last VROM end; the extraction recipe allocates it
      // rounded up to the next 0x1000 boundary (docs/166 §2.2: "round_up(last.vromEnd, 12)"), so the
      // reported size is that buffer size — 0x347F000 on the measured ntsc-1.1 build.
      const std::uint64_t rounded = (vromCursor + 0xFFFull) & ~static_cast<std::uint64_t>(0xFFFull);
      out->decompressedBytes = static_cast<std::uint32_t>(rounded);
      return true;
    }
    if (romStart == kOotSymsWord && romEnd == kOotSymsWord) {
      // A zero-fill (SYMS) row (docs/166 §2.2; measured on MM n64-us, 18 rows). Rules, both measured:
      //   * it owns no ROM bytes: the ROM cursor is NOT advanced and NOT compared;
      //   * its VROM range is real, so the decompressed image is zero-filled there and the image cursor is
      //     extended to vromEnd — but never compared: the decomp describes these rows as subfile boundaries
      //     INSIDE other (compressed-archive) files, so an overlapping VROM range is legal;
      //   * a reversed/absurd VROM range is still a named refusal.
      if (vromEnd < vromStart) {
        *attempted = static_cast<int>(i);
        *why = "zero-fill entry " + std::to_string(i) + ": VROM end " + hexText(vromEnd) +
               " is before its start " + hexText(vromStart);
        return false;
      }
      if (static_cast<std::uint64_t>(vromEnd) > options.maxDecompressedImageBytes) {
        *attempted = static_cast<int>(i);
        *why = "zero-fill entry " + std::to_string(i) + ": VROM end " + hexText(vromEnd) +
               " exceeds the decompressed-image bound";
        return false;
      }
      entries.push_back(OotDmaEntry{vromStart, vromEnd, romStart, romEnd, true});
      vromCursor = std::max<std::uint64_t>(vromCursor, vromEnd);
      continue;
    }
    if (i == 0) {
      if (vromStart != 0) {
        *attempted = 0;
        *why = "the first entry's VROM range does not start at 0";
        return false;
      }
      romCursor = romStart;
    }
    if (vromEnd < vromStart) {
      *attempted = static_cast<int>(i);
      *why = "entry " + std::to_string(i) + ": VROM end " + hexText(vromEnd) + " is before its start " +
             hexText(vromStart);
      return false;
    }
    if (static_cast<std::uint64_t>(vromStart) < vromCursor) {
      *attempted = static_cast<int>(i);
      *why = "entry " + std::to_string(i) + ": VROM start " + hexText(vromStart) +
             " overlaps the previous segment (which ends at " + hexText(static_cast<std::uint32_t>(vromCursor)) +
             ")";
      return false;
    }
    if (static_cast<std::uint64_t>(vromStart) - vromCursor > options.maxVromGapBytes) {
      *attempted = static_cast<int>(i);
      *why = "entry " + std::to_string(i) + ": a VROM gap of " +
             std::to_string(static_cast<std::uint64_t>(vromStart) - vromCursor) +
             " bytes is larger than any Zelda64 build's alignment padding";
      return false;
    }
    const std::uint64_t decompressedSize = static_cast<std::uint64_t>(vromEnd) - vromStart;
    if (decompressedSize > options.maxSegmentBytes) {
      *attempted = static_cast<int>(i);
      *why = "entry " + std::to_string(i) + ": decompressed size " + std::to_string(decompressedSize) +
             " exceeds the segment bound";
      return false;
    }
    if (static_cast<std::uint64_t>(vromEnd) > options.maxDecompressedImageBytes) {
      *attempted = static_cast<int>(i);
      *why = "entry " + std::to_string(i) + ": VROM end " + hexText(vromEnd) +
             " exceeds the decompressed-image bound";
      return false;
    }
    if (romStart != romCursor) {
      *attempted = static_cast<int>(i);
      *why = "entry " + std::to_string(i) + ": ROM start " + hexText(romStart) +
             " is not where the previous file ends (" + hexText(static_cast<std::uint32_t>(romCursor)) + ")";
      return false;
    }
    std::uint64_t storedEnd = 0;
    if (romEnd != 0) {
      if (romEnd <= romStart) {
        *attempted = static_cast<int>(i);
        *why = "entry " + std::to_string(i) + ": compressed ROM span " + hexText(romStart) + ".." +
               hexText(romEnd) + " is empty or reversed";
        return false;
      }
      if (static_cast<std::uint64_t>(romEnd) > rom.size()) {
        *attempted = static_cast<int>(i);
        *why = "entry " + std::to_string(i) + ": compressed ROM span ends past the image end";
        return false;
      }
      storedEnd = romEnd;
    } else {
      storedEnd = static_cast<std::uint64_t>(romStart) + decompressedSize;
      if (storedEnd > rom.size()) {
        *attempted = static_cast<int>(i);
        *why = "entry " + std::to_string(i) + ": stored span ends past the image end";
        return false;
      }
    }
    entries.push_back(OotDmaEntry{vromStart, vromEnd, romStart, romEnd, false});
    vromCursor = vromEnd;
    romCursor = storedEnd;
  }
  *attempted = static_cast<int>(options.maxDmadataEntries);
  *why = "the table did not terminate within " + std::to_string(options.maxDmadataEntries) + " entries";
  return false;
}

// Find the dmadata table by scanning the documented start window. The scan is a bound, never a hardcoded
// offset; a candidate must satisfy the chain laws above, and the most advanced partial chain is kept so a
// truncated table is refused with the entry that broke it.
bool findOotDmadata(std::span<const std::uint8_t> rom, const N64OotLocateOptions& options,
                    OotDmadata* out, std::string* why) {
  const std::uint64_t scanEnd =
      std::min<std::uint64_t>(rom.size(), static_cast<std::uint64_t>(options.maxDmadataOffset));
  std::string bestPartial;
  std::uint32_t bestPartialOffset = 0;
  int bestPartialEntries = -1;
  for (std::uint64_t at = 0; at + 16ull <= scanEnd; at += 4) {
    const std::size_t p = static_cast<std::size_t>(at);
    const std::uint32_t vromStart = readU32(rom, p);
    const std::uint32_t vromEnd = readU32(rom, p + 4);
    const std::uint32_t romStart = readU32(rom, p + 8);
    const std::uint32_t romEnd = readU32(rom, p + 12);
    // Cheap prefilter: the first file of the decompressed image starts at VROM 0 on every documented
    // Zelda64 build, and both spans have to be in bounds before a full chain walk is worth doing.
    if (vromStart != 0) continue;
    if (vromEnd <= vromStart) continue;
    if (static_cast<std::uint64_t>(vromEnd) > options.maxDecompressedImageBytes) continue;
    if (static_cast<std::uint64_t>(romStart) > rom.size()) continue;
    if (romEnd == kOotSymsWord) continue;
    if (romEnd != 0) {
      if (romEnd <= romStart || static_cast<std::uint64_t>(romEnd) > rom.size()) continue;
    } else if (static_cast<std::uint64_t>(romStart) + (vromEnd - vromStart) > rom.size()) {
      continue;
    }
    OotDmadata candidate;
    std::string failure;
    int attempted = 0;
    if (validateOotDmadataChain(rom, static_cast<std::uint32_t>(at), options, &candidate, &attempted,
                                &failure)) {
      *out = std::move(candidate);
      return true;
    }
    if (attempted > bestPartialEntries) {
      bestPartialEntries = attempted;
      bestPartialOffset = static_cast<std::uint32_t>(at);
      bestPartial = failure;
    }
  }
  if (bestPartialEntries >= kOotMinPartialChainEntries) {
    *why = "dmadata table at " + hexText(bestPartialOffset) + " is truncated/corrupt: " + bestPartial;
  } else {
    *why = "no plausible dmadata table was found in the first " + std::to_string(scanEnd) +
           " bytes (a Zelda64 ROM's own file table: docs/166 §2.2)";
  }
  return false;
}

// ---- stage 2: the code segment, its AudioTables, and the font list (docs/166 §2.3/§2.4/§3) ------------

struct OotSegment {
  int id = -1;
  OotDmaEntry dma;
  std::vector<std::uint8_t> bytes;  // filled on demand; the decompressed form (target coordinates)
  bool loaded = false;
};

struct OotTableEntry {
  std::uint32_t romAddr = 0;
  std::uint32_t size = 0;
  int medium = 0;
  int cachePolicy = 0;
  int shortData1 = 0;
  int shortData2 = 0;
  int shortData3 = 0;
};

struct OotTableCandidate {
  std::uint32_t codeOffset = 0;   // in the code segment
  std::uint32_t headerRomAddr = 0;  // AudioTableHeader.romAddr (0 measured; required 0 here, as the loader)
  int count = 0;
  int realEntries = 0;
  int pointerEntries = 0;
  std::uint32_t realSizeSum = 0;
  std::vector<OotTableEntry> entries;
};

struct OotResolution {
  int tableIndex = -1;  // index into the code segment's candidate vector
  OotRole role = OotRole::Sequence;
  int segment = -1;  // dmadata entry id of the segment the table tiles
  int score = 0;
  int decoded = 0;
  int decodeFailed = 0;
  int controlStubs = 0;  // Mm only: short entries that begin with another SEQ command (not songs)
  std::string decodeDetail;
};

struct OotQuad {
  OotResolution soundfont;
  OotResolution sequence;
  OotResolution samplebank;
  std::vector<std::uint8_t> fontList;         // gSequenceFontTable bytes (docs/166 §3.4)
  std::uint32_t fontListCodeOffset = 0;
  int codeSegment = -1;
  int score = 0;
  bool valid = false;
};

// The decompressive half: the dmadata segments, loaded on demand in their decompressed (VROM) form. Any
// Yaz0 or size failure is named once and remembered, so the caller can refuse with the exact reason.
struct OotWalk {
  std::span<const std::uint8_t> rom;
  const N64OotLocateOptions* options = nullptr;
  MmlAbiId abi = MmlAbiId::Oot;
  OotDmadata dmadata;
  std::vector<OotSegment> segments;
  std::vector<int> yaz0SegmentIds;
  std::uint64_t yaz0BytesOut = 0;
  std::string loadFailure;
  std::vector<OotTableCandidate> codeTables;  // the winning code segment's AudioTable candidates

  bool loadSegment(int index) {
    if (index < 0 || index >= static_cast<int>(segments.size())) {
      loadFailure = "internal: segment index " + std::to_string(index) + " is out of range";
      return false;
    }
    OotSegment& segment = segments[static_cast<std::size_t>(index)];
    if (segment.loaded) return true;
    if (segment.dma.zeroFill) {
      // A zero-fill row's VROM range is zeros in the decompressed image: materialise them so every segment's
      // bytes are addressed at the SAME offset its VROM range says (the image-offset bookkeeping stays exact).
      segment.bytes.assign(static_cast<std::size_t>(segment.dma.decompressedSize()), 0);
      segment.loaded = true;
      return true;
    }
    const std::uint64_t size = segment.dma.decompressedSize();
    if (segment.dma.romEnd == 0) {
      const std::uint64_t start = segment.dma.romStart;
      if (start + size > rom.size()) {
        loadFailure = "dmadata entry " + std::to_string(index) + " (VROM " +
                      hexText(segment.dma.vromStart) + "): raw span ends past the image end";
        return false;
      }
      segment.bytes.assign(rom.begin() + static_cast<std::ptrdiff_t>(start),
                           rom.begin() + static_cast<std::ptrdiff_t>(start + size));
      segment.loaded = true;
      return true;
    }
    Yaz0Stats stats;
    const std::span<const std::uint8_t> blob = rom.subspan(
        static_cast<std::size_t>(segment.dma.romStart),
        static_cast<std::size_t>(segment.dma.romEnd - segment.dma.romStart));
    const Result<std::vector<std::uint8_t>> decompressed =
        yaz0Decompress(blob, &stats, options->maxSegmentBytes);
    if (!decompressed.ok()) {
      loadFailure = "dmadata entry " + std::to_string(index) + " (VROM " +
                    hexText(segment.dma.vromStart) + "): Yaz0 " + base::codeName(decompressed.error.code) +
                    ": " + decompressed.error.detail;
      return false;
    }
    if (decompressed->size() != size) {
      loadFailure = "dmadata entry " + std::to_string(index) + " (VROM " +
                    hexText(segment.dma.vromStart) + "): Yaz0 decompressed to " +
                    std::to_string(decompressed->size()) + " bytes but dmadata's decompressed size is " +
                    std::to_string(size) + " (vromEnd-vromStart)";
      return false;
    }
    segment.bytes = std::move(*decompressed);
    yaz0SegmentIds.push_back(index);
    yaz0BytesOut += segment.bytes.size();
    segment.loaded = true;
    return true;
  }

  [[nodiscard]] std::span<const std::uint8_t> bytes(int index) const {
    const OotSegment& segment = segments[static_cast<std::size_t>(index)];
    return std::span<const std::uint8_t>(segment.bytes.data(), segment.bytes.size());
  }
};

// Parse one AudioTable candidate at `at` (docs/166 §3.1/§3.2/§3.3). The entry records are validated by the
// same rules the extracted loader's discovery applies to the real code segment: MEDIUM_CART, an in-range
// cache policy, real entries tiling the target segment from 0, and pointer entries indexing the table.
bool parseOotTableCandidate(std::span<const std::uint8_t> code, std::size_t at,
                            const N64OotLocateOptions& options, OotTableCandidate* out) {
  if (at + 16 > code.size()) return false;
  const int count = readSignedHalf(code, at);
  if (count <= 0 || static_cast<std::uint32_t>(count) > kOotMaxAudioTableEntries) return false;
  if (readU16(code, at + 2) != 0) return false;  // unkMediumParam: measured 0 for all four tables
  if (readU32(code, at + 4) != 0) return false;  // header romAddr: measured 0 (a segment base otherwise)
  if (readU32(code, at + 8) != 0 || readU32(code, at + 12) != 0) return false;  // 8 zero pad bytes
  const std::size_t tableEnd = at + 16 + 16 * static_cast<std::size_t>(count);
  if (tableEnd > code.size()) return false;

  OotTableCandidate candidate;
  candidate.codeOffset = static_cast<std::uint32_t>(at);
  candidate.headerRomAddr = 0;
  candidate.count = count;
  candidate.entries.reserve(static_cast<std::size_t>(count));
  std::uint64_t run = 0;
  for (int i = 0; i < count; ++i) {
    const std::size_t record = at + 16 + 16 * static_cast<std::size_t>(i);
    OotTableEntry entry;
    entry.romAddr = readU32(code, record);
    entry.size = readU32(code, record + 4);
    const std::uint8_t mediumByte = code[record + 8];
    const std::uint8_t cacheByte = code[record + 9];
    entry.medium = mediumByte < 0x80 ? static_cast<int>(mediumByte) : static_cast<int>(mediumByte) - 256;
    entry.cachePolicy =
        cacheByte < 0x80 ? static_cast<int>(cacheByte) : static_cast<int>(cacheByte) - 256;
    entry.shortData1 = readSignedHalf(code, record + 10);
    entry.shortData2 = readSignedHalf(code, record + 12);
    entry.shortData3 = readSignedHalf(code, record + 14);
    if (entry.medium != kOotCartMedium) return false;
    if (entry.cachePolicy < 0 || entry.cachePolicy > 4) return false;
    if (entry.size == 0) {
      if (entry.romAddr >= static_cast<std::uint32_t>(count)) return false;
      ++candidate.pointerEntries;
    } else {
      if (entry.romAddr != run) return false;
      run += entry.size;
      if (run > options.maxDecompressedImageBytes) return false;
      candidate.realSizeSum = static_cast<std::uint32_t>(run);
      ++candidate.realEntries;
    }
    candidate.entries.push_back(entry);
  }
  *out = std::move(candidate);
  return true;
}

// Scan a decompressed segment for AudioTable-shaped headers (4-byte aligned: the measured tables are 16-
// aligned, but the discovery rule is alignment-agnostic and the scan must not assume a build's padding).
std::vector<OotTableCandidate> scanOotTables(std::span<const std::uint8_t> code,
                                             const N64OotLocateOptions& options) {
  std::vector<OotTableCandidate> tables;
  const std::size_t cap = static_cast<std::size_t>(std::max(options.maxTableCandidatesPerSegment, 1));
  for (std::size_t at = 0; at + 16 <= code.size(); at += 4) {
    if (tables.size() >= cap) break;
    OotTableCandidate candidate;
    if (parseOotTableCandidate(code, at, options, &candidate)) {
      tables.push_back(std::move(candidate));
    }
  }
  return tables;
}

// A heuristic name used ONLY in the refusal text, so a table that tiles nothing can say which audio segment
// appears to be missing. It never decides where a table is: tiling and content validate that.
const char* ootGuessTableRole(const OotTableCandidate& table) noexcept {
  bool soundfontLike = false;
  bool allCache4 = true;
  bool anyShortData = false;
  for (const OotTableEntry& entry : table.entries) {
    if (entry.size == 0) continue;
    if (entry.shortData2 != 0 || entry.shortData3 != 0) soundfontLike = true;
    if (entry.cachePolicy != 4) allCache4 = false;
    if (entry.shortData1 != 0 || entry.shortData2 != 0 || entry.shortData3 != 0) anyShortData = true;
  }
  if (soundfontLike) return "soundfont-table (Audiobank)";
  if (allCache4 && !anyShortData) return "sample-bank-table (Audiotable)";
  return "sequence-table (Audioseq)";
}

// gSequenceFontTable validation (docs/166 §3.4): a u16 offset per sequence entry, then `u8 count; u8 ids[]`.
bool ootValidFontList(std::span<const std::uint8_t> list, int sequenceCount, int fontCount) {
  if (list.empty() || list.size() % 2u != 0u) return false;
  if (sequenceCount <= 0 || fontCount <= 0) return false;
  if (static_cast<std::size_t>(sequenceCount) * 2u > list.size()) return false;
  for (int i = 0; i < sequenceCount; ++i) {
    const std::uint32_t offset = readU16(list, 2u * static_cast<std::size_t>(i));
    if (static_cast<std::uint64_t>(offset) + 1u > list.size()) return false;
    const std::uint32_t count = list[static_cast<std::size_t>(offset)];
    if (static_cast<std::uint64_t>(offset) + 1u + count > list.size()) return false;
    for (std::uint32_t k = 0; k < count; ++k) {
      if (list[static_cast<std::size_t>(offset) + 1u + k] >= static_cast<std::uint32_t>(fontCount)) {
        return false;
      }
    }
  }
  return true;
}

// The fourth table: the raw code gap [soundfont-table end, sequence-table start) must validate as the font
// list for the located counts (docs/166 §2.4/§3.4; 448 B on the measured build).
bool ootDeriveFontList(std::span<const std::uint8_t> code, const OotTableCandidate& soundfontTable,
                       const OotTableCandidate& sequenceTable, const N64OotLocateOptions& options,
                       std::vector<std::uint8_t>* list, std::uint32_t* codeOffset, std::string* why) {
  const std::uint64_t soundfontEnd = static_cast<std::uint64_t>(soundfontTable.codeOffset) + 16ull +
                                     16ull * static_cast<std::uint64_t>(soundfontTable.count);
  const std::uint64_t sequenceStart = sequenceTable.codeOffset;
  if (sequenceStart < soundfontEnd) {
    *why = "the sequence table (code+" + hexText(sequenceTable.codeOffset) +
           ") starts before the soundfont table ends (the measured layout is soundfont, font list, sequence)";
    return false;
  }
  const std::uint64_t gap = sequenceStart - soundfontEnd;
  if (gap > options.maxFontListBytes) {
    *why = "the gap between the soundfont and sequence tables is " + std::to_string(gap) +
           " bytes, larger than the font-list bound";
    return false;
  }
  list->assign(code.begin() + static_cast<std::ptrdiff_t>(soundfontEnd),
               code.begin() + static_cast<std::ptrdiff_t>(sequenceStart));
  if (!ootValidFontList(*list, sequenceTable.count, soundfontTable.count)) {
    *why = "the code gap between the soundfont table (code+" + hexText(soundfontTable.codeOffset) +
           ") and the sequence table (code+" + hexText(sequenceTable.codeOffset) +
           ") is not a valid gSequenceFontTable for " + std::to_string(sequenceTable.count) + " sequences / " +
           std::to_string(soundfontTable.count) + " soundfonts";
    return false;
  }
  *codeOffset = static_cast<std::uint32_t>(soundfontEnd);
  return true;
}

// Validate a sequence-table candidate against the segment it tiles: every real blob inside the segment,
// starting with the measured mutebhv command, and decodable with the resolved ABI (docs/166 §1/§168.8).
// `Mm` delta, measured on MM n64-us: the table carries three 16-byte CONTROL STUBS (seq 103/104 New Wave
// Bossa Nova saxophone/vocal variants and seq 122) that begin with another legal SEQ command (`ldi 0xCC` /
// `ldio 0x82`) and `runseq` the real song; a stub is a legal sequence, so the first-command law is relaxed for
// short entries on the Mm ABI only, counted, and named in the report. OoT's path is unchanged: every OoT real
// sequence must start 0xD3.
constexpr std::uint32_t kMmControlStubBytes = 0x20;  // measured stubs are 16 B; 32 leaves one version's slack

bool ootResolveSequenceTable(const OotWalk& walk, const OotTableCandidate& table, int tableIndex,
                             int segment, OotResolution* out, std::string* why) {
  const std::span<const std::uint8_t> target = walk.bytes(segment);
  int controlStubs = 0;
  for (std::size_t i = 0; i < table.entries.size(); ++i) {
    const OotTableEntry& entry = table.entries[i];
    if (entry.size == 0) continue;
    const std::uint64_t start = static_cast<std::uint64_t>(table.headerRomAddr) + entry.romAddr;
    if (start + entry.size > target.size()) {
      *why = "sequence " + std::to_string(i) + " span " + hexText(entry.romAddr) + "+" +
             std::to_string(entry.size) + " leaves the " + std::to_string(target.size()) + "-byte segment";
      return false;
    }
    if (walk.options->validateSequenceFirstCommand) {
      const std::uint8_t first = target[static_cast<std::size_t>(start)];
      if (first != kOotSequenceFirstCommand) {
        if (walk.abi == MmlAbiId::Mm && entry.size <= kMmControlStubBytes) {
          ++controlStubs;
          continue;
        }
        *why = "sequence " + std::to_string(i) + " starts " + hexByte(first) +
               ", not the mutebhv command 0xD3";
        return false;
      }
    }
  }
  int decoded = 0;
  int failed = 0;
  std::string firstFailure;
  if (walk.options->validateByDecode) {
    for (std::size_t i = 0; i < table.entries.size(); ++i) {
      const OotTableEntry& entry = table.entries[i];
      if (entry.size == 0) continue;
      const std::size_t start =
          static_cast<std::size_t>(table.headerRomAddr) + static_cast<std::size_t>(entry.romAddr);
      MmlDecodeOptions decodeOptions;
      decodeOptions.length = entry.size;
      MmlDecodeStats decodeStats;
      const Result<MmlSequence> decodedSequence =
          decodeMmlSequence(target.subspan(start, static_cast<std::size_t>(entry.size)), walk.abi,
                            decodeOptions, &decodeStats);
      if (decodedSequence.ok()) {
        ++decoded;
      } else {
        ++failed;
        if (firstFailure.empty()) {
          firstFailure = "sequence " + std::to_string(i) + " at VROM+" + hexText(entry.romAddr) +
                         " does not decode: " + base::codeName(decodedSequence.error.code) + ": " +
                         decodedSequence.error.detail;
        }
      }
    }
    if (table.realEntries > 0 && decoded == 0) {
      *why = "decoded 0/" + std::to_string(table.realEntries) + " sequence(s)" +
             (firstFailure.empty() ? std::string() : "; first: " + firstFailure);
      return false;
    }
  }
  out->tableIndex = tableIndex;
  out->role = OotRole::Sequence;
  out->segment = segment;
  out->decoded = decoded;
  out->decodeFailed = failed;
  out->controlStubs = controlStubs;
  out->decodeDetail = "decoded " + std::to_string(decoded) + "/" + std::to_string(table.realEntries) +
                      " sequence(s)";
  if (failed > 0) {
    out->decodeDetail += ", " + std::to_string(failed) + " refused (first: " + firstFailure + ")";
  }
  if (controlStubs > 0) {
    out->decodeDetail += ", " + std::to_string(controlStubs) +
                         " short control stub(s) not songs (first commands other than mutebhv)";
  }
  out->score = 100 + (table.realEntries > 0 ? 40 : 0) + std::min(decoded, 64) * 2;
  return true;
}

// Validate a soundfont-table candidate against the segment it tiles: every real entry must have room for the
// documented SoundFont file header (3 big-endian u32 offsets, docs/166 §7.2), and each non-zero list offset
// must stay inside its file and be u32-alignable.
bool ootResolveSoundfontTable(const OotWalk& walk, const OotTableCandidate& table, int tableIndex,
                              int segment, OotResolution* out, std::string* why) {
  if (table.realEntries <= 0) {
    *why = "it has no real entries";
    return false;
  }
  const std::span<const std::uint8_t> target = walk.bytes(segment);
  for (std::size_t i = 0; i < table.entries.size(); ++i) {
    const OotTableEntry& entry = table.entries[i];
    if (entry.size == 0) continue;
    const std::uint64_t start = static_cast<std::uint64_t>(table.headerRomAddr) + entry.romAddr;
    if (start + entry.size > target.size()) {
      *why = "soundfont " + std::to_string(i) + " leaves the " + std::to_string(target.size()) +
             "-byte segment";
      return false;
    }
    if (entry.size < 12) {
      *why = "soundfont " + std::to_string(i) + " is only " + std::to_string(entry.size) +
             " bytes, shorter than its 3-u32 header";
      return false;
    }
    for (int field = 0; field < 3; ++field) {
      const std::uint32_t offset =
          readU32(target, static_cast<std::size_t>(start) + 4u * static_cast<std::size_t>(field));
      if (offset == 0) continue;
      if (offset % 4u != 0u || static_cast<std::uint64_t>(offset) + 4ull > entry.size) {
        *why = "soundfont " + std::to_string(i) + "'s header offset " + hexText(offset) +
               " is outside its " + std::to_string(entry.size) + "-byte file";
        return false;
      }
    }
  }
  out->tableIndex = tableIndex;
  out->role = OotRole::Soundfont;
  out->segment = segment;
  out->score = 100 + std::min(table.realEntries * 2, 20);
  return true;
}

// A sample-bank table's entries are raw VADPCM spans (docs/166 §7.3): the tiling is the validation that
// matters here, plus the measured cache policy (§3.5: all sample banks cache 4).
bool ootResolveSampleBankTable(const OotWalk& walk, const OotTableCandidate& table, int tableIndex,
                               int segment, OotResolution* out, std::string* why) {
  (void)walk;
  if (table.realEntries <= 0) {
    *why = "it has no real entries";
    return false;
  }
  bool allCache4 = true;
  for (const OotTableEntry& entry : table.entries) {
    if (entry.size == 0) continue;
    if (entry.cachePolicy != 4) allCache4 = false;
  }
  out->tableIndex = tableIndex;
  out->role = OotRole::SampleBank;
  out->segment = segment;
  out->score = 80 + std::min(table.realEntries * 2, 20) + (allCache4 ? 10 : 0);
  return true;
}

// The quad search: three AudioTables whose real sizes exactly tile three DISTINCT decompressed segments, in
// the three roles, plus a validated font list in the code gap between the soundfont and sequence tables.
// Nothing is accepted because a candidate "looks like" a table: each role's content is checked first, and an
// inconsistent candidate is only reported.
bool ootTryResolveQuad(OotWalk& walk, int codeSegment, const std::vector<OotTableCandidate>& tables,
                       OotQuad* best, std::string* why) {
  std::vector<OotResolution> soundfonts;
  std::vector<OotResolution> sequences;
  std::vector<OotResolution> samplebanks;
  // The refusal report keeps the first few DISTINCT reasons a candidate was rejected, so a failed walk names
  // the content check that actually failed (e.g. "does not decode") rather than only the first shape that
  // did not fit a role.
  std::vector<std::string> validationFailures;
  const auto noteValidationFailure = [&validationFailures](std::string text) {
    if (validationFailures.size() >= 8) return;
    for (const std::string& existing : validationFailures) {
      if (existing == text) return;
    }
    validationFailures.push_back(std::move(text));
  };

  for (std::size_t t = 0; t < tables.size(); ++t) {
    const OotTableCandidate& table = tables[t];
    const int tableIndex = static_cast<int>(t);
    for (int segment = 0; segment < static_cast<int>(walk.segments.size()); ++segment) {
      if (segment == codeSegment) continue;
      const OotDmaEntry& dma = walk.segments[static_cast<std::size_t>(segment)].dma;
      if (dma.zeroFill) continue;
      if (dma.decompressedSize() != table.realSizeSum) continue;
      if (!walk.loadSegment(segment)) {
        noteValidationFailure("a target segment that the tables tile cannot be read: " + walk.loadFailure);
        continue;
      }
      OotResolution sequenceResolution;
      std::string sequenceWhy;
      if (ootResolveSequenceTable(walk, table, tableIndex, segment, &sequenceResolution, &sequenceWhy)) {
        sequences.push_back(sequenceResolution);
      } else {
        noteValidationFailure("sequence-table candidate at code+" + hexText(table.codeOffset) + ": " +
                              sequenceWhy);
      }
      OotResolution soundfontResolution;
      std::string soundfontWhy;
      if (ootResolveSoundfontTable(walk, table, tableIndex, segment, &soundfontResolution, &soundfontWhy)) {
        soundfonts.push_back(soundfontResolution);
      } else {
        noteValidationFailure("soundfont-table candidate at code+" + hexText(table.codeOffset) + ": " +
                              soundfontWhy);
      }
      OotResolution samplebankResolution;
      std::string samplebankWhy;
      if (ootResolveSampleBankTable(walk, table, tableIndex, segment, &samplebankResolution, &samplebankWhy)) {
        samplebanks.push_back(samplebankResolution);
      } else {
        noteValidationFailure("sample-bank-table candidate at code+" + hexText(table.codeOffset) + ": " +
                              samplebankWhy);
      }
    }
  }

  const auto rank = [](const OotResolution& a, const OotResolution& b) {
    if (a.score != b.score) return a.score > b.score;
    if (a.tableIndex != b.tableIndex) return a.tableIndex < b.tableIndex;
    return a.segment < b.segment;
  };
  std::sort(soundfonts.begin(), soundfonts.end(), rank);
  std::sort(sequences.begin(), sequences.end(), rank);
  std::sort(samplebanks.begin(), samplebanks.end(), rank);
  constexpr std::size_t kMaxRoleOptions = 8;
  if (soundfonts.size() > kMaxRoleOptions) soundfonts.resize(kMaxRoleOptions);
  if (sequences.size() > kMaxRoleOptions) sequences.resize(kMaxRoleOptions);
  if (samplebanks.size() > kMaxRoleOptions) samplebanks.resize(kMaxRoleOptions);

  int consistent = 0;
  std::vector<std::uint8_t> fontList;
  std::uint32_t fontListOffset = 0;
  const std::span<const std::uint8_t> code = walk.bytes(codeSegment);
  for (const OotResolution& soundfont : soundfonts) {
    for (const OotResolution& sequence : sequences) {
      if (soundfont.tableIndex == sequence.tableIndex) continue;
      if (soundfont.segment == sequence.segment) continue;
      const OotTableCandidate& soundfontSource = tables[static_cast<std::size_t>(soundfont.tableIndex)];
      const OotTableCandidate& sequenceSource = tables[static_cast<std::size_t>(sequence.tableIndex)];
      std::string fontListWhy;
      if (!ootDeriveFontList(code, soundfontSource, sequenceSource, *walk.options, &fontList,
                             &fontListOffset, &fontListWhy)) {
        noteValidationFailure("font-list gap between soundfont code+" +
                              hexText(soundfontSource.codeOffset) + " and sequence code+" +
                              hexText(sequenceSource.codeOffset) + ": " + fontListWhy);
        continue;
      }
      for (const OotResolution& samplebank : samplebanks) {
        if (samplebank.tableIndex == soundfont.tableIndex ||
            samplebank.tableIndex == sequence.tableIndex) {
          continue;
        }
        if (samplebank.segment == soundfont.segment || samplebank.segment == sequence.segment) continue;
        const OotTableCandidate& samplebankSource = tables[static_cast<std::size_t>(samplebank.tableIndex)];
        int score = soundfont.score + sequence.score + samplebank.score + 100;  // + the font list
        const auto expectedBonus = [](int value, int expected) {
          return (expected > 0 && value == expected) ? 100 : 0;
        };
        score += expectedBonus(soundfontSource.count, walk.options->expectedSoundfontEntries);
        score += expectedBonus(sequenceSource.count, walk.options->expectedSequenceEntries);
        score += expectedBonus(samplebankSource.count, walk.options->expectedSampleBankEntries);
        // The soundfont table's shortData1 carries (sampleBankNormalId << 8) | sampleBankDDId (docs/166
        // §3.2/§3.5). Ids must index the sample-bank table (an alias entry is a legal target); 0xFF is the
        // "no DD bank" sentinel. Ranked, not required: MM's bugged soundfonts report a wrong bank (§7.2).
        int bankViolations = 0;
        for (const OotTableEntry& entry : soundfontSource.entries) {
          if (entry.size == 0) continue;
          const std::uint32_t raw = static_cast<std::uint32_t>(
              static_cast<std::uint16_t>(entry.shortData1));
          const std::uint32_t normalBank = (raw >> 8) & 0xFFu;
          const std::uint32_t ddBank = raw & 0xFFu;
          if (normalBank >= static_cast<std::uint32_t>(samplebankSource.count)) ++bankViolations;
          if (ddBank != 0xFFu && ddBank >= static_cast<std::uint32_t>(samplebankSource.count)) {
            ++bankViolations;
          }
        }
        score -= bankViolations * 20;
        ++consistent;
        if (!best->valid || score > best->score) {
          best->valid = true;
          best->score = score;
          best->soundfont = soundfont;
          best->sequence = sequence;
          best->samplebank = samplebank;
          best->fontList = fontList;
          best->fontListCodeOffset = fontListOffset;
          best->codeSegment = codeSegment;
        }
      }
    }
  }
  if (consistent > 0) return true;

  std::string text = "no consistent AudioTable quad: " + std::to_string(tables.size()) +
                     " candidate(s) in dmadata entry " + std::to_string(codeSegment) + " (VROM " +
                     hexText(walk.segments[static_cast<std::size_t>(codeSegment)].dma.vromStart) + "); " +
                     std::to_string(soundfonts.size()) + " soundfont / " + std::to_string(sequences.size()) +
                     " sequence / " + std::to_string(samplebanks.size()) + " sample-bank resolution(s)";
  for (const std::string& failure : validationFailures) text += "; " + failure;
  for (const OotTableCandidate& table : tables) {
    bool tiles = false;
    for (const OotSegment& segment : walk.segments) {
      if (segment.dma.zeroFill) continue;
      if (segment.dma.decompressedSize() == table.realSizeSum) {
        tiles = true;
        break;
      }
    }
    if (tiles) continue;
    text += "; a ";
    text += ootGuessTableRole(table);
    text += " candidate at code+" + hexText(table.codeOffset) + " (" + std::to_string(table.count) +
            " entries, real sizes sum " + std::to_string(table.realSizeSum) + " bytes) tiles no dmadata "
            "segment";
  }
  *why = text;
  return false;
}

// ---- the report (deterministic English; the tests pin its key lines) ------------------------------------

template <class T>
Result<T> ootFail(Code code, std::string text) {
  Result<T> result;
  result.error = Error{code, std::move(text), 0};
  return result;
}

std::string ootJoinInts(const std::vector<int>& values) {
  std::string text;
  for (const int value : values) {
    if (!text.empty()) text += ",";
    text += std::to_string(value);
  }
  return text.empty() ? std::string("none") : text;
}

std::string ootSegmentLine(const OotWalk& walk, int id, const char* roleName) {
  const OotDmaEntry& dma = walk.segments[static_cast<std::size_t>(id)].dma;
  std::string text = std::string(roleName) + " id=" + std::to_string(id) + " vrom=" +
                     hexText(dma.vromStart) + "+" + std::to_string(dma.decompressedSize());
  if (dma.compressed()) {
    text += " rom=" + hexText(dma.romStart) + "+" + std::to_string(dma.romEnd - dma.romStart) +
            " (Yaz0)";
  } else {
    text += " rom=" + hexText(dma.romStart) + " (raw)";
  }
  return text;
}

std::string ootProvenanceText(const OotWalk& walk, const OotQuad& quad, const N64RomProbe& probe,
                              const std::string& abiSource) {
  const OotDmadata& dmadata = walk.dmadata;
  const OotTableCandidate& soundfontTable =
      walk.codeTables[static_cast<std::size_t>(quad.soundfont.tableIndex)];
  const OotTableCandidate& sequenceTable =
      walk.codeTables[static_cast<std::size_t>(quad.sequence.tableIndex)];
  const OotTableCandidate& sampleBankTable =
      walk.codeTables[static_cast<std::size_t>(quad.samplebank.tableIndex)];
  std::string text;
  text += "layout=oot\n";
  text += "source=rom\n";
  text += std::string("abi=") + ootAbiName(walk.abi) + " (from " + abiSource + ")\n";
  text += "rom_bytes=" + std::to_string(walk.rom.size()) + "\n";
  text += "game_code=" + probe.gameCode + "\n";
  text += "rom_title=" + probe.title + "\n";
  text += "rom_version=" + std::to_string(static_cast<int>(probe.version)) + "\n";
  text += "dmadata=" + hexText(dmadata.offset) + " (" + std::to_string(dmadata.entries.size()) +
          " entries: " + std::to_string(dmadata.yaz0Entries) + " Yaz0, " +
          std::to_string(dmadata.rawEntries) + " raw, " +
          std::to_string(dmadata.zeroFillEntries) + " zero-fill; decompressed image " +
          std::to_string(dmadata.decompressedBytes) + " bytes = " +
          hexText(dmadata.decompressedBytes) + ")\n";
  text += "yaz0_segments=" + ootJoinInts(walk.yaz0SegmentIds) + " (" +
          std::to_string(walk.yaz0BytesOut) + " bytes out)\n";
  text += "audio_segments=" + ootSegmentLine(walk, quad.soundfont.segment, "Audiobank") + ", " +
          ootSegmentLine(walk, quad.sequence.segment, "Audioseq") + ", " +
          ootSegmentLine(walk, quad.samplebank.segment, "Audiotable") + ", " +
          ootSegmentLine(walk, quad.codeSegment, "code") + "\n";
  text += "audio_tables=soundfont code+" + hexText(soundfontTable.codeOffset) + " [" +
          std::to_string(soundfontTable.count) + "]; sequence code+" +
          hexText(sequenceTable.codeOffset) + " [" + std::to_string(sequenceTable.count) +
          "]; samplebank code+" + hexText(sampleBankTable.codeOffset) + " [" +
          std::to_string(sampleBankTable.count) + "]; sequence_font_list code+" +
          hexText(quad.fontListCodeOffset) + " [" + std::to_string(quad.fontList.size()) + " bytes]\n";
  std::string aliases;
  for (std::size_t i = 0; i < sequenceTable.entries.size(); ++i) {
    const OotTableEntry& entry = sequenceTable.entries[i];
    if (entry.size != 0) continue;
    if (!aliases.empty()) aliases += ",";
    aliases += std::to_string(i) + "->" + std::to_string(entry.romAddr);
  }
  text += "sequences=" + std::to_string(sequenceTable.realEntries) + " real of " +
          std::to_string(sequenceTable.count) + " entries; aliases=" +
          (aliases.empty() ? std::string("none") : aliases) +
          " (size-0 pointer entries are not packed as songs)\n";
  text += "sequence_decode=" + quad.sequence.decodeDetail + "\n";
  // The discovery evidence: the three tables were found by STRUCTURE (header/entry shape, tiling and content),
  // and the discriminator is the exact size-sum law — the soundfont entries' sizes sum to the Audiobank
  // segment's size, the sequence entries' to Audioseq's, the sample-bank entries' to Audiotable's. No per-game
  // symbol address is used, so an unrecognised cartridge carrying this music system locates the same way.
  text += "audio_tables_discovery=structural: entry-size sums equal the segment sizes (" +
          std::to_string(soundfontTable.realSizeSum) + " = Audiobank, " +
          std::to_string(sequenceTable.realSizeSum) + " = Audioseq, " +
          std::to_string(sampleBankTable.realSizeSum) + " = Audiotable); font list is the validated code gap\n";
  text += "score=" + std::to_string(quad.score) + "\n";
  return text;
}

// ---- stage 3: build the same image the extracted loader builds (n64_set.cpp's buildZeldaSet) ------------

Result<N64SetImage> ootBuildSetImage(const OotWalk& walk, const OotQuad& quad, const N64RomProbe& probe,
                                     const std::string& abiSource, std::string* provenance,
                                     N64OotLocatedBlobs* blobs) {
  const OotTableCandidate& soundfontSource =
      walk.codeTables[static_cast<std::size_t>(quad.soundfont.tableIndex)];
  const OotTableCandidate& sequenceSource =
      walk.codeTables[static_cast<std::size_t>(quad.sequence.tableIndex)];
  const OotTableCandidate& sampleBankSource =
      walk.codeTables[static_cast<std::size_t>(quad.samplebank.tableIndex)];
  if (sequenceSource.realEntries == 0) {
    return ootFail<N64SetImage>(
        Code::NoSequence,
        "the located sequence table (code+" + hexText(sequenceSource.codeOffset) + ", " +
            std::to_string(sequenceSource.count) +
            " entries) has zero real entries; refusing rather than fabricating empty songs");
  }

  std::vector<N64DescriptorTable> descriptorTables;
  descriptorTables.reserve(4);
  const auto appendTable = [&descriptorTables](N64DescriptorKind kind, const OotTableCandidate& source) {
    N64DescriptorTable table;
    table.kind = kind;
    table.entries.reserve(source.entries.size());
    for (const OotTableEntry& entry : source.entries) {
      N64DescriptorEntry record;
      record.romAddr = entry.romAddr;
      record.size = entry.size;
      record.medium = static_cast<std::int8_t>(entry.medium);
      record.cachePolicy = static_cast<std::int8_t>(entry.cachePolicy);
      record.shortData1 = static_cast<std::int16_t>(entry.shortData1);
      record.shortData2 = static_cast<std::int16_t>(entry.shortData2);
      record.shortData3 = static_cast<std::int16_t>(entry.shortData3);
      table.entries.push_back(record);
    }
    descriptorTables.push_back(std::move(table));
  };
  appendTable(N64DescriptorKind::SoundfontTable, soundfontSource);
  appendTable(N64DescriptorKind::SequenceTable, sequenceSource);
  appendTable(N64DescriptorKind::SampleBankTable, sampleBankSource);
  N64DescriptorTable fontListTable;
  fontListTable.kind = N64DescriptorKind::SequenceFontList;
  fontListTable.aux = quad.fontList;
  descriptorTables.push_back(std::move(fontListTable));

  const Result<std::vector<std::uint8_t>> descriptorPayload =
      serializeAudioTables(descriptorTables, walk.abi);
  if (!descriptorPayload.ok()) {
    return ootFail<N64SetImage>(descriptorPayload.error.code,
                                "locateOotSet: AudioTables descriptor payload: " +
                                    descriptorPayload.error.detail);
  }

  const std::span<const std::uint8_t> sequenceSegment = walk.bytes(quad.sequence.segment);
  std::vector<N64SetInput> inputs;
  inputs.reserve(sequenceSource.entries.size() + 4);
  inputs.push_back(N64SetInput{N64BlobKind::AudioTables, "audio_tables", *descriptorPayload});
  for (std::size_t i = 0; i < sequenceSource.entries.size(); ++i) {
    const OotTableEntry& entry = sequenceSource.entries[i];
    if (entry.size == 0) continue;
    const std::size_t start = static_cast<std::size_t>(sequenceSource.headerRomAddr) +
                              static_cast<std::size_t>(entry.romAddr);
    inputs.push_back(N64SetInput{N64BlobKind::Sequence, "seq_" + std::to_string(i) + ".aseq",
                                 sequenceSegment.subspan(start, static_cast<std::size_t>(entry.size))});
  }
  inputs.push_back(N64SetInput{N64BlobKind::Soundfont, "Audiobank", walk.bytes(quad.soundfont.segment)});
  inputs.push_back(
      N64SetInput{N64BlobKind::SampleBank, "Audiotable", walk.bytes(quad.samplebank.segment)});
  const std::string report = ootProvenanceText(walk, quad, probe, abiSource);
  const std::vector<std::uint8_t> reportBytes(report.begin(), report.end());
  inputs.push_back(N64SetInput{N64BlobKind::EngineTable, "provenance", reportBytes});

  const std::string title = probe.title.empty() ? probe.gameCode : probe.title;
  const std::string sourceName = title.empty() ? std::string("rom: unknown N64 image") : "rom: " + title;
  Result<N64SetImage> located = buildSetImage(inputs, walk.abi, sourceName, report);
  if (!located.ok()) {
    return ootFail<N64SetImage>(located.error.code, "locateOotSet: " + located.error.detail);
  }

  if (blobs != nullptr) {
    N64OotLocatedBlobs info;
    info.dmadataOffset = walk.dmadata.offset;
    info.dmadataEntries = static_cast<int>(walk.dmadata.entries.size());
    info.dmadataYaz0Entries = walk.dmadata.yaz0Entries;
    info.dmadataRawEntries = walk.dmadata.rawEntries;
    info.dmadataZeroFillEntries = walk.dmadata.zeroFillEntries;
    info.decompressedImageBytes = walk.dmadata.decompressedBytes;
    const auto fillSegment = [&walk](int id, int* outId, std::uint32_t* vrom, std::uint32_t* size) {
      *outId = id;
      *vrom = walk.segments[static_cast<std::size_t>(id)].dma.vromStart;
      *size = walk.segments[static_cast<std::size_t>(id)].dma.decompressedSize();
    };
    fillSegment(quad.soundfont.segment, &info.audiobankId, &info.audiobankVromStart, &info.audiobankSize);
    fillSegment(quad.sequence.segment, &info.audioseqId, &info.audioseqVromStart, &info.audioseqSize);
    fillSegment(quad.samplebank.segment, &info.audiotableId, &info.audiotableVromStart,
                &info.audiotableSize);
    fillSegment(quad.codeSegment, &info.codeId, &info.codeVromStart, &info.codeSize);
    info.codeRomStart = walk.segments[static_cast<std::size_t>(quad.codeSegment)].dma.romStart;
    info.codeIsYaz0 = walk.segments[static_cast<std::size_t>(quad.codeSegment)].dma.compressed();
    info.soundfontTableCodeOffset = soundfontSource.codeOffset;
    info.sequenceTableCodeOffset = sequenceSource.codeOffset;
    info.sampleBankTableCodeOffset = sampleBankSource.codeOffset;
    info.soundfontTableEntries = soundfontSource.count;
    info.sequenceTableEntries = sequenceSource.count;
    info.sampleBankTableEntries = sampleBankSource.count;
    info.sequenceFontListCodeOffset = quad.fontListCodeOffset;
    info.sequenceFontListSize = static_cast<std::uint32_t>(quad.fontList.size());
    info.sequenceRealEntries = sequenceSource.realEntries;
    info.sequencePointerEntries = sequenceSource.pointerEntries;
    info.sequenceBlobCount = sequenceSource.realEntries;
    info.sequenceDecoded = quad.sequence.decoded;
    info.sequenceDecodeFailed = quad.sequence.decodeFailed;
    info.yaz0SegmentIds = walk.yaz0SegmentIds;
    info.yaz0BytesOut = walk.yaz0BytesOut;
    info.score = quad.score;
    *blobs = std::move(info);
  }
  *provenance = report;
  return located;
}

}  // namespace

Result<N64SetImage> locateOotSet(std::span<const std::uint8_t> normalisedRom,
                                 const N64OotLocateOptions& options, std::string* detail,
                                 N64OotLocatedBlobs* blobs) {
  if (normalisedRom.size() < 0x40) {
    return ootFail<N64SetImage>(Code::TooSmall, "ROM image is " + std::to_string(normalisedRom.size()) +
                                                    " bytes; shorter than the 0x40-byte cartridge header");
  }
  const N64RomProbe probe = probeN64Rom(normalisedRom);
  if (probe.order != N64RomOrder::Z64) {
    return ootFail<N64SetImage>(Code::BadSignature,
                                std::string("not a normalised .z64 image (probe order value ") +
                                    std::to_string(static_cast<int>(probe.order)) +
                                    "); normalise the user's dump with normaliseN64Rom first");
  }
  const bool zeldaCode = isZelda64GameCode(probe.gameCode);
  OotDmadata dmadata;
  std::string dmadataWhy;
  if (!findOotDmadata(normalisedRom, options, &dmadata, &dmadataWhy)) {
    if (!zeldaCode) {
      return ootFail<N64SetImage>(Code::BadSignature,
                                  "not an OoT/MM cartridge: game code '" + probe.gameCode +
                                      "' is not a Zelda64 title and " + dmadataWhy);
    }
    return ootFail<N64SetImage>(Code::CorruptHeader, dmadataWhy);
  }

  MmlAbiId abi = options.abi;
  std::string abiSource;
  if (abi == MmlAbiId::Unknown) {
    if (probe.gameCode.compare(0, 3, "NZS") == 0) {
      abi = MmlAbiId::Mm;
      abiSource = "the cartridge's game code";
    } else if (zeldaCode) {
      abi = MmlAbiId::Oot;
      abiSource = "the cartridge's game code";
    } else {
      abi = MmlAbiId::Oot;
      abiSource = "the default (the game code names no supported title)";
    }
  } else {
    if (abi != MmlAbiId::Oot && abi != MmlAbiId::Mm) {
      return ootFail<N64SetImage>(
          Code::UnsupportedValue,
          std::string("the Zelda64 locator cannot use the ") + ootAbiName(abi) +
              " ABI: the Zelda64 AudioTables are the Oot/Mm soundfont family");
    }
    abiSource = "the caller's options";
  }

  OotWalk walk;
  walk.rom = normalisedRom;
  walk.options = &options;
  walk.abi = abi;
  walk.dmadata = dmadata;
  walk.segments.resize(dmadata.entries.size());
  for (std::size_t i = 0; i < walk.segments.size(); ++i) {
    walk.segments[i].id = static_cast<int>(i);
    walk.segments[i].dma = dmadata.entries[i];
  }

  OotQuad quad;
  std::string quadFailure;
  for (int segment = 0; segment < static_cast<int>(walk.segments.size()); ++segment) {
    if (walk.segments[static_cast<std::size_t>(segment)].dma.zeroFill) continue;
    if (!walk.loadSegment(segment)) {
      return ootFail<N64SetImage>(Code::CorruptHeader, "audio data: " + walk.loadFailure);
    }
    std::vector<OotTableCandidate> candidates = scanOotTables(walk.bytes(segment), options);
    if (static_cast<int>(candidates.size()) < kOotMinQuadTables) continue;
    std::string singleFailure;
    if (ootTryResolveQuad(walk, segment, candidates, &quad, &singleFailure)) {
      walk.codeTables = std::move(candidates);
      break;
    }
    if (singleFailure.size() > quadFailure.size()) quadFailure = singleFailure;
  }
  if (!quad.valid) {
    std::string text = quadFailure;
    if (text.empty()) {
      text = "no consistent AudioTable quad located: no decompressed segment carried three "
             "AudioTable-shaped tables (searched " +
             std::to_string(walk.dmadata.entries.size()) + " dmadata entries)";
    }
    return ootFail<N64SetImage>(Code::CorruptHeader, text);
  }

  std::string provenance;
  Result<N64SetImage> located = ootBuildSetImage(walk, quad, probe, abiSource, &provenance, blobs);
  if (!located.ok()) return located;
  if (detail != nullptr) *detail = provenance;
  return located;
}

}  // namespace akseq::codec::n64
