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
                   const N64Sm64LocateOptions& options, BankSetsInfo* out, std::string* why) {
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
  if (assignments != options.bankSetAssignments) {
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

ScanOutcome scanAlSeqFiles(std::span<const std::uint8_t> rom, const N64Sm64LocateOptions& options) {
  constexpr std::size_t kHardCandidateCap = 64;
  ScanOutcome outcome;
  std::string ignored;
  for (std::uint64_t at = 0; at + 4 <= rom.size(); at += 16) {
    const std::uint16_t magic = readU16(rom, static_cast<std::size_t>(at));
    const std::uint16_t count = readU16(rom, static_cast<std::size_t>(at + 2));
    TableKind kind = TableKind::Ctl;
    int expected = 0;
    std::size_t kindIndex = 0;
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
    ++outcome.rawHits[kindIndex];
    std::vector<Candidate>& target = kind == TableKind::Ctl   ? outcome.ctl
                                     : kind == TableKind::Tbl ? outcome.tbl
                                                              : outcome.sequences;
    if (target.size() >= kHardCandidateCap) continue;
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
  const std::size_t cap =
      static_cast<std::size_t>(std::max(options.maxCandidatesPerKind, 1));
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
                 const ScanOutcome& scan, LocatedSet* best, std::string* bestFailure) {
  bool found = false;
  for (const Candidate& ctl : scan.ctl) {
    for (const Candidate& tbl : scan.tbl) {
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
                           static_cast<int>(ctl.entries.size()), options, &bankSets, &why)) {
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

  ScanOutcome scan = scanAlSeqFiles(normalisedRom, options);
  // Validate each sequence-table candidate by decoding it (once; the result is cached on the candidate).
  std::string decodeFailure;
  if (options.validateByDecode) {
    for (Candidate& candidate : scan.sequences) {
      const bool decodable = decodeLocatedSequences(normalisedRom, &candidate);
      if (!decodable && decodeFailure.empty()) decodeFailure = candidate.decodeDetail;
      // A set that decodes all sequences is the most likely real one; a set with per-sequence refusals is
      // still accepted (sequence 0 decoded) but ranked below a clean one.
      candidate.score -= std::min(candidate.decodeFailedCount, 5);
    }
  }
  LocatedSet best;
  std::string scanFailure;
  const bool found = findBestSet(normalisedRom, options, scan, &best, &scanFailure);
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

}  // namespace akseq::codec::n64
