// Akao Sequencer — FF9 (AKAO VERSION_3_2) INPUT DRIVER.
//
// The header states the contract; this file is the byte-level conversion. Reading order:
//   1. Image access            — one flattened PS-X EXE image, addressed by offset and by VMA.
//   2. The song layout         — sequence at 0x80100000, collection at 0x80120000 (docs/69 §2).
//   3. Collections and arts    — one collection per song, arts in an absolute 0..255 art-id space.
//   4. Program synthesis       — baked (articulation, composed envelope) programs for the player.
//   5. The walk                — an execution-order walk per track: loops expanded, forward jumps
//                                followed, alias jumps inlined, the song loop unrolled twice.
//   6. Bank and sequence output — one contiguous SPU sample image, one FF7 articulation per program.
//
// DIFFERENCES FROM THE FF8 TWIN (docs/74 §2.2), all forced by measurement:
//   * no overlay descriptor: the two structures are at fixed VMAs inside the text;
//   * the length/FE-width/delta tables are compiled in. The FF9 image's own copies at
//     0x8006F374/0x8006F3D4/0x8006F3F4 are per-document runtime state (32/8/11 distinct copies,
//     each pruned to the opcodes that song used), whereas the union of all 108 copies is exactly the
//     FF8 base image's static table for 0xA0..0xE0 plus the V3_2 additions (docs/69 §5, docs/71 §3);
//   * one collection per song, with `startArt`/`nArts` (absolute art ids 0..255);
//   * drums run to the sequence block's end minus its 4-byte pad, not to a following collection;
//   * FE 07 is `FE 07 <cond> <s16>`: consumed, and fallen through (docs/71 §5).
//
// Every step is bounded and every loss is counted in Ff9ImportStats. Nothing here guesses: a field that
// is not understood stops that track with a diagnostic rather than inventing an operand width.

#include "akseq/codec/akao/akao_ff9_import.h"

#include "akseq/codec/akao/akao_instrument_bake.h"  // the per-note instrument-effect bake (docs/79 option A)

#include "akseq/base/sha256.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <tuple>
#include <unordered_map>
#include <utility>
#include <vector>

namespace akseq::codec::akao {
namespace {

// ---------------------------------------------------------------------------------------------------
// 1. Image and the static tables
// ---------------------------------------------------------------------------------------------------

constexpr std::uint32_t kFf9BaseTextVma = 0x80010000;
constexpr std::uint32_t kFf9SequenceVma = 0x80100000;   // the boot patch's lui 0x8010
constexpr std::uint32_t kFf9CollectionVma = 0x80120000; // the boot patch's lui 0x8012

// THE TABLES ARE COMPILED IN, NOT READ FROM THE IMAGE (see the file header). `kLengthTable` is the FF8
// base image's static table at VMA 0x800516F8 (FF8PSF/ff8.psflib, read by scratch/ff9/read_ff8_tables.py)
// with the five V3_2 additions applied; `kFeWidth` is the FF8 static IE width table; `kDeltaTimeTable`
// is shared by FF7/FF8/FF9 byte for byte.
constexpr std::array<std::uint8_t, 96> kLengthTable{
    0x00, 0x02, 0x02, 0x02, 0x03, 0x02, 0x01, 0x01, 0x02, 0x03, 0x02, 0x03, 0x02, 0x02, 0x02, 0x02,
    0x03, 0x02, 0x02, 0x01, 0x04, 0x02, 0x01, 0x02, 0x04, 0x02, 0x01, 0x02, 0x03, 0x02, 0x01, 0x02,
    0x02, 0x02, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x00, 0x00, 0x00, 0x01, 0x00, 0x02, 0x02,
    0x01, 0x00, 0x02, 0x02, 0x01, 0x01, 0x01, 0x01, 0x02, 0x02, 0x02, 0x00, 0x02, 0x03, 0x03, 0x03,
    0x01, 0x02, 0x01, 0x00, 0x03, 0x03, 0x03, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
};
constexpr std::array<std::uint8_t, 32> kFeWidth{
    3, 4, 3, 4, 1, 1, 0, 0, 0, 0, 2, 5, 3, 1, 2, 3,
    2, 1, 0, 0, 2, 3, 3, 0, 0, 4, 1, 1, 2, 1, 1, 0,
};

// The FE sub-ops the scanner resolves itself: jump/loop family with their inline operands, plus the
// volume fade with an inline length. Every other sub-op's width is `1 + kFeWidth[sub]`.
constexpr int feSpecialWidth(std::uint8_t sub) noexcept {
  switch (sub) {
    case 0x06: return 4;  // FE 06 <s16>            (base = operand address)
    case 0x07: return 5;  // FE 07 <cond> <s16>     (consumed, not taken; docs/71 §5)
    case 0x08: return 5;  // FE 08 <count> <s16>    (loop branch)
    case 0x09: return 5;  // FE 09 <count> <s16>    (loop break)
    case 0x12: return 4;  // FE 12 <len> <u16>      (volume fade)
    case 0x13:
    case 0x1F: return 2;  // FE 13 / FE 1F          (end aliases)
    case 0x17: return 3;  // FE 17 <byte> <byte>    (pan offset set, unused)
    default: return 0;
  }
}

// Command widths for the opcodes whose table entry is 0 (the driver dispatches those through its own
// jump table); from the FF8 handler map, and the FF9 corpus decodes cleanly with them (docs/71 §3).
constexpr int dispatchedCommandWidth(std::uint8_t op) noexcept {
  switch (op) {
    case 0xC9: return 2;  // loop until: count byte
    case 0xCA: return 1;  // loop again
    case 0xCB: return 1;  // reset voice effects
    case 0xCC: return 1;  // slur on
    case 0xCD: return 1;  // slur off
    case 0xD1: return 1;  // legato off (no-op in this driver)
    case 0xDB: return 1;  // portamento off (no-op shape)
    default: return 1;
  }
}

constexpr int kMaxTracks = 24;       // the player's 24 voices, one static channel per track
constexpr int kMaxPrograms = 256;    // A1 operands are one byte, so note-addressed programs stop there
constexpr int kMaxEventsPerTrack = 120000;
constexpr int kMaxLibraryPrograms = 4096;  // bank capacity beyond the A1 byte, for mapping/library rows
constexpr std::int32_t kMaxTicks = 400000;
// Above 0x1400: the Player uploads its six preview waveforms at 0x1000..0x13FF before the real bank.
constexpr std::uint32_t kBankSpuBase = 0x2000;
constexpr std::size_t kMaxBankBytes = 0x70000;  // leave room for the reverb work area
// The FF9 art-id space: one 256-entry absolute table shared by the collection and the sequence's A1
// operands (docs/72 §2). A collection occupies [startArt, startArt+nArts).
constexpr std::size_t kArtSpace = 256;


std::uint16_t le16(const std::uint8_t* p) noexcept {
  return static_cast<std::uint16_t>(p[0] | (static_cast<std::uint16_t>(p[1]) << 8));
}
std::uint32_t le32(const std::uint8_t* p) noexcept {
  return static_cast<std::uint32_t>(p[0]) | (static_cast<std::uint32_t>(p[1]) << 8) |
         (static_cast<std::uint32_t>(p[2]) << 16) | (static_cast<std::uint32_t>(p[3]) << 24);
}
std::int16_t les16(const std::uint8_t* p) noexcept {
  return static_cast<std::int16_t>(le16(p));
}
std::int8_t les8(std::uint8_t b) noexcept { return static_cast<std::int8_t>(b); }

constexpr std::array<std::uint16_t, 11> kDeltaTimeTable{192, 96, 48, 24, 12, 6, 3, 32, 16, 8, 4};

// A bounded window over the flattened image. All reads return 0 outside it, and the parser checks
// `contains()` where a zero would otherwise become a plausible value.
struct Image {
  std::span<const std::uint8_t> bytes;
  std::uint32_t vma = 0;

  [[nodiscard]] bool empty() const noexcept { return bytes.empty(); }
  [[nodiscard]] bool contains(std::uint32_t addr, std::size_t n) const noexcept {
    if (addr < vma) return false;
    const std::uint64_t off = static_cast<std::uint64_t>(addr) - vma;
    return off + n <= bytes.size();
  }
  [[nodiscard]] const std::uint8_t* at(std::uint32_t addr) const noexcept {
    return contains(addr, 1) ? bytes.data() + (addr - vma) : nullptr;
  }
  [[nodiscard]] std::uint8_t u8(std::uint32_t addr) const noexcept {
    const auto* p = at(addr);
    return p != nullptr ? *p : 0;
  }
  [[nodiscard]] std::uint16_t u16(std::uint32_t addr) const noexcept {
    const auto* p = contains(addr, 2) ? bytes.data() + (addr - vma) : nullptr;
    return p != nullptr ? le16(p) : 0;
  }
  [[nodiscard]] std::uint32_t u32(std::uint32_t addr) const noexcept {
    const auto* p = contains(addr, 4) ? bytes.data() + (addr - vma) : nullptr;
    return p != nullptr ? le32(p) : 0;
  }
  [[nodiscard]] std::int8_t s8(std::uint32_t addr) const noexcept {
    return les8(u8(addr));
  }
  [[nodiscard]] std::int16_t s16(std::uint32_t addr) const noexcept {
    return static_cast<std::int16_t>(u16(addr));
  }
  [[nodiscard]] std::span<const std::uint8_t> spanAt(std::uint32_t addr, std::size_t n) const noexcept {
    if (!contains(addr, n)) return {};
    return bytes.subspan(addr - vma, n);
  }

  // IMAGE-INDEX ACCESS. The overlay, sequence and track pointers are naturally expressed as image
  // indices, while the driver's tables are addressed by VMA; mixing the two is what produced the first
  // run's "overlay did not parse" on all 86 files. These four helpers keep the distinction explicit:
  // `contains/at/u16/u32` are for VMA addresses, `...Off` for image indices.
  [[nodiscard]] bool containsOff(std::uint32_t off, std::size_t n) const noexcept {
    return static_cast<std::uint64_t>(off) + n <= bytes.size();
  }
  [[nodiscard]] const std::uint8_t* atOff(std::uint32_t off) const noexcept {
    return containsOff(off, 1) ? bytes.data() + off : nullptr;
  }
  [[nodiscard]] std::uint8_t u8Off(std::uint32_t off) const noexcept {
    const auto* p = atOff(off);
    return p != nullptr ? *p : 0;
  }
  [[nodiscard]] std::uint16_t u16Off(std::uint32_t off) const noexcept {
    return containsOff(off, 2) ? le16(bytes.data() + off) : 0;
  }
  [[nodiscard]] std::uint32_t u32Off(std::uint32_t off) const noexcept {
    return containsOff(off, 4) ? le32(bytes.data() + off) : 0;
  }
  [[nodiscard]] std::span<const std::uint8_t> spanOff(std::uint32_t off, std::size_t n) const noexcept {
    if (!containsOff(off, n)) return {};
    return bytes.subspan(off, n);
  }
};

// A song's two structures in image offsets (not VMAs), so every parser read is expressed against the
// image the PSF loader handed us rather than against the file's on-disk shape.
struct Layout {
  std::uint32_t base = 0;        // image index of VMA 0x80010000 (the text base)
  std::uint32_t seq = 0;         // image index of the sequence block (VMA 0x80100000)
  std::uint32_t seqSize = 0;     // 4 + blockSize
  std::uint32_t coll = 0;        // image index of the song collection (VMA 0x80120000)
  std::uint32_t collSize = 0;
};

// The operand-length tables. They are COMPILED IN (see the file header): the image's own copies are
// per-document runtime state and their union is exactly these bytes for 0xA0..0xE0.
struct DriverTables {
  std::array<std::uint16_t, 11> delta = kDeltaTimeTable;

