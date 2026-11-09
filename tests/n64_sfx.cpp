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

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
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

// ---- N7b: the one-document decode (synthetic fixtures) ------------------------------------------
//
// What a deliberate break would do (AGENTS §5):
//   * a decode that returns the music sequence or an empty model instead of the row's own document makes the
//     pinned track/note/gate counts fail and prints both;
//   * a font SFX decode that never builds the bank fails the pinned articulation count / hasBank;
//   * a soundref decode that walks the wrong offset (the wrapper trick) fails the pinned script offset, note
//     key, gate or program of the first row and the "624 of 624 decode" count;
//   * a fabricated document for the EngineIoUnenumerable class row fails its named-refusal check;
//   * a catalogue that invents ids or marks the honest summary row verified fails the row-identity checks.

using akseq::codec::n64::catalogueFromN64SoundEffects;
using akseq::codec::n64::catalogueN64SoundEffects;
using akseq::codec::n64::decodeN64SoundEffect;
using akseq::codec::n64::N64Import;
using akseq::codec::n64::N64SfxDecodeOptions;
using akseq::codec::n64::N64UseKind;

// The decodable SM64 sound-player fixture: the same documented soundref layout as `makeSm64SoundPlayer`, but
// every one of the 624 table entries points at a REAL little channel script + layer script pair placed after
// the last table (0x2B9D), so a decode of any row has genuine code to walk. `breakEntry` (>= 0) replaces that
// one entry's channel script with a `chan_setlayer` whose target is outside the blob, which is a named walker
// refusal (TrackOutOfRange) - the "an offered row that cannot decode is refused, never fabricated" case.
constexpr std::size_t kScriptBase = 0x2C00;  // after the last soundref table's end (0x2B9D)
constexpr std::size_t kChannelScriptBytes = 7;
constexpr std::size_t kLayerScriptBytes = 5;
constexpr std::size_t kEntryStride = kChannelScriptBytes + kLayerScriptBytes;

[[nodiscard]] std::size_t scriptOffsetOfEntry(std::size_t entry) { return kScriptBase + entry * kEntryStride; }

[[nodiscard]] std::vector<std::uint8_t> makeSm64DecodableSoundPlayer(int breakEntry) {
  std::size_t entries = 0;
  for (const SoundrefBlock& block : kBlocks) entries += block.entries;
  std::vector<std::uint8_t> sequence(kScriptBase + entries * kEntryStride, 0);
  std::size_t entry = 0;
  for (std::size_t block = 0; block < kBlocks.size(); ++block) {
    for (std::size_t inside = 0; inside < kBlocks[block].entries; ++inside, ++entry) {
      const std::size_t channelAt = scriptOffsetOfEntry(entry);
      const std::size_t layerAt = channelAt + kChannelScriptBytes;
      putU16(sequence, kBlocks[block].offset + 2 * inside, static_cast<std::uint16_t>(channelAt));
      if (static_cast<int>(entry) == breakEntry) {
        sequence[channelAt] = 0x90;  // chan_setlayer 0, 0xFFFF: a target outside the stream
        sequence[channelAt + 1] = 0xFF;
        sequence[channelAt + 2] = 0xFF;
        continue;
      }
      const int instrument = 0x10 + static_cast<int>(inside % 16);
      const int pitch = static_cast<int>(inside % 64);
      // channel script: chan_largenoteson; chan_setinstr <operand>; chan_setlayer 0, <layer>; chan_end
      sequence[channelAt + 0] = 0xC4;
      sequence[channelAt + 1] = 0xC1;
      sequence[channelAt + 2] = static_cast<std::uint8_t>(instrument);
      sequence[channelAt + 3] = 0x90;
      sequence[channelAt + 4] = static_cast<std::uint8_t>((layerAt >> 8) & 0xFFu);
      sequence[channelAt + 5] = static_cast<std::uint8_t>(layerAt & 0xFFu);
      sequence[channelAt + 6] = 0xFF;
      // layer script: layer_note0 <pitch>, delay 96, velocity 80, gate 0x80 (= 48 ticks of sound), end
      sequence[layerAt + 0] = static_cast<std::uint8_t>(pitch);
      sequence[layerAt + 1] = 0x60;  // var delay 96 -> gate = 0x80 * 96 / 256 = 48 ticks
      sequence[layerAt + 2] = 0x50;  // velocity 80
      sequence[layerAt + 3] = 0x80;  // gate fraction 0x80 (full)
      sequence[layerAt + 4] = 0xFF;
    }
  }
  return sequence;
}

[[nodiscard]] akseq::base::Result<N64SetImage> makeSm64DecodableSet(int breakEntry) {
  const std::vector<std::uint8_t> sequence = makeSm64DecodableSoundPlayer(breakEntry);
  const std::vector<N64SetInput> inputs = {input(N64BlobKind::Sequence, "00_sound_player", sequence)};
  return makeSet(inputs, MmlAbiId::Sm64);
}

// The first note the decoded document carries (the canonical model's Category::Note events), or nullptr.
[[nodiscard]] const akseq::codec::akao::Event* firstNoteEvent(const N64Import& imported) {
  for (const akseq::codec::akao::Track& track : imported.sequence.tracks) {
    for (const akseq::codec::akao::Event& event : track.events) {
      if (event.category == akseq::codec::akao::Category::Note) return &event;
    }
  }
  return nullptr;
}

[[nodiscard]] bool reportContains(const N64Import& imported, const std::string& needle) {
  for (const std::string& line : imported.stats.diagnostics) {
    if (line.find(needle) != std::string::npos) return true;
  }
  return false;
}

