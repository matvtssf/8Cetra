// Akao Sequencer — PARASITE EVE (AKAO PS1 VERSION_2) INPUT DRIVER.
//
// The format facts and the measurements this file is written against are stated in
// `akao_pe_import.h` and in docs/235; the byte-level rules come from VGMTrans `Akao/AkaoSeq.cpp`
// (zlib), whose VERSION_1_2/VERSION_2 event map this is an independent implementation of.

#include "akseq/codec/akao/akao_pe_import.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <map>
#include <numeric>
#include <optional>
#include <set>
#include <string>
#include <vector>

namespace akseq::codec::akao {
namespace {

// ---- VERSION_2 layout constants -------------------------------------------------------------------
constexpr std::uint32_t kSequenceHeader = 0x20;   // FF7's is 0x14
constexpr std::uint32_t kTrackBitsAt = 0x10;
constexpr std::uint32_t kPointerTableAt = 0x20;   // FF7's is 0x14
constexpr std::uint32_t kMaxTrackBits = 0xFFFFFFu;
constexpr int kMaxTracks = 24;
constexpr std::uint32_t kCollectionHeader = 0x40;
constexpr std::uint32_t kArtBytes = 0x40;
constexpr std::uint32_t kMaxArts = 300;
constexpr std::size_t kRegionBytes = 8;
constexpr int kMaxRegions = 64;
constexpr int kDrumRecords = 12;
constexpr std::size_t kDrumRecordBytes = 6;       // FF7's is 5
constexpr int kDrumOctave = 2;
constexpr std::size_t kMaxEventsPerTrack = 200000;
constexpr std::int32_t kMaxCommensurateLoopPeriod = 24576;
constexpr std::size_t kMaxAnalysisSteps = 500000;
constexpr std::size_t kMaxEmitSteps = 2000000;
constexpr double kDefaultDriftingSeconds = 180.0;
constexpr std::uint32_t kSyntheticLoopOffsetBase = 0x80000000u;
constexpr std::array<std::uint16_t, 11> kDeltaTable{192, 96, 48, 24, 12, 6, 3, 32, 16, 8, 4};

// The model's own tempo law is `BPM = period / 214.998204` (FF7's 0x43D1 timer). VERSION_2 uses the
// 0x44E8 timer, which is the FF8/FF9 divisor 218.453333 — measured, not assumed: the two differ by
// 1.6%, so an unrescaled word plays every PE song 1.6% fast.
constexpr double kModelTempoDivisor = 214.998204;
constexpr double kV2TempoDivisor = 218.453333;

std::uint16_t rescaleTempoWord(std::uint16_t v2Word) noexcept {
  const long rescaled =
      std::lround(static_cast<double>(v2Word) * (kModelTempoDivisor / kV2TempoDivisor));
  return static_cast<std::uint16_t>(std::clamp<long>(rescaled, 1L, 65535L));
}

std::uint16_t le16(const std::uint8_t* p) noexcept {
  return static_cast<std::uint16_t>(p[0] | (p[1] << 8));
}

std::uint32_t le32(const std::uint8_t* p) noexcept {
  return static_cast<std::uint32_t>(p[0]) | (static_cast<std::uint32_t>(p[1]) << 8) |
         (static_cast<std::uint32_t>(p[2]) << 16) | (static_cast<std::uint32_t>(p[3]) << 24);
}

bool isAkao(const std::uint8_t* p) noexcept {
  return p[0] == 'A' && p[1] == 'K' && p[2] == 'A' && p[3] == 'O';
}

template <class T>
Result<T> fail(Code code, std::string detail, std::uint64_t offset = 0) {
  Result<T> r{};
  r.error = Error{code, std::move(detail), offset};
  return r;
}

// ---- the source structures ------------------------------------------------------------------------

struct Art {
  int id = 0;
  std::uint32_t start = 0;   // ABSOLUTE SPU byte address, exactly as the driver keys it
  std::uint32_t loop = 0;    // ABSOLUTE SPU byte address
  std::array<std::uint8_t, 8> fields{};  // ar, dr, sl, sr, rr, attackMode, sustainMode, releaseMode
  std::uint32_t pitchC = 0;  // the base pitch for C; the twelve-entry table's first word
  bool valid = false;
};

struct Collection {
  std::uint32_t at = 0;
  std::uint32_t spuDest = 0;
  std::uint32_t sectionSize = 0;
  std::uint32_t startArt = 0;
  std::uint32_t endArt = 0;
  std::uint32_t artsAt = 0;
  std::uint32_t sectionAt = 0;
  std::vector<Art> arts;
};

struct Region {
  std::uint8_t art = 0;
  std::uint8_t low = 0;
  std::uint8_t high = 0;
  std::uint8_t ar = 0;   // attack rate
  std::uint8_t sr = 0;   // sustain rate
  std::uint8_t sm = 0;   // sustain mode
  std::uint8_t rr = 0;   // release rate
  std::uint8_t vol = 0;  // 0 = unity in the reference; every region in the rip set states 0
  int row = -1;          // the appended bank row carrying this region's envelope
};

struct Instrument {
  std::uint32_t at = 0;  // sequence-relative offset of the region table
  std::vector<Region> regions;
};

struct DrumRec {
  std::uint8_t art = 0;
  std::uint8_t relUnity = 0;
  std::uint16_t atten = 0;
  std::uint8_t pan = 64;
  bool reverb = false;
  bool used = false;
};

struct DrumKit {
  std::uint32_t at = 0;  // sequence-relative offset
  std::array<DrumRec, kDrumRecords> records{};
};

struct SeqInfo {
  std::uint32_t at = 0;
  std::uint16_t id = 0;
  std::uint16_t size = 0;
  std::uint16_t reverb = 0;
  std::uint32_t trackBits = 0;
  std::uint32_t length = 0;
  int tracks = 0;
  std::vector<std::uint32_t> trackStarts;
};

// ---- the two header readers -----------------------------------------------------------------------

// `out` may be null: the input driver's predicate asks for the SHAPE only, and must stay allocation-free
// (it is `noexcept`, so a `bad_alloc` inside it would terminate the process rather than decline).
bool readSequence(std::span<const std::uint8_t> image, std::uint32_t at, SeqInfo* out) noexcept {
  // 0x30, not the 0x20 header: the version guess reads the word at 0x2C, which for a one-track sequence
  // is already event bytes, so the read must be inside the image.
  if (static_cast<std::size_t>(at) + 0x30 > image.size()) return false;
  const std::uint8_t* p = image.data() + at;
  if (!isAkao(p)) return false;
  const std::uint16_t size = le16(p + 6);
  if (size == 0) return false;  // a zero size field is a sample collection, not a sequence
  // The reference's own version guess: word@0x1C zero and word@0x2C non-zero is VERSION_2.
  if (le32(p + 0x1C) != 0) return false;
  if (le32(p + 0x2C) == 0) return false;
  const std::uint32_t bits = le32(p + kTrackBitsAt);
  if ((bits & ~kMaxTrackBits) != 0) return false;
  const int tracks = std::popcount(bits);
  if (tracks <= 0 || tracks > kMaxTracks) return false;
  const std::uint32_t length = 0x10u + size;
  if (static_cast<std::size_t>(at) + length > image.size()) return false;

  if (out != nullptr) {
    out->at = at;
    out->id = le16(p + 4);
    out->size = size;
    out->reverb = le16(p + 8);
    out->trackBits = bits;
    out->length = length;
    out->tracks = tracks;
    out->trackStarts.clear();
  }
  for (int t = 0; t < tracks; ++t) {
    const std::uint32_t slot = kPointerTableAt + static_cast<std::uint32_t>(t) * 2u;
    if (slot + 2u > length) return false;
    const std::uint32_t start = slot + 2u + le16(p + slot);
    if (start >= length) return false;
    if (out != nullptr) out->trackStarts.push_back(start);
  }
  return true;
}

// `out` may be null for the same reason as above: the predicate wants the shape, not the records.
bool readCollection(std::span<const std::uint8_t> image, std::uint32_t at, Collection* out) {
  if (static_cast<std::size_t>(at) + kCollectionHeader > image.size()) return false;
  const std::uint8_t* p = image.data() + at;
  if (!isAkao(p)) return false;
  if (le16(p + 6) != 0) return false;
  const std::uint32_t spuDest = le32(p + 0x10);
  std::uint32_t sectionSize = le32(p + 0x14);
  const std::uint32_t startArt = le32(p + 0x18);
  std::uint32_t endArt = le32(p + 0x1C);
  if (endArt == 0) endArt = 0x100;
  if (endArt <= startArt) return false;
  const std::uint32_t count = endArt - startArt;
  if (count == 0 || count > kMaxArts) return false;
  const std::uint32_t artsAt = at + kCollectionHeader;
  const std::size_t artsEnd = static_cast<std::size_t>(artsAt) + static_cast<std::size_t>(count) * kArtBytes;
  if (artsEnd > image.size()) return false;
  const auto sectionAt = static_cast<std::uint32_t>(artsEnd);
  if (sectionAt >= image.size()) return false;
  if (static_cast<std::size_t>(sectionAt) + sectionSize > image.size()) {
    sectionSize = static_cast<std::uint32_t>(image.size() - sectionAt);
  }
  if (out == nullptr) return true;

  out->at = at;
  out->spuDest = spuDest;
  out->sectionSize = sectionSize;
  out->startArt = startArt;
  out->endArt = endArt;
  out->artsAt = artsAt;
  out->sectionAt = sectionAt;
  out->arts.clear();
  out->arts.reserve(count);
  for (std::uint32_t i = 0; i < count; ++i) {
    const std::uint8_t* a = image.data() + artsAt + static_cast<std::size_t>(i) * kArtBytes;
    Art art;
    art.id = static_cast<int>(startArt + i);
    art.start = le32(a);
    art.loop = le32(a + 4);
    for (std::size_t k = 0; k < 8; ++k) art.fields[k] = a[8 + k];
    art.pitchC = le32(a + 0x10);
    // The reference refuses a record whose addresses do not sit inside the section the header names.
    art.valid = art.start >= spuDest && art.loop >= spuDest && art.start <= art.loop;
    out->arts.push_back(art);
  }
  return true;
}

// ---- the model-side helpers -----------------------------------------------------------------------

Category categoryOf(std::uint8_t opcode) noexcept {
  switch (opcode) {
    case 0xA0: return Category::End;
    case 0xE8:
    case 0xE9: return Category::Tempo;
    case 0xFD:
    case 0xFE: return Category::Meter;
    case 0xC8:
    case 0xC9:
    case 0xCA:
    case 0xF0:
    case 0xF1: return Category::Loop;
    case 0xEE:
    case 0xEF: return Category::Jump;
    default: return Category::Control;
  }
}

Event makeEvent(std::uint32_t offset, std::uint8_t opcode, std::uint8_t operands,
                const std::uint8_t* raw, std::int32_t tick) noexcept {
  Event e;
  e.offset = offset;
  e.opcode = opcode;
  e.operandBytes = operands;
  for (std::uint8_t i = 0; i < operands && i < 3; ++i) e.raw[i] = raw[i];
  e.category = categoryOf(opcode);
  e.mnemonic = opcodeMnemonic(opcode);
  e.tick = tick;
  if (operands == 1) {
    e.operand = raw[0];
    e.signedOperand = static_cast<std::int8_t>(raw[0]);
  } else if (operands == 2) {
    e.operand = le16(raw);
    e.signedOperand = static_cast<std::int16_t>(e.operand);
  } else if (operands == 3) {
    e.operand = raw[0];
    e.signedOperand = static_cast<std::int16_t>(le16(raw + 1));
  }
  return e;
}

// The base opcodes 0xA0..0xDF are VERSION_1_0's, width for width, so the model's own table answers
// them. 0xE0 and above are VERSION_2's own: 0xE0 is an unknown one-byte command the reference walks
// past, 0xFC carries a sub-opcode, and everything else stops the track.
bool baseOperands(std::uint8_t opcode, std::uint8_t& operands) noexcept {
  if (opcode < 0xA0 || opcode > 0xDF) return false;
  const OpcodeInfo info = opcodeInfo(opcode);
  if (!info.known) return false;
  operands = info.operands;
  return true;
}

struct SubOp {
  std::uint8_t operands;
  bool known;
};

SubOp subOperands(std::uint8_t sub) noexcept {
  switch (sub) {
    case 0x00: return {2, true};  // Tempo
    case 0x01: return {3, true};  // TempoFade
    case 0x02: return {2, true};  // ReverbDepth
    case 0x03: return {3, true};  // ReverbDepthFade
    case 0x04: return {2, true};  // DrumOn
    case 0x05: return {0, true};  // DrumOff
    case 0x06: return {2, true};  // UnconditionalJump
    case 0x07: return {3, true};  // CpuConditionalJump
    case 0x08: return {3, true};  // LoopBranch
    case 0x09: return {3, true};  // LoopBreak
    case 0x0A: return {1, true};  // ProgramChangeNoAttack
    case 0x12: return {2, true};  // VolumeFade
    case 0x14: return {2, true};  // ProgramChange (key-split instrument)
    case 0x15: return {2, true};  // TimeSignature
    case 0x16: return {2, true};  // Measure
    default: return {0, false};
  }
}

// The unity-key fold the reference uses for a VERSION_1_1/2 articulation: the base pitch for C is the
// sample's natural rate as a multiple of 0x1000, so the cents it is away from unity move the unity key
// and the remainder is the fine tune. Measured against the driver: every sampled PITCH register lands on
// an integer key with at most the fine tune's cents of residual.
void foldPitch(std::uint32_t pitchC, int& unityKey, int& fineTuneCents) noexcept {
  const double multiplier = static_cast<double>(pitchC) / 4096.0;
  const double cents = multiplier > 0.0 ? std::log2(multiplier) * 1200.0 : 0.0;
  const auto coarse = static_cast<std::int8_t>(cents / 100.0);
  const auto fine = static_cast<std::int16_t>(static_cast<int>(cents) % 100);
  unityKey = 72 - coarse;
  fineTuneCents = fine;
}

// ---- the per-song context the walk reads ----------------------------------------------------------

struct Context {
  std::span<const std::uint8_t> image;
  std::span<const std::uint8_t> seq;   // the sequence bytes only
  std::uint32_t seqAt = 0;
  const Collection* collection = nullptr;
  play::AkaoBank* bank = nullptr;
  PeImportStats* stats = nullptr;
  std::map<int, int> artRow;                 // articulation id -> bank row (identity, but explicit)
  std::map<std::uint32_t, Instrument> instruments;
  std::map<std::uint32_t, DrumKit> kits;
  int silentRow = -1;
};

// Returns a silent bank row (spuStart=0, spuLoop=0 with spuDest > 0) for unresolved arts so switching
// away from a previous valid instrument silences the track rather than keeping the old instrument.
int ensureSilentRow(Context& ctx) {
  if (ctx.silentRow >= 0) return ctx.silentRow;
  if (ctx.bank == nullptr || ctx.bank->articulations.empty() || ctx.bank->spuDest == 0) return -1;
  if (!ctx.artRow.contains(0)) {
    if (ctx.bank->programMap.empty()) ctx.bank->programMap.resize(256, -1);
    ctx.bank->programMap[0] = 0;
    ctx.silentRow = 0;
    return 0;
  }
  if (ctx.bank->articulations.size() < 256) {
    play::AkaoArticulation row;
    row.spuStart = 0;
    row.spuLoop = 0;
    row.storedRateHz = 44100;
    const int idx = static_cast<int>(ctx.bank->articulations.size());
    ctx.bank->articulations.push_back(row);
    ctx.bank->articulationNames.push_back("PE silent");
    ctx.bank->programMap.resize(std::max<std::size_t>(256, ctx.bank->articulations.size()), -1);
    ctx.bank->programMap[static_cast<std::size_t>(idx)] = idx;
    ctx.silentRow = idx;
    return idx;
  }
  return -1;
}

// A key-split instrument table: 8-byte regions until a region whose first byte is >= 0x80, which is the
// reference's terminator. The gaps between stated ranges are closed the way the reference closes them
// (`keyLow = previous keyHigh + 1`, first low 0, last high 0x7F) so every key resolves to a row.
Instrument readInstrument(const Context& ctx, std::uint32_t at) {
  Instrument instrument;
  instrument.at = at;
  const std::size_t imageAt = static_cast<std::size_t>(ctx.seqAt) + at;
  for (int k = 0; k < kMaxRegions; ++k) {
    const std::size_t regionAt = imageAt + static_cast<std::size_t>(k) * kRegionBytes;
    if (regionAt + kRegionBytes > ctx.image.size()) break;
    const std::uint8_t* p = ctx.image.data() + regionAt;
    if (p[0] >= 0x80) break;  // the terminator
    Region region;
    region.art = p[0];
    region.low = p[1];
    region.high = p[2];
    region.ar = p[3];
    region.sr = p[4];
    region.sm = p[5];
    region.rr = p[6];
    region.vol = p[7];
    instrument.regions.push_back(region);
  }
  for (std::size_t i = 0; i < instrument.regions.size(); ++i) {
    if (i == 0) {
      instrument.regions[i].low = 0;
    } else {
      instrument.regions[i].low = static_cast<std::uint8_t>(
          std::min<int>(255, static_cast<int>(instrument.regions[i - 1].high) + 1));
    }
  }
  if (!instrument.regions.empty()) instrument.regions.back().high = 0x7F;
  return instrument;
}

// One appended bank row per region: the articulation's samples with the region's own attack rate,
// sustain rate, sustain mode and release rate composed over the articulation's other four fields.
// Measured on `120 Under the Progress` art 51: the driver keys 0x80FF/0x4F08, which is exactly this.
void appendRegionRows(Context& ctx, Instrument& instrument) {
  for (Region& region : instrument.regions) {
    const auto art = ctx.artRow.find(static_cast<int>(region.art));
    if (art == ctx.artRow.end() || ctx.bank == nullptr) {
      region.row = ensureSilentRow(ctx);
      ++ctx.stats->unresolvedArts;
      continue;
    }
    play::AkaoArticulation row = ctx.bank->articulations[static_cast<std::size_t>(art->second)];
    std::array<std::uint8_t, 8> fields = row.adsrFields;
    fields[0] = region.ar;  // attack rate
    fields[3] = region.sr;  // sustain rate
    fields[4] = region.rr;  // release rate
    fields[6] = region.sm;  // sustain mode
    row.adsrFields = fields;
    row.adsr = play::adsrFromFields(fields.data());
    region.row = static_cast<int>(ctx.bank->articulations.size());
    ctx.bank->articulations.push_back(row);
    ctx.bank->articulationNames.push_back("PE art " + std::to_string(region.art) + " (keys " +
                                          std::to_string(region.low) + ".." +
                                          std::to_string(region.high) + ")");
    ctx.bank->programMap.resize(std::max<std::size_t>(256, ctx.bank->articulations.size()), -1);
    ctx.bank->programMap[static_cast<std::size_t>(region.row)] = region.row;
    ++ctx.stats->keySplitRegions;
  }
}

DrumKit readDrumKit(const Context& ctx, std::uint32_t at) {
  DrumKit kit;
  kit.at = at;
  const std::size_t imageAt = static_cast<std::size_t>(ctx.seqAt) + at;
  for (int k = 0; k < kDrumRecords; ++k) {
    const std::size_t recordAt = imageAt + static_cast<std::size_t>(k) * kDrumRecordBytes;
    if (recordAt + kDrumRecordBytes > ctx.image.size()) break;
    const std::uint8_t* p = ctx.image.data() + recordAt;
    DrumRec& record = kit.records[static_cast<std::size_t>(k)];
    record.art = p[0];
    record.relUnity = p[1];
    record.atten = le16(p + 2);
    record.pan = static_cast<std::uint8_t>(p[4] & 0x7F);
    record.reverb = p[5] != 0;
    const bool allZero = p[0] == 0 && p[1] == 0 && p[2] == 0 && p[3] == 0 && p[4] == 0 && p[5] == 0;
    record.used = !allZero && !(p[0] == 0 && record.atten == 0);
  }
  return kit;
}

// ---- Pass 1 & global tempo map --------------------------------------------------------------------

struct TempoPoint {
  std::int32_t tick = 0;
  std::uint16_t v2Word = 0;
};

class GlobalTempoMap {
 public:
  void build(std::vector<TempoPoint> raw) {
    points_.clear();
    std::stable_sort(raw.begin(), raw.end(),
                     [](const TempoPoint& a, const TempoPoint& b) { return a.tick < b.tick; });
    const auto defaultWord = static_cast<std::uint16_t>(std::lround(80.0 * kV2TempoDivisor));
    for (const TempoPoint& pt : raw) {
      if (pt.tick < 0 || pt.v2Word == 0) continue;
      if (!points_.empty() && points_.back().tick == pt.tick) {
        points_.back().v2Word = pt.v2Word;
      } else {
        points_.push_back(pt);
      }
    }
    if (points_.empty() || points_.front().tick > 0) {
      points_.insert(points_.begin(), TempoPoint{0, defaultWord});
    }
  }

