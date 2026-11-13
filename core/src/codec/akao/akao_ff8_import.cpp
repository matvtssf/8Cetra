// Akao Sequencer — FF8 (AKAO VERSION_3_1) INPUT DRIVER.
//
// The header states the contract; this file is the byte-level conversion. Reading order:
//   1. Image/table access      — the driver's own length tables are read from the base image.
//   2. Overlay and sequence    — descriptor, header, tracks, instrument sets, drum kit.
//   3. Collections and arts     — the three resident sample collections and the 0..127 art table.
//   4. Program synthesis        — baked (articulation, composed envelope) programs for the player.
//   5. The walk                 — an execution-order walk per track: loops expanded, forward jumps
//                                 followed, alias jumps inlined, the song loop unrolled twice.
//   6. Bank and sequence output — one contiguous SPU sample image, one FF7 articulation per program.
//
// Every step is bounded and every loss is counted in Ff8ImportStats. Nothing here guesses: a field that
// is not understood stops that track with a diagnostic rather than inventing an operand width.

#include "akseq/codec/akao/akao_ff8_import.h"

#include "akseq/codec/akao/akao_instrument_bake.h"  // the per-note instrument-effect bake (docs/79 option A)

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
// 1. Image and driver tables
// ---------------------------------------------------------------------------------------------------

constexpr std::uint32_t kFf8BaseTextVma = 0x80010000;
constexpr std::uint32_t kFf8OverlayVma = 0x80100000;
constexpr std::uint32_t kSharedColl0Vma = 0x800C0000;
constexpr std::uint32_t kSharedColl5Vma = 0x800D0000;
constexpr std::uint32_t kDriverLengthTableVma = 0x800516F8;  // 96 bytes, opcode 0xA0..0xFF
constexpr std::uint32_t kDriverFeWidthTableVma = 0x80051758; // 32 bytes, FE sub-op payload widths
constexpr std::uint32_t kDriverDeltaTableVma = 0x800517D8;  // 11 u16 note lengths

constexpr int kMaxTracks = 24;       // the player's 24 voices, one static channel per track
constexpr int kMaxPrograms = 256;    // A1 operands are one byte, so note-addressed programs stop there
constexpr int kMaxEventsPerTrack = 120000;
constexpr int kMaxLibraryPrograms = 4096;  // bank capacity beyond the A1 byte, for mapping/library rows
constexpr std::int32_t kMaxTicks = 400000;
// Above 0x1400: the Player uploads its six preview waveforms at 0x1000..0x13FF before the real bank.
constexpr std::uint32_t kBankSpuBase = 0x2000;
constexpr std::size_t kMaxBankBytes = 0x70000;  // leave room for the reverb work area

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

// A song's overlay in image offsets (not VMAs): the parser addresses everything through these, which
// is what makes it immune to the 0x800 PS-X EXE header confusion the FF7 path already paid for.
struct Overlay {
  std::uint32_t base = 0;        // image index of overlay VMA 0x80100000
  std::uint32_t seq = 0;         // image index of the sequence block
  std::uint32_t seqSize = 0;
  std::uint32_t coll = 0;        // image index of the song collection
  std::uint32_t collSize = 0;
};

// The driver's operand-length tables, read out of the base image. These are the same tables the FF8
// executor itself uses, so a wrong width here would fail the walk rather than silently misparse.
struct DriverTables {
  std::span<const std::uint8_t> length;   // 96 bytes: opcode 0xA0..0xFF, total bytes including opcode
  std::span<const std::uint8_t> feWidth;  // 32 bytes: FE payload bytes after FE+sub
  std::array<std::uint16_t, 11> delta = kDeltaTimeTable;
  bool ok = false;

  [[nodiscard]] int commandLength(std::uint8_t op) const noexcept {
    const int i = static_cast<int>(op) - 0xA0;
    if (i < 0 || i >= 96 || i >= static_cast<int>(length.size())) return 0;
    return length[static_cast<std::size_t>(i)];
  }
  [[nodiscard]] int fePayloadLength(std::uint8_t sub) const noexcept {
    if (sub >= feWidth.size()) return 0;
    return feWidth[sub];
  }
};

bool readDriverTables(const Image& image, DriverTables& out) {
  out.length = image.spanAt(kDriverLengthTableVma, 96);
  out.feWidth = image.spanAt(kDriverFeWidthTableVma, 32);
  const auto deltaBytes = image.spanAt(kDriverDeltaTableVma, 22);
  out.ok = !out.length.empty() && !out.feWidth.empty() && deltaBytes.size() == 22;
  if (!out.ok) return false;
  for (std::size_t i = 0; i < out.delta.size(); ++i) out.delta[i] = le16(deltaBytes.data() + i * 2);
  return true;
}

// The container the PSF loader actually hands the importer. `looksLikeFf8Image` is deliberately about
// the boot patch's own name rather than the image size: the four merged Celebration documents carry the
// same base program, and the size differs between a library-resolved and a self-contained image.
constexpr std::string_view kFf8MarkerA = "FF8PATCH.EXE";
constexpr std::string_view kFf8MarkerB = "Final Fantasy 8 psf driver";

bool containsText(std::span<const std::uint8_t> image, std::string_view text) {
  if (text.empty() || image.size() < text.size()) return false;
  const auto* begin = image.data();
  const auto* end = begin + image.size();
  const auto* found = std::search(begin, end, text.begin(), text.end());
  return found != end;
}