void testSm64DecodeSynthetic() {
  const auto set = makeSm64DecodableSet(-1);
  check(set.ok(), "n7b sm64: decodable fixture set builds");
  if (!set.ok()) {
    return;
  }
  const auto catalogue = akseq::codec::n64::enumerateN64SoundEffects(*set);
  check(catalogue.ok(), "n7b sm64: enumeration succeeds");
  if (!catalogue.ok()) {
    return;
  }
  int offered = 0;
  for (const N64SfxRow& row : catalogue->rows) {
    if (row.kind == N64SfxKind::EngineScript) ++offered;
  }
  check(offered == 624, "n7b sm64: 624 engine-script rows are offered");

  int decoded = 0;
  int emptyDocuments = 0;
  int bankBuiltRows = 0;
  std::string firstFailure;
  for (const N64SfxRow& row : catalogue->rows) {
    if (row.kind != N64SfxKind::EngineScript) continue;
    const auto decodedRow = decodeN64SoundEffect(*set, row);
    if (!decodedRow.ok()) {
      if (firstFailure.empty()) firstFailure = row.id + ": " + decodedRow.error.detail;
      continue;
    }
    ++decoded;
    if (decodedRow->sequence.tracks.empty() || decodedRow->stats.notes <= 0) ++emptyDocuments;
    if (decodedRow->hasBank) ++bankBuiltRows;
  }
  check(decoded == 624, "n7b sm64: all 624 offered rows decode to a document");
  if (decoded != 624) std::printf("  first failure: %s\n", firstFailure.c_str());
  check(emptyDocuments == 0, "n7b sm64: every decoded row is a non-empty sequence");
  check(bankBuiltRows == 0, "n7b sm64: a set with no .ctl/.tbl degrades the bank (hasBank=false)");

  // Pin ONE row's exact document: block 0 entry 0 -> channel script at 0x2C00 -> layer note pitch 0,
  // instrument 0x10, delay 96 ticks, velocity 80, gate 0x80 -> 48-tick gate.
  const auto first = decodeN64SoundEffect(*set, catalogue->rows.front());
  check(first.ok(), "n7b sm64: block 0 entry 0 decodes");
  if (first.ok()) {
    check(first->sequence.tracks.size() == 1, "n7b sm64: first row document has 1 track");
    check(first->stats.notes == 1, "n7b sm64: first row document has 1 note");
    check(first->stats.programSites == 1,
          "n7b sm64: first row states its program (chan_setinstr; the shared mapper emits no 0xA1 - N3)");
    check(first->stats.decode.commands == 8, "n7b sm64: first row walk = 8 commands");
    check(first->stats.decode.notes == 1, "n7b sm64: first row walk = 1 note");
    check(first->stats.decode.unknownCommands == 0, "n7b sm64: first row walk = 0 unknown bytes");
    const akseq::codec::akao::Event* note = firstNoteEvent(*first);
    check(note != nullptr, "n7b sm64: first row carries a note event");
    if (note != nullptr) {
      check(note->key == 0, "n7b sm64: first row note key 0");
      check(note->duration == 48, "n7b sm64: first row note gate 48 ticks (0x80 * 96 / 256)");
      check(note->duration >= 1, "n7b sm64: first row gate >= 1 tick");
    }
    check(!first->hasBank && first->bankLabel.find("EMPTY") != std::string::npos,
          "n7b sm64: first row bank is honestly empty (no .ctl/.tbl in this set)");
    check(reportContains(*first, "sfx: SOUNDREF_0_000"), "n7b sm64: report names the row id");
    check(reportContains(*first, "channel script at sequence offset 0x2c00"),
          "n7b sm64: report names the decoded script offset");
    check(reportContains(*first, "soundref block 0 entry 0"), "n7b sm64: report names the table entry");
    check(reportContains(*first, "bank: EMPTY"), "n7b sm64: report carries the named empty-bank line");
  }

  // The last offered row is block 7 entry 63, whose script is the fixture's last pair.
  const N64SfxRow& last = catalogue->rows[catalogue->rows.size() - 2];
  check(last.id == "SOUNDREF_7_063", "n7b sm64: last offered row is block 7 entry 63");
  const auto lastDecoded = decodeN64SoundEffect(*set, last);
  check(lastDecoded.ok() && lastDecoded->stats.notes == 1, "n7b sm64: last offered row decodes with 1 note");
  if (lastDecoded.ok()) {
    const akseq::codec::akao::Event* note = firstNoteEvent(*lastDecoded);
    check(note != nullptr && note->key == 63, "n7b sm64: last row note key 63");
  }

  // The honest class row has no document: a decode of it is a named refusal, never a fabricated effect.
  const N64SfxRow& classRow = catalogue->rows.back();
  check(classRow.kind == N64SfxKind::EngineIoUnenumerable, "n7b sm64: the class row is last");
  const auto classDecode = decodeN64SoundEffect(*set, classRow);
  check(!classDecode.ok() && classDecode.error.code == Code::UnsupportedValue &&
            classDecode.error.detail.find("class marker") != std::string::npos,
        "n7b sm64: the unenumerable class row is refused by name");

  // A row enumerated from a different sequence blob than the decode options name is refused, not misread.
  N64SfxRow mismatched = catalogue->rows.front();
  mismatched.blobIndex = 1;
  const auto mismatchedDecode = decodeN64SoundEffect(*set, mismatched);
  check(!mismatchedDecode.ok() && mismatchedDecode.error.code == Code::UnsupportedValue &&
            mismatchedDecode.error.detail.find("blob") != std::string::npos,
        "n7b sm64: a row from another Sequence blob is refused by name");
}

