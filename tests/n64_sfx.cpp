// Akao Sequencer — Nintendo 64 sound-effect enumeration tests (N7a).
//
// Synthetic only, no game data and no fixtures: every set image is assembled in-test from hand-written bytes
// (n64_set.h's builder + a minimal Zelda64 soundfont blob), so CI runs on a clone with no ROM. What a
// deliberate break would do (AGENTS §5):
//   * dropping a font SFX list row changes the Zelda64 row count from the pinned 3 → the count assertion
//     below fails and the diagnostic names the skipped font;
//   * fabricating an engine-defined sound id adds a row to a class documented as non-enumerable → the
//     "exactly one unenumerable row, every other row has a real source handle" checks fail;
//   * reading the SM64 soundref tables at the wrong offsets changes the per-block distribution pins and the
//     first/last entry ids;
//   * a short sequence-0 blob must produce zero fabricated script rows (the honest diagnostic path), not
//     rows with zero offsets.

#include "akseq/codec/n64/n64_sfx.h"

#include "akseq/codec/n64/n64_set.h"
#include "akseq/codec/n64/n64_soundfont.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <span>
#include <string>
#include <utility>
#include <vector>

namespace {

using akseq::base::Code;
using akseq::codec::n64::MmlAbiId;
using akseq::codec::n64::N64BlobKind;
using akseq::codec::n64::N64DescriptorEntry;
using akseq::codec::n64::N64DescriptorKind;
using akseq::codec::n64::N64DescriptorTable;
using akseq::codec::n64::N64SetImage;
using akseq::codec::n64::N64SetInput;
using akseq::codec::n64::N64SfxCatalogue;
using akseq::codec::n64::N64SfxKind;
using akseq::codec::n64::N64SfxOptions;
using akseq::codec::n64::N64SfxRow;

int gFailures = 0;

void check(bool ok, const std::string& what) {
  if (ok) {
    std::printf("PASS %s\n", what.c_str());
  } else {
    std::printf("FAIL %s\n", what.c_str());
    ++gFailures;
  }
}

// ---- byte helpers ------------------------------------------------------------------------------

void putU16(std::vector<std::uint8_t>& bytes, std::size_t offset, std::uint16_t value) {
  bytes[offset] = static_cast<std::uint8_t>(value >> 8);
  bytes[offset + 1] = static_cast<std::uint8_t>(value & 0xFFu);
}

void putU32(std::vector<std::uint8_t>& bytes, std::size_t offset, std::uint32_t value) {
  bytes[offset] = static_cast<std::uint8_t>(value >> 24);
  bytes[offset + 1] = static_cast<std::uint8_t>(value >> 16);
  bytes[offset + 2] = static_cast<std::uint8_t>(value >> 8);
  bytes[offset + 3] = static_cast<std::uint8_t>(value & 0xFFu);
}

void putF32(std::vector<std::uint8_t>& bytes, std::size_t offset, float value) {
  std::uint32_t bits = 0;
  std::memcpy(&bits, &value, sizeof(bits));
  putU32(bytes, offset, bits);
}

// SM64 sequence-0 soundref layout (docs/165 §12): 8 u16 tables, 112/56/64/128/40/128/32/64 entries.
struct SoundrefBlock {
  std::uint32_t offset;
  std::uint32_t entries;
};

constexpr std::array<SoundrefBlock, 8> kBlocks = {{
    {0x014C, 112}, {0x08F6, 56}, {0x0BB4, 64}, {0x0F8E, 128},
    {0x1AF3, 40},  {0x1E4E, 128}, {0x2971, 32}, {0x2B1D, 64},
}};
constexpr std::size_t kSeq0Bytes = 0x2B9D;  // last block end: 0x2B1D + 64 * 2

[[nodiscard]] std::uint16_t scriptOffsetFor(std::size_t block, std::size_t entry) {
  return static_cast<std::uint16_t>(0x0300 + block * 0x0400 + entry * 2);
}

// The synthetic sound-player blob: the documented US layout, filled with deterministic script offsets.
[[nodiscard]] std::vector<std::uint8_t> makeSm64SoundPlayer() {
  std::vector<std::uint8_t> sequence(kSeq0Bytes, 0);
  for (std::size_t block = 0; block < kBlocks.size(); ++block) {
    for (std::size_t entry = 0; entry < kBlocks[block].entries; ++entry) {
      putU16(sequence, kBlocks[block].offset + 2 * entry, scriptOffsetFor(block, entry));
    }
  }
  return sequence;
}

[[nodiscard]] akseq::base::Result<N64SetImage> makeSet(const std::vector<N64SetInput>& inputs,
                                                       MmlAbiId abi) {
  return akseq::codec::n64::buildSetImage(inputs, abi, "synthetic n64_sfx test", "in-test bytes");
}

[[nodiscard]] N64SetInput input(N64BlobKind kind, const std::string& name,
                                const std::vector<std::uint8_t>& bytes) {
  N64SetInput blob;
  blob.kind = kind;
  blob.name = name;
  blob.bytes = std::span<const std::uint8_t>(bytes.data(), bytes.size());
  return blob;
}

// A minimal but parser-valid Zelda64 soundfont with only an SFX list: 16-byte header (no drums, no
// instruments) + numSfx TunedSample records at 0x10. Samples are all "none" so no sample header is needed;
// the enumeration only needs the list's length and indices (docs/166 §7.2).
[[nodiscard]] std::vector<std::uint8_t> makeZeldaSoundfont(int numSfx) {
  std::vector<std::uint8_t> blob(0x10 + 8 * static_cast<std::size_t>(numSfx), 0);
  putU32(blob, 0, 0);   // drum pointer-list base: unused with 0 drums
  putU32(blob, 4, 0x10);  // SFX list base (must be 16-byte aligned)
  return blob;
}

[[nodiscard]] N64DescriptorEntry zeldaFontEntry(std::size_t blobBytes, int numSfx) {
  N64DescriptorEntry entry;
  entry.romAddr = 0;
  entry.size = static_cast<std::uint32_t>(blobBytes);
  entry.medium = 2;  // cart
  entry.cachePolicy = 2;
  entry.shortData1 = static_cast<std::int16_t>((0 << 8) | 0xFF);  // banks (0, none)
  entry.shortData2 = 0;  // 0 instruments, 0 drums
  entry.shortData3 = static_cast<std::int16_t>(numSfx);
  return entry;
}

[[nodiscard]] std::vector<std::uint8_t> makeZeldaTables(const std::vector<N64DescriptorEntry>& fonts) {
  N64DescriptorTable table;
  table.kind = N64DescriptorKind::SoundfontTable;
  table.entries = fonts;
  const std::array<N64DescriptorTable, 1> tables = {table};
  auto payload = akseq::codec::n64::serializeAudioTables(
      std::span<const N64DescriptorTable>(tables.data(), tables.size()), MmlAbiId::Oot);
  if (!payload.ok()) {
    return {};
  }
  return *payload;
}

[[nodiscard]] akseq::base::Result<N64SetImage> makeZeldaSet(int numSfxFont0, int numSfxFont1) {
  const auto font0 = makeZeldaSoundfont(numSfxFont0);
  const auto font1 = makeZeldaSoundfont(numSfxFont1);
  const std::vector<N64DescriptorEntry> descriptors = {zeldaFontEntry(font0.size(), numSfxFont0),
                                                       zeldaFontEntry(font1.size(), numSfxFont1)};
  const auto tables = makeZeldaTables(descriptors);
  if (tables.empty()) {
    akseq::base::Result<N64SetImage> failed;
    failed.error.code = akseq::base::Code::CorruptHeader;
    failed.error.detail = "synthetic descriptor payload failed to serialize";
    return failed;
  }
  std::vector<N64SetInput> inputs;
  inputs.push_back(input(N64BlobKind::AudioTables, "tables", tables));
  inputs.push_back(input(N64BlobKind::Soundfont, "font0", font0));
  inputs.push_back(input(N64BlobKind::Soundfont, "font1", font1));
  return makeSet(inputs, MmlAbiId::Oot);
}

// ---- SM64 tests --------------------------------------------------------------------------------

void testSm64HappyPath() {
  const auto sequence = makeSm64SoundPlayer();
  const std::vector<N64SetInput> inputs = {input(N64BlobKind::Sequence, "00_sound_player", sequence)};
  const auto set = makeSet(inputs, MmlAbiId::Sm64);
  check(set.ok(), "sm64 fixture: set image builds");
  if (!set.ok()) {
    return;
  }
  const auto catalogue = akseq::codec::n64::enumerateN64SoundEffects(*set);
  check(catalogue.ok(), "sm64: enumeration succeeds");
  if (!catalogue.ok()) {
    return;
  }
  check(catalogue->rows.size() == 625, "sm64: 624 engine-script rows + 1 unenumerable row = 625");
  int engineRows = 0;
  int unenumerableRows = 0;
  std::array<int, 8> perBlock{};
  bool engineRowsHonest = true;
  bool engineRowsLocated = true;
  std::string lastId;
  std::uint32_t lastOffset = 0;
  for (const N64SfxRow& row : catalogue->rows) {
    if (row.kind == N64SfxKind::EngineScript) {
      ++engineRows;
      if (row.soundrefBlock >= 0 && row.soundrefBlock < 8) {
        ++perBlock[static_cast<std::size_t>(row.soundrefBlock)];
      }
      engineRowsHonest = engineRowsHonest && !row.id.empty() && row.displayName.empty();
      engineRowsLocated = engineRowsLocated && row.sourceKind == N64BlobKind::Sequence &&
                          row.blobIndex == 0;
      lastId = row.id;
      lastOffset = row.scriptOffset;
    } else if (row.kind == N64SfxKind::EngineIoUnenumerable) {
      ++unenumerableRows;
      check(row.id == "ENGINE_ONLY_SFX" && !row.note.empty() &&
                row.note.find("not statically enumerable") != std::string::npos,
            "sm64: unenumerable class is one labelled row with its not-enumerable explanation");
    }
  }
  check(engineRowsHonest, "sm64: every engine row carries an honest id and no fabricated name");
  check(engineRowsLocated, "sm64: every engine row points at the sequence-0 blob");
  check(engineRows == 624, "sm64: 624 engine-script entries (docs/165 §12)");
  check(unenumerableRows == 1, "sm64: exactly one unenumerable-class row");
  check(perBlock == std::array<int, 8>{112, 56, 64, 128, 40, 128, 32, 64},
        "sm64: per-block distribution 112/56/64/128/40/128/32/64");
  check(catalogue->rows.front().id == "SOUNDREF_0_000",
        "sm64: first row is block 0 entry 0");
  check(lastId == "SOUNDREF_7_063", "sm64: last engine row is block 7 entry 63");
  check(lastOffset == scriptOffsetFor(7, 63), "sm64: script offset is the table's u16 value");
  check(catalogue->rows.front().scriptOffset == scriptOffsetFor(0, 0),
        "sm64: block 0 entry 0 script offset");
  check(catalogue->reportLine.find("624") != std::string::npos &&
            catalogue->reportLine.find("0 fabricated") != std::string::npos,
        "sm64: report line states the enumerated count and zero fabrication");
  check(catalogue->diagnostics.empty(), "sm64: happy path has no diagnostics");

  // includeEngineIoRow = false removes the class marker (and only it).
  N64SfxOptions withoutEngineRow;
  withoutEngineRow.includeEngineIoRow = false;
  const auto rowsOnly = akseq::codec::n64::listN64SoundEffects(*set, withoutEngineRow);
  check(rowsOnly.size() == 624, "sm64: includeEngineIoRow=false -> 624 rows, no class row");

  // Determinism: two enumerations produce the same id/kind sequence.
  const auto again = akseq::codec::n64::enumerateN64SoundEffects(*set);
  bool sameRows = again.ok() && again->rows.size() == catalogue->rows.size();
  if (sameRows) {
    for (std::size_t i = 0; i < catalogue->rows.size(); ++i) {
      if (catalogue->rows[i].id != again->rows[i].id ||
          catalogue->rows[i].kind != again->rows[i].kind) {
        sameRows = false;
        break;
      }
    }
  }
  check(sameRows, "sm64: enumeration is deterministic");

  // Row label helper: no source names exist in an extracted set, so the honest id is the label.
  check(akseq::codec::n64::n64SfxRowLabel(catalogue->rows.front()) == "SOUNDREF_0_000",
        "sm64: row label falls back to the honest id");
}

void testSm64Degenerate() {
  // A short sequence 0 is not a refusal: zero fabricated rows + one honest explanation.
  {
    auto shortSequence = makeSm64SoundPlayer();
    shortSequence.resize(0x100);
    const std::vector<N64SetInput> inputs = {
        input(N64BlobKind::Sequence, "00_sound_player_short", shortSequence)};
    const auto set = makeSet(inputs, MmlAbiId::Sm64);
    check(set.ok(), "sm64 degenerate: short-sequence set builds");
    if (set.ok()) {
      const auto catalogue = akseq::codec::n64::enumerateN64SoundEffects(*set);
      check(catalogue.ok(), "sm64 degenerate: short sequence 0 still enumerates (honest path)");
      if (catalogue.ok()) {
        int engineRows = 0;
        for (const N64SfxRow& row : catalogue->rows) {
          if (row.kind == N64SfxKind::EngineScript) {
            ++engineRows;
          }
        }
        check(engineRows == 0, "sm64 degenerate: zero fabricated script rows from a short blob");
        check(catalogue->rows.size() == 1 &&
                  catalogue->rows.front().kind == N64SfxKind::EngineIoUnenumerable,
              "sm64 degenerate: only the unenumerable summary row remains");
        check(!catalogue->diagnostics.empty(), "sm64 degenerate: a diagnostic explains the short blob");
        check(catalogue->reportLine.find("0 of 624") != std::string::npos,
              "sm64 degenerate: report line says 0 of 624 entries were readable");
      }
    }
  }
  // No Sequence blob at all is a named refusal.
  {
    const auto font = makeZeldaSoundfont(1);
    const std::vector<N64SetInput> inputs = {input(N64BlobKind::Soundfont, "font0", font)};
    const auto set = makeSet(inputs, MmlAbiId::Sm64);
    check(set.ok(), "sm64 no-sequence: set builds");
    if (set.ok()) {
      const auto catalogue = akseq::codec::n64::enumerateN64SoundEffects(*set);
      check(!catalogue.ok() && catalogue.error.code == Code::CorruptHeader,
            "sm64 no-sequence: refusal names the missing Sequence blob");
    }
  }
  // A bad sound-player blob index is a named refusal.
  {
    const auto sequence = makeSm64SoundPlayer();
    const std::vector<N64SetInput> inputs = {input(N64BlobKind::Sequence, "00_sound_player", sequence)};
    const auto set = makeSet(inputs, MmlAbiId::Sm64);
    N64SfxOptions options;
    options.sm64SoundPlayerBlobIndex = 3;
    if (set.ok()) {
      const auto catalogue = akseq::codec::n64::enumerateN64SoundEffects(*set, options);
      check(!catalogue.ok() && catalogue.error.code == Code::CorruptHeader,
            "sm64 bad blob index: refusal names the out-of-range sequence blob");
    }
  }
}

// ---- Zelda64 tests -----------------------------------------------------------------------------

void testZeldaHappyPath() {
  const auto set = makeZeldaSet(2, 1);
  check(set.ok(), "zelda fixture: set image builds");
  if (!set.ok()) {
    return;
  }
  const auto catalogue = akseq::codec::n64::enumerateN64SoundEffects(*set);
  check(catalogue.ok(), "zelda: enumeration succeeds");
  if (!catalogue.ok()) {
    return;
  }
  check(catalogue->rows.size() == 4, "zelda: 2 font-0 + 1 font-1 SFX rows + 1 unenumerable row = 4");
  int fontRows = 0;
  int font0Rows = 0;
  int font1Rows = 0;
  int unenumerableRows = 0;
  bool fontRowsLocated = true;
  bool fontRowsIndexed = true;
  for (const N64SfxRow& row : catalogue->rows) {
    if (row.kind == N64SfxKind::FontSfxList) {
      ++fontRows;
      fontRowsLocated = fontRowsLocated && row.sourceKind == N64BlobKind::Soundfont &&
                        row.blobIndex == row.fontId;
      fontRowsIndexed = fontRowsIndexed && row.sfxListIndex >= 0 && row.sampleIndex <= 0;
      if (row.fontId == 0) {
        ++font0Rows;
      } else if (row.fontId == 1) {
        ++font1Rows;
      }
    } else if (row.kind == N64SfxKind::EngineIoUnenumerable) {
      ++unenumerableRows;
      check(row.id == "ENGINE_ONLY_SFX" && !row.note.empty(),
            "zelda: unenumerable class is one labelled row");
    }
  }
  check(fontRowsLocated, "zelda: every font row points at its soundfont blob");
  check(fontRowsIndexed, "zelda: every font row carries the SFX-list index and resolved sample index");
  check(fontRows == 3, "zelda: 3 font SFX rows");
  check(font0Rows == 2 && font1Rows == 1, "zelda: per-font distribution 2 + 1");
  check(unenumerableRows == 1, "zelda: exactly one unenumerable-class row");
  check(catalogue->rows[0].id == "FONT_SFX_0_000" && catalogue->rows[1].id == "FONT_SFX_0_001" &&
            catalogue->rows[2].id == "FONT_SFX_1_000",
        "zelda: row ids are font-major and indexed");
  check(catalogue->reportLine.find("3 font SFX entries") != std::string::npos &&
            catalogue->reportLine.find("0 fabricated") != std::string::npos,
        "zelda: report line states the enumerated count and zero fabrication");
  check(catalogue->diagnostics.empty(), "zelda: happy path has no diagnostics");

  // The same rows when the caller passes pre-parsed descriptor tables (the "when available" path).
  const auto payload = akseq::codec::n64::parseAudioTables(set->blob(N64BlobKind::AudioTables, 0));
  check(payload.ok(), "zelda: fixture descriptor payload parses");
  if (payload.ok()) {
    N64SfxOptions options;
    options.descriptorTables = &*payload;
    const auto preParsed = akseq::codec::n64::enumerateN64SoundEffects(*set, options);
    check(preParsed.ok() && preParsed->rows.size() == 4,
          "zelda: pre-parsed descriptor tables give the same 4 rows");
  }

  N64SfxOptions withoutEngineRow;
  withoutEngineRow.includeEngineIoRow = false;
  check(akseq::codec::n64::listN64SoundEffects(*set, withoutEngineRow).size() == 3,
        "zelda: includeEngineIoRow=false -> 3 font rows, no class row");
}

void testZeldaDegenerateAndRefusals() {
  // Deliberate break: truncating soundfont 0 must drop its two rows (the pinned count 4 would fail).
  {
    const auto good = makeZeldaSet(2, 1);
    check(good.ok(), "zelda break: good set builds");
    if (good.ok()) {
      const auto font0 = makeZeldaSoundfont(2);
      const auto font1 = makeZeldaSoundfont(1);
      std::vector<std::uint8_t> truncated = font0;
      truncated.resize(0x10);  // SFX list base == blob size: parse refusal
      const auto tables = makeZeldaTables(
          {zeldaFontEntry(font0.size(), 2), zeldaFontEntry(font1.size(), 1)});
      const std::vector<N64SetInput> inputs = {
          input(N64BlobKind::AudioTables, "tables", tables),
          input(N64BlobKind::Soundfont, "font0_broken", truncated),
          input(N64BlobKind::Soundfont, "font1", font1)};
      const auto brokenSet = makeSet(inputs, MmlAbiId::Oot);
      check(brokenSet.ok(), "zelda break: broken set builds");
      if (brokenSet.ok()) {
        const auto catalogue = akseq::codec::n64::enumerateN64SoundEffects(*brokenSet);
        check(catalogue.ok(), "zelda break: enumeration stays total on a broken soundfont");
        if (catalogue.ok()) {
          check(catalogue->rows.size() != 4,
                "zelda break: dropping font 0's SFX list changes the row count (pinned 4 fails)");
          check(catalogue->rows.size() == 2,
                "zelda break: 1 font-1 row + 1 unenumerable row remain");
          check(!catalogue->diagnostics.empty() &&
                    catalogue->diagnostics.front().find("soundfont 0") != std::string::npos,
                "zelda break: the diagnostic names soundfont 0");
        }
      }
    }
  }
  // A descriptor/blob size mismatch is diagnosed, not guessed.
  {
    const auto font0 = makeZeldaSoundfont(2);
    const auto font1 = makeZeldaSoundfont(1);
    auto descriptors = std::vector<N64DescriptorEntry>{zeldaFontEntry(font0.size(), 2),
                                                       zeldaFontEntry(font1.size(), 1)};
    descriptors[0].size = static_cast<std::uint32_t>(font0.size() + 0x10);  // wrong size
    const auto tables = makeZeldaTables(descriptors);
    const std::vector<N64SetInput> inputs = {
        input(N64BlobKind::AudioTables, "tables", tables),
        input(N64BlobKind::Soundfont, "font0", font0),
        input(N64BlobKind::Soundfont, "font1", font1)};
    const auto set = makeSet(inputs, MmlAbiId::Oot);
    if (set.ok()) {
      const auto catalogue = akseq::codec::n64::enumerateN64SoundEffects(*set);
      check(catalogue.ok() && catalogue->rows.size() == 2 &&
                !catalogue->diagnostics.empty(),
            "zelda size mismatch: font 0 skipped with a diagnostic (1 font row + class row)");
    }
  }
  // Named refusals for degenerate sets.
  {
    const N64SetImage empty;
    const auto catalogue = akseq::codec::n64::enumerateN64SoundEffects(empty);
    check(!catalogue.ok() && catalogue.error.code == Code::TooSmall,
          "refusal: an empty set image -> TooSmall");
  }
  {
    const auto sequence = makeSm64SoundPlayer();
    const std::vector<N64SetInput> inputs = {input(N64BlobKind::Sequence, "seq", sequence)};
    auto set = makeSet(inputs, MmlAbiId::Sm64);
    if (set.ok()) {
      set->abiHint = MmlAbiId::Unknown;
      const auto catalogue = akseq::codec::n64::enumerateN64SoundEffects(*set);
      check(!catalogue.ok() && catalogue.error.code == Code::UnsupportedValue,
            "refusal: MmlAbiId::Unknown -> UnsupportedValue (no model can be chosen)");
    }
  }
  {
    const auto font = makeZeldaSoundfont(1);
    const std::vector<N64SetInput> inputs = {input(N64BlobKind::Soundfont, "font0", font)};
    const auto set = makeSet(inputs, MmlAbiId::Oot);
    if (set.ok()) {
      const auto catalogue = akseq::codec::n64::enumerateN64SoundEffects(*set);
      check(!catalogue.ok() && catalogue.error.code == Code::CorruptHeader,
            "refusal: Zelda64 without an AudioTables blob -> CorruptHeader");
    }
  }
  {
    // AudioTables present but carrying no SoundfontTable descriptor.
    N64DescriptorTable noFontTable;
    noFontTable.kind = N64DescriptorKind::SequenceFontList;
    noFontTable.aux = {1, 2, 3, 4};
    const std::array<N64DescriptorTable, 1> tables = {noFontTable};
    auto payload = akseq::codec::n64::serializeAudioTables(tables, MmlAbiId::Oot);
    if (payload.ok()) {
      const auto font = makeZeldaSoundfont(1);
      const std::vector<N64SetInput> inputs = {
          input(N64BlobKind::AudioTables, "tables", *payload),
          input(N64BlobKind::Soundfont, "font0", font)};
      const auto set = makeSet(inputs, MmlAbiId::Oot);
      if (set.ok()) {
        const auto catalogue = akseq::codec::n64::enumerateN64SoundEffects(*set);
        check(!catalogue.ok() && catalogue.error.code == Code::CorruptHeader,
              "refusal: AudioTables without a SoundfontTable -> CorruptHeader");
      }
    }
  }
  {
    // A malformed AudioTables payload propagates the parser's named error.
    const std::vector<std::uint8_t> malformed = {'N', '6', '4', 'D'};
    const auto font = makeZeldaSoundfont(1);
    const std::vector<N64SetInput> inputs = {
        input(N64BlobKind::AudioTables, "tables", malformed),
        input(N64BlobKind::Soundfont, "font0", font)};
    const auto set = makeSet(inputs, MmlAbiId::Oot);
    if (set.ok()) {
      const auto catalogue = akseq::codec::n64::enumerateN64SoundEffects(*set);
      check(!catalogue.ok() && catalogue.error.code == Code::TooSmall &&
                catalogue.error.detail.find("AudioTables") != std::string::npos,
            "refusal: malformed AudioTables payload propagates its named error");
    }
  }
  {
    const auto tables = makeZeldaTables({});
    const std::vector<N64SetInput> inputs = {input(N64BlobKind::AudioTables, "tables", tables)};
    const auto set = makeSet(inputs, MmlAbiId::Oot);
    if (set.ok()) {
      const auto catalogue = akseq::codec::n64::enumerateN64SoundEffects(*set);
      check(!catalogue.ok() && catalogue.error.code == Code::CorruptHeader,
            "refusal: Zelda64 without any Soundfont blob -> CorruptHeader");
    }
  }
}

// ---- kind names / misc -------------------------------------------------------------------------

void testSmallHelpers() {
  check(std::string(akseq::codec::n64::n64SfxKindName(N64SfxKind::FontSfxList)) == "FontSfxList" &&
            std::string(akseq::codec::n64::n64SfxKindName(N64SfxKind::EngineScript)) == "EngineScript" &&
            std::string(akseq::codec::n64::n64SfxKindName(N64SfxKind::EngineIoUnenumerable)) ==
                "EngineIoUnenumerable",
        "kinds: names are stable");
  N64SfxRow named;
  named.id = "A";
  named.displayName = "B";
  check(akseq::codec::n64::n64SfxRowLabel(named) == "B",
        "labels: a source name wins when present");
}

}  // namespace

int main() {
  std::printf("n64_sfx: N64 sound-effect enumeration tests (synthetic, CI-runnable)\n");
  testSm64HappyPath();
  testSm64Degenerate();
  testZeldaHappyPath();
  testZeldaDegenerateAndRefusals();
  testSmallHelpers();
  if (gFailures == 0) {
    std::printf("n64_sfx: PASS (all checks)\n");
    return 0;
  }
  std::printf("n64_sfx: FAIL (%d checks)\n", gFailures);
  return 1;
}
