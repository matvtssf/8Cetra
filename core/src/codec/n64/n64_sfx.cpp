// Akao Sequencer — Nintendo 64 sound-effect enumeration (N7a) implementation.
//
// The three shapes and the refusal lists are documented in n64_sfx.h. Facts cited here:
//   docs/167 §167.7 (the three shapes, zero-fabrication rule), docs/166 §3.2/§7.2 (Zelda64 font SFX list and
//   the gSoundFontTable shortData counts), docs/165 §3.2/§12 (SM64 sequence 0 = the SFX program; the 8
//   soundref tables at 0x14C/0x8F6/0xBB4/0xF8E/0x1AF3/0x1E4E/0x2971/0x2B1D with 112/56/64/128/40/128/32/64
//   u16 entries), docs/170 §8.2/§9 (the measured retail inventories). Pure bytes in, rows out.

#include "akseq/codec/n64/n64_sfx.h"
#include "akseq/codec/n64/conker_import.h"

#include "akseq/codec/n64/mml_seq.h"
#include "akseq/codec/n64/n64_bank.h"
#include "akseq/codec/n64/n64_soundfont.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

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

// Defined below (this file's readers/diagnostics); the enumeration helpers run before them.
[[nodiscard]] std::string hexValue(std::uint32_t value, int minDigits);
[[nodiscard]] std::uint16_t beU16(std::span<const std::uint8_t> bytes, std::size_t offset);

// ---------------------------------------------------------------------------------------------------------
// THE ZELDA64/OOT ENGINE-SFX DISPATCH TABLES (the user-reported missing "non-voice" effects).
//
// Sequence 0 is the game's general-SFX program (`NA_BGM_GENERAL_SFX`, docs/166 §9.4). Its game-side SFX
// requests arrive as an id on sequence IO ports 4/5 and are routed through SEVEN per-bank CHAN dyntables to
// the per-effect channel scripts — the six non-voice banks plus the voice bank. The tables are the decomp's
// documented layout (`oot/tools/extract_audio.py:158-186`, `SequenceTableSpec` rows; the decomp marks the
// section CHAN) and their measured entry counts are the bank inventory's: player 224 (128 + 96; the 96-entry
// block and its `dyntbl + 2*1*128` @bug are docs/166 §10.4), item 80, environment 248, enemy 499, system 72,
// ocarina 8, voice 128 = 1259 entries. The 1263-id inventory's remaining 4 ids have no table entry in the
// decomp spec (game-code special cases); the id NAMES are game-header data either way and are never invented.
struct ZeldaEngineBlock {
  std::uint32_t offset;   // byte offset of the u16 CHAN-script offset table inside sequence 0
  std::uint32_t entries;  // u16 entries in this block
};
struct ZeldaEngineBank {
  const char* name;      // the decomp's bank name ("player", "item", ...)
  int bank;              // 0..6 (the row's `engineBank`)
  ZeldaEngineBlock blocks[2];
  int blockCount;
  int totalEntries;
};
// OoT: the retail/beta layout (decomp `oot/tools/extract_audio.py`'s seq_disas_tables rows for sequence 0).
constexpr ZeldaEngineBank kZeldaOotEngineBanks[] = {
    {"player", 0, {{0x00E1, 128}, {0x01E1, 96}}, 2, 224},
    {"item", 1, {{0x0EE3, 80}, {0, 0}}, 1, 80},
    {"environment", 2, {{0x16D5, 248}, {0, 0}}, 1, 248},
    {"enemy", 3, {{0x315E, 499}, {0, 0}}, 1, 499},
    {"system", 4, {{0x5729, 72}, {0, 0}}, 1, 72},
    {"ocarina", 5, {{0x5EE5, 8}, {0, 0}}, 1, 8},
    {"voice", 6, {{0x5FF2, 128}, {0, 0}}, 1, 128},
};
constexpr int kZeldaOotEngineBankCount = sizeof(kZeldaOotEngineBanks) / sizeof(kZeldaOotEngineBanks[0]);
constexpr std::uint32_t kZeldaOotSeq0MinBytes = 0x5FF2u + 2u * 128u;  // last table end = 0x60F2

// MM: the layout its own decomp declares (`mm/tools/extract_audio.py:179-194`, the sequence-0 CHAN rows).
// MM dispatches through TWO or THREE handlers per bank and selects a sub-block from the id's high bits, but
// the CHAN tables themselves are contiguous, so a bank is one table here. The handler's `dyntbl` operands
// point inside these tables (`TABLE_PLAYER + 2*3*128` and the `ARRAY_011E` sub-table pointers).
constexpr ZeldaEngineBank kZeldaMmEngineBanks[] = {
    {"player", 0, {{0x012E, 464}, {0, 0}}, 1, 464},
    {"item", 1, {{0x1990, 112}, {0, 0}}, 1, 112},
    {"environment", 2, {{0x23E8, 464}, {0, 0}}, 1, 464},
    {"enemy", 3, {{0x567E, 733}, {0, 0}}, 1, 733},
    {"system", 4, {{0xA4C1, 96}, {0, 0}}, 1, 96},
    {"ocarina", 5, {{0xB163, 16}, {0, 0}}, 1, 16},
    {"voice", 6, {{0xB30E, 390}, {0, 0}}, 1, 390},
};
constexpr int kZeldaMmEngineBankCount = sizeof(kZeldaMmEngineBanks) / sizeof(kZeldaMmEngineBanks[0]);
constexpr std::uint32_t kZeldaMmSeq0MinBytes = 0xB163u + 2u * 16u;  // last table end = 0xB183

// ONE GAME'S LAYOUT. The tables are game-header/decomp data, never a retail ROM offset guess: each entry is
// validated as a script offset inside the set's own sequence-0 blob before a row is offered.
struct ZeldaEngineLayout {
  const char* name;
  const ZeldaEngineBank* banks;
  int bankCount;
  std::uint32_t minBytes;
  int retailSoundIds;  // the measured NA_SE_* inventory; -1 = not measured for this title
};
[[nodiscard]] ZeldaEngineLayout zeldaEngineLayout(MmlAbiId abi) noexcept {
  if (abi == MmlAbiId::Mm) {
    return {"mm", kZeldaMmEngineBanks, kZeldaMmEngineBankCount, kZeldaMmSeq0MinBytes, -1};
  }
  return {"oot", kZeldaOotEngineBanks, kZeldaOotEngineBankCount, kZeldaOotSeq0MinBytes, kOotRetailSoundIds};
}

// A Sequence blob's payload is a plausible sequence 0 for this layout when it is long enough for the last
// table and EVERY table entry is a CHAN-script offset inside the blob (the wrapper reserves bytes 0..3, so 4
// is the first usable script offset). This is the structural fallback for a set whose blob names are stripped.
[[nodiscard]] bool zeldaEngineLayoutValid(std::span<const std::uint8_t> sequence,
                                          const ZeldaEngineLayout& layout) {
  if (sequence.size() < layout.minBytes) {
    return false;
  }
  for (int i = 0; i < layout.bankCount; ++i) {
    const ZeldaEngineBank& bank = layout.banks[i];
    for (int block = 0; block < bank.blockCount; ++block) {
      const ZeldaEngineBlock& spec = bank.blocks[block];
      const std::uint64_t blockEnd = static_cast<std::uint64_t>(spec.offset) + 2u * spec.entries;
      if (blockEnd > sequence.size()) {
        return false;
      }
      for (std::uint32_t entry = 0; entry < spec.entries; ++entry) {
        const std::uint16_t value = beU16(sequence, static_cast<std::size_t>(spec.offset) + 2u * entry);
        if (value < 4u || static_cast<std::size_t>(value) >= sequence.size()) {
          return false;
        }
      }
    }
  }
  return true;
}

// The Sequence blob ordinals (the index `N64SetImage::blob(Sequence, i)` takes), in blob order.
[[nodiscard]] std::vector<int> sequenceBlobOrdinals(const N64SetImage& set) {
  std::vector<int> ordinals;
  int ordinal = 0;
  for (const N64SetBlob& blob : set.blobs) {
    if (blob.kind != N64BlobKind::Sequence) {
      continue;
    }
    ordinals.push_back(ordinal);
    ++ordinal;
  }
  return ordinals;
}

// Which Sequence blob is Zelda64's sequence 0: the requested ordinal, else the extracted blob whose name is
// `seq_0...`, else the first blob whose layout validates (the title's own table layout). -1 with a reason when
// none does.
[[nodiscard]] int findZeldaSeq0Blob(const N64SetImage& set, int requestedOrdinal,
                                    const ZeldaEngineLayout& layout, std::string* why) {
  const std::vector<int> ordinals = sequenceBlobOrdinals(set);
  if (ordinals.empty()) {
    *why = "the set carries no Sequence blob, so sequence 0's per-bank SFX dyntables are not in it";
    return -1;
  }
  if (requestedOrdinal >= 0) {
    if (static_cast<std::size_t>(requestedOrdinal) >= ordinals.size()) {
      *why = "zeldaSfxSequenceBlobIndex " + std::to_string(requestedOrdinal) + " is outside the set's " +
             std::to_string(ordinals.size()) + " Sequence blob(s)";
      return -1;
    }
    if (!zeldaEngineLayoutValid(set.blob(N64BlobKind::Sequence, requestedOrdinal), layout)) {
      *why = "Sequence blob " + std::to_string(requestedOrdinal) +
             " does not carry the documented " + std::string(layout.name) + " sequence-0 layout";
      return -1;
    }
    return requestedOrdinal;
  }
  // Name pass first: the extracted-set loader keeps the source's own file name (n64_set.h).
  int sequenceOrdinal = 0;
  for (const N64SetBlob& blob : set.blobs) {
    if (blob.kind != N64BlobKind::Sequence) {
      continue;
    }
    if (blob.name.find("seq_0") != std::string::npos &&
        zeldaEngineLayoutValid(set.blob(N64BlobKind::Sequence, sequenceOrdinal), layout)) {
      return sequenceOrdinal;
    }
    ++sequenceOrdinal;
  }
  for (int ordinal = 0; ordinal < static_cast<int>(ordinals.size()); ++ordinal) {
    if (zeldaEngineLayoutValid(set.blob(N64BlobKind::Sequence, ordinal), layout)) {
      return ordinal;
    }
  }
  *why = "no Sequence blob carries the documented " + std::string(layout.name) +
         " sequence-0 layout (at least " + std::to_string(layout.minBytes) +
         " bytes with every table entry a script offset inside the blob)";
  return -1;
}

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

// The bytes of ONE soundfont inside the set image. The set carries EITHER one Soundfont blob per
// gSoundFontTable row (a per-font set: the synthetic fixtures and any future splitter) OR ONE Soundfont blob
// that is the whole Audiobank segment (the extracted-set layout, n64_set.h's role table; docs/166 §3.5: the
// segment starts at table romAddr 0 and each row is a [romAddr, +size) span inside it). The blob count tells
// the shapes apart; a mismatch is reported, never guessed.
struct FontBlob {
  std::span<const std::uint8_t> bytes{};
  std::string error;  // empty = resolved
};

[[nodiscard]] FontBlob resolveFontBlob(const N64SetImage& set, const N64DescriptorEntry& entry, int fontId) {
  FontBlob out;
  const std::size_t fontBlobs = set.blobCount(N64BlobKind::Soundfont);
  if (fontBlobs == 1) {
    // The whole-Audiobank shape: the descriptor row is the span.
    const std::span<const std::uint8_t> whole = set.blob(N64BlobKind::Soundfont, 0);
    if (entry.size == 0) {
      out.error = "its descriptor row has size 0 (a pointer/no-data record), so it has no stored bytes";
      return out;
    }
    const std::uint64_t offset = entry.romAddr;
    if (offset > whole.size() || whole.size() - offset < entry.size) {
      out.error = "its descriptor span " + std::to_string(offset) + "+" + std::to_string(entry.size) +
                  " is outside the " + std::to_string(whole.size()) + "-byte Audiobank blob";
      return out;
    }
    out.bytes = whole.subspan(static_cast<std::size_t>(offset), static_cast<std::size_t>(entry.size));
    return out;
  }
  if (fontId < 0 || static_cast<std::size_t>(fontId) >= fontBlobs) {
    out.error = "the set carries " + std::to_string(fontBlobs) + " Soundfont blob(s), so there is no blob for " +
                "font id " + std::to_string(fontId);
    return out;
  }
  out.bytes = set.blob(N64BlobKind::Soundfont, fontId);
  if (out.bytes.size() != static_cast<std::size_t>(entry.size)) {
    out.error = "descriptor says " + std::to_string(entry.size) + " bytes but the set blob is " +
                std::to_string(out.bytes.size()) + " bytes";
  }
  return out;
}