void testSm64DecodeBrokenScript() {
  // Break global entry 17 (block 0 entry 17): its channel script targets a script past the stream.
  const auto set = makeSm64DecodableSet(17);
  check(set.ok(), "n7b sm64 break: broken-script fixture builds");
  if (!set.ok()) {
    return;
  }
  const auto catalogue = akseq::codec::n64::enumerateN64SoundEffects(*set);
  if (!catalogue.ok()) {
    check(false, "n7b sm64 break: enumeration succeeds");
    return;
  }
  int offered = 0;
  int decoded = 0;
  int refused = 0;
  std::string refusedId;
  Code refusedCode = Code::Ok;
  for (const N64SfxRow& row : catalogue->rows) {
    if (row.kind != N64SfxKind::EngineScript) continue;
    ++offered;
    const auto decodedRow = decodeN64SoundEffect(*set, row);
    if (decodedRow.ok()) {
      ++decoded;
    } else {
      ++refused;
      refusedId = row.id;
      refusedCode = decodedRow.error.code;
    }
  }
  check(offered == 624, "n7b sm64 break: all 624 rows are still offered by the enumeration");
  check(decoded == 623, "n7b sm64 break: 623 of 624 offered rows decode");
  check(refused == 1 && refusedId == "SOUNDREF_0_017", "n7b sm64 break: exactly one row is refused");
  check(refusedCode == Code::TrackOutOfRange,
        "n7b sm64 break: the refusal is the walker's named TrackOutOfRange");
}

// ---- N7b: the Zelda64 font SFX bank fixture ------------------------------------------------------

constexpr std::size_t kZeldaSampleRecord = 0x20;
constexpr std::size_t kZeldaSampleBook = 0x30;

// One parser-valid Zelda64 soundfont with `numSfx` (<= 2) SFX-list entries pointing at ONE ADPCM sample
// record (book at 0x30, no loop: an 18-byte / 2-frame sample, so the transcode is a one-shot). `withSample`
// false makes both entries "none" (raw sample 0): the engine plays silence and the bank path must say so.
[[nodiscard]] std::vector<std::uint8_t> makeZeldaSfxSoundfont(int numSfx, bool withSample) {
  std::vector<std::uint8_t> blob(0x60, 0);
  putU32(blob, 0, 0);     // drum pointer-list base: unused with 0 drums
  putU32(blob, 4, 0x10);  // SFX list base (16-byte aligned)
  for (int i = 0; i < numSfx; ++i) {
    putU32(blob, 0x10 + 8 * static_cast<std::size_t>(i), withSample ? kZeldaSampleRecord : 0);
    putF32(blob, 0x14 + 8 * static_cast<std::size_t>(i), withSample ? 1.0F + static_cast<float>(i) : 0.0F);
  }
  if (withSample) {
    // Sample record: codec 0 (ADPCM), medium 0 (bank id 1), size 0x12 (2 frames of 9), payload at bank 0x10,
    // no loop record (loop offset 0), book at 0x30.
    putU32(blob, kZeldaSampleRecord + 0, 0x00000012u);
    putU32(blob, kZeldaSampleRecord + 4, 0x10);
    putU32(blob, kZeldaSampleRecord + 8, 0);
    putU32(blob, kZeldaSampleRecord + 12, kZeldaSampleBook);
    // AdpcmBook: order 2, one predictor, 16 coefficients (all zero), 8-byte tail padding (all zero).
    putU32(blob, kZeldaSampleBook + 0, 2);
    putU32(blob, kZeldaSampleBook + 4, 1);
  }
  return blob;
}

// The Audiotable segment: a 0x10-byte prefix then the sample's two 9-byte ADPCM frames (scale 2, predictor 0,
// zero codebook -> the decoder's output is code * 2; no refusal).
[[nodiscard]] std::vector<std::uint8_t> makeZeldaSampleBank() {
  std::vector<std::uint8_t> blob(0x10 + 0x12, 0);
  const std::array<std::uint8_t, 9> frame0 = {0x20, 0x01, 0x23, 0x45, 0x67, 0x89, 0xAB, 0xCD, 0xEF};
  const std::array<std::uint8_t, 9> frame1 = {0x20, 0xF0, 0xDE, 0xBC, 0x9A, 0x78, 0x56, 0x34, 0x12};
  for (std::size_t i = 0; i < frame0.size(); ++i) {
    blob[0x10 + i] = frame0[i];
    blob[0x10 + 9 + i] = frame1[i];
  }
  return blob;
}

[[nodiscard]] N64DescriptorEntry zeldaBankEntry(std::size_t blobBytes) {
  N64DescriptorEntry entry;
  entry.romAddr = 0;
  entry.size = static_cast<std::uint32_t>(blobBytes);
  entry.medium = 2;
  entry.cachePolicy = 2;
  return entry;
}

[[nodiscard]] std::vector<std::uint8_t> makeAudioTablesPayload(const std::vector<N64DescriptorTable>& tables) {
  auto payload = akseq::codec::n64::serializeAudioTables(
      std::span<const N64DescriptorTable>(tables.data(), tables.size()), MmlAbiId::Oot);
  if (!payload.ok()) {
    return {};
  }
  return *payload;
}