  [[nodiscard]] std::uint16_t wordAt(std::int32_t tick) const noexcept {
    std::uint16_t word = points_.front().v2Word;
    for (const TempoPoint& pt : points_) {
      if (pt.tick > tick) break;
      word = pt.v2Word;
    }
    return word;
  }

  [[nodiscard]] double secondsAt(std::int32_t targetTick) const noexcept {
    if (targetTick <= 0) return 0.0;
    double seconds = 0.0;
    std::int32_t prevTick = 0;
    double bpm = static_cast<double>(points_.front().v2Word) / kV2TempoDivisor;
    for (std::size_t i = 1; i < points_.size(); ++i) {
      const std::int32_t t = points_[i].tick;
      if (t >= targetTick) break;
      if (t > prevTick) {
        seconds += static_cast<double>(t - prevTick) * 60.0 / (bpm * 48.0);
        prevTick = t;
      }
      bpm = static_cast<double>(points_[i].v2Word) / kV2TempoDivisor;
    }
    if (targetTick > prevTick) {
      seconds += static_cast<double>(targetTick - prevTick) * 60.0 / (bpm * 48.0);
    }
    return seconds;
  }

  [[nodiscard]] std::int32_t ticksForSeconds(double targetSeconds) const noexcept {
    if (targetSeconds <= 0.0) return 0;
    double seconds = 0.0;
    std::int32_t prevTick = 0;
    double bpm = static_cast<double>(points_.front().v2Word) / kV2TempoDivisor;
    for (std::size_t i = 1; i < points_.size(); ++i) {
      const std::int32_t t = points_[i].tick;
      const double segSec = static_cast<double>(t - prevTick) * 60.0 / (bpm * 48.0);
      if (seconds + segSec >= targetSeconds) {
        const double rem = targetSeconds - seconds;
        const std::int32_t extra = static_cast<std::int32_t>(std::ceil(rem * bpm * 48.0 / 60.0));
        return prevTick + std::max<std::int32_t>(0, extra);
      }
      seconds += segSec;
      prevTick = t;
      bpm = static_cast<double>(points_[i].v2Word) / kV2TempoDivisor;
    }
    const double rem = targetSeconds - seconds;
    const std::int32_t extra = static_cast<std::int32_t>(std::ceil(rem * bpm * 48.0 / 60.0));
    return prevTick + std::max<std::int32_t>(0, extra);
  }

