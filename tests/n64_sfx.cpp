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

#include "akseq/codec/n64/n64_locate.h"
#include "akseq/codec/n64/n64_rom.h"
#include "akseq/codec/n64/n64_set.h"
#include "akseq/codec/n64/n64_soundfont.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <span>
#include <string>
#include <utility>
#include <vector>

namespace {

using akseq::base::Code;
using akseq::codec::n64::MmlAbiId;
using akseq::codec::n64::MmlCommandKind;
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

// The synthetic Zelda64 sequence 0: the documented seven per-bank CHAN dyntables (decomp table specs,
// docs/166 §9.4/§10.4) with every entry pointing at the same plausible script offset. It is a LAYOUT fixture
// for the enumeration, not a decodable channel script; the real extracted set covers decoding.
[[nodiscard]] std::vector<std::uint8_t> makeZeldaSeq0EngineFixture() {
  std::vector<std::uint8_t> sequence(0x6100, 0);
  struct Block {
    unsigned offset;
    unsigned entries;
  };
  struct Bank {
    Block blocks[2];
    int blockCount;
  };
  const Bank banks[] = {
      {{{0x00E1, 128}, {0x01E1, 96}}, 2}, {{{0x0EE3, 80}, {0, 0}}, 1}, {{{0x16D5, 248}, {0, 0}}, 1},
      {{{0x315E, 499}, {0, 0}}, 1},      {{{0x5729, 72}, {0, 0}}, 1}, {{{0x5EE5, 8}, {0, 0}}, 1},
      {{{0x5FF2, 128}, {0, 0}}, 1},
  };
  for (const Bank& bank : banks) {
    for (int block = 0; block < bank.blockCount; ++block) {
      for (unsigned entry = 0; entry < bank.blocks[block].entries; ++entry) {
        putU16(sequence, bank.blocks[block].offset + 2u * entry, 0x1000);
      }
    }
  }
  return sequence;
}

[[nodiscard]] akseq::base::Result<N64SetImage> makeZeldaSet(int numSfxFont0, int numSfxFont1,
                                                            bool withEngineTables = false,
                                                            const std::vector<std::uint8_t>* sequence0 = nullptr) {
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
  std::vector<std::uint8_t> engineSequence;  // must outlive the input spans until makeSet copies the bytes
  if (sequence0 != nullptr) {
    inputs.push_back(input(N64BlobKind::Sequence, "seq_0_custom.aseq", *sequence0));
  } else if (withEngineTables) {
    engineSequence = makeZeldaSeq0EngineFixture();
    inputs.push_back(input(N64BlobKind::Sequence, "seq_0.prg.aseq", engineSequence));
  }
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
//     key, gate or program of the first row and the "623 of 624 decode" count;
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

// Forward declaration: the N7c fixture helpers (defined after the real-set sections) are used by the
// real-SM64 pins too.
[[nodiscard]] std::vector<int> modelNoteKeys(const N64Import& imported);
// The 0xAA pan values the decoded document actually carries, in track/event order (the authored stereo
// positions the system-menu pins read).
[[nodiscard]] std::vector<int> modelPanValues(const N64Import& imported);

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

// A parser-valid Zelda64 font whose ONE SFX sample is `frames` VADPCM frames (16 PCM samples each) at
// tuning 1.0, so its model duration is frames*16/32000 s: 2000 frames = 1.0 s = 98 ticks at 120 BPM. The
// existing 2-frame fixture is far shorter than the 48-tick fallback, which is why it did not expose the
// user-reported truncation.
[[nodiscard]] std::vector<std::uint8_t> makeZeldaLongSfxSoundfont(int numSfx, int frames) {
  std::vector<std::uint8_t> blob(0x60, 0);
  putU32(blob, 0, 0);
  putU32(blob, 4, 0x10);
  for (int i = 0; i < numSfx; ++i) {
    putU32(blob, 0x10 + 8 * static_cast<std::size_t>(i), kZeldaSampleRecord);
    putF32(blob, 0x14 + 8 * static_cast<std::size_t>(i), 1.0F + static_cast<float>(i));
  }
  putU32(blob, kZeldaSampleRecord + 0,
         static_cast<std::uint32_t>(frames) * 9u);  // ADPCM bytes: frames * 9
  putU32(blob, kZeldaSampleRecord + 4, 0x10);
  putU32(blob, kZeldaSampleRecord + 8, 0);
  putU32(blob, kZeldaSampleRecord + 12, kZeldaSampleBook);
  putU32(blob, kZeldaSampleBook + 0, 2);
  putU32(blob, kZeldaSampleBook + 4, 1);
  return blob;
}

[[nodiscard]] std::vector<std::uint8_t> makeZeldaLongSampleBank(int frames) {
  std::vector<std::uint8_t> blob(0x10 + static_cast<std::size_t>(frames) * 9u, 0);
  const std::array<std::uint8_t, 9> frame = {0x20, 0x01, 0x23, 0x45, 0x67, 0x89, 0xAB, 0xCD, 0xEF};
  for (int i = 0; i < frames; ++i) {
    for (std::size_t byte = 0; byte < frame.size(); ++byte) {
      blob[0x10 + static_cast<std::size_t>(i) * 9u + byte] = frame[byte];
    }
  }
  return blob;
}

[[nodiscard]] akseq::base::Result<N64SetImage> makeZeldaLongBankSet(int frames) {
  const auto font = makeZeldaLongSfxSoundfont(2, frames);
  const auto bank = makeZeldaLongSampleBank(frames);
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
    failed.error.detail = "synthetic long-sample descriptor payload failed to serialize";
    return failed;
  }
  std::vector<N64SetInput> inputs;
  inputs.push_back(input(N64BlobKind::AudioTables, "tables", payload));
  inputs.push_back(input(N64BlobKind::Soundfont, "font0", font));
  inputs.push_back(input(N64BlobKind::SampleBank, "bank", bank));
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
    // THE ONE-SHOT NOTE PLAYS AT THE SOURCE'S NATURAL PITCH (user report 2026-11-10: "the sound effect
    // voices for Zelda 64 are high pitched again, they were working fine"). The synthesized document's note
    // used the old split's key 60 while the bank now folds both ABIs against the source pitch unit 39, so
    // every font SFX was 21 semitones high. The note key is 39 and the Player's absolute law consumes the
    // row's own rate there: 44100*2^((39 - (unityKey - fine/100))/12) == storedRate (tuning 1.0 -> 32000).
    check(note != nullptr && note->key == 39,
          "n7b zelda: the one-shot note is at the source natural-pitch key 39 (not the old 60)");
    if (!first->bank.articulations.empty()) {
      const auto& art = first->bank.articulations[0];
      const double unity = static_cast<double>(art.unityKey) - art.fineTuneCents / 100.0;
      const double consumed = 44100.0 * std::pow(2.0, (39.0 - unity) / 12.0);
      const double expected = art.storedRateHz > 0.0 ? art.storedRateHz : 32000.0;
      check(std::abs(consumed - expected) / expected < 0.005,
            "n7b zelda: the natural-pitch note consumes the row's stored rate (not 2x or 0.5x)");
    }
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

// Defined after the helper below; declared here because the full-length test uses it.
[[nodiscard]] int audibleTicksOfFirstNote(const N64Import& imported);

// THE FULL-LENGTH FIX (user report: "it's not playing them in their full length"). A 1.0 s sample must
// produce a gate of 98 ticks (96 + the 2-tick margin), not the old 48; the old path is the falsifier.
void testFontSfxFullLengthSynthetic() {
  const auto set = makeZeldaLongBankSet(2000);  // 2000 frames * 16 / 32000 = 1.0 s
  check(set.ok(), "full-length: the long-sample set builds");
  if (!set.ok()) {
    return;
  }
  const auto catalogue = akseq::codec::n64::enumerateN64SoundEffects(*set);
  check(catalogue.ok() && catalogue->rows.size() == 3, "full-length: 2 font rows + 1 class row");
  if (!catalogue.ok() || catalogue->rows.size() != 3) {
    return;
  }
  const auto decoded = decodeN64SoundEffect(*set, catalogue->rows[0]);
  check(decoded.ok(), "full-length: the long font row decodes");
  if (decoded.ok()) {
    check(decoded->samples.size() == 1 && decoded->samples[0].pcmSamples == 32000,
          "full-length: the transcode carries the row's full 32000 PCM samples");
    check(decoded->mml.endTick == 98, "full-length: 1.0 s + 2-tick margin -> gate 98 ticks (not 48)");
    const akseq::codec::akao::Event* note = firstNoteEvent(*decoded);
    const int audible = audibleTicksOfFirstNote(*decoded);
    std::printf("    [M] full-length note: gate 98 -> note %d + ties %d = audible %d ticks (sample 96 ticks)\n",
                note == nullptr ? -1 : note->duration, decoded->stats.ties, audible);
    check(note != nullptr && audible >= 96,
          "full-length: the audible note+tie span covers the sample's 96 ticks (the ladder may shave the 2-tick "
          "margin, never the sample)");
    check(decoded->sequence.tracks.size() == 1 && decoded->sequence.tracks.front().endTick >= 98,
          "full-length: the track runs to the gate's end");
    check(reportContains(*decoded, "derived from the row sample's own length"),
          "full-length: the report states the gate was derived from the sample's length");
  }
  N64SfxDecodeOptions oldPath;
  oldPath.gateFontSfxToSampleLength = false;
  const auto truncated = decodeN64SoundEffect(*set, catalogue->rows[0], oldPath);
  check(truncated.ok() && truncated->mml.endTick == 48,
        "full-length falsifier: the published 48-tick fallback is reproduced when the fix is disabled");
  check(truncated.ok() && truncated->mml.endTick < 98,
        "full-length falsifier: the old 48-tick gate is shorter than this sample (the user's truncation)");
}

// THE NON-VOICE ENUMERATION FIX (user report: "it doesn't seem to be finding the non-voice sound effects").
// The synthetic set carries a sequence-0 layout with the documented seven per-bank CHAN dyntables: 1259 real
// EngineScript rows must be enumerated (224+80+248+499+72+8+128), id-labelled by bank and index.
void testZeldaEngineEnumerationSynthetic() {
  const auto set = makeZeldaSet(2, 1, true);
  check(set.ok(), "non-voice: the set with seq-0 dyntables builds");
  if (!set.ok()) {
    return;
  }
  const auto catalogue = akseq::codec::n64::enumerateN64SoundEffects(*set);
  check(catalogue.ok(), "non-voice: enumeration succeeds");
  if (!catalogue.ok()) {
    return;
  }
  int fontRows = 0;
  int engineRows = 0;
  int classRows = 0;
  std::array<int, 7> perBank{};
  bool rowsSane = true;
  for (const N64SfxRow& row : catalogue->rows) {
    if (row.kind == N64SfxKind::FontSfxList) {
      ++fontRows;
      continue;
    }
    if (row.kind == N64SfxKind::EngineIoUnenumerable) {
      ++classRows;
      continue;
    }
    ++engineRows;
    rowsSane = rowsSane && row.sourceKind == N64BlobKind::Sequence && row.blobIndex == 0 &&
               row.engineBank >= 0 && row.engineBank < 7 && row.scriptOffset == 0x1000 &&
               row.soundrefBlock == row.engineBank && row.soundrefEntry >= 0;
    if (row.engineBank >= 0 && row.engineBank < 7) ++perBank[static_cast<std::size_t>(row.engineBank)];
    if (row.engineBank == 0) {
      rowsSane = rowsSane && (row.soundrefEntry < 128 ? row.scriptTableOffset == 0x00E1u
                                                      : row.scriptTableOffset == 0x01E1u);
    } else {
      const std::uint32_t expectedOffset[] = {0, 0x0EE3u, 0x16D5u, 0x315Eu, 0x5729u, 0x5EE5u, 0x5FF2u};
      rowsSane = rowsSane && row.scriptTableOffset == expectedOffset[static_cast<std::size_t>(row.engineBank)];
    }
  }
  std::printf("    [M] non-voice fixture: font %d + engine %d + class %d = %zu rows\n", fontRows, engineRows,
              classRows, catalogue->rows.size());
  check(fontRows == 3, "non-voice: the font rows are still offered");
  check(engineRows == 1259, "non-voice: 1259 engine-script rows from the seven dyntables");
  check(classRows == 1, "non-voice: still exactly one honest class row");
  check(catalogue->rows.size() == 1263, "non-voice: 3 font + 1259 engine + 1 class = 1263 rows");
  check(perBank == std::array<int, 7>{224, 80, 248, 499, 72, 8, 128},
        "non-voice: per-bank distribution player 224 / item 80 / environment 248 / enemy 499 / system 72 / "
        "ocarina 8 / voice 128");
  check(rowsSane, "non-voice: every engine row points at its own dyntable and a real script offset");
  if (catalogue->rows.size() == 1263) {
    check(catalogue->rows[3].id == "SFX_ENGINE_player_000",
          "non-voice: the first engine row is the player bank's entry 0");
    check(catalogue->rows[3 + 1258].id == "SFX_ENGINE_voice_127",
          "non-voice: the last engine row is the voice bank's entry 127");
  } else {
    check(false, "non-voice: the expected 1263 rows (first/last engine ids could not be checked)");
  }
  check(catalogue->reportLine.find("1259 engine-script entries") != std::string::npos &&
            catalogue->reportLine.find("4 inventory ids have no sequence-0 table entry") != std::string::npos &&
            catalogue->reportLine.find("0 fabricated") != std::string::npos,
        "non-voice: the report line names the enumerable class, the 4 ids without a table entry, and zero "
        "fabrication");

  N64SfxOptions disabled;
  disabled.enumerateZeldaEngineScripts = false;
  const auto withoutEngine = akseq::codec::n64::listN64SoundEffects(*set, disabled);
  check(withoutEngine.size() == 4,
        "non-voice: enumerateZeldaEngineScripts=false keeps only the 3 font rows + class row");

  N64SfxOptions explicitBlob;
  explicitBlob.zeldaSfxSequenceBlobIndex = 0;
  const auto explicitCatalogue = akseq::codec::n64::enumerateN64SoundEffects(*set, explicitBlob);
  check(explicitCatalogue.ok() && explicitCatalogue->rows.size() == 1263,
        "non-voice: an explicit zeldaSfxSequenceBlobIndex enumerates the same rows");

  const auto again = akseq::codec::n64::enumerateN64SoundEffects(*set);
  bool deterministic = again.ok() && again->rows.size() == catalogue->rows.size();
  if (deterministic) {
    for (std::size_t i = 0; i < catalogue->rows.size(); ++i) {
      if (again->rows[i].id != catalogue->rows[i].id) {
        deterministic = false;
        break;
      }
    }
  }
  check(deterministic, "non-voice: the enumeration is deterministic");

  // A sequence blob that is NOT the documented layout is reported, not parsed as garbage rows.
  std::vector<std::uint8_t> broken = makeZeldaSeq0EngineFixture();
  putU16(broken, 0x00E1u + 2u, 1);  // entry 0 is not a script offset
  const auto brokenSet = makeZeldaSet(2, 1, false, &broken);
  check(brokenSet.ok(), "non-voice break: the broken-layout set builds");
  if (brokenSet.ok()) {
    const auto brokenCatalogue = akseq::codec::n64::enumerateN64SoundEffects(*brokenSet);
    check(brokenCatalogue.ok() && brokenCatalogue->rows.size() == 4,
          "non-voice break: a non-layout sequence-0 blob adds no engine rows");
    check(brokenCatalogue.ok() && !brokenCatalogue->diagnostics.empty(),
          "non-voice break: the diagnostic says the sequence-0 layout was unreadable");
    check(brokenCatalogue.ok() &&
              brokenCatalogue->reportLine.find("0 engine-script entries") != std::string::npos,
          "non-voice break: the report line says the engine-script class is empty");
  }
}

// The model folds a gate into an AKAO note + tie chain on the 11-value duration ladder; the audible span can
// be up to 2 ticks shorter than the requested gate. The full-length fix's +2 margin is exactly what keeps the
// audible span >= the sample's own length.
[[nodiscard]] int audibleTicksOfFirstNote(const N64Import& imported) {
  if (imported.sequence.tracks.empty()) {
    return 0;
  }
  const akseq::codec::akao::Track& track = imported.sequence.tracks.front();
  for (std::size_t i = 0; i < track.events.size(); ++i) {
    if (track.events[i].category != akseq::codec::akao::Category::Note) continue;
    int span = track.events[i].duration;
    for (std::size_t j = i + 1; j < track.events.size(); ++j) {
      if (track.events[j].category != akseq::codec::akao::Category::Tie) break;
      span += track.events[j].duration;
    }
    return span;
  }
  return 0;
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

// THE ROW'S AUDIBLE PLAYBACK RATE at the engine's natural-pitch key 39: the first articulation's
// `storedRateHz`, which the Zelda64 builder sets to the encoded rate x the TunedSample tuning (docs/167
// §167.5.4). A one-shot document's `samples[0].pcmSamples` is a count at the ENCODED rate, so its audible
// length is pcmSamples / this rate - NOT pcmSamples / sourceRateHz, which after docs/178's tuning dedupe is
// the constant 32000 Hz storage base and silently drops the tuning factor (the 2026-11-12 "voices truncated
// again" regression). These helpers deliberately repeat the production law independently of the code under
// test: the gate check below therefore fails on the pre-fix formula (its needed ticks are the shorter ones).
[[nodiscard]] double playbackRateHzOf(const N64Import& imported) {
  if (imported.samples.empty() || imported.bank.articulations.empty()) return 0.0;
  const int index = imported.samples[0].modelProgram;
  if (index < 0 || static_cast<std::size_t>(index) >= imported.bank.articulations.size()) return 0.0;
  const std::uint32_t rate = imported.bank.articulations[static_cast<std::size_t>(index)].storedRateHz;
  return rate > 0u ? static_cast<double>(rate) : 0.0;
}

// The gate a two-second-margin one-shot needs at the document's 120 BPM, 48 PPQN grid.
[[nodiscard]] int gateTicksForSeconds(double seconds) {
  return static_cast<int>(std::ceil(seconds * 96.0)) + 2;
}

[[nodiscard]] std::vector<std::uint8_t> readWholeFile(const std::filesystem::path& path) {
  std::ifstream input(path, std::ios::binary | std::ios::ate);
  if (!input) return {};
  const std::streamsize size = input.tellg();
  if (size <= 0) return {};
  input.seekg(0, std::ios::beg);
  std::vector<std::uint8_t> bytes(static_cast<std::size_t>(size));
  input.read(reinterpret_cast<char*>(bytes.data()), size);
  return input ? bytes : std::vector<std::uint8_t>{};
}

// The real OoT CARTRIDGE (a `.z64` under `<AKSEQ_N64_DIR>/Zelda64N64`). The extracted census set is absent on
// most machines, so the ROM route is what keeps the system-bank pins running. It also pins the round's
// user-visible fact: OoT's system-menu effects pan their layers with `notepan` in sequence 0
// (`oot/assets/audio/sequences/seq_0.prg.seq`: WIN_OPEN 54/74, _SCROLL_LEFT 24, _SCROLL_RIGHT 104, DECIDE
// 34/94/...), and the decode must carry those as 0xAA pan events. Before the 2026-11-30 handler-dispatch
// decode every one of them came out as the channel's centre pan 64.
void realOotRomSection(const std::filesystem::path& root, bool* ran) {
  const std::filesystem::path ootDir = root / "Zelda64N64";
  std::error_code ec;
  if (!std::filesystem::is_directory(ootDir, ec)) {
    std::printf("SKIP n64_sfx: real OoT ROM section (no Zelda64N64 folder under AKSEQ_N64_DIR)\n");
    return;
  }
  std::filesystem::path romPath;
  for (std::filesystem::directory_iterator it(ootDir, ec), end; !ec && it != end; it.increment(ec)) {
    if (!it->is_regular_file(ec)) continue;
    const std::string extension = it->path().extension().string();
    if (extension == ".z64" || extension == ".v64" || extension == ".n64") {
      romPath = it->path();
      break;
    }
  }
  if (romPath.empty()) {
    std::printf("SKIP n64_sfx: real OoT ROM section (no .z64/.v64/.n64 under %s)\n", ootDir.string().c_str());
    return;
  }
  const std::vector<std::uint8_t> raw = readWholeFile(romPath);
  if (raw.empty()) {
    check(false, "real oot rom: cannot read " + romPath.string());
    return;
  }
  const akseq::codec::n64::N64RomProbe probe = akseq::codec::n64::probeN64Rom(raw);
  check(probe.order != akseq::codec::n64::N64RomOrder::Unknown, "real oot rom: the fixture is an N64 image");
  if (probe.order == akseq::codec::n64::N64RomOrder::Unknown) return;
  const std::vector<std::uint8_t> normalised = akseq::codec::n64::normaliseN64Rom(raw, probe.order);
  std::string detail;
  auto located = akseq::codec::n64::locateOotSet(normalised, {}, &detail);
  check(located.ok(), "real oot rom: locateOotSet locates the OoT audio set");
  if (!located.ok()) {
    std::printf("  %s\n", located.error.detail.c_str());
    return;
  }
  *ran = true;
  check(located->abiHint == MmlAbiId::Oot, "real oot rom: the cartridge's game code selects the Oot ABI");
  const auto catalogue = akseq::codec::n64::enumerateN64SoundEffects(*located);
  check(catalogue.ok(), "real oot rom: the cartridge set enumerates sound-effect rows");
  if (!catalogue.ok()) {
    std::printf("  %s\n", catalogue.error.detail.c_str());
    return;
  }
  int fontRows = 0;
  std::array<int, 7> enginePerBank{};
  int engineRows = 0;
  for (const N64SfxRow& row : catalogue->rows) {
    if (row.kind == N64SfxKind::FontSfxList) {
      ++fontRows;
    } else if (row.kind == N64SfxKind::EngineScript && row.engineBank >= 0 && row.engineBank < 7) {
      ++engineRows;
      ++enginePerBank[static_cast<std::size_t>(row.engineBank)];
    }
  }
  std::printf("  [M] real oot rom: %d font + %d engine row(s), Audiobank %zu B\n", fontRows, engineRows,
              located->blob(N64BlobKind::Soundfont).size());
  if (engineRows == 1259 && fontRows == 177) {
    check(enginePerBank == std::array<int, 7>{224, 80, 248, 499, 72, 8, 128},
          "real oot rom: 1259 engine rows, player 224 / item 80 / environment 248 / enemy 499 / system 72 / "
          "ocarina 8 / voice 128");
  } else {
    std::printf("  [M] real oot rom: this build measures %d engine row(s); the exact table-count pins are "
                "skipped\n",
                engineRows);
  }
  struct PanCase {
    const char* id;
    std::vector<int> pans;
  };
  const PanCase cases[] = {
      {"SFX_ENGINE_system_000", {54, 74}},                          // NA_SE_SY_WIN_OPEN: two layers, L/R
      {"SFX_ENGINE_system_037", {24}},                              // NA_SE_SY_WIN_SCROLL_LEFT
      {"SFX_ENGINE_system_038", {104}},                             // NA_SE_SY_WIN_SCROLL_RIGHT
      {"SFX_ENGINE_system_008", {34, 94, 34, 94, 34, 94, 64}},      // NA_SE_SY_DECIDE: the alternation
  };
  for (const PanCase& panCase : cases) {
    const N64SfxRow* row = nullptr;
    for (const N64SfxRow& candidate : catalogue->rows) {
      if (candidate.id == panCase.id) row = &candidate;
    }
    check(row != nullptr, std::string("real oot rom: the catalogue offers ") + panCase.id);
    if (row == nullptr) continue;
    const auto decoded = akseq::codec::n64::decodeN64SoundEffect(*located, *row);
    check(decoded.ok(), std::string("real oot rom: ") + panCase.id + " decodes");
    if (!decoded.ok()) {
      std::printf("  %s\n", decoded.error.detail.c_str());
      continue;
    }
    const std::vector<int> pans = modelPanValues(*decoded);
    std::string got;
    std::string want;
    for (int value : pans) got += std::to_string(value) + " ";
    for (int value : panCase.pans) want += std::to_string(value) + " ";
    std::printf("    [M] real oot rom %s pan events: %s\n", panCase.id, got.c_str());
    check(pans == panCase.pans, std::string("real oot rom: ") + panCase.id +
                                    " carries the sequence's authored notepan positions (" + want +
                                    "), not the channel's centre pan");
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
    std::printf("SKIP n64_sfx: real OoT extracted-set section (no scratch/n64/work/census/oot under "
                "AKSEQ_N64_DIR); the cartridge route runs instead\n");
    realOotRomSection(root, ran);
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
  int engineRows = 0;
  int classRows = 0;
  std::array<int, 7> enginePerBank{};
  std::string firstEngineId;
  std::string lastEngineId;
  for (const N64SfxRow& row : catalogue->rows) {
    if (row.kind == N64SfxKind::FontSfxList) {
      ++fontRows;
    } else if (row.kind == N64SfxKind::EngineScript) {
      ++engineRows;
      if (row.engineBank >= 0 && row.engineBank < 7) {
        ++enginePerBank[static_cast<std::size_t>(row.engineBank)];
      }
      if (firstEngineId.empty()) firstEngineId = row.id;
      lastEngineId = row.id;
    } else if (row.kind == N64SfxKind::EngineIoUnenumerable) {
      ++classRows;
    }
  }
  std::printf("  [M] real oot: %d font + %d engine + %d class row(s) = %d; report: %s\n", fontRows, engineRows,
              classRows, static_cast<int>(catalogue->rows.size()), catalogue->reportLine.c_str());
  for (const std::string& diagnostic : catalogue->diagnostics) {
    std::printf("    diag: %s\n", diagnostic.c_str());
  }
  check(classRows == 1, "real oot: exactly one honest unenumerable-class row");
  if (documentedBuild) {
    check(fontRows == 177, "real oot: 177 font SFX entries (docs/170 §8: fonts 0/1 = 136 + 41)");
    check(engineRows == 1259 && enginePerBank == std::array<int, 7>{224, 80, 248, 499, 72, 8, 128},
          "real oot: 1259 non-voice engine-script rows from seq-0's seven dyntables (player 224 / item 80 / "
          "environment 248 / enemy 499 / system 72 / ocarina 8 / voice 128)");
    check(catalogue->rows.size() == 1437 && firstEngineId == "SFX_ENGINE_player_000" &&
              lastEngineId == "SFX_ENGINE_voice_127",
          "real oot: 177 + 1259 + 1 = 1437 rows, first engine row player_000, last voice_127");
    check(catalogue->reportLine.find("1259 engine-script entries") != std::string::npos &&
              catalogue->reportLine.find("4 inventory ids have no sequence-0 table entry") !=
                  std::string::npos,
          "real oot: the report line explains the 1259 table entries and the 4 ids without one");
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
    // THE FULL-LENGTH FIX: the one-shot gate covers the row sample at the row's key-39 PLAYBACK rate (the
    // encoded rate x its TunedSample tuning), never shorter than the stated fallback.
    const double firstRateHz = playbackRateHzOf(*firstDecoded);
    if (!firstDecoded->samples.empty() && firstRateHz > 0.0) {
      const akseq::codec::n64::N64TranscodedSample& sample = firstDecoded->samples[0];
      const double seconds = static_cast<double>(sample.pcmSamples) / firstRateHz;
      const int needed = gateTicksForSeconds(seconds);
      const int storageBaseNeeded = gateTicksForSeconds(
          static_cast<double>(sample.pcmSamples) / sample.sourceRateHz);  // the pre-fix divisor
      std::printf("    [M] first font row gate: %.4f s (pcm %u at the row's %.1f Hz playback rate; storage "
                  "base %.1f Hz) -> needs %d ticks; document gate %d; the storage-base divisor needs only %d\n",
                  seconds, sample.pcmSamples, firstRateHz, sample.sourceRateHz, needed,
                  firstDecoded->mml.endTick, storageBaseNeeded);
      check(firstDecoded->mml.endTick >= needed, "real oot: the first font row gate covers its full sample");
      check(firstDecoded->mml.endTick >= 48, "real oot: the first font row keeps at least the stated fallback");
      check(firstDecoded->mml.endTick > storageBaseNeeded,
            "real oot falsifier: the gate is longer than the storage-base divisor alone would need (a gate "
            "computed from sourceRateHz is shorter than the tuned row's sample - the 2026-11-12 truncation)");
    }
  } else {
    std::printf("  first-row refusal: %s\n", firstDecoded.error.detail.c_str());
  }
  // THE FULL-LENGTH FIX, measured on the longest retail font sample: the published 48-tick gate cut it.
  {
    const N64SfxRow* longest = nullptr;
    double longestSeconds = 0.0;
    for (const N64SfxRow& row : catalogue->rows) {
      if (row.kind != N64SfxKind::FontSfxList) continue;
      const auto decoded = decodeN64SoundEffect(*built, row);
      if (!decoded.ok() || decoded->samples.empty()) continue;
      const akseq::codec::n64::N64TranscodedSample& sample = decoded->samples[0];
      const double rateHz = playbackRateHzOf(*decoded);
      if (!(rateHz > 0.0) || sample.looped) continue;
      const double seconds = static_cast<double>(sample.pcmSamples) / rateHz;
      if (seconds > longestSeconds) {
        longestSeconds = seconds;
        longest = &row;
      }
    }
    check(longest != nullptr, "real oot: a longest font sample is found");
    if (longest != nullptr) {
      const auto decoded = decodeN64SoundEffect(*built, *longest);
      N64SfxDecodeOptions oldPath;
      oldPath.gateFontSfxToSampleLength = false;
      const auto truncated = decodeN64SoundEffect(*built, *longest, oldPath);
      const int needed = gateTicksForSeconds(longestSeconds);
      const int storageBaseNeeded =
          decoded.ok() && !decoded->samples.empty()
              ? gateTicksForSeconds(static_cast<double>(decoded->samples[0].pcmSamples) /
                                    decoded->samples[0].sourceRateHz)
              : 0;
      std::printf("    [M] longest font row %s: %.4f s -> needs %d ticks; new gate %d, published-48 gate %d, "
                  "storage-base divisor would need only %d\n",
                  longest->id.c_str(), longestSeconds, needed, decoded.ok() ? decoded->mml.endTick : -1,
                  truncated.ok() ? truncated->mml.endTick : -1, storageBaseNeeded);
      check(decoded.ok() && decoded->mml.endTick >= needed,
            "real oot: the longest font row's gate covers its full sample at the row's playback rate");
      check(decoded.ok() && decoded->mml.endTick > 48,
            "real oot: the longest font row's gate is longer than the published 48-tick default");
      check(truncated.ok() && truncated->mml.endTick == 48 && truncated->mml.endTick < needed,
            "real oot falsifier: the published 48-tick gate is shorter than the longest sample (the reported "
            "truncation) and the fix is what removes it");
      if (documentedBuild) {
        check(longest->id == "FONT_SFX_1_023",
              "real oot: the longest font sample on the documented build is FONT_SFX_1_023 (docs/171)");
        check(decoded.ok() && decoded->mml.endTick == 529,
              "real oot: FONT_SFX_1_023's gate is the measured 529 ticks again (5.4794 s at its 12699 Hz "
              "key-39 playback rate, + 2; docs/171's pre-regression value - the storage-base formula gives 211)");
        check(storageBaseNeeded == 211,
              "real oot falsifier: the storage-base divisor reads FONT_SFX_1_023 as 211 ticks (2.17 s), which "
              "is the 2.5x truncation this round removes");
      }
    }
  }
  // THE NON-VOICE FIX, measured on the real sequence-0 dyntables: the first and last row of every bank decode
  // to a non-empty document whose length is the decoded script's own end (track end = script end + the model's
  // terminal End event), and most of them build a bank.
  {
    std::array<const N64SfxRow*, 7> firstOfBank{};
    std::array<const N64SfxRow*, 7> lastOfBank{};
    for (const N64SfxRow& row : catalogue->rows) {
      if (row.kind != N64SfxKind::EngineScript || row.engineBank < 0 || row.engineBank >= 7) continue;
      const std::size_t bank = static_cast<std::size_t>(row.engineBank);
      if (firstOfBank[bank] == nullptr) firstOfBank[bank] = &row;
      lastOfBank[bank] = &row;
    }
    int attempted = 0;
    int decodedRows = 0;
    int bankRows = 0;
    int rowsWithSampleGates = 0;
    bool lengthsSane = true;
    bool reportSane = true;
    for (std::size_t bank = 0; bank < firstOfBank.size(); ++bank) {
      for (const N64SfxRow* row : {firstOfBank[bank], lastOfBank[bank]}) {
        if (row == nullptr) {
          lengthsSane = false;
          continue;
        }
        ++attempted;
        const auto decoded = decodeN64SoundEffect(*built, *row);
        if (!decoded.ok()) {
          std::printf("    [M] engine refusal %s: %s\n", row->id.c_str(), decoded.error.detail.c_str());
          continue;
        }
        ++decodedRows;
        if (decoded->hasBank) ++bankRows;
        // The model's terminal End event sits at the script's end; a zero-length script (all events at tick 0,
        // no trailing delay) yields mmlEnd 0 and track end 1 - both are the script's own full length.
        const bool thisSane = decoded->stats.notes >= 1 && decoded->mml.endTick >= 0 &&
                              !decoded->sequence.tracks.empty() &&
                              decoded->sequence.tracks.front().endTick >= decoded->mml.endTick &&
                              decoded->sequence.tracks.front().endTick >= 1;
        lengthsSane = lengthsSane && thisSane;
        reportSane = reportSane && reportContains(*decoded, "document length: the decoded script's own end tick") &&
                     reportContains(*decoded, "CHAN dyntable");
        if (bank == 0 && row == firstOfBank[0] && documentedBuild) {
          std::printf("    [M] first engine row %s: notes %d, mml end %d, track end %d, hasBank %s\n",
                      row->id.c_str(), decoded->stats.notes, decoded->mml.endTick,
                      decoded->sequence.tracks.empty() ? -1 : decoded->sequence.tracks.front().endTick,
                      decoded->hasBank ? "true" : "false");
          check(decoded->mml.endTick == 21 &&
                    decoded->sequence.tracks.front().endTick == 22,
                "real oot: first non-voice row (player 0) decodes to the measured 21-tick script "
                "(track end 22 = script end + the terminal End event)");
        }
        // THE DELAY-0 GATE FIX (the round-2 audit, docs/174): the engine derives a delay-0 note's length
        // from the sample (docs/166 §4.6), so an engine row whose bank resolved samples now carries
        // sample-length gates instead of the minimum ladder that cut every SFX short.
        if (decoded->stats.sampleDerivedGates > 0) ++rowsWithSampleGates;
      }
    }
    std::printf("    [M] real oot non-voice rows: %d enumerated; sampled %d (first+last per bank), %d decoded, "
                "%d with bank\n",
                engineRows, attempted, decodedRows, bankRows);
    check(attempted == 14 && decodedRows == 14,
          "real oot: the first and last non-voice row of every bank decodes");
    check(bankRows >= 12, "real oot: most sampled non-voice rows build a bank (at least 12 of 14)");
    check(lengthsSane,
          "real oot: every sampled non-voice document keeps the script's own length (track end > script end)");
    check(reportSane, "real oot: the non-voice report names the dyntable and the document's decoded length");
    std::printf("    [M] real oot sample-derived gates: %d of %d decoded row(s) carry sample-length gates\n",
                rowsWithSampleGates, decodedRows);
    check(rowsWithSampleGates >= 1,
          "real oot: at least one engine row resolves its delay-0 gates from the bank-resolved sample "
          "length (the engine's own docs/166 §4.6 law; the minimum-ladder rounding cut them short)");
    // THE VOICE ROWS (the user's 2026-11-12 "voice playback length is truncated again" report): the voice
    // bank's delay-0 notes take the sample's length at the row's key-39 PLAYBACK rate. Pin the measured row
    // so the divisor cannot silently regress to the 32000 Hz storage base again.
    {
      const N64SfxRow* voice0 = nullptr;
      for (const N64SfxRow& row : catalogue->rows) {
        if (row.id == "SFX_ENGINE_voice_000") {
          voice0 = &row;
          break;
        }
      }
      check(voice0 != nullptr, "real oot: the voice bank offers SFX_ENGINE_voice_000");
      if (voice0 != nullptr) {
        const auto decoded = decodeN64SoundEffect(*built, *voice0);
        check(decoded.ok(), "real oot: the first voice row decodes");
        if (decoded.ok() && !decoded->samples.empty() && !decoded->sequence.tracks.empty()) {
          const akseq::codec::n64::N64TranscodedSample& sample = decoded->samples[0];
          const double rateHz = playbackRateHzOf(*decoded);
          const double seconds = rateHz > 0.0 ? static_cast<double>(sample.pcmSamples) / rateHz : 0.0;
          // The document's end tick is the last tie's tick + 1, so it can sit up to the ladder residual below
          // the gate; the gate margin (+2) covers it. Compare against the un-margined musical length.
          const int needed = static_cast<int>(std::ceil(seconds * 96.0));
          const int storageBaseNeeded = static_cast<int>(std::ceil(
              static_cast<double>(sample.pcmSamples) / sample.sourceRateHz * 96.0));
          const int trackEnd = decoded->sequence.tracks.front().endTick;
          std::printf("    [M] voice row %s: sample %u PCM frames, playback %.0f Hz (storage base %.0f Hz) = "
                      "%.4f s -> document end tick %d (needs >= %d; the storage-base divisor would end at %d)\n",
                      voice0->id.c_str(), sample.pcmSamples, rateHz, sample.sourceRateHz, seconds, trackEnd,
                      needed, storageBaseNeeded);
          check(trackEnd >= needed,
                "real oot: the voice row's delay-0 note lasts the sample's full length at its playback rate");
          check(trackEnd > storageBaseNeeded,
                "real oot falsifier: the voice row's document is longer than the 32000 Hz-base divisor allows, "
                "so a gate computed from sourceRateHz alone (the 2026-11-12 truncation) fails this check");
        }
      }
    }
    // THE PITCH-FOLD LAW, per built articulation (the 2026-11-10 audit's "correct sample rates" pin). The
    // bank folds a sample's engine playback rate (32000 Hz x tuning) into unityKey + fineTuneCents against
    // the Player's 44100 Hz reference: U = 39 + 12*log2(44100/storedRate). A row that breaks this law plays
    // at the wrong rate - the user's "bad sample rates" class. Every sampled bank row is checked exactly.
    int foldChecked = 0;
    int foldBroken = 0;
    for (std::size_t bank = 0; bank < firstOfBank.size(); ++bank) {
      for (const N64SfxRow* row : {firstOfBank[bank], lastOfBank[bank]}) {
        if (row == nullptr) continue;
        const auto decoded = decodeN64SoundEffect(*built, *row);
        if (!decoded.ok() || !decoded->hasBank) continue;
        for (const auto& art : decoded->bank.articulations) {
          if (art.storedRateHz < 1000u || art.storedRateHz > 65535u) {
            ++foldBroken;
            continue;
          }
          const double unityFull =
              39.0 + 12.0 * std::log2(44100.0 / static_cast<double>(art.storedRateHz));
          // THE PLAYER'S LAW (docs/171 §171.6a): the pitch term is key - unityKey + fine/100, so the
          // EFFECTIVE unity is unityKey - fineTuneCents/100. Getting this sign backward re-finds the very
          // bug that round fixed - the oracle already proved the builder's fold to 0.29 cents.
          const double carried = static_cast<double>(art.unityKey) -
                                 static_cast<double>(art.fineTuneCents) / 100.0;
          if (std::fabs(carried - unityFull) > 0.02) {
            ++foldBroken;
            std::printf("    [M] fold break row %s art: stored %u Hz -> expected unity %.2f, carried %d "
                        "%+d cents (%.2f), off %.2f semitones\n",
                        row->id.c_str(), art.storedRateHz, unityFull, art.unityKey, art.fineTuneCents,
                        carried, carried - unityFull);
          }
          ++foldChecked;
        }
      }
    }
    std::printf("    [M] real oot pitch-fold law: %d articulation(s) checked, %d broken\n", foldChecked,
                foldBroken);
    check(foldChecked >= 10 && foldBroken == 0,
          "real oot: every sampled articulation folds its storage rate to the engine's natural pitch "
          "(U = 39 + 12*log2(44100/storedRate) within 2 cents)");
  }

  // THE PITCH-COMMAND CORPUS TALLY (sequence-only decodes, so the sweep is fast). The user's "bad sample
  // rates on SFX" was the dropped-bend class: SFX scripts tune samples with the same bend/bendfine/freqscale
  // commands the music uses. Every site must now be carried (stats.bendCarryEvents > 0 iff sites > 0) and
  // the portamento sites are counted so their corpus weight is on the record, not guessed.
  {
    int rowsDecoded = 0;
    int rowsWithBends = 0;
    int bendSites = 0;
    int bendEvents = 0;
    int portamentoSites = 0;
    int vibratoSites = 0;
    int adsrSites = 0;
    int notesTotal = 0;
    bool carryConsistent = true;
    std::map<int, int> portamentoModes;  // the mode operand's low 7 bits; bit 7 = special, tallied apart
    for (const N64SfxRow& row : catalogue->rows) {
      if (row.kind == N64SfxKind::EngineIoUnenumerable) continue;
      akseq::codec::n64::N64SfxDecodeOptions options;
      options.buildBank = false;  // the tally is about the script's own commands; the bank is not decoded
      const auto decoded = decodeN64SoundEffect(*built, row, options);
      if (!decoded.ok()) continue;
      ++rowsDecoded;
      notesTotal += decoded->stats.notes;
      bendSites += decoded->stats.pitchBendEvents;
      bendEvents += decoded->stats.bendCarryEvents;
      portamentoSites += decoded->stats.portamentoEvents;
      vibratoSites += decoded->stats.vibratoEvents;
      adsrSites += decoded->stats.adsrEvents;
      if (decoded->stats.pitchBendEvents > 0) ++rowsWithBends;
      // The bend SITES must reach the model. bendCarryEvents counts the pitch-register writes, which now
      // also include the portamento glide's own 0xC0s - so only the forward direction proves the carry.
      if (decoded->stats.pitchBendEvents > 0 && decoded->stats.bendCarryEvents == 0) {
        carryConsistent = false;
      }
      for (const auto& channel : decoded->mml.channels) {
        for (const auto& layer : channel.layers) {
          for (const auto& command : layer.commands) {
            if (command.kind == MmlCommandKind::Portamento) {
              const int mode = command.argCount > 0 ? command.args[0] : -1;
              ++portamentoModes[mode];
            }
          }
        }
      }
    }
    std::string modeText;
    for (const auto& [mode, count] : portamentoModes) {
      modeText += " " + std::to_string(mode) + "x" + std::to_string(count);
    }
    std::printf("    [M] real oot sfx corpus: %d/%zu row(s) decoded, notes %d; bend sites %d on %d row(s) "
                "carried as %d event(s); portamento %d, vibrato %d, adsr %d site(s); modes:%s\n",
                rowsDecoded, catalogue->rows.size(), notesTotal, bendSites, rowsWithBends, bendEvents,
                portamentoSites, vibratoSites, adsrSites, modeText.c_str());
    check(rowsDecoded >= 1400, "real oot: the corpus sweep decodes essentially every offered row");
    check(carryConsistent,
          "real oot: every row with bend sites carries them (the dropped-bend class is gone from SFX too)");
    check(bendEvents > 0, "real oot: the corpus actually exercises the bend carry (sites > 0)");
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
      check(decodedFirst->stats.notes == 2,
            "real sm64: first row decodes to the reference decoder's 2 large-note notes");
      const std::vector<int> keys = modelNoteKeys(*decodedFirst);
      check(keys == std::vector<int>({41, 46}), "real sm64: first row keys are 41 and 46 (not 12/24)");
      check(reportContains(*decodedFirst, "channel prologue context"),
            "real sm64: first row reports the channel prologue context");
    }
  }
  if (last != nullptr) {
    std::printf("  [M] real sm64 last offered row: %s -> script offset 0x%04x\n", last->id.c_str(),
                last->scriptOffset);
  }
}

// The real Majora's Mask ROM (docs/178's fixture: a `.z64` under `<AKSEQ_N64_DIR>/zelda64_mm_n64`). MM shares
// the Zelda64 bank builder, so it shares the tuned-row gate law: FONT_SFX_1_023 on the measured MM build has
// TunedSample tuning 0.5 (a 16000 Hz key-39 playback rate) and 20736 PCM frames = 1.296 s, which the 32000 Hz
// storage-base divisor read as 0.648 s (a 65-tick gate instead of 127 - the user's "Zelda MM voices are
// truncated again" half). The section skips by name when the fixture is absent.
void realMmSection(const std::filesystem::path& root, bool* ran) {
  const std::filesystem::path mmDir = root / "zelda64_mm_n64";
  std::error_code ec;
  if (!std::filesystem::is_directory(mmDir, ec)) {
    std::printf("SKIP n64_sfx: real MM section (no zelda64_mm_n64 folder under AKSEQ_N64_DIR)\n");
    return;
  }
  std::filesystem::path romPath;
  for (std::filesystem::directory_iterator it(mmDir, ec), end; !ec && it != end; it.increment(ec)) {
    if (!it->is_regular_file(ec)) continue;
    const std::string extension = it->path().extension().string();
    if (extension == ".z64" || extension == ".v64" || extension == ".n64") {
      romPath = it->path();
      break;
    }
  }
  if (romPath.empty()) {
    std::printf("SKIP n64_sfx: real MM section (no .z64/.v64/.n64 under %s)\n", mmDir.string().c_str());
    return;
  }
  const std::vector<std::uint8_t> raw = readWholeFile(romPath);
  if (raw.empty()) {
    check(false, "real mm: cannot read " + romPath.string());
    return;
  }
  const akseq::codec::n64::N64RomProbe probe = akseq::codec::n64::probeN64Rom(raw);
  check(probe.order != akseq::codec::n64::N64RomOrder::Unknown, "real mm: the fixture is an N64 image");
  if (probe.order == akseq::codec::n64::N64RomOrder::Unknown) return;
  const std::vector<std::uint8_t> normalised = akseq::codec::n64::normaliseN64Rom(raw, probe.order);
  std::string detail;
  auto located = akseq::codec::n64::locateOotSet(normalised, {}, &detail);
  check(located.ok(), "real mm: locateOotSet locates the Majora's Mask audio set");
  if (!located.ok()) {
    std::printf("  %s\n", located.error.detail.c_str());
    return;
  }
  *ran = true;
  check(located->abiHint == MmlAbiId::Mm, "real mm: the cartridge's game code selects the Mm ABI");
  const auto catalogue = akseq::codec::n64::enumerateN64SoundEffects(*located);
  check(catalogue.ok(), "real mm: the ROM set enumerates sound-effect rows");
  if (!catalogue.ok()) {
    std::printf("  %s\n", catalogue.error.detail.c_str());
    return;
  }
  const std::size_t bankBytes = located->blob(N64BlobKind::Soundfont).size();
  const bool documentedBuild = bankBytes == 156656u;  // docs/178 §178.2's measured MM Audiobank
  int fontRows = 0;
  const N64SfxRow* row1023 = nullptr;
  for (const N64SfxRow& row : catalogue->rows) {
    if (row.kind == N64SfxKind::FontSfxList) ++fontRows;
    if (row.id == "FONT_SFX_1_023") row1023 = &row;
  }
  std::printf("  [M] real mm: %zu row(s) (%d font), Audiobank %zu B (documented build: %s)\n",
              catalogue->rows.size(), fontRows, bankBytes, documentedBuild ? "yes" : "no");
  if (documentedBuild) {
    check(catalogue->rows.size() == 2817 && fontRows == 541,
          "real mm: the measured MM build enumerates 541 font SFX rows + 2,275 engine-script rows from the "
          "mm/tools/extract_audio.py layout (player 464, item 112, environment 464, enemy 733, system 96, "
          "ocarina 16, voice 390) + the one unenumerable-class row");
    std::array<int, 7> perBank{};
    for (const N64SfxRow& row : catalogue->rows) {
      if (row.kind == N64SfxKind::EngineScript && row.engineBank >= 0 && row.engineBank < 7) {
        ++perBank[static_cast<std::size_t>(row.engineBank)];
      }
    }
    check(perBank == std::array<int, 7>{464, 112, 464, 733, 96, 16, 390},
          "real mm: the engine rows follow the MM bank layout (player 464 / item 112 / environment 464 / "
          "enemy 733 / system 96 / ocarina 16 / voice 390)");
  }
  check(row1023 != nullptr, "real mm: the catalogue offers FONT_SFX_1_023");
  if (row1023 != nullptr) {
    const auto decoded = decodeN64SoundEffect(*located, *row1023);
    check(decoded.ok(), "real mm: FONT_SFX_1_023 decodes");
    if (decoded.ok() && !decoded->samples.empty()) {
      const akseq::codec::n64::N64TranscodedSample& sample = decoded->samples[0];
      const double rateHz = playbackRateHzOf(*decoded);
      const double seconds = rateHz > 0.0 ? static_cast<double>(sample.pcmSamples) / rateHz : 0.0;
      const int needed = gateTicksForSeconds(seconds);
      const int storageBaseNeeded = gateTicksForSeconds(
          static_cast<double>(sample.pcmSamples) / sample.sourceRateHz);  // the pre-fix divisor
      std::printf("    [M] real mm FONT_SFX_1_023: tuning 0.5 -> %.0f Hz playback (storage base %.0f Hz), "
                  "%u PCM frames = %.4f s -> gate %d (needs %d; the storage-base divisor gives %d)\n",
                  rateHz, sample.sourceRateHz, sample.pcmSamples, seconds, decoded->mml.endTick, needed,
                  storageBaseNeeded);
      check(decoded->mml.endTick >= needed,
            "real mm: the font SFX gate covers the row sample's full length at its playback rate");
      check(decoded->mml.endTick > storageBaseNeeded,
            "real mm falsifier: the gate is longer than the 32000 Hz storage-base divisor allows (the 65-tick "
            "truncation the user heard)");
      if (documentedBuild) {
        check(decoded->mml.endTick == 127,
              "real mm: FONT_SFX_1_023's gate is the measured 127 ticks (1.296 s at 16000 Hz + 2)");
        check(storageBaseNeeded == 65,
              "real mm falsifier: the storage-base divisor reads the row as 65 ticks (0.648 s), the reported "
              "truncation");
      }
    }
  }
  // ---- THE SYSTEM BANK'S AUTHORED STEREO (2026-11-30) ------------------------------------------------
  // MM's system handler states `effects TRUE` and `panweight 0` and its menu effects pan their layers with
  // `notepan` (mm/assets/audio/sequences/seq_0.prg.seq: NA_SE_SY_WIN_OPEN layers 54/74, _SCROLL_LEFT 24,
  // _SCROLL_RIGHT 104, DECIDE 34/94/...). The decode must carry those as 0xAA pan events. The falsifier is
  // the pre-fix behaviour: MM's `panweight 0` sits AFTER the handler's wait loop, so the old prologue
  // redirect skipped it and every one of these came out as the channel's centre pan 64.
  struct PanCase {
    const char* id;
    std::vector<int> pans;
  };
  const PanCase panCases[] = {
      {"SFX_ENGINE_system_000", {54, 74}},
      {"SFX_ENGINE_system_037", {24}},
      {"SFX_ENGINE_system_038", {104}},
      {"SFX_ENGINE_system_008", {34, 94, 34, 94, 34, 94, 64}},
  };
  for (const PanCase& panCase : panCases) {
    const N64SfxRow* panRow = nullptr;
    for (const N64SfxRow& candidate : catalogue->rows) {
      if (candidate.id == panCase.id) panRow = &candidate;
    }
    check(panRow != nullptr, std::string("real mm: the catalogue offers ") + panCase.id);
    if (panRow == nullptr) continue;
    const auto decoded = decodeN64SoundEffect(*located, *panRow);
    check(decoded.ok(), std::string("real mm: ") + panCase.id + " decodes");
    if (!decoded.ok()) continue;
    const std::vector<int> pans = modelPanValues(*decoded);
    std::string got;
    std::string want;
    for (int value : pans) got += std::to_string(value) + " ";
    for (int value : panCase.pans) want += std::to_string(value) + " ";
    std::printf("    [M] real mm %s pan events: %s\n", panCase.id, got.c_str());
    check(pans == panCase.pans, std::string("real mm: ") + panCase.id +
                                    " carries the sequence's authored notepan positions (" + want +
                                    "), not the channel's centre pan");
  }
}


// ============================================================================================================
// N7c: THE SM64 DECODE CONTEXT + THE 0xA1 BAKE (docs/165 §12, docs/167 §167.5.3)
// ============================================================================================================
//
// The SM64 soundref entry is a CHANNEL-SCRIPT offset the engine reaches from the channel's DYNCALL LOOP, after
// the channel PROLOGUE ran `chan_largenoteson`. This fixture is the smallest sequence that shows the defect:
//   * the channel prologue (offset 0x20) sets large-notes and jumps to its poll loop (0x30);
//   * the row script (0x40) selects two instruments and starts layer 0 / layer 1, each carrying the reference
//     decoder's own note line: layer_note1 41, 0x0c, 117 / layer_note1 46, 0x18, 117 (two notes per layer);
//   * a two-sample `.ctl`/`.tbl` bank (two one-shot VADPCM samples) makes the two instrument uses resolve to
//     two DISTINCT articulations, so the 0xA1 bake is observable (program 0 for instrument 0, program 1 for
//     instrument 1).
// With the context decode the document has 2 notes/layer (keys 41 and 46). With the old direct wrapper the
// same bytes are read in short-notes mode (4 notes/layer: keys 41,12,46,24) - that variant is built below as
// the falsifier and its report line names the fallback.
void appendU8(std::vector<std::uint8_t>& bytes, std::uint8_t value) { bytes.push_back(value); }
void appendU16(std::vector<std::uint8_t>& bytes, std::uint16_t value) {
  const std::size_t at = bytes.size();
  bytes.resize(at + 2);
  putU16(bytes, at, value);
}
void appendU32(std::vector<std::uint8_t>& bytes, std::uint32_t value) {
  const std::size_t at = bytes.size();
  bytes.resize(at + 4);
  putU32(bytes, at, value);
}
void appendF32(std::vector<std::uint8_t>& bytes, float value) {
  const std::size_t at = bytes.size();
  bytes.resize(at + 4);
  putF32(bytes, at, value);
}
void align16(std::vector<std::uint8_t>& bytes) {
  while (bytes.size() % 16 != 0) bytes.push_back(0);
}

// The two-frame one-shot VADPCM payload (2 * 9 bytes, 32 decoded samples): a zero book and arbitrary codes;
// the transcode only needs it to be a decodable frame stream.
void appendSm64SfxFrames(std::vector<std::uint8_t>& bytes, std::uint8_t a, std::uint8_t b) {
  const auto frame = [&bytes](std::uint8_t header, std::uint8_t seed) {
    appendU8(bytes, header);
    for (int i = 0; i < 8; ++i) {
      const std::uint8_t high = static_cast<std::uint8_t>((seed + i * 3) & 0x0F);
      const std::uint8_t low = static_cast<std::uint8_t>((seed * 5 + i * 7 + 1) & 0x0F);
      appendU8(bytes, static_cast<std::uint8_t>((high << 4) | low));
    }
  };
  frame(0x00, a);
  frame(0x10, b);
}

// The two-sample bank: one ALSeqFile bank record with two instruments (instrument 0 -> sample A, instrument 1
// -> sample B). Every struct offset is relative to B, the control block after the 16-byte bank header.
void makeSm64SfxCtlTbl(std::vector<std::uint8_t>& ctl, std::vector<std::uint8_t>& tbl) {
  std::vector<std::uint8_t> data;
  appendU32(data, 0);  // B+0: drum pointer-table offset (no drums)
  const std::size_t inst0Word = data.size();
  appendU32(data, 0);
  const std::size_t inst1Word = data.size();
  appendU32(data, 0);
  align16(data);
  const auto writeSample = [&data](std::uint32_t sampleAddr) {
    appendU32(data, 0);  // unused/loaded word
    appendU32(data, sampleAddr);
    const std::size_t loopWord = data.size();
    appendU32(data, 0);
    const std::size_t bookWord = data.size();
    appendU32(data, 0);
    appendU32(data, 18);  // two 9-byte frames
    return std::pair<std::size_t, std::size_t>{loopWord, bookWord};
  };
  const auto writeBook = [&data]() {
    appendU32(data, 2);  // order
    appendU32(data, 1);  // npredictors
    for (int i = 0; i < 16; ++i) appendU16(data, 0);
    align16(data);
    return data.size();
  };
  const auto writeOneShotLoop = [&data]() {
    appendU32(data, 0);   // start
    appendU32(data, 32);  // end
    appendU32(data, 0);   // count 0 = one-shot
    appendU32(data, 0);
    align16(data);
    return data.size();
  };
  const std::size_t sampleA = data.size();
  const auto wordsA = writeSample(0);
  align16(data);
  const std::size_t bookA = data.size();
  writeBook();
  const std::size_t loopA = data.size();
  writeOneShotLoop();
  const std::size_t sampleB = data.size();
  const auto wordsB = writeSample(32);
  align16(data);
  const std::size_t bookB = data.size();
  writeBook();
  const std::size_t loopB = data.size();
  writeOneShotLoop();
  const auto writeInstrument = [&data](std::uint32_t sampleStruct) {
    appendU8(data, 0);    // loaded
    appendU8(data, 0);    // normalRangeLo
    appendU8(data, 127);  // normalRangeHi
    appendU8(data, 0);    // releaseRate
    appendU32(data, 0);   // envelope offset 0 = the engine default envelope
    // low / normal / high TunedSample (sample struct offset + tuning)
    appendU32(data, 0);
    appendF32(data, 1.0f);
    appendU32(data, sampleStruct);
    appendF32(data, 1.0f);
    appendU32(data, 0);
    appendF32(data, 1.0f);
  };
  const std::size_t inst0 = data.size();
  writeInstrument(static_cast<std::uint32_t>(sampleA));
  const std::size_t inst1 = data.size();
  writeInstrument(static_cast<std::uint32_t>(sampleB));
  align16(data);
  putU32(data, inst0Word, static_cast<std::uint32_t>(inst0));
  putU32(data, inst1Word, static_cast<std::uint32_t>(inst1));
  putU32(data, sampleA + 8, static_cast<std::uint32_t>(loopA));
  putU32(data, sampleA + 12, static_cast<std::uint32_t>(bookA));
  putU32(data, sampleB + 8, static_cast<std::uint32_t>(loopB));
  putU32(data, sampleB + 12, static_cast<std::uint32_t>(bookB));
  (void)wordsA;
  (void)wordsB;
  (void)inst0Word;

  ctl.clear();
  appendU16(ctl, 1);   // .ctl magic
  appendU16(ctl, 1);   // one bank
  appendU32(ctl, 16);  // entry offset (align16(4 + 8))
  appendU32(ctl, 16 + static_cast<std::uint32_t>(data.size()));
  align16(ctl);
  appendU32(ctl, 2);  // numInstruments
  appendU32(ctl, 0);  // numDrums
  appendU32(ctl, 0);  // shared sample bank flag
  appendU32(ctl, 0x19960214u);
  ctl.insert(ctl.end(), data.begin(), data.end());

  tbl.clear();
  appendU16(tbl, 2);   // .tbl magic
  appendU16(tbl, 1);   // one bank entry
  appendU32(tbl, 16);  // entry offset
  appendU32(tbl, 50);  // entry length: 18 bytes at 0, 18 bytes at 32
  align16(tbl);
  appendSm64SfxFrames(tbl, 1, 2);
  while (tbl.size() < 16 + 32) tbl.push_back(0);
  appendSm64SfxFrames(tbl, 3, 4);
}

// The synthetic sequence 0: header -> channel-0 prologue -> row script (two instruments, two layers) -> layer
// scripts with the reference decoder's two large-note lines each. `redirectablePrologue` is the falsifier
// switch: false replaces the prologue's `chan_jump` with `chan_end`, so the decode cannot run the row in the
// prologue context and must fall back (naming it).
std::vector<std::uint8_t> makeSm64SfxContextSequence(bool redirectablePrologue) {
  std::vector<std::uint8_t> sequence(0x100, 0);
  // Sequence header (offset 0): setvol 127; initchannels 0x3ff; startchannel 0 -> prologue 0x20; end.
  sequence[0] = 0xDB;
  sequence[1] = 0x7F;
  sequence[2] = 0xD7;
  sequence[3] = 0x03;
  sequence[4] = 0xFF;
  sequence[5] = 0x90;  // seq_startchannel | channel 0
  sequence[6] = 0x00;
  sequence[7] = 0x20;
  sequence[8] = 0xFF;
  // Channel prologue at 0x20: largenoteson; then (redirectable) chan_jump to the poll loop at 0x30, else end.
  sequence[0x20] = 0xC4;  // chan_largenoteson (docs/165 §4.7)
  if (redirectablePrologue) {
    sequence[0x21] = 0xFB;  // chan_jump
    sequence[0x22] = 0x00;
    sequence[0x23] = 0x30;
  } else {
    sequence[0x21] = 0xFF;  // chan_end: no control transfer to redirect
  }
  // Poll loop at 0x30 (never executed by the context decode: the prologue jump is patched to the row script).
  sequence[0x30] = 0xFE;  // chan_delay1
  sequence[0x31] = 0xFB;  // chan_jump 0x30
  sequence[0x32] = 0x00;
  sequence[0x33] = 0x30;
  // Row script at 0x40: setbank 0; instr 0; layer 0 -> 0x60; instr 1; layer 1 -> 0x70; end.
  std::size_t at = 0x40;
  sequence[at++] = 0xC6;  // chan_setbank 0
  sequence[at++] = 0x00;
  sequence[at++] = 0x90;  // chan_setlayer 0 -> 0x60
  sequence[at++] = 0x00;
  sequence[at++] = 0x60;
  sequence[at++] = 0x91;  // chan_setlayer 1 -> 0x70
  sequence[at++] = 0x00;
  sequence[at++] = 0x70;
  sequence[at++] = 0xFF;
  // Layer scripts at 0x60 and 0x70 (the reference decoder's own lines):
  //   layer_note1 41, 0x0c, 117   -> 0x69 0x0C 0x75   (large-note operands: var delay, velocity)
  //   layer_note1 46, 0x18, 117   -> 0x6E 0x18 0x75
  for (const std::size_t layer : {static_cast<std::size_t>(0x60), static_cast<std::size_t>(0x70)}) {
    const std::uint8_t instrument = layer == 0x60 ? 0 : 1;
    sequence[layer + 0] = 0xC6;  // layer_setinstr (docs/165 §4.7, layer context)
    sequence[layer + 1] = instrument;
    sequence[layer + 2] = 0x69;  // layer_note1 41, 0x0c, 117
    sequence[layer + 3] = 0x0C;
    sequence[layer + 4] = 0x75;
    sequence[layer + 5] = 0x6E;  // layer_note1 46, 0x18, 117
    sequence[layer + 6] = 0x18;
    sequence[layer + 7] = 0x75;
    sequence[layer + 8] = 0xFF;
  }
  return sequence;
}

struct Sm64SfxContextFixture {
  N64SetImage set;
  N64SfxRow row;
};

[[nodiscard]] Sm64SfxContextFixture makeSm64SfxContextFixture(bool redirectablePrologue) {
  Sm64SfxContextFixture fixture;
  std::vector<std::uint8_t> ctl;
  std::vector<std::uint8_t> tbl;
  makeSm64SfxCtlTbl(ctl, tbl);
  const std::vector<std::uint8_t> sequence = makeSm64SfxContextSequence(redirectablePrologue);
  std::vector<N64DescriptorTable> tables(4);
  tables[0].kind = N64DescriptorKind::Sm64CtlTable;
  {
    N64DescriptorEntry entry;
    entry.romAddr = 0;
    entry.size = static_cast<std::uint32_t>(ctl.size());
    tables[0].entries.push_back(entry);
  }
  tables[1].kind = N64DescriptorKind::Sm64TblTable;
  {
    N64DescriptorEntry entry;
    entry.romAddr = 0;
    entry.size = static_cast<std::uint32_t>(tbl.size());
    tables[1].entries.push_back(entry);
  }
  tables[2].kind = N64DescriptorKind::Sm64SequenceTable;
  {
    N64DescriptorEntry entry;
    entry.romAddr = 0;
    entry.size = static_cast<std::uint32_t>(sequence.size());
    tables[2].entries.push_back(entry);
  }
  tables[3].kind = N64DescriptorKind::Sm64BankSets;
  // gBankSetsData: a u16 offset table (one sequence) then {u8 count; u8 bankIds[count]} stored reversed.
  tables[3].aux = {0x00, 0x02, 0x01, 0x00};
  const auto payload = akseq::codec::n64::serializeAudioTables(tables, MmlAbiId::Sm64);
  check(payload.ok(), "n7c sm64 sfx: the fixture AudioTables payload serialises");
  if (!payload.ok()) return fixture;
  const std::vector<N64SetInput> inputs = {
      {N64BlobKind::AudioTables, "AudioTables", payload.value},
      {N64BlobKind::Soundfont, "sound_data.ctl", ctl},
      {N64BlobKind::SampleBank, "sound_data.tbl", tbl},
      {N64BlobKind::Sequence, "00_sound_player", sequence},
  };
  const auto built = akseq::codec::n64::buildSetImage(inputs, MmlAbiId::Sm64, "synthetic SM64 SFX bank");
  check(built.ok(), "n7c sm64 sfx: the two-sample bank set image builds");
  if (!built.ok()) return fixture;
  fixture.set = built.value;
  fixture.row.kind = N64SfxKind::EngineScript;
  fixture.row.sourceKind = N64BlobKind::Sequence;
  fixture.row.blobIndex = 0;
  fixture.row.id = "SOUNDREF_0_000";
  fixture.row.soundrefBlock = 0;
  fixture.row.soundrefEntry = 0;
  fixture.row.scriptOffset = 0x40;
  fixture.row.engineBank = -1;
  return fixture;
}

std::vector<int> modelNoteKeys(const N64Import& imported) {
  std::vector<int> keys;
  for (const auto& track : imported.sequence.tracks) {
    for (const auto& event : track.events) {
      if (event.category == akseq::codec::akao::Category::Note) keys.push_back(event.key);
    }
  }
  std::sort(keys.begin(), keys.end());
  return keys;
}

std::vector<int> modelPanValues(const N64Import& imported) {
  std::vector<int> pans;
  for (const auto& track : imported.sequence.tracks) {
    for (const auto& event : track.events) {
      if (event.category == akseq::codec::akao::Category::Control && event.opcode == 0xAA) {
        pans.push_back(event.operand);
      }
    }
  }
  return pans;
}

int countOpcode(const N64Import& imported, std::uint8_t opcode) {
  int count = 0;
  for (const auto& track : imported.sequence.tracks) {
    for (const auto& event : track.events) {
      if (event.opcode == opcode) ++count;
    }
  }
  return count;
}

void testSm64SfxDecodeContextAndBake() {
  {
    const Sm64SfxContextFixture fixture = makeSm64SfxContextFixture(true);
    const auto decoded = decodeN64SoundEffect(fixture.set, fixture.row);
    check(decoded.ok(), "n7c sm64 sfx: the prologue-context row decodes");
    if (decoded.ok()) {
      check(decoded->hasBank, "n7c sm64 sfx: the two-sample bank is built");
      check(decoded->stats.notes == 4, "n7c sm64 sfx: 2 notes per layer, not the short-note misreading");
      const std::vector<int> keys = modelNoteKeys(*decoded);
      check(keys == std::vector<int>({41, 41, 46, 46}),
            "n7c sm64 sfx: the model keys are the reference decoder's large-note keys 41/46 (no 12/24)");
      check(decoded->stats.programChanges == 2,
            "n7c sm64 sfx: two 0xA1 ProgramChange events baked (program 0 and program 1)");
      check(countOpcode(*decoded, 0xA1) == 2, "n7c sm64 sfx: the model carries two 0xA1 events");
      check(decoded->bank.articulations.size() == 2,
            "n7c sm64 sfx: two instrument uses transcode to two articulations");
      bool program0 = false;
      bool program1 = false;
      for (const auto& track : decoded->sequence.tracks) {
        int lastA1 = -1;
        for (const auto& event : track.events) {
          if (event.opcode == 0xA1) {
            lastA1 = event.operand;
            program0 = program0 || lastA1 == 0;
            program1 = program1 || lastA1 == 1;
          }
          if (event.category == akseq::codec::akao::Category::Note) {
            check(lastA1 >= 0, "n7c sm64 sfx: every note follows a 0xA1 ProgramChange in its track");
            break;
          }
        }
      }
      check(program0 && program1, "n7c sm64 sfx: the bake emits both instrument programs 0 and 1");
      check(reportContains(*decoded, "channel prologue context"),
            "n7c sm64 sfx: the report says the row decoded in its channel prologue context");
      check(reportContains(*decoded, "0xA1 ProgramChange event(s) baked"),
            "n7c sm64 sfx: the program line reports the baked 0xA1 events");
    }
  }
  {
    // THE FALSIFIER: the prologue cannot be redirected (no jump/delay/branch), so the decode falls back to the
    // direct wrapper - which reads the same large-note layer bytes in short-notes mode: 4 notes per layer
    // (41,12,46,24) instead of 2 (41,46), and the report names the fallback.
    const Sm64SfxContextFixture fixture = makeSm64SfxContextFixture(false);
    const auto decoded = decodeN64SoundEffect(fixture.set, fixture.row);
    check(decoded.ok(), "n7c sm64 sfx break: the un-redirectable prologue still yields a document (fallback)");
    if (decoded.ok()) {
      check(decoded->stats.notes == 8, "n7c sm64 sfx break: the fallback reads short notes (4 per layer)");
      const std::vector<int> keys = modelNoteKeys(*decoded);
      check(keys == std::vector<int>({12, 12, 24, 24, 41, 41, 46, 46}),
            "n7c sm64 sfx break: the fallback's keys are the short-note misreading (12/24 appear)");
      check(reportContains(*decoded, "channel prologue context was unavailable"),
            "n7c sm64 sfx break: the fallback is named in the report, never silent");
    }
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
  realMmSection(root, &ran);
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
  testFontSfxFullLengthSynthetic();
  testZeldaEngineEnumerationSynthetic();
  std::printf("n64_sfx: N7c decode context + 0xA1 bake\n");
  testSm64SfxDecodeContextAndBake();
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