// A synthetic Zelda64 set whose font 0 carries a REAL, transcodable sample: the AudioTables descriptor
// (SoundfontTable + SampleBankTable), the soundfont blob and (when asked) the Audiotable blob.
[[nodiscard]] akseq::base::Result<N64SetImage> makeZeldaBankSet(bool withSample, bool includeSampleBank) {
  const auto font = makeZeldaSfxSoundfont(2, withSample);
  const auto bank = makeZeldaSampleBank();
  N64DescriptorTable fontTable;
  fontTable.kind = N64DescriptorKind::SoundfontTable;
  fontTable.entries = {zeldaFontEntry(font.size(), 2)};
  N64DescriptorTable bankTable;
  bankTable.kind = N64DescriptorKind::SampleBankTable;
  bankTable.entries = {zeldaBankEntry(bank.size())};
  const auto payload = makeAudioTablesPayload({fontTable, bankTable});
  if (payload.empty()) {
    akseq::base::Result<N64SetImage> failed;
    failed.error.code = akseq::base::Code::CorruptHeader;
    failed.error.detail = "synthetic descriptor payload failed to serialize";
    return failed;
  }
  std::vector<N64SetInput> inputs;
  inputs.push_back(input(N64BlobKind::AudioTables, "tables", payload));
  inputs.push_back(input(N64BlobKind::Soundfont, "font0", font));
  if (includeSampleBank) inputs.push_back(input(N64BlobKind::SampleBank, "bank", bank));
  return makeSet(inputs, MmlAbiId::Oot);
}

void testZeldaFontDecodeSynthetic() {
  const auto set = makeZeldaBankSet(true, true);
  check(set.ok(), "n7b zelda: bank fixture set builds");
  if (!set.ok()) {
    return;
  }
  const auto catalogue = akseq::codec::n64::enumerateN64SoundEffects(*set);
  check(catalogue.ok() && catalogue->rows.size() == 3,
        "n7b zelda: 2 font SFX rows + 1 class row = 3");
  if (!catalogue.ok() || catalogue->rows.size() != 3) {
    return;
  }
  const auto first = decodeN64SoundEffect(*set, catalogue->rows[0]);
  check(first.ok(), "n7b zelda: font 0 SFX-list 0 decodes");
  if (first.ok()) {
    check(first->sequence.tracks.size() == 1, "n7b zelda: first row document has 1 track");
    check(first->stats.notes == 1, "n7b zelda: first row document has 1 note");
    check(first->stats.programSites == 1,
          "n7b zelda: first row states its program (the SFX-list operand; the shared mapper emits no 0xA1)");
    check(first->stats.tempoEvents == 1, "n7b zelda: the stated default tempo is carried as one 0xE8 event");
    const akseq::codec::akao::Event* note = firstNoteEvent(*first);
    check(note != nullptr && note->duration == 48, "n7b zelda: first row gate 48 ticks (one stated beat)");
    check(first->hasBank, "n7b zelda: first row has a built bank (hasBank=true)");
    check(first->bank.articulations.size() == 1, "n7b zelda: first row bank has exactly 1 articulation");
    check(first->samples.size() == 1, "n7b zelda: first row bank transcoded exactly 1 sample use");
    check(first->programArtIds.size() == 1, "n7b zelda: first row program map has 1 articulation");
    check(first->bankLabel.find("font 0 SFX-list 0") != std::string::npos,
          "n7b zelda: the bank label names the row's TunedSample");
    check(reportContains(*first, "sfx: FONT_SFX_0_000"), "n7b zelda: report names the row id");
    check(reportContains(*first, "font 0 SFX-list 0"), "n7b zelda: report names the font SFX-list handle");
    check(reportContains(*first, "sample 0"), "n7b zelda: report names the resolved sample index");
    check(reportContains(*first, "tuning 1.000000"), "n7b zelda: report states the TunedSample tuning");
    check(reportContains(*first, "bank: built 1 articulation"), "n7b zelda: report states the built bank");
    check(!reportContains(*first, "sequence-only"),
          "n7b zelda: the mapper's stale sequence-only bank line is not left in the report");
    check(reportContains(*first, "the row's bank is built"),
          "n7b zelda: the program line names the row's built bank instead of the empty mode");
  }
  const auto second = decodeN64SoundEffect(*set, catalogue->rows[1]);
  check(second.ok() && second->hasBank && second->bank.articulations.size() == 1,
        "n7b zelda: font 0 SFX-list 1 also decodes with one articulation");
  if (second.ok()) {
    check(reportContains(*second, "tuning 2.000000"),
          "n7b zelda: the second entry's tuning is reported from its own TunedSample");
  }

  // The honest class row has no document.
  const auto classDecode = decodeN64SoundEffect(*set, catalogue->rows[2]);
  check(!classDecode.ok() && classDecode.error.code == Code::UnsupportedValue,
        "n7b zelda: the unenumerable class row is refused by name");
}

