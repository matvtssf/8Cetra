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
#include <map>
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
constexpr std::array<std::uint16_t, 11> kDeltaTable{192, 96, 48, 24, 12, 6, 3, 32, 16, 8, 4};

// The model's own tempo law is `BPM = period / 214.998204` (FF7's 0x43D1 timer). VERSION_2 uses the
// 0x44E8 timer, which is the FF8/FF9 divisor 218.453333 — measured, not assumed: the two differ by
// 1.6%, so an unrescaled word plays every PE song 1.6% fast.
constexpr double kModelTempoDivisor = 214.998204;
constexpr double kV2TempoDivisor = 218.453333;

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
};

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
      region.row = -1;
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
    ctx.bank->programMap.resize(ctx.bank->articulations.size(), -1);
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
    record.used = !(p[0] == 0 && p[1] == 0 && p[2] == 0 && p[3] == 0 && p[4] == 0 && p[5] == 0);
  }
  return kit;
}

// ---- the walk -------------------------------------------------------------------------------------

struct TrackResult {
  Track track;
  bool stopped = false;   // an opcode with no established meaning ended the walk
  bool truncated = false;
  bool budgetHit = false;  // the song's own playback window was reached
  bool passCapHit = false; // a back-edge ran out of passes
  bool repeated = false;   // the track re-executed an instruction, i.e. its body loops
  double seconds = 0.0;    // how much of the song this track's unrolled events cover
};

// HOW MUCH OF THE SONG TO UNROLL. Parasite Eve writes each track as a short setup followed by a body
// that jumps back to ITSELF, and every track's body starts at a different tick — so the Player's single
// song-level loop range cannot express the song (it takes the LATEST track's body start, which for the
// earlier tracks is past their material: they fall silent on every repeat). The driver's own behaviour is
// "each track repeats its own body for as long as the song plays", which an execution-order walk
// reproduces exactly, so the importer unrolls to the container's `length` tag and leaves the model linear.
struct WalkBudget {
  double maxSeconds = 0.0;   // 0 = no window; the caller passes the PSF `length` tag
  int maxExecutions = 64;    // per instruction offset, so a back-edge always terminates
  std::size_t maxEvents = kMaxEventsPerTrack;
};