 private:
  std::vector<TempoPoint> points_;
};

struct CondTransition {
  int cond = 0;
  std::int32_t atTick = 0;
};

int currentScheduleCond(const std::vector<CondTransition>& schedule, std::int32_t tick) noexcept {
  int c = 0;
  for (const CondTransition& t : schedule) {
    if (tick >= t.atTick) c = t.cond;
  }
  return c;
}

struct ConditionDiscovery {
  std::vector<int> multiTrackConds;
  std::vector<std::set<int>> trackConds;
};

ConditionDiscovery discoverMultiTrackConditions(const Context& ctx,
                                                const std::vector<std::uint32_t>& starts) {
  ConditionDiscovery out;
  out.trackConds.resize(starts.size());
  const std::size_t length = ctx.seq.size();
  std::map<int, std::set<std::size_t>> tracksByCond;

  for (std::size_t t = 0; t < starts.size(); ++t) {
    std::vector<bool> visited(length, false);
    std::vector<std::uint32_t> stack;
    if (starts[t] < length) stack.push_back(starts[t]);

    while (!stack.empty()) {
      const std::uint32_t cur = stack.back();
      stack.pop_back();
      if (cur >= length || visited[cur]) continue;
      visited[cur] = true;

      const std::uint8_t op = ctx.seq[cur];
      if (op <= 0x99) {
        if (cur + 1 < length) stack.push_back(cur + 1);
        continue;
      }
      if (op <= 0x9F) continue;
      if (op == 0xFC) {
        if (cur + 1 >= length) continue;
        const std::uint8_t sub = ctx.seq[cur + 1];
        const SubOp info = subOperands(sub);
        if (!info.known) continue;
        const std::uint32_t operandsAt = cur + 2;
        const std::uint32_t after = operandsAt + info.operands;
        if (after > length) continue;
        const std::uint8_t* raw = ctx.seq.data() + operandsAt;
        if (sub == 0x06) {
          const auto rel = static_cast<std::int16_t>(le16(raw));
          const auto tgt = static_cast<std::int64_t>(after) + rel;
          if (tgt >= 0 && tgt < static_cast<std::int64_t>(length)) {
            stack.push_back(static_cast<std::uint32_t>(tgt));
          }
          continue;
        }
        if (sub == 0x07) {
          const int cond = static_cast<int>(raw[0]);
          const auto rel = static_cast<std::int16_t>(le16(raw + 1));
          const auto tgt = static_cast<std::int64_t>(after) + rel;
          if (cond > 0 && tgt >= 0 && tgt + 4 <= static_cast<std::int64_t>(length)) {
            const auto targetU32 = static_cast<std::uint32_t>(tgt);
            // Ignore dummy targets that jump into empty 00-byte padding (e.g. `216 Someone Calls Memorias`).
            const bool zeroPadding = ctx.seq[targetU32] == 0 && ctx.seq[targetU32 + 1] == 0 &&
                                     ctx.seq[targetU32 + 2] == 0 && ctx.seq[targetU32 + 3] == 0;
            if (!zeroPadding) {
              tracksByCond[cond].insert(t);
              out.trackConds[t].insert(cond);
              stack.push_back(targetU32);
            }
          }
        }
        if (after < length) stack.push_back(after);
        continue;
      }
      if (op == 0xE0) {
        if (cur + 1 < length) stack.push_back(cur + 1);
        continue;
      }
      std::uint8_t operands = 0;
      if (!baseOperands(op, operands)) continue;
      const std::uint32_t after = cur + 1 + operands;
      if (after > length) continue;
      if (op == 0xA0) continue;
      if (after < length) stack.push_back(after);
    }
  }

  for (const auto& [cond, tracks] : tracksByCond) {
    if (tracks.size() >= 2) out.multiTrackConds.push_back(cond);
  }
  return out;
}

struct TrackAnalysis {
  bool ended = false;
  bool loops = false;
  bool stopped = false;
  bool truncated = false;
  bool hasValidAudio = false;
  std::int32_t endTick = 0;
  std::int32_t loopStartTick = 0;
  std::int32_t loopEndTick = 0;
  std::int32_t period = 0;
  std::vector<TempoPoint> tempoPoints;
};

// Walk one track once in true execution order (executing 0xC8..0xC9 counted loops, 0xFC 0x06
// jumps, and scheduled 0xFC 0x07 transitions) to discover its intro/loop/end structure and tempo events.
TrackAnalysis analyzeTrack(const Context& ctx, std::uint32_t start,
                           const std::vector<CondTransition>& schedule,
                           const std::set<int>& trackConds) {
  TrackAnalysis out;
  const std::size_t length = ctx.seq.size();
  std::vector<std::int32_t> seenAtDepth0(length, -1);
  struct LoopFrame {
    std::uint32_t begin = 0;
    std::uint16_t count = 0;
  };
  std::vector<LoopFrame> loopStack;

  int targetCond = 0;
  std::int32_t targetScheduleTick = 0;
  for (const CondTransition& tr : schedule) {
    if (trackConds.contains(tr.cond)) {
      targetCond = tr.cond;
      targetScheduleTick = tr.atTick;
    }
  }

  std::uint32_t cur = start;
  std::int32_t tick = 0;
  std::uint8_t lastDelta = 0;
  std::uint8_t oneTime = 0;
  std::uint8_t deltaOverwrite = 0;
  bool useOneTime = false;
  int tookCond = 0;
  auto curTempoWord = static_cast<std::uint16_t>(std::lround(80.0 * kV2TempoDivisor));

  for (std::size_t step = 0; step < kMaxAnalysisSteps; ++step) {
    if (cur >= length) {
      out.truncated = true;
      out.endTick = tick;
      break;
    }
    const bool inTargetPhase =
        (tookCond == targetCond) || (targetCond > 0 && tick > targetScheduleTick + 65536);
    if (loopStack.empty() && inTargetPhase) {
      if (seenAtDepth0[cur] >= 0) {
        const std::int32_t ls = seenAtDepth0[cur];
        const std::int32_t period = tick - ls;
        if (period <= 0) {
          out.ended = true;
          out.endTick = tick;
        } else {
          out.loops = true;
          out.loopStartTick = ls;
          out.loopEndTick = tick;
          out.period = period;
        }
        break;
      }
      seenAtDepth0[cur] = tick;
    }

    const std::uint8_t op = ctx.seq[cur];
    if (op <= 0x99) {
      std::uint8_t delta = 0;
      if (useOneTime) {
        delta = oneTime;
        useOneTime = false;
      }
      if (deltaOverwrite != 0) delta = deltaOverwrite;
      if (delta == 0) delta = static_cast<std::uint8_t>(kDeltaTable[op % 11]);
      lastDelta = delta;
      tick += delta;
      ++cur;
      continue;
    }
    if (op <= 0x9F) {
      out.stopped = true;
      out.endTick = tick;
      break;
    }
    if (op == 0xFC) {
      if (cur + 1 >= length) {
        out.truncated = true;
        out.endTick = tick;
        break;
      }
      const std::uint8_t sub = ctx.seq[cur + 1];
      const SubOp info = subOperands(sub);
      if (!info.known) {
        out.stopped = true;
        out.endTick = tick;
        break;
      }
      const std::uint32_t operandsAt = cur + 2;
      if (static_cast<std::size_t>(operandsAt) + info.operands > length) {
        out.truncated = true;
        out.endTick = tick;
        break;
      }
      const std::uint8_t* raw = ctx.seq.data() + operandsAt;
      const std::uint32_t after = operandsAt + info.operands;
      switch (sub) {
        case 0x00: {
          const std::uint16_t word = le16(raw);
          if (word > 0) {
            curTempoWord = word;
            out.tempoPoints.push_back({tick, word});
          }
          break;
        }
        case 0x01: {
          const std::uint16_t span = raw[0] == 0 ? 256 : raw[0];
          const std::uint16_t targetWord = le16(raw + 1);
          if (targetWord > 0) {
            const int steps = std::clamp<int>(span, 1, 32);
            const int startWord = static_cast<int>(curTempoWord);
            const int deltaWord = static_cast<int>(targetWord) - startWord;
            for (int s = 1; s <= steps; ++s) {
              const auto w = static_cast<std::uint16_t>(
                  std::clamp(startWord + (deltaWord * s) / steps, 1, 65535));
              const std::int32_t at = tick + static_cast<std::int32_t>(span) * s / steps;
              out.tempoPoints.push_back({at, w});
            }
            curTempoWord = targetWord;
          }
          break;
        }
        case 0x04: {
          const auto rel = static_cast<std::int16_t>(le16(raw));
          const auto tgt = static_cast<std::int64_t>(after) + rel;
          if (tgt >= 0) {
            const DrumKit kit = readDrumKit(ctx, static_cast<std::uint32_t>(tgt));
            for (const DrumRec& rec : kit.records) {
              if (rec.used && ctx.artRow.contains(static_cast<int>(rec.art))) {
                out.hasValidAudio = true;
                break;
              }
            }
          }
          break;
        }
        case 0x06: {
          const auto rel = static_cast<std::int16_t>(le16(raw));
          const auto tgt = static_cast<std::int64_t>(after) + rel;
          if (tgt < 0 || tgt >= static_cast<std::int64_t>(length)) {
            out.truncated = true;
            out.endTick = tick;
            return out;
          }
          cur = static_cast<std::uint32_t>(tgt);
          continue;
        }
        case 0x07: {
          const auto rel = static_cast<std::int16_t>(le16(raw + 1));
          const auto tgt = static_cast<std::int64_t>(after) + rel;
          const int cond = static_cast<int>(raw[0]);
          if (tgt >= 0 && tgt < static_cast<std::int64_t>(length) &&
              currentScheduleCond(schedule, tick) >= cond && cond > tookCond) {
            loopStack.clear();
            std::fill(seenAtDepth0.begin(), seenAtDepth0.end(), -1);
            tookCond = cond;
            cur = static_cast<std::uint32_t>(tgt);
            continue;
          }
          break;
        }
        case 0x0A:
          if (ctx.artRow.contains(static_cast<int>(raw[0]))) out.hasValidAudio = true;
          break;
        case 0x14: {
          const auto rel = static_cast<std::int16_t>(le16(raw));
          const auto tgt = static_cast<std::int64_t>(after) + rel;
          if (tgt >= 0) {
            const Instrument inst = readInstrument(ctx, static_cast<std::uint32_t>(tgt));
            for (const Region& r : inst.regions) {
              if (ctx.artRow.contains(static_cast<int>(r.art))) {
                out.hasValidAudio = true;
                break;
              }
            }
          }
          break;
        }
        default:
          break;
      }
      cur = after;
      continue;
    }
    if (op == 0xE0) {
      ++cur;
      continue;
    }
    std::uint8_t operands = 0;
    if (!baseOperands(op, operands)) {
      out.stopped = true;
      out.endTick = tick;
      break;
    }
    const std::uint32_t operandsAt = cur + 1;
    if (static_cast<std::size_t>(operandsAt) + operands > length) {
      out.truncated = true;
      out.endTick = tick;
      break;
    }
    const std::uint8_t* raw = ctx.seq.data() + operandsAt;
    const std::uint32_t after = operandsAt + operands;
    if (op == 0xA0) {
      out.ended = true;
      out.endTick = tick;
      break;
    }
    if (op == 0xA1 && ctx.artRow.contains(static_cast<int>(raw[0]))) {
      out.hasValidAudio = true;
    } else if (op == 0xA2) {
      oneTime = raw[0];
      lastDelta = oneTime;
      useOneTime = true;
    } else if (op == 0xDC) {
      deltaOverwrite = static_cast<std::uint8_t>(
          std::clamp(static_cast<int>(lastDelta) + static_cast<std::int8_t>(raw[0]), 1, 255));
    } else if (op == 0xC8) {
      if (loopStack.size() < 4) loopStack.push_back(LoopFrame{after, 0});
    } else if (op == 0xC9) {
      const std::uint16_t count = raw[0] == 0 ? 256 : static_cast<std::uint16_t>(raw[0]);
      if (!loopStack.empty()) {
        ++loopStack.back().count;
        if (loopStack.back().count < count) {
          cur = loopStack.back().begin;
          continue;
        }
        loopStack.pop_back();
      }
    } else if (op == 0xCA) {
      if (!loopStack.empty()) {
        cur = loopStack.back().begin;
        continue;
      }
      out.ended = true;
      out.endTick = tick;
      break;
    }
    cur = after;
  }
  return out;
}

// ---- Pass 2: emission walk ------------------------------------------------------------------------

struct TrackResult {
  Track track;
  bool stopped = false;   // an opcode with no established meaning ended the walk
  bool truncated = false;
  bool repeated = false;   // the track loops in the source sequence
  double seconds = 0.0;    // how much of the song this track covers
};

struct TrackWalkPlan {
  bool isLooping = false;
  bool emitLoopMarkers = false;
  std::int32_t loopStartTick = 0;
  std::int32_t targetEndTick = 0;
  std::vector<CondTransition> schedule;
  const GlobalTempoMap* tempoMap = nullptr;
  std::size_t maxEvents = kMaxEventsPerTrack;
};

TrackResult walkTrack(Context& ctx, std::uint32_t start, std::size_t trackIndex,
                      const TrackWalkPlan& plan) {
  TrackResult out;
  Track& track = out.track;
  track.offset = start;
  out.repeated = plan.isLooping;
  PeImportStats& stats = *ctx.stats;

  const std::size_t length = ctx.seq.size();
  std::uint32_t cur = start;
  std::int32_t tick = 0;
  int octave = 0;
  bool sawOctave = false;
  bool slur = false;
  bool slurTouched = false;
  bool legato = false;
  bool legatoTouched = false;
  bool drum = false;
  bool everDrum = false;
  std::optional<Event> lastDrumOnEvent;
  std::uint8_t lastDelta = 0;
  std::uint8_t oneTime = 0;
  std::uint8_t deltaOverwrite = 0;
  bool useOneTime = false;
  struct LoopFrame {
    std::uint32_t begin = 0;
    std::uint16_t count = 0;
  };
  std::vector<LoopFrame> loopStack;
  int volume = 127;
  int expression = 127;
  int pan = 64;
  int transpose = 0;
  int tuning = 0;
  bool reverbOn = false;
  bool reverbTouched = false;
  bool hasTrackTempo = false;
  std::uint16_t curTempoWord =
      plan.tempoMap != nullptr ? plan.tempoMap->wordAt(0)
                               : static_cast<std::uint16_t>(std::lround(80.0 * kV2TempoDivisor));
  std::uint8_t lastProgramOp = 0xA1;
  int lastRow = -1;
  const Instrument* instrument = nullptr;
  // Active ADSR field overrides (opcode -> {set, value}) since the last program change:
  // 0:AD(AR), 1:AE(DR), 2:AF(SL), 3:B1(SR), 4:B2(RR), 5:B7(AM), 6:BB(SM), 7:BF(RM)
  struct AdsrOverride {
    std::uint8_t opcode = 0;
    std::uint8_t value = 0;
    bool set = false;
  };
  std::array<AdsrOverride, 8> adsrOverrides{{
      {0xAD, 0, false},
      {0xAE, 0, false},
      {0xAF, 0, false},
      {0xB1, 0, false},
      {0xB2, 0, false},
      {0xB7, 0, false},
      {0xBB, 0, false},
      {0xBF, 0, false},
  }};
  auto clearAdsrOverrides = [&]() {
    for (AdsrOverride& ov : adsrOverrides) ov.set = false;
  };
  auto recordAdsrOverride = [&](std::uint8_t opcode, std::uint8_t val) {
    for (AdsrOverride& ov : adsrOverrides) {
      if (ov.opcode == opcode) {
        ov.set = true;
        ov.value = val;
        return;
      }
    }
  };

  struct DeferredEvent {
    std::int32_t tick = 0;
    Event event;
  };
  std::vector<DeferredEvent> deferred;
  auto queueDeferred = [&](std::int32_t atTick, const Event& ev) {
    if (plan.isLooping && atTick > plan.targetEndTick) return;
    deferred.push_back(DeferredEvent{atTick, ev});
  };
  auto flushDeferredUpTo = [&](std::int32_t upToTick) {
    if (deferred.empty()) return;
    std::stable_sort(deferred.begin(), deferred.end(),
                     [](const DeferredEvent& a, const DeferredEvent& b) { return a.tick < b.tick; });
    std::size_t consumed = 0;
    while (consumed < deferred.size() && deferred[consumed].tick <= upToTick) {
      if (track.events.size() < plan.maxEvents) {
        track.events.push_back(deferred[consumed].event);
      }
      ++consumed;
    }
    if (consumed > 0) {
      deferred.erase(deferred.begin(), deferred.begin() + static_cast<std::ptrdiff_t>(consumed));
    }
  };

  const std::uint32_t c8Offset =
      kSyntheticLoopOffsetBase + static_cast<std::uint32_t>(trackIndex) * 2u;
  const std::uint32_t caOffset = c8Offset + 1u;
  bool loopStartEmitted = false;
  int tookCond = 0;

  auto emitLoopStartSnapshot = [&](std::int32_t atTick) {
    track.events.push_back(makeEvent(c8Offset, 0xC8, 0, nullptr, atTick));
    track.loops = true;
    track.loopPoint = c8Offset;
    // Leave loopEnd = 0 so Player derives loopEndTick_ from timeline_.musicLastTick (exact L_end)
    // rather than adding 1 tick via std::max(e.duration, 1).
    track.loopEnd = 0;

    if (hasTrackTempo && curTempoWord > 0) {
      const std::uint16_t rescaled = rescaleTempoWord(curTempoWord);
      const std::uint8_t bytes[2] = {static_cast<std::uint8_t>(rescaled & 0xFF),
                                    static_cast<std::uint8_t>(rescaled >> 8)};
      track.events.push_back(makeEvent(c8Offset, 0xE8, 2, bytes, atTick));
    }
    if (drum && lastDrumOnEvent.has_value()) {
      Event drumEv = *lastDrumOnEvent;
      drumEv.tick = atTick;
      track.events.push_back(drumEv);
    } else if (everDrum) {
      track.events.push_back(makeEvent(c8Offset, 0xED, 0, nullptr, atTick));
    }
    if (instrument != nullptr) {
      lastRow = -1;  // force the next note inside the loop body to emit its key-split 0xA1
    } else if (lastRow >= 0) {
      const auto opByte = static_cast<std::uint8_t>(std::min(lastRow, 255));
      track.events.push_back(makeEvent(c8Offset, lastProgramOp, 1, &opByte, atTick));
    }
    for (const AdsrOverride& ov : adsrOverrides) {
      if (ov.set) track.events.push_back(makeEvent(c8Offset, ov.opcode, 1, &ov.value, atTick));
    }
    if (volume != 127) {
      const auto vByte = static_cast<std::uint8_t>(std::clamp(volume, 0, 127));
      track.events.push_back(makeEvent(c8Offset, 0xA3, 1, &vByte, atTick));
    }
    if (expression != 127) {
      const auto exByte = static_cast<std::uint8_t>(std::clamp(expression, 0, 127));
      track.events.push_back(makeEvent(c8Offset, 0xA8, 1, &exByte, atTick));
    }
    if (pan != 64) {
      const auto pByte = static_cast<std::uint8_t>(std::clamp(pan, 0, 127));
      track.events.push_back(makeEvent(c8Offset, 0xAA, 1, &pByte, atTick));
    }
    if (reverbTouched) {
      track.events.push_back(makeEvent(c8Offset, reverbOn ? 0xC2 : 0xC3, 0, nullptr, atTick));
    }
    if (transpose != 0) {
      const auto trByte = static_cast<std::uint8_t>(static_cast<std::int8_t>(transpose));
      track.events.push_back(makeEvent(c8Offset, 0xC0, 1, &trByte, atTick));
    }
    if (tuning != 0) {
      const auto tuByte = static_cast<std::uint8_t>(static_cast<std::int8_t>(tuning));
      track.events.push_back(makeEvent(c8Offset, 0xD8, 1, &tuByte, atTick));
    }
    if (slurTouched) {
      track.events.push_back(makeEvent(c8Offset, slur ? 0xCC : 0xCD, 0, nullptr, atTick));
    }
    if (legatoTouched) {
      track.events.push_back(makeEvent(c8Offset, legato ? 0xD0 : 0xD1, 0, nullptr, atTick));
    }
    loopStartEmitted = true;
  };

  auto emitKeySplitProgramIfNeeded = [&](std::uint32_t offset, std::int32_t atTick, int rawKey) {
    if (instrument == nullptr || instrument->regions.empty()) return;
    const int effectiveKey = std::clamp(rawKey + transpose, 0, 127);
    int row = -1;
    bool covered = false;
    for (const Region& region : instrument->regions) {
      if (effectiveKey >= region.low && effectiveKey <= region.high) {
        row = region.row;
        covered = true;
        break;
      }
    }
    if (!covered) ++stats.regionMisses;
    if (row >= 0 && row != lastRow) {
      const auto operand = static_cast<std::uint8_t>(std::min(row, 255));
      track.events.push_back(makeEvent(offset, 0xA1, 1, &operand, atTick));
      lastRow = row;
      ++stats.keySplitProgramChanges;
      ++stats.programChanges;
    }
  };

  for (std::size_t step = 0; step < kMaxEmitSteps; ++step) {
    if (track.events.size() >= plan.maxEvents) {
      out.truncated = true;
      break;
    }
    if (plan.isLooping && tick >= plan.targetEndTick) {
      break;
    }
    if (plan.emitLoopMarkers && !loopStartEmitted && tick >= plan.loopStartTick) {
      flushDeferredUpTo(plan.loopStartTick);
      emitLoopStartSnapshot(plan.loopStartTick);
    }
    if (cur >= length) {
      out.truncated = true;
      break;
    }

    const std::uint8_t op = ctx.seq[cur];

    // --- notes, ties and rests ---------------------------------------------------------------
    if (op <= 0x99) {
      const bool isRest = op >= 0x8F;
      const bool isTie = !isRest && op >= 0x84;
      const std::uint16_t deltaFromOp = kDeltaTable[op % 11];

      std::uint8_t delta = 0;
      if (useOneTime) {
        delta = oneTime;
        useOneTime = false;
      }
      if (deltaOverwrite != 0) delta = deltaOverwrite;
      if (delta == 0) delta = static_cast<std::uint8_t>(deltaFromOp);

      if (plan.isLooping && tick + delta > plan.targetEndTick) {
        delta = static_cast<std::uint8_t>(std::max<std::int32_t>(0, plan.targetEndTick - tick));
      }
      if (delta == 0) break;

      const auto computeDuration = [&](std::uint8_t d) -> std::uint8_t {
        if (slur || legato) return d;
        return static_cast<std::uint8_t>(std::max<int>(d - 2, 0));
      };

      const int noteKey =
          (!isRest && !isTie) ? (drum ? kDrumOctave * 12 + (op / 11) : octave * 12 + (op / 11)) : -1;

      if (plan.emitLoopMarkers && !loopStartEmitted && tick < plan.loopStartTick &&
          tick + delta > plan.loopStartTick) {
        // Split the straddling event right at loopStartTick so every looping track's 0xC8 sits at
        // the exact same tick without losing or re-attacking held notes.
        const auto delta1 = static_cast<std::uint8_t>(plan.loopStartTick - tick);
        const auto delta2 = static_cast<std::uint8_t>(delta - delta1);

        flushDeferredUpTo(tick);
        Event first;
        first.offset = cur;
        first.opcode = op;
        first.operandBytes = 0;
        first.tick = tick;
        first.deltaTime = delta1;
        if (isRest) {
          first.category = Category::Rest;
          first.mnemonic = "Rest";
          ++stats.rests;
        } else if (isTie) {
          first.category = Category::Tie;
          first.mnemonic = "Tie";
          first.duration = delta1;
          ++stats.ties;
        } else {
          first.category = Category::Note;
          first.mnemonic = "Note";
          first.duration = delta1;
          first.key = noteKey;
          if (!sawOctave) ++track.notesBeforeOctave;
          ++stats.notes;
          emitKeySplitProgramIfNeeded(cur, tick, noteKey);
        }
        track.events.push_back(first);

        tick = plan.loopStartTick;
        flushDeferredUpTo(tick);
        emitLoopStartSnapshot(tick);

        Event second;
        second.offset = cur;
        second.opcode = isRest ? op : static_cast<std::uint8_t>(0x84 + (op % 11));
        second.operandBytes = 0;
        second.tick = tick;
        second.deltaTime = delta2;
        if (isRest) {
          second.category = Category::Rest;
          second.mnemonic = "Rest";
          ++stats.rests;
        } else {
          second.category = Category::Tie;
          second.mnemonic = "Tie";
          second.duration = computeDuration(delta2);
          ++stats.ties;
        }
        track.events.push_back(second);
        tick += delta2;
        ++cur;
        continue;
      }

      flushDeferredUpTo(tick);
      Event e;
      e.offset = cur;
      e.opcode = op;
      e.operandBytes = 0;
      e.tick = tick;
      e.deltaTime = delta;
      if (isRest) {
        e.category = Category::Rest;
        e.mnemonic = "Rest";
        ++stats.rests;
      } else if (isTie) {
        e.category = Category::Tie;
        e.mnemonic = "Tie";
        e.duration = computeDuration(delta);
        ++stats.ties;
      } else {
        e.category = Category::Note;
        e.mnemonic = "Note";
        e.duration = computeDuration(delta);
        e.key = noteKey;
        if (!sawOctave) ++track.notesBeforeOctave;
        ++stats.notes;
        emitKeySplitProgramIfNeeded(cur, tick, noteKey);
      }

      tick += delta;
      track.events.push_back(e);
      ++cur;
      continue;
    }

    if (op <= 0x9F) {
      out.stopped = true;
      ++stats.unknownOpcodes;
      break;
    }

    // --- 0xFC: the sub-opcode escape -------------------------------------------------------
    if (op == 0xFC) {
      if (cur + 1 >= length) {
        out.truncated = true;
        break;
      }
      const std::uint8_t sub = ctx.seq[cur + 1];
      const SubOp info = subOperands(sub);
      if (!info.known) {
        out.stopped = true;
        ++stats.unknownOpcodes;
        break;
      }
      const std::uint32_t operandsAt = cur + 2;
      if (static_cast<std::size_t>(operandsAt) + info.operands > length) {
        out.truncated = true;
        break;
      }
      const std::uint8_t* raw = ctx.seq.data() + operandsAt;
      const std::uint32_t after = operandsAt + info.operands;

      flushDeferredUpTo(tick);

      switch (sub) {
        case 0x00: {  // Tempo -> the model's 0xE8, rescaled by the two divisors
          const std::uint16_t word = le16(raw);
          if (word > 0) {
            curTempoWord = word;
            hasTrackTempo = true;
            const std::uint16_t rescaled = rescaleTempoWord(word);
            const std::uint8_t bytes[2] = {static_cast<std::uint8_t>(rescaled & 0xFF),
                                          static_cast<std::uint8_t>(rescaled >> 8)};
            track.events.push_back(makeEvent(cur, 0xE8, 2, bytes, tick));
          }
          ++stats.tempoEvents;
          break;
        }
        case 0x01: {  // TempoFade -> stepped 0xE8 events queued monotonically
          const std::uint16_t span = raw[0] == 0 ? 256 : raw[0];
          const std::uint16_t targetWord = le16(raw + 1);
          if (targetWord > 0) {
            hasTrackTempo = true;
            const int steps = std::clamp<int>(span, 1, 32);
            const int startWord = static_cast<int>(curTempoWord);
            const int deltaWord = static_cast<int>(targetWord) - startWord;
            for (int s = 1; s <= steps; ++s) {
              const auto w = static_cast<std::uint16_t>(
                  std::clamp(startWord + (deltaWord * s) / steps, 1, 65535));
              const std::int32_t at = tick + static_cast<std::int32_t>(span) * s / steps;
              const std::uint16_t rescaled = rescaleTempoWord(w);
              const std::uint8_t bytes[2] = {static_cast<std::uint8_t>(rescaled & 0xFF),
                                            static_cast<std::uint8_t>(rescaled >> 8)};
              queueDeferred(at, makeEvent(cur, 0xE8, 2, bytes, at));
            }
            curTempoWord = targetWord;
          }
          ++stats.tempoEvents;
          break;
        }
        case 0x02:  // ReverbDepth -> 0xEA
          track.events.push_back(makeEvent(cur, 0xEA, 2, raw, tick));
          break;
        case 0x03:  // ReverbDepthFade -> 0xEB
          track.events.push_back(makeEvent(cur, 0xEB, 3, raw, tick));
          break;
        case 0x04: {  // DrumOn: the kit's address is measured from the byte AFTER the two operand
          // bytes, while the model's 0xEC measures from the byte after the opcode's own two, so the
          // relative offset grows by one.
          const auto relative = static_cast<std::int16_t>(le16(raw));
          const std::int32_t adjusted = static_cast<std::int32_t>(relative) + 1;
          const std::uint8_t bytes[2] = {static_cast<std::uint8_t>(adjusted & 0xFF),
                                        static_cast<std::uint8_t>((adjusted >> 8) & 0xFF)};
          const auto target = static_cast<std::uint32_t>(static_cast<std::int64_t>(after) + relative);
          if (!ctx.kits.contains(target)) {
            ctx.kits.emplace(target, readDrumKit(ctx, target));
            ++stats.drumKits;
          }
          Event drumEv = makeEvent(cur, 0xEC, 2, bytes, tick);
          track.events.push_back(drumEv);
          lastDrumOnEvent = drumEv;
          drum = true;
          everDrum = true;
          ++stats.drumOnEvents;
          break;
        }
        case 0x05:  // DrumOff
          track.events.push_back(makeEvent(cur, 0xED, 0, raw, tick));
          drum = false;
          everDrum = true;
          break;
        case 0x06: {  // UnconditionalJump -> followed directly in Pass 2
          const auto relative = static_cast<std::int16_t>(le16(raw));
          const auto tgt = static_cast<std::int64_t>(after) + relative;
          if (tgt < 0 || tgt >= static_cast<std::int64_t>(length)) {
            out.truncated = true;
            track.endTick = tick;
            return out;
          }
          cur = static_cast<std::uint32_t>(tgt);
          continue;
        }
        case 0x07: {  // CpuConditionalJump -> taken along the song-wide phase schedule
          const auto relative = static_cast<std::int16_t>(le16(raw + 1));
          const auto tgt = static_cast<std::int64_t>(after) + relative;
          const int cond = static_cast<int>(raw[0]);
          if (tgt >= 0 && tgt < static_cast<std::int64_t>(length) &&
              currentScheduleCond(plan.schedule, tick) >= cond && cond > tookCond) {
            loopStack.clear();
            tookCond = cond;
            cur = static_cast<std::uint32_t>(tgt);
            continue;
          }
          ++stats.conditionalJumps;
          break;
        }
        case 0x08:
        case 0x09:  // LoopBranch / LoopBreak
          break;
        case 0x0A: {  // ProgramChangeNoAttack -> 0xF2
          const auto art = static_cast<int>(raw[0]);
          const auto row = ctx.artRow.find(art);
          int resolved = -1;
          if (row == ctx.artRow.end()) {
            ++stats.unresolvedArts;
            resolved = ensureSilentRow(ctx);
          } else {
            resolved = row->second;
            ++stats.programChanges;
          }
          instrument = nullptr;
          clearAdsrOverrides();
          if (resolved >= 0) {
            const auto operand = static_cast<std::uint8_t>(std::min(resolved, 255));
            track.events.push_back(makeEvent(cur, 0xF2, 1, &operand, tick));
            lastProgramOp = 0xF2;
            lastRow = resolved;
          }
          break;
        }
        case 0x12: {  // VolumeFade -> stepped 0xA3 events queued monotonically
          const std::uint16_t span = raw[0] == 0 ? 256 : raw[0];
          const int target = raw[1] & 0x7F;
          const int steps = std::clamp<int>(span, 1, 64);
          for (int s = 1; s <= steps; ++s) {
            const int value = volume + (target - volume) * s / steps;
            const std::int32_t at = tick + static_cast<std::int32_t>(span) * s / steps;
            const auto operand = static_cast<std::uint8_t>(std::clamp(value, 0, 127));
            queueDeferred(at, makeEvent(cur, 0xA3, 1, &operand, at));
          }
          volume = target;
          ++stats.volumeFades;
          break;
        }
        case 0x14: {  // ProgramChange (key-split instrument): the regions are named per note
          const auto relative = static_cast<std::int16_t>(le16(raw));
          const auto target = static_cast<std::uint32_t>(static_cast<std::int64_t>(after) + relative);
          auto found = ctx.instruments.find(target);
          if (found == ctx.instruments.end()) {
            Instrument parsed = readInstrument(ctx, target);
            appendRegionRows(ctx, parsed);
            found = ctx.instruments.emplace(target, std::move(parsed)).first;
            ++stats.keySplitInstruments;
          }
          instrument = &found->second;
          clearAdsrOverrides();
          break;
        }
        case 0x15:  // TimeSignature -> 0xFD
          track.events.push_back(makeEvent(cur, 0xFD, 2, raw, tick));
          break;
        case 0x16:  // Measure -> 0xFE
          track.events.push_back(makeEvent(cur, 0xFE, 2, raw, tick));
          break;
        default:
          break;
      }
      cur = after;
      continue;
    }

    // --- 0xE0: an unknown one-byte command the reference walks past --------------------------
    if (op == 0xE0) {
      flushDeferredUpTo(tick);
      Event e;
      e.offset = cur;
      e.opcode = 0xE0;
      e.operandBytes = 0;
      e.category = Category::Unknown;
      e.mnemonic = "E0";
      e.tick = tick;
      track.events.push_back(e);
      ++cur;
      continue;
    }

    // --- 0xA0..0xDF: VERSION_1_0's own table, width for width -------------------------------
    std::uint8_t operands = 0;
    if (!baseOperands(op, operands)) {
      out.stopped = true;
      ++stats.unknownOpcodes;
      break;
    }
    const std::uint32_t operandsAt = cur + 1;
    if (static_cast<std::size_t>(operandsAt) + operands > length) {
      out.truncated = true;
      break;
    }
    const std::uint8_t* raw = ctx.seq.data() + operandsAt;
    const std::uint32_t after = operandsAt + operands;

    flushDeferredUpTo(tick);

    if (op == 0xA1) {  // ProgramChange: the operand is an ARTICULATION id, not a bank slot
      const auto art = static_cast<int>(raw[0]);
      const auto row = ctx.artRow.find(art);
      int resolved = -1;
      if (row == ctx.artRow.end()) {
        ++stats.unresolvedArts;
        resolved = ensureSilentRow(ctx);
      } else {
        resolved = row->second;
        ++stats.programChanges;
      }
      instrument = nullptr;
      clearAdsrOverrides();
      if (resolved >= 0) {
        const auto operand = static_cast<std::uint8_t>(std::min(resolved, 255));
        track.events.push_back(makeEvent(cur, 0xA1, 1, &operand, tick));
        lastProgramOp = 0xA1;
        lastRow = resolved;
      }
      cur = after;
      continue;
    }

    if (op == 0xC8) {
      if (loopStack.size() < 4) loopStack.push_back(LoopFrame{after, 0});
      cur = after;
      continue;
    }
    if (op == 0xC9) {
      const std::uint16_t count = raw[0] == 0 ? 256 : static_cast<std::uint16_t>(raw[0]);
      if (!loopStack.empty()) {
        ++loopStack.back().count;
        if (loopStack.back().count < count) {
          cur = loopStack.back().begin;
          continue;
        }
        loopStack.pop_back();
      }
      cur = after;
      continue;
    }
    if (op == 0xCA) {
      if (!loopStack.empty()) {
        cur = loopStack.back().begin;
        continue;
      }
      break;
    }

    Event e = makeEvent(cur, op, operands, raw, tick);
    cur = after;

    switch (op) {
      case 0xA5: octave = e.operand & 0x0F; sawOctave = true; break;
      case 0xA6: octave = (octave + 1) & 0x0F; sawOctave = true; break;
      case 0xA7: octave = (octave - 1) & 0x0F; sawOctave = true; break;
      case 0xA2:
        oneTime = static_cast<std::uint8_t>(e.operand);
        lastDelta = oneTime;
        useOneTime = true;
        break;
      case 0xA3: volume = e.operand & 0x7F; break;
      case 0xA8: expression = e.operand & 0x7F; break;
      case 0xAA: pan = e.operand & 0x7F; break;
      case 0xAD:
      case 0xAE:
      case 0xAF:
      case 0xB1:
      case 0xB2:
      case 0xB7:
      case 0xBB:
      case 0xBF:
        recordAdsrOverride(op, static_cast<std::uint8_t>(e.operand));
        break;
      case 0xC0: transpose = e.signedOperand; break;
      case 0xC2: reverbOn = true; reverbTouched = true; break;
      case 0xC3: reverbOn = false; reverbTouched = true; break;
      case 0xD8: tuning = e.signedOperand; break;
      case 0xDC:
        deltaOverwrite = static_cast<std::uint8_t>(
            std::clamp(static_cast<int>(lastDelta) + e.signedOperand, 1, 255));
        break;
      case 0xCC: slur = true; slurTouched = true; break;
      case 0xCD: slur = false; slurTouched = true; break;
      case 0xD0: legato = true; legatoTouched = true; break;
      case 0xD1: legato = false; legatoTouched = true; break;
      default:
        break;
    }

    const bool isEnd = (op == 0xA0);
    track.events.push_back(e);
    if (isEnd) {
      track.reachedEnd = true;
      break;
    }
  }

  flushDeferredUpTo(plan.isLooping ? plan.targetEndTick : std::numeric_limits<std::int32_t>::max());
  if (plan.emitLoopMarkers) {
    if (!loopStartEmitted) emitLoopStartSnapshot(plan.loopStartTick);
    track.events.push_back(makeEvent(caOffset, 0xCA, 0, nullptr, tick));
  }

  track.endTick = tick;
  out.seconds = plan.tempoMap != nullptr ? plan.tempoMap->secondsAt(tick) : 0.0;
  return out;
}

}  // namespace

void PeImportStats::note(std::string text) { diagnostics.push_back(std::move(text)); }

bool looksLikePeImage(std::span<const std::uint8_t> image) noexcept {
  if (image.size() < kSequenceHeader + kCollectionHeader) return false;
  bool sequence = false;
  bool collection = false;
  for (std::size_t i = 0; i + kCollectionHeader <= image.size(); ++i) {
    if (!isAkao(image.data() + i)) continue;
    if (le16(image.data() + i + 6) != 0) {
      if (!sequence) sequence = readSequence(image, static_cast<std::uint32_t>(i), nullptr);
    } else if (!collection) {
      collection = readCollection(image, static_cast<std::uint32_t>(i), nullptr);
    }
    if (sequence && collection) return true;
  }
  return false;
}

Result<PeImport> importPe(std::span<const std::uint8_t> image, std::uint32_t imageVma,
                          const PeImportOptions& options) {
  if (image.size() < kSequenceHeader) {
    return fail<PeImport>(Code::NoSequence, "the image is too small to hold a VERSION_2 header");
  }

  SeqInfo info;
  Collection collection;
  bool haveSequence = false;
  bool haveCollection = false;
  for (std::size_t i = 0; i + kCollectionHeader <= image.size(); ++i) {
    if (!isAkao(image.data() + i)) continue;
    const auto at = static_cast<std::uint32_t>(i);
    if (le16(image.data() + i + 6) != 0) {
      if (!haveSequence && readSequence(image, at, &info)) haveSequence = true;
    } else if (!haveCollection && readCollection(image, at, &collection)) {
      haveCollection = true;
    }
    if (haveSequence && haveCollection) break;
  }
  if (!haveSequence) {
    return fail<PeImport>(Code::NoSequence,
                          "no AKAO VERSION_2 sequence header (0x20-byte header, track mask at 0x10, "
                          "pointer table at 0x20) in the image");
  }
  if (!haveCollection) {
    return fail<PeImport>(Code::NoSequence,
                          "the image carries a VERSION_2 sequence but no VERSION_2 sample collection");
  }

  PeImport out;
  PeImportStats& stats = out.stats;
  stats.sourceTracks = info.tracks;
  stats.reverbType = info.reverb;
  stats.arts = static_cast<int>(collection.arts.size());

  // ---- the bank: one row per ARTICULATION ID, so a drum record's own art number indexes it ----
  play::AkaoBank& bank = out.bank;
  const std::size_t rowCount = static_cast<std::size_t>(collection.endArt);
  bank.articulations.assign(rowCount, play::AkaoArticulation{});
  bank.articulationNames.assign(rowCount, std::string());
  std::map<int, int> artRow;
  std::set<std::uint32_t> sampleStarts;
  for (const Art& art : collection.arts) {
    if (!art.valid) {
      ++stats.unresolvedArts;
      continue;
    }
    play::AkaoArticulation row;
    row.spuStart = art.start;
    row.spuLoop = art.loop;
    row.adsrFields = art.fields;
    row.adsr = play::adsrFromFields(art.fields.data());
    foldPitch(art.pitchC, row.unityKey, row.fineTuneCents);
    row.storedRateHz = 44100;
    const auto index = static_cast<std::size_t>(art.id);
    if (index >= bank.articulations.size()) continue;
    bank.articulations[index] = row;
    bank.articulationNames[index] = "PE art " + std::to_string(art.id);
    artRow.emplace(art.id, art.id);
    sampleStarts.insert(art.start);
  }
  stats.sampleStarts = static_cast<int>(sampleStarts.size());
  bank.samples.assign(image.begin() + static_cast<std::ptrdiff_t>(collection.sectionAt),
                      image.begin() + static_cast<std::ptrdiff_t>(collection.sectionAt) +
                          static_cast<std::ptrdiff_t>(collection.sectionSize));
  bank.spuDest = collection.spuDest;
  bank.sampleSize = collection.sectionSize;
  bank.sampleOffsetInImage = collection.sectionAt;
  bank.articulationTableOffsetInImage = collection.artsAt;
  bank.programMap.assign(std::max<std::size_t>(256, bank.articulations.size()), -1);
  for (std::size_t row = 0; row < bank.articulations.size(); ++row) {
    if (artRow.contains(static_cast<int>(row))) bank.programMap[row] = static_cast<std::int32_t>(row);
  }
  bank.programMapIsPerSong = true;
  bank.sourceDriverId = "pe";

  // ---- the sequence --------------------------------------------------------------------------
  Sequence& sequence = out.sequence;
  sequence.offset = info.at;
  sequence.vma = imageVma + info.at;
  sequence.id = info.id;
  sequence.size = info.size;
  sequence.reverbType = info.reverb;
  sequence.trackBits = info.trackBits;
  sequence.length = info.length;
  sequence.ppqn = kPpqn;
  sequence.driver = SourceDriver::Akao;
  // VERSION_2's kit records are six bytes; the model's own kit decode and the Player's read this.
  sequence.drumKitRecordBytes = static_cast<std::uint8_t>(kDrumRecordBytes);
  if (info.at + 0x10 <= image.size()) {
    for (std::size_t k = 0; k < 6; ++k) sequence.timestamp[k] = image[info.at + 0x0A + k];
  }

  Context ctx;
  ctx.image = image;
  ctx.seq = image.subspan(info.at, info.length);
  ctx.seqAt = info.at;
  ctx.collection = &collection;
  ctx.bank = &bank;
  ctx.stats = &stats;
  ctx.artRow = artRow;

  const int trackLimit = std::max(1, std::min(options.maxModelTracks, kMaxModelTracks));
  const int trackCount = std::min(info.tracks, trackLimit);

  // Pass 1: discover multi-track `0xFC 0x07` phase transitions (e.g. `209 UB.psf`) and analyze
  // every track cleanly up through the final phase.
  std::vector<std::uint32_t> trackStarts;
  trackStarts.reserve(static_cast<std::size_t>(trackCount));
  for (int t = 0; t < trackCount; ++t) {
    trackStarts.push_back(info.trackStarts[static_cast<std::size_t>(t)]);
  }
  const ConditionDiscovery conds = discoverMultiTrackConditions(ctx, trackStarts);
  std::vector<CondTransition> schedule;
  for (std::size_t idx = 0; idx < conds.multiTrackConds.size(); ++idx) {
    const int nextCond = conds.multiTrackConds[idx];
    std::int32_t phaseLoopStart = 0;
    std::int32_t phaseEnd = 0;
    bool haveLoop = false;
    for (int t = 0; t < trackCount; ++t) {
      const TrackAnalysis a =
          analyzeTrack(ctx, trackStarts[static_cast<std::size_t>(t)], schedule,
                       conds.trackConds[static_cast<std::size_t>(t)]);
      if (a.loops && a.loopEndTick > phaseEnd) {
        phaseLoopStart = std::max(phaseLoopStart, a.loopStartTick);
        phaseEnd = a.loopEndTick;
        haveLoop = true;
      }
    }
    if (!haveLoop) break;
    if (phaseLoopStart < phaseEnd) {
      sequence.markers.push_back(SequenceMarker{
          phaseLoopStart,
          "Loop (Phase " + std::to_string(idx + 1) + ")",
          "0xFC 0x06 loop " + std::to_string(phaseLoopStart) + ".." + std::to_string(phaseEnd)});
    }
    sequence.markers.push_back(SequenceMarker{
        phaseEnd,
        "0xFC 0x07 Phase " + std::to_string(nextCond),
        "phase transition at tick " + std::to_string(phaseEnd)});
    schedule.push_back(CondTransition{nextCond, phaseEnd});
  }

  std::vector<TrackAnalysis> analyses;
  analyses.reserve(static_cast<std::size_t>(trackCount));
  for (int t = 0; t < trackCount; ++t) {
    analyses.push_back(analyzeTrack(ctx, trackStarts[static_cast<std::size_t>(t)], schedule,
                                    conds.trackConds[static_cast<std::size_t>(t)]));
  }

  std::vector<TempoPoint> allTempoPoints;
  bool anyAudioLoop = false;
  bool anyLoop = false;
  for (const TrackAnalysis& a : analyses) {
    allTempoPoints.insert(allTempoPoints.end(), a.tempoPoints.begin(), a.tempoPoints.end());
    if (a.loops) {
      anyLoop = true;
      if (a.hasValidAudio) anyAudioLoop = true;
    }
  }
  GlobalTempoMap tempoMap;
  tempoMap.build(std::move(allTempoPoints));

  std::int32_t songLoopStart = 0;
  std::int64_t songPeriod = 0;
  std::int32_t maxPeriod = 0;
  for (const TrackAnalysis& a : analyses) {
    if (!a.loops) continue;
    if (anyAudioLoop && !a.hasValidAudio) continue;
    songLoopStart = std::max(songLoopStart, a.loopStartTick);
    maxPeriod = std::max(maxPeriod, a.period);
    if (a.period > 0) {
      if (songPeriod == 0) {
        songPeriod = a.period;
      } else if (songPeriod <= kMaxCommensurateLoopPeriod) {
        const std::int64_t g = std::gcd(songPeriod, static_cast<std::int64_t>(a.period));
        songPeriod = (songPeriod / g) * static_cast<std::int64_t>(a.period);
      }
    }
  }

  const bool commensurateLoop =
      anyLoop && songPeriod > 0 && songPeriod <= kMaxCommensurateLoopPeriod;
  std::int32_t sharedTargetTicks = 0;
  if (anyLoop) {
    if (commensurateLoop) {
      sharedTargetTicks = songLoopStart + static_cast<std::int32_t>(songPeriod);
    } else {
      const double windowSec = options.maxSeconds > 0.0 ? options.maxSeconds : kDefaultDriftingSeconds;
      const std::int32_t fromSec = tempoMap.ticksForSeconds(windowSec);
      sharedTargetTicks = std::max(songLoopStart + maxPeriod, fromSec);
    }
    sequence.markers.push_back(SequenceMarker{
        songLoopStart,
        "0xFC 0x06 Loop",
        "loop " + std::to_string(songLoopStart) + ".." + std::to_string(sharedTargetTicks)});
  }

  // Pass 2: emit every track cleanly into the model using the shared loop or lockstep unroll.
  std::int32_t maxEndTick = 0;
  for (int t = 0; t < trackCount; ++t) {
    const TrackAnalysis& a = analyses[static_cast<std::size_t>(t)];
    TrackWalkPlan plan;
    plan.isLooping = a.loops;
    plan.emitLoopMarkers = a.loops && commensurateLoop;
    plan.loopStartTick = songLoopStart;
    plan.targetEndTick = sharedTargetTicks;
    plan.schedule = schedule;
    plan.tempoMap = &tempoMap;

    TrackResult walked = walkTrack(ctx, info.trackStarts[static_cast<std::size_t>(t)],
                                   static_cast<std::size_t>(t), plan);
    if (walked.stopped) {
      stats.note("track " + std::to_string(t + 1) +
                 " stopped at a byte with no established VERSION_2 meaning; the rest of that "
                 "track is not decoded");
    }
    if (walked.truncated) {
      ++stats.truncatedTracks;
      stats.note("track " + std::to_string(t + 1) + " ran past the end of the sequence");
    }
    if (walked.repeated) ++stats.loopingTracks;
    maxEndTick = std::max(maxEndTick, walked.track.endTick);
    for (const Event& e : walked.track.events) {
      if (e.category == Category::Note) ++sequence.noteCount;
    }
    sequence.tracks.push_back(std::move(walked.track));
    ++stats.keptTracks;
  }
  stats.sequenceSeconds = tempoMap.secondsAt(maxEndTick);
  if (info.tracks > trackLimit) {
    stats.note(std::to_string(info.tracks - trackLimit) +
               " track(s) beyond the model's ceiling were not imported");
  }

  // The kits the sequence named, decoded into the model with VERSION_2's six-byte records.
  sequence.decodeDrumKits(image);

  stats.bankRows = static_cast<int>(bank.articulations.size());
  stats.note("Parasite Eve (AKAO VERSION_2): " + std::to_string(stats.keptTracks) + " track(s), " +
             std::to_string(stats.notes) + " note(s), " + std::to_string(stats.arts) +
             " articulation(s) in one collection at SPU 0x" +
             std::to_string(collection.spuDest) + ", " + std::to_string(stats.keySplitInstruments) +
             " key-split instrument(s), " + std::to_string(stats.drumKits) + " drum kit(s)");
  if (stats.unresolvedArts > 0) {
    stats.note(std::to_string(stats.unresolvedArts) +
               " program change(s)/region(s) named an articulation the collection does not carry and "
               "were skipped");
  }
  if (stats.volumeFades > 0) {
    stats.note(std::to_string(stats.volumeFades) +
               " volume fade(s) expanded into 0xA3 steps (the model has no volume-fade opcode)");
  }
  sequence.diagnostics = stats.diagnostics;
  return Result<PeImport>{std::move(out), Error{}};
}

}  // namespace akseq::codec::akao