// ---------------------------------------------------------------------------------------------------
// 2. Overlay, sequence header, instruments, drums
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
  Overlay overlay;
  std::uint16_t id = 0;
  std::uint16_t reverbType = 0;
  std::uint32_t trackBits = 0;
  int trackCount = 0;
  std::vector<std::uint32_t> trackAddr;  // image offsets
  std::vector<Slot> slots;               // 16 slots, empty when the song has no instrument set
  bool hasInstrumentSet = false;
  std::vector<DrumRecord> drums;
  Collection collections[3];  // 0 = shared id 0, 1 = shared id 5, 2 = song
  std::array<ArtInfo, 128> arts{};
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
  const std::uint32_t seq = song.overlay.seq;  // image index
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
  if (song.trackCount > static_cast<int>(song.overlay.seqSize / 2)) return false;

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

  // Drum set: records run from `seq + 0x34 + value` to the song collection, minus a 4-byte zero pad.
  const std::uint32_t drumRel = img.u32Off(seq + 0x34);
  if (drumRel != 0) {
    const std::uint32_t drum = seq + 0x34 + drumRel;
    if (drum >= song.overlay.coll) {
      song.drums.clear();
    } else if (song.overlay.coll > drum + 4) {
      const std::uint32_t bytes = song.overlay.coll - drum - 4;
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
  const std::uint32_t seqLimit = seq + 4 + blockSize;
  for (int t = 0; t < song.trackCount; ++t) {
    const std::uint32_t slotAddr = table + static_cast<std::uint32_t>(t) * 2;
    const std::uint16_t rel = img.u16Off(slotAddr);
    const std::uint32_t target = slotAddr + rel;
    if (target < seq + 0x40 || target >= seqLimit) return false;
    song.trackAddr.push_back(target);
  }
  // Track streams are NOT guaranteed to be in pointer order: the merged Celebration documents store
  // them out of order (docs/62 A.2). Only the bounds are a contract.
  return true;
}

bool parseCollection(SongData& song, int which, std::uint32_t imageOffset) {
  const Image& img = song.image;
  Collection c;
  if (!img.contains(img.vma + imageOffset, 0x40)) return false;
  if (std::memcmp(img.at(img.vma + imageOffset), "AKAO", 4) != 0) return false;
  c.present = true;
  c.imageOffset = imageOffset;
  c.spuDest = img.u32(img.vma + imageOffset + 0x10);
  c.sampleSize = img.u32(img.vma + imageOffset + 0x14);
  c.startArt = img.u32(img.vma + imageOffset + 0x18);
  c.nArts = img.u32(img.vma + imageOffset + 0x1C);
  c.artTableOffset = imageOffset + 0x40;
  c.sampleDataOffset = imageOffset + 0x40 + c.nArts * 0x10;
  if (c.nArts == 0 || c.nArts > 256) return false;
  if (!img.contains(img.vma + c.sampleDataOffset, c.sampleSize)) return false;
  song.collections[which] = c;
  for (std::uint32_t i = 0; i < c.nArts; ++i) {
    const std::uint32_t id = c.startArt + i;
    if (id >= 128) break;
    const std::uint32_t at = c.artTableOffset + i * 0x10;
    const auto* p = img.at(img.vma + at);
    if (p == nullptr) break;
    ArtInfo a;
    a.valid = true;
    a.collection = which;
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
  if (!readDriverTables(song.image, song.tables)) return false;

  // The overlay is at VMA 0x80100000 whether the container is a .minipsf (base + overlay) or one of the
  // four merged documents (the same program, flattened). Both flatten to an image starting at the base.
  if (imageVma > kFf8OverlayVma) return false;
  const std::uint32_t overlayOff = kFf8OverlayVma - imageVma;
  if (!song.image.contains(kFf8OverlayVma, 0x40)) return false;
  const auto* ov = song.image.at(kFf8OverlayVma);
  const std::uint32_t d0 = le32(ov);
  const std::uint32_t d1 = le32(ov + 4);
  const std::uint32_t d2 = le32(ov + 8);
  const std::uint32_t d3 = le32(ov + 12);
  const std::uint32_t d4 = le32(ov + 16);
  if (d0 != 2) return false;
  if (d1 != 0x14) return false;  // every measured overlay uses descriptor[1] = 0x14
  if (d2 < 0x44) return false;
  if (d3 < d1 + d2) return false;
  if (d4 < 0x40) return false;
  song.overlay = Overlay{overlayOff, overlayOff + d1, d2, overlayOff + d3, d4};
  if (!song.image.contains(kFf8OverlayVma + d3, d4)) return false;

  if (!parseHeader(song)) return false;

  // THE LOAD ORDER, because later collections overwrite earlier ones in the driver's art table: shared
  // id 0 first, then shared id 5, then the SONG collection last. Parsing them in this order makes the
  // 0..127 art space match what the driver holds (0..31 from id 0, 32..63 from id 5, 64.. from the song).
  // The first version parsed the song first and then let shared id 0's 256 (filler) records overwrite the
  // song's 64..127 arts - every song's regions then pointed at one shared filler sample.
  //
  // The two shared collections live in the base program and are optional here, so a deliberately minimal
  // test image still parses; a song that references their arts then reports unresolved arts.
  parseCollection(song, 0, kSharedColl0Vma - imageVma);
  parseCollection(song, 1, kSharedColl5Vma - imageVma);
  return parseCollection(song, 2, song.overlay.coll);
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

  // 0xFE: the global-command sub-opcode space. It sits OUTSIDE 0xA0..0xE0, which is why this branch
  // must come before the command block — the first version let it fall through to the generic end.
  if (op == 0xFE) {
    e.kind = Kind::Fe;
    if (!img.containsOff(addr, 2)) return e;
    e.sub = img.u8Off(addr + 1);
    // THE TABLE IS 1 + PAYLOAD, not payload: FE 00's entry is 3 and the event is `FE 00 lo hi`
    // (4 bytes). A 0 entry is one of the scanner-special sub-ops; the walker names the jump/loop ones
    // and the rest keep a known width from the handler (docs/64 §4.4 printed the same table values).
    int total = 0;
    switch (e.sub) {
      case 0x06: total = 4; break;  // unconditional jump: s16
      case 0x07: total = 5; break;  // conditional jump: condition + s16
      case 0x08: total = 5; break;  // loop branch: count + s16
      case 0x09: total = 5; break;  // loop break: count + s16
      case 0x12: total = 4; break;  // volume fade: length + target
      case 0x13:
      case 0x1F: total = 2; break;  // end aliases
      case 0x17: total = 3; break;  // pan offset set (unused)
      default: {
        const int width = song.tables.fePayloadLength(e.sub);  // 1 + payload
        total = width > 0 ? 1 + width : 2;
        break;
      }
    }
    e.length = static_cast<std::uint8_t>(std::min(total, 8));
    if (e.length > 2) {
      e.operandBytes = static_cast<std::uint8_t>(e.length - 2);
      for (int i = 0; i < e.operandBytes && i < 5; ++i) {
        e.payload[static_cast<std::size_t>(i)] = img.u8Off(addr + 2 + static_cast<std::uint32_t>(i));
      }
    }
    return e;
  }

  // 0xA0..0xE0: FF7's command block plus FF8's 0xD0..0xE0 extensions. (0xE1..0xFF dispatch to the
  // driver's generic end handler.)
  if (op <= 0xE0) {
    if (op == 0xA0) {
      e.kind = Kind::End;
      e.length = 1;
      return e;
    }
    e.kind = Kind::Command;
    int len = song.tables.commandLength(op);
    // The length table marks scanner-special opcodes with 0. The ones this walker meets are the loop
    // and no-op families; every other opcode's width is authoritative.
    if (len == 0) {
      switch (op) {
        case 0xC9: len = 2; break;  // count byte
        case 0xCA: len = 1; break;
        case 0xCB: len = 1; break;
        case 0xCC: len = 1; break;
        case 0xCD: len = 1; break;
        case 0xD0: len = 1; break;
        case 0xD1: len = 1; break;
        case 0xDA: len = 2; break;
        case 0xDB: len = 1; break;
        case 0xD2: len = 2; break;
        case 0xD3: len = 2; break;
        case 0xDC: len = 2; break;
        case 0xDD: len = 2; break;
        case 0xDE: len = 2; break;
        case 0xDF: len = 2; break;
        default: len = 1; break;
      }
    }
    e.length = static_cast<std::uint8_t>(std::max(1, len));
    if (e.length > 1) pay(e.length - 1);
    return e;
  }

  // 0xE1..0xFF outside the FE space dispatch to the driver's generic end handler; the retail set only
  // uses 0xFF as a rewritten 0xCA, which the walker treats as an end for conversion purposes.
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
  if (artId < 0 || artId >= 128) return nullptr;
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
  // DIRECT ARTICULATION: THE ENVELOPE IS THE ART RECORD, BOTH WORDS. There is no region to compose, so the
  // driver plays the art's own ADSR1/ADSR2 unchanged (docs/62 §9.6; the trace confirms it - 106's direct
  // arts show their raw art bytes, e.g. ADSR2 0x5FC7). The first version returned
  // `(art.adsr2 & 0x2000) | (art.adsr2 & 0x20)` here - only the two bits the region path re-applies - so
  // every direct-art program got sustainRate 0 / sustainMode 0 / releaseRate 0: a note that never decays
  // or releases. That was 106's whole melodic layer (1,330 direct-art notes), and the exported bank's
  // records showed it (fields 0,15,15,0,0,0,0,0 where the art says 0,15,15,127,7,0,3,0).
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
  bool percussion = false;
  bool loopFound = false;
  std::int32_t firstLoopJumpTick = 0;
  std::int32_t firstLoopTargetTick = 0;
  std::uint32_t firstLoopTargetAddr = 0;
  // WHAT THE PER-NOTE INSTRUMENT-EFFECT BAKE WROTE on this track. The FF7 model has no instrument-level
  // home for an FF8 drum record's attenuation/pan/reverb or a region's volume, so they are baked into the
  // stream at the notes they apply to (docs/79 section 79.7.2 option A) and counted here.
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
      if (ff8Tempo == 0) return false;
      const double rescaled = static_cast<double>(ff8Tempo) * (214.998204 / 218.453333);
      const auto period = static_cast<std::uint16_t>(
          std::clamp<std::int32_t>(static_cast<std::int32_t>(std::lround(rescaled)), 1, 65535));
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
  const std::uint32_t seqEnd = song.overlay.seq + song.overlay.seqSize;
  while (pc >= song.overlay.seq && pc < seqEnd) {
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
            pc = frame.start;
            continue;
          }
          loops.pop_back();
        } else if (d.opcode == 0xCA && !loops.empty()) {
          pc = loops.back().start;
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
  bool slur = false;

  enum class Mode { None, Slot, Direct };
  Mode mode = Mode::None;
  int slot = 0;
  int directArt = -1;
  int outputProgram = -1;

  // THE TRACK'S CONVERTED EFFECT STATE. `currentVolume` is the A3 operand the converted stream has in
  // force (the driver's own initial 127 until one arrives), which is the base an FF8 attenuation byte
  // scales; `bakeState` is the bake's memory of what it has already written, so a constant value does not
  // become one event per note. Both are per SOURCE TRACK: merged lanes keep each part's state separate.
  int currentVolume = 127;
  InstrumentBakeState bakeState;

  // THE NOTE THE NEXT TIE CONTINUES, WHICH IS NOT ALWAYS `result.events.back()`.
  //
  // A tie does not always arrive immediately after its note. FF8 streams interleave parameter changes with
  // the ties of a held note - the ordinary shape is `Note, Tie, ExpressionFade, Tie, ExpressionFade, Tie, ...`
  // - and the old rule ("extend only when the LAST EMITTED event is the note") therefore dropped every tie
  // after the first interleaved control. Measured on 901 The Landing (Alternate), track 3: the first note's
  // written span is Note(96) + TieLen(72) + the ten ties and the final Tie(48) that follow = 2136 ticks,
  // and the real driver holds that note from 0.09 s to 43.8 s; the old conversion emitted duration 168
  // ticks (3.5 s), which is the user's "the first note is supposed to be much much longer". 70 of the 86
  // FF8 documents contain ties separated from their note by control events, so this is not one song.
  //
  // A new Note replaces the index, a Rest clears it (a release ends the note a tie would continue), and
  // control events leave it alone. Ties are folded into the note rather than emitted as events: that is
  // the image-less model's own shape (a note owns its whole written span), and the exporter already
  // rewrites a note that owns events inside its span into a note byte plus tie bytes.
  std::size_t lastNoteEvent = static_cast<std::size_t>(-1);

  std::vector<LoopFrame> loops;
  std::unordered_map<std::uint32_t, int> backwardVisits;
  std::unordered_map<std::uint32_t, std::int32_t> addrTick;

  auto currentArt = [&](int artId) -> const ArtInfo* {
    if (artId < 0 || artId >= 128) return nullptr;
    const auto& a = song.arts[static_cast<std::size_t>(artId)];
    return a.valid ? &a : nullptr;
  };

  const std::uint32_t seqEnd = song.overlay.seq + song.overlay.seqSize;
  int guardEvents = 0;
  while (pc >= song.overlay.seq && pc < seqEnd) {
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
        // Written span, minus the driver's two-tick cut unless a tie follows or the track is slurred.
        std::int32_t sounding = written;
        const Decoded peek = decodeEvent(song, next);
        if (peek.kind != Kind::Tie && !slur) sounding = std::max<std::int32_t>(written - 2, 1);
        if (slur) sounding = written;
        const int key = (d.pitchClass + 12 * octave) & 0x7F;
        const int regionKey = (key + transpose) & 0x7F;
        if (emit && noteFits()) {
          int program = -1;
          bool isDrum = false;
          int outputKey = key;
          // THE PER-NOTE DEFAULTS THE FF7 STREAM HAS NO INSTRUMENT FIELD FOR. docs/79 section 79.7.2
          // option A: an FF8 drum record's attenuation, pan and reverb-on, and a melodic region's volume,
          // are written into the converted stream as the FF7 driver's own control events immediately
          // before the note they belong to. The bake decides WHAT to write from the driver profile (a
          // native field writes nothing), so this conversion never names a command itself.
          bool bakeEffects = false;
          config::InstrumentEffectValues bakedValues;
          if (drumMode && !song.drums.empty()) {
            // A drum note is an event: its written key indexes the kit, and the program carries the
            // record's articulation/envelope. THE PLAYED KEY IS THE RECORD'S RELATIVE UNITY KEY, not the
            // articulation's: the real driver pitches a drum hit from that byte (measured with the oracle -
            // 908's chant records all carry relUnity 53 against art unity 72, and the traced PITCH register
            // is exactly 4096*2^((53-72)/12)*multiplier = 1366). Emitting the art's unity key instead played
            // every drum 19 semitones sharp on that song; 104a's second record (relUnity 65, art unity 72)
            // was 7 semitones sharp. The FF7 model expresses the driver's per-record pitch by putting the
            // note at relUnity, because the converted articulation already carries art unity + multiplier.
            if (key < static_cast<int>(song.drums.size())) {
              const DrumRecord& rec = song.drums[static_cast<std::size_t>(key)];
              if (const ArtInfo* art = currentArt(rec.art)) {
                const auto [a1, a2] = composeDrumAdsr(*art, rec);
                program = result.programFor(300, rec.art, a1, a2);
                outputKey = static_cast<int>(rec.relUnity);
                isDrum = true;
                result.drumNotes++;
                // THE RECORD'S THREE DEFAULTS, in the units the model documents (docs/79 section 79.3):
                // attenuation is the 0..127 volume scale, pan is the AA encoding's low seven bits, and the
                // reverb-on bit is that record's own voice EON send.
                //
                // AND THE RECORD'S ENVELOPE IS BAKED, not merely composed into the program's articulation.
                // The composed register is split back into the four fields the FF7 stream can write
                // (`envelopeFromComposedRegisters`), so an ARRANGED song - which plays the HOST FF7 bank,
                // whose articulations the source never chose - still gets the drum's attack/sustain/release
                // from its own record; a convert-original song overrides its synthesized articulation with
                // the identical values, which is what makes the conversion and the arrangement agree.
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
              program = result.programFor(100 + (directArt & 0x7F), directArt, a1, a2);
              result.directArtNotes++;
              // A DIRECT ARTICULATION HAS NO REGION AND NO RECORD DEFAULTS, BUT IT HAS AN ENVELOPE: the
              // driver plays the art's own ADSR1/ADSR2 unchanged (`composeMelodicAdsr` returns them), so the
              // four sequence-expressible fields are split back out of that pair. On the arranged path this
              // is the only place the source envelope can come from - the host program's articulation is
              // whatever the user mapped, not the FF8 art. Volume stays unity (no region volume) and
              // pan/reverb inherit, because a direct art carries neither.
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
            // THE BAKE GOES HERE: after the program change (which reloads the track's envelope, so an
            // envelope event written before it would be discarded) and before the note. The volume base is
            // the A3 the CONVERTED stream has in force, so an attenuation byte scales the track's real level
            // rather than replacing it.
            if (bakeEffects) {
              InstrumentBakeNote bakeNote;
              bakeNote.tick = tick;
              bakeNote.kind = isDrum ? config::InstrumentKind::Drum : config::InstrumentKind::Melodic;
              bakeNote.values = bakedValues;
              bakeNote.trackVolume = currentVolume;
              const std::size_t before = result.events.size();
              appendInstrumentEffectEvents(result.events, tick, bakeNote, bakeNote.kind, bakeState,
                                           config::defaultInstrumentProfile(), &result.baked);
              // THE IMPORTER'S EVENT INDEX IS THE MODEL'S `offset` (the encoder re-lays bytes later), so the
              // appended events take their real index rather than the 0 the bake leaves for a decoded
              // sequence's separate layout pass.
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
        // note. Measured: 901's first note was 168 ticks instead of 2136.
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
          slur = true;
          if (emit) {
            Event e;
            e.tick = tick;
            e.opcode = 0xCC;
            e.category = Category::Control;
            e.mnemonic = "SlurOn";
            pushEvent(result, e);
          }
        } else if (op == 0xCD) {
          slur = false;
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
              // RE-ENTER AFTER THE 0xC8, NOT AT IT. The driver's LoopStart handler pushes the stream
              // pointer as it stands after the opcode has been fetched, so the loop body starts one byte
              // past the LoopStart. Re-entering AT the 0xC8 re-executed it: a fresh loop frame and count
              // were pushed every pass, the nesting guard eventually discarded frames, and songs with hot
              // counted loops inflated enormously - 110 Force Your Way converted to 2,856 s (a 123,328-tick
              // "pass", 10,886 loop passes) instead of its tag length. That is also why the trace only
              // matched 69% of 110's converted notes: the expanded timeline had drifted.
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
              // AND THE CONVERTED TRACK'S EFFECT STATE MOVES WITH IT. The bake must compare against the
              // stream's own A3/AA/C2/C3, not against what it last wrote: a source volume event between two
              // drum hits is a real change, and a stale memory would either skip a needed event or repeat a
              // value that is already in force.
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
        } else if (d.sub == 0x06 || d.sub == 0x07) {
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

// Build the synthesized bank from the programs the walk created. This is where the FF8 "three resident
// collections" model becomes one SPU region: only the sample spans the song actually plays are copied.
// `origins` receives the identity table both the oracle audit and the export path need: the address the
// real FF8 driver keys each copied sample at, and the address the synthesized bank puts it at.
play::AkaoBank buildBank(const SongData& song, const WalkResult& walk,
                         std::vector<Ff8SampleOrigin>& origins) {
  origins.clear();
  play::AkaoBank bank;
  std::vector<std::uint8_t>& buffer = bank.samples;
  buffer.clear();

  // EVERY REAL SAMPLE OF THE THREE RESIDENT COLLECTIONS IS IMPORTED, not only the ones a program
  // currently references. The user's report was exact: "not all samples from that song are being
  // imported, the global Strings need to also be imported". The global patch is shared collection 5
  // (arts 32..43) and collection 0 (arts 0..17) - both resident at boot - while the song collection
  // holds the song's own samples. Filler arts alias the last real sample, so collecting unique sample
  // offsets collapses them and the whole set fits the SPU budget: at worst 0x3FF80 of song data plus
  // 164,160 bytes of shared data, which is under the 512 KiB ARAM ceiling.
  std::array<bool, 3> needed{false, false, false};
  std::array<std::vector<std::uint32_t>, 3> neededOffsets;
  for (int c = 0; c < 3; ++c) {
    if (!song.collections[static_cast<std::size_t>(c)].present) continue;
    needed[static_cast<std::size_t>(c)] = true;
    for (int artId = 0; artId < 128; ++artId) {
      const ArtInfo& art = song.arts[static_cast<std::size_t>(artId)];
      if (!art.valid || art.collection != c) continue;
      neededOffsets[static_cast<std::size_t>(c)].push_back(art.sampleRel);
    }
  }

  std::array<CopiedCollection, 3> copied{};
  for (int c = 2; c >= 0; --c) {  // song first, then shared 5, then shared 0
    if (!needed[static_cast<std::size_t>(c)]) continue;
    const Collection& coll = song.collections[static_cast<std::size_t>(c)];
    if (!coll.present) continue;
    std::vector<std::uint32_t> offsets = neededOffsets[static_cast<std::size_t>(c)];
    std::sort(offsets.begin(), offsets.end());
    offsets.erase(std::unique(offsets.begin(), offsets.end()), offsets.end());

    CopiedCollection cc;
    cc.collection = c;
    cc.sampleEnd = coll.sampleSize;
    // The bank buffer starts at SPU address kBankSpuBase, so a buffer offset maps to SPU by adding it.
    const std::uint32_t base = align16(static_cast<std::uint32_t>(buffer.size()));
    if (buffer.size() < base) buffer.resize(base, 0);
    cc.bufferOffset = base;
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
      cc.spans.push_back(span);
      buffer.insert(buffer.end(), src.begin(), src.end());
    }
    copied[static_cast<std::size_t>(c)] = std::move(cc);
    if (buffer.size() > kMaxBankBytes) {
      // The full useful-span copy did not fit. Keep what is there and report it: a partially copied
      // bank still plays most of the song, and a silent refusal plays none.
      break;
    }
  }

  // THE ORIGIN TABLE: one row per copied span, with the identity of the real driver's addressing. The
  // canonical art for a span is the first art (lowest id) that starts there; every later art with the same
  // start aliases the same bytes, which is the FF8 filler-record pattern. The real driver's SSA/LSA are
  // `collection.spuDest + sample/loop offset`, exactly what the collection loader at 0x800146F0 writes
  // into its art table (docs/62 §7.1), so a trace's register values can be mapped back to this table.
  for (int c = 0; c < 3; ++c) {
    const Collection& coll = song.collections[static_cast<std::size_t>(c)];
    const CopiedCollection& cc = copied[static_cast<std::size_t>(c)];
    if (!coll.present || cc.spans.empty()) continue;
    for (const UsedSpan& span : cc.spans) {
      Ff8SampleOrigin origin;
      origin.collection = c;
      origin.collectionSpuDest = coll.spuDest;
      origin.sourceOffset = span.start;
      origin.sourceLength = span.end - span.start;
      origin.bankStart = kBankSpuBase + cc.bufferOffset + span.newStart;
      // The canonical art: the lowest art id of this collection that starts at this span. The full alias
      // list matters to the audit: FF8 filler records repeat the last sample, and a drum record may name
      // an alias (e.g. 908's art 127 names art 79's bytes), so "which art owns this start" has to say so
      // rather than silently picking the low id.
      for (int artId = 0; artId < 128; ++artId) {
        const ArtInfo& art = song.arts[static_cast<std::size_t>(artId)];
        if (!art.valid || art.collection != c || art.sampleRel != span.start) continue;
        if (origin.art < 0) {
          origin.art = artId;
          origin.sourceLoopOffset = art.loopRel;
          origin.unityKey = static_cast<int>(art.unityKey);
          origin.pitchMultiplierRaw = art.pitchMultiplier;
          origin.adsr1 = art.adsr1;
          origin.adsr2 = art.adsr2;
        }
        origin.arts.push_back(artId);
        origin.artLoops.emplace_back(artId, art.loopRel);
      }
      if (origin.art < 0) continue;  // a sample only an aliased art could name; not reachable by the driver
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
    if (spec.art >= 0 && spec.art < 128) {
      const ArtInfo& art = song.arts[static_cast<std::size_t>(spec.art)];
      if (art.valid && art.collection >= 0 && art.collection <= 2) {
        const CopiedCollection& cc = copied[static_cast<std::size_t>(art.collection)];
        if (!cc.spans.empty()) {
          const std::uint32_t startInSection = cc.mapOffset(art.sampleRel);
          const std::uint32_t loopDelta =
              art.loopRel >= art.sampleRel ? art.loopRel - art.sampleRel : 0;
          articulation.spuStart = kBankSpuBase + cc.bufferOffset + startInSection;
          articulation.spuLoop = kBankSpuBase + cc.bufferOffset + cc.mapOffset(art.sampleRel) + loopDelta;
        }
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
    bank.articulationNames.push_back("FF8 program " + std::to_string(p) + " (art " +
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

// THE HOST PROGRAM AN INSTRUMENT ROW FALLS BACK TO when the user left it at "no suggestion": the FIRST
// program the conversion baked for that row - which is the row's own representative, the program its
// audition button plays (`Ff8InstrumentRow::program`). ONE TARGET PER ROW is the user's multi-sample rule:
// "multi-sample changes for instruments like the strings for example should be treated as one sample".
// A key-split strings instrument's regions are ONE FF8 instrument, so arranged they must all select ONE FF7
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

Result<Ff8LibraryBank> buildFf8ResidentBank(std::span<const std::uint8_t> image, std::uint32_t imageVma) {
  Ff8LibraryBank out;
  if (image.empty()) {
    return Result<Ff8LibraryBank>{
        Ff8LibraryBank{}, Error{Code::TooSmall, "empty FF8 library image", 0}};
  }
  if (imageVma == 0 || imageVma > kSharedColl0Vma) {
    return Result<Ff8LibraryBank>{Ff8LibraryBank{},
                                  Error{Code::UnsupportedValue,
                                        "the FF8 library image's load address is above its resident "
                                        "collections (0x800C0000/0x800D0000)",
                                        0}};
  }
  SongData song;
  song.image = Image{image, imageVma};
  if (!readDriverTables(song.image, song.tables)) {
    return Result<Ff8LibraryBank>{
        Ff8LibraryBank{},
        Error{Code::NoSequence,
              "the image has no FF8 driver length tables, so it is not an ff8.psflib (a base program)",
              0}};
  }
  // THE TWO RESIDENT COLLECTIONS. Their absence is a refusal rather than an empty library: a base image
  // that parses but carries no resident art table has nothing a mapping row could name.
  const bool hasShared0 = parseCollection(song, 0, kSharedColl0Vma - imageVma);
  const bool hasShared5 = parseCollection(song, 1, kSharedColl5Vma - imageVma);
  if (!hasShared0 && !hasShared5) {
    return Result<Ff8LibraryBank>{Ff8LibraryBank{},
                                  Error{Code::UnsupportedValue,
                                        "the FF8 base image carries neither resident AKAO collection "
                                        "(shared id 0 at 0x800C0000, shared id 5 at 0x800D0000)",
                                        0}};
  }

  play::AkaoBank& bank = out.bank;
  std::vector<std::uint8_t>& buffer = bank.samples;
  buffer.clear();
  for (int c = 0; c < 2; ++c) {
    const Collection& coll = song.collections[static_cast<std::size_t>(c)];
    if (!coll.present) continue;
    // The unique sample START offsets the driver's art table names in this collection. Filler arts alias
    // the last real sample, so collapsing by start offset is what makes the collection fit the SPU budget.
    std::vector<std::uint32_t> offsets;
    for (int artId = 0; artId < 128; ++artId) {
      const ArtInfo& art = song.arts[static_cast<std::size_t>(artId)];
      if (!art.valid || art.collection != c) continue;
      offsets.push_back(art.sampleRel);
    }
    std::sort(offsets.begin(), offsets.end());
    offsets.erase(std::unique(offsets.begin(), offsets.end()), offsets.end());
    if (offsets.empty()) continue;
    for (std::size_t i = 0; i < offsets.size(); ++i) {
      const std::uint32_t start = offsets[i];
      if (start >= coll.sampleSize) continue;
      const std::uint32_t end =
          i + 1 < offsets.size() ? std::min(offsets[i + 1], coll.sampleSize) : coll.sampleSize;
      const std::uint32_t length = end - start;
      if (length == 0) continue;
      const std::uint32_t at = align16(static_cast<std::uint32_t>(buffer.size()));
      if (buffer.size() < at) buffer.resize(at, 0);
      const auto src = song.image.spanAt(song.image.vma + coll.sampleDataOffset + start, length);
      if (src.size() != length) continue;
      buffer.insert(buffer.end(), src.begin(), src.end());
      // THE CANONICAL ART: the lowest art id of this collection that starts at this span. Its tuning,
      // envelope and loop are the row's properties, exactly as `buildBank` reads them for a song program.
      const ArtInfo* canonical = nullptr;
      int canonicalId = -1;
      for (int artId = 0; artId < 128; ++artId) {
        const ArtInfo& art = song.arts[static_cast<std::size_t>(artId)];
        if (!art.valid || art.collection != c || art.sampleRel != start) continue;
        canonical = &art;
        canonicalId = artId;
        break;
      }
      if (canonical == nullptr) continue;
      play::AkaoArticulation articulation;
      articulation.spuStart = kBankSpuBase + at;
      const std::uint32_t loopDelta =
          canonical->loopRel >= canonical->sampleRel ? canonical->loopRel - canonical->sampleRel : 0;
      articulation.spuLoop = articulation.spuStart + loopDelta;
      articulation.unityKey = static_cast<int>(canonical->unityKey);
      articulation.fineTuneCents = pitchMultiplierCents(canonical->pitchMultiplier);
      articulation.adsr = chip::spu::EnvelopeRegister::fromRegister(
          (static_cast<std::uint32_t>(canonical->adsr2) << 16) | canonical->adsr1);
      articulation.adsrFields = play::fieldsFromRegister(articulation.adsr);
      articulation.storedRateHz = 44100;
      bank.articulations.push_back(articulation);
      bank.articulationNames.push_back(
          std::string("FF8 shared art ") + std::to_string(canonicalId) +
          (c == 0 ? " (global)" : " (global strings)"));
      out.artIds.push_back(canonicalId);
      out.collections.push_back(c);
    }
    if (buffer.size() > kMaxBankBytes) break;  // keep the rows that fit; the detail line states the cap
  }
  if (bank.articulations.empty()) {
    return Result<Ff8LibraryBank>{
        Ff8LibraryBank{},
        Error{Code::UnsupportedValue,
              "the FF8 resident collections parsed but hold no sample the driver can address", 0}};
  }

  if (buffer.size() % 16 != 0) buffer.resize(align16(static_cast<std::uint32_t>(buffer.size())), 0);
  bank.spuDest = kBankSpuBase;
  bank.sampleOffsetInImage = 0;
  bank.sampleSize = static_cast<std::uint32_t>(buffer.size());
  bank.articulationTableOffsetInImage = 0;
  bank.programMapIsPerSong = false;
  // THE ROW INDEX IS PLAYABLE AND THE ART ID IS ADDRESSABLE. The modal's OUTPUT audition plays an
  // articulation index, so `programMap[row] = row`; FF8's own `A1` operand is an art id, so each row's
  // source art is mapped to it too wherever that cannot clobber a row identity (art id >= row count).
  const std::size_t rows = bank.articulations.size();
  bank.programMap.assign(std::max<std::size_t>(128, rows), -1);
  for (std::size_t row = 0; row < rows; ++row) {
    bank.programMap[row] = static_cast<std::int32_t>(row);
  }
  for (std::size_t row = 0; row < rows; ++row) {
    const int artId = out.artIds[row];
    if (artId < 0 || static_cast<std::size_t>(artId) >= bank.programMap.size()) continue;
    if (static_cast<std::size_t>(artId) < rows) continue;  // already names a row of its own
    bank.programMap[static_cast<std::size_t>(artId)] = static_cast<std::int32_t>(row);
  }

  out.detail = "FF8 resident library: " + std::to_string(rows) + " row(s) from shared collection " +
               (hasShared0 && hasShared5 ? "0 and 5" : (hasShared0 ? "0" : "5")) + ", " +
               std::to_string(buffer.size()) + " sample byte(s) copied from the base image";
  return Result<Ff8LibraryBank>{std::move(out), Error{}};
}

void Ff8ImportStats::note(std::string text) { diagnostics.push_back(std::move(text)); }

std::shared_ptr<const play::AkaoBank> arrangeFf8BankOnFf7(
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

std::size_t arrangeFf8SequenceOnFf7(Sequence& sequence, const std::vector<int>& programRow,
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

bool looksLikeFf8Image(std::span<const std::uint8_t> image) noexcept {
  if (image.size() < 0x10000) return false;
  if (containsText(image, kFf8MarkerA)) return true;
  return containsText(image, kFf8MarkerB);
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
// importFf8 from the same parse; the source set keeps the fields that projection cannot carry (region
// key splits, per-region envelope overrides, the raw drum bytes) so the instrument tab and a future FF8
// output driver read the song, not the FF7-shaped conversion of it.
SourceInstrumentSet buildSourceInstruments(const SongData& song,
                                           const std::vector<Ff8InstrumentRow>& rows) {
  SourceInstrumentSet set;
  set.hasInstrumentSet = song.hasInstrumentSet;
  set.hasDrumKit = !song.drums.empty();

  auto rowFor = [&rows](int id) -> const Ff8InstrumentRow* {
    for (const Ff8InstrumentRow& row : rows) {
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
    if (const Ff8InstrumentRow* row = rowFor(slotIndex)) {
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
  // directly, with no region, so the row has no key split and no composed envelope; the row id carries
  // the art (`row - 100`). FF8's row ids stop at 227 (the art space is 128), so nothing collides with
  // the kit's reserved row 300.
  for (const Ff8InstrumentRow& row : rows) {
    if (row.id < 100 || row.id == 300) continue;
    SourceInstrument instrument;
    instrument.row = row.id;
    instrument.program = row.program;
    instrument.label = row.label;
    instrument.directArt = row.id - 100;
    set.instruments.push_back(std::move(instrument));
  }

  // ROW 300: the drum kit. One row, because the kit is one instrument to map; the records themselves
  // are `set.drums`, and the row's program is the representative record the modal's play button
  // auditions. A kit present with no usable art (program -1) is still listed.
  if (set.hasDrumKit) {
    SourceInstrument instrument;
    instrument.row = 300;
    instrument.drumKit = true;
    if (const Ff8InstrumentRow* row = rowFor(300)) {
      instrument.program = row->program;
      instrument.label = row->label;
    } else {
      instrument.label = "Drum kit";
    }
    set.instruments.push_back(std::move(instrument));
  }

  // THE KIT TABLE ITSELF, parsed records verbatim and keyed by index. The driver reads
  // `drum_set_ptr + note*8`, so the index IS the key a sequence writes; keeping every parsed record -
  // including the all-zero keys below the used range - is what lets an oracle compare a driver's kit
  // byte for byte. `Ff8Import::drums` stays the FF8-shaped exposure of the same table for its existing
  // callers; this is the shared one.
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

Result<Ff8Import> importFf8(std::span<const std::uint8_t> image, std::uint32_t imageVma,
                            const Ff8ImportOptions& options) {
  Ff8Import out;
  if (image.empty()) {
    return Result<Ff8Import>{Ff8Import{}, Error{Code::TooSmall, "empty image", 0}};
  }
  if (!looksLikeFf8Image(image)) {
    return Result<Ff8Import>{Ff8Import{}, Error{Code::NoSequence, "the image has no FF8 PSF driver marker", 0}};
  }
  SongData song;
  if (!parseSong(image, imageVma, song)) {
    return Result<Ff8Import>{
        Ff8Import{}, Error{Code::NoSequence, "the image is an FF8 image but its overlay/sequence did not parse", 0}};
  }

  Ff8ImportStats& stats = out.stats;
  // THE SONG'S DRUM KIT, record for record (index == key). The conversion bakes the records that are
  // played into programs; the table is kept because the oracle audit needs `relUnity`, which is the field
  // the real driver's drum pitch comes from and which the converted FF7 articulation cannot carry.
  for (const DrumRecord& rec : song.drums) {
    Ff8DrumVoice voice;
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
  stats.sourceCollections = (song.collections[0].present ? 1 : 0) + (song.collections[1].present ? 1 : 0) +
                            (song.collections[2].present ? 1 : 0);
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
    // THE A1 OPERANDS. Each track's walk numbered its programs from zero in ITS OWN table (`WalkResult::
    // programFor`), but the bank holds the merged table: when an earlier track already introduced a
    // program this track also uses, the merged index is not the local index. Without this remap the
    // second track's `0xA1` would name another track's program and play the wrong sample. The remap is
    // the same walk order in which the merge appended the programs, so it is exact by construction.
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
      out.instrumentRows.push_back(Ff8InstrumentRow{slotIndex, it->second,
                                                    "Instrument slot " + std::to_string(slotIndex)});
    }
    for (const auto& [row, program] : representative) {
      if (row >= 100 && row < 228) {
        out.instrumentRows.push_back(Ff8InstrumentRow{row, program,
                                                      "Direct art " + std::to_string(row - 100)});
      }
    }
    const auto drum = representative.find(300);
    if (drum != representative.end()) out.instrumentRows.push_back(Ff8InstrumentRow{300, drum->second, "Drum kit"});
  }

  // ---- THE SOURCE INSTRUMENT SET: the song's own tables, not the conversion's projection -------------
  //
  // Built here because it needs the parse (`song`) and the modal rows above; nothing later in the
  // conversion reads or changes it. See akako_source_instruments.h for why the import exposes both the
  // FF7-shaped programs and the source instrument set.
  out.sourceInstruments = buildSourceInstruments(song, out.instrumentRows);

  // HOW MANY TRACKS THIS IMPORT MAY KEEP — the target model's ceiling, supplied by the caller. The static
  // FF7 target passes 24 (`Ff8ImportOptions`'s default), which is all a one-channel-per-track driver can
  // sound. An FF8/FF9 OUTPUT target passes `kMaxModelTracks` (32) and then nothing below merges, aliases
  // or truncates: every source part survives into the model and the Player's dynamic allocator places its
  // notes on the 24 voices per note — the user's "keeping the tracks" (docs/86).
  const std::size_t maxModelTracks = static_cast<std::size_t>(
      std::clamp(options.maxModelTracks, 1, kMaxModelTracks));

  // KEEP AT MOST `maxModelTracks` CHANNELS.
  //
  // Alias tracks are the first to go when there are too many: they are a duplicate voice of a part
  // another track already plays (`aliasJumps > 0`, no region/drum notes of their own). What remains is
  // either kept as-is (<= the ceiling), consolidated onto shared channels whose parts never overlap in
  // time (the user's "merge tracks with empty parts together to fit all tracks"), or, when the overlap is
  // too dense for that to fit, cut down to the busiest tracks as before. With the 32-track ceiling this
  // block does not run at all for a retail FF8 document (the importer accepts at most 32).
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
  // Every real sample of the three resident collections is in the bank now (fillers alias their last
  // real sample, so unique offsets are the count of actual samples).
  {
    std::vector<std::pair<int, std::uint32_t>> used;
    for (int artId = 0; artId < 128; ++artId) {
      const ArtInfo& art = song.arts[static_cast<std::size_t>(artId)];
      if (art.valid) used.emplace_back(art.collection, art.sampleRel);
    }
    std::sort(used.begin(), used.end());
    used.erase(std::unique(used.begin(), used.end()), used.end());
    stats.samples = static_cast<int>(used.size());
  }
  out.programRow.reserve(merged.programs.size());
  for (const ProgramSpec& spec : merged.programs) out.programRow.push_back(spec.row);

  // ---- output sequence ---------------------------------------------------------------------------
  Sequence& seq = out.sequence;
  seq.offset = song.overlay.seq;
  seq.vma = imageVma + song.overlay.seq;
  // The source id is deliberately not carried: the player special-cases id 82 as One-Winged Angel and
  // an FF8 sequence whose id happens to be 82 would get the FF7 choir override applied to this bank.
  // THE FF7 DRIVER TREATS SEQUENCE ID 0 AS "NO SEQUENCE". The converted song must name a valid FF7
  // sequence id, and id 82 is avoided because the FF8 round removed the source id for exactly that reason
  // (the player reserves 82 for One-Winged Angel). Measured through the export oracle: an exported
  // converted 102 with id 0 ran the FF7 driver but keyed only the 2 reset voices; with id 1 the same file
  // keyed 211 notes in 15 s and put 13 voices into ENVX, i.e. it played.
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
    // THE INSTRUMENT DEFAULTS THE CONVERSION BAKED (docs/79 option A). Counted per effect rather than as
    // one number, because "the drums have their pan now" and "the drums have their level now" are separate
    // claims a listener can check separately.
    stats.bakedVolumeEvents += ct.walk.baked.volumeEvents;
    stats.bakedPanEvents += ct.walk.baked.panEvents;
    stats.bakedReverbEvents += ct.walk.baked.reverbEvents;
    stats.bakedEnvelopeEvents += ct.walk.baked.envelopeEvents;
  }
  for (const auto& track : seq.tracks) stats.emittedEvents += static_cast<int>(track.events.size());
  // The status length: the converted end tick at the first tempo the song states. The player keeps its
  // own exact tempo map; this figure is for the report and the tests.
  {
    std::int32_t endTick = 0;
    std::uint16_t period = 0x4444;
    bool havePeriod = false;
    for (const Track& track : seq.tracks) {
      for (const Event& e : track.events) {
        endTick = std::max(endTick, e.tick);
        if (!havePeriod && e.opcode == 0xE8 && e.operandBytes >= 2) {
          period = static_cast<std::uint16_t>(e.raw[0] | (e.raw[1] << 8));
          havePeriod = period != 0;
        }
      }
    }
    stats.sequenceSeconds =
        static_cast<double>(endTick) * 60.0 * 214.998204 / (static_cast<double>(period) * 48.0);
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
    // written into the converted stream at the notes they apply to. Reported so a listener can tell a
    // conversion that carried the defaults from one that dropped them.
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
    return Result<Ff8Import>{
        Ff8Import{}, Error{Code::EventLimit, "the FF8 song produced no playable tracks", 0}};
  }
  return Result<Ff8Import>{std::move(out), Error{}};
}

}  // namespace akseq::codec::akao