void testZeldaFontDecodeDegraded() {
  // (a) The set carries the soundfont but NO Audiotable segment: the document still decodes, the bank is
  // empty with a named line, and requireBank turns that into a named refusal.
  {
    const auto set = makeZeldaBankSet(true, false);
    check(set.ok(), "n7b zelda degrade: no-SampleBank set builds");
    if (set.ok()) {
      const auto rows = akseq::codec::n64::listN64SoundEffects(*set);
      check(rows.size() == 3, "n7b zelda degrade: enumeration still offers its rows");
      if (rows.size() == 3) {
        const auto decoded = decodeN64SoundEffect(*set, rows[0]);
        check(decoded.ok(), "n7b zelda degrade: the document still decodes without a sample bank");
        if (decoded.ok()) {
          check(!decoded->hasBank, "n7b zelda degrade: hasBank is false");
          check(decoded->bankLabel.find("EMPTY") != std::string::npos,
                "n7b zelda degrade: the bank label says the bank is empty");
          check(reportContains(*decoded, "bank: EMPTY"),
                "n7b zelda degrade: the report carries a NAMED empty-bank line");
          check(!reportContains(*decoded, "sequence-only"),
                "n7b zelda degrade: the mapper's stale sequence-only bank line is not left in the report");
        }
        N64SfxDecodeOptions requireBank;
        requireBank.requireBank = true;
        const auto refused = decodeN64SoundEffect(*set, rows[0], requireBank);
        check(!refused.ok() && refused.error.code == Code::UnsupportedValue &&
                  refused.error.detail.find("requireBank") != std::string::npos,
              "n7b zelda degrade: requireBank turns the empty bank into a named refusal");
      }
    }
  }
  // (b) A TunedSample with no sample ("none"): the document decodes, the report says the engine plays silence.
  {
    const auto set = makeZeldaBankSet(false, true);
    check(set.ok(), "n7b zelda none-sample: set builds");
    if (set.ok()) {
      const auto rows = akseq::codec::n64::listN64SoundEffects(*set);
      if (rows.size() == 3) {
        const auto decoded = decodeN64SoundEffect(*set, rows[0]);
        check(decoded.ok(), "n7b zelda none-sample: the document decodes");
        if (decoded.ok()) {
          check(!decoded->hasBank, "n7b zelda none-sample: no bank is built");
          check(reportContains(*decoded, "selects no sample") || reportContains(*decoded, "no sample"),
                "n7b zelda none-sample: the report names the no-sample TunedSample");
        }
      }
    }
  }
  // (c) A row whose handles do not resolve in this set is refused by name.
  {
    const auto set = makeZeldaBankSet(true, true);
    if (set.ok()) {
      const auto rows = akseq::codec::n64::listN64SoundEffects(*set);
      if (rows.size() == 3) {
        N64SfxRow badIndex = rows[0];
        badIndex.sfxListIndex = 9;
        const auto bad = decodeN64SoundEffect(*set, badIndex);
        check(!bad.ok() && bad.error.code == Code::UnsupportedValue &&
                  bad.error.detail.find("SFX-list") != std::string::npos,
              "n7b zelda: an out-of-range SFX-list index is refused by name");
        N64SfxRow badFont = rows[0];
        badFont.fontId = 7;
        const auto badFontDecoded = decodeN64SoundEffect(*set, badFont);
        check(!badFontDecoded.ok() && badFontDecoded.error.code == Code::CorruptHeader,
              "n7b zelda: an out-of-range font id is refused by name");
      }
    }
  }
  // (d) buildBank=false is a caller choice: sequence-only with a named line, never a silent empty bank.
  {
    const auto set = makeZeldaBankSet(true, true);
    if (set.ok()) {
      const auto rows = akseq::codec::n64::listN64SoundEffects(*set);
      if (rows.size() == 3) {
        N64SfxDecodeOptions noBank;
        noBank.buildBank = false;
        const auto decoded = decodeN64SoundEffect(*set, rows[0], noBank);
        check(decoded.ok() && !decoded->hasBank && reportContains(*decoded, "buildBank"),
              "n7b zelda: buildBank=false decodes sequence-only with a named line");
      }
    }
  }
}

// ---- N7b: the catalogue-row conversion -----------------------------------------------------------

void testCatalogueConversion() {
  // SM64: the catalogue offers exactly the enumerated rows, in order, with the class row unverified.
  {
    const auto set = makeSm64DecodableSet(-1);
    if (!set.ok()) {
      check(false, "n7b catalogue: sm64 fixture builds");
      return;
    }
    const auto enumerated = akseq::codec::n64::enumerateN64SoundEffects(*set);
    const auto catalogue = catalogueN64SoundEffects(*set);
    check(enumerated.ok() && catalogue.ok(), "n7b catalogue: sm64 catalogue converts");
    if (!enumerated.ok() || !catalogue.ok()) {
      return;
    }
    check(catalogue->music.empty(), "n7b catalogue: the music vector stays empty by contract");
    check(catalogue->soundEffects.size() == enumerated->rows.size(),
          "n7b catalogue: soundEffects has exactly the enumerated row count");
    check(catalogue->driverId == "n64", "n7b catalogue: driverId is the n64 driver id");
    check(catalogue->sourceName == set->sourceName,
          "n7b catalogue: sourceName comes from the set's provenance name");
    bool identityHolds = catalogue->soundEffects.size() == enumerated->rows.size();
    if (identityHolds) {
      for (std::size_t i = 0; i < enumerated->rows.size(); ++i) {
        const auto& row = catalogue->soundEffects[i];
        if (row.kind != akseq::collection::SongKind::SoundEffect ||
            row.sourceIndex != static_cast<int>(i) ||
            row.title != akseq::codec::n64::n64SfxRowLabel(enumerated->rows[i])) {
          identityHolds = false;
          break;
        }
      }
    }
    check(identityHolds,
          "n7b catalogue: every row is a SoundEffect with sourceIndex == its enumerated position and the honest label");
    const auto& last = catalogue->soundEffects.back();
    check(last.title == "ENGINE_ONLY_SFX" && !last.verified,
          "n7b catalogue: the honest engine-only summary row is kept but marked unverified");
    int unverified = 0;
    for (const auto& row : catalogue->soundEffects) {
      if (!row.verified) ++unverified;
    }
    check(unverified == 1, "n7b catalogue: only the class row is unverified (no fabricated ids)");
  }
  // Zelda64: same conversion over the font fixture.
  {
    const auto set = makeZeldaBankSet(true, true);
    if (!set.ok()) {
      check(false, "n7b catalogue: zelda fixture builds");
      return;
    }
    const auto catalogue = catalogueN64SoundEffects(*set);
    check(catalogue.ok() && catalogue->music.empty() && catalogue->soundEffects.size() == 3,
          "n7b catalogue: zelda catalogue has 3 effect rows and no music rows");
    if (catalogue.ok() && catalogue->soundEffects.size() == 3) {
      check(catalogue->soundEffects[0].title == "FONT_SFX_0_000" &&
                catalogue->soundEffects[1].title == "FONT_SFX_0_001" &&
                catalogue->soundEffects[2].title == "ENGINE_ONLY_SFX",
            "n7b catalogue: zelda titles are the honest row labels");
    }
  }
  // The conversion overload over an already-enumerated catalogue keeps the caller's identity text.
  {
    akseq::codec::n64::N64SfxCatalogue empty;
    const auto conversion = catalogueFromN64SoundEffects(empty, "A set", "n64");
    check(conversion.soundEffects.empty() && conversion.music.empty() && conversion.sourceName == "A set" &&
              conversion.driverId == "n64",
          "n7b catalogue: the conversion overload accepts an enumerated catalogue and its identity text");
    const auto unnamed = catalogueFromN64SoundEffects(empty, "");
    check(unnamed.sourceName == "N64 set", "n7b catalogue: an unnamed set gets the honest fallback");
  }
  // A set whose SFX class is NOT enumerable fabricates nothing: zero decodable effects, exactly ONE summary
  // row, and the enumeration's one report line stating the zero (docs/168 §168.10 acceptance item 2).
  {
    auto shortSequence = makeSm64SoundPlayer();
    shortSequence.resize(0x100);
    const std::vector<N64SetInput> inputs = {
        input(N64BlobKind::Sequence, "00_sound_player_short", shortSequence)};
    const auto set = makeSet(inputs, MmlAbiId::Sm64);
    if (set.ok()) {
      const auto catalogue = catalogueN64SoundEffects(*set);
      check(catalogue.ok() && catalogue->music.empty() && catalogue->soundEffects.size() == 1,
            "n7b catalogue: a non-enumerable set offers exactly one row (the honest summary)");
      if (catalogue.ok() && catalogue->soundEffects.size() == 1) {
        check(!catalogue->soundEffects[0].verified &&
                  catalogue->soundEffects[0].title == "ENGINE_ONLY_SFX",
              "n7b catalogue: the summary row is unverified and carries the honest id");
      }
      const auto enumerated = akseq::codec::n64::enumerateN64SoundEffects(*set);
      check(enumerated.ok() && enumerated->reportLine.find("0 of 624") != std::string::npos,
            "n7b catalogue: the enumeration's one report line states zero readable entries");
    }
  }
}

