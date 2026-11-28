// Akao Sequencer — GoldenEye 007 (Nintendo 64): the music table, the bank files and the reverb block.
// See `goldeneye.h` for the measured layouts and the laws these parses serve.

#include "akseq/codec/n64/goldeneye.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

#include <zlib.h>

namespace akseq::codec::n64 {
namespace {

template <class T>
Result<T> fail(Code code, std::string detail, std::uint64_t offset = 0) {
  Result<T> result;
  result.error = Error{code, std::move(detail), offset};
  return result;
}

std::string hex(std::uint64_t value) {
  std::string text = "0x";
  const char* digits = "0123456789ABCDEF";
  bool started = false;
  for (int shift = 60; shift >= 0; shift -= 4) {
    const int digit = static_cast<int>((value >> shift) & 0xF);
    if (digit != 0 || started || shift == 0) {
      text.push_back(digits[digit]);
      started = true;
    }
  }
  return text;
}

[[nodiscard]] bool readU16(std::span<const std::uint8_t> bytes, std::uint64_t at, int* out) noexcept {
  if (at + 2 > bytes.size()) return false;
  const auto* p = bytes.data() + at;
  *out = (static_cast<int>(p[0]) << 8) | static_cast<int>(p[1]);
  return true;
}

[[nodiscard]] bool readI16(std::span<const std::uint8_t> bytes, std::uint64_t at, int* out) noexcept {
  int raw = 0;
  if (!readU16(bytes, at, &raw)) return false;
  *out = raw >= 0x8000 ? raw - 0x10000 : raw;
  return true;
}

[[nodiscard]] bool readU32(std::span<const std::uint8_t> bytes, std::uint64_t at, std::uint32_t* out) noexcept {
  if (at + 4 > bytes.size()) return false;
  const auto* p = bytes.data() + at;
  *out = (static_cast<std::uint32_t>(p[0]) << 24) | (static_cast<std::uint32_t>(p[1]) << 16) |
         (static_cast<std::uint32_t>(p[2]) << 8) | static_cast<std::uint32_t>(p[3]);
  return true;
}

[[nodiscard]] bool readI32(std::span<const std::uint8_t> bytes, std::uint64_t at, std::int32_t* out) noexcept {
  std::uint32_t raw = 0;
  if (!readU32(bytes, at, &raw)) return false;
  *out = static_cast<std::int32_t>(raw);
  return true;
}

// The decomp's music table order (`assets/music/music.s`): the game's music ids, one per table entry.
constexpr std::array<const char*, 63> kMusicNames{
    "No Music",
    "Solo Death (abbreviated)",
    "Intro Eye",
    "Train",
    "Depot",
    "Jungle (unused)",
    "Citadel",
    "Facility",
    "Control",
    "Dam",
    "Frigate",
    "Archives",
    "Silo",
    "Jungle Perimeter (unused)",
    "Streets",
    "Bunker 1",
    "Bunker 2",
    "Statue",
    "Elevator (Control)",
    "Cradle",
    "Null 1",
    "Elevator (Caverns)",
    "Egyptian",
    "Folders",
    "Watch Music",
    "Aztec",
    "Water Caverns",
    "Death Solo",
    "Surface 2",
    "Train X",
    "Null 2",
    "Facility X",
    "Depot X",
    "Control X",
    "Water Caverns X",
    "Dam X",
    "Frigate X",
    "Archives X",
    "Silo X",
    "Null 3",
    "Streets X",
    "Bunker 1 X",
    "Bunker 2 X",
    "Jungle X",
    "Nintendo and Rareware",
    "Statue X",
    "Aztec X",
    "Egyptian X",
    "Cradle X",
    "Cuba",
    "Runway",
    "Runway Plane",
    "Surface 2 X",
    "Wind Blowing",
    "Multiplayer Death (alt)",
    "Jungle",
    "Runway X",
    "Surface 1",
    "Multiplayer Death",
    "Surface 1 X",
    "Surface 2 Ending",
    "Statue Ending",
    "Frigate Outro",
};

// How many non-empty entries of a candidate table must inflate to a compact-sequence header before the
// candidate counts as the music table. One is already decisive (the self-relative offset plus a stated size
// the stream reaches); four leaves no room for a coincidence.
constexpr int kSignatureEntries = 4;

// Does `bytes` open on a compact-sequence header (`conker.h`): 68 bytes, a non-zero division, and every
// active track inside the blob?
[[nodiscard]] bool opensOnCompactSequence(std::span<const std::uint8_t> bytes) noexcept {
  if (bytes.size() < kConkerSequenceHeaderBytes) return false;
  std::uint32_t division = 0;
  if (!readU32(bytes, 64, &division) || division == 0 || division > 0x10000u) return false;
  int active = 0;
  for (int i = 0; i < kConkerMaxTracks; ++i) {
    std::uint32_t offset = 0;
    if (!readU32(bytes, 4ull * static_cast<std::uint64_t>(i), &offset)) return false;
    if (offset == 0) continue;
    if (offset < kConkerSequenceHeaderBytes || offset >= bytes.size()) return false;
    ++active;
  }
  return active > 0;
}

}  // namespace

const char* goldenEyeMusicName(std::size_t index) noexcept {
  return index < kMusicNames.size() ? kMusicNames[index] : "";
}

std::size_t goldenEyeMusicNameCount() noexcept { return kMusicNames.size(); }

// =================================================================================================
// The `1172` container
// =================================================================================================

Result<std::vector<std::uint8_t>> inflateGoldenEye1172(std::span<const std::uint8_t> chunk,
                                                       std::uint32_t expectedBytes) {
  if (chunk.size() < 2) {
    return fail<std::vector<std::uint8_t>>(Code::TooSmall, "1172 chunk is shorter than its 2-byte magic");
  }
  int magic = 0;
  (void)readU16(chunk, 0, &magic);
  if (magic != static_cast<int>(kGoldenEye1172Magic)) {
    return fail<std::vector<std::uint8_t>>(
        Code::BadSignature,
        "not a 1172 chunk (magic " + hex(static_cast<std::uint32_t>(magic)) + ")", 0);
  }
  if (expectedBytes == 0) {
    return fail<std::vector<std::uint8_t>>(Code::CorruptHeader, "the 1172 chunk's stated size is zero", 0);
  }
  if (expectedBytes > kGoldenEyeMaxInflatedBytes) {
    return fail<std::vector<std::uint8_t>>(
        Code::UnsupportedValue,
        "the 1172 chunk states " + std::to_string(expectedBytes) + " bytes, above the " +
            std::to_string(kGoldenEyeMaxInflatedBytes) + "-byte bound",
        0);
  }
  std::vector<std::uint8_t> out;
  out.reserve(expectedBytes);
  z_stream stream{};
  if (inflateInit2(&stream, -15) != Z_OK) {
    return fail<std::vector<std::uint8_t>>(Code::Inflate, "1172: inflateInit2(-15) failed");
  }
  stream.next_in = const_cast<Bytef*>(reinterpret_cast<const Bytef*>(chunk.data() + 2));
  stream.avail_in = static_cast<uInt>(chunk.size() - 2);
  std::uint8_t buffer[16 * 1024];
  for (;;) {
    stream.next_out = buffer;
    stream.avail_out = sizeof(buffer);
    const int rc = inflate(&stream, Z_NO_FLUSH);
    const std::size_t produced = sizeof(buffer) - stream.avail_out;
    out.insert(out.end(), buffer, buffer + produced);
    if (out.size() > expectedBytes) {
      inflateEnd(&stream);
      return fail<std::vector<std::uint8_t>>(
          Code::Inflate,
          "1172: the stream decodes past its stated " + std::to_string(expectedBytes) + " bytes");
    }
    if (rc == Z_STREAM_END) break;
    if (rc != Z_OK) {
      inflateEnd(&stream);
      return fail<std::vector<std::uint8_t>>(
          Code::Inflate,
          std::string("1172: ") + (stream.msg != nullptr ? stream.msg : "corrupt or truncated deflate stream"));
    }
    if (stream.avail_in == 0 && produced == 0) {
      inflateEnd(&stream);
      return fail<std::vector<std::uint8_t>>(Code::Inflate, "1172: the deflate stream is truncated");
    }
  }
  inflateEnd(&stream);
  if (out.size() != expectedBytes) {
    return fail<std::vector<std::uint8_t>>(
        Code::Inflate,
        "1172: stated " + std::to_string(expectedBytes) + " bytes, decoded " + std::to_string(out.size()));
  }
  return Result<std::vector<std::uint8_t>>{std::move(out), Error{}};
}

// =================================================================================================
// The music table
// =================================================================================================

namespace {

// Read the entries of a candidate table at `at`, or empty when it is not one. Every non-empty payload must
// sit after the table, in order and inside the image, and open on the `1172` magic.
std::vector<GoldenEyeMusicEntry> readMusicTable(std::span<const std::uint8_t> rom, std::uint32_t at) {
  std::vector<GoldenEyeMusicEntry> entries;
  int count = 0;
  int pad = 0;
  if (!readU16(rom, at, &count) || !readU16(rom, at + 2, &pad)) return entries;
  if (count < 4 || count > 1024 || pad != 0) return entries;
  std::uint32_t tableBytes = 0;
  if (!readU32(rom, at + 4, &tableBytes)) return entries;
  if (tableBytes != 4u + 8u * static_cast<std::uint32_t>(count)) return entries;
  if (static_cast<std::uint64_t>(at) + tableBytes > rom.size()) return entries;
  std::uint64_t previousEnd = tableBytes;
  entries.reserve(static_cast<std::size_t>(count));
  for (int i = 0; i < count; ++i) {
    const std::uint64_t record = at + 4ull + 8ull * static_cast<std::uint64_t>(i);
    std::uint32_t relative = 0;
    int decompressed = 0;
    int compressed = 0;
    if (!readU32(rom, record, &relative) || !readU16(rom, record + 4, &decompressed) ||
        !readU16(rom, record + 6, &compressed)) {
      return {};
    }
    GoldenEyeMusicEntry entry;
    entry.decompressedBytes = static_cast<std::uint16_t>(decompressed);
    entry.compressedBytes = static_cast<std::uint16_t>(compressed);
    const std::string listed = goldenEyeMusicName(static_cast<std::size_t>(i));
    entry.name = listed.empty() ? "Music " + std::to_string(i) : listed;
    if (compressed == 0) {
      if (decompressed != 0) return {};
      entries.push_back(std::move(entry));
      continue;
    }
    if (decompressed == 0 || relative < previousEnd) return {};
    const std::uint64_t start = static_cast<std::uint64_t>(at) + relative;
    if (start + static_cast<std::uint64_t>(compressed) > rom.size()) return {};
    int magic = 0;
    if (!readU16(rom, start, &magic) || magic != static_cast<int>(kGoldenEye1172Magic)) return {};
    entry.romOffset = static_cast<std::uint32_t>(start);
    previousEnd = static_cast<std::uint64_t>(relative) + compressed;
    entries.push_back(std::move(entry));
  }
  return entries;
}

}  // namespace

Result<GoldenEyeMusicTable> locateGoldenEyeMusicTable(std::span<const std::uint8_t> rom) {
  if (rom.size() < 0x1000) {
    return fail<GoldenEyeMusicTable>(Code::TooSmall, "the image is too small to hold an N64 cartridge");
  }
  int candidates = 0;
  std::vector<GoldenEyeMusicTable> hits;
  for (std::uint64_t at = 0x1000; at + 12 <= rom.size(); at += 2) {
    // A cheap pre-filter on the count (4..1024, so the high byte is 0..3 and never both zero) before the
    // full read; `readMusicTable` states the law.
    const std::uint8_t high = rom[static_cast<std::size_t>(at)];
    const std::uint8_t low = rom[static_cast<std::size_t>(at) + 1];
    if ((high & 0xFC) != 0 || (high == 0 && low < 4)) continue;
    std::vector<GoldenEyeMusicEntry> entries = readMusicTable(rom, static_cast<std::uint32_t>(at));
    if (entries.empty()) continue;
    ++candidates;
    // THE SIGNATURE: the first non-empty entries each inflate to the stated size and open on a compact
    // sequence. A candidate that fails here is not the music table, and is not counted as a hit.
    int checked = 0;
    bool ok = true;
    for (const GoldenEyeMusicEntry& entry : entries) {
      if (entry.compressedBytes == 0) continue;
      const auto chunk = rom.subspan(entry.romOffset, entry.compressedBytes);
      auto inflated = inflateGoldenEye1172(chunk, entry.decompressedBytes);
      if (!inflated.ok() || !opensOnCompactSequence(inflated.value)) {
        ok = false;
        break;
      }
      if (++checked >= kSignatureEntries) break;
    }
    if (!ok || checked == 0) {
      --candidates;
      continue;
    }
    GoldenEyeMusicTable table;
    table.tableOffset = static_cast<std::uint32_t>(at);
    int sequences = 0;
    for (const GoldenEyeMusicEntry& entry : entries) {
      if (entry.compressedBytes != 0) ++sequences;
    }
    table.sequences = sequences;
    table.entries = std::move(entries);
    table.note = "music table at " + hex(at) + ": " + std::to_string(table.entries.size()) + " entry(s), " +
                 std::to_string(sequences) + " with data";
    hits.push_back(std::move(table));
    if (hits.size() > 1) break;
  }
  if (hits.empty()) {
    return fail<GoldenEyeMusicTable>(
        Code::NoSequence,
        "no GoldenEye music table in this image: " + std::to_string(candidates) +
            " candidate(s) - a table must be self-relative, hold only `1172` chunks that inflate to the stated "
            "size, and its sequences must open on a compact-sequence header");
  }
  if (hits.size() > 1) {
    return fail<GoldenEyeMusicTable>(Code::CorruptHeader,
                                     "more than one music table passes (" + std::to_string(hits.size()) +
                                         "); refusing to pick one");
  }
  return Result<GoldenEyeMusicTable>{std::move(hits.front()), Error{}};
}

Result<std::vector<std::uint8_t>> inflateGoldenEyeMusic(std::span<const std::uint8_t> rom,
                                                        const GoldenEyeMusicTable& table, std::size_t index) {
  if (index >= table.entries.size()) {
    return fail<std::vector<std::uint8_t>>(Code::UnsupportedValue,
                                           "music entry " + std::to_string(index) + " is outside the table's " +
                                               std::to_string(table.entries.size()) + " entry(ies)");
  }
  const GoldenEyeMusicEntry& entry = table.entries[index];
  if (entry.compressedBytes == 0) {
    return fail<std::vector<std::uint8_t>>(Code::NoSequence, "music entry " + std::to_string(index) +
                                                                  " (" + entry.name + ") is an empty slot");
  }
  return inflateGoldenEye1172(rom.subspan(entry.romOffset, entry.compressedBytes), entry.decompressedBytes);
}

// =================================================================================================
// The bank files
// =================================================================================================

namespace {

constexpr std::uint32_t kBankRevision = 0x4231u;  // 'B1'
constexpr std::uint32_t kMaxControlBytes = 0x40000u;
constexpr std::uint32_t kMaxSampleBytes = 32u * 1024u * 1024u;

// One `B1` candidate at `at`: the extent of its control graph, or 0 when the header is not a bank file's.
[[nodiscard]] std::uint32_t controlExtent(std::span<const std::uint8_t> rom, std::uint32_t at) noexcept {
  int revision = 0;
  int bankCount = 0;
  if (!readU16(rom, at, &revision) || !readI16(rom, at + 2, &bankCount)) return 0;
  if (revision != static_cast<int>(kBankRevision) || bankCount < 1 || bankCount > 8) return 0;
  std::uint32_t extent = 4u + 4u * static_cast<std::uint32_t>(bankCount);
  for (int b = 0; b < bankCount; ++b) {
    std::uint32_t bank = 0;
    if (!readU32(rom, at + 4ull + 4ull * static_cast<std::uint64_t>(b), &bank)) return 0;
    if (bank < extent || bank >= kMaxControlBytes) return 0;
    int instruments = 0;
    std::int32_t rate = 0;
    if (!readI16(rom, at + bank, &instruments) || !readI32(rom, at + bank + 4, &rate)) return 0;
    if (instruments < 1 || instruments > 128 || rate < 8000 || rate > 48000) return 0;
    extent = std::max(extent, bank + 12u + 4u * static_cast<std::uint32_t>(instruments));
    for (int i = 0; i < instruments; ++i) {
      std::uint32_t instrument = 0;
      if (!readU32(rom, at + bank + 12ull + 4ull * static_cast<std::uint64_t>(i), &instrument)) return 0;
      if (instrument == 0) continue;  // a null instrument: the engine mutes the channel
      if (instrument + 16 >= kMaxControlBytes) return 0;
      int sounds = 0;
      if (!readI16(rom, at + instrument + 14, &sounds) || sounds < 0 || sounds > 4096) return 0;
      extent = std::max(extent, instrument + 16u + 4u * static_cast<std::uint32_t>(sounds));
    }
  }
  if (static_cast<std::uint64_t>(at) + extent > rom.size()) return 0;
  return extent;
}

}  // namespace

Result<GoldenEyeBanks> locateGoldenEyeBanks(std::span<const std::uint8_t> rom) {
  GoldenEyeBanks banks;
  std::vector<GoldenEyeBank> found;
  for (std::uint64_t at = 0x1000; at + 16 <= rom.size(); ++at) {
    if (rom[static_cast<std::size_t>(at)] != 0x42 || rom[static_cast<std::size_t>(at) + 1] != 0x31) continue;
    const std::uint32_t extent = controlExtent(rom, static_cast<std::uint32_t>(at));
    if (extent == 0) continue;
    ++banks.candidates;
    // THE CONTROL GRAPH must parse cleanly through the plain-offset parser, against a sample span that
    // reaches the image's end; the table's own size comes from the waves afterwards.
    const std::uint32_t tableStart = (static_cast<std::uint32_t>(at) + extent + 15u) & ~15u;
    if (tableStart >= rom.size()) continue;
    const std::uint64_t tableRoom = std::min<std::uint64_t>(kMaxSampleBytes, rom.size() - tableStart);
    const auto control = rom.subspan(static_cast<std::size_t>(at), extent);
    const auto samples = rom.subspan(tableStart, static_cast<std::size_t>(tableRoom));
    auto parsed = parseConkerBank(control, control, samples, ConkerBankPointers::PlainOffsets);
    if (!parsed.ok() || parsed->parseErrors != 0 || parsed->sounds.empty()) continue;
    std::uint64_t furthest = 0;
    for (const ConkerWaveTable& wave : parsed->waves) {
      furthest = std::max<std::uint64_t>(furthest,
                                         static_cast<std::uint64_t>(wave.sampleOffset) +
                                             static_cast<std::uint64_t>(wave.sampleBytes));
    }
    GoldenEyeBank bank;
    bank.controlOffset = static_cast<std::uint32_t>(at);
    bank.controlBytes = extent;
    bank.sampleOffset = tableStart;
    bank.sampleBytes = static_cast<std::uint32_t>((furthest + 15u) & ~15ull);
    bank.instruments = static_cast<int>(parsed->instruments.size());
    bank.sounds = static_cast<int>(parsed->sounds.size());
    bank.sampleRate = parsed->sampleRate;
    found.push_back(bank);
  }
  if (found.empty()) {
    return fail<GoldenEyeBanks>(Code::NoSequence,
                                "no GoldenEye bank file in this image: " + std::to_string(banks.candidates) +
                                    " `B1` candidate(s), none parsing cleanly as a plain-offset ALBankFile");
  }
  // THE MUSIC BANK has the most instruments: the sequences' program changes number 1..74, and the effect
  // engine's list is one instrument of 261 sounds.
  std::stable_sort(found.begin(), found.end(),
                   [](const GoldenEyeBank& a, const GoldenEyeBank& b) { return a.instruments > b.instruments; });
  banks.music = found.front();
  if (found.size() > 1) banks.sfx = found[1];
  banks.note = "music bank at " + hex(banks.music.controlOffset) + " (" + std::to_string(banks.music.instruments) +
               " instrument(s), " + std::to_string(banks.music.sounds) + " sound(s), " +
               std::to_string(banks.music.sampleRate) + " Hz; samples at " + hex(banks.music.sampleOffset) +
               ", " + std::to_string(banks.music.sampleBytes) + " byte(s))";
  if (found.size() > 1) {
    banks.note += "; sound bank at " + hex(banks.sfx.controlOffset) + " (" + std::to_string(banks.sfx.instruments) +
                  " instrument(s), " + std::to_string(banks.sfx.sounds) +
                  " sound(s); the effect engine's own list, carried as set blob pair 1)";
  }
  return Result<GoldenEyeBanks>{std::move(banks), Error{}};
}

// =================================================================================================
// The reverb
// =================================================================================================

ConkerFxParameters goldenEyeFxParameters() {
  // `audi.c`'s block, in its own order: sections, length, then per section input, output, feedback,
  // feed-forward, gain, chorus rate, chorus depth, low-pass. The `ms` macro is 40 samples, so 160 ms is 6400.
  struct RawSection {
    int input;
    int output;
    int feedback;
    int feedforward;
    int gain;
    int chorusRate;
    int chorusDepth;
    int lowpass;
  };
  constexpr RawSection kSections[6] = {
      {0, 160, 9830, -9830, 0, 0, 0, 0},
      {160, 320, 9830, -9830, 0x2B84, 0, 0, 0x2500},
      {800, 2560, 16384, -16384, 0x11EB, 0, 0, 0x3000},
      {3200, 5600, 16384, -16384, 0x11EB, 0, 0, 0x3500},
      {3360, 4800, 8192, -8192, 0, 0, 0, 0x4000},
      {0, 5920, 13000, -13000, 0, 0x017C, 0xA, 0x4500},
  };
  ConkerFxParameters parameters;
  parameters.bus[0].sectionCount = 6;
  parameters.bus[0].lengthSamples = 6400;
  for (const RawSection& raw : kSections) {
    ConkerFxSection section;
    section.inputSamples = raw.input;
    section.outputSamples = raw.output;
    section.feedback = raw.feedback;
    section.feedforward = raw.feedforward;
    section.gain = raw.gain;
    section.chorusRate = raw.chorusRate;
    section.chorusGain = raw.chorusDepth;
    section.lowpassCutoff = raw.lowpass;
    parameters.bus[0].sections.push_back(section);
  }
  parameters.bus[1] = ConkerFxBus{};
  parameters.activeBus = 0;
  parameters.note = "aux-bus parameters: the game's own AL_FX_CUSTOM block (audi.c), 6 section(s) on a 6400-"
                    "sample line at 22050 Hz; bus 1 unused";
  return parameters;
}

// =================================================================================================
// The audio set
// =================================================================================================

Result<N64SetImage> buildGoldenEyeSet(std::span<const std::uint8_t> rom, std::string* detail) {
  auto table = locateGoldenEyeMusicTable(rom);
  if (!table.ok()) {
    Result<N64SetImage> refused;
    refused.error = table.error;
    return refused;
  }
  auto banks = locateGoldenEyeBanks(rom);
  if (!banks.ok()) {
    Result<N64SetImage> refused;
    refused.error = banks.error;
    return refused;
  }
  const GoldenEyeBank& music = banks->music;
  if (static_cast<std::uint64_t>(music.sampleOffset) + music.sampleBytes > rom.size()) {
    Result<N64SetImage> refused;
    refused.error = Error{Code::CorruptHeader,
                         "the music bank's sample table at " + hex(music.sampleOffset) + " leaves the image", 0};
    return refused;
  }
  std::vector<N64SetInput> inputs;
  std::vector<std::vector<std::uint8_t>> sequences;  // owns the inflated payloads the inputs point at
  inputs.reserve(2u + static_cast<std::size_t>(table->sequences));
  sequences.reserve(static_cast<std::size_t>(table->sequences));
  const auto add = [&inputs](N64BlobKind kind, std::string name, std::span<const std::uint8_t> bytes) {
    N64SetInput input;
    input.kind = kind;
    input.name = std::move(name);
    input.bytes = bytes;
    inputs.push_back(std::move(input));
  };
  add(N64BlobKind::ConkerControl, "instruments.ctl (B1 ALBankFile)",
      rom.subspan(music.controlOffset, music.controlBytes));
  add(N64BlobKind::SampleBank, "instruments.tbl", rom.subspan(music.sampleOffset, music.sampleBytes));
  // THE EFFECT ENGINE'S BANK IS PART OF THE SET (`n64_sfx.h`'s `goldenEyeSfxBankIndex`): `snd.c`'s own
  // 261-record `B1` file and its sample table ride as blob pair 1, so the Sound Effects tab enumerates and plays
  // them through the same row/decode path Conker's effects use - the user's condition was that the effects are
  // there when the ROM is loaded, and leaving them out of the container is exactly how they would not be.
  if (banks->sfx.sounds > 0 && banks->sfx.controlBytes > 0) {
    if (static_cast<std::uint64_t>(banks->sfx.sampleOffset) + banks->sfx.sampleBytes > rom.size()) {
      Result<N64SetImage> refused;
      refused.error = Error{Code::CorruptHeader,
                            "the sound bank's sample table at " + hex(banks->sfx.sampleOffset) +
                                " leaves the image",
                            0};
      return refused;
    }
    add(N64BlobKind::ConkerControl, "sfx.ctl (B1 ALBankFile, the effect engine's list)",
        rom.subspan(banks->sfx.controlOffset, banks->sfx.controlBytes));
    add(N64BlobKind::SampleBank, "sfx.tbl", rom.subspan(banks->sfx.sampleOffset, banks->sfx.sampleBytes));
  }
  for (const GoldenEyeMusicEntry& entry : table->entries) {
    if (entry.compressedBytes == 0) continue;
    auto inflated = inflateGoldenEye1172(rom.subspan(entry.romOffset, entry.compressedBytes),
                                         entry.decompressedBytes);
    if (!inflated.ok()) {
      Result<N64SetImage> refused;
      refused.error = Error{inflated.error.code,
                            "music entry '" + entry.name + "': " + inflated.error.detail, inflated.error.offset};
      return refused;
    }
    sequences.push_back(std::move(inflated.value));
    add(N64BlobKind::Sequence, entry.name, sequences.back());
  }
  const std::string note = table->note + "; " + banks->note + "; reverb unit: the game's own 6-section "
                                                                "AL_FX_CUSTOM block on a 6400-sample line (audi.c)";
  if (detail != nullptr) *detail = note;
  auto image = buildSetImage(inputs, MmlAbiId::GoldenEye, "GoldenEye 007 (N64)", note);
  if (!image.ok()) return image;
  // The blob NAMES are out-of-band metadata; `buildSetImage` keeps them on the image (it stores each input's
  // name with its record, in ITS canonical order - kind first, caller order inside a kind) so the Song List can
  // show "Dam" before any byte route is used. Re-assigning them here by INPUT order would scramble them the
  // moment the canonical order differs from the caller's (it does: Sequence blobs sort before SampleBank and
  // ConkerControl), which is why the names are never touched again.
  return image;
}

}  // namespace akseq::codec::n64