TrackResult walkTrack(Context& ctx, std::uint32_t start, std::size_t trackNumber,
                      const WalkBudget& budget) {
  TrackResult out;
  Track& track = out.track;
  track.offset = start;
  PeImportStats& stats = *ctx.stats;

  const std::size_t length = ctx.seq.size();
  std::vector<std::uint16_t> executions(length, 0);
  std::uint32_t cur = start;
  std::int32_t tick = 0;
  double seconds = 0.0;
  double bpm = 80.0;  // until the track's first tempo event states its own
  int octave = 0;
  bool sawOctave = false;
  bool slur = false;
  bool legato = false;
  bool drum = false;
  std::uint8_t lastDelta = 0;
  std::uint8_t oneTime = 0;
  std::uint8_t deltaOverwrite = 0;
  bool useOneTime = false;
  std::array<std::uint32_t, 4> loopBegin{};
  std::array<std::uint16_t, 4> loopCounter{};
  int loopLayer = 0;
  int loopDepth = 0;
  int volume = 127;        // the model's own default track volume
  int lastRow = -1;        // the bank row the track's program currently names
  const Instrument* instrument = nullptr;

  for (;;) {
    if (track.events.size() >= budget.maxEvents) {
      out.truncated = true;
      break;
    }
    if (budget.maxSeconds > 0.0 && seconds >= budget.maxSeconds) {
      out.budgetHit = true;
      break;
    }
    if (cur >= length) {
      out.truncated = true;
      break;
    }
    // A BACK-EDGE IS THE SONG'S OWN REPEAT, not a decoding error: the driver re-executes the body for as
    // long as the song plays. The pass cap is what keeps an unbounded repeat finite, and the playback
    // window above usually ends the walk first.
    if (executions[cur] >= budget.maxExecutions) {
      out.passCapHit = true;
      break;
    }
    if (executions[cur] > 0) out.repeated = true;
    ++executions[cur];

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

      std::uint8_t duration = delta;
      if (!slur && !legato) duration = static_cast<std::uint8_t>(std::max<int>(duration - 2, 0));
      lastDelta = delta;

      Event e;
      e.offset = cur;
      e.opcode = op;
      e.operandBytes = 0;
      e.tick = tick;
      e.deltaTime = delta;

      if (isRest) {
        e.category = Category::Rest;
        e.mnemonic = "Rest";
      } else if (isTie) {
        e.category = Category::Tie;
        e.mnemonic = "Tie";
        e.duration = duration;
      } else {
        e.category = Category::Note;
        e.mnemonic = "Note";
        e.duration = duration;
        // VERSION_2 ignores the octave register on a drum track: the twelve relative keys map onto the
        // kit's twelve records, so the key is 24 + relative whatever 0xA5/0xA6/0xA7 last said.
        e.key = drum ? kDrumOctave * 12 + (op / 11) : octave * 12 + (op / 11);
        if (!sawOctave) ++track.notesBeforeOctave;
        ++stats.notes;

        // A KEY-SPLIT INSTRUMENT NAMES ITS REGION BY THE NOTE'S KEY. The model has one articulation
        // per program, so the region becomes a program change immediately before the note — which the
        // Player's cue builder turns into that note's own articulation (`Cue::art`), exactly as it does
        // for an FFX stereo pair.
        if (instrument != nullptr && !instrument->regions.empty()) {
          int row = -1;
          bool covered = false;
          for (const Region& region : instrument->regions) {
            if (e.key >= region.low && e.key <= region.high) {
              row = region.row;
              covered = true;
              break;
            }
          }
          if (!covered) ++stats.regionMisses;
          if (row >= 0 && row != lastRow) {
            const auto operand = static_cast<std::uint8_t>(std::min(row, 255));
            track.events.push_back(makeEvent(cur, 0xA1, 1, &operand, tick));
            lastRow = row;
            ++stats.keySplitProgramChanges;
            ++stats.programChanges;
          }
        }
      }

      if (isTie) ++stats.ties;
      if (isRest) ++stats.rests;
      seconds += static_cast<double>(delta) * 60.0 / (bpm * 48.0);
      tick += delta;
      track.events.push_back(e);
      ++cur;
      continue;
    }

    if (op <= 0x9F) {
      // The format leaves 0x9A..0x9F undefined; the reference stops the track there.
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

      switch (sub) {
        case 0x00: {  // Tempo -> the model's 0xE8, rescaled by the two divisors
          const std::uint16_t word = le16(raw);
          const auto rescaled = static_cast<std::uint16_t>(std::lround(
              static_cast<double>(word) * (kModelTempoDivisor / kV2TempoDivisor)));
          const std::uint8_t bytes[2] = {static_cast<std::uint8_t>(rescaled & 0xFF),
                                        static_cast<std::uint8_t>(rescaled >> 8)};
          track.events.push_back(makeEvent(cur, 0xE8, 2, bytes, tick));
          bpm = static_cast<double>(word) / kV2TempoDivisor;
          ++stats.tempoEvents;
          break;
        }
        case 0x01: {  // TempoFade -> 0xE9 (length byte + rescaled word)
          const std::uint16_t word = le16(raw + 1);
          const auto rescaled = static_cast<std::uint16_t>(std::lround(
              static_cast<double>(word) * (kModelTempoDivisor / kV2TempoDivisor)));
          const std::uint8_t bytes[3] = {raw[0], static_cast<std::uint8_t>(rescaled & 0xFF),
                                        static_cast<std::uint8_t>(rescaled >> 8)};
          track.events.push_back(makeEvent(cur, 0xE9, 3, bytes, tick));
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
          track.events.push_back(makeEvent(cur, 0xEC, 2, bytes, tick));
          drum = true;
          ++stats.drumOnEvents;
          break;
        }
        case 0x05:  // DrumOff
          track.events.push_back(makeEvent(cur, 0xED, 0, raw, tick));
          drum = false;
          break;
        case 0x06: {  // UnconditionalJump -> 0xEE, and the walk follows it
          const auto relative = static_cast<std::int16_t>(le16(raw));
          Event e = makeEvent(cur, 0xEE, 2, raw, tick);
          e.target = static_cast<std::uint32_t>(static_cast<std::int64_t>(after) + relative);
          track.events.push_back(e);
          cur = e.target;
          continue;
        }
        case 0x07: {  // CpuConditionalJump -> 0xEF; never taken on this pass
          const auto relative = static_cast<std::int16_t>(le16(raw + 1));
          Event e = makeEvent(cur, 0xEF, 3, raw, tick);
          e.target = static_cast<std::uint32_t>(static_cast<std::int64_t>(after) + relative);
          track.events.push_back(e);
          ++stats.conditionalJumps;
          break;
        }
        case 0x08:
        case 0x09: {  // LoopBranch / LoopBreak -> 0xF0 / 0xF1; the walk falls through
          const auto relative = static_cast<std::int16_t>(le16(raw + 1));
          Event e = makeEvent(cur, sub == 0x08 ? 0xF0 : 0xF1, 3, raw, tick);
          e.target = static_cast<std::uint32_t>(static_cast<std::int64_t>(after) + relative);
          track.events.push_back(e);
          break;
        }
        case 0x0A: {  // ProgramChangeNoAttack -> 0xF2
          const auto art = static_cast<int>(raw[0]);
          const auto row = ctx.artRow.find(art);
          if (row == ctx.artRow.end()) {
            ++stats.unresolvedArts;
            break;
          }
          const auto operand = static_cast<std::uint8_t>(std::min(row->second, 255));
          track.events.push_back(makeEvent(cur, 0xF2, 1, &operand, tick));
          lastRow = row->second;
          instrument = nullptr;
          ++stats.programChanges;
          break;
        }
        case 0x12: {  // VolumeFade: the model has no volume-fade opcode, so the slide becomes steps
          const std::uint16_t span = raw[0] == 0 ? 256 : raw[0];
          const int target = raw[1] & 0x7F;
          const int steps = std::clamp<int>(span, 1, 64);
          for (int s = 1; s <= steps; ++s) {
            const int value = volume + (target - volume) * s / steps;
            const std::int32_t at = tick + static_cast<std::int32_t>(span) * s / steps;
            const auto operand = static_cast<std::uint8_t>(std::clamp(value, 0, 127));
            track.events.push_back(makeEvent(cur, 0xA3, 1, &operand, at));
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

    if (op == 0xA1) {  // ProgramChange: the operand is an ARTICULATION id, not a bank slot
      const auto art = static_cast<int>(raw[0]);
      const auto row = ctx.artRow.find(art);
      if (row == ctx.artRow.end()) {
        ++stats.unresolvedArts;
        cur = after;
        continue;
      }
      const auto operand = static_cast<std::uint8_t>(std::min(row->second, 255));
      track.events.push_back(makeEvent(cur, 0xA1, 1, &operand, tick));
      lastRow = row->second;
      instrument = nullptr;
      ++stats.programChanges;
      cur = after;
      continue;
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
      case 0xDC:
        deltaOverwrite = static_cast<std::uint8_t>(
            std::clamp(static_cast<int>(lastDelta) + e.signedOperand, 1, 255));
        break;
      case 0xC8:
        ++loopDepth;
        loopLayer = (loopLayer + 1) & 3;
        loopBegin[static_cast<std::size_t>(loopLayer)] = cur;
        loopCounter[static_cast<std::size_t>(loopLayer)] = 0;
        break;
      case 0xC9: {
        // A COUNTED LOOP IS LEFT TO THE PLAYER, which expands it per pass exactly as the driver repeats
        // it; the walk itself falls through. The model therefore carries NO loop range for a Parasite Eve
        // song — the unrolled passes are the whole performance.
        const std::uint16_t count = e.operand == 0 ? 256 : static_cast<std::uint16_t>(e.operand);
        ++loopCounter[static_cast<std::size_t>(loopLayer)];
        if (loopCounter[static_cast<std::size_t>(loopLayer)] >= count) {
          if (loopDepth > 0) --loopDepth;
          loopLayer = (loopLayer - 1) & 3;
        }
        break;
      }
      case 0xCA:
        if (loopDepth == 0) {
          out.stopped = true;
          ++stats.unknownOpcodes;
          track.events.push_back(e);
          track.endTick = tick;
          return out;
        }
        ++loopCounter[static_cast<std::size_t>(loopLayer)];
        cur = loopBegin[static_cast<std::size_t>(loopLayer)];
        break;
      case 0xCC: slur = true; break;
      case 0xCD: slur = false; break;
      case 0xD0: legato = true; break;
      case 0xD1: legato = false; break;
      default:
        break;
    }

    if ((e.category == Category::Jump || e.category == Category::Loop) && e.target >= length) {
      out.truncated = true;
      track.events.push_back(e);
      track.endTick = tick;
      return out;
    }

    const bool isEnd = (op == 0xA0);
    track.events.push_back(e);
    if (isEnd) {
      track.reachedEnd = true;
      break;
    }
  }

  track.endTick = tick;
  out.seconds = seconds;
  (void)trackNumber;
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
  WalkBudget budget;
  budget.maxSeconds = options.maxSeconds;
  for (int t = 0; t < info.tracks; ++t) {
    if (t >= trackLimit) break;
    TrackResult walked = walkTrack(ctx, info.trackStarts[static_cast<std::size_t>(t)],
                                   static_cast<std::size_t>(t) + 1, budget);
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
    if (walked.passCapHit) {
      stats.note("track " + std::to_string(t + 1) +
                 " reached the pass cap before the playback window; its last repeat is cut");
    }
    stats.sequenceSeconds = std::max(stats.sequenceSeconds, walked.seconds);
    for (const Event& e : walked.track.events) {
      if (e.category == Category::Note) ++sequence.noteCount;
    }
    sequence.tracks.push_back(std::move(walked.track));
    ++stats.keptTracks;
  }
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