  [[nodiscard]] int commandLength(std::uint8_t op) const noexcept {
    const int i = static_cast<int>(op) - 0xA0;
    if (i < 0 || i >= static_cast<int>(kLengthTable.size())) return 0;
    return kLengthTable[static_cast<std::size_t>(i)];
  }
  [[nodiscard]] static int totalWidth(std::uint8_t op) noexcept {
    const int len = static_cast<int>(op) >= 0xA0 && op <= 0xEF
                        ? kLengthTable[static_cast<std::size_t>(op - 0xA0)]
                        : 0;
    return len > 0 ? len : dispatchedCommandWidth(op);
  }
  [[nodiscard]] static int feTotal(std::uint8_t sub) noexcept {
    const int special = feSpecialWidth(sub);
    if (special != 0) return special;
    if (sub >= kFeWidth.size()) return 2;
    const int width = kFeWidth[sub];
    return width > 0 ? 1 + width : 2;
  }
};

// There is NO string marker in an FF9 image (docs/69 §8). Detection is structural: the two AKAO
// structures at their fixed VMAs plus header sanity, which the boot patch's own call sequence corroborates.
bool looksLikeFf9ImageImpl(std::span<const std::uint8_t> image, std::uint32_t imageVma) {
  if (image.empty() || imageVma == 0) return false;
  Image img{image, imageVma};
  if (!img.contains(kFf9SequenceVma, 0x40) || !img.contains(kFf9CollectionVma, 0x40)) return false;
  const auto* seqMagic = img.at(kFf9SequenceVma);
  const auto* collMagic = img.at(kFf9CollectionVma);
  if (seqMagic == nullptr || std::memcmp(seqMagic, "AKAO", 4) != 0) return false;
  if (collMagic == nullptr || std::memcmp(collMagic, "AKAO", 4) != 0) return false;

  const std::uint32_t blockSize = img.u16(kFf9SequenceVma + 0x06);
  if (blockSize < 0x100 || blockSize > 0x10000) return false;
  const std::uint32_t mask = img.u32(kFf9SequenceVma + 0x20);
  if (mask == 0) return false;
  const std::uint32_t instrRel = img.u32(kFf9SequenceVma + 0x30);
  const std::uint32_t drumRel = img.u32(kFf9SequenceVma + 0x34);
  if (instrRel == 0) return false;
  const std::uint32_t seqEnd = kFf9SequenceVma + 4 + blockSize;
  const std::uint32_t instr = kFf9SequenceVma + 0x30 + instrRel;
  if (instr < kFf9SequenceVma || instr >= seqEnd || !img.contains(instr, 0x20)) return false;
  if (drumRel != 0) {
    const std::uint32_t drum = kFf9SequenceVma + 0x34 + drumRel;
    if (drum < kFf9SequenceVma || drum >= seqEnd) return false;
  }
  const std::uint32_t nArts = img.u32(kFf9CollectionVma + 0x1C);
  const std::uint32_t startArt = img.u32(kFf9CollectionVma + 0x18);
  const std::uint32_t sampleSize = img.u32(kFf9CollectionVma + 0x14);
  if (nArts == 0 || nArts > kArtSpace || startArt >= kArtSpace || startArt + nArts > kArtSpace) {
    return false;
  }
  if (sampleSize == 0) return false;
  const std::uint64_t sampleEnd =
      static_cast<std::uint64_t>(kFf9CollectionVma) + 0x40 + 16ull * nArts + sampleSize;
  if (sampleEnd > static_cast<std::uint64_t>(imageVma) + image.size()) return false;
  return true;
}


// ---------------------------------------------------------------------------------------------------
// 2. Song layout, sequence header, instruments, drums
// ---------------------------------------------------------------------------------------------------

struct Region {
  std::uint8_t art = 0;
  std::uint8_t keyLow = 0;
  std::uint8_t keyHigh = 127;
  std::uint8_t attack = 0;
  std::uint8_t sustainRate = 0;
  std::uint8_t sustainMode = 3;
  std::uint8_t releaseRate = 0;
  std::uint8_t volume = 127;
};

struct Slot {
  bool valid = false;
  std::vector<Region> regions;
};

struct DrumRecord {
  std::uint8_t art = 0;
  std::uint8_t relUnity = 60;
  std::uint8_t attack = 0;
  std::uint8_t sustainRate = 0;
  std::uint8_t sustainMode = 3;
  std::uint8_t releaseRate = 0;
  std::uint8_t attenuation = 127;
  std::uint8_t panReverb = 0;
};

struct Collection {
  bool present = false;
  std::uint32_t imageOffset = 0;  // image index of the "AKAO" header
  std::uint32_t spuDest = 0;
  std::uint32_t sampleSize = 0;
  std::uint32_t startArt = 0;
  std::uint32_t nArts = 0;
  std::uint32_t artTableOffset = 0;    // image index
  std::uint32_t sampleDataOffset = 0;  // image index
};

struct ArtInfo {
  bool valid = false;
  int collection = -1;       // index into collections[]
  std::uint32_t sampleRel = 0;  // relative to the collection's SPU destination
  std::uint32_t loopRel = 0;
  std::int16_t pitchMultiplier = 0;
  std::uint16_t unityKey = 60;
  std::uint16_t adsr1 = 0x00FF;
  std::uint16_t adsr2 = 0x5FC7;
};

struct SongData {
  Image image;
  DriverTables tables;
  Layout layout;
  std::uint16_t id = 0;
  std::uint16_t reverbType = 0;
  std::uint32_t trackBits = 0;
  int trackCount = 0;
  std::vector<std::uint32_t> trackAddr;  // image offsets
  std::vector<Slot> slots;               // 16 slots, empty when the song has no instrument set
  bool hasInstrumentSet = false;
  std::vector<DrumRecord> drums;
  Collection collection;               // FF9 has exactly one per song (docs/72 §6)
  std::array<ArtInfo, kArtSpace> arts{};  // ABSOLUTE art ids: the collection's records live at
                                          // [startArt, startArt+nArts) (docs/72 §2)
  bool branchConditionalJumps = false;
};

int popcount32(std::uint32_t value) {
  int n = 0;
  while (value != 0) {
    n += static_cast<int>(value & 1u);
    value >>= 1;
  }
  return n;
}

// Parse the 0x40-byte sequence header and the per-track pointers.
bool parseHeader(SongData& song) {
  const Image& img = song.image;
  const std::uint32_t seq = song.layout.seq;  // image index
  if (img.spanOff(seq, 4).size() != 4) return false;
  const auto* magic = img.atOff(seq);
  if (magic == nullptr || std::memcmp(magic, "AKAO", 4) != 0) return false;

  song.id = img.u16Off(seq + 0x04);
  const std::uint16_t blockSize = img.u16Off(seq + 0x06);
  song.reverbType = img.u16Off(seq + 0x08);
  song.trackBits = img.u32Off(seq + 0x20);
  if (song.trackBits == 0) return false;
  song.trackCount = popcount32(song.trackBits);
  if (song.trackCount < 1 || song.trackCount > 32) return false;
  if (!img.containsOff(seq, static_cast<std::size_t>(blockSize) + 4)) return false;
  song.layout.seqSize = static_cast<std::uint32_t>(blockSize) + 4;
  const std::uint32_t seqLimit = seq + song.layout.seqSize;

  // The 16-slot instrument set: `instr = seq + 0x30 + value`, and a zero value means "no set" rather
  // than "slot 0 at zero", because no set at all is what the six drum-only songs have.
  const std::uint32_t instrRel = img.u32Off(seq + 0x30);
  if (instrRel != 0 && img.containsOff(seq + 0x30 + instrRel, 0x20)) {
    const std::uint32_t instr = seq + 0x30 + instrRel;
    song.hasInstrumentSet = true;
    song.slots.assign(16, Slot{});
    for (int slot = 0; slot < 16; ++slot) {
      const std::uint16_t ptr = img.u16Off(instr + static_cast<std::uint32_t>(slot) * 2);
      if (ptr == 0xFFFF) continue;
      const std::uint32_t list = instr + 0x20 + ptr;
      Slot parsed;
      for (int record = 0; record < 64; ++record) {
        const std::uint32_t at = list + static_cast<std::uint32_t>(record) * 8;
        if (!img.containsOff(at, 8)) break;
        const auto* p = img.atOff(at);
        bool zero = true;
        for (int i = 0; i < 8; ++i) zero = zero && p[i] == 0;
        if (zero) break;
        Region r;
        r.art = p[0];
        r.keyLow = p[1];
        r.keyHigh = p[2];
        r.attack = p[3];
        r.sustainRate = p[4];
        r.sustainMode = p[5];
        r.releaseRate = p[6];
        r.volume = p[7];
        parsed.regions.push_back(r);
      }
      parsed.valid = !parsed.regions.empty();
      song.slots[static_cast<std::size_t>(slot)] = std::move(parsed);
    }
  }

  // Drum set: records run from `seq + 0x34 + value` to the sequence block's end minus its 4-byte zero
  // pad (docs/72 §4). FF8's rule ran to a following collection; FF9's kit lives inside the block, so the
  // bound is the block itself. The driver indexes `drum_ptr + key*8`, so the table is exactly as long as
  // the block leaves room for.
  const std::uint32_t drumRel = img.u32Off(seq + 0x34);
  if (drumRel != 0) {
    const std::uint32_t drum = seq + 0x34 + drumRel;
    if (drum < seq || drum + 8 > seqLimit || seqLimit < drum + 4) {
      song.drums.clear();
    } else {
      const std::uint32_t bytes = seqLimit - drum - 4;
      const std::uint32_t count = std::min<std::uint32_t>(bytes / 8, 128);
      for (std::uint32_t i = 0; i < count; ++i) {
        const auto* p = img.atOff(drum + i * 8);
        if (p == nullptr) break;
        DrumRecord d;
        d.art = p[0];
        d.relUnity = p[1];
        d.attack = p[2];
        d.sustainRate = p[3];
        d.sustainMode = p[4];
        d.releaseRate = p[5];
        d.attenuation = p[6];
        d.panReverb = p[7];
        song.drums.push_back(d);
      }
    }
  }

  // Track pointers: table at +0x40, each u16 relative to its own slot, no FF7 +2 bias in 3.x.
  song.trackAddr.clear();
  const std::uint32_t table = seq + 0x40;
  for (int t = 0; t < song.trackCount; ++t) {
    const std::uint32_t slotAddr = table + static_cast<std::uint32_t>(t) * 2;
    const std::uint16_t rel = img.u16Off(slotAddr);
    const std::uint32_t target = slotAddr + rel;
    if (target < seq + 0x40 || target >= seqLimit) return false;
    song.trackAddr.push_back(target);
  }
  // Track streams are not guaranteed to be in pointer order; only the bounds are a contract.
  return true;
}

// The one collection: `collection VMA 0x80120000`, `0x40`-byte header, `0x10`-byte arts, sample data
// immediately after. Art ids are ABSOLUTE (`startArt + i`), in a 256-entry space (docs/72 §2).
bool parseCollection(SongData& song) {
  const Image& img = song.image;
  Collection c;
  if (!img.contains(kFf9CollectionVma, 0x40)) return false;
  if (std::memcmp(img.at(kFf9CollectionVma), "AKAO", 4) != 0) return false;
  c.present = true;
  c.imageOffset = song.layout.coll;
  c.spuDest = img.u32(kFf9CollectionVma + 0x10);
  c.sampleSize = img.u32(kFf9CollectionVma + 0x14);
  c.startArt = img.u32(kFf9CollectionVma + 0x18);
  c.nArts = img.u32(kFf9CollectionVma + 0x1C);
  c.artTableOffset = song.layout.coll + 0x40;
  c.sampleDataOffset = c.artTableOffset + c.nArts * 0x10;
  if (c.nArts == 0 || c.nArts > kArtSpace) return false;
  if (c.startArt >= kArtSpace || c.startArt + c.nArts > kArtSpace) return false;
  if (!img.containsOff(c.sampleDataOffset, c.sampleSize)) return false;
  song.layout.collSize = c.nArts * 0x10 + c.sampleSize;
  song.collection = c;
  for (std::uint32_t i = 0; i < c.nArts; ++i) {
    const std::uint32_t id = c.startArt + i;
    if (id >= kArtSpace) break;
    const std::uint32_t at = c.artTableOffset + i * 0x10;
    const auto* p = img.atOff(at);
    if (p == nullptr) break;
    ArtInfo a;
    a.valid = true;
    a.collection = 0;
    a.sampleRel = le32(p + 0x00);
    a.loopRel = le32(p + 0x04);
    a.pitchMultiplier = les16(p + 0x08);
    a.unityKey = le16(p + 0x0A);
    a.adsr1 = le16(p + 0x0C);
    a.adsr2 = le16(p + 0x0E);
    if (a.sampleRel >= c.sampleSize) a.valid = false;
    if (a.loopRel < a.sampleRel || a.loopRel >= c.sampleSize) a.loopRel = a.sampleRel;
    song.arts[id] = a;
  }
  return true;
}

bool parseSong(std::span<const std::uint8_t> bytes, std::uint32_t imageVma, SongData& song) {
  song.image = Image{bytes, imageVma};
  if (bytes.empty() || imageVma == 0) return false;
  if (!looksLikeFf9ImageImpl(bytes, imageVma)) return false;

  // The two structures are at fixed VMAs inside the text (docs/69 §2); a flattened miniPSF+psflib chain
  // and a self-contained PSF both present them at the same addresses.
  if (imageVma > kFf9SequenceVma) return false;
  song.layout.base = kFf9BaseTextVma - imageVma;
  song.layout.seq = kFf9SequenceVma - imageVma;
  song.layout.coll = kFf9CollectionVma - imageVma;

  if (!parseHeader(song)) return false;
  return parseCollection(song);
}

// ---------------------------------------------------------------------------------------------------
// 3. Decoding one stream event
// ---------------------------------------------------------------------------------------------------

enum class Kind : std::uint8_t { Note, Tie, Rest, Command, Fe, End, Invalid };

struct Decoded {
  Kind kind = Kind::Invalid;
  std::uint8_t opcode = 0;
  std::uint8_t sub = 0;
  std::uint8_t length = 1;  // total bytes consumed
  std::uint8_t operandBytes = 0;
  std::array<std::uint8_t, 5> payload{};
  std::int32_t delta = 0;     // note/tie/rest length in ticks
  int pitchClass = 0;
  int durationIndex = 0;
};

// The note/tie/rest byte ranges. FF8's added forms are 0xF0..0xFD; everything else is FF7's encoding
// and shares the same 11-entry delta table.
Decoded decodeEvent(const SongData& song, std::uint32_t addr) {
  Decoded e;
  const Image& img = song.image;
  if (!img.containsOff(addr, 1)) return e;
  const std::uint8_t op = img.u8Off(addr);
  e.opcode = op;

  auto pay = [&](int n) {
    e.operandBytes = static_cast<std::uint8_t>(std::min(n, 5));
    for (int i = 0; i < e.operandBytes; ++i) e.payload[static_cast<std::size_t>(i)] = img.u8Off(addr + 1 + static_cast<std::uint32_t>(i));
  };

  if (op <= 0x83) {
    e.kind = Kind::Note;
    e.length = 1;
    e.pitchClass = op / 11;
    e.durationIndex = op % 11;
    e.delta = song.tables.delta[static_cast<std::size_t>(e.durationIndex)];
    return e;
  }
  if (op <= 0x8E) {
    e.kind = Kind::Tie;
    e.length = 1;
    e.pitchClass = 0;
    e.durationIndex = (op - 0x84) % 11;
    e.delta = song.tables.delta[static_cast<std::size_t>(e.durationIndex)];
    return e;
  }
  if (op <= 0x99) {
    e.kind = Kind::Rest;
    e.length = 1;
    e.durationIndex = (op - 0x8F) % 11;
    e.delta = song.tables.delta[static_cast<std::size_t>(e.durationIndex)];
    return e;
  }
  // 0x9A..0x9F are undefined by the format and occur zero times in the corpus.
  if (op >= 0x9A && op <= 0x9F) return e;  // Kind::Invalid

  // 0xF0..0xFD: FF8's explicit-length note/tie/rest forms.
  if (op >= 0xF0 && op <= 0xFB) {
    e.kind = Kind::Note;
    e.length = 2;
    if (!img.containsOff(addr, 2)) return e;
    const std::uint8_t noteByte = static_cast<std::uint8_t>((op - 0xF0) * 11);
    e.pitchClass = noteByte / 11;
    e.durationIndex = noteByte % 11;
    const std::uint8_t rawLen = img.u8Off(addr + 1);
    e.delta = rawLen == 0 ? 256 : rawLen;
    e.payload[0] = rawLen;
    e.operandBytes = 1;
    return e;
  }
  if (op == 0xFC || op == 0xFD) {
    e.kind = op == 0xFC ? Kind::Tie : Kind::Rest;
    e.length = 2;
    if (!img.containsOff(addr, 2)) return e;
    const std::uint8_t rawLen = img.u8Off(addr + 1);
    e.delta = rawLen == 0 ? 256 : rawLen;
    e.payload[0] = rawLen;
    e.operandBytes = 1;
    return e;
  }

  // 0xFE: the global-command sub-opcode space, outside the 0xA0..0xEF command block.
  if (op == 0xFE) {
    e.kind = Kind::Fe;
    if (!img.containsOff(addr, 2)) return e;
    e.sub = img.u8Off(addr + 1);
    // The width table is `1 + payload` (FE 00's entry is 3, so the event is `FE 00 lo hi` = 4 bytes).
    // The scanner-special sub-ops (jump/loop/fade) have their own inline operand shapes; the V3_2 total
    // for them is in DriverTables::feTotal (docs/71 §4).
    const int total = DriverTables::feTotal(e.sub);
    e.length = static_cast<std::uint8_t>(std::clamp(total, 2, 8));
    if (e.length > 2) {
      e.operandBytes = static_cast<std::uint8_t>(e.length - 2);
      for (int i = 0; i < e.operandBytes && i < 5; ++i) {
        e.payload[static_cast<std::size_t>(i)] = img.u8Off(addr + 2 + static_cast<std::uint32_t>(i));
      }
    }
    return e;
  }

  // 0xA0 is the end-of-track marker (its length-table entry is 0 because the scanner never advances
  // past it); 0xA1..0xEF are commands. 0xE1..0xEF are commands only for the V3_2 entries that carry a
  // width (E1/E2/E4/E5/E6); the rest fall back to one byte, which is what the scanner's dispatch does.
  if (op == 0xA0) {
    e.kind = Kind::End;
    e.length = 1;
    return e;
  }
  if (op <= 0xEF) {
    e.kind = Kind::Command;
    const int len = DriverTables::totalWidth(op);
    e.length = static_cast<std::uint8_t>(std::max(1, len));
    if (e.length > 1) pay(e.length - 1);
    return e;
  }

  // 0xFF ends a track (the driver rewrites it to its end handler before dispatch).
  e.kind = Kind::End;
  e.length = 1;
  return e;
}



// ---------------------------------------------------------------------------------------------------
// 4. Program synthesis
// ---------------------------------------------------------------------------------------------------

// `row` is the mapping-modal instrument this program belongs to: slot 0..15, direct art 100+art, drum
// 300. It is part of the identity because the same articulation used from two instruments must be
// mappable independently when the user arranges the song onto FF7 instruments.
const ArtInfo* currentArtFor(const SongData& song, int artId) noexcept {
  if (artId < 0 || artId >= static_cast<int>(kArtSpace)) return nullptr;
  const ArtInfo& art = song.arts[static_cast<std::size_t>(artId)];
  return art.valid ? &art : nullptr;
}

struct ProgramSpec {
  int art = 0;
  std::uint16_t adsr1 = 0;
  std::uint16_t adsr2 = 0;
  int row = 0;
};

struct ProgramKey {
  int art = 0;
  std::uint16_t adsr1 = 0;
  std::uint16_t adsr2 = 0;
  int row = 0;
  bool operator==(const ProgramKey& other) const noexcept {
    return art == other.art && adsr1 == other.adsr1 && adsr2 == other.adsr2 && row == other.row;
  }
};

// The model's mode number (0/3/5/7) as ADSR2's two bits. ONE implementation: `config::sustainModeBitsFor`
// (instrument_standard.h), which sits beside the inverse the envelope bake uses, so the composition here and
// the decomposed fields the bake writes cannot drift apart.
std::uint16_t sustainModeBits(std::uint8_t mode) { return config::sustainModeBitsFor(mode); }

// The composed ADSR pair for a melodic region, exactly the driver's voice-setup arithmetic (docs/62
// §9.3). `attackFromArt` is true for the direct-articulation path, where no region exists at all.
std::pair<std::uint16_t, std::uint16_t> composeMelodicAdsr(const ArtInfo& art, const Region* region,
                                                          bool attackFromArt) {
  // DIRECT ARTICULATION: THE ENVELOPE IS THE ART RECORD, BOTH WORDS (the FF8 round's §68.10 defect 4).
  // There is no region to compose, so the driver plays the art's own ADSR1/ADSR2 unchanged. The first
  // version returned `(art.adsr2 & 0x2000) | (art.adsr2 & 0x20)` here - only the two bits the region path
  // re-applies - so every direct-art program got sustainRate 0 / sustainMode 0 / releaseRate 0: a note
  // that never decays or releases. FF9's direct-art notes (Mode::Direct) are exactly this path, and the
  // oracle audit's ADSR comparison is what caught it (docs/76 §11).
  if (region == nullptr) return {art.adsr1, art.adsr2};
  std::uint16_t a1 = 0;
  if (attackFromArt) {
    a1 = art.adsr1;
  } else {
    a1 = static_cast<std::uint16_t>((static_cast<std::uint16_t>(region->attack) << 8) |
                                   (art.adsr1 & 0x80FF));
  }
  std::uint16_t a2 = static_cast<std::uint16_t>(art.adsr2 & 0x2000);
  a2 = static_cast<std::uint16_t>(a2 | ((static_cast<std::uint16_t>(region->sustainRate) & 0x7F) << 6) |
                                  sustainModeBits(region->sustainMode) |
                                  (static_cast<std::uint16_t>(region->releaseRate) & 0x1F));
  a2 = static_cast<std::uint16_t>(a2 | (art.adsr2 & 0x20));
  return {a1, a2};
}

std::pair<std::uint16_t, std::uint16_t> composeDrumAdsr(const ArtInfo& art, const DrumRecord& record) {
  const std::uint16_t a1 = static_cast<std::uint16_t>((static_cast<std::uint16_t>(record.attack) << 8) |
                                                     (art.adsr1 & 0x80FF));
  std::uint16_t a2 = static_cast<std::uint16_t>(art.adsr2 & 0x2000);
  a2 = static_cast<std::uint16_t>(a2 | ((static_cast<std::uint16_t>(record.sustainRate) & 0x7F) << 6) |
                                  sustainModeBits(record.sustainMode) |
                                  (static_cast<std::uint16_t>(record.releaseRate) & 0x1F));
  a2 = static_cast<std::uint16_t>(a2 | (art.adsr2 & 0x20));
  return {a1, a2};
}

// 1200*log2(1 + raw/32768) or 1200*log2(u16(raw)/65536): the pitch multiplier as a cents fine tune,
// which is the only tuning field an FF7 articulation has. It is an approximation of the driver's exact
// ratio, and it is the one place this converter is not bit-exact.
int pitchMultiplierCents(std::int16_t raw) {
  if (raw == 0) return 0;
  const double mult = raw > 0 ? 1.0 + static_cast<double>(raw) / 32768.0
                              : static_cast<double>(static_cast<std::uint16_t>(raw)) / 65536.0;
  if (mult <= 0.0) return 0;
  const double cents = 1200.0 * std::log2(mult);
  const double clamped = std::clamp(cents, -1200.0, 1200.0);
  return static_cast<int>(std::lround(clamped));
}

// ---------------------------------------------------------------------------------------------------
// 5. The walk
// ---------------------------------------------------------------------------------------------------

struct ConvertedNoteInfo {
  bool drum = false;
  bool direct = false;
  bool region = false;
};

struct WalkResult {
  std::vector<Event> events;
  std::int32_t endTick = 0;
  int notes = 0;
  int ties = 0;
  int rests = 0;
  int eventsWalked = 0;
  int malformed = 0;
  int aliasJumps = 0;
  int loopPasses = 0;
  int regionMisses = 0;
  int melodicRegionNotes = 0;
  int directArtNotes = 0;
  int drumNotes = 0;
  int droppedCommandEvents = 0;
  int droppedDrumControl = 0;
  int programSwitches = 0;
  int tempoEvents = 0;
  int conditionalJumps = 0;  // FE 07 events consumed without branching (docs/71 §5)
  bool percussion = false;
  bool loopFound = false;
  std::int32_t firstLoopJumpTick = 0;
  std::int32_t firstLoopTargetTick = 0;
  std::uint32_t firstLoopTargetAddr = 0;
  // WHAT THE PER-NOTE INSTRUMENT-EFFECT BAKE WROTE on this track: an FF8/FF9 drum record's attenuation,
  // pan and reverb-on, and a melodic region's volume, which the FF7 model has no instrument-level home for
  // (docs/79 section 79.7.2 option A).
  InstrumentBakeStats baked;