// ---- N7b: the fixture-gated REAL section (read-only) ----------------------------------------------

[[nodiscard]] std::string environmentText(const char* name) {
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

[[nodiscard]] const akseq::codec::n64::N64SfxRow* firstRowOfKind(const N64SfxCatalogue& catalogue,
                                                                N64SfxKind kind) {
  for (const N64SfxRow& row : catalogue.rows) {
    if (row.kind == kind) return &row;
  }
  return nullptr;
}

[[nodiscard]] const akseq::codec::n64::N64SfxRow* lastRowOfKind(const N64SfxCatalogue& catalogue,
                                                               N64SfxKind kind) {
  const N64SfxRow* found = nullptr;
  for (const N64SfxRow& row : catalogue.rows) {
    if (row.kind == kind) found = &row;
  }
  return found;
}

void printSfxReport(const N64Import& imported) {
  for (const std::string& line : imported.stats.diagnostics) {
    if (line.rfind("sfx:", 0) == 0 || line.rfind("bank:", 0) == 0) {
      std::printf("    %s\n", line.c_str());
    }
  }
}

// The real extracted OoT set, when the census fixture exists. Pins the measured 177 font SFX entries for the
// documented build (Audiobank 117,328 B / Audiotable 4,590,288 B / 109 sequence files, docs/166 §3.5,
// docs/170 §3/§8), decodes the first and last offered row and prints their report lines. A different build is
// reported and only its own measurement is required (never silently treated as the documented one).
void realOotSection(const std::filesystem::path& root, bool* ran) {
  std::filesystem::path ootPath = root / "scratch" / "n64" / "work" / "census" / "oot";
  std::error_code ec;
  if (!std::filesystem::is_directory(ootPath, ec)) {
    std::printf("SKIP n64_sfx: real OoT section (no scratch/n64/work/census/oot under AKSEQ_N64_DIR)\n");
    return;
  }
  *ran = true;
  std::string detail;
  auto built = akseq::codec::n64::buildSetFromExtractedFiles(ootPath, MmlAbiId::Unknown, &detail);
  check(built.ok(), "real oot: the extracted census set builds");
  if (!built.ok()) {
    std::printf("  %s\n", built.error.detail.c_str());
    return;
  }
  std::error_code sizeError;
  const auto bankBytes = std::filesystem::file_size(ootPath / "segments" / "Audiobank", sizeError);
  const bool documentedBuild = !sizeError && bankBytes == 117328u;
  std::printf("  [M] real oot: set %zu bytes, source '%s', Audiobank %llu B (documented build: %s)\n",
              built->bytes.size(), built->sourceName.c_str(),
              static_cast<unsigned long long>(bankBytes), documentedBuild ? "yes" : "no");

  const auto catalogue = akseq::codec::n64::enumerateN64SoundEffects(*built);
  check(catalogue.ok(), "real oot: the extracted set enumerates");
  if (!catalogue.ok()) {
    std::printf("  %s\n", catalogue.error.detail.c_str());
    return;
  }
  int fontRows = 0;
  int classRows = 0;
  for (const N64SfxRow& row : catalogue->rows) {
    if (row.kind == N64SfxKind::FontSfxList) ++fontRows;
    if (row.kind == N64SfxKind::EngineIoUnenumerable) ++classRows;
  }
  std::printf("  [M] real oot: %d font SFX row(s), %d class row(s); report: %s\n", fontRows, classRows,
              catalogue->reportLine.c_str());
  for (const std::string& diagnostic : catalogue->diagnostics) {
    std::printf("    diag: %s\n", diagnostic.c_str());
  }
  check(classRows == 1, "real oot: exactly one honest unenumerable-class row");
  if (documentedBuild) {
    check(fontRows == 177, "real oot: 177 font SFX entries (docs/170 §8: fonts 0/1 = 136 + 41)");
  } else {
    std::printf("  [M] real oot: different build, pinning its own measurement of %d font SFX row(s)\n",
                fontRows);
    check(fontRows >= 1, "real oot: a different documented extraction still enumerates font SFX rows");
  }
  if (documentedBuild && fontRows == 177) {
    check(lastRowOfKind(*catalogue, N64SfxKind::FontSfxList)->id == "FONT_SFX_1_040",
          "real oot: the last offered font row is FONT_SFX_1_040 (font 1 has 41 entries)");
  }
  const N64SfxRow* first = firstRowOfKind(*catalogue, N64SfxKind::FontSfxList);
  const N64SfxRow* last = lastRowOfKind(*catalogue, N64SfxKind::FontSfxList);
  if (first == nullptr || last == nullptr) {
    check(false, "real oot: the catalogue offers a first and a last font SFX row");
    return;
  }
  std::printf("  [M] real oot first row: %s (font %d SFX-list %d sample %d)\n", first->id.c_str(), first->fontId,
              first->sfxListIndex, first->sampleIndex);
  const auto firstDecoded = decodeN64SoundEffect(*built, *first);
  check(firstDecoded.ok(), "real oot: the first offered font row decodes");
  if (firstDecoded.ok()) {
    std::printf("  [M] real oot first row document: tracks %zu, notes %d, program sites %d, hasBank %s, "
                "articulations %zu\n",
                firstDecoded->sequence.tracks.size(), firstDecoded->stats.notes,
                firstDecoded->stats.programSites, firstDecoded->hasBank ? "true" : "false",
                firstDecoded->bank.articulations.size());
    check(!firstDecoded->sequence.tracks.empty() && firstDecoded->stats.notes >= 1,
          "real oot: the first offered font row decodes to a non-empty document");
    if (documentedBuild) {
      check(first->fontId == 0 && first->sfxListIndex == 0 && first->sampleIndex == 3,
            "real oot: first row measured handle (font 0 SFX-list 0 -> sample 3)");
      check(firstDecoded->hasBank && firstDecoded->bank.articulations.size() == 1,
            "real oot: first row real TunedSample transcodes to exactly one articulation");
      check(firstDecoded->stats.notes == 1, "real oot: first row document is the one-note one-shot");
      check(reportContains(*firstDecoded, "tuning 0.625000"),
            "real oot: first row report states its measured TunedSample tuning 0.625000");
    }
    printSfxReport(*firstDecoded);
  } else {
    std::printf("  first-row refusal: %s\n", firstDecoded.error.detail.c_str());
  }
  std::printf("  [M] real oot last row: %s (font %d SFX-list %d sample %d)\n", last->id.c_str(), last->fontId,
              last->sfxListIndex, last->sampleIndex);
  const auto lastDecoded = decodeN64SoundEffect(*built, *last);
  check(lastDecoded.ok(), "real oot: the last offered font row decodes");
  if (lastDecoded.ok()) {
    std::printf("  [M] real oot last row document: tracks %zu, notes %d, program sites %d, hasBank %s, "
                "articulations %zu\n",
                lastDecoded->sequence.tracks.size(), lastDecoded->stats.notes,
                lastDecoded->stats.programSites, lastDecoded->hasBank ? "true" : "false",
                lastDecoded->bank.articulations.size());
    check(!lastDecoded->sequence.tracks.empty() && lastDecoded->stats.notes >= 1,
          "real oot: the last offered font row decodes to a non-empty document");
    if (documentedBuild) {
      check(last->fontId == 1 && last->sfxListIndex == 40 && last->sampleIndex == 40,
            "real oot: last row measured handle (font 1 SFX-list 40 -> sample 40)");
      check(lastDecoded->hasBank && lastDecoded->bank.articulations.size() == 1,
            "real oot: last row real TunedSample transcodes to exactly one articulation");
      check(reportContains(*lastDecoded, "tuning 0.500000"),
            "real oot: last row report states its measured TunedSample tuning 0.500000");
    }
    printSfxReport(*lastDecoded);
  } else {
    std::printf("  last-row refusal: %s\n", lastDecoded.error.detail.c_str());
  }
  const auto catalogueRows = catalogueN64SoundEffects(*built);
  check(catalogueRows.ok() && catalogueRows->soundEffects.size() == catalogue->rows.size() &&
            catalogueRows->music.empty(),
        "real oot: the catalogue conversion offers the enumerated rows and no music rows");
}

// The real extracted SM64 set, when present: validates the shape-(b) wrapper trick on the game's own 13,456-byte
// sequence 0 and its real soundref offsets. A row the engine's code cannot turn into a note is a NAMED refusal,
// so the section reports decoded vs refused rather than requiring every row to decode.
void realSm64Section(const std::filesystem::path& root, bool* ran) {
  std::filesystem::path sm64Path = root / "scratch" / "n64" / "work" / "census" / "sm64";
  std::error_code ec;
  if (!std::filesystem::is_directory(sm64Path, ec)) {
    std::printf("SKIP n64_sfx: real SM64 section (no scratch/n64/work/census/sm64 under AKSEQ_N64_DIR)\n");
    return;
  }
  *ran = true;
  std::string detail;
  auto built = akseq::codec::n64::buildSetFromExtractedFiles(sm64Path, MmlAbiId::Unknown, &detail);
  check(built.ok(), "real sm64: the extracted census set builds");
  if (!built.ok()) {
    std::printf("  %s\n", built.error.detail.c_str());
    return;
  }
  const auto catalogue = akseq::codec::n64::enumerateN64SoundEffects(*built);
  check(catalogue.ok(), "real sm64: the extracted set enumerates");
  if (!catalogue.ok()) {
    std::printf("  %s\n", catalogue.error.detail.c_str());
    return;
  }
  int offered = 0;
  for (const N64SfxRow& row : catalogue->rows) {
    if (row.kind == N64SfxKind::EngineScript) ++offered;
  }
  std::printf("  [M] real sm64: %d offered engine-script row(s) of the documented 624; report: %s\n", offered,
              catalogue->reportLine.c_str());
  check(offered == 624, "real sm64: the documented US set offers 624 soundref script entries");
  int decoded = 0;
  int refused = 0;
  int probed = 0;
  int emptyDocuments = 0;
  std::string firstRefusal;
  std::string refusedId;
  for (const N64SfxRow& row : catalogue->rows) {
    if (row.kind != N64SfxKind::EngineScript) continue;
    ++probed;
    const auto decodedRow = decodeN64SoundEffect(*built, row);
    if (decodedRow.ok()) {
      ++decoded;
      if (decodedRow->sequence.tracks.empty() || decodedRow->stats.notes <= 0) ++emptyDocuments;
    } else {
      ++refused;
      if (firstRefusal.empty()) {
        firstRefusal = row.id + ": " + decodedRow.error.detail;
        refusedId = row.id;
      }
    }
  }
  std::printf("  [M] real sm64: %d offered row(s) -> %d decoded, %d named refusal(s)\n", probed, decoded,
              refused);
  if (!firstRefusal.empty()) std::printf("    refusal: %s\n", firstRefusal.c_str());
  check(decoded >= 1, "real sm64: the wrapper decode turns real soundref scripts into documents");
  check(decoded + refused == probed,
        "real sm64: every offered row either decodes or is refused by name (no silent drop)");
  check(emptyDocuments == 0, "real sm64: no decoded real row is an empty document");
  // THE MEASURED REAL CORPUS (US extracted census, deterministic): 623 of the 624 soundref scripts decode to
  // a note document; one channel script (block 7 entry 16) carries no note command and is refused by name.
  check(decoded == 623, "real sm64: 623 of 624 soundref entries decode to a document");
  check(refused == 1 && refusedId == "SOUNDREF_7_016",
        "real sm64: exactly one row is refused, and it is block 7 entry 16");
  check(firstRefusal.find("carries no note command") != std::string::npos,
        "real sm64: the refusal names the note-less channel script");
  const N64SfxRow* first = firstRowOfKind(*catalogue, N64SfxKind::EngineScript);
  const N64SfxRow* last = lastRowOfKind(*catalogue, N64SfxKind::EngineScript);
  if (first != nullptr) {
    std::printf("  [M] real sm64 first offered row: %s -> script offset 0x%04x\n", first->id.c_str(),
                first->scriptOffset);
    const auto decodedFirst = decodeN64SoundEffect(*built, *first);
    if (decodedFirst.ok()) {
      std::printf("  [M] real sm64 first row document: tracks %zu, notes %d, hasBank %s\n",
                  decodedFirst->sequence.tracks.size(), decodedFirst->stats.notes,
                  decodedFirst->hasBank ? "true" : "false");
      printSfxReport(*decodedFirst);
    }
  }
  if (last != nullptr) {
    std::printf("  [M] real sm64 last offered row: %s -> script offset 0x%04x\n", last->id.c_str(),
                last->scriptOffset);
  }
}

// Runs the real sections; returns true when at least one fixture existed (the exit-3 gate needs the answer).
[[nodiscard]] bool runRealN64Section() {
  const std::string rootText = environmentText("AKSEQ_N64_DIR");
  if (rootText.empty()) {
    std::printf("SKIP n64_sfx: real set section (AKSEQ_N64_DIR is not set)\n");
    return false;
  }
  const std::filesystem::path root(rootText);
  bool ran = false;
  realOotSection(root, &ran);
  realSm64Section(root, &ran);
  if (!ran) {
    std::printf("SKIP n64_sfx: real set section (no census extraction under %s)\n", rootText.c_str());
  }
  return ran;
}

}  // namespace

int main() {
  std::printf("n64_sfx: N64 sound-effect enumeration tests (synthetic, CI-runnable)\n");
  testSm64HappyPath();
  testSm64Degenerate();
  testZeldaHappyPath();
  testZeldaDegenerateAndRefusals();
  testSmallHelpers();
  std::printf("n64_sfx: N7b one-document decode + catalogue rows\n");
  testSm64DecodeSynthetic();
  testSm64DecodeBrokenScript();
  testZeldaFontDecodeSynthetic();
  testZeldaFontDecodeDegraded();
  testCatalogueConversion();
  const bool haveRealFixture = runRealN64Section();
  if (gFailures != 0) {
    std::printf("n64_sfx: FAIL (%d checks)\n", gFailures);
    return 1;
  }
  if (!haveRealFixture) {
    std::printf(
        "n64_sfx: PASS - synthetic checks all passed; real-set section SKIPPED (no AKSEQ_N64_DIR fixture)\n");
    return 3;  // CTest SKIP_RETURN_CODE: the fixture-gated section (docs/168 §168.10, the n64 family convention)
  }
  std::printf("n64_sfx: PASS (all checks, real-set section included)\n");
  return 0;
}