// The one honest row for shape (c). `note` states what is not enumerable and cites the retail inventory
// count; the row is a class marker, not an effect (docs/167 §167.7 shape (c)).
[[nodiscard]] N64SfxRow makeEngineIoRow(N64BlobKind sourceKind, int blobIndex, const std::string& note) {  N64SfxRow row;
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

struct ZeldaEngineEnumeration {
  int entries = 0;
  int unreadable = 0;
  bool requested = true;
  bool sequenceFound = false;
  const char* layoutName = "oot";
  int retailSoundIds = kOotRetailSoundIds;
  int perBank[kN64SfxZeldaEngineBankCount] = {};
};

[[nodiscard]] std::string zeldaReportLine(int fontEntries, int fontsWithLists,
                                          const ZeldaEngineEnumeration& engine) {
  std::string line = "Zelda64: " + std::to_string(fontEntries) + " font SFX entries enumerated across " +
                     std::to_string(fontsWithLists) + " soundfont(s) (gSoundFontTable SFX lists)";
  if (!engine.requested) {
    line += " + 0 engine-script entries (engine-script enumeration was disabled by the caller)";
  } else if (engine.sequenceFound) {
    line += " + " + std::to_string(engine.entries) +
            " engine-script entries from sequence 0's 7 per-bank CHAN dyntables (" +
            std::string(engine.layoutName) + " layout)";
    if (engine.unreadable != 0) {
      line += " (" + std::to_string(engine.unreadable) + " table entries were not a readable script offset)";
    }
  } else {
    line += " + 0 engine-script entries (no sequence-0 per-bank dyntable layout in this set)";
  }
  if (engine.retailSoundIds > 0) {
    line += "; the " + std::to_string(engine.retailSoundIds) +
            " NA_SE_* id NAMES live in the game's headers (not in an extracted set)";
    if (engine.sequenceFound) {
      const int withoutEntry =
          engine.entries < engine.retailSoundIds ? engine.retailSoundIds - engine.entries : 0;
      if (withoutEntry > 0) {
        line += ", and " + std::to_string(withoutEntry) +
                " inventory ids have no sequence-0 table entry (game-code special cases)";
      }
    }
  } else {
    line += "; the NA_SE_* id NAMES live in the game's headers (not in an extracted set)";
  }
  line += ", and engine I/O-triggered effects (runseq / channel IO) are not statically enumerable: 0 "
          "fabricated ids.";
  return line;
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
  const std::size_t fontRows = soundfontTable->entries.size();
  if (soundfontBlobs == 1 && fontRows > 1) {
    // The extracted-set layout: ONE Soundfont blob is the whole Audiobank segment, and each table row is a
    // [romAddr, +size) span inside it (n64_set.h's role table; docs/166 §3.5). The previous 1:1 pairing would
    // have compared row 0's size with the whole segment and dropped every font, so the shared resolver below
    // slices by the descriptor's own span. Reading the real extracted OoT set this way is what makes the
    // measured 177 font SFX entries enumerable at all.
    catalogue.diagnostics.push_back(
        "zelda64: the set carries one Soundfont blob (the whole Audiobank segment, n64_set.h's extracted "
        "layout): each of the " +
        std::to_string(fontRows) +
        " gSoundFontTable rows was sliced by its own [romAddr, +size) span (docs/166 §3.5)");
  } else if (fontRows != soundfontBlobs) {
    catalogue.diagnostics.push_back(
        "zelda64: gSoundFontTable has " + std::to_string(fontRows) +
        " descriptor rows but the set carries " + std::to_string(soundfontBlobs) +
        " Soundfont blobs; paired " + std::to_string(std::min(fontRows, soundfontBlobs)) +
        " in table/blob order");
  }
  int fontEntries = 0;
  int fontsWithLists = 0;
  for (std::size_t fontId = 0; fontId < fontRows; ++fontId) {
    const N64DescriptorEntry& descriptorEntry = soundfontTable->entries[fontId];
    const FontBlob blob = resolveFontBlob(set, descriptorEntry, static_cast<int>(fontId));
    if (!blob.error.empty()) {
      catalogue.diagnostics.push_back("zelda64: soundfont " + std::to_string(fontId) + " " + blob.error +
                                      "; font skipped");
      continue;
    }
    const SoundfontDescriptor descriptor =
        describeDescriptorSoundfont(descriptorEntry, static_cast<int>(fontId));
    auto font = parseSoundfont(blob.bytes, descriptor);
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
  // SHAPE (b) FOR ZELDA64: the game's own per-bank SFX dispatch rows from sequence 0. These are the
  // non-voice effects the user could not find (environment, enemy, system, ...); the font lists above are the
  // voice/one-shot entries. Real rows only: a table entry that is not a plausible script offset is skipped and
  // counted, never fabricated.
  ZeldaEngineEnumeration engine;
  int seq0Ordinal = -1;
  engine.requested = options.enumerateZeldaEngineScripts;
  const ZeldaEngineLayout layout = zeldaEngineLayout(set.abiHint);
  engine.layoutName = layout.name;
  engine.retailSoundIds = layout.retailSoundIds;
  if (options.enumerateZeldaEngineScripts) {
    std::string why;
    seq0Ordinal = findZeldaSeq0Blob(set, options.zeldaSfxSequenceBlobIndex, layout, &why);
    if (seq0Ordinal < 0) {
      // A font-only set (no Sequence blob at all) is not a defect: the report line already says the class has
      // no sequence-0 layout. A set that DOES carry sequences but no sequence-0 layout is a diagnostic.
      if (set.blobCount(N64BlobKind::Sequence) != 0) {
        catalogue.diagnostics.push_back("zelda64: " + why +
                                        "; the engine-script (non-voice) class is not enumerated, and the report "
                                        "names the missing class");
      }
    } else {
      engine.sequenceFound = true;
      const std::span<const std::uint8_t> sequence = set.blob(N64BlobKind::Sequence, seq0Ordinal);
      for (int bankIndex = 0; bankIndex < layout.bankCount; ++bankIndex) {
        const ZeldaEngineBank& bank = layout.banks[bankIndex];
        int entryIndex = 0;
        for (int block = 0; block < bank.blockCount; ++block) {
          const ZeldaEngineBlock& spec = bank.blocks[block];
          for (std::uint32_t entry = 0; entry < spec.entries; ++entry, ++entryIndex) {
            const std::uint16_t scriptOffset =
                beU16(sequence, static_cast<std::size_t>(spec.offset) + 2u * entry);
            if (scriptOffset < 4u || static_cast<std::size_t>(scriptOffset) >= sequence.size()) {
              ++engine.unreadable;
              catalogue.diagnostics.push_back(
                  "zelda64: " + std::string(bank.name) + " dyntable entry " + std::to_string(entryIndex) +
                  " at sequence offset " + hexValue(static_cast<std::uint32_t>(spec.offset) + 2u * entry, 4) +
                  " is " + std::to_string(scriptOffset) + " (not a CHAN-script offset inside the " +
                  std::to_string(sequence.size()) + "-byte sequence blob); skipped, not fabricated");
              continue;
            }
            N64SfxRow row;
            row.kind = N64SfxKind::EngineScript;
            row.sourceKind = N64BlobKind::Sequence;
            row.blobIndex = seq0Ordinal;
            row.engineBank = bank.bank;
            row.scriptTableOffset = spec.offset;
            row.soundrefBlock = bank.bank;
            row.soundrefEntry = entryIndex;
            row.scriptOffset = scriptOffset;
            row.id = std::string("SFX_ENGINE_") + bank.name + "_" + paddedIndex(entryIndex);
            row.note = "sequence 0 " + std::string(bank.name) + " CHAN dyntable at sequence offset " +
                       hexValue(spec.offset, 4) + ", entry " + std::to_string(entryIndex) +
                       " -> channel script at sequence offset " + hexValue(scriptOffset, 4) +
                       " (decomp table specs; docs/166 §9.4)";
            catalogue.rows.push_back(std::move(row));
            ++engine.entries;
            ++engine.perBank[static_cast<std::size_t>(bank.bank)];
          }
        }
      }
    }
  }
  if (options.includeEngineIoRow) {
    catalogue.rows.push_back(makeEngineIoRow(
        N64BlobKind::Sequence, seq0Ordinal,
        "engine I/O-triggered effects (runseq / channel IO / game-state branches) are not statically "
        "enumerable; the NA_SE_* id names are game-header data. The engine-script rows above are the game's own "
        "per-bank CHAN dispatch entries (docs/166 §9.4); any remaining id without a table entry is counted in "
        "the report line, never fabricated"));
  }
  catalogue.reportLine = zeldaReportLine(fontEntries, fontsWithLists, engine);
  return Result<N64SfxCatalogue>{std::move(catalogue), {}};
}

// ---- A `B1` BANK'S INSTRUMENT 0 IS THE GAME'S SOUND-EFFECT LIST (Conker + GoldenEye, 2026-11-28) ---------
//
// The `B1` bank's instrument 0 is not a playable instrument in the music sense: it is the sound list the game's
// effect engine selects from. Every record carries its own wave, envelope and key/velocity map, so one row per
// SOUND is the honest catalogue - no engine script, no fabricated ids. The decode (below) plays one row as a
// one-note document through the SAME import a song uses.
//
// TWO GAMES SHIP THIS SHAPE, and their sets differ only in WHICH blob pair holds the bank:
//   * Conker: ONE bank (`B1`, Rare's pointer encoding) in ConkerControl/Soundfont/SampleBank blob 0.
//   * GoldenEye 007: the ROM carries TWO bank files (`goldeneye.h`), music first and the effect engine's own
//     261-record bank second, so the set carries two ConkerControl/SampleBank pairs and this reads pair 1 with
//     `PlainOffsets` (the SDK's bank file, every pointer file-relative).
struct BankSfxSource {
  const char* game = "";       // "Conker" / "GoldenEye 007" (the report's first word)
  const char* idPrefix = "";   // the row ids' prefix
  const char* bankName = "";   // how the report names the bank
  // THE FAMILY'S EFFECT ENGINE READS THE RECORD ITS OWN WAY. Conker's `n_sndplayer.c` and GoldenEye's
  // `snd.c` are the same effect-player law: `keyMin & 0x3F` is a slot group, `keyMax & 0x0F` an FX MIX,
  // `keyMax & 0x20` a pitch flag, and the voice rate is
  // `alCents2Ratio(keyBase*100 + (flag ? 0 : detune) - 6000)`. Both rows state those parameters and carry
  // the note key that reproduces the rate (`N64SfxRow::pitchKey`) plus the wet fraction (`reverbSend`).
  // Reading these bytes as sequence keys is what played the effects at the wrong speed: Conker's
  // instrument-0 maps are degenerate (many are key 0..0), so a keyBase of 54 must become note 48, not 54.
  bool engineSfxParameters = false;
  // THE PITCH SHIFT THE ENGINE'S SOUND PLAYER CARRIES (Banjo-Kazooie, 2026-11-28): its effect engine is the
  // SDK sound player, whose setup starts every voice at `alCents2Ratio(keyBase*100 + detune - 6000)` - the
  // same -6000 shift GoldenEye's snd.c measures (docs/222 sec 9a) - so keyBase 60 is the recorded rate and
  // the row's note key is `2*keyBase - 60`. Reading the key base as a sequence-player unity key played the
  // effects off speed.
  bool pitchShift6000 = false;
};

Result<N64SfxCatalogue> enumerateBankSoundList(const N64SetImage& set, int bankIndex,
                                               ConkerBankPointers pointers, const BankSfxSource& source) {
  N64SfxCatalogue catalogue;
  const std::size_t controls = set.blobCount(N64BlobKind::ConkerControl);
  const std::size_t sampleBanks = set.blobCount(N64BlobKind::SampleBank);
  if (bankIndex < 0 || static_cast<std::size_t>(bankIndex) >= controls ||
      static_cast<std::size_t>(bankIndex) >= sampleBanks) {
    return failure<N64SfxCatalogue>(
        Code::CorruptHeader, std::string(source.game) + ": the set carries " + std::to_string(controls) +
                                 " ConkerControl blob(s) and " + std::to_string(sampleBanks) +
                                 " SampleBank blob(s), so bank index " + std::to_string(bankIndex) +
                                 " names no bank pair");
  }
  const auto control = set.blob(N64BlobKind::ConkerControl, bankIndex);
  const auto samples = set.blob(N64BlobKind::SampleBank, bankIndex);
  // The external bank data: Conker's Rare encoding puts it in a Soundfont blob of its own, while the SDK's own
  // bank file is SELF-CONTAINED - every pointer is file-relative, so the control blob is its own external data.
  const bool plainPointers = pointers == ConkerBankPointers::PlainOffsets ||
                             pointers == ConkerBankPointers::PlainOffsetsDirect ||
                             pointers == ConkerBankPointers::PlainOffsetsAtBase ||
                             pointers == ConkerBankPointers::BanjoTooieFlat;
  const auto external = plainPointers ? control : set.blob(N64BlobKind::Soundfont, 0);
  if (control.empty() || external.empty() || samples.empty()) {
    return failure<N64SfxCatalogue>(
        Code::UnsupportedValue,
        std::string(source.game) + ": the set image does not carry the bank pair (a ConkerControl blob, " +
            (plainPointers ? std::string() : std::string("a Soundfont blob, ")) + "a SampleBank blob)");
  }
  auto bank = parseConkerBank(control, external, samples, pointers);
  if (!bank.ok()) {
    return failure<N64SfxCatalogue>(bank.error.code, std::string(source.game) + " sound effects: " +
                                                            bank.error.detail);
  }
  if (bank->instruments.empty() || !bank->instruments.front().present) {
    return failure<N64SfxCatalogue>(Code::NoSequence,
                                    std::string(source.game) +
                                        ": the bank's instrument 0 (the game's sound-effect list) is absent");
  }
  const ConkerInstrument& list = bank->instruments.front();
  catalogue.rows.reserve(list.sounds.size());
  int withoutWave = 0;
  for (const int soundIndex : list.sounds) {
    if (soundIndex < 0 || static_cast<std::size_t>(soundIndex) >= bank->sounds.size()) continue;
    const ConkerSound& sound = bank->sounds[static_cast<std::size_t>(soundIndex)];
    N64SfxRow row;
    row.kind = N64SfxKind::BankSfxRecord;
    row.sourceKind = N64BlobKind::ConkerControl;
    row.blobIndex = bankIndex;
    row.id = std::string(source.idPrefix) + std::to_string(soundIndex);
    row.fontId = 0;
    row.sfxListIndex = soundIndex;
    row.sampleIndex = sound.wave;
    if (sound.keyMap >= 0 && static_cast<std::size_t>(sound.keyMap) < bank->keyMaps.size()) {
      const ConkerKeyMap& keyMap = bank->keyMaps[static_cast<std::size_t>(sound.keyMap)];
      if (source.engineSfxParameters) {
        // THE ENGINE'S OWN PARAMETERS (`snd.c`, quoted in `n64_sfx.h`'s row fields). The note key reproduces the
        // voice rate the engine computes; for 254 of the 261 sounds the detune cancels exactly, and the 7 that
        // set `keyMax & 0x20` ignore their detune in the engine, so this key is at most 29 cents off for them.
        const int group = keyMap.keyMin & 0x3F;
        const int fxMix = keyMap.keyMax & 0x0F;
        const bool ignoresDetune = (keyMap.keyMax & 0x20) != 0;
        row.pitchKey = std::clamp(2 * static_cast<int>(keyMap.keyBase) - 60, 0, 127);
        row.reverbSend = fxMix * 8;
        const int gameCents = static_cast<int>(keyMap.keyBase) * 100 - 6000 + (ignoresDetune ? 0 : keyMap.detune);
        row.note = "sound " + std::to_string(soundIndex) + ": group " + std::to_string(group) + ", fx mix " +
                   std::to_string(fxMix) + " (send " + std::to_string(fxMix * 8) + "/127), pitch " +
                   std::to_string(gameCents) + " cents off the recorded rate ("
                   "key base " + std::to_string(keyMap.keyBase) + ", detune " + std::to_string(keyMap.detune) +
                   (ignoresDetune ? ", ignored)" : ")");
      } else if (source.pitchShift6000) {
        row.pitchKey = std::clamp(2 * static_cast<int>(keyMap.keyBase) - 60, 0, 127);
        const int gameCents = static_cast<int>(keyMap.keyBase) * 100 + static_cast<int>(keyMap.detune) - 6000;
        row.note = "sound " + std::to_string(soundIndex) + ": the engine plays at " +
                   std::to_string(gameCents) + " cents off the recorded rate (key base " +
                   std::to_string(keyMap.keyBase) + ", detune " + std::to_string(keyMap.detune) +
                   ", the sound player's -6000 setup shift); the note key " +
                   std::to_string(row.pitchKey) + " reproduces the recorded rate";
      } else {
        row.note = "instrument 0 sound " + std::to_string(soundIndex) + ": keys " +
                   std::to_string(keyMap.keyMin) + ".." + std::to_string(keyMap.keyMax) + ", velocities " +
                   std::to_string(keyMap.velocityMin) + ".." + std::to_string(keyMap.velocityMax) +
                   ", key base " + std::to_string(keyMap.keyBase);
      }
    } else {
      row.note = "instrument 0 sound " + std::to_string(soundIndex) + ": no key map";
    }
    if (sound.wave < 0) ++withoutWave;
    catalogue.rows.push_back(std::move(row));
  }
  catalogue.reportLine = std::string(source.game) + " sound effects: " +
                         std::to_string(catalogue.rows.size()) +
                         " row(s), one per instrument-0 sound record of " + source.bankName + " (" +
                         std::to_string(withoutWave) +
                         " record(s) without a readable wave); every row decodes as a one-note document through "
                         "the same import a song uses, and the names are the bank's own indices (the game's "
                         "sound-id table is game-header data)";
  if (catalogue.rows.empty()) {
    catalogue.diagnostics.push_back(std::string(source.game) +
                                    ": the bank's instrument 0 lists no readable sound record");
  }
  return Result<N64SfxCatalogue>{std::move(catalogue), {}};
}

// CONKER: one bank, Rare's pointer encoding, blob pair 0.
Result<N64SfxCatalogue> enumerateConker(const N64SetImage& set, const N64SfxOptions& options) {
  (void)options;
  return enumerateBankSoundList(set, 0, ConkerBankPointers::RareEncoded,
                                BankSfxSource{"Conker", "CONKER_SFX_", "the game's B1 bank",
                                              /*engineSfxParameters=*/true});
}

// GOLDENEYE 007: the ROM's SECOND bank - the effect engine's own 261-record list, `snd.c`'s - as blob pair 1.
Result<N64SfxCatalogue> enumerateGoldenEye(const N64SetImage& set, const N64SfxOptions& options) {
  return enumerateBankSoundList(set, options.goldenEyeSfxBankIndex, ConkerBankPointers::PlainOffsets,
                                BankSfxSource{"GoldenEye 007", "GOLDENEYE_SFX_",
                                              "the effect engine's own sfx bank",
                                              /*engineSfxParameters=*/true});
}

// BANJO-KAZOOIE (`banjo.h`): the ROM's second bank is `sfxInstruments_init`'s one-instrument list, shipped
// as the SDK's plain-offset `B1` file. The game's effect engine selects a sound by INDEX and plays it through
// the SEQUENCE player's own law (`sfxInstruments_func_8033531C` -> the bank sound lookup), so the rows keep
// the musical key/velocity reading - `engineSfxParameters` stays false, unlike GoldenEye's `snd.c` machine.
Result<N64SfxCatalogue> enumerateBanjo(const N64SetImage& set, const N64SfxOptions& options) {
  return enumerateBankSoundList(set, options.banjoSfxBankIndex, ConkerBankPointers::PlainOffsetsAtBase,
                                BankSfxSource{"Banjo-Kazooie", "BANJO_SFX_",
                                              "the sound-effect engine's own sfx bank",
                                              /*engineSfxParameters=*/false,
                                              /*pitchShift6000=*/true});
}

// DONKEY KONG 64 (`dk64.h`): pair 1 is the LZB-inflated `B1` SFX bank (`n_sndplayer.c` lines 584-590),
// which uses the same `keyMax & 0x20` / `(keyMax & 0xF) * 8` parameter encoding as GoldenEye's `snd.c` over
// `+0` ADPCM waves (`PlainOffsetsDirect`).
Result<N64SfxCatalogue> enumerateDk64(const N64SetImage& set, const N64SfxOptions& options) {
  return enumerateBankSoundList(set, options.dk64SfxBankIndex, ConkerBankPointers::PlainOffsetsDirect,
                                BankSfxSource{"Donkey Kong 64", "DK64_SFX_",
                                              "the sound-effect engine's own sfx bank",
                                              /*engineSfxParameters=*/true});
}

// BANJO-TOOIE (`banjo_tooie.h`): pair 0 is the flat sound bank whose instrument 0 lists the 695 SFX,
// played with the SDK sound player's -6000 setup shift (`pitchShift6000 = true`).
Result<N64SfxCatalogue> enumerateBanjoTooie(const N64SetImage& set, const N64SfxOptions& options) {
  return enumerateBankSoundList(set, options.banjoTooieSfxBankIndex, ConkerBankPointers::BanjoTooieFlat,
                                BankSfxSource{"Banjo-Tooie", "BANJO2_SFX_",
                                              "the game's flat sound bank (instrument 0)",
                                              /*engineSfxParameters=*/false,
                                              /*pitchShift6000=*/true});
}

}  // namespace

const char* n64SfxKindName(N64SfxKind kind) noexcept {
  switch (kind) {
    case N64SfxKind::FontSfxList: return "FontSfxList";
    case N64SfxKind::EngineScript: return "EngineScript";
    case N64SfxKind::EngineIoUnenumerable: return "EngineIoUnenumerable";
    case N64SfxKind::BankSfxRecord: return "BankSfxRecord";
  }
  return "Unknown";
}

const char* n64SfxEngineBankName(int bank) noexcept {
  if (bank < 0 || bank >= kZeldaOotEngineBankCount) {
    return "unknown";
  }
  return kZeldaOotEngineBanks[static_cast<std::size_t>(bank)].name;
}

int n64SfxZeldaEngineBankEntries(int bank) noexcept {
  if (bank < 0 || bank >= kZeldaOotEngineBankCount) {
    return 0;
  }
  return kZeldaOotEngineBanks[static_cast<std::size_t>(bank)].totalEntries;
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
    case MmlAbiId::Conker:
      return enumerateConker(set, options);
    case MmlAbiId::GoldenEye:
      // THE EFFECTS ARE THE ROM'S SECOND BANK (`goldeneye.h`): `snd.c`'s own 261-record list, shipped as the
      // SDK's plain-offset `B1` file. The set carries it as blob pair 1, so the rows are the same shape Conker's
      // effects are - one record per sound - and the decode plays each through the same one-note import.
      return enumerateGoldenEye(set, options);
    case MmlAbiId::BanjoKazooie:
      // THE EFFECTS ARE THE ROM'S SECOND BANK (`banjo.h`): `sfxInstruments_init`'s one-instrument list, shipped
      // as the SDK's plain-offset `B1` file as blob pair 1. The rows are the same shape Conker's effects are.
      return enumerateBanjo(set, options);
    case MmlAbiId::Dk64:
      return enumerateDk64(set, options);
    case MmlAbiId::BanjoTooie:
      return enumerateBanjoTooie(set, options);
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

// ============================================================================================================
// N7b — the one-document decode and the catalogue conversion.
//
// The design (the two shapes, the bank policy, the report lines and the refusals) is n64_sfx.h's N7b block
// comment; this file restates only the mechanics. Format facts cited below: docs/166 §7.2 (a `SoundEffect` is
// one `TunedSample` = {sample, tuning}), docs/165 §3.2/§12 (sequence 0 is the SFX program; its eight soundref
// tables hold CHANNEL-script offsets), docs/166 §3.5 (the extracted Audiobank is ONE segment and the
// gSoundFontTable rows are per-font spans inside it), docs/167 §167.7 (every offered row decodes to a real
// document through the ordinary importer), docs/168 §168.10 (N7 acceptance: non-empty sequence, gate >= 1 tick,
// a stated program, one articulation for the font shape).
// ============================================================================================================

namespace {

// Diagnostic spelling of a byte offset; no iostream/locale in a codec (docs/83 §2).
[[nodiscard]] std::string hexValue(std::uint32_t value, int minDigits) {
  constexpr char kDigits[] = "0123456789abcdef";
  std::string out = "0x";
  int shift = 28;
  while (shift > 0 && shift / 4 >= minDigits && ((value >> shift) & 0xFu) == 0) shift -= 4;
  for (; shift >= 0; shift -= 4) out.push_back(kDigits[(value >> shift) & 0xFu]);
  return out;
}

// The eight soundref blocks' OWNER channels (docs/165 §12): the block labels are channel0/channel1/channel2/
// channel38/channel4/channel59/channel6/channel7, so a row of block 3 is channel 3's table (channel 8 shares
// it) and block 5 is channel 5's (9 shares it). The decode walks the row's channel script in that channel's
// context, exactly the context the engine runs it in.
constexpr int kSoundrefBlockChannels[] = {0, 1, 2, 3, 4, 5, 6, 7};

// True for the note-family kinds the neutral decoder emits (the mapper's `isNoteKind` is internal to
// n64_import.cpp; this is the same vocabulary the walker uses to count notes).
[[nodiscard]] bool isNoteKind(MmlCommandKind kind) noexcept {
  switch (kind) {
    case MmlCommandKind::Note:
    case MmlCommandKind::NoteNoDelay:
    case MmlCommandKind::NoteVelocityGate:
    case MmlCommandKind::ShortNote:
      return true;
    default:
      return false;
  }
}

[[nodiscard]] int countNotes(const MmlSequence& mml) {
  int notes = 0;
  for (const MmlChannel& channel : mml.channels) {
    for (const MmlLayer& layer : channel.layers) {
      for (const MmlCommand& command : layer.commands) {
        if (isNoteKind(command.kind)) ++notes;
      }
    }
  }
  return notes;
}

// ---- the Zelda64 descriptor tables a FontSfxList decode needs -------------------------------------------------

struct ZeldaDescriptorSource {
  std::vector<N64DescriptorTable> tables;
  const N64DescriptorTable* soundfontTable = nullptr;
  const N64DescriptorTable* sampleBankTable = nullptr;
};

[[nodiscard]] Result<ZeldaDescriptorSource> zeldaDescriptorSource(const N64SetImage& set) {
  const std::span<const std::uint8_t> payload = set.blob(N64BlobKind::AudioTables, 0);
  if (payload.empty()) {
    return failure<ZeldaDescriptorSource>(
        Code::CorruptHeader,
        "the set carries no AudioTables blob, so its gSoundFontTable rows are unknown");
  }
  auto parsed = parseAudioTables(payload);
  if (!parsed.ok()) {
    return failure<ZeldaDescriptorSource>(parsed.error.code,
                                          "the set's AudioTables descriptor payload did not parse: " +
                                              parsed.error.detail);
  }
  ZeldaDescriptorSource source;
  source.tables = std::move(*parsed);
  source.soundfontTable = findDescriptorTable(source.tables, N64DescriptorKind::SoundfontTable);
  source.sampleBankTable = findDescriptorTable(source.tables, N64DescriptorKind::SampleBankTable);
  return Result<ZeldaDescriptorSource>{std::move(source), {}};
}

// One font's parsed records (the SFX list is what shape (a) needs; the sample records matter for the bank).
struct FontSource {
  SoundfontDescriptor descriptor{};
  Soundfont font{};
  std::span<const std::uint8_t> bytes{};
};

[[nodiscard]] Result<FontSource> resolveZeldaFont(const N64SetImage& set, const N64DescriptorTable& fontTable,
                                                  int fontId) {
  if (fontId < 0 || static_cast<std::size_t>(fontId) >= fontTable.entries.size()) {
    return failure<FontSource>(Code::CorruptHeader,
                               "font id " + std::to_string(fontId) + " is outside the gSoundFontTable's " +
                                   std::to_string(fontTable.entries.size()) + " row(s)");
  }
  const N64DescriptorEntry& entry = fontTable.entries[static_cast<std::size_t>(fontId)];
  const FontBlob blob = resolveFontBlob(set, entry, fontId);
  if (!blob.error.empty()) {
    return failure<FontSource>(Code::CorruptHeader,
                               "font " + std::to_string(fontId) + ": " + blob.error);
  }
  FontSource source;
  source.descriptor = describeDescriptorSoundfont(entry, fontId);
  source.bytes = blob.bytes;
  auto parsed = parseSoundfont(blob.bytes, source.descriptor);
  if (!parsed.ok()) {
    return failure<FontSource>(parsed.error.code,
                               "font " + std::to_string(fontId) + " did not parse: " + parsed.error.detail);
  }
  source.font = std::move(*parsed);
  return Result<FontSource>{std::move(source), {}};
}

// The descriptor record array in the parser's own `AudioTable` shape (n64_soundfont.h). The container payload
// stores the same 16-byte records the game's AudioTable does, so the conversion is field-for-field.
[[nodiscard]] AudioTable audioTableOf(const N64DescriptorTable& table) {
  AudioTable out;
  out.numEntries = static_cast<std::int32_t>(table.entries.size());
  out.entries.reserve(table.entries.size());
  for (const N64DescriptorEntry& entry : table.entries) {
    AudioTableEntry converted;
    converted.romAddr = entry.romAddr;
    converted.size = entry.size;
    converted.medium = entry.medium;
    converted.cachePolicy = entry.cachePolicy;
    converted.shortData1 = entry.shortData1;
    converted.shortData2 = entry.shortData2;
    converted.shortData3 = entry.shortData3;
    out.entries.push_back(converted);
  }
  return out;
}

// A one-font `SoundfontSet` for the bank builder: the descriptor tables plus the whole Audiotable segment plus
// the row's parsed font. `buildZelda64Bank` needs `fontSlotMaps` to be sized even for an SFX use (it indexes
// the used font's slot map before the use-kind switch), so empty maps are pre-sized; an SFX use resolves
// through the SFX list, not the slot maps (docs/166 §7.2).
[[nodiscard]] Result<SoundfontSet> assembleZeldaBankSet(const N64SetImage& set,
                                                        const ZeldaDescriptorSource& source,
                                                        const FontSource& font, int fontId) {
  if (source.sampleBankTable == nullptr) {
    return failure<SoundfontSet>(
        Code::CorruptHeader,
        "the set's AudioTables carry no SampleBankTable descriptor, so the sample payload cannot be resolved");
  }
  const std::size_t sampleBlobs = set.blobCount(N64BlobKind::SampleBank);
  if (sampleBlobs != 1) {
    return failure<SoundfontSet>(
        Code::UnsupportedValue,
        "the Zelda64 bank model reads ONE SampleBank blob (the whole Audiotable segment); this set carries " +
            std::to_string(sampleBlobs));
  }
  const std::span<const std::uint8_t> audiotable = set.blob(N64BlobKind::SampleBank, 0);
  if (audiotable.empty()) {
    return failure<SoundfontSet>(Code::CorruptHeader,
                                 "the set's SampleBank blob (the Audiotable segment) is empty");
  }
  SoundfontSet out;
  out.model = N64BankModel::OotSoundfont;
  out.audioTables.soundFontTable = audioTableOf(*source.soundfontTable);
  out.audioTables.sampleBankTable = audioTableOf(*source.sampleBankTable);
  out.audiotableBytes.assign(audiotable.begin(), audiotable.end());
  out.soundfonts.resize(source.soundfontTable->entries.size());
  out.fontSlotMaps.resize(source.soundfontTable->entries.size());
  for (std::size_t i = 0; i < out.fontSlotMaps.size(); ++i) {
    out.fontSlotMaps[i].fontId = static_cast<int>(i);
  }
  out.soundfonts[static_cast<std::size_t>(fontId)] = font.font;
  return Result<SoundfontSet>{std::move(out), {}};
}

// Attach a built bank exactly the way the full-set importer does (n64_import.cpp's fillBankRowsFromBuild): the
// SAME field set, so the shell cannot tell an SFX document from a song document (docs/167 §167.7 rule 2).
void attachBankBuild(const N64BankBuild& build, N64Import& out) {
  N64ImportStats& stats = out.stats;
  out.bank = build.bank;
  out.samples = build.samples;
  out.instrumentRows = build.rows;
  out.programArtIds.assign(out.bank.articulations.size(), -1);
  for (std::size_t i = 0; i < build.samples.size(); ++i) {
    const int program = build.samples[i].modelProgram;
    if (program < 0 || static_cast<std::size_t>(program) >= out.programArtIds.size()) continue;
    if (out.programArtIds[static_cast<std::size_t>(program)] < 0) {
      out.programArtIds[static_cast<std::size_t>(program)] = static_cast<int>(i);
    }
  }
  out.hasBank = true;
  stats.bankBuilt = true;
  stats.bankArticulations = static_cast<int>(out.bank.articulations.size());
  stats.bankUsesResolved = build.usesResolved;
  stats.bankUsesUnresolved = build.usesUnresolved;
  stats.bankSamples = build.samplesTranscoded;
  stats.bankSourceSampleBytes = static_cast<int>(build.sourceSampleBytes);
  stats.bankEncodedSampleBytes = static_cast<int>(build.encodedSampleBytes);
  stats.bankLoopedSamples = build.loopedSamples;
  stats.bankEnvelopeSaturated = build.envelopeSaturated;
  stats.bankFitsAram = build.fitsAram;
  stats.bankWorstSnrDb = build.worstSnrDb;
  stats.bankWorstLoopCents = build.worstLoopCents;
}

// THE 0xA1 PROGRAM-CHANGE BAKE FOR ONE SFX DOCUMENT (docs/167 §167.5.3, the same law the full-set import
// applies): a channel script may select more than one instrument (or a key-split instrument's several zones),
// and the model's default program is not the selection the source makes. The full-set importer bakes one
// `0xA1 ProgramChange` before every note whose resolved use maps to a different program; the SFX decode uses
// the SEQUENCE-ONLY mapper (which has no bank and bakes nothing), so it must do the bake itself.
//
// The bridge is the collector's site list: `N64ProgramUseList::sites` has one entry per note with a usable key,
// in walk order, and `N64BankBuild::modelProgram[useIndex]` is that use's 0xA1 operand. Tracks are created in
// (channel, layer) order with notes, exactly the order the sites are grouped in, so the mapping is exact; if
// the counts ever disagree the bake stops without touching the model (never a guessed program).
[[nodiscard]] int bakeSfxProgramChanges(const MmlSequence& mml, const N64ProgramUseList& uses,
                                        const N64BankBuild& build, N64Import& out) {
  if (uses.sites.empty() || build.modelProgram.size() != uses.uses.size()) return 0;
  struct LayerSites {
    int channel = -1;
    int layer = -1;
    std::vector<const N64ProgramUseSite*> sites;
  };
  std::vector<LayerSites> groups;
  for (const N64ProgramUseSite& site : uses.sites) {
    LayerSites* group = nullptr;
    for (LayerSites& candidate : groups) {
      if (candidate.channel == site.channel && candidate.layer == site.layer) {
        group = &candidate;
        break;
      }
    }
    if (group == nullptr) {
      groups.push_back(LayerSites{site.channel, site.layer, {}});
      group = &groups.back();
    }
    group->sites.push_back(&site);
  }
  const auto emittedNotes = [](const LayerSites& group) {
    int count = 0;
    for (const N64ProgramUseSite* site : group.sites) {
      if (site->key >= 0 && site->key <= 127) ++count;
    }
    return count;
  };
  std::size_t nextGroup = 0;
  int baked = 0;
  int unresolved = 0;
  for (codec::akao::Track& track : out.sequence.tracks) {
    while (nextGroup < groups.size() && emittedNotes(groups[nextGroup]) == 0) ++nextGroup;
    if (nextGroup >= groups.size()) break;
    const LayerSites& group = groups[nextGroup++];
    const int expected = emittedNotes(group);
    int actual = 0;
    for (const codec::akao::Event& event : track.events) {
      if (event.category == codec::akao::Category::Note) ++actual;
    }
    if (actual != expected) {
      // The mapper's track order and the collector's site order disagree: leave the document alone rather
      // than attach a program to the wrong note. The caller reports the bake count, so this stays visible.
      out.stats.note("program: the SFX program bake could not align the decoded tracks with the collected "
                     "note sites; no 0xA1 ProgramChange was attached");
      return baked;
    }
    int lastProgram = -1;
    int noteOrdinal = 0;
    int groupIndex = 0;
    for (std::size_t i = 0; i < track.events.size() && groupIndex < static_cast<int>(group.sites.size());) {
      codec::akao::Event& event = track.events[i];
      if (event.category != codec::akao::Category::Note) {
        ++i;
        continue;
      }
      while (groupIndex < static_cast<int>(group.sites.size()) &&
             !(group.sites[static_cast<std::size_t>(groupIndex)]->key >= 0 &&
               group.sites[static_cast<std::size_t>(groupIndex)]->key <= 127)) {
        ++groupIndex;  // suppressed notes consume their site but emit no model note
      }
      if (groupIndex >= static_cast<int>(group.sites.size())) break;
      const N64ProgramUseSite& site = *group.sites[static_cast<std::size_t>(groupIndex)];
      ++groupIndex;
      (void)noteOrdinal;
      int program = -1;
      if (site.useIndex >= 0 && static_cast<std::size_t>(site.useIndex) < build.modelProgram.size()) {
        program = build.modelProgram[static_cast<std::size_t>(site.useIndex)];
      }
      if (program < 0) {
        ++unresolved;
        ++i;
        continue;
      }
      if (program != lastProgram) {
        codec::akao::Event change;
        change.tick = event.tick;
        change.opcode = 0xA1;
        change.category = codec::akao::Category::Control;
        change.mnemonic = "ProgramChange";
        change.operandBytes = 1;
        change.raw[0] = static_cast<std::uint8_t>(program & 0xFF);
        change.operand = program;
        track.events.insert(track.events.begin() + static_cast<std::ptrdiff_t>(i), change);
        ++baked;
        lastProgram = program;
        ++i;  // step over the inserted event so the note stays current
      }
      ++i;
    }
  }
  if (baked > 0 || unresolved > 0) {
    out.stats.programChanges += baked;
    out.stats.unresolvedProgramNotes += unresolved;
    // Renumber the model's event offsets (they are indices within the track; the importer's own convention).
    for (codec::akao::Track& track : out.sequence.tracks) {
      for (std::size_t i = 0; i < track.events.size(); ++i) {
        track.events[i].offset = static_cast<std::uint32_t>(i);
      }
    }
  }
  (void)mml;
  return baked;
}

// Degrade an empty bank with the named reason: the result keeps the real document and `hasBank == false`, and
// the report carries exactly one `bank: EMPTY (...)` line saying why (never a silent empty bank).
void degradeBank(N64Import& out, const std::string& reason) {
  out.hasBank = false;
  out.bank = play::AkaoBank{};
  out.samples.clear();
  out.instrumentRows.clear();
  out.programArtIds.clear();
  out.bankLabel = "N64 sample bank (EMPTY: " + reason + ")";
  N64ImportStats& stats = out.stats;
  stats.bankBuildAttempted = true;
  stats.bankBuilt = false;
  stats.note("bank: EMPTY (" + reason + "); the document has structure but plays through no bank");
}

// The shared sequence-only mapper reports ITS OWN mode: a `bank: EMPTY (sequence-only; ...)` line and a
// `program: ... the N64 bank is not built in this increment ...` line. This decode then attaches (or
// deliberately leaves empty) the row's bank, so those two lines would state a stale mode and contradict the
// result. They are removed here; when a bank was attached the program line becomes the full-set import's own
// "bank is built" sentence (n64_import.cpp's BankBuilt text), and when it stays empty it becomes the
// BankDegraded sentence naming the bank lines below. Every other mapper line is untouched.
void repairSequenceOnlyReport(N64Import& out) {
  std::vector<std::string> repaired;
  repaired.reserve(out.stats.diagnostics.size());
  static const std::string kSequenceOnlyImport = "sequence-only import";
  static const std::string kDocumentImport = "sound-effect document import";
  for (std::string& line : out.stats.diagnostics) {
    if (line.rfind("bank: EMPTY (sequence-only", 0) == 0) continue;
    if (line.rfind("source:", 0) == 0 && line.find(kSequenceOnlyImport) != std::string::npos) {
      line.replace(line.find(kSequenceOnlyImport), kSequenceOnlyImport.size(), kDocumentImport);
    }
    if (line.rfind("program:", 0) == 0 &&
        line.find("the N64 bank is not built in this increment") != std::string::npos) {
      line = "program: " + std::to_string(out.stats.programSites) +
             " channel(s) select an instrument/soundfont; ";
      if (out.hasBank) {
        line += "the row's bank is built and its program uses are resolved; " +
                std::to_string(out.stats.programChanges) + " 0xA1 ProgramChange event(s) baked from the resolved "
                "uses (docs/167 §167.5.3)";
        if (out.stats.unresolvedProgramNotes > 0) {
          line += "; " + std::to_string(out.stats.unresolvedProgramNotes) +
                  " note(s) had no resolved program and keep the previous one";
        }
      } else {
        line += "the row's bank path could not be built (see the bank lines below), so no 0xA1 ProgramChange is "
                "emitted in this import";
      }
    }
    repaired.push_back(std::move(line));
  }
  out.stats.diagnostics = std::move(repaired);
}

// ---- shape (a): the neutral one-shot -------------------------------------------------------------------------

// The one-note neutral document of a font SFX row: one channel (its program is the ABI's SFX-list operand, its
// soundfont is the row's font id), one layer, one note at the bank builder's unity key. The `SoundEffect`
// record states no timing and no velocity; the caller supplies the gate (sample-derived when the row's sample
// length was resolved, otherwise the stated fallback) and the report says which.
[[nodiscard]] MmlSequence makeFontSfxOneShot(const MmlAbi& abi, int fontId, const N64SfxDecodeOptions& options,
                                             int gateTicks) {
  MmlSequence mml;
  mml.abi = abi.id;
  mml.channels.resize(static_cast<std::size_t>(abi.maxChannels));
  for (int i = 0; i < abi.maxChannels; ++i) {
    mml.channels[static_cast<std::size_t>(i)].index = i;
  }
  const int velocity = std::clamp(options.defaultVelocity, 0, 127);
  MmlTempo tempo;
  tempo.tick = 0;
  tempo.bpm = std::max(1, options.defaultTempoBpm);
  mml.tempo.push_back(tempo);

  MmlChannel& channel = mml.channels[0];
  channel.present = true;
  if (abi.sfxListOperand != 0xFF) channel.program = static_cast<int>(abi.sfxListOperand);
  channel.soundfont = fontId;

  MmlLayer layer;
  layer.index = 0;
  MmlCommand note;
  note.opcode = 0;   // no source byte: this note IS the synthesized one-shot (stated in the report)
  note.argCount = 0;
  note.kind = MmlCommandKind::Note;
  note.tick = 0;
  note.section = kMmlSectionLayer;
  note.key = 39;     // the source engine's natural-pitch key: the sample plays at its recorded rate
                     // (docs/165 §7.1 pitch unit 39; the bank builder folds against it for BOTH ABIs).
                     // This was 60 (the old split's convention), which with the corrected OoT/SM64
                     // referenceKey 39 made every font SFX 21 semitones HIGH - the user's "Zelda 64
                     // sound effect voices are high pitched again".
  note.gateTicks = gateTicks;
  note.velocity = velocity;
  layer.commands.push_back(note);
  layer.endTick = gateTicks;
  channel.layers.push_back(std::move(layer));
  channel.endTick = gateTicks;
  mml.endTick = gateTicks;
  return mml;
}

// THE ROW'S AUDIBLE RATE at the engine's natural-pitch key 39: the built articulation's `storedRateHz`, which
// the Zelda64 builder sets to the encoded rate x the TunedSample tuning (n64_bank.cpp; docs/167 §167.5.4).
// After docs/178's tuning dedupe `N64TranscodedSample::sourceRateHz` is the constant 32000 Hz STORAGE base,
// so dividing the frame count by it shortens every tuned row by its tuning - the 2026-11-12 "voice playback
// length is being truncated again" report (FONT_SFX_1_023, tuning 0.39685: 5.48 s sample read as 2.17 s).
// 0 = no articulation carries the row (the caller keeps the stated fallback).
[[nodiscard]] double fontSfxPlaybackRateHz(const N64BankBuild& built, const N64TranscodedSample* sample) {
  if (sample == nullptr || sample->modelProgram < 0) return 0.0;
  const std::size_t index = static_cast<std::size_t>(sample->modelProgram);
  if (index >= built.bank.articulations.size()) return 0.0;
  const std::uint32_t storedRateHz = built.bank.articulations[index].storedRateHz;
  return storedRateHz > 0u ? static_cast<double>(storedRateHz) : 0.0;
}

// The `sfx:` rows every decode appends: what the row is, where it came from and what the document is. The
// FULL-LENGTH fix (user report 2026-11-10): when the row's sample length resolves, the gate is that length
// (plus the margin), never the old 48-tick default that cut 108 of retail OoT's 177 font effects short.
void appendFontSfxReport(const N64SfxRow& row, const TunedSample& tuned, const MmlAbi& abi,
                         const N64SfxDecodeOptions& options, int gateTicks, bool gateFromSample,
                         const N64TranscodedSample* sample, double playbackRateHz, N64Import& out) {
  out.stats.note("sfx: " + row.id + ": font " + std::to_string(row.fontId) + " SFX-list " +
                 std::to_string(row.sfxListIndex) + " -> sample " + std::to_string(tuned.sample) +
                 ", tuning " + std::to_string(tuned.tuning) +
                 " (one TunedSample; docs/166 §7.2, the " + std::string(abi.name) + " ABI)");
  std::string gateText = "sfx: one-shot document: 1 channel, 1 layer, 1 note at the source natural-pitch key 39, gate " +
                         std::to_string(gateTicks) + " tick(s)";
  if (gateFromSample && sample != nullptr && playbackRateHz > 0.0) {
    gateText += " derived from the row sample's own length (" + std::to_string(sample->pcmSamples) +
                " PCM frames at the row's " + std::to_string(playbackRateHz) +
                " Hz key-39 playback rate (encoded storage base " + std::to_string(sample->sourceRateHz) +
                " Hz) = " + std::to_string(static_cast<double>(sample->pcmSamples) / playbackRateHz) +
                " s, + " + std::to_string(std::max(0, options.gateMarginTicks)) + " tick margin)";
  } else if (sample != nullptr && sample->looped) {
    gateText += " (the row's sample is looped, so it has no finite end; the stated fallback is used)";
  } else {
    gateText += " (fallback: the row's sample length could not be resolved; the SoundEffect record states no "
                "timing, so this is the stated N64SfxDecodeOptions default, not a source fact)";
  }
  gateText += ", velocity " + std::to_string(std::clamp(options.defaultVelocity, 0, 127)) + ", tempo " +
              std::to_string(std::max(1, options.defaultTempoBpm)) + " BPM";
  out.stats.note(gateText);
}

// ---- shape (b): the soundref channel script ----------------------------------------------------------------

// The opcode bytes a shape-(b) decode needs, looked up in the ABI's own sequence table (the one place opcode
// numbers live is mml_abi.cpp, docs/167 §167.2.2): the LoadChannel family's base byte + inline-channel mask
// and the End byte. A table without them cannot be walked and is refused by name.
struct SoundrefWrapperOpcodes {
  int loadChannel = -1;
  int end = -1;
  int jump = -1;  // channel-context `chan_jump <u16 addr>` (docs/165 §6.2: 0xFB on SM64)
  std::uint8_t channelMask = 0;
};

[[nodiscard]] Result<SoundrefWrapperOpcodes> soundrefWrapperOpcodes(const MmlAbi& abi) {
  SoundrefWrapperOpcodes out;
  for (int byte = 0; byte < 256; ++byte) {
    const MmlOpRule& rule = abi.sequenceRules[static_cast<std::size_t>(byte)];
    if ((rule.sections & kMmlSectionSequence) == 0) continue;
    if (out.loadChannel < 0 && rule.kind == MmlCommandKind::LoadChannel && rule.argBytes == 2 &&
        rule.inlineMask != 0) {
      out.loadChannel = byte;
      out.channelMask = rule.inlineMask;
      continue;
    }
    if (out.end < 0 && rule.kind == MmlCommandKind::End && rule.argBytes == 0) out.end = byte;
    if (out.jump < 0 && rule.kind == MmlCommandKind::Jump && rule.argBytes == 2) out.jump = byte;
  }
  if (out.loadChannel < 0 || out.end < 0) {
    return failure<SoundrefWrapperOpcodes>(
        Code::UnsupportedValue,
        "the " + std::string(abi.name) +
            " ABI table has no sequence-context channel start / end row, so a soundref channel script cannot "
            "be walked");
  }
  return Result<SoundrefWrapperOpcodes>{out, {}};
}

// DECODE A ROW SCRIPT IN THE CHANNEL'S REAL CONTEXT. A soundref entry is a CHANNEL-SCRIPT offset that the
// channel's MAIN LOOP reaches with `chan_dyncall`; the channel reached it from its PROLOGUE (the script that
// executes `chan_largenoteson`, `chan_setpanmix`, `chan_setnotepriority`, `chan_setdyntable` and then jumps to
// the poll loop — docs/165 §12). The walker's channel state starts in SHORT-note mode (`mml_seq.cpp:114`:
// "both engines start a channel in short-note mode"), so starting at the row script directly misreads every
// layer note command of a large-note channel: the operand bytes become extra notes / wrong keys / wrong
// durations. Measured on SOUND_ACTION_TERRAIN_JUMP: the direct decode produced 4 notes (keys 41,12,46,24)
// where the reference decoder produces 2 (layer_note1 41, 0x0c, 117; layer_note1 46, 0x18, 117).
//
// The fix RUNS the prologue first without touching any real script byte except the wrapper and the prologue's
// own control-transfer operand:
//   1. find the channel's prologue offset from the sequence header's `startchannel` commands;
//   2. wrap `startchannel <channel>, <prologue>` into bytes 0..3 and decode; the prologue ends in a `chan_jump`
//      (most channels) or falls into its poll loop (channel 7) — patch either that jump's operand or the first
//      poll-loop instruction with a jump to the row script;
//   3. decode the patched stream; the row's layer notes are now decoded in the prologue's note mode and state.
// If any step cannot be established the caller falls back to the old direct wrapper WITH a named diagnostic
// (never a silent guess). The strip step below removes the prologue's own commands from the document, so the
// SFX document's report/cue stream is the row script's, not the channel init's.
struct ChannelContextDecode {
  bool ok = false;
  std::string reason;
  MmlSequence decoded;
};

// WHICH CHANNEL STATE A HANDLER ESTABLISHES FOR THE ROW IT DISPATCHES. The handler is not the effect: its
// flow, table plumbing and engine I/O describe how the game routes a request. Its STATE commands are the
// context the row plays in, and two of them are audible: `panweight` (how the channel's pan and the layer's
// `notepan` blend - docs/166 §4.7) and `effects` (the stereo/headset pan law). The rest keep the row's
// instrument/level/reverb honest. Everything else the handler executes before the row is dropped from the
// document and named in the report's one prologue line, so the report still describes the effect.
[[nodiscard]] bool isInheritedZeldaChannelState(MmlCommandKind kind) noexcept {
  switch (kind) {
    case MmlCommandKind::Pan:
    case MmlCommandKind::PanWeight:
    case MmlCommandKind::Volume:
    case MmlCommandKind::ChangeVolume:
    case MmlCommandKind::VolumeScale:
    case MmlCommandKind::Gain:
    case MmlCommandKind::Reverb:
    case MmlCommandKind::ReverbIndex:
    case MmlCommandKind::Sustain:
    case MmlCommandKind::EnvelopeSelect:
    case MmlCommandKind::ReleaseRate:
    case MmlCommandKind::Instrument:
    case MmlCommandKind::Soundfont:
    case MmlCommandKind::FontInstrument:
    case MmlCommandKind::Stereo:
    case MmlCommandKind::Priority:
    case MmlCommandKind::NotePriority:
    case MmlCommandKind::Transpose:
    case MmlCommandKind::Rtranspose:
      return true;
    default:
      return false;
  }
}

// DECODE A ZELDA ENGINE ROW AT THE POINT THE HANDLER DISPATCHES IT. A Zelda SFX id is not dispatched by the
// row script: the bank's HANDLER owns the channel, loops until the game posts a request in the sequence IO
// ports, runs its per-request setup, and only then `dyncall`s the row. The setup is where `panweight` is
// stated - and the two games place it differently: OoT's system handler states `panweight 0` BEFORE its wait
// loop (0x56FE), MM's states it AFTER the loop (A4A9). Redirecting the wait loop's first instruction at the
// row (what this decoder used to do for every Zelda row) therefore skipped MM's statement entirely and left
// the channel at the importer's default weight, where the channel's centre pan overrides every layer
// `notepan` - measured on MM's NA_SE_SY_WIN_SCROLL_RIGHT (layer `notepan 104`) and OoT's system bank.
//
// The walk is the engine's own once a request has arrived, with the wait loop short-circuited:
//   1. decode the handler; the wait loop's back edge is the only backward jump the walk reaches;
//   2. point that jump past the loop and decode again, so the post-loop setup executes and the handler's
//      one-byte `dyncall` appears in the command list;
//   3. overwrite the `dyncall` byte with a channel `jump` to the row (the two bytes it overwrites are the
//      handler's post-dispatch loop, unreachable once the jump is taken, so no real script byte changes);
//   4. decode once more and keep the row's commands plus the handler's inherited state commands.
struct ZeldaDispatchDecode {
  bool ok = false;
  std::string reason;
  MmlSequence decoded;
};

[[nodiscard]] ZeldaDispatchDecode decodeZeldaRowAtDispatch(const std::vector<std::uint8_t>& sequence,
                                                           std::uint32_t prologue, int channel,
                                                           std::uint32_t scriptOffset, const MmlAbi& abi,
                                                           const SoundrefWrapperOpcodes& opcodes,
                                                           MmlDecodeStats* stats) {
  ZeldaDispatchDecode out;
  const auto wrapPrologue = [&](std::vector<std::uint8_t>& patched) {
    patched[0] = static_cast<std::uint8_t>(opcodes.loadChannel | (channel & opcodes.channelMask));
    patched[1] = static_cast<std::uint8_t>((prologue >> 8) & 0xFFu);
    patched[2] = static_cast<std::uint8_t>(prologue & 0xFFu);
    patched[3] = static_cast<std::uint8_t>(opcodes.end);
  };
  const auto channelCommands = [&](MmlSequence& decoded) -> std::vector<MmlCommand>* {
    for (MmlChannel& candidate : decoded.channels) {
      if (candidate.index == channel && candidate.present) return &candidate.commands;
    }
    return nullptr;
  };
  const auto decode = [&](std::vector<std::uint8_t> bytes, MmlDecodeStats* decodeStats,
                          MmlSequence* decoded) {
    auto walked = decodeMmlSequence(bytes, abi.id,
                                    MmlDecodeOptions{static_cast<std::uint32_t>(bytes.size())}, decodeStats);
    if (!walked.ok()) {
      out.reason = std::string(base::codeName(walked.error.code)) + ": " + walked.error.detail;
      return false;
    }
    *decoded = std::move(*walked);
    return true;
  };
  const auto findDispatch = [&](const std::vector<MmlCommand>& commands) -> std::uint32_t {
    std::uint32_t offset = 0;
    for (const MmlCommand& command : commands) {
      if (command.kind == MmlCommandKind::DynamicCall) {
        offset = command.offset;
        break;
      }
    }
    return offset;
  };

  // Pass 1: the handler as written. The walk stops at the wait loop's back edge, or reaches the dispatch
  // directly when the handler has no wait loop.
  std::vector<std::uint8_t> stream(sequence.begin(), sequence.end());
  wrapPrologue(stream);
  MmlSequence first;
  MmlDecodeStats firstStats;
  if (!decode(stream, &firstStats, &first)) return out;
  std::vector<MmlCommand>* firstCommands = channelCommands(first);
  if (firstCommands == nullptr) {
    out.reason = "the handler started no channel script for channel " + std::to_string(channel);
    return out;
  }
  std::uint32_t dispatchOffset = findDispatch(*firstCommands);
  if (dispatchOffset == 0) {
    // The wait loop: a backward jump the walk emitted before stopping. Both encodings occur (absolute
    // `chan_jump <u16>` in every Zelda handler measured; the relative form is accepted for completeness).
    std::uint32_t backJump = 0;
    bool backJumpIsRelative = false;
    for (const MmlCommand& command : *firstCommands) {
      if (command.kind != MmlCommandKind::Jump && command.kind != MmlCommandKind::JumpRelative) continue;
      if (command.target > command.offset) continue;  // forward jumps are followed by the walk, not the loop
      const std::uint8_t argBytes = abi.channelRules[command.opcode].argBytes;
      if (command.kind == MmlCommandKind::Jump && argBytes != 2) continue;
      if (command.kind == MmlCommandKind::JumpRelative && argBytes != 1) continue;
      backJump = command.offset;
      backJumpIsRelative = command.kind == MmlCommandKind::JumpRelative;
    }
    if (backJump == 0 || backJump + (backJumpIsRelative ? 2u : 3u) > sequence.size()) {
      out.reason = "the channel handler has no wait-loop back edge to step past";
      return out;
    }
    const std::uint32_t past = backJump + (backJumpIsRelative ? 2u : 3u);
    if (backJumpIsRelative) {
      stream[backJump + 1] = 0;  // relative 0 = the next instruction
    } else {
      stream[backJump + 1] = static_cast<std::uint8_t>((past >> 8) & 0xFFu);
      stream[backJump + 2] = static_cast<std::uint8_t>(past & 0xFFu);
    }
    MmlSequence setup;
    MmlDecodeStats setupStats;
    if (!decode(stream, &setupStats, &setup)) return out;
    std::vector<MmlCommand>* setupCommands = channelCommands(setup);
    if (setupCommands == nullptr) {
      out.reason = "the handler's post-loop setup lost the channel script";
      return out;
    }
    dispatchOffset = findDispatch(*setupCommands);
    if (dispatchOffset == 0) {
      out.reason = "the channel handler has no dyncall dispatch";
      return out;
    }
  }
  if (static_cast<std::size_t>(dispatchOffset) + 3 > sequence.size()) {
    out.reason = "the handler's dyncall sits too close to the end of the sequence to redirect";
    return out;
  }
  if (opcodes.jump < 0) {
    out.reason = "the ABI has no channel jump opcode to redirect the dispatch with";
    return out;
  }
  stream[dispatchOffset] = static_cast<std::uint8_t>(opcodes.jump);
  stream[dispatchOffset + 1] = static_cast<std::uint8_t>((scriptOffset >> 8) & 0xFFu);
  stream[dispatchOffset + 2] = static_cast<std::uint8_t>(scriptOffset & 0xFFu);
  MmlSequence finalDecoded;
  MmlDecodeStats finalStats;
  if (!decode(std::move(stream), &finalStats, &finalDecoded)) return out;
  std::vector<MmlCommand>* commands = channelCommands(finalDecoded);
  if (commands == nullptr) {
    out.reason = "the redirected handler lost the channel script";
    return out;
  }
  // The row's own commands, plus the handler's inherited state. Everything the handler executed before the
  // row that is NOT state (the wait loop, the table load, the IO reads) describes the handler, not the
  // effect, and is named in the caller's one prologue line instead.
  commands->erase(std::remove_if(commands->begin(), commands->end(),
                                 [&](const MmlCommand& command) {
                                   return command.offset < scriptOffset &&
                                          !isInheritedZeldaChannelState(command.kind);
                                 }),
                  commands->end());
  if (stats != nullptr) *stats = finalStats;
  out.decoded = std::move(finalDecoded);
  out.ok = true;
  out.reason.clear();
  return out;
}

[[nodiscard]] ChannelContextDecode decodeRowInChannelContext(const std::vector<std::uint8_t>& sequence,
                                                             std::uint32_t scriptOffset, int channel,
                                                             const MmlAbi& abi,
                                                             MmlDecodeStats* stats) {
  ChannelContextDecode out;
  const auto opcodes = soundrefWrapperOpcodes(abi);
  if (!opcodes.ok()) {
    out.reason = opcodes.error.detail;
    return out;
  }
  if (opcodes->jump < 0) {
    out.reason = "the " + std::string(abi.name) +
                 " ABI table has no channel-context jump row, so the channel prologue cannot be redirected";
    return out;
  }
  // The channel prologue offsets are the sequence header's own startchannel targets; a full decode of the
  // real sequence 0 is the same walk the corpus census uses, and the header commands are the first ones.
  MmlDecodeOptions headerOptions;
  headerOptions.length = static_cast<std::uint32_t>(sequence.size());
  MmlDecodeStats headerStats;
  auto header = decodeMmlSequence(sequence, abi.id, headerOptions, &headerStats);
  if (!header.ok()) {
    out.reason = "the sequence header could not be decoded (" + std::string(base::codeName(header.error.code)) +
                 ": " + header.error.detail + ")";
    return out;
  }
  std::uint32_t prologue = 0;
  for (const MmlCommand& command : header->commands) {
    if (command.section != kMmlSectionSequence) continue;
    if (command.kind != MmlCommandKind::LoadChannel) continue;
    if ((command.opcode & 0x0F) != (channel & 0x0F)) continue;
    prologue = command.target;
  }
  if (prologue < 4 || static_cast<std::size_t>(prologue) >= sequence.size()) {
    out.reason = "sequence 0 has no startchannel target for channel " + std::to_string(channel);
    return out;
  }
  // ZELDA: run the HANDLER to its dispatch. The row is what the handler calls; the handler is what states
  // the channel's `panweight` (and `effects`), and without those every layer `notepan` is overridden by the
  // channel's centre pan. See `decodeZeldaRowAtDispatch`.
  if (abi.id == MmlAbiId::Oot || abi.id == MmlAbiId::Mm) {
    ZeldaDispatchDecode dispatch =
        decodeZeldaRowAtDispatch(sequence, prologue, channel, scriptOffset, abi, *opcodes, stats);
    if (dispatch.ok) {
      dispatch.decoded.diagnostics.push_back(
          "the row decoded at its handler's dispatch: the bank handler ran (one pass through its wait loop) "
          "before the row script, so the row plays in the channel state the engine establishes - panweight, "
          "effects/stereo bits, font, reverb index");
      out.decoded = std::move(dispatch.decoded);
      out.ok = true;
      return out;
    }
    out.reason = "the handler-dispatch decode was unavailable (" + dispatch.reason + ")";
  }
  const auto wrapPrologue = [&](std::vector<std::uint8_t>& patched) {
    patched[0] = static_cast<std::uint8_t>(opcodes->loadChannel | (channel & opcodes->channelMask));
    patched[1] = static_cast<std::uint8_t>((prologue >> 8) & 0xFFu);
    patched[2] = static_cast<std::uint8_t>(prologue & 0xFFu);
    patched[3] = static_cast<std::uint8_t>(opcodes->end);
  };
  // Step 1: decode the prologue (running into its poll loop is expected) to find where to redirect it.
  std::vector<std::uint8_t> probe(sequence.begin(), sequence.end());
  wrapPrologue(probe);
  MmlDecodeStats probeStats;
  auto probeDecoded = decodeMmlSequence(probe, abi.id, MmlDecodeOptions{static_cast<std::uint32_t>(probe.size())},
                                        &probeStats);
  if (!probeDecoded.ok()) {
    out.reason = "the channel prologue could not be decoded (" +
                 std::string(base::codeName(probeDecoded.error.code)) + ": " + probeDecoded.error.detail + ")";
    return out;
  }
  std::uint32_t patchAt = 0;
  bool patchJumpOperand = false;
  bool sawDelayOrBranch = false;
  for (const MmlChannel& candidate : probeDecoded->channels) {
    if (candidate.index != channel) continue;
    for (const MmlCommand& command : candidate.commands) {
      if (patchAt != 0) break;
      if (command.kind == MmlCommandKind::Jump && command.tick == 0) {
        // The prologue's own terminating jump (channels 0..6 on SM64): keep the opcode, patch its operand.
        patchAt = command.offset;
        patchJumpOperand = true;
      } else if (!sawDelayOrBranch &&
                 (command.kind == MmlCommandKind::DelayOne || command.kind == MmlCommandKind::Delay ||
                  command.kind == MmlCommandKind::BranchIf || command.kind == MmlCommandKind::BranchIfRelative)) {
        // A channel prologue that FALLS THROUGH into its poll loop (SM64 channel 7): redirect the first
        // poll-loop instruction. Its full jump form is 3 bytes; a shorter first instruction is overwritten in
        // the same 3 bytes and the leftover bytes are unreachable.
        sawDelayOrBranch = true;
        patchAt = command.offset;
        patchJumpOperand = false;
      }
    }
  }
  if (patchAt < 4 || static_cast<std::size_t>(patchAt) + 3 > sequence.size()) {
    out.reason = "the channel prologue has no control transfer that can be redirected to the row script";
    return out;
  }
  // Step 2: the patched stream: wrapper -> prologue -> row script.
  std::vector<std::uint8_t> patched(sequence.begin(), sequence.end());
  wrapPrologue(patched);
  const std::uint32_t hi = (scriptOffset >> 8) & 0xFFu;
  const std::uint32_t lo = scriptOffset & 0xFFu;
  if (patchJumpOperand) {
    patched[patchAt + 1] = static_cast<std::uint8_t>(hi);
    patched[patchAt + 2] = static_cast<std::uint8_t>(lo);
  } else {
    patched[patchAt] = static_cast<std::uint8_t>(opcodes->jump);
    patched[patchAt + 1] = static_cast<std::uint8_t>(hi);
    patched[patchAt + 2] = static_cast<std::uint8_t>(lo);
  }
  auto decoded = decodeMmlSequence(patched, abi.id,
                                   MmlDecodeOptions{static_cast<std::uint32_t>(patched.size())}, stats);
  if (!decoded.ok()) {
    out.reason = "the row script in its channel context could not be decoded (" +
                 std::string(base::codeName(decoded.error.code)) + ": " + decoded.error.detail + ")";
    return out;
  }
  // Strip the prologue's own commands (and any commands executed before the row entry point): the document's
  // report must describe the ROW's script, and the mapper must not see the channel init twice.
  for (MmlChannel& candidate : decoded->channels) {
    if (candidate.index != channel || !candidate.present) continue;
    for (std::size_t i = 0; i < candidate.commands.size(); ++i) {
      if (candidate.commands[i].offset != scriptOffset) continue;
      candidate.commands.erase(candidate.commands.begin(),
                               candidate.commands.begin() + static_cast<std::ptrdiff_t>(i));
      break;
    }
    break;
  }
  std::string contextLine =
      "the row decoded in its channel prologue context: the channel init (chan_largenoteson and the channel's "
      "note mode) ran before the row script, as the engine runs it (docs/165 §12)";
  if (!out.reason.empty()) {
    contextLine += "; the handler-dispatch decode that would have carried the handler's panweight/effects "
                   "state was unavailable: " + out.reason;
  }
  decoded->diagnostics.push_back(std::move(contextLine));
  out.decoded = std::move(*decoded);
  out.ok = true;
  return out;
}

// Patch ONE sequence blob's own sequence-script bytes into a 4-byte wrapper
// Patch ONE sequence blob's own sequence-script bytes into a 4-byte wrapper — `startchannel <channel>,
// <script offset>; end` — leaving every byte of the real channel/layer scripts (and every absolute offset
// inside them) untouched. The real games' channel scripts never reference the first four bytes of their SFX
// program (those are the sequence script's header commands, docs/165 §12), so the patched stream is the set's
// own code with a synthetic entry point, not a re-encoding.
[[nodiscard]] Result<MmlSequence> decodeChannelScriptAtOffset(const N64SetImage& set, int sequenceBlobIndex,
                                                             std::uint32_t scriptOffset, int channel,
                                                             const MmlAbi& abi, MmlDecodeStats* stats) {
  const std::size_t sequenceBlobs = set.blobCount(N64BlobKind::Sequence);
  if (sequenceBlobs == 0) {
    return failure<MmlSequence>(Code::CorruptHeader, "the set carries no Sequence blob to read a script from");
  }
  if (sequenceBlobIndex < 0 || static_cast<std::size_t>(sequenceBlobIndex) >= sequenceBlobs) {
    return failure<MmlSequence>(
        Code::CorruptHeader, "the script's Sequence blob index " + std::to_string(sequenceBlobIndex) +
                                 " is outside the set's " + std::to_string(sequenceBlobs) + " Sequence blob(s)");
  }
  const std::span<const std::uint8_t> sequence = set.blob(N64BlobKind::Sequence, sequenceBlobIndex);
  if (sequence.empty()) {
    return failure<MmlSequence>(Code::TooSmall, "the set's sequence blob is empty");
  }
  const auto opcodes = soundrefWrapperOpcodes(abi);
  if (!opcodes.ok()) {
    return failure<MmlSequence>(opcodes.error.code, opcodes.error.detail);
  }
  constexpr std::size_t kWrapperBytes = 4;  // startchannel(3) + end(1)
  if (scriptOffset < kWrapperBytes) {
    return failure<MmlSequence>(
        Code::CorruptHeader,
        "the row's script offset " + hexValue(scriptOffset, 4) +
            " overlaps the synthetic sequence-start wrapper (bytes 0..3 of the sequence blob), so it cannot be "
            "used as a channel-script entry point");
  }
  if (static_cast<std::size_t>(scriptOffset) >= sequence.size()) {
    return failure<MmlSequence>(Code::CorruptHeader,
                                "the row's script offset " + hexValue(scriptOffset, 4) + " is past the " +
                                    std::to_string(sequence.size()) + "-byte sequence blob");
  }
  if (channel < 0 || (channel & static_cast<int>(~opcodes->channelMask)) != 0) {
    return failure<MmlSequence>(Code::CorruptHeader,
                                "channel " + std::to_string(channel) +
                                    " does not fit the ABI's inline channel mask");
  }
  // DECODE IN THE CHANNEL'S CONTEXT when the sequence's own header makes that possible (docs/165 §12: the row
  // script is a CHANNEL-SCRIPT offset reached from the prologue's poll loop, not a script the channel starts
  // at). The direct wrapper is kept as a named fallback so a synthetic/degenerate set still decodes.
  if (abi.id == MmlAbiId::Sm64 || abi.id == MmlAbiId::Oot || abi.id == MmlAbiId::Mm) {
    const std::vector<std::uint8_t> sequenceBytes(sequence.begin(), sequence.end());
    ChannelContextDecode context = decodeRowInChannelContext(sequenceBytes, scriptOffset, channel, abi, stats);
    if (context.ok) return Result<MmlSequence>{std::move(context.decoded), {}};
    // Fallback (the old behaviour) + one named diagnostic: never a silent guess.
    std::vector<std::uint8_t> patched(sequence.begin(), sequence.end());
    patched[0] = static_cast<std::uint8_t>(opcodes->loadChannel | (channel & opcodes->channelMask));
    patched[1] = static_cast<std::uint8_t>((scriptOffset >> 8) & 0xFFu);
    patched[2] = static_cast<std::uint8_t>(scriptOffset & 0xFFu);
    patched[3] = static_cast<std::uint8_t>(opcodes->end);
    MmlDecodeOptions decodeOptions;
    decodeOptions.length = static_cast<std::uint32_t>(patched.size());
    auto decoded = decodeMmlSequence(patched, abi.id, decodeOptions, stats);
    if (!decoded.ok()) {
      return failure<MmlSequence>(decoded.error.code,
                                  "the channel script at sequence offset " + hexValue(scriptOffset, 4) +
                                      " did not decode: " + decoded.error.detail);
    }
    decoded->diagnostics.push_back(
        "the channel prologue context was unavailable (" + context.reason +
        "); the row script was decoded from its entry with the channel's initial state, so a large-note " +
        "script may have been read in short-note mode");
    return decoded;
  }
  std::vector<std::uint8_t> patched(sequence.begin(), sequence.end());
  patched[0] = static_cast<std::uint8_t>(opcodes->loadChannel | (channel & opcodes->channelMask));
  patched[1] = static_cast<std::uint8_t>((scriptOffset >> 8) & 0xFFu);
  patched[2] = static_cast<std::uint8_t>(scriptOffset & 0xFFu);
  patched[3] = static_cast<std::uint8_t>(opcodes->end);
  MmlDecodeOptions decodeOptions;
  decodeOptions.length = static_cast<std::uint32_t>(patched.size());
  auto decoded = decodeMmlSequence(patched, abi.id, decodeOptions, stats);
  if (!decoded.ok()) {
    return failure<MmlSequence>(decoded.error.code,
                                "the channel script at sequence offset " + hexValue(scriptOffset, 4) +
                                    " did not decode: " + decoded.error.detail);
  }
  return decoded;
}

// SM64 shape (b): a row of sequence 0's eight soundref blocks (channel scripts, owner channel per block).
[[nodiscard]] Result<MmlSequence> decodeSm64SoundrefChannelScript(const N64SetImage& set, const N64SfxRow& row,
                                                                  const MmlAbi& abi,
                                                                  const N64SfxDecodeOptions& options,
                                                                  MmlDecodeStats* stats) {
  if (row.blobIndex != options.sm64SoundPlayerBlobIndex) {
    return failure<MmlSequence>(
        Code::UnsupportedValue,
        "the row was enumerated from Sequence blob " + std::to_string(row.blobIndex) +
            " but the decode options name sequence blob " +
            std::to_string(options.sm64SoundPlayerBlobIndex) + "; refusing to read the offset out of another blob");
  }
  if (row.soundrefBlock < 0 ||
      static_cast<std::size_t>(row.soundrefBlock) >=
          sizeof(kSoundrefBlockChannels) / sizeof(kSoundrefBlockChannels[0])) {
    return failure<MmlSequence>(Code::CorruptHeader,
                                "the row's soundref block " + std::to_string(row.soundrefBlock) +
                                    " is outside 0..7 (docs/165 §12)");
  }
  const int channel = kSoundrefBlockChannels[static_cast<std::size_t>(row.soundrefBlock)];
  return decodeChannelScriptAtOffset(set, options.sm64SoundPlayerBlobIndex, row.scriptOffset, channel, abi,
                                     stats);
}

// Replicate n64_import.cpp's gBankSetsData read (docs/165 §2.4/§10.7): a u16 big-endian offset per sequence id
// from the aux start, then {u8 count; u8 bankIds[count]} with the ids in REVERSE JSON order.
[[nodiscard]] Result<std::vector<int>> sm64BankSetForDecode(std::span<const std::uint8_t> aux, int sequenceIndex,
                                                            int sequenceCount, int bankCount) {
  if (sequenceCount <= 0) {
    return failure<std::vector<int>>(Code::CorruptHeader,
                                     "no sequence count is available to read the gBankSetsData offsets with");
  }
  if (aux.size() < 2u * static_cast<std::size_t>(sequenceCount)) {
    return failure<std::vector<int>>(Code::CorruptHeader,
                                     "the gBankSetsData aux is " + std::to_string(aux.size()) +
                                         " byte(s), shorter than the " +
                                         std::to_string(2 * sequenceCount) + "-byte offset table");
  }
  const std::size_t at = 2u * static_cast<std::size_t>(sequenceIndex);
  const std::uint32_t offset =
      (static_cast<std::uint32_t>(aux[at]) << 8) | static_cast<std::uint32_t>(aux[at + 1]);
  if (static_cast<std::uint64_t>(offset) + 1u > aux.size()) {
    return failure<std::vector<int>>(Code::CorruptHeader,
                                     "the bank-set record offset " + std::to_string(offset) +
                                         " is past the gBankSetsData aux");
  }
  const std::uint32_t count = aux[offset];
  if (count == 0 || count > 128u || static_cast<std::uint64_t>(offset) + 1u + count > aux.size()) {
    return failure<std::vector<int>>(Code::CorruptHeader,
                                     "the bank-set record for sequence " + std::to_string(sequenceIndex) +
                                         " has " + std::to_string(count) + " bank id(s)");
  }
  if (bankCount <= 0) {
    return failure<std::vector<int>>(Code::CorruptHeader,
                                     "the parsed SM64 bank set has no banks to resolve the bank set against");
  }
  std::vector<int> stored;
  stored.reserve(count);
  for (std::uint32_t k = 0; k < count; ++k) {
    const int id = aux[offset + 1u + k];
    if (id >= bankCount) {
      return failure<std::vector<int>>(
          Code::CorruptHeader, "bank id " + std::to_string(id) + " in sequence " +
                                   std::to_string(sequenceIndex) + "'s bank set is not below the " +
                                   std::to_string(bankCount) + " parsed banks");
    }
    stored.push_back(id);
  }
  return Result<std::vector<int>>{std::vector<int>(stored.rbegin(), stored.rend()), {}};
}

// The SM64 bank path for one EngineScript row: parse the set's .ctl/.tbl, resolve the row's channel bank set
// from the AudioTables payload's gBankSetsData aux, collect the program uses of the DECODED document (the
// shared collector, n64_bank.h) and transcode exactly them. Returns an EMPTY reason string on success; on
// failure the caller degrades the result with that named reason (never a silent empty bank).
[[nodiscard]] std::string buildSm64BankForRow(const N64SetImage& set, const MmlSequence& mml, const MmlAbi& abi,
                                              const N64SfxDecodeOptions& options, N64Import& out) {
  out.stats.bankBuildAttempted = true;
  const std::span<const std::uint8_t> ctl = set.blob(N64BlobKind::Soundfont, 0);
  const std::span<const std::uint8_t> tbl = set.blob(N64BlobKind::SampleBank, 0);
  if (ctl.empty() || tbl.empty()) {
    return "the SM64 bank model needs sound_data.ctl and sound_data.tbl; this set carries " +
           std::string(ctl.empty() ? "no .ctl" : "a .ctl") + " and " +
           std::string(tbl.empty() ? "no .tbl" : "a .tbl") +
           ", so the row's bank is not carried by this set";
  }
  auto parsed = parseSm64BankSet(ctl, tbl);
  if (!parsed.ok()) {
    return "the set's SM64 .ctl/.tbl did not parse (" + std::string(base::codeName(parsed.error.code)) + ": " +
           parsed.error.detail + ")";
  }
  out.stats.bankRecords = static_cast<int>(parsed->sm64.banks.size());
  const std::span<const std::uint8_t> tablesBlob = set.blob(N64BlobKind::AudioTables, 0);
  if (tablesBlob.empty()) {
    return "the set carries no AudioTables descriptor payload, so its gBankSetsData (which resolves the "
           "channel's setbank operand) is unknown";
  }
  auto tables = parseAudioTables(tablesBlob);
  if (!tables.ok()) {
    return "the set's AudioTables descriptor payload did not parse (" +
           std::string(base::codeName(tables.error.code)) + ": " + tables.error.detail + ")";
  }
  const N64DescriptorTable* bankSetsTable = findDescriptorTable(*tables, N64DescriptorKind::Sm64BankSets);
  const N64DescriptorTable* sequenceTable = findDescriptorTable(*tables, N64DescriptorKind::Sm64SequenceTable);
  if (bankSetsTable == nullptr || bankSetsTable->aux.empty()) {
    return "the set's AudioTables payload carries no gBankSetsData aux, so the channel's setbank operand cannot "
           "be resolved to a bank";
  }
  const int setSequences = static_cast<int>(set.blobCount(N64BlobKind::Sequence));
  if (sequenceTable != nullptr && static_cast<int>(sequenceTable->entries.size()) != setSequences) {
    return "the descriptor's sequence table has " + std::to_string(sequenceTable->entries.size()) +
           " entries but the set carries " + std::to_string(setSequences) +
           " Sequence blob(s), so the gBankSetsData indices cannot be aligned";
  }
  const int sequenceCount =
      sequenceTable != nullptr ? static_cast<int>(sequenceTable->entries.size()) : setSequences;
  auto bankSet = sm64BankSetForDecode(bankSetsTable->aux, options.sm64SoundPlayerBlobIndex, sequenceCount,
                                      static_cast<int>(parsed->sm64.banks.size()));
  if (!bankSet.ok()) {
    return "the gBankSetsData bank set could not be decoded (" +
           std::string(base::codeName(bankSet.error.code)) + ": " + bankSet.error.detail + ")";
  }
  N64ProgramUseList uses = collectSm64ProgramUses(mml, abi, *bankSet);
  out.stats.bankUses = static_cast<int>(uses.uses.size());
  if (uses.uses.empty()) {
    return "the decoded document names no bank program use to transcode (" +
           std::to_string(uses.notes) + " note(s) seen, " +
           std::to_string(uses.unresolvedOperands) + " unresolved operand(s))";
  }
  N64BankOptions bankOptions = options.bank;
  if (bankOptions.songLabel.empty()) bankOptions.songLabel = "N64 soundref sound effect";
  auto built = buildN64Bank(*parsed, uses.uses, bankOptions);
  if (!built.ok()) {
    return "the SM64 bank build refused (" + std::string(base::codeName(built.error.code)) + ": " +
           built.error.detail + ")";
  }
  if (built->bank.articulations.empty()) {
    return "the SM64 bank build produced no articulation for the row's program uses";
  }
  attachBankBuild(*built, out);
  (void)bakeSfxProgramChanges(mml, uses, *built, out);
  out.bankLabel = "N64 SM64 bank (" + std::to_string(out.stats.bankRecords) + " bank record(s), " +
                  std::to_string(out.stats.bankArticulations) + " articulation(s), " +
                  std::to_string(out.stats.bankSamples) + " sample(s))";
  out.stats.note("bank: transcode: " + std::to_string(out.stats.bankUsesResolved) + " of " +
                 std::to_string(out.stats.bankUses) + " program use(s) resolved to " +
                 std::to_string(out.stats.bankArticulations) + " articulation(s) from " +
                 std::to_string(out.stats.bankSamples) + " transcoded sample payload(s)");
  for (const std::string& diagnostic : parsed->diagnostics) out.stats.note("bank: " + diagnostic);
  for (const std::string& diagnostic : built->diagnostics) out.stats.note("bank: " + diagnostic);
  return {};
}

// ---- the per-shape decoders ----------------------------------------------------------------------------

[[nodiscard]] Result<N64Import> decodeFontSfxRow(const N64SetImage& set, const N64SfxRow& row,
                                                 const MmlAbi& abi, const N64SfxDecodeOptions& options) {
  if (abi.id != MmlAbiId::Oot && abi.id != MmlAbiId::Mm) {
    return failure<N64Import>(Code::UnsupportedValue,
                              "the " + std::string(abi.name) +
                                  " ABI has no per-font SFX list: the font SFX shape is Zelda64-only "
                                  "(docs/166 §7.2)");
  }
  const auto descriptors = zeldaDescriptorSource(set);
  if (!descriptors.ok()) {
    return failure<N64Import>(descriptors.error.code, "sfx " + row.id + ": " + descriptors.error.detail);
  }
  if (descriptors->soundfontTable == nullptr) {
    return failure<N64Import>(Code::CorruptHeader,
                              "sfx " + row.id +
                                  ": the set's AudioTables carry no SoundfontTable descriptor, so the row's "
                                  "font cannot be resolved");
  }
  const auto fontSource = resolveZeldaFont(set, *descriptors->soundfontTable, row.fontId);
  if (!fontSource.ok()) {
    return failure<N64Import>(fontSource.error.code, "sfx " + row.id + ": " + fontSource.error.detail);
  }
  const Soundfont& font = fontSource->font;
  if (row.sfxListIndex < 0 || static_cast<std::size_t>(row.sfxListIndex) >= font.soundEffects.size()) {
    return failure<N64Import>(
        Code::UnsupportedValue,
        "sfx " + row.id + ": font " + std::to_string(row.fontId) + " has " +
            std::to_string(font.soundEffects.size()) + " SFX-list entr" +
            (font.soundEffects.size() == 1 ? "y" : "ies") + "; index " + std::to_string(row.sfxListIndex) +
            " is outside it");
  }
  const TunedSample& tuned = font.soundEffects[static_cast<std::size_t>(row.sfxListIndex)];

  // BUILD THE BANK FIRST (when asked): the one-shot's gate must cover the row sample's own length, and that
  // length only lives in the transcoded rows. The `SoundEffect` record carries no timing, so this is the only
  // source of a truthful length. A failed bank path is not fatal: the document still decodes, with the
  // fallback gate and a named empty-bank line (docs/167 §167.7's honest degradation).
  N64BankBuild builtBank;
  bool haveBank = false;
  std::string bankReason;
  if (!options.buildBank) {
    bankReason = "N64SfxDecodeOptions::buildBank is false: the caller asked for a sequence-only decode";
  } else if (tuned.sample < 0) {
    bankReason = "font " + std::to_string(row.fontId) + " SFX-list " + std::to_string(row.sfxListIndex) +
                 " selects no sample (TunedSample.sample = none), so the engine plays silence and there is "
                 "nothing to transcode (docs/166 §7.2)";
  } else {
    const auto bankSet = assembleZeldaBankSet(set, *descriptors, *fontSource, row.fontId);
    if (!bankSet.ok()) {
      bankReason = "the set cannot supply this SFX's sample: " + bankSet.error.detail;
    } else {
      N64ProgramUse use;
      use.soundfont = row.fontId;
      use.kind = N64UseKind::SfxList;
      use.operand = static_cast<int>(abi.sfxListOperand);
      use.key = row.sfxListIndex;
      use.trackIndex = 0;
      N64BankOptions bankOptions = options.bank;
      if (bankOptions.songLabel.empty()) bankOptions.songLabel = "N64 font SFX sound effect";
      auto built = buildN64Bank(*bankSet, std::span<const N64ProgramUse>(&use, 1u), bankOptions);
      if (!built.ok()) {
        bankReason = "the bank builder refused the row's TunedSample (" +
                     std::string(base::codeName(built.error.code)) + ": " + built.error.detail + ")";
      } else if (built->bank.articulations.empty()) {
        bankReason = "the bank builder produced no articulation for the row's TunedSample";
      } else {
        builtBank = std::move(*built);
        haveBank = true;
      }
    }
  }

  // THE FULL-LENGTH GATE: sample PCM / the row's own playback rate = the row's real duration at its recorded
  // pitch; the note gate covers it (never shorter than the stated fallback). A looped sample has no finite end.
  int gateTicks = std::max(1, options.defaultGateTicks);
  bool gateFromSample = false;
  const N64TranscodedSample* sampleFacts = haveBank && !builtBank.samples.empty() ? &builtBank.samples[0] : nullptr;
  const double playbackRateHz = fontSfxPlaybackRateHz(builtBank, sampleFacts);
  if (options.gateFontSfxToSampleLength && sampleFacts != nullptr && !sampleFacts->looped &&
      playbackRateHz > 0.0 && sampleFacts->pcmSamples > 0) {
    const double seconds = static_cast<double>(sampleFacts->pcmSamples) / playbackRateHz;
    const double ticksPerSecond = static_cast<double>(std::max(1, options.defaultTempoBpm)) / 60.0 * 48.0;
    const int needed = static_cast<int>(std::ceil(seconds * ticksPerSecond)) +
                       std::max(0, options.gateMarginTicks);
    const int ceiling = std::max(gateTicks, options.maxGateTicks);
    gateTicks = std::clamp(needed, gateTicks, ceiling);
    gateFromSample = true;
  }

  const MmlSequence mml = makeFontSfxOneShot(abi, row.fontId, options, gateTicks);
  auto imported = importN64SequenceOnly(mml, abi, options.import);
  if (!imported.ok()) {
    return failure<N64Import>(imported.error.code, "sfx " + row.id + ": " + imported.error.detail);
  }
  N64Import out = std::move(*imported);
  out.gameName = set.sourceName;
  appendFontSfxReport(row, tuned, abi, options, gateTicks, gateFromSample, sampleFacts, playbackRateHz, out);

  if (haveBank) {
    attachBankBuild(builtBank, out);
    out.bankLabel = "N64 sample bank (font " + std::to_string(row.fontId) + " SFX-list " +
                    std::to_string(row.sfxListIndex) + " sample " + std::to_string(tuned.sample) +
                    ", one articulation)";
    out.stats.note("bank: built " + std::to_string(out.stats.bankArticulations) + " articulation(s) for " +
                   row.id + " (font " + std::to_string(row.fontId) + " SFX-list " +
                   std::to_string(row.sfxListIndex) + ", sample " + std::to_string(tuned.sample) +
                   ", tuning " + std::to_string(tuned.tuning) + ")");
    for (const std::string& diagnostic : builtBank.diagnostics) out.stats.note("bank: " + diagnostic);
  }
  if (!out.hasBank) degradeBank(out, bankReason);
  repairSequenceOnlyReport(out);
  if (options.requireBank && !out.hasBank) {
    return failure<N64Import>(Code::UnsupportedValue,
                              "sfx " + row.id + ": requireBank is set but the row's bank is empty: " + bankReason);
  }
  if (out.stats.notes <= 0) {
    return failure<N64Import>(Code::UnsupportedValue,
                              "sfx " + row.id + ": the neutral one-shot mapped to no note event");
  }
  return Result<N64Import>{std::move(out), {}};
}

// The Zelda64/OoT engine-script bank path: the set's whole Zelda64 soundfont model (sequence 0's font list
// resolves the channel `font` operands) + the shared program-use collector + the shared bank builder.
// THE ENGINE ROW'S BANK, BUILT BEFORE THE MAP (the round-2 audit's delay-0 gate fix): the mapper needs
// the bake plan - sites, model programs AND the resolved samples' PCM seconds - while it walks the notes,
// because the engine derives a delay-0 note's length from the sample itself (docs/166 section 4.6). The
// old flow imported first and injected the 0xA1s post-hoc, so every delay-0 gate stayed at the model's
// minimum ladder - the "sound effects are cut short" class.
struct ZeldaEngineBankPrep {
  bool ok = false;
  std::string reason;
  int bankRecords = 0;
  std::vector<std::string> parsedDiagnostics;
  N64BankBuild built;
  N64ProgramBakePlan bake;
};

[[nodiscard]] ZeldaEngineBankPrep prepareZeldaEngineBank(const N64SetImage& set, const MmlSequence& mml,
                                                         const MmlAbi& abi,
                                                         const N64SfxDecodeOptions& options) {
  ZeldaEngineBankPrep prep;
  auto parsed = parseZelda64BankSet(set, 0);
  if (!parsed.ok()) {
    prep.reason = "the set's Zelda64 bank set did not parse (" + std::string(base::codeName(parsed.error.code)) +
                  ": " + parsed.error.detail + ")";
    return prep;
  }
  prep.bankRecords = static_cast<int>(parsed->soundfonts.size());
  prep.parsedDiagnostics = parsed->diagnostics;
  N64ProgramUseList uses = collectZelda64ProgramUses(mml, abi, parsed->sequenceFontList);
  if (uses.uses.empty()) {
    prep.reason = "the decoded document names no bank program use to transcode (" +
                  std::to_string(uses.notes) + " note(s) seen, " +
                  std::to_string(uses.unresolvedOperands) + " unresolved operand(s))";
    return prep;
  }
  N64BankOptions bankOptions = options.bank;
  if (bankOptions.songLabel.empty()) bankOptions.songLabel = "N64 engine-script sound effect";
  auto built = buildN64Bank(*parsed, uses.uses, bankOptions);
  if (!built.ok()) {
    prep.reason = "the Zelda64 bank build refused (" + std::string(base::codeName(built.error.code)) + ": " +
                  built.error.detail + ")";
    return prep;
  }
  if (built->bank.articulations.empty()) {
    prep.reason = "the Zelda64 bank build produced no articulation for the row's program uses";
    return prep;
  }
  prep.built = std::move(*built);
  prep.bake.sites = std::move(uses.sites);
  prep.bake.modelProgram = prep.built.modelProgram;
  fillBakeSampleSeconds(prep.built, prep.bake);
  prep.ok = true;
  return prep;
}

[[nodiscard]] Result<N64Import> decodeSm64EngineScriptRow(const N64SetImage& set, const N64SfxRow& row,
                                                         const MmlAbi& abi,
                                                         const N64SfxDecodeOptions& options) {
  MmlDecodeStats decodeStats;
  auto decoded = decodeSm64SoundrefChannelScript(set, row, abi, options, &decodeStats);
  if (!decoded.ok()) {
    return failure<N64Import>(decoded.error.code, "sfx " + row.id + ": " + decoded.error.detail);
  }
  const int sourceNotes = countNotes(*decoded);
  if (sourceNotes <= 0) {
    return failure<N64Import>(
        Code::UnsupportedValue,
        "sfx " + row.id + ": the channel script at sequence offset " + hexValue(row.scriptOffset, 4) +
            " carries no note command (an IO/envelope-only effect: the engine plays it without a note), so no "
            "document can be built from it");
  }
  auto imported = importN64SequenceOnly(*decoded, abi, options.import);
  if (!imported.ok()) {
    return failure<N64Import>(imported.error.code, "sfx " + row.id + ": " + imported.error.detail);
  }
  N64Import out = std::move(*imported);
  out.gameName = set.sourceName;
  out.stats.decode = decodeStats;
  // The walker's own diagnostics (a truncated layer, a dropped branch, an unknown byte) are part of the
  // document's provenance: the set-import path reports them as `decode:` lines and so does this one.
  for (const std::string& diagnostic : decoded->diagnostics) out.stats.note("decode: " + diagnostic);
  const int ownerChannel =
      row.soundrefBlock >= 0 &&
              static_cast<std::size_t>(row.soundrefBlock) <
                  sizeof(kSoundrefBlockChannels) / sizeof(kSoundrefBlockChannels[0])
          ? kSoundrefBlockChannels[static_cast<std::size_t>(row.soundrefBlock)]
          : -1;
  out.stats.note("sfx: " + row.id + ": sequence-0 soundref block " + std::to_string(row.soundrefBlock) +
                 " entry " + std::to_string(row.soundrefEntry) + " -> channel script at sequence offset " +
                 hexValue(row.scriptOffset, 4) + " (one u16 table entry; docs/165 §12)");
  out.stats.note("sfx: decoded the row's channel/layer walk in the context of channel " +
                 std::to_string(ownerChannel) + " (the soundref table's owner): " +
                 std::to_string(decodeStats.commands) + " command(s), " +
                 std::to_string(decodeStats.notes) + " note(s), " +
                 std::to_string(decodeStats.unknownCommands) + " unknown byte(s), " +
                 std::to_string(decodeStats.truncatedReads) + " truncation(s), " +
                 std::to_string(decodeStats.sampleDerivedNotes) + " sample-derived note(s)");

  std::string bankReason;
  if (!options.buildBank) {
    bankReason = "N64SfxDecodeOptions::buildBank is false: the caller asked for a sequence-only decode";
  } else {
    bankReason = buildSm64BankForRow(set, *decoded, abi, options, out);
  }
  if (!out.hasBank) degradeBank(out, bankReason);
  repairSequenceOnlyReport(out);
  if (options.requireBank && !out.hasBank) {
    return failure<N64Import>(Code::UnsupportedValue,
                              "sfx " + row.id + ": requireBank is set but the row's bank is empty: " + bankReason);
  }
  if (out.stats.notes <= 0) {
    return failure<N64Import>(Code::UnsupportedValue,
                              "sfx " + row.id + ": the channel script decoded but mapped no audible note "
                              "event (the format's key law or the import suppressed every note)");
  }
  return Result<N64Import>{std::move(out), {}};
}

// Zelda64/OoT shape (b): a row of sequence 0's seven per-bank CHAN dyntables. The tables are CHAN-script
// offsets, so the wrapper starts the row's channel script in the configured channel context; the document is
// the set's own code through the ordinary importer, exactly like the SM64 soundref rows.
[[nodiscard]] Result<N64Import> decodeZeldaEngineScriptRow(const N64SetImage& set, const N64SfxRow& row,
                                                          const MmlAbi& abi,
                                                          const N64SfxDecodeOptions& options) {
  if (abi.id != MmlAbiId::Oot && abi.id != MmlAbiId::Mm) {
    return failure<N64Import>(Code::UnsupportedValue,
                              "the Zelda64 engine-script SFX shape is enumerated for the OoT and MM per-bank "
                              "CHAN-dyntable layouts only (docs/166 §9.4, mm/tools/extract_audio.py); this set "
                              "names the " + std::string(abi.name) + " ABI");
  }
  if (row.engineBank < 0 || row.engineBank >= kN64SfxZeldaEngineBankCount) {
    return failure<N64Import>(Code::CorruptHeader,
                              "sfx " + row.id + ": engine bank " + std::to_string(row.engineBank) +
                                  " is outside 0..6 (the seven per-bank seq-0 dyntables)");
  }
  int blobIndex = options.zeldaSfxSequenceBlobIndex >= 0 ? options.zeldaSfxSequenceBlobIndex : row.blobIndex;
  if (options.zeldaSfxSequenceBlobIndex >= 0 && row.blobIndex >= 0 &&
      options.zeldaSfxSequenceBlobIndex != row.blobIndex) {
    return failure<N64Import>(
        Code::UnsupportedValue,
        "sfx " + row.id + ": the row was enumerated from Sequence blob " + std::to_string(row.blobIndex) +
            " but the decode options name sequence blob " +
            std::to_string(options.zeldaSfxSequenceBlobIndex) + "; refusing to read the offset out of another blob");
  }
  if (blobIndex < 0) {
    return failure<N64Import>(Code::CorruptHeader,
                              "sfx " + row.id + ": the row carries no Sequence blob index to read its script from");
  }
  // CHANNEL CONTEXT: In sequence 0, each engine bank is bound to its own designated sequence channel:
  // Bank 0 (player) -> Channel 0, Bank 1 (item) -> Channel 3, Bank 2 (environment) -> Channel 5,
  // Bank 3 (enemy) -> Channel 8, Bank 4 (system) -> Channel 11, Bank 5 (ocarina) -> Channel 13,
  // Bank 6 (voice) -> Channel 14.
  static constexpr int kZeldaEngineBankDefaultChannels[kN64SfxZeldaEngineBankCount] = {0, 3, 5, 8, 11, 13, 14};
  const int channel = options.zeldaEngineScriptChannel > 0
                          ? options.zeldaEngineScriptChannel
                          : kZeldaEngineBankDefaultChannels[row.engineBank];
  MmlDecodeStats decodeStats;
  auto decoded = decodeChannelScriptAtOffset(set, blobIndex, row.scriptOffset,
                                             channel, abi, &decodeStats);
  if (!decoded.ok()) {
    return failure<N64Import>(decoded.error.code, "sfx " + row.id + ": " + decoded.error.detail);
  }
  const int sourceNotes = countNotes(*decoded);
  if (sourceNotes <= 0) {
    return failure<N64Import>(
        Code::UnsupportedValue,
        "sfx " + row.id + ": the " + std::string(n64SfxEngineBankName(row.engineBank)) +
            " CHAN script at sequence offset " + hexValue(row.scriptOffset, 4) +
            " carries no note command (an IO/envelope-only effect: the engine plays it without a note), so no "
            "document can be built from it");
  }
  // THE BANK IS BUILT BEFORE THE MAP (see prepareZeldaEngineBank): the bake plan - including the
  // resolved samples' PCM seconds - reaches the mapper, so a delay-0 note takes the engine's own
  // sample-length gate instead of the minimum ladder.
  ZeldaEngineBankPrep prep;
  std::string bankReason;
  if (!options.buildBank) {
    bankReason = "N64SfxDecodeOptions::buildBank is false: the caller asked for a sequence-only decode";
  } else {
    prep = prepareZeldaEngineBank(set, *decoded, abi, options);
    bankReason = prep.reason;
  }
  auto imported =
      importN64SequenceOnly(*decoded, abi, options.import, prep.ok ? &prep.bake : nullptr);
  if (!imported.ok()) {
    return failure<N64Import>(imported.error.code, "sfx " + row.id + ": " + imported.error.detail);
  }
  N64Import out = std::move(*imported);
  out.gameName = set.sourceName;
  out.stats.decode = decodeStats;
  if (options.buildBank) out.stats.bankBuildAttempted = true;
  if (prep.ok) out.stats.bankRecords = prep.bankRecords;
  for (const std::string& diagnostic : decoded->diagnostics) out.stats.note("decode: " + diagnostic);
  out.stats.note("sfx: " + row.id + ": sequence-0 " + std::string(n64SfxEngineBankName(row.engineBank)) +
                 " CHAN dyntable at sequence offset " + hexValue(row.scriptTableOffset, 4) + ", entry " +
                 std::to_string(row.soundrefEntry) + " -> channel script at sequence offset " +
                 hexValue(row.scriptOffset, 4) + " (docs/166 §9.4)");
  out.stats.note("sfx: decoded the row's channel/layer walk in the context of channel " +
                 std::to_string(channel) + ": " +
                 std::to_string(decodeStats.commands) + " command(s), " + std::to_string(decodeStats.notes) +
                 " note(s), " + std::to_string(decodeStats.unknownCommands) + " unknown byte(s), " +
                 std::to_string(decodeStats.truncatedReads) + " truncation(s), " +
                 std::to_string(decodeStats.sampleDerivedNotes) + " sample-derived note(s)");
  out.stats.note("sfx: document length: the decoded script's own end tick " + std::to_string(decoded->endTick) +
                 " (an engine-script row uses the script's full length; the font one-shot gate does not apply)");

  if (prep.ok) {
    attachBankBuild(prep.built, out);
    out.bankLabel = "N64 OoT engine-SFX bank (" + std::to_string(out.stats.bankRecords) + " soundfont(s), " +
                    std::to_string(out.stats.bankArticulations) + " articulation(s), " +
                    std::to_string(out.stats.bankSamples) + " sample(s))";
    out.stats.note("bank: transcode: " + std::to_string(out.stats.bankUsesResolved) + " of " +
                   std::to_string(out.stats.bankUses) + " program use(s) resolved to " +
                   std::to_string(out.stats.bankArticulations) + " articulation(s) from " +
                   std::to_string(out.stats.bankSamples) + " transcoded sample payload(s)");
    for (const std::string& diagnostic : prep.parsedDiagnostics) out.stats.note("bank: " + diagnostic);
    for (const std::string& diagnostic : prep.built.diagnostics) out.stats.note("bank: " + diagnostic);
  }
  if (!out.hasBank) degradeBank(out, bankReason);
  repairSequenceOnlyReport(out);
  if (options.requireBank && !out.hasBank) {
    return failure<N64Import>(Code::UnsupportedValue,
                              "sfx " + row.id + ": requireBank is set but the row's bank is empty: " + bankReason);
  }
  if (out.stats.notes <= 0) {
    return failure<N64Import>(Code::UnsupportedValue,
                              "sfx " + row.id + ": the channel script decoded but mapped no audible note "
                              "event (the format's key law or the import suppressed every note)");
  }
  return Result<N64Import>{std::move(out), {}};
}

}  // namespace

// ---- CONKER: one bank sound as a one-note document -------------------------------------------------------
//
// A Conker sound record states its wave, envelope and key/velocity map but no timing (the game's effect engine
// picks a sound and plays it once), so the row becomes a minimal COMPACT SEQUENCE - the source format's own
// container - and goes through the SAME import a song uses. The gate is derived from the sound's own decoded
// length, which is what makes the effect audible for its whole sample instead of a fixed fraction of a second.
Result<N64Import> decodeBankSfxRow(const N64SetImage& set, const N64SfxRow& row,
                                   const N64SfxDecodeOptions& options) {
  // WHICH BANK PAIR the row came from: `blobIndex` (0 for Conker's single bank, 1 for GoldenEye's and
  // Banjo-Kazooie's effects bank), and the pointer encoding follows the family - Conker's Rare encoding puts
  // the external data in a Soundfont blob of its own, while GoldenEye's and Banjo-Kazooie's are the SDK's
  // self-contained plain-offset files.
  const bool goldenEye = set.abiHint == MmlAbiId::GoldenEye;
  const bool banjoKazooie = set.abiHint == MmlAbiId::BanjoKazooie;
  const bool dk64 = set.abiHint == MmlAbiId::Dk64;
  const bool banjoTooie = set.abiHint == MmlAbiId::BanjoTooie;
  const bool plain = goldenEye || banjoKazooie || dk64 || banjoTooie;
  const int bankIndex = row.blobIndex >= 0 ? row.blobIndex : 0;
  const auto control = set.blob(N64BlobKind::ConkerControl, bankIndex);
  const auto external = plain ? control : set.blob(N64BlobKind::Soundfont, 0);
  const auto samples = set.blob(N64BlobKind::SampleBank, bankIndex);
  const char* game = dk64           ? "Donkey Kong 64"
                     : banjoTooie   ? "Banjo-Tooie"
                     : banjoKazooie ? "Banjo-Kazooie"
                     : goldenEye    ? "GoldenEye 007"
                                    : "Conker";
  if (control.empty() || external.empty() || samples.empty()) {
    return failure<N64Import>(Code::UnsupportedValue,
                              std::string(game) + ": the set image does not carry the row's bank pair (a "
                              "ConkerControl blob" +
                                  std::string(plain ? "" : ", a Soundfont blob") +
                                  " and a SampleBank blob)");
  }
  auto bank = parseConkerBank(control, external, samples,
                              dk64           ? ConkerBankPointers::PlainOffsetsDirect
                              : banjoTooie   ? ConkerBankPointers::BanjoTooieFlat
                              : banjoKazooie ? ConkerBankPointers::PlainOffsetsAtBase
                              : goldenEye    ? ConkerBankPointers::PlainOffsets
                                             : ConkerBankPointers::RareEncoded);
  if (!bank.ok()) {
    return failure<N64Import>(bank.error.code, std::string(game) + " sound effect: " + bank.error.detail);
  }
  const int soundIndex = row.sfxListIndex;
  if (soundIndex < 0 || static_cast<std::size_t>(soundIndex) >= bank->sounds.size()) {
    return failure<N64Import>(Code::UnsupportedValue,
                              "the row names sound " + std::to_string(soundIndex) + ", which the " +
                                  std::string(game) + " bank does not carry");
  }
  const ConkerSound& sound = bank->sounds[static_cast<std::size_t>(soundIndex)];
  if (sound.wave < 0) {
    return failure<N64Import>(Code::UnsupportedValue,
                              "sound " + std::to_string(soundIndex) + " names no readable wave table");
  }
  const ConkerWaveTable& wave = bank->waves[static_cast<std::size_t>(sound.wave)];
  int key = row.pitchKey >= 0 ? row.pitchKey : 60;
  int velocity = std::max(1, options.defaultVelocity);
  if (row.pitchKey >= 0) {
    // A FAMILY THAT STATES ITS OWN EFFECT LAW (GoldenEye's `snd.c`; `n64_sfx.h`'s row fields): the note key comes
    // from the row, and the key map's "velocities" are the engine's slot parameters, NOT a velocity range - the
    // engine's gain is the envelope times `sampleVolume`, so the document plays at the identity velocity.
    velocity = 127;
  } else if (sound.keyMap >= 0 && static_cast<std::size_t>(sound.keyMap) < bank->keyMaps.size()) {
    const ConkerKeyMap& keyMap = bank->keyMaps[static_cast<std::size_t>(sound.keyMap)];
    // A family with no effect-pitch law selects its sound by index; instrument 0's key ranges are
    // degenerate (often 0..0), so clamping keyBase into them would play at key 0. Its pitch is keyBase.
    key = std::clamp(keyMap.keyBase, 0, 127);
    velocity = 127;
  }
  // THE GATE: the sound's own decoded length at the bank's rate, in model ticks (48 per quarter at the
  // document's tempo), plus the caller's margin, clamped the way the font-SFX path clamps its own.
  const int tempoBpm = std::max(1, options.defaultTempoBpm);
  const double ticksPerSecond = static_cast<double>(tempoBpm) * 48.0 / 60.0;
  const double rateHz = bank->sampleRate > 0 ? static_cast<double>(bank->sampleRate) : 22050.0;
  int gateTicks = std::max(1, options.defaultGateTicks);
  if (options.gateFontSfxToSampleLength && wave.vadpcmSamples > 0 && rateHz > 0.0) {
    const double seconds = static_cast<double>(wave.vadpcmSamples) / rateHz;
    gateTicks = static_cast<int>(std::ceil(seconds * ticksPerSecond)) + options.gateMarginTicks;
    gateTicks = std::clamp(gateTicks, options.defaultGateTicks, options.maxGateTicks);
  }
  // THE DOCUMENT comes from `importConkerSound`: instrument 0's records carry DEGENERATE key maps (measured:
  // many are 0..0 and some 1..0, so no key can match for the sequence player). The effect engine selects by
  // INDEX and pitches at keyBase; the row's pitchKey already carries that absolute law, so the note is
  // pitchKey (2*keyBase-60) rather than a clamped keyBase. Building a compact sequence here and feeding it to the
  // ordinary importer would be the wrong shape: the importer's key search can never find these sounds.
  ConkerSoundImportOptions soundOptions;
  soundOptions.sound = soundIndex;
  soundOptions.velocity = velocity;
  soundOptions.gateTicks = gateTicks;
  // THE ROW'S OWN PITCH/MIX, when its family states them (`n64_sfx.h`): the note key reproduces the effect
  // engine's rate and the wet fraction is the record's fxmix.
  soundOptions.noteKey = row.pitchKey;
  soundOptions.reverbSend = row.reverbSend;
  soundOptions.buildBank = options.buildBank;
  soundOptions.bank = options.bank;
  soundOptions.targetReverbType = options.import.targetReverbType;
  if (!options.import.bank.songLabel.empty()) soundOptions.songLabel = options.import.bank.songLabel;
  auto imported = importConkerSound(*bank, samples, soundOptions);
  if (!imported.ok()) {
    Result<N64Import> refused;
    refused.error = Error{imported.error.code,
                          "Conker sound effect " + std::to_string(soundIndex) + ": " + imported.error.detail,
                          imported.error.offset};
    return refused;
  }
  N64Import out;
  fillN64ImportFromConker(out, std::move(*imported));
  if (out.stats.notes == 0) {
    return failure<N64Import>(Code::UnsupportedValue,
                              "the row decoded but its document carries no note (sound " +
                                  std::to_string(soundIndex) + ")");
  }
  if (options.requireBank && !out.hasBank) {
    return failure<N64Import>(Code::UnsupportedValue,
                              "the row's bank did not build and the caller requires one: " + out.bankLabel);
  }
  return Result<N64Import>{std::move(out), {}};
}

Result<N64Import> decodeN64SoundEffect(const N64SetImage& set, const N64SfxRow& row,
                                       const N64SfxDecodeOptions& options) {
  if (set.bytes.empty() || set.blobs.empty()) {
    return failure<N64Import>(Code::TooSmall, "the set image has no bytes/blobs to decode a sound effect from");
  }
  if (set.abiHint == MmlAbiId::Conker || set.abiHint == MmlAbiId::GoldenEye ||
      set.abiHint == MmlAbiId::BanjoKazooie || set.abiHint == MmlAbiId::Dk64 ||
      set.abiHint == MmlAbiId::BanjoTooie) {
    // NONE IS AN MML MACHINE: their rows are bank SOUNDS and their document is a compact sequence.
    if (row.kind != N64SfxKind::BankSfxRecord) {
      return failure<N64Import>(Code::UnsupportedValue,
                                "the row '" + row.id + "' is not a sound-bank record (" +
                                    n64SfxKindName(row.kind) + ")");
    }
    return decodeBankSfxRow(set, row, options);
  }
  const MmlAbi* abi = mmlAbi(set.abiHint);
  if (abi == nullptr) {
    return failure<N64Import>(Code::UnsupportedValue,
                              "the set image has no ABI hint (MmlAbiId::Unknown), so no OPCODE table or sample "
                              "model can be chosen");
  }
  switch (row.kind) {
    case N64SfxKind::FontSfxList:
      return decodeFontSfxRow(set, row, *abi, options);
    case N64SfxKind::EngineScript:
      // The rows carry which model's table they came from: OoT/MM engine-bank rows have `engineBank >= 0`,
      // SM64 soundref rows do not.
      if (row.engineBank >= 0 || abi->id == MmlAbiId::Oot || abi->id == MmlAbiId::Mm) {
        return decodeZeldaEngineScriptRow(set, row, *abi, options);
      }
      return decodeSm64EngineScriptRow(set, row, *abi, options);
    case N64SfxKind::EngineIoUnenumerable:
      return failure<N64Import>(
          Code::UnsupportedValue,
          "the row '" + row.id +
              "' is the EngineIoUnenumerable class marker, not an effect: it has no document to decode, and "
              "fabricating one is the defect docs/167 §167.7 forbids");
    case N64SfxKind::BankSfxRecord:
      // Handled above (before the MML table lookup); reaching here means the set is neither a Conker nor a
      // GoldenEye set.
      return failure<N64Import>(Code::UnsupportedValue,
                                "the row '" + row.id +
                                    "' is a B1 sound-bank record but the set does not claim the Conker or "
                                    "GoldenEye ABI");
  }
  return failure<N64Import>(Code::UnsupportedValue, "the row's kind is outside the three documented shapes");
}

// ============================================================================================================
// The catalogue-row conversion (the SFX tab's offer).
// ============================================================================================================

collection::SongCatalog catalogueFromN64SoundEffects(const N64SfxCatalogue& catalogue, std::string sourceName,
                                                     std::string driverId) {
  collection::SongCatalog out;
  out.driverId = driverId.empty() ? std::string("n64") : std::move(driverId);
  out.sourceName = sourceName.empty() ? std::string("N64 set") : std::move(sourceName);
  out.soundEffects.reserve(catalogue.rows.size());
  for (std::size_t i = 0; i < catalogue.rows.size(); ++i) {
    const N64SfxRow& row = catalogue.rows[i];
    collection::CatalogSong catalogRow;
    catalogRow.kind = collection::SongKind::SoundEffect;
    catalogRow.title = n64SfxRowLabel(row);
    catalogRow.sourceIndex = static_cast<int>(i);
    // The honest class marker is offered (the tab's explanatory row) but is NOT reproducible as a document.
    catalogRow.verified = row.kind != N64SfxKind::EngineIoUnenumerable;
    // address/length stay 0: an SFX row has no byte address the info column can mean (a TunedSample is a
    // sample index, and a soundref row's value is a sequence-relative script offset, not a ROM address). 0/0
    // makes the pane hide the fields instead of printing a fabricated 0x0 (docs/124 §124.1).
    out.soundEffects.push_back(std::move(catalogRow));
  }
  // THE MUSIC VECTOR IS EMPTY BY CONTRACT: the music rows are the set's Sequence blobs, built by the Song List
  // code (n64_sfx.h says why this module does not duplicate them).
  return out;
}

Result<collection::SongCatalog> catalogueN64SoundEffects(const N64SetImage& set, const N64SfxOptions& options) {
  auto enumerated = enumerateN64SoundEffects(set, options);
  if (!enumerated.ok()) {
    return failure<collection::SongCatalog>(enumerated.error.code,
                                            "sfx catalogue: " + enumerated.error.detail);
  }
  return Result<collection::SongCatalog>{
      catalogueFromN64SoundEffects(*enumerated, set.sourceName), {}};
}

}  // namespace akseq::codec::n64