  // The bank the walk fills as it goes: one program per distinct composed articulation and instrument
  // row. The cap is the A1 operand's one byte, because these programs ARE addressed by the sequence.
  std::vector<ProgramSpec> programs;
  std::map<std::tuple<int, std::uint16_t, std::uint16_t, int>, int> programIndex;

  int programFor(int row, int art, std::uint16_t a1, std::uint16_t a2) {
    const auto key = std::make_tuple(art, a1, a2, row);
    const auto it = programIndex.find(key);
    if (it != programIndex.end()) return it->second;
    if (programs.size() >= static_cast<std::size_t>(kMaxPrograms)) return -1;
    const int program = static_cast<int>(programs.size());
    programs.push_back(ProgramSpec{art, a1, a2, row});
    programIndex.emplace(key, program);
    return program;
  }

  // A program that only the MAPPING MODAL can reach (an unselected instrument's audition program).
  // It is not addressed by any sequence A1, so the one-byte operand limit does not apply; the bank and
  // its program map are sized from the vector instead. This is the capacity beyond 256 that a library
  // view needs.
  int libraryProgramFor(int row, int art, std::uint16_t a1, std::uint16_t a2) {
    const auto key = std::make_tuple(art, a1, a2, row);
    const auto it = programIndex.find(key);
    if (it != programIndex.end()) return it->second;
    if (programs.size() >= static_cast<std::size_t>(kMaxLibraryPrograms)) return -1;
    const int program = static_cast<int>(programs.size());
    programs.push_back(ProgramSpec{art, a1, a2, row});
    programIndex.emplace(key, program);
    return program;
  }
};

struct WalkOptions {
  bool emit = true;
  std::int32_t maxTick = std::numeric_limits<std::int32_t>::max();
};

struct LoopFrame {
  std::uint32_t start = 0;
  std::int32_t startTick = 0;
  std::uint32_t count = 0;
  std::uint32_t iteration = 0;
};

// Emit one event into the output track, filling the fields the player actually reads (opcode, operand,
// raw operands, tick, key, duration, category) and the display metadata (mnemonic).
Event& pushEvent(WalkResult& out, Event e) {
  e.offset = static_cast<std::uint32_t>(out.events.size());
  out.events.push_back(std::move(e));
  return out.events.back();
}

// The FF7 driver's tempo period for an FF9 `FE 00` word. The two AKAO generations use different BPM
// divisors (FF9/FF8 218.453333, FF7 214.998204 - docs/70 §4), so the word is rescaled by their ratio.
// Shared by the stream mapping and the global-tempo fallback below so the two can never disagree (413:
// raw FE 00 word 16384 -> FF7 period 16125).
std::uint16_t ff7TempoPeriodForFf9(std::uint16_t word) {
  if (word == 0) return 0;
  const double rescaled = static_cast<double>(word) * (214.998204 / 218.453333);
  return static_cast<std::uint16_t>(
      std::clamp<std::int32_t>(static_cast<std::int32_t>(std::lround(rescaled)), 1, 65535));
}

// The one place that knows how an FF8 command maps onto the FF7-shaped model. Returns true when the
// event should be emitted; `*edited` is the converted event (possibly with rescaled operands).
bool mapCommand(const SongData& song, const Decoded& d, std::int32_t tick, Event& edited, int& tuning) {
  (void)song;
  edited = Event{};
  edited.tick = tick;
  edited.opcode = d.opcode;
  edited.category = Category::Control;
  edited.mnemonic = "Command";
  edited.operandBytes = d.operandBytes;
  for (std::size_t i = 0; i < d.operandBytes && i < edited.raw.size(); ++i) edited.raw[i] = d.payload[i];
  edited.operand = d.operandBytes > 0 ? d.payload[0] : 0;

  switch (d.opcode) {
    case 0xA1:  // ProgramChange: state only — the note converter bakes the resolved program.
    case 0xA2:  // NextNoteLength: the durations are already baked into the emitted notes.
    case 0xA5:  // Octave: folded into the emitted keys.
    case 0xA6:
    case 0xA7:
    case 0xB3:  // ResetAdsr: the articulation carries the composed base, so a reset is the same base.
      return false;
    case 0xC0:
    case 0xC1:
      return false;  // handled by the caller (they edit the key state)
    case 0xD0:
    case 0xD1:  // FF8 no-ops (FF7's legato slots); do not let FF7 semantics alter the cut.
    case 0xD2:
    case 0xD3:
    case 0xD4:
    case 0xD5:
    case 0xD6:
    case 0xD7:
    case 0xDC:
    case 0xDF:
    case 0xE0:
      return false;
    case 0xD8:
      tuning = static_cast<int>(les8(d.payload[0]));
      edited.category = Category::Control;
      edited.mnemonic = "Tuning";
      edited.operand = tuning;
      edited.raw[0] = static_cast<std::uint8_t>(tuning & 0xFF);
      return true;
    case 0xD9:
      tuning = static_cast<int>(static_cast<std::uint8_t>(static_cast<int>(tuning) + les8(d.payload[0])));
      edited.opcode = 0xD8;
      edited.category = Category::Control;
      edited.mnemonic = "Tuning";
      edited.operand = tuning;
      edited.raw[0] = static_cast<std::uint8_t>(tuning & 0xFF);
      return true;
    case 0xFE:
      break;  // handled below
    default:
      break;
  }
  if (d.opcode >= 0xE1) return false;  // generic end/unsupported
  if (d.opcode >= 0xA3) {
    // Every remaining command in 0xA3..0xCF keeps FF7's meaning and operand shape (docs/61 §61.6).
    edited.mnemonic = "Control";
    return true;
  }
  return false;
}

bool mapFe(const SongData& song, const Decoded& d, std::int32_t tick, Event& edited) {
  (void)song;
  edited = Event{};
  edited.tick = tick;
  edited.operandBytes = 0;
  auto set2 = [&](std::uint8_t op, std::uint8_t b0, std::uint8_t b1) {
    edited.opcode = op;
    edited.raw[0] = b0;
    edited.raw[1] = b1;
    edited.operandBytes = 2;
    edited.operand = static_cast<std::int32_t>(b0) | (static_cast<std::int32_t>(b1) << 8);
  };
  switch (d.sub) {
    case 0x00: {  // Tempo: FF8 divisor 218.453333 -> FF7 divisor 214.998204
      const std::uint16_t ff8Tempo = static_cast<std::uint16_t>(d.payload[0] | (d.payload[1] << 8));
      const std::uint16_t period = ff7TempoPeriodForFf9(ff8Tempo);
      if (period == 0) return false;
      edited.opcode = 0xE8;
      edited.category = Category::Tempo;
      edited.mnemonic = "Tempo";
      set2(0xE8, static_cast<std::uint8_t>(period & 0xFF), static_cast<std::uint8_t>(period >> 8));
      return true;
    }
    case 0x02: {  // Reverb depth: two bytes, same SPU depth register as FF7's 0xEA
      edited.opcode = 0xEA;
      edited.category = Category::Control;
      edited.mnemonic = "ReverbDepth";
      set2(0xEA, d.payload[0], d.payload[1]);
      return true;
    }
    case 0x0A: {  // Program change without attack: the duration state is baked, the program is not
      return false;
    }
    case 0x04:  // Drum on/off: baked into the drum notes; the state is tracked by the caller.
    case 0x05:
      return false;
    case 0x15: {  // Time signature: emit FF7's TimeSignature event so the ruler/piano roll agree
      edited.opcode = 0xFD;
      edited.category = Category::Meter;
      edited.mnemonic = "TimeSignature";
      set2(0xFD, d.payload[0], d.payload[1]);
      return true;
    }
    case 0x16: {  // Measure: FF7's 0xFE carries a u16 measure number
      edited.opcode = 0xFE;
      edited.category = Category::Meter;
      edited.mnemonic = "Measure";
      set2(0xFE, d.payload[0], d.payload[1]);
      return true;
    }
    default:
      return false;  // counted by the caller
  }
}

// HOW MANY TICKS ONE SONG-LOOP PASS TAKES, measured from the loop point itself.
//
// The track's own first backward jump gives the tick it happens at, but its target is usually an address
// in ANOTHER track's stream (the song loop point is shared and earlier in the image), so that walk never
// visited it and cannot read the target's tick from its own timeline. Measuring the pass from the target
// directly - walk the same stream from the loop point until the first backward jump - gives the missing
// number: tag length = jumpTick + passTicks, because the tag is one intro plus two passes.
std::int32_t measurePassTicks(const SongData& song, std::uint32_t start) {
  std::uint32_t pc = start;
  std::int32_t tick = 0;
  std::vector<LoopFrame> loops;
  int guard = 0;
  const std::uint32_t seqEnd = song.layout.seq + song.layout.seqSize;
  while (pc >= song.layout.seq && pc < seqEnd) {
    if (++guard > kMaxEventsPerTrack || tick > kMaxTicks) return -1;
    const Decoded d = decodeEvent(song, pc);
    if (d.kind == Kind::Invalid || d.length == 0) return -1;
    const std::uint32_t next = pc + d.length;
    switch (d.kind) {
      case Kind::Note:
      case Kind::Tie:
      case Kind::Rest:
        tick += d.delta;
        break;
      case Kind::End:
        return -1;
      case Kind::Command:
        if (d.opcode == 0xC8) {
          loops.push_back(LoopFrame{pc, tick, 0, 0});
          if (loops.size() > 8) loops.pop_back();
        } else if (d.opcode == 0xC9 && !loops.empty()) {
          LoopFrame& frame = loops.back();
          if (frame.count == 0) frame.count = d.payload[0] == 0 ? 256u : d.payload[0];
          ++frame.iteration;
          if (frame.iteration < frame.count) {
            // RE-ENTER AFTER THE 0xC8, NOT AT IT (the FF8 round's §68.10 defect 3). The driver's
            // LoopStart handler pushes the stream pointer as it stands after the opcode has been
            // fetched, so the loop body starts one byte past the LoopStart. Re-entering AT the 0xC8
            // re-executed it every pass: a fresh frame and count were pushed each time, and the pass
            // length grew without bound.
            pc = frame.start + 1;
            continue;
          }
          loops.pop_back();
        } else if (d.opcode == 0xCA && !loops.empty()) {
          pc = loops.back().start + 1;
          continue;
        }
        break;
      case Kind::Fe: {
        if (d.sub == 0x06 || d.sub == 0x07) {
          const std::int16_t rel = les16(d.payload.data());
          const std::uint32_t target =
              static_cast<std::uint32_t>(static_cast<std::int64_t>(pc + 2) + rel);
          if (target < pc) return tick;  // the loop's end
          pc = target;
          continue;
        }
        if (d.sub == 0x08) {
          const std::int16_t rel = les16(d.payload.data() + 1);
          const std::uint32_t target =
              static_cast<std::uint32_t>(static_cast<std::int64_t>(pc + 3) + rel);
          loops.push_back(LoopFrame{pc, tick, d.payload[0] == 0 ? 256u : d.payload[0], 0});
          pc = target;
          continue;
        }
        if (d.sub == 0x09) {
          const std::int16_t rel = les16(d.payload.data() + 1);
          const std::uint32_t target =
              static_cast<std::uint32_t>(static_cast<std::int64_t>(pc + 3) + rel);
          if (!loops.empty()) loops.pop_back();
          pc = target;
          continue;
        }
        break;
      }
      default:
        break;
    }
    pc = next;
  }
  return -1;
}

// One execution-order walk of a track. `emit` false is the analysis pass: it stops at the first
// backward jump and reports the loop bounds, which is how the conversion gets "intro + two loop
// passes" without a per-track guess.
WalkResult walkTrack(const SongData& song, int trackIndex, bool emit, std::int32_t maxTick) {
  WalkResult result;
  std::uint32_t pc = song.trackAddr[static_cast<std::size_t>(trackIndex)];
  const std::uint32_t trackStart = pc;
  std::int32_t tick = 0;
  int octave = 0;
  int transpose = 0;
  int tuning = 0;
  bool drumMode = false;

  enum class Mode { None, Slot, Direct };
  Mode mode = Mode::None;
  int slot = 0;
  int directArt = -1;
  int outputProgram = -1;

  // THE TRACK'S CONVERTED EFFECT STATE (the FF8 walk's twin): the A3 operand in force is the base an
  // attenuation/region-volume byte scales, and the bake's memory keeps a constant value from becoming one
  // event per note. Per SOURCE TRACK, so merged lanes keep each part's state separate.
  int currentVolume = 127;
  InstrumentBakeState bakeState;

  // THE NOTE THE NEXT TIE CONTINUES, WHICH IS NOT ALWAYS `result.events.back()` (the FF8 round's
  // §68.10 defect 9). A tie does not always arrive immediately after its note: the streams interleave
  // parameter changes with the ties of a held note (`Note, Tie, ExpressionFade, Tie, ...`), and the old
  // rule ("extend only when the LAST EMITTED event is the note") dropped every tie after the first
  // interleaved control, cutting long notes short. A new Note replaces the index, a Rest clears it (a
  // release ends the note a tie would continue), and control events leave it alone. Ties are folded into
  // the note rather than emitted as events: that is the image-less model's own shape (a note owns its
  // whole written span), and the exporter rewrites a note that owns events inside its span into a note
  // byte plus tie bytes.
  std::size_t lastNoteEvent = static_cast<std::size_t>(-1);

  std::vector<LoopFrame> loops;
  std::unordered_map<std::uint32_t, int> backwardVisits;
  std::unordered_map<std::uint32_t, std::int32_t> addrTick;

  auto currentArt = [&](int artId) -> const ArtInfo* {
    if (artId < 0 || artId >= static_cast<int>(kArtSpace)) return nullptr;
    const auto& a = song.arts[static_cast<std::size_t>(artId)];
    return a.valid ? &a : nullptr;
  };

  const std::uint32_t seqEnd = song.layout.seq + song.layout.seqSize;
  int guardEvents = 0;
  while (pc >= song.layout.seq && pc < seqEnd) {
    if (++guardEvents > kMaxEventsPerTrack) {
      result.malformed++;
      break;
    }
    if (!emit && tick > kMaxTicks) break;
    addrTick.emplace(pc, tick);
    const Decoded d = decodeEvent(song, pc);
    if (d.kind == Kind::Invalid || d.length == 0) {
      result.malformed++;
      break;
    }
    result.eventsWalked++;
    const std::uint32_t next = pc + d.length;

    auto noteFits = [&]() { return tick < maxTick; };

    switch (d.kind) {
      case Kind::Note: {
        const std::int32_t written = d.delta;
        // THE SOUNDING SPAN IS THE FULL WRITTEN SPAN ON VERSION_3_2 - THERE IS NO `delta - 2` CUT.
        //
        // FF7's driver releases a note two ticks before the next event (docs/10 section 10.5: with slur or
        // legato off, the sounding duration is `delta - 2`), and this walk carried that law over. The real
        // VERSION_3_2 driver does not cut. Measured this round on a synthetic FF9 document - the user's own
        // `119 Fanfare` driver text and sample collection with a four-track test sequence at text 0xF0000 -
        // traced with the PSF-SPU-Player oracle (docs/104 section 1.4): the KEYOFF mask and the next note's
        // KEYON mask are written in the SAME frame (frame 23534: `KEYOFF=0xB` for the notes that ended and
        // `KEYON=0x30` for the next two; again at 45063), and the same trace shows a tie extending the note
        // with no re-attack and a rest delaying the next onset exactly. Re-measured 2026-10-20 with two
        // extra probes built the same way (a 3-tick-note probe and a plain 48-tick probe): every note's
        // release is co-timed with the next onset frame in both, so the cut law is refuted, not merely
        // absent from one document. The `119` trace is byte-identical on re-trace.
        //
        // So an abutting note sounds its whole written span and its release lands on the next note onset's
        // frame. The Player is built for that: its `CueKind` order applies a same-frame NoteOff before the
        // NoteOn (the comment there records the silent-line defect the opposite order caused), so the model
        // must carry the full span. The exporter reads `deltaTime` (already the written span) for the note
        // byte and the tie bytes, so this also makes the sounding duration and the written span agree.
        //
        // `0xCC` NEEDS NO SPECIAL CASE ANY MORE: on V3_2 it does not suppress the re-attack (the trace keys
        // a NEW voice for the slurred note, docs/104 section 1.4), so there is no two-tick cut for it to
        // suppress. The opcode is still emitted below as a control event, unchanged.
        const std::int32_t sounding = written;
        const int key = (d.pitchClass + 12 * octave) & 0x7F;
        const int regionKey = (key + transpose) & 0x7F;
        if (emit && noteFits()) {
          int program = -1;
          bool isDrum = false;
          int outputKey = key;
          // THE PER-NOTE DEFAULTS THE FF7 STREAM HAS NO INSTRUMENT FIELD FOR (docs/79 section 79.7.2
          // option A); the bake decides WHAT to write from the driver profile, so this conversion never
          // names a command itself.
          bool bakeEffects = false;
          config::InstrumentEffectValues bakedValues;
          if (drumMode && !song.drums.empty()) {
            // A drum note is an event: its written key indexes the kit, and the program carries the
            // record's articulation/envelope. THE PLAYED KEY IS THE RECORD'S RELATIVE UNITY KEY, not the
            // articulation's: the real driver pitches a drum hit from that byte (`record + 1`, docs/79
            // §79.14), measured with the oracle on FF9 as it was on FF8 (docs/76 §9). The FF7 model
            // expresses the driver's per-record pitch by putting the note at relUnity, because the
            // converted articulation already carries art unity + multiplier.
            if (key < static_cast<int>(song.drums.size())) {
              const DrumRecord& rec = song.drums[static_cast<std::size_t>(key)];
              if (const ArtInfo* art = currentArt(rec.art)) {
                const auto [a1, a2] = composeDrumAdsr(*art, rec);
                program = result.programFor(300, rec.art, a1, a2);
                outputKey = static_cast<int>(rec.relUnity);
                isDrum = true;
                result.drumNotes++;
                // THE RECORD'S THREE DEFAULTS, in the model's units (docs/79 section 79.3; the record
                // shape is FF8's, docs/72 section 4): attenuation is the 0..127 volume scale, pan is the
                // AA encoding's low seven bits, reverb-on is that record's own voice EON send.
                //
                // AND THE RECORD'S ENVELOPE IS BAKED, not merely composed into the program's articulation:
                // the composed register is split back into the four fields the FF7 stream can write
                // (`envelopeFromComposedRegisters`), so an ARRANGED song - which plays the HOST FF7 bank -
                // still gets the drum's attack/sustain/release from its own record, and convert-original
                // overrides its synthesized articulation with the identical values.
                bakeEffects = true;
                bakedValues.volume = rec.attenuation;
                bakedValues.pan = rec.panReverb & 0x7F;
                bakedValues.reverb = (rec.panReverb & 0x80) != 0 ? 1 : 0;
                bakedValues.envelope = config::envelopeFromComposedRegisters(a1, a2);
                bakedValues.hasEnvelope = true;
              }
            }
          } else if (mode == Mode::Direct) {
            if (const ArtInfo* art = currentArt(directArt)) {
              const auto [a1, a2] = composeMelodicAdsr(*art, nullptr, true);
              program = result.programFor(100 + directArt, directArt, a1, a2);
              result.directArtNotes++;
              // A DIRECT ARTICULATION HAS NO REGION AND NO RECORD DEFAULTS, BUT IT HAS AN ENVELOPE: the
              // driver plays the art's own ADSR1/ADSR2 unchanged (`composeMelodicAdsr` returns them), so the
              // four sequence-expressible fields are split back out of that pair. FF9's doc 416 is the
              // corpus case (296 direct-art notes) and arranged mode is why it matters - the host program's
              // ADSR is whatever the user mapped, not this art's. No region volume, so volume stays unity,
              // and pan/reverb inherit because a direct art carries neither.
              bakeEffects = true;
              bakedValues.envelope = config::envelopeFromComposedRegisters(a1, a2);
              bakedValues.hasEnvelope = true;
            }
          } else if (mode == Mode::Slot && song.hasInstrumentSet && slot >= 0 && slot < 16) {
            const Slot& s = song.slots[static_cast<std::size_t>(slot)];
            const Region* found = nullptr;
            for (const Region& r : s.regions) {
              if (regionKey >= r.keyLow && regionKey <= r.keyHigh) {
                found = &r;
                break;
              }
            }
            if (found == nullptr && !s.regions.empty()) {
              found = &s.regions.front();
              result.regionMisses++;
            }
            if (found != nullptr) {
              if (const ArtInfo* art = currentArt(found->art)) {
                const auto [a1, a2] = composeMelodicAdsr(*art, found, false);
                program = result.programFor(slot, found->art, a1, a2);
                result.melodicRegionNotes++;
                // THE REGION'S VOLUME IS THE ONE DEFAULT THE CONVERSION LOSES ON ITS OWN. Its four envelope
                // bytes are ALSO baked: the composed register is split back into the fields the FF7 stream
                // can write (`envelopeFromComposedRegisters`), which matters in arranged mode - the host
                // FF7 program's ADSR is not the source instrument's. The composed register's attack-shape
                // bit includes the articulation base's (docs/62 section 9.3), so the split is over the
                // COMPOSED pair rather than over the four raw region bytes; the two agree whenever the art
                // does not force exponential attack (the measured corpus). Decay rate, sustain level and
                // release mode have no model field and stay with the bank (docs/81 section 81.3.7).
                bakeEffects = true;
                bakedValues.volume = found->volume;
                bakedValues.pan = -1;
                bakedValues.reverb = -1;
                bakedValues.envelope = config::envelopeFromComposedRegisters(a1, a2);
                bakedValues.hasEnvelope = true;
              }
            }
          }
          if (program < 0) {
            // No usable instrument: fall back to the song collection's first art so the note still
            // sounds, and count it rather than dropping the note silently.
            result.malformed++;
            if (const ArtInfo* art = currentArt(64)) {
              const auto [a1, a2] = composeMelodicAdsr(*art, nullptr, true);
              program = result.programFor(-1, 64, a1, a2);
              result.directArtNotes++;
              // THE FALLBACK PROGRAM IS STILL A REAL ARTICULATION played through the bank, so its envelope
              // is baked too - an arranged song would otherwise give this note the host program's ADSR.
              // Volume/pan/reverb stay neutral because no region and no drum record selected it.
              bakeEffects = true;
              bakedValues.envelope = config::envelopeFromComposedRegisters(a1, a2);
              bakedValues.hasEnvelope = true;
            }
          }
          if (program >= 0) {
            if (outputProgram != program) {
              Event programEvent;
              programEvent.tick = tick;
              programEvent.opcode = 0xA1;
              programEvent.category = Category::Control;
              programEvent.mnemonic = "ProgramChange";
              programEvent.raw[0] = static_cast<std::uint8_t>(program & 0xFF);
              programEvent.operandBytes = 1;
              programEvent.operand = program;
              pushEvent(result, programEvent);
              outputProgram = program;
              result.programSwitches++;
              // AN 0xA1 RELOADS THE ARTICULATION'S ENVELOPE (docs/62 section 9.3: the program change seeds
              // the track's ADSR1/ADSR2 from the selected art). The bake's envelope memory is therefore
              // stale even when the new instrument's four fields happen to equal the previous one's: in
              // arranged mode the host program's own ADSR is in force until the sequence rewrites it.
              // Volume, pan and reverb are TRACK state and survive a program change, so those are kept.
              bakeState.hasEnvelope = false;
              bakeState.attackMode = -1;
            }
            // THE BAKE GOES HERE: after the program change (which reloads the track's envelope) and before
            // the note. The volume base is the A3 the converted stream has in force.
            if (bakeEffects) {
              InstrumentBakeNote bakeNote;
              bakeNote.tick = tick;
              bakeNote.kind = isDrum ? config::InstrumentKind::Drum : config::InstrumentKind::Melodic;
              bakeNote.values = bakedValues;
              bakeNote.trackVolume = currentVolume;
              const std::size_t before = result.events.size();
              appendInstrumentEffectEvents(result.events, tick, bakeNote, bakeNote.kind, bakeState,
                                           config::defaultInstrumentProfile(), &result.baked);
              for (std::size_t i = before; i < result.events.size(); ++i) {
                result.events[i].offset = static_cast<std::uint32_t>(i);
              }
            }
            // Choose a FF7 note opcode whose duration index is the closest delta-table entry at or
            // below the sounding span: the player reads `duration` directly, so the byte only has to be
            // a legal FF7 note for the editor and encoder.
            int durationIndex = 0;
            for (int i = 0; i < 11; ++i) {
              if (song.tables.delta[static_cast<std::size_t>(i)] <= sounding) durationIndex = i;
            }
            const int pitchClass = d.pitchClass & 0x0F;
            Event noteEvent;
            noteEvent.tick = tick;
            noteEvent.opcode = static_cast<std::uint8_t>(std::clamp(pitchClass * 11 + durationIndex, 0, 0x83));
            noteEvent.category = Category::Note;
            noteEvent.mnemonic = "Note";
            noteEvent.key = std::clamp(outputKey, 0, 127);
            noteEvent.deltaTime = written;
            noteEvent.duration = sounding;
            noteEvent.operandBytes = 0;
            pushEvent(result, noteEvent);
            result.notes++;
            lastNoteEvent = result.events.size() - 1;
            if (isDrum) result.percussion = true;
          }
        } else if (!emit) {
          result.notes++;
        }
        tick += written;
        break;
      }
      case Kind::Tie: {
        // A TIE CONTINUES THE NOTE BEFORE IT EVEN WHEN CONTROL EVENTS WERE EMITTED IN BETWEEN (see
        // `lastNoteEvent`). It always extends BOTH fields:
        //   * `duration` is what the Player schedules the note-off from;
        //   * `deltaTime` is the written span this image-less model gives the note, and the exporter reads
        //     it as the note's span (`spanOfOwnTime`) when it rewrites the note byte and inserts the tie
        //     bytes for any control that lands inside the span.
        // Adding the tie to the last emitted event instead would be wrong the moment a control event
        // follows the note: it would move that control later in the tick timeline while still cutting the
        // note.
        if (emit && lastNoteEvent < result.events.size()) {
          Event& note = result.events[lastNoteEvent];
          if (note.category == Category::Note) {
            note.duration += d.delta;
            note.deltaTime += d.delta;
          }
        }
        if (!emit) result.ties++;
        if (emit) result.ties++;
        tick += d.delta;
        break;
      }
      case Kind::Rest: {
        // A REST RELEASES THE VOICE, so a tie after it must not resurrect the previous note.
        lastNoteEvent = static_cast<std::size_t>(-1);
        if (!emit) result.rests++;
        if (emit) result.rests++;
        tick += d.delta;
        break;
      }
      case Kind::Command: {
        const std::uint8_t op = d.opcode;
        if (op == 0xA1) {
          if (d.operandBytes >= 1) {
            directArt = d.payload[0];
            mode = Mode::Direct;
            drumMode = false;  // the driver's A1 clears track+0x30 bit 8, i.e. leaves drum mode
          }
        } else if (op == 0xA5) {
          octave = d.payload[0] & 0x0F;
        } else if (op == 0xA6) {
          octave = (octave + 1) & 0x0F;
        } else if (op == 0xA7) {
          octave = (octave - 1) & 0x0F;
        } else if (op == 0xC0) {
          transpose = les8(d.payload[0]);
          if (emit) {
            Event e;
            e.tick = tick;
            e.opcode = 0xC0;
            e.category = Category::Control;
            e.mnemonic = "Transpose";
            e.raw[0] = static_cast<std::uint8_t>(transpose & 0xFF);
            e.operandBytes = 1;
            e.operand = transpose;
            pushEvent(result, e);
          }
        } else if (op == 0xC1) {
          transpose += les8(d.payload[0]);
          if (emit) {
            Event e;
            e.tick = tick;
            e.opcode = 0xC0;
            e.category = Category::Control;
            e.mnemonic = "Transpose";
            e.raw[0] = static_cast<std::uint8_t>(transpose & 0xFF);
            e.operandBytes = 1;
            e.operand = transpose;
            pushEvent(result, e);
          }
        } else if (op == 0xCC) {
          if (emit) {
            Event e;
            e.tick = tick;
            e.opcode = 0xCC;
            e.category = Category::Control;
            e.mnemonic = "SlurOn";
            pushEvent(result, e);
          }
        } else if (op == 0xCD) {
          if (emit) {
            Event e;
            e.tick = tick;
            e.opcode = 0xCD;
            e.category = Category::Control;
            e.mnemonic = "SlurOff";
            pushEvent(result, e);
          }
        } else if (op >= 0xC8 && op <= 0xCA) {
          if (op == 0xC8) {
            loops.push_back(LoopFrame{pc, tick, 0, 0});
            if (loops.size() > 8) {
              result.malformed++;
              loops.pop_back();
            }
          } else if (op == 0xC9 && !loops.empty()) {
            LoopFrame& frame = loops.back();
            if (frame.count == 0) frame.count = d.payload[0] == 0 ? 256u : d.payload[0];
            ++frame.iteration;
            if (frame.iteration < frame.count) {
              // RE-ENTER AFTER THE 0xC8, NOT AT IT (the FF8 round's §68.10 defect 3). The driver's
              // LoopStart handler pushes the stream pointer as it stands after the opcode has been
              // fetched, so the loop body starts one byte past the LoopStart. Re-entering AT the 0xC8
              // re-executed it: a fresh loop frame and count were pushed every pass, the nesting guard
              // eventually discarded frames, and songs with hot counted loops inflated enormously. FF9's
              // length-tag clamp hides the inflation in the converted seconds, which is why the oracle
              // audit measures the note counts and key-on alignment instead (docs/76 §11).
              pc = frame.start + 1;
              result.loopPasses++;
              continue;
            }
            loops.pop_back();
          } else if (op == 0xCA) {
            if (!loops.empty()) {
              pc = loops.back().start + 1;
              result.loopPasses++;
              continue;
            }
          }
        } else if (op == 0xFE) {
          // handled below via Kind::Fe
        } else {
          Event mapped;
          int newTuning = tuning;
          if (mapCommand(song, d, tick, mapped, newTuning)) {
            if (mapped.opcode == 0xD8) tuning = newTuning;
            if (emit && noteFits()) {
              pushEvent(result, mapped);
              // THE CONVERTED TRACK'S EFFECT STATE MOVES WITH IT (the FF8 walk's twin), so the bake compares
              // against the stream's own A3/AA/C2/C3 rather than against what it last wrote.
              switch (mapped.opcode) {
                case 0xA3:
                  if (mapped.operandBytes >= 1) {
                    currentVolume = std::clamp(mapped.operand, 0, 127);
                    bakeState.volume = currentVolume;
                  }
                  break;
                case 0xAA:
                  if (mapped.operandBytes >= 1) bakeState.pan = std::clamp(mapped.operand, 0, 127);
                  break;
                case 0xC2: bakeState.reverb = 1; break;
                case 0xC3: bakeState.reverb = 0; break;
                // A SOURCE ADSR COMMAND EDITS ONE FIELD OF THE ENVELOPE IN FORCE (the player's own `Adsr`
                // handler applies it field by field, player.cpp `case 0xAD` ... `0xBB`). The bake's dedupe
                // must see that value, or the next note of the same instrument would be compared against
                // what the bake once wrote instead of what the stream now holds.
                case 0xAD:
                  if (mapped.operandBytes >= 1) {
                    // Rate only: the shape flag (the model's bit 7) is the separate 0xB7 command.
                    bakeState.envelope.attack =
                        (bakeState.envelope.attack & 0x80) | (mapped.operand & 0x7F);
                  }
                  break;
                case 0xB7: {
                  // The driver composes ADSR1 bit 15 from `operand & 4` (akao_bank.cpp, adsrFromFields), so
                  // that bit alone is the shape in force; the model's attack byte carries it as 0x80.
                  const bool exponential = (mapped.operand & 0x04) != 0;
                  bakeState.attackMode = exponential ? 4 : 0;
                  bakeState.envelope.attack =
                      (bakeState.envelope.attack & 0x7F) | (exponential ? 0x80 : 0);
                  break;
                }
                case 0xB1:
                  if (mapped.operandBytes >= 1) bakeState.envelope.sustainRate = mapped.operand & 0x7F;
                  break;
                case 0xBB:
                  // The driver reads ADSR2's two mode bits from the operand's bits 2/1, and the model's
                  // 0/3/5/7 values ARE those operands passed through unchanged (instrument_standard.h,
                  // sustainModeBitsFor). Keep the model value, not the two-bit field, so the compare against
                  // the next record's sustainMode is the driver's own comparison.
                  if (mapped.operandBytes >= 1) bakeState.envelope.sustainMode = mapped.operand & 0x07;
                  break;
                case 0xB2:
                  // The driver's field is ADSR2's five bits (`adsrFromFields`), so anything above 31 in the
                  // seven-bit operand is not the release rate in force.
                  if (mapped.operandBytes >= 1) bakeState.envelope.releaseRate = mapped.operand & 0x1F;
                  break;
                default: break;
              }
            }
          } else {
            result.droppedCommandEvents++;
          }
        }
        break;
      }
      case Kind::Fe: {
        if (d.sub == 0x04) {
          drumMode = true;
          result.droppedDrumControl++;
        } else if (d.sub == 0x05) {
          drumMode = false;
          result.droppedDrumControl++;
        } else if (d.sub == 0x14) {
          // Instrument-bank program change: slot operand, and like A1 it leaves drum mode.
          if (d.operandBytes >= 1) {
            slot = d.payload[0] & 0x0F;
            mode = Mode::Slot;
            drumMode = false;
          }
        } else if (d.sub == 0x07) {
          // FE 07 <cond> <s16>: the CPU-conditional jump. The corpus's 34 events are all the same
          // shape and sit immediately before an FE 06 loop-back, and every candidate displacement base
          // terminates every track (docs/71 §5).
          result.conditionalJumps++;
          if (song.branchConditionalJumps && d.operandBytes >= 3) {
            const std::int16_t rel = les16(d.payload.data() + 1);
            const std::uint32_t target =
                static_cast<std::uint32_t>(static_cast<std::int64_t>(pc + 2) + rel);
            pc = target;
            continue;
          }
        } else if (d.sub == 0x06) {
          const std::int16_t rel = les16(d.payload.data());
          const std::uint32_t target = static_cast<std::uint32_t>(static_cast<std::int64_t>(pc + 2) + rel);
          const bool backwards = target < pc;
          if (backwards && target < trackStart) {
            // A BACKWARD JUMP BEFORE THIS TRACK'S START is either an ALIAS (a tiny setup track that
            // doubles an earlier part - inline the target and keep sounding) or the SONG LOOP (the whole
            // track restates from a shared loop point that happens to be earlier in the image). The
            // distinguishing fact is the size: docs/63 §63.7.4 measures every alias track as a 5..20-byte
            // setup whose last event is the jump, while a song-loop jump follows the music. Classifying by
            // "target < track start" alone made every real track in Wounded/212b inline the loop forever.
            const bool tinySetup = result.eventsWalked <= 10 &&
                                   (pc - trackStart) <= 32 &&
                                   result.notes == 0;
            if (tinySetup) {
              addrTick.emplace(target, tick);
              result.aliasJumps++;
              pc = target;
              continue;
            }
            if (!emit) {
              result.loopFound = true;
              result.firstLoopJumpTick = tick;
              result.firstLoopTargetAddr = target;
              return result;
            }
            if (tick >= maxTick) return result;
            if (++backwardVisits[pc] > 3) {
              result.malformed++;
              return result;
            }
            pc = target;
            result.loopPasses++;
            continue;
          }
          if (backwards) {
            const auto it = addrTick.find(target);
            const std::int32_t targetTick = it != addrTick.end() ? it->second : tick;
            if (!emit) {
              result.loopFound = true;
              result.firstLoopJumpTick = tick;
              result.firstLoopTargetTick = targetTick;
              result.firstLoopTargetAddr = target;
              return result;
            }
            if (tick >= maxTick) return result;
            if (++backwardVisits[pc] > 3) {
              result.malformed++;
              return result;
            }
            pc = target;
            result.loopPasses++;
            continue;
          }
          pc = target;
          continue;
        } else if (d.sub == 0x08 || d.sub == 0x09) {
          const std::uint32_t countByte = d.payload[0];
          const std::int16_t rel = les16(d.payload.data() + 1);
          const std::uint32_t target = static_cast<std::uint32_t>(static_cast<std::int64_t>(pc + 3) + rel);
          if (d.sub == 0x08) {
            loops.push_back(LoopFrame{pc, tick, countByte == 0 ? 256u : countByte, 0});
            pc = target;
            continue;
          }
          if (!loops.empty()) loops.pop_back();
          pc = target;
          continue;
        } else {
          Event mapped;
          if (mapFe(song, d, tick, mapped)) {
            if (mapped.opcode == 0xE8) result.tempoEvents++;
            if (emit && noteFits()) pushEvent(result, mapped);
          } else {
            result.droppedCommandEvents++;
          }
        }
        break;
      }
      case Kind::End:
      default:
        result.endTick = tick;
        return result;
    }
    pc = next;
    if (!emit && tick > kMaxTicks) break;
  }
  result.endTick = tick;
  return result;
}

// ---------------------------------------------------------------------------------------------------
// 6. Bank and sequence output
// ---------------------------------------------------------------------------------------------------

struct UsedSpan {
  std::uint32_t start = 0;
  std::uint32_t end = 0;
  std::uint32_t newStart = 0;
};

// Copy the used sample spans of one collection into the bank buffer, 16-byte aligned, returning the
// image offset of the copied section and a lookup from source offset to copied offset.
struct CopiedCollection {
  int collection = -1;
  std::uint32_t bufferOffset = 0;
  std::vector<UsedSpan> spans;
  std::uint32_t sampleEnd = 0;

