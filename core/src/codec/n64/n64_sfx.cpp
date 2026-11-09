// Akao Sequencer — Nintendo 64 sound-effect enumeration (N7a) implementation.
//
// The three shapes and the refusal lists are documented in n64_sfx.h. Facts cited here:
//   docs/167 §167.7 (the three shapes, zero-fabrication rule), docs/166 §3.2/§7.2 (Zelda64 font SFX list and
//   the gSoundFontTable shortData counts), docs/165 §3.2/§12 (SM64 sequence 0 = the SFX program; the 8
//   soundref tables at 0x14C/0x8F6/0xBB4/0xF8E/0x1AF3/0x1E4E/0x2971/0x2B1D with 112/56/64/128/40/128/32/64
//   u16 entries), docs/170 §8.2/§9 (the measured retail inventories). Pure bytes in, rows out.

#include "akseq/codec/n64/n64_sfx.h"

#include "akseq/codec/n64/n64_soundfont.h"

#include <algorithm>
#include <string>
#include <utility>

namespace akseq::codec::n64 {

namespace {

struct Sm64SoundrefBlock {
  std::uint32_t offset;   // byte offset of the u16 table inside sequence 0
  std::uint32_t entries;  // number of u16 script offsets
};

// docs/165 §12: the eight US soundref dynamic tables (the `chan_setdyntable` targets of sequence 0). The
// checked-in .s contains non-US `#if` branches with larger tables; VERSION_US is 112/56/64/128/40/128/32/64
// and was proven by assembling the source and comparing with the ROM byte-for-byte (docs/165 §13.3).
constexpr Sm64SoundrefBlock kSm64SoundrefBlocks[] = {
    {0x014C, 112},  // .channel0_table
    {0x08F6, 56},   // .channel1_table
    {0x0BB4, 64},   // .channel2_table
    {0x0F8E, 128},  // .channel38_table (channels 3 and 8)
    {0x1AF3, 40},   // .channel4_table
    {0x1E4E, 128},  // .channel59_table (channels 5 and 9)
    {0x2971, 32},   // .channel6_table
    {0x2B1D, 64},   // .channel7_table
};
constexpr std::size_t kSm64SoundrefBlockCount = sizeof(kSm64SoundrefBlocks) / sizeof(kSm64SoundrefBlocks[0]);
constexpr std::uint32_t kSm64SoundrefExpectedEntries = 624;  // 112+56+64+128+40+128+32+64

// The retail id-inventory facts the report line cites (docs/170 §8.2/§9). They are game-header data: an
// extracted set does not carry them, which is exactly why the engine-only class is not enumerated.
constexpr int kSm64RetailSoundIds = 483;
constexpr int kOotRetailSoundIds = 1263;

[[nodiscard]] Error makeError(Code code, std::string detail) {
  Error error;
  error.code = code;
  error.detail = std::move(detail);
  return error;
}

template <class T>
[[nodiscard]] Result<T> failure(Code code, std::string detail) {
  Result<T> result;
  result.error = makeError(code, std::move(detail));
  return result;
}

[[nodiscard]] std::string paddedIndex(int value) {
  std::string text = std::to_string(value);
  while (text.size() < 3) {
    text.insert(text.begin(), '0');
  }
  return text;
}

[[nodiscard]] std::uint16_t beU16(std::span<const std::uint8_t> bytes, std::size_t offset) {
  return static_cast<std::uint16_t>((static_cast<std::uint16_t>(bytes[offset]) << 8) |
                                    static_cast<std::uint16_t>(bytes[offset + 1]));
}

[[nodiscard]] const N64DescriptorTable* findDescriptorTable(const std::vector<N64DescriptorTable>& tables,
                                                            N64DescriptorKind kind) {
  for (const N64DescriptorTable& table : tables) {
    if (table.kind == kind) {
      return &table;
    }
  }
  return nullptr;
}

// The descriptor fields a Zelda64 soundfont needs, straight from the set's .8CT SoundfontTable record (the
// same 16-byte AudioTableEntry fields, docs/166 §3.1/§3.2).
[[nodiscard]] SoundfontDescriptor describeDescriptorSoundfont(const N64DescriptorEntry& entry, int fontId) {
  SoundfontDescriptor descriptor;
  descriptor.fontId = fontId;
  descriptor.numInstruments = (entry.shortData2 >> 8) & 0xFF;
  descriptor.numDrums = entry.shortData2 & 0xFF;
  descriptor.numSfx = entry.shortData3;
  descriptor.sampleBankIds[0] = (entry.shortData1 >> 8) & 0xFF;
  descriptor.sampleBankIds[1] = entry.shortData1 & 0xFF;
  descriptor.medium = entry.medium;
  descriptor.cachePolicy = entry.cachePolicy;
  descriptor.segmentOffset = entry.romAddr;
  descriptor.segmentSize = entry.size;
  return descriptor;
}

// The one honest row for shape (c). `note` states what is not enumerable and cites the retail inventory
// count; the row is a class marker, not an effect (docs/167 §167.7 shape (c)).
[[nodiscard]] N64SfxRow makeEngineIoRow(N64BlobKind sourceKind, int blobIndex, const std::string& note) {
  N64SfxRow row;
  row.kind = N64SfxKind::EngineIoUnenumerable;
  row.sourceKind = sourceKind;
  row.blobIndex = blobIndex;
  row.id = "ENGINE_ONLY_SFX";
  row.note = note;
  return row;
}

[[nodiscard]] std::string sm64ReportLine(int enumerated, std::uint32_t unreadable) {
  std::string line = "SM64: " + std::to_string(enumerated) + " of " +
                     std::to_string(kSm64SoundrefExpectedEntries) +
                     " engine-script sound entries enumerated from sequence 0's 8 soundref tables";
  if (unreadable != 0) {
    line += " (" + std::to_string(unreadable) + " entries are not statically readable from this set)";
  }
  line += "; the " + std::to_string(kSm64RetailSoundIds) +
          " SOUND_* game ids live in the game's headers, not in an extracted set, and engine "
          "I/O-triggered effects are not statically enumerable: 0 fabricated rows.";
  return line;
}

[[nodiscard]] std::string zeldaReportLine(int fontEntries, int fontsWithLists) {
  return "Zelda64: " + std::to_string(fontEntries) + " font SFX entries enumerated across " +
         std::to_string(fontsWithLists) + " soundfont(s) (gSoundFontTable SFX lists); the " +
         std::to_string(kOotRetailSoundIds) +
         " NA_SE_* game ids (7 banks) and engine I/O-triggered effects live in the game's headers/dispatch "
         "tables, not in an extracted set: 0 fabricated ids.";
}

[[nodiscard]] Result<N64SfxCatalogue> enumerateSm64(const N64SetImage& set, const N64SfxOptions& options) {
  const std::size_t sequenceBlobs = set.blobCount(N64BlobKind::Sequence);
  if (sequenceBlobs == 0) {
    return failure<N64SfxCatalogue>(
        Code::CorruptHeader,
        "SM64 set carries no Sequence blob: sequence 0 is the SFX program (docs/165 §3.2)");
  }
  if (options.sm64SoundPlayerBlobIndex < 0 ||
      static_cast<std::size_t>(options.sm64SoundPlayerBlobIndex) >= sequenceBlobs) {
    return failure<N64SfxCatalogue>(
        Code::CorruptHeader, "SM64 sound-player blob index " +
                                 std::to_string(options.sm64SoundPlayerBlobIndex) + " is outside the set's " +
                                 std::to_string(sequenceBlobs) + " Sequence blobs");
  }
  const std::span<const std::uint8_t> sequence = set.blob(
      N64BlobKind::Sequence, options.sm64SoundPlayerBlobIndex);
  N64SfxCatalogue catalogue;
  std::uint32_t unreadable = 0;
  std::uint32_t enumerated = 0;
  for (std::size_t block = 0; block < kSm64SoundrefBlockCount; ++block) {
    const Sm64SoundrefBlock& spec = kSm64SoundrefBlocks[block];
    const std::uint64_t blockEnd = static_cast<std::uint64_t>(spec.offset) + 2u * spec.entries;
    if (blockEnd > sequence.size()) {
      unreadable += spec.entries;
      catalogue.diagnostics.push_back("sm64: soundref block " + std::to_string(block) + " needs bytes " +
                                      std::to_string(spec.offset) + ".." + std::to_string(blockEnd) +
                                      " but sequence 0 is only " + std::to_string(sequence.size()) +
                                      " bytes; its " + std::to_string(spec.entries) +
                                      " entries are not statically readable (not fabricated)");
      continue;
    }
    for (std::uint32_t entry = 0; entry < spec.entries; ++entry) {
      const std::uint16_t scriptOffset =
          beU16(sequence, static_cast<std::size_t>(spec.offset) + 2u * entry);
      if (static_cast<std::size_t>(scriptOffset) >= sequence.size()) {
        catalogue.diagnostics.push_back("sm64: soundref block " + std::to_string(block) + " entry " +
                                        std::to_string(entry) + " points outside sequence 0 (offset " +
                                        std::to_string(scriptOffset) + " >= " +
                                        std::to_string(sequence.size()) + "); skipped, not fabricated");
        continue;
      }
      N64SfxRow row;
      row.kind = N64SfxKind::EngineScript;
      row.sourceKind = N64BlobKind::Sequence;
      row.blobIndex = options.sm64SoundPlayerBlobIndex;
      row.id = "SOUNDREF_" + std::to_string(block) + "_" + paddedIndex(static_cast<int>(entry));
      row.note = "sequence 0 soundref block " + std::to_string(block) + " entry " +
                 std::to_string(entry) + " (u16 script offset)";
      row.soundrefBlock = static_cast<int>(block);
      row.soundrefEntry = static_cast<int>(entry);
      row.scriptOffset = scriptOffset;
      catalogue.rows.push_back(std::move(row));
      ++enumerated;
    }
  }
  if (options.includeEngineIoRow) {
    catalogue.rows.push_back(makeEngineIoRow(
        N64BlobKind::Sequence, options.sm64SoundPlayerBlobIndex,
        "engine I/O-triggered effects (slot-0 triggers, runseq, game-state branches) and the " +
            std::to_string(kSm64RetailSoundIds) +
            " SOUND_* game ids are not statically enumerable from an extracted set"));
  }
  catalogue.reportLine = sm64ReportLine(static_cast<int>(enumerated), unreadable);
  return Result<N64SfxCatalogue>{std::move(catalogue), {}};
}

[[nodiscard]] Result<N64SfxCatalogue> enumerateZelda(const N64SetImage& set, const N64SfxOptions& options) {
  std::vector<N64DescriptorTable> parsedTables;
  const std::vector<N64DescriptorTable>* tables = options.descriptorTables;
  if (tables == nullptr) {
    const std::span<const std::uint8_t> payload = set.blob(N64BlobKind::AudioTables, 0);
    if (payload.empty()) {
      return failure<N64SfxCatalogue>(
          Code::CorruptHeader,
          "Zelda64 set carries no AudioTables blob: the gSoundFontTable SFX descriptors are required");
    }
    auto parsed = parseAudioTables(payload);
    if (!parsed.ok()) {
      return failure<N64SfxCatalogue>(parsed.error.code,
                                      "AudioTables: " + parsed.error.detail);
    }
    parsedTables = std::move(*parsed);
    tables = &parsedTables;
  }
  const N64DescriptorTable* soundfontTable = findDescriptorTable(*tables, N64DescriptorKind::SoundfontTable);
  if (soundfontTable == nullptr) {
    return failure<N64SfxCatalogue>(
        Code::CorruptHeader, "Zelda64 AudioTables carry no SoundfontTable descriptor");
  }
  const std::size_t soundfontBlobs = set.blobCount(N64BlobKind::Soundfont);
  if (soundfontBlobs == 0) {
    return failure<N64SfxCatalogue>(
        Code::CorruptHeader,
        "Zelda64 set carries no Soundfont blob: no font SFX list can be enumerated");
  }
  N64SfxCatalogue catalogue;
  const std::size_t pairs = std::min(soundfontTable->entries.size(), soundfontBlobs);
  if (soundfontTable->entries.size() != soundfontBlobs) {
    catalogue.diagnostics.push_back(
        "zelda64: gSoundFontTable has " + std::to_string(soundfontTable->entries.size()) +
        " descriptor rows but the set carries " + std::to_string(soundfontBlobs) +
        " Soundfont blobs; paired " + std::to_string(pairs) + " in table/blob order");
  }
  int fontEntries = 0;
  int fontsWithLists = 0;
  for (std::size_t fontId = 0; fontId < pairs; ++fontId) {
    const N64DescriptorEntry& descriptorEntry = soundfontTable->entries[fontId];
    const SoundfontDescriptor descriptor =
        describeDescriptorSoundfont(descriptorEntry, static_cast<int>(fontId));
    const std::span<const std::uint8_t> blob =
        set.blob(N64BlobKind::Soundfont, static_cast<int>(fontId));
    if (static_cast<std::size_t>(descriptor.segmentSize) != blob.size()) {
      catalogue.diagnostics.push_back(
          "zelda64: soundfont " + std::to_string(fontId) + " descriptor says " +
          std::to_string(descriptor.segmentSize) + " bytes but the set blob is " +
          std::to_string(blob.size()) + " bytes; font skipped");
      continue;
    }
    auto font = parseSoundfont(blob, descriptor);
    if (!font.ok()) {
      catalogue.diagnostics.push_back("zelda64: soundfont " + std::to_string(fontId) +
                                      " did not parse (" + font.error.detail + "); font skipped");
      continue;
    }
    if (!font->soundEffects.empty()) {
      ++fontsWithLists;
    }
    for (std::size_t sfx = 0; sfx < font->soundEffects.size(); ++sfx) {
      N64SfxRow row;
      row.kind = N64SfxKind::FontSfxList;
      row.sourceKind = N64BlobKind::Soundfont;
      row.blobIndex = static_cast<int>(fontId);
      row.id = "FONT_SFX_" + std::to_string(fontId) + "_" + paddedIndex(static_cast<int>(sfx));
      row.note = "gSoundFontTable row " + std::to_string(fontId) + ", SoundEffect " +
                 std::to_string(sfx) + " (one TunedSample)";
      row.fontId = static_cast<int>(fontId);
      row.sfxListIndex = static_cast<int>(sfx);
      row.sampleIndex = font->soundEffects[sfx].sample;
      catalogue.rows.push_back(std::move(row));
      ++fontEntries;
    }
  }
  if (options.includeEngineIoRow) {
    catalogue.rows.push_back(makeEngineIoRow(
        N64BlobKind::AudioTables, 0,
        "the " + std::to_string(kOotRetailSoundIds) +
            " NA_SE_* game ids (7 banks) and engine I/O-triggered effects are game-header/dispatch data "
            "not present in an extracted set: not statically enumerable"));
  }
  catalogue.reportLine = zeldaReportLine(fontEntries, fontsWithLists);
  return Result<N64SfxCatalogue>{std::move(catalogue), {}};
}

}  // namespace

const char* n64SfxKindName(N64SfxKind kind) noexcept {
  switch (kind) {
    case N64SfxKind::FontSfxList: return "FontSfxList";
    case N64SfxKind::EngineScript: return "EngineScript";
    case N64SfxKind::EngineIoUnenumerable: return "EngineIoUnenumerable";
  }
  return "Unknown";
}

Result<N64SfxCatalogue> enumerateN64SoundEffects(const N64SetImage& set, const N64SfxOptions& options) {
  if (set.bytes.empty() || set.blobs.empty()) {
    return failure<N64SfxCatalogue>(Code::TooSmall, "set image has no bytes/blobs to enumerate");
  }
  switch (set.abiHint) {
    case MmlAbiId::Sm64:
      return enumerateSm64(set, options);
    case MmlAbiId::Oot:
    case MmlAbiId::Mm:
      return enumerateZelda(set, options);
    case MmlAbiId::Unknown:
      break;
  }
  return failure<N64SfxCatalogue>(
      Code::UnsupportedValue,
      "set image has no ABI hint (MmlAbiId::Unknown): cannot choose a sound-effect model");
}

std::vector<N64SfxRow> listN64SoundEffects(const N64SetImage& set, const N64SfxOptions& options) {
  auto catalogue = enumerateN64SoundEffects(set, options);
  if (!catalogue.ok()) {
    return {};
  }
  return std::move(catalogue->rows);
}

std::string n64SfxRowLabel(const N64SfxRow& row) {
  return row.displayName.empty() ? row.id : row.displayName;
}

}  // namespace akseq::codec::n64