  [[nodiscard]] std::uint32_t mapOffset(std::uint32_t sourceOffset) const noexcept {
    for (const auto& s : spans) {
      if (sourceOffset >= s.start && sourceOffset < s.end) return s.newStart + (sourceOffset - s.start);
    }
    return spans.empty() ? 0 : spans.front().newStart;
  }
};

std::uint32_t align16(std::uint32_t value) noexcept { return (value + 15u) & ~15u; }

// Build the synthesized bank from the programs the walk created: FF9's single collection becomes one
// contiguous SPU region, copying the sample spans the collection declares. `origins` is filled with the
// identity of every copied span in BOTH address spaces (the real FF9 driver's and the synthesized bank's),
// which is the table the oracle audit compares a PSF-SPU-Player register trace against.
play::AkaoBank buildBank(const SongData& song, const WalkResult& walk,
                         std::vector<Ff9SampleOrigin>& origins) {
  origins.clear();
  play::AkaoBank bank;
  std::vector<std::uint8_t>& buffer = bank.samples;
  buffer.clear();

  // EVERY REAL SAMPLE OF THE SONG'S COLLECTION IS IMPORTED, not only the ones a program currently
  // references. FF9 has exactly one collection per song (docs/72 §6), so this is the whole bank: the
  // collection's arts are in the ABSOLUTE art-id window [startArt, startArt+nArts), and filler arts
  // alias an earlier sample, so collecting the unique sample offsets collapses them.
  std::vector<std::uint32_t> offsets;
  offsets.reserve(song.collection.nArts);
  for (std::uint32_t i = 0; i < song.collection.nArts; ++i) {
    const std::uint32_t id = song.collection.startArt + i;
    if (id >= kArtSpace) break;
    const ArtInfo& art = song.arts[static_cast<std::size_t>(id)];
    if (art.valid) offsets.push_back(art.sampleRel);
  }
  std::sort(offsets.begin(), offsets.end());
  offsets.erase(std::unique(offsets.begin(), offsets.end()), offsets.end());

  CopiedCollection copied;
  if (song.collection.present) {
    const Collection& coll = song.collection;
    copied.collection = 0;
    copied.sampleEnd = coll.sampleSize;
    // The bank buffer starts at SPU address kBankSpuBase, so a buffer offset maps to SPU by adding it.
    const std::uint32_t base = align16(static_cast<std::uint32_t>(buffer.size()));
    if (buffer.size() < base) buffer.resize(base, 0);
    copied.bufferOffset = base;
    for (std::size_t i = 0; i < offsets.size(); ++i) {
      const std::uint32_t start = offsets[i];
      const std::uint32_t end = i + 1 < offsets.size() ? offsets[i + 1] : coll.sampleSize;
      if (start >= coll.sampleSize) continue;
      const std::uint32_t length = std::min(end, coll.sampleSize) - start;
      const std::uint32_t at = align16(static_cast<std::uint32_t>(buffer.size()));
      if (buffer.size() < at) buffer.resize(at, 0);
      const auto src = song.image.spanAt(song.image.vma + coll.sampleDataOffset + start, length);
      if (src.size() != length) continue;
      UsedSpan span;
      span.start = start;
      span.end = start + length;
      span.newStart = at - base;
      copied.spans.push_back(span);
      buffer.insert(buffer.end(), src.begin(), src.end());
    }
  }

  // THE ORIGIN TABLE: one row per copied span, with the identity of the real driver's addressing. The
  // canonical art for a span is the first art (lowest absolute id) that starts there; every later art
  // with the same start aliases the same bytes, which is the FF9 filler-record pattern. The real
  // driver's SSA/LSA are `collection.spuDest + sample/loop offset` (docs/72 §2), so a trace's register
  // values can be mapped back to this table. FF9 has one collection, so the absolute art window is the
  // collection's own [startArt, startArt + nArts).
  if (song.collection.present && !copied.spans.empty()) {
    const Collection& coll = song.collection;
    for (const UsedSpan& span : copied.spans) {
      Ff9SampleOrigin origin;
      origin.collection = 0;
      origin.collectionSpuDest = coll.spuDest;
      origin.sourceOffset = span.start;
      origin.sourceLength = span.end - span.start;
      origin.bankStart = kBankSpuBase + copied.bufferOffset + span.newStart;
      for (std::uint32_t i = 0; i < coll.nArts; ++i) {
        const std::uint32_t artId = coll.startArt + i;
        if (artId >= kArtSpace) break;
        const ArtInfo& art = song.arts[static_cast<std::size_t>(artId)];
        if (!art.valid || art.sampleRel != span.start) continue;
        if (origin.art < 0) {
          origin.art = static_cast<int>(artId);
          origin.sourceLoopOffset = art.loopRel;
          origin.unityKey = static_cast<int>(art.unityKey);
          origin.pitchMultiplierRaw = art.pitchMultiplier;
          origin.adsr1 = art.adsr1;
          origin.adsr2 = art.adsr2;
        }
        origin.arts.push_back(static_cast<int>(artId));
        origin.artLoops.emplace_back(static_cast<int>(artId), art.loopRel);
      }
      if (origin.art < 0) continue;  // an unreachable span: no art names it
      origin.spuStart = coll.spuDest + origin.sourceOffset;
      origin.spuLoop = coll.spuDest + origin.sourceLoopOffset;
      origin.bankLoop = origin.bankStart + (origin.sourceLoopOffset - origin.sourceOffset);
      origins.push_back(origin);
    }
  }

  // One articulation per program, indexed by program number. `programMap` makes the numbering explicit
  // so a program never falls back to the FF7 modulo rule (which would select the wrong articulation).
  bank.articulations.clear();
  // The map covers every program the bank holds, including the instrument-representative programs
  // added for mapping rows. Note-addressed programs stay under the one-byte A1 limit; the larger map is
  // what lets a row audition a program beyond 255 without the FF7 modulo fallback selecting the wrong
  // articulation.
  bank.programMap.assign(std::max<std::size_t>(256, walk.programs.size()), -1);
  for (std::size_t p = 0; p < walk.programs.size(); ++p) {
    const ProgramSpec& spec = walk.programs[p];
    play::AkaoArticulation articulation;
    if (spec.art >= 0 && spec.art < static_cast<int>(kArtSpace)) {
      const ArtInfo& art = song.arts[static_cast<std::size_t>(spec.art)];
      if (art.valid && !copied.spans.empty()) {
        const std::uint32_t startInSection = copied.mapOffset(art.sampleRel);
        const std::uint32_t loopDelta =
            art.loopRel >= art.sampleRel ? art.loopRel - art.sampleRel : 0;
        articulation.spuStart = kBankSpuBase + copied.bufferOffset + startInSection;
        articulation.spuLoop =
            kBankSpuBase + copied.bufferOffset + copied.mapOffset(art.sampleRel) + loopDelta;
        articulation.unityKey = static_cast<int>(art.unityKey);
        articulation.fineTuneCents = pitchMultiplierCents(art.pitchMultiplier);
      }
      articulation.adsr = chip::spu::EnvelopeRegister::fromRegister(
          (static_cast<std::uint32_t>(spec.adsr2) << 16) | spec.adsr1);
      articulation.adsrFields = play::fieldsFromRegister(articulation.adsr);
    }
    articulation.storedRateHz = 44100;
    bank.programMap[p] = static_cast<std::int32_t>(p);
    // A LABEL, NOT A CATALOGUE. The instrument panes need something to print; the source art id is the
    // only true name this conversion has (sample cataloguing is a later job), so it says that rather than
    // borrowing an FF7 name that would be a lie about what is sounding.
    bank.articulationNames.push_back("FF9 program " + std::to_string(p) + " (art " +
                                     std::to_string(spec.art) + ")");
    bank.articulations.push_back(articulation);
  }
  // The player's documented hand-built path: `collections` empty, the primary fields describe the one
  // uploaded section (`AkaoBank::upload` copies the primary exactly when `collections` is empty).
  if (buffer.size() % 16 != 0) buffer.resize(align16(static_cast<std::uint32_t>(buffer.size())), 0);
  bank.spuDest = kBankSpuBase;
  bank.sampleOffsetInImage = 0;
  bank.sampleSize = static_cast<std::uint32_t>(buffer.size());
  bank.articulationTableOffsetInImage = 0;
  bank.programMapIsPerSong = true;
  return bank;
}

// Seconds at the end of the converted sequence, using the tempo map the walk emitted. Used for the
// status line/tests only; the player keeps its own map.
double secondsForTicks(const WalkResult& walk) {
  std::vector<std::pair<std::int32_t, std::uint16_t>> tempo;
  for (const Event& e : walk.events) {
    if (e.opcode == 0xE8 && e.operandBytes >= 2) {
      tempo.emplace_back(e.tick, static_cast<std::uint16_t>(e.raw[0] | (e.raw[1] << 8)));
    }
  }
  std::sort(tempo.begin(), tempo.end());
  auto periodAt = [&](std::int32_t tick) -> std::uint16_t {
    std::uint16_t period = 0x4444;
    for (const auto& [at, value] : tempo) {
      if (at > tick) break;
      period = value;
    }
    return period;
  };
  double seconds = 0.0;
  std::int32_t previous = 0;
  for (const auto& [at, value] : tempo) {
    if (at > walk.endTick) break;
    if (at > previous) {
      const double perTick = 60.0 * 214.998204 / (static_cast<double>(periodAt(previous)) * 48.0);
      seconds += static_cast<double>(at - previous) * perTick;
      previous = at;
    }
    (void)value;
  }
  if (walk.endTick > previous) {
    const double perTick = 60.0 * 214.998204 / (static_cast<double>(periodAt(previous)) * 48.0);
    seconds += static_cast<double>(walk.endTick - previous) * perTick;
  }
  return seconds;
}

// The first FE 00 tempo word of the song, used only to convert the container's `length` tag into ticks.
// It walks each track's stream forward (following forward jumps, stopping at a backward one) and returns
// the first tempo event it meets. 0 when the song states no tempo.
std::uint16_t firstTempoWord(const SongData& song) {
  const std::uint32_t seqEnd = song.layout.seq + song.layout.seqSize;
  for (int t = 0; t < song.trackCount; ++t) {
    std::uint32_t pc = song.trackAddr[static_cast<std::size_t>(t)];
    int guard = 0;
    while (pc >= song.layout.seq && pc < seqEnd && ++guard <= kMaxEventsPerTrack) {
      const Decoded d = decodeEvent(song, pc);
      if (d.kind == Kind::Invalid || d.length == 0 || d.kind == Kind::End) break;
      if (d.kind == Kind::Fe && d.sub == 0x00 && d.length >= 4) {
        return static_cast<std::uint16_t>(d.payload[0] | (d.payload[1] << 8));
      }
      if (d.kind == Kind::Fe && d.sub == 0x06) {
        const std::uint32_t target =
            static_cast<std::uint32_t>(static_cast<std::int64_t>(pc + 2) + les16(d.payload.data()));
        if (target <= pc) break;
        pc = target;
        continue;
      }
      pc += d.length;
    }
  }
  return 0;
}

// THE HOST PROGRAM AN INSTRUMENT ROW FALLS BACK TO when the user left it at "no suggestion": the FIRST
// program the conversion baked for that row - which is the row's own representative, the program its
// audition button plays (`Ff9InstrumentRow::program`). ONE TARGET PER ROW is the user's multi-sample rule:
// "multi-sample changes for instruments like the strings for example should be treated as one sample".
// A key-split strings instrument's regions are ONE FF9 instrument, so arranged they must all select ONE FF7
// program, hence one host sample; falling back to each baked program's own number would make one instrument
// change FF7 samples across its key split. The masked-to-7-bits value is the FF7 driver's one-byte program
// space (the same limit a mapped row obeys). A negative row is the malformed fallback program, which has no
// instrument to share, so it keeps its own masked number.
std::map<int, int> rowFallbackTargets(const std::vector<int>& programRow) {
  std::map<int, int> targets;
  for (std::size_t p = 0; p < programRow.size(); ++p) {
    const int row = programRow[p];
    if (row < 0) continue;  // no instrument row: leave the malformed fallback on its own number
    targets.emplace(row, static_cast<int>(p) & 0x7F);  // first program of the row wins
  }
  return targets;
}

}  // namespace

void Ff9ImportStats::note(std::string text) { diagnostics.push_back(std::move(text)); }

std::shared_ptr<const play::AkaoBank> arrangeFf9BankOnFf7(
    const play::AkaoBank& host, const std::vector<int>& programRow, const std::map<int, int>& mapping) {
  auto arranged = std::make_shared<play::AkaoBank>(host);
  const std::map<int, int> fallback = rowFallbackTargets(programRow);
  arranged->programMap.assign(std::max<std::size_t>(256, programRow.size()), -1);
  for (std::size_t p = 0; p < programRow.size(); ++p) {
    const int row = programRow[p];
    const auto it = mapping.find(row);
    // A row the modal left as "no suggestion (leave unchanged)" may arrive as an absent entry or as a
    // negative sentinel; both mean the row's own representative program, NOT this program's number - see
    // rowFallbackTargets for why one row must be one host program.
    std::int32_t target = static_cast<std::int32_t>(p);
    if (it != mapping.end() && it->second >= 0) {
      target = it->second;
    } else if (const auto own = fallback.find(row); own != fallback.end()) {
      target = own->second;
    }
    arranged->programMap[p] = static_cast<std::int32_t>(host.articulationForProgram(target));
  }
  return arranged;
}

std::size_t arrangeFf9SequenceOnFf7(Sequence& sequence, const std::vector<int>& programRow,
                                    const std::map<int, int>& mapping) {
  // THE ROW TARGETS ARE COMPUTED ONCE, so every program baked for one instrument row rewrites to the SAME
  // host program - the user's one-sample rule for a key-split instrument - whether the row is mapped or
  // falls back to its representative.
  const std::map<int, int> fallback = rowFallbackTargets(programRow);
  std::size_t rewritten = 0;
  for (Track& track : sequence.tracks) {
    for (Event& e : track.events) {
      if (e.opcode != 0xA1 || e.operandBytes < 1) continue;
      const int program = e.operand;
      int target = program & 0x7F;  // the FF7 driver's program space is one byte and 128 records
      if (program >= 0 && program < static_cast<int>(programRow.size())) {
        const int row = programRow[static_cast<std::size_t>(program)];
        const auto it = mapping.find(row);
        if (it != mapping.end() && it->second >= 0) {
          target = it->second & 0x7F;
        } else if (const auto own = fallback.find(row); own != fallback.end()) {
          target = own->second;
        }
      }
      e.raw[0] = static_cast<std::uint8_t>(target & 0xFF);
      e.operand = target;
      ++rewritten;
    }
  }
  return rewritten;
}

bool looksLikeFf9Image(std::span<const std::uint8_t> image) noexcept {
  // The image the PSF loader hands over is flattened to its load address; the FF9 text base is the
  // standard 0x80010000 in every measured document (docs/69 §1), and a miniPSF+psflib chain flattens to
  // the same base. Detection is structural (docs/69 §8), never a string.
  return looksLikeFf9ImageImpl(image, kFf9BaseTextVma);
}

namespace {

// THE HARDWARE STATE A MERGED CHANNEL MUST NOT INHERIT FROM THE PREVIOUS PART.
//
// FF7/FF8 tracks own sticky per-voice state: volume and expression multiply, pan, transpose/pitch-slide,
// ADSR field overrides, vibrato/tremolo/pan-LFO, reverb on/off, noise, pitch modulation, slur and
// portamento. When two source tracks share one channel, the second part would otherwise start with the
// first part's register values. These are the defaults the Player itself starts every track with
// (player.cpp: volume/expression 127, pan 64, depths 0, transpose 0, ADSR from the articulation), so
// re-emitting them at the handoff restores a clean channel before the next part's own setup events.
void appendHandoffReset(std::vector<Event>& out, std::int32_t tick) {
  const auto push = [&out, tick](std::uint8_t opcode, std::int32_t operand, const char* mnemonic,
                                 std::uint8_t operandBytes) {
    Event e;
    e.tick = tick;
    e.opcode = opcode;
    e.category = Category::Control;
    e.mnemonic = mnemonic;
    e.offset = static_cast<std::uint32_t>(out.size());
    if (operandBytes > 0) {
      e.raw[0] = static_cast<std::uint8_t>(operand & 0xFF);
      e.operand = static_cast<std::int32_t>(e.raw[0]);
      e.operandBytes = operandBytes;
    }
    out.push_back(std::move(e));
  };
  push(0xA3, 127, "Volume", 1);        // 0xA3 Volume
  push(0xA8, 127, "Expression", 1);    // 0xA8 Expression
  push(0xAA, 64, "Pan", 1);            // 0xAA Pan (centre)
  push(0xC0, 0, "Transpose", 1);       // 0xC0 Transpose 0 (also clears pitch-slide state)
  push(0xB3, 0, "ResetAdsr", 0);       // 0xB3 Reset ADSR to the articulation's own fields
  push(0xB6, 0, "VibratoOff", 0);
  push(0xBA, 0, "TremoloOff", 0);
  push(0xBE, 0, "PanLfoOff", 0);
  push(0xC3, 0, "ReverbOff", 0);
  push(0xC5, 0, "NoiseOff", 0);
  push(0xC7, 0, "PitchModOff", 0);
  push(0xCD, 0, "SlurOff", 0);
  push(0xDB, 0, "PortamentoOff", 0);
}

// THE SOURCE INSTRUMENT SET (akao_source_instruments.h): the song's own instrument tables, exposed
// WITHOUT the conversion's projection onto the synthesized bank. `rows` is `instrumentRows`, built by
// importFf9 from the same parse; the source set keeps the fields the projection cannot carry (region
// key splits, per-region envelope overrides, the raw drum bytes) so the instrument tab and a future FF9
// output driver read the song, not the FF7-shaped conversion of it.
SourceInstrumentSet buildSourceInstruments(const SongData& song,
                                           const std::vector<Ff9InstrumentRow>& rows) {
  SourceInstrumentSet set;
  set.hasInstrumentSet = song.hasInstrumentSet;
  set.hasDrumKit = !song.drums.empty();

  auto rowFor = [&rows](int id) -> const Ff9InstrumentRow* {
    for (const Ff9InstrumentRow& row : rows) {
      if (row.id == id) return &row;
    }
    return nullptr;
  };

  // ROW 0..15: the key-split slots, their regions COPIED verbatim. The conversion bakes each used
  // (art, composed envelope) into a program and loses which slot/region it came from; the instrument
  // tab needs the split points and per-region overrides as the source stores them.
  for (int slotIndex = 0; slotIndex < 16 && song.hasInstrumentSet; ++slotIndex) {
    const Slot& slot = song.slots[static_cast<std::size_t>(slotIndex)];
    if (!slot.valid) continue;
    SourceInstrument instrument;
    instrument.row = slotIndex;
    if (const Ff9InstrumentRow* row = rowFor(slotIndex)) {
      instrument.program = row->program;
      instrument.label = row->label;
    } else {
      // The modal's own naming for a slot ("Instrument slot N"). A slot whose regions all name
      // unresolved arts gets no representative program and therefore no row; it is still an instrument
      // the SONG declares, so it is listed with program -1 rather than hidden.
      instrument.label = "Instrument slot " + std::to_string(slotIndex);
    }
    instrument.regions.reserve(slot.regions.size());
    for (const Region& region : slot.regions) {
      instrument.regions.push_back(SourceInstrumentRegion{region.art, region.keyLow, region.keyHigh,
                                                          region.attack, region.sustainRate,
                                                          region.sustainMode, region.releaseRate,
                                                          region.volume});
    }
    set.instruments.push_back(std::move(instrument));
  }

  // ROW 100+art: the direct-articulation rows the walk synthesized. An `A1` operand selects an art
  // directly, with no region; the row id carries the art (`row - 100`), and FF9's are ABSOLUTE art ids
  // in the 256-entry space (docs/72 §2), so a row can reach 355.
  //
  // THE ONE AMBIGUITY: row 300 is reserved for the kit by the row-id convention, and a direct art 200
  // would also name row 300. Only a collection based at 192 (119 Fanfare, arts 192..223) can produce
  // that, and the import's own row table cannot tell the two apart - both are programs with row 300.
  // Measured over all 108 documents: 73 have a kit program and NONE selects direct art 200, so the
  // collision is theoretical for this corpus. The kit's row is added below; if a future document does
  // select art 200, the kit keeps the id and that direct art is not listed a second time.
  for (const Ff9InstrumentRow& row : rows) {
    if (row.id < 100 || row.id == 300) continue;
    SourceInstrument instrument;
    instrument.row = row.id;
    instrument.program = row.program;
    instrument.label = row.label;
    instrument.directArt = row.id - 100;
    set.instruments.push_back(std::move(instrument));
  }

  // ROW 300: the drum kit. One row, because the kit is one instrument to map; the records themselves
  // are `set.drums` (this path's only exposure of them - Ff9Import has no FF8-style `drums` table), and
  // the row's program is the representative record the modal's play button auditions. A kit present
  // with no usable art (program -1) is still listed.
  if (set.hasDrumKit) {
    SourceInstrument instrument;
    instrument.row = 300;
    instrument.drumKit = true;
    if (const Ff9InstrumentRow* row = rowFor(300)) {
      instrument.program = row->program;
      instrument.label = row->label;
    } else {
      instrument.label = "Drum kit";
    }
    set.instruments.push_back(std::move(instrument));
  }

  // THE KIT TABLE ITSELF, parsed records verbatim and keyed by index. FF9's kit index is the note's
  // absolute key with NO TRANSPOSE (docs/72 §4), so the index IS the key the sequence writes; the table
  // runs to the sequence block's end and the unused keys are all-zero records, kept as the source has
  // them. The census in docs/75 counts only the nonzero ones, which is why it is the independent total
  // the tests compare against.
  set.drums.reserve(song.drums.size());
  for (std::size_t i = 0; i < song.drums.size(); ++i) {
    const DrumRecord& record = song.drums[i];
    set.drums.push_back(SourceDrumRecord{static_cast<int>(i), record.art, record.relUnity,
                                         record.attack, record.sustainRate, record.sustainMode,
                                         record.releaseRate, record.attenuation, record.panReverb});
  }
  return set;
}

}  // namespace

Result<Ff9Import> importFf9(std::span<const std::uint8_t> image, std::uint32_t imageVma,
                            const Ff9ImportOptions& options) {
  Ff9Import out;
  if (image.empty()) {
    return Result<Ff9Import>{Ff9Import{}, Error{Code::TooSmall, "empty image", 0}};
  }
  if (!looksLikeFf9ImageImpl(image, imageVma)) {
    return Result<Ff9Import>{
        Ff9Import{}, Error{Code::NoSequence, "the image has no AKAO sequence+collection at the FF9 VMAs", 0}};
  }
  SongData song;
  song.branchConditionalJumps = options.branchConditionalJumps;
  if (!parseSong(image, imageVma, song)) {
    return Result<Ff9Import>{
        Ff9Import{}, Error{Code::NoSequence, "the image is an FF9 image but its sequence/collection did not parse", 0}};
  }

  Ff9ImportStats& stats = out.stats;
  // THE SONG'S DRUM KIT, record for record (index == key; the FF8 round's exposure, §68.8). The
  // conversion bakes the records that are played into programs; the table is kept because the oracle
  // audit needs `relUnity`, which is the field the real driver's drum pitch comes from and which the
  // converted FF7 articulation cannot carry.
  for (const DrumRecord& rec : song.drums) {
    Ff9DrumVoice voice;
    voice.key = static_cast<int>(out.drums.size());
    voice.art = static_cast<int>(rec.art);
    voice.relUnity = static_cast<int>(rec.relUnity);
    voice.attack = static_cast<int>(rec.attack);
    voice.sustainRate = static_cast<int>(rec.sustainRate);
    voice.sustainMode = static_cast<int>(rec.sustainMode);
    voice.releaseRate = static_cast<int>(rec.releaseRate);
    voice.attenuation = static_cast<int>(rec.attenuation);
    voice.panReverb = static_cast<int>(rec.panReverb);
    out.drums.push_back(voice);
  }
  stats.sourceTracks = song.trackCount;
  stats.maxTrackIndexSeen = song.trackCount - 1;
  stats.reverbType = song.reverbType;
  stats.sourceCollections = song.collection.present ? 1 : 0;
  stats.artStart = static_cast<int>(song.collection.startArt);
  stats.artCount = static_cast<int>(song.collection.nArts);
  if (!song.hasInstrumentSet) stats.note("the song has no instrument set (drum-kit-only or direct-art only)");
  if (song.drums.empty()) stats.note("the song has no drum kit");

  // ---- analysis: find the song loop and its pass length --------------------------------------------
  //
  // Any track's first song-loop jump names the loop's END tick, and the pass length is measured from the
  // jump target (which is usually an address in an earlier track's stream). The converted song then runs
  // intro + two passes, which is what the container's `length` tag means (docs/63 §63.7.3), so the tag
  // and the sequence end together.
  int analysisTrack = 0;
  int analysisNotes = -1;
  WalkResult analysis;
  WalkResult analysisLoop;
  int analysisLoopNotes = -1;
  for (int t = 0; t < song.trackCount; ++t) {
    const WalkResult r = walkTrack(song, t, false, std::numeric_limits<std::int32_t>::max());
    if (r.notes > analysisNotes) {
      analysisNotes = r.notes;
      analysisTrack = t;
      analysis = r;
    }
    if (r.loopFound && r.notes > analysisLoopNotes) {
      analysisLoopNotes = r.notes;
      analysisLoop = r;
    }
  }
  std::int32_t maxTick = analysis.endTick;
  if (analysisLoop.loopFound) {
    const std::int32_t pass = measurePassTicks(song, analysisLoop.firstLoopTargetAddr);
    if (pass > 0) {
      maxTick = analysisLoop.firstLoopJumpTick + pass;
    } else {
      // The target stream does not reach a backward jump on its own (a one-shot intro jump): keep the
      // single pass rather than inventing a length.
      maxTick = analysisLoop.firstLoopJumpTick;
    }
  }
  if (maxTick < 0) maxTick = 0;
  if (maxTick > kMaxTicks) maxTick = kMaxTicks;
  // THE CONTAINER'S PLAYBACK WINDOW. FF9's counted sections make the execution-order walk much longer
  // than the file's `length` tag on most documents (docs/76 §5), so when the caller supplies the tag the
  // converted span is clamped to it. The clamp is converted to ticks at the song's first tempo.
  if (options.maxSeconds > 0.0) {
    const std::uint16_t tempo = firstTempoWord(song);
    if (tempo != 0) {
      const double ticksPerSecond =
          static_cast<double>(tempo) * 48.0 / (60.0 * 218.453333);
      const auto hintTicks = static_cast<std::int32_t>(std::llround(options.maxSeconds * ticksPerSecond));
      if (hintTicks > 0 && hintTicks < maxTick) {
        stats.note("converted span clamped from " + std::to_string(maxTick) + " to " +
                   std::to_string(hintTicks) + " ticks by the container's length tag (" +
                   std::to_string(options.maxSeconds) + " s)");
        maxTick = hintTicks;
      }
    }
  }
  if (analysisLoop.loopFound) stats.note("loop: jump at tick " +
                                         std::to_string(analysisLoop.firstLoopJumpTick) + ", pass " +
                                         std::to_string(maxTick - analysisLoop.firstLoopJumpTick) +
                                         " ticks; converted as intro + two passes");

  // ---- conversion ---------------------------------------------------------------------------------
  struct ConvertedTrack {
    Track track;
    WalkResult walk;
  };
  std::vector<ConvertedTrack> converted;
  converted.reserve(static_cast<std::size_t>(song.trackCount));
  WalkResult merged;  // program table is shared across tracks
  int renumberedProgramRefs = 0;
  for (int t = 0; t < song.trackCount; ++t) {
    WalkResult walk = walkTrack(song, t, true, maxTick);
    // Merge the per-track program tables into the shared one so bank programs are global, then GLOBALISE
    // THE A1 OPERANDS (the FF8 round's §68.10 defect 1). Each track's walk numbered its programs from zero
    // in ITS OWN table (`WalkResult::programFor`), but the bank holds the merged table: when an earlier
    // track already introduced a program this track also uses, the merged index is not the local index.
    // Without this remap the second track's `0xA1` would name another track's program and play the wrong
    // sample. The remap is the same walk order in which the merge appended the programs, so it is exact by
    // construction.
    std::vector<int> remap(walk.programs.size());
    for (std::size_t local = 0; local < walk.programs.size(); ++local) {
      const ProgramSpec& spec = walk.programs[local];
      remap[local] = merged.programFor(spec.row, spec.art, spec.adsr1, spec.adsr2);
    }
    for (Event& e : walk.events) {
      if (e.opcode != 0xA1 || e.operandBytes < 1) continue;
      const int local = e.operand;
      if (local < 0 || local >= static_cast<int>(remap.size())) continue;
      const int global = remap[static_cast<std::size_t>(local)];
      if (global < 0) continue;  // the merged table hit its A1 limit; the note is already unreachable
      if (global != local) ++renumberedProgramRefs;
      e.raw[0] = static_cast<std::uint8_t>(global & 0xFF);
      e.operand = global;
    }
    out.sourceTrackPrograms.push_back(remap);
    ConvertedTrack ct;
    ct.track.events = std::move(walk.events);
    ct.track.endTick = walk.endTick;
    ct.track.reachedEnd = true;
    ct.track.loops = false;
    ct.track.voiceKind = walk.percussion ? VoiceKind::Percussion : VoiceKind::Melodic;
    ct.walk = std::move(walk);
    converted.push_back(std::move(ct));
  }

  // ---- the mapping modal's rows: INSTRUMENTS, not samples -----------------------------------------
  //
  // Every valid instrument slot is a row, whether or not the sequence selects it, because a user may
  // want to map that instrument anyway - and slot 0 is the shared global patch (strings/choir), which
  // several songs carry but never program. A representative program is synthesized for an unselected
  // slot so its play button has something to audition. Direct arts become a row each (their program is
  // created by the walk), and the drum kit is one row.
  for (int slotIndex = 0; slotIndex < 16 && song.hasInstrumentSet; ++slotIndex) {
    const Slot& slot = song.slots[static_cast<std::size_t>(slotIndex)];
    if (!slot.valid) continue;
    bool haveRow = false;
    for (const ProgramSpec& spec : merged.programs) {
      if (spec.row == slotIndex) {
        haveRow = true;
        break;
      }
    }
    if (haveRow) continue;
    const Region* region = nullptr;
    for (const Region& r : slot.regions) {
      if (currentArtFor(song, r.art) != nullptr) {
        region = &r;
        break;
      }
    }
    if (region == nullptr) continue;
    const ArtInfo& art = song.arts[static_cast<std::size_t>(region->art)];
    const auto [a1, a2] = composeMelodicAdsr(art, region, false);
    merged.libraryProgramFor(slotIndex, region->art, a1, a2);
  }
  if (!song.drums.empty()) {
    bool haveDrumRow = false;
    for (const ProgramSpec& spec : merged.programs) {
      if (spec.row == 300) {
        haveDrumRow = true;
        break;
      }
    }
    if (!haveDrumRow) {
      for (const DrumRecord& rec : song.drums) {
        if (currentArtFor(song, rec.art) == nullptr) continue;
        const ArtInfo& art = song.arts[static_cast<std::size_t>(rec.art)];
        const auto [a1, a2] = composeDrumAdsr(art, rec);
        merged.libraryProgramFor(300, rec.art, a1, a2);
        break;
      }
    }
  }
  {
    std::map<int, int> representative;
    for (std::size_t p = 0; p < merged.programs.size(); ++p) {
      representative.emplace(merged.programs[p].row, static_cast<int>(p));
    }
    for (int slotIndex = 0; slotIndex < 16; ++slotIndex) {
      const auto it = representative.find(slotIndex);
      if (it == representative.end()) continue;
      out.instrumentRows.push_back(Ff9InstrumentRow{slotIndex, it->second,
                                                    "Instrument slot " + std::to_string(slotIndex)});
    }
    for (const auto& [row, program] : representative) {
      // ROW 300 IS THE KIT, NOT A DIRECT ART. FF9's art space is 256 absolute ids, so a direct art's row
      // reaches 355; the filter used to include 300, which gave EVERY kit-bearing document a bogus
      // "Direct art 200" row carrying the kit's program in addition to the real "Drum kit" row (measured
      // 73/73 kit documents before the fix, 105/106 included). FF8's filter can stop at 228 because its
      // art space is 128; FF9 must exclude the reserved id explicitly because a direct art 200 would
      // share it - and the row table cannot tell the two apart, so the kit keeps the id.
      if (row >= 100 && row < 100 + static_cast<int>(kArtSpace) && row != 300) {
        out.instrumentRows.push_back(Ff9InstrumentRow{row, program,
                                                      "Direct art " + std::to_string(row - 100)});
      }
    }
    const auto drum = representative.find(300);
    if (drum != representative.end()) out.instrumentRows.push_back(Ff9InstrumentRow{300, drum->second, "Drum kit"});
  }

  // ---- THE SOURCE INSTRUMENT SET: the song's own tables, not the conversion's projection -------------
  //
  // Built here because it needs the parse (`song`) and the modal rows above; nothing later in the
  // conversion reads or changes it. See akako_source_instruments.h for why the import exposes both the
  // FF7-shaped programs and the source instrument set; on this path it is also the ONLY exposure of the
  // drum kit outside the synthesized programs.
  out.sourceInstruments = buildSourceInstruments(song, out.instrumentRows);

  // HOW MANY TRACKS THIS IMPORT MAY KEEP — the target model's ceiling, supplied by the caller. The static
  // FF7 target passes 24 (the option's default), which is all a one-channel-per-track driver can sound.
  // An FF9/FF8 OUTPUT target passes `kMaxModelTracks` (32) and then nothing below merges, aliases or
  // truncates: every source part survives into the model and the Player's dynamic allocator places its
  // notes on the 24 voices per note — the user's "keeping the tracks" (docs/86). Retail FF9 documents top
  // out at 32 tracks, so with this ceiling the reduction blocks below do not run at all.
  const std::size_t maxModelTracks = static_cast<std::size_t>(
      std::clamp(options.maxModelTracks, 1, kMaxModelTracks));

  // KEEP AT MOST `maxModelTracks` CHANNELS.
  //
  // Alias tracks are the first to go when there are too many: they are a duplicate voice of a part
  // another track already plays (`aliasJumps > 0`, no region/drum notes of their own). What remains is
  // either kept as-is (<= the ceiling), consolidated onto shared channels whose parts never overlap in
  // time (the user's "merge tracks with empty parts together to fit all tracks"), or, when the overlap is
  // too dense for that to fit, cut down to the busiest tracks as before.
  std::vector<int> keepOrder(converted.size());
  for (std::size_t i = 0; i < keepOrder.size(); ++i) keepOrder[i] = static_cast<int>(i);
  std::vector<bool> isAlias(converted.size(), false);
  std::size_t kept = converted.size();
  for (std::size_t i = 0; i < converted.size(); ++i) {
    const WalkResult& w = converted[i].walk;
    isAlias[i] = w.notes > 0 && w.aliasJumps > 0 && w.melodicRegionNotes == 0 && w.directArtNotes == 0 &&
                 w.drumNotes == 0;
  }

  // The parts that survive: normally one lane per source track; populated below when consolidation runs.
  struct LanePlan {
    std::vector<int> parts;
    std::int32_t lastTick = 0;
  };
  std::vector<LanePlan> lanes;
  std::size_t representedTracks = converted.size();
  if (kept > maxModelTracks) {
    std::vector<int> filtered;
    for (int idx : keepOrder) {
      if (!isAlias[static_cast<std::size_t>(idx)]) filtered.push_back(idx);
    }
    const std::size_t droppedAliases = keepOrder.size() - filtered.size();
    keepOrder = std::move(filtered);
    stats.droppedAliasTracks = static_cast<int>(droppedAliases);
    kept = keepOrder.size();
  }
  if (kept > maxModelTracks && options.mergeEmptyTracks) {
    // A PART IS "ACTIVE" WHILE ITS NOTES SOUND, not across its whole event stream. Every FF8 track
    // writes its initial volume/pan/program at tick 0 even if its first note is a minute later, so
    // spanning the events made every track look like it overlapped every other and nothing could merge.
    // Notes are the audible claim on a channel; the control events before the first note belong to that
    // part and are moved to the handoff when the part starts (see the lane builder below).
    struct Activity {
      int idx = 0;
      std::int32_t first = 0;
      std::int32_t last = 0;  // last note's END, so a sustained note's window is its sound
      int notes = 0;
    };
    std::vector<Activity> activities;
    activities.reserve(keepOrder.size());
    for (int idx : keepOrder) {
      Activity a;
      a.idx = idx;
      const auto& events = converted[static_cast<std::size_t>(idx)].track.events;
      a.first = std::numeric_limits<std::int32_t>::max();
      for (const Event& e : events) {
        if (e.category != Category::Note) continue;
        ++a.notes;
        a.first = std::min(a.first, e.tick);
        a.last = std::max(a.last, e.tick + std::max<std::int32_t>(e.duration, 1));
      }
      if (a.notes == 0) {
        ++stats.droppedEmptyTracks;  // no notes: nothing to hear, so nothing to merge
        continue;
      }
      activities.push_back(a);
    }
    std::sort(activities.begin(), activities.end(), [](const Activity& a, const Activity& b) {
      if (a.first != b.first) return a.first < b.first;
      return a.idx < b.idx;
    });
    std::vector<LanePlan> plan;
    bool fit = true;
    for (const Activity& a : activities) {
      int best = -1;
      for (std::size_t l = 0; l < plan.size(); ++l) {
        // STRICTLY before: two parts touching at the same tick would share the channel for that tick and
        // one note would steal the other's voice. The handoff reset is also written at the boundary tick,
        // so a shared tick would reorder the previous part's last event and the reset.
        if (plan[l].lastTick < a.first && (best < 0 || plan[l].lastTick > plan[best].lastTick)) best = static_cast<int>(l);
      }
      if (best >= 0) {
        plan[static_cast<std::size_t>(best)].parts.push_back(a.idx);
        plan[static_cast<std::size_t>(best)].lastTick = a.last;
      } else if (plan.size() < maxModelTracks) {
        LanePlan lane;
        lane.parts.push_back(a.idx);
        lane.lastTick = a.last;
        plan.push_back(std::move(lane));
      } else {
        fit = false;
        break;
      }
    }
    if (fit) {
      lanes = std::move(plan);
      std::size_t represented = 0;
      for (const LanePlan& lane : lanes) represented += lane.parts.size();
      representedTracks = represented;
      stats.mergedLanes = static_cast<int>(lanes.size());
      stats.mergedTracks = static_cast<int>(represented - lanes.size());
      keepOrder.clear();  // lanes are the output plan
    } else {
      stats.mergeFailed = true;
      // How many channels the note overlap actually needs, so the report can say whether the song is
      // merely close (25-26 lanes) or genuinely beyond a static layout.
      std::vector<std::int32_t> laneEnds;
      for (const Activity& a : activities) {
        int best = -1;
        for (std::size_t l = 0; l < laneEnds.size(); ++l) {
          if (laneEnds[l] < a.first && (best < 0 || laneEnds[l] > laneEnds[static_cast<std::size_t>(best)])) {
            best = static_cast<int>(l);
          }
        }
        if (best >= 0) {
          laneEnds[static_cast<std::size_t>(best)] = a.last;
        } else {
          laneEnds.push_back(a.last);
        }
      }
      stats.note("track consolidation needs " + std::to_string(laneEnds.size()) +
                 " channels for non-overlapping parts; keeping the 24 busiest tracks");
      keepOrder = std::vector<int>();  // rebuilt below by the fallback
      for (std::size_t i = 0; i < converted.size(); ++i) {
        if (!isAlias[i]) keepOrder.push_back(static_cast<int>(i));
      }
    }
  }
  if (lanes.empty() && kept > maxModelTracks) {
    // The overlap graph needed more channels than the target model has: keep the tracks with the most
    // notes, in original order, and say so in the ledger.
    std::vector<std::pair<int, int>> byNotes;  // (notecount, index)
    for (int idx : keepOrder) {
      int notes = 0;
      for (const Event& e : converted[static_cast<std::size_t>(idx)].track.events) {
        if (e.category == Category::Note) ++notes;
      }
      byNotes.emplace_back(notes, idx);
    }
    std::sort(byNotes.begin(), byNotes.end(), [](const auto& a, const auto& b) {
      if (a.first != b.first) return a.first > b.first;
      return a.second < b.second;
    });
    byNotes.resize(maxModelTracks);
    std::vector<int> keptIdx;
    for (const auto& [notes, idx] : byNotes) {
      (void)notes;
      keptIdx.push_back(idx);
    }
    std::sort(keptIdx.begin(), keptIdx.end());
    keepOrder = std::move(keptIdx);
    representedTracks = keepOrder.size();
    stats.mergedTracks = 0;
    stats.mergedLanes = 0;
  }
  if (lanes.empty()) representedTracks = keepOrder.size();
  kept = lanes.empty() ? keepOrder.size() : lanes.size();
  stats.keptTracks = static_cast<int>(kept);
  stats.droppedTracks = song.trackCount - static_cast<int>(representedTracks);

  // ---- build the bank from the merged program table -----------------------------------------------
  out.bank = buildBank(song, merged, out.samples);
  stats.programs = static_cast<int>(merged.programs.size());
  out.programArtIds.reserve(merged.programs.size());
  for (const ProgramSpec& spec : merged.programs) {
    out.programArtIds.push_back(spec.art);
  }

  stats.articulations = stats.programs;
  stats.sampleBytes = static_cast<int>(out.bank.samples.size());
  // Every real sample of the song's one collection is in the bank now (filler arts alias an earlier
  // sample, so unique offsets are the count of actual samples).
  {
    std::vector<std::uint32_t> used;
    for (std::uint32_t i = 0; i < song.collection.nArts; ++i) {
      const std::uint32_t id = song.collection.startArt + i;
      if (id >= kArtSpace) break;
      const ArtInfo& art = song.arts[static_cast<std::size_t>(id)];
      if (art.valid) used.push_back(art.sampleRel);
    }
    std::sort(used.begin(), used.end());
    used.erase(std::unique(used.begin(), used.end()), used.end());
    stats.samples = static_cast<int>(used.size());
  }
  out.programRow.reserve(merged.programs.size());
  for (const ProgramSpec& spec : merged.programs) out.programRow.push_back(spec.row);

  // ---- output sequence ---------------------------------------------------------------------------
  Sequence& seq = out.sequence;
  seq.offset = song.layout.seq;
  seq.vma = imageVma + song.layout.seq;
  // THE SEQUENCE ID IS 1, NOT 0 (the FF8 round's §68.9 finding, measured again on FF9). The source id
  // is deliberately not carried: the player special-cases id 82 as One-Winged Angel and an FF9 sequence
  // whose id happens to be 82 would get the FF7 choir override applied to this bank. But the real FF7
  // driver treats sequence id 0 as "no sequence": a converted FF9 export with id 0 ran the FF7 driver
  // and keyed only the register-reset voices (measured on 105: 2 key-ons, 0 voices in ENVX over 15 s),
  // while the same file with id 1 keys the song. 1 avoids both.
  seq.id = 1;
  stats.note("source sequence id " + std::to_string(song.id) + " (not carried: the player reserves id 82)");
  seq.size = 0;
  seq.reverbType = song.reverbType;
  seq.trackBits = kept >= 32 ? 0xFFFFFFFFu : ((1u << static_cast<unsigned>(kept)) - 1u);
  seq.ppqn = 48;
  seq.driver = SourceDriver::Akao;
  seq.length = 0;
  seq.noteCount = 0;
  // BUILD THE OUTPUT TRACKS. With consolidation, a lane's parts are copied into one track in time order
  // with the handoff reset written before each new part; without it, one source track per output track.
  std::vector<Track> outputTracks;
  outputTracks.reserve(lanes.empty() ? keepOrder.size() : lanes.size());
  if (!lanes.empty()) {
    for (const LanePlan& lane : lanes) {
      Track track;
      bool anyMelodic = false;
      bool anyPercussion = false;
      for (std::size_t k = 0; k < lane.parts.size(); ++k) {
        const Track& part = converted[static_cast<std::size_t>(lane.parts[k])].track;
        std::int32_t partFirstNote = std::numeric_limits<std::int32_t>::max();
        for (const Event& e : part.events) {
          if (e.category != Category::Note) continue;
          partFirstNote = std::min(partFirstNote, e.tick);
        }
        if (partFirstNote == std::numeric_limits<std::int32_t>::max()) continue;
        // The next part's first note bounds this part's tail: state written after the next part has
        // started belongs to the next part, not to a stale register write from this one.
        std::int32_t tailLimit = std::numeric_limits<std::int32_t>::max();
        if (k + 1 < lane.parts.size()) {
          for (const Event& e : converted[static_cast<std::size_t>(lane.parts[k + 1])].track.events) {
            if (e.category == Category::Note) tailLimit = std::min(tailLimit, e.tick);
          }
        }
        const std::int32_t handoff = partFirstNote;
        if (k > 0) {
          // A reset FIRST, then this part's setup: its initial volume/pan/LFO/program writes are moved
          // to the handoff so they configure this part instead of leaking onto the previous one.
          appendHandoffReset(track.events, handoff);
        }
        for (const Event& e : part.events) {
          const bool global = e.opcode == 0xE8 || e.opcode == 0xFD || e.opcode == 0xFE;
          Event copy = e;
          if (!global && e.tick < partFirstNote) {
            copy.tick = handoff;
          } else if (!global && e.tick >= tailLimit) {
            continue;
          }
          track.events.push_back(std::move(copy));
        }
        if (part.voiceKind == VoiceKind::Percussion) {
          anyPercussion = true;
        } else {
          anyMelodic = true;
        }
      }
      std::stable_sort(track.events.begin(), track.events.end(),
                       [](const Event& a, const Event& b) { return a.tick < b.tick; });
      for (std::size_t i = 0; i < track.events.size(); ++i) {
        track.events[i].offset = static_cast<std::uint32_t>(i);
      }
      track.voiceKind = (anyPercussion && !anyMelodic) ? VoiceKind::Percussion : VoiceKind::Melodic;
      outputTracks.push_back(std::move(track));
    }
  } else {
    for (int idx : keepOrder) {
      outputTracks.push_back(std::move(converted[static_cast<std::size_t>(idx)].track));
    }
  }
  seq.tracks.clear();
  for (Track& track : outputTracks) {
    if (track.events.empty()) continue;
    // A track always ends with END so the player/timeline walkers terminate cleanly. The end tick is
    // the last event's tick (the linear conversion has no loop marker).
    Event end;
    end.tick = track.events.back().tick + 1;  // one tick past the last sounding event
    end.opcode = 0xA0;
    end.category = Category::End;
    end.mnemonic = "End";
    end.offset = static_cast<std::uint32_t>(track.events.size());
    track.events.push_back(end);
    track.endTick = end.tick;
    track.reachedEnd = true;
    for (const Event& e : track.events) {
      if (e.category == Category::Note) ++seq.noteCount;
    }
    seq.tracks.push_back(std::move(track));
  }
  // THE HEADER MASK DESCRIBES THE TRACKS THAT EXIST, not the source count it was seeded from: the empty
  // filter above can remove a part that carried no events at all, and a mask naming more tracks than the
  // model holds makes the model inconsistent for every consumer that derives a count from it (the V3
  // writer derives its own, but `toText`, the FF7 encoder's checks and the MCP snapshot read this one).
  seq.trackBits = seq.tracks.empty()
                      ? 0u
                      : (seq.tracks.size() >= 32
                             ? 0xFFFFFFFFu
                             : ((std::uint32_t{1} << seq.tracks.size()) - 1u));
  // THE CONVERTED SONG MUST CARRY THE SONG'S TEMPO EVEN WHEN THE TRACK THAT STATED IT WAS DROPPED.
  //
  // FF9 songs state their tempo with an `FE 00` on a conductor-ish track, and the conversion emits it as
  // the FF7 driver's `0xE8`. On a document whose tracks cannot fit 24 channels, the fallback keeps the
  // busiest tracks: measured on `413 Place of Memory` AFTER the counted-loop fix, the only `FE 00` lives
  // on source track 0 (34 notes), which no longer makes the top 24 - so the converted sequence had no
  // tempo event at all and played at the model's default period (measured converted span 200.1 s against
  // the file's 217 s `length` tag). Tempo is a GLOBAL stream fact in an AKAO sequence, not a property of
  // one part, so when no kept track states it the song's first tempo is written on the first output
  // track at tick 0. The converted span then matches the tag again and `sequenceSeconds` agrees with the
  // window the file declares.
  {
    bool anyTempo = false;
    for (const Track& track : seq.tracks) {
      for (const Event& e : track.events) {
        if (e.opcode == 0xE8) {
          anyTempo = true;
          break;
        }
      }
      if (anyTempo) break;
    }
    if (!anyTempo && !seq.tracks.empty()) {
      const std::uint16_t tempo = ff7TempoPeriodForFf9(firstTempoWord(song));
      if (tempo != 0) {
        Event tempoEvent;
        tempoEvent.tick = 0;
        tempoEvent.opcode = 0xE8;
        tempoEvent.category = Category::Control;
        tempoEvent.mnemonic = "Tempo";
        tempoEvent.raw[0] = static_cast<std::uint8_t>(tempo & 0xFF);
        tempoEvent.raw[1] = static_cast<std::uint8_t>(tempo >> 8);
        tempoEvent.operandBytes = 2;
        tempoEvent.operand = tempo;
        Track& first = seq.tracks.front();
        first.events.insert(first.events.begin(), tempoEvent);
        for (std::size_t i = 0; i < first.events.size(); ++i) {
          first.events[i].offset = static_cast<std::uint32_t>(i);
        }
        stats.note("the source track that stated the tempo was dropped; its first tempo (" +
                   std::to_string(tempo) + ") is written on the first output track");
      }
    }
  }
  stats.notes = static_cast<int>(seq.noteCount);
  stats.keptTracks = static_cast<int>(seq.tracks.size());
  for (const auto& ct : converted) {
    stats.sourceEvents += ct.walk.eventsWalked;
    stats.ties += ct.walk.ties;
    stats.rests += ct.walk.rests;
    stats.aliasJumps += ct.walk.aliasJumps;
    stats.loopPasses += ct.walk.loopPasses;
    stats.regionMisses += ct.walk.regionMisses;
    stats.melodicRegionNotes += ct.walk.melodicRegionNotes;
    stats.directArtNotes += ct.walk.directArtNotes;
    stats.drumNotes += ct.walk.drumNotes;
    stats.programSwitches += ct.walk.programSwitches;
    stats.tempoEvents += ct.walk.tempoEvents;
    stats.malformedRegions += ct.walk.malformed;
    stats.droppedCommandEvents += ct.walk.droppedCommandEvents;
    stats.droppedDrumControl += ct.walk.droppedDrumControl;
    stats.conditionalJumps += ct.walk.conditionalJumps;
    // THE INSTRUMENT DEFAULTS THE CONVERSION BAKED (docs/79 option A), counted per effect.
    stats.bakedVolumeEvents += ct.walk.baked.volumeEvents;
    stats.bakedPanEvents += ct.walk.baked.panEvents;
    stats.bakedReverbEvents += ct.walk.baked.reverbEvents;
    stats.bakedEnvelopeEvents += ct.walk.baked.envelopeEvents;
  }
  if (stats.conditionalJumps > 0) {
    seq.markers.push_back(SequenceMarker{0, "Phase 1", "Darkness of Eternity"});
    seq.markers.push_back(SequenceMarker{5760, "Phase 2", "Grand Cross"});
  }
  for (const auto& track : seq.tracks) stats.emittedEvents += static_cast<int>(track.events.size());
  // The status length: integrate the emitted tempo map up to the last event tick. The player keeps its
  // own exact map; this figure is for the report and the tests. It must integrate, not take the first
  // period it meets: FF9 songs change tempo (258 tempo events over 108 documents), and reading one value
  // as the whole song's tempo produced a 16 % error on `120 Memories of That Day` in the first draft.
  {
    std::vector<std::pair<std::int32_t, std::uint16_t>> tempo;
    std::int32_t endTick = 0;
    for (const Track& track : seq.tracks) {
      for (const Event& e : track.events) {
        endTick = std::max(endTick, e.tick);
        if (e.opcode == 0xE8 && e.operandBytes >= 2) {
          tempo.emplace_back(e.tick, static_cast<std::uint16_t>(e.raw[0] | (e.raw[1] << 8)));
        }
      }
    }
    std::sort(tempo.begin(), tempo.end());
    tempo.erase(std::unique(tempo.begin(), tempo.end(),
                            [](const auto& a, const auto& b) { return a.first == b.first; }),
                tempo.end());
    auto periodAt = [&](std::int32_t tick) -> std::uint16_t {
      std::uint16_t period = 0x4444;
      for (const auto& [at, value] : tempo) {
        if (at > tick) break;
        period = value;
      }
      return period;
    };
    double seconds = 0.0;
    std::int32_t previous = 0;
    for (const auto& [at, value] : tempo) {
      (void)value;
      if (at > endTick) break;
      if (at > previous) {
        const double perTick =
            60.0 * 214.998204 / (static_cast<double>(periodAt(previous)) * 48.0);
        seconds += static_cast<double>(at - previous) * perTick;
        previous = at;
      }
    }
    if (endTick > previous) {
      const double perTick = 60.0 * 214.998204 / (static_cast<double>(periodAt(previous)) * 48.0);
      seconds += static_cast<double>(endTick - previous) * perTick;
    }
    stats.sequenceSeconds = seconds;
  }

  if (stats.droppedTracks > 0) {
    stats.note("dropped " + std::to_string(stats.droppedTracks) +
               " source track(s) beyond the target's " + std::to_string(maxModelTracks) + " channels" +
               (stats.droppedAliasTracks > 0
                    ? " (including " + std::to_string(stats.droppedAliasTracks) + " alias track(s))"
                    : std::string()));
  }
  if (stats.drumNotes > 0) {
    stats.note("drum notes are baked as programs: " + std::to_string(stats.drumNotes));
  }
  if (stats.aliasJumps > 0) {
    stats.note("inlined " + std::to_string(stats.aliasJumps) + " alias jump(s)");
  }
  if (stats.programSwitches > 0) {
    stats.note("baked " + std::to_string(stats.programSwitches) + " program change(s) from key splits");
  }
  if (stats.bakedVolumeEvents + stats.bakedPanEvents + stats.bakedReverbEvents +
          stats.bakedEnvelopeEvents >
      0) {
    // docs/79 section 79.7.2 option A: the FF7 model has no instrument-level home for these, so they are
    // written into the converted stream at the notes they apply to.
    stats.note("baked instrument defaults into the stream: " + std::to_string(stats.bakedVolumeEvents) +
               " volume, " + std::to_string(stats.bakedPanEvents) + " pan, " +
               std::to_string(stats.bakedReverbEvents) + " reverb, " +
               std::to_string(stats.bakedEnvelopeEvents) + " envelope event(s)");
  }
  if (renumberedProgramRefs > 0) {
    stats.note("globalised " + std::to_string(renumberedProgramRefs) +
               " track-local program reference(s) to the shared bank program table");
  }
  if (stats.regionMisses > 0) {
    stats.note("keys with no matching region: " + std::to_string(stats.regionMisses));
  }
  if (stats.droppedCommandEvents > 0) {
    stats.note("dropped " + std::to_string(stats.droppedCommandEvents) + " command event(s) with no FF7 equivalent");
  }
  if (stats.loopPasses > 0) {
    stats.note("expanded " + std::to_string(stats.loopPasses) + " counted loop pass(es)");
  }
  stats.note("song loop unrolled to one intro + two passes, then left linear");
  seq.diagnostics = stats.diagnostics;

  if (seq.tracks.empty()) {
    return Result<Ff9Import>{
        Ff9Import{}, Error{Code::EventLimit, "the FF9 song produced no playable tracks", 0}};
  }
  return Result<Ff9Import>{std::move(out), Error{}};
}

// ---------------------------------------------------------------------------------------------------
// The sound-library census (docs/75)
// ---------------------------------------------------------------------------------------------------

Result<Ff9SampleCensus> censusFf9Document(std::span<const std::uint8_t> image, std::uint32_t imageVma) {
  Ff9SampleCensus out;
  if (image.empty()) {
    return Result<Ff9SampleCensus>{Ff9SampleCensus{}, Error{Code::TooSmall, "empty image", 0}};
  }
  if (!looksLikeFf9ImageImpl(image, imageVma)) {
    return Result<Ff9SampleCensus>{
        Ff9SampleCensus{}, Error{Code::NoSequence, "the image has no AKAO sequence+collection at the FF9 VMAs", 0}};
  }
  SongData song;
  if (!parseSong(image, imageVma, song)) {
    return Result<Ff9SampleCensus>{
        Ff9SampleCensus{}, Error{Code::NoSequence, "the image is an FF9 image but its sequence/collection did not parse", 0}};
  }
  out.artStart = static_cast<int>(song.collection.startArt);
  out.artCount = static_cast<int>(song.collection.nArts);
  out.sampleBytes = song.collection.sampleSize;
  // Only real records count: a kit's table is as long as the sequence block leaves room for, and unused
  // keys are all-zero records (docs/72 §4).
  for (const DrumRecord& rec : song.drums) {
    if (rec.art != 0 || rec.relUnity != 0 || rec.attack != 0 || rec.sustainRate != 0 ||
        rec.sustainMode != 0 || rec.releaseRate != 0 || rec.attenuation != 0 || rec.panReverb != 0) {
      ++out.drumRecords;
    }
  }

  // Instrument regions: the same parse the converter uses, counted for the census.
  for (int slot = 0; slot < 16 && song.hasInstrumentSet; ++slot) {
    out.regions += static_cast<int>(song.slots[static_cast<std::size_t>(slot)].regions.size());
  }

  // Samples: every distinct art start of the collection, hashed by CONTENT (never by offset - two
  // documents can place different bytes at the same offset, docs/75 §3).
  std::vector<std::uint32_t> starts;
  starts.reserve(song.collection.nArts);
  for (std::uint32_t i = 0; i < song.collection.nArts; ++i) {
    const std::uint32_t id = song.collection.startArt + i;
    if (id >= kArtSpace) break;
    const ArtInfo& art = song.arts[static_cast<std::size_t>(id)];
    if (art.valid && art.sampleRel < song.collection.sampleSize) starts.push_back(art.sampleRel);
  }
  std::sort(starts.begin(), starts.end());
  starts.erase(std::unique(starts.begin(), starts.end()), starts.end());
  out.sampleStarts = static_cast<int>(starts.size());
  for (std::size_t i = 0; i < starts.size(); ++i) {
    const std::uint32_t start = starts[i];
    const std::uint32_t end = i + 1 < starts.size() ? starts[i + 1] : song.collection.sampleSize;
    if (end <= start) continue;
    const auto payload =
        song.image.spanAt(song.image.vma + song.collection.sampleDataOffset + start, end - start);
    if (payload.size() != end - start) continue;
    const auto digest = base::Sha256::hexOf(payload);
    // The first 16 hex digits are enough for a deterministic census; the field is documented as such.
    std::uint64_t hash = 0;
    for (int nibble = 0; nibble < 16; ++nibble) {
      const char c = digest[static_cast<std::size_t>(nibble)];
      const unsigned value = static_cast<unsigned>(c >= '0' && c <= '9' ? c - '0' : (c | 0x20) - 'a' + 10);
      hash = (hash << 4) | value;
    }
    out.samples.emplace_back(hash, static_cast<std::uint32_t>(payload.size()));
  }
  return Result<Ff9SampleCensus>{std::move(out), Error{}};
}

}  // namespace akseq::codec::akao
