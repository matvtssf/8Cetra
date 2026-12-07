// Akao Sequencer -- the song's `0xEC` drum kit, appended to the bank as ordinary named articulations.
// See `song_drum_bank.h` for the contract and why the bake needs it.
//
// THE PARSE IS THE PLAYER'S, LINE FOR LINE, because two walkers that disagree about where a kit is would
// sound the drums in playback and bake them somewhere else in the export:
//
//   player.cpp:330-357   rel = int16(raw[0] | raw[1] << 8); target = event.offset + 3 + rel;
//                        at = sequence.offset + target; 12 records of 5 bytes:
//                        articulation, relUnityKey, attenuation u16, pan (& 0x7F).
//                        An all-zero record is UNUSED, not "key 0".
//
// THE PROGRAM-MAP MATERIALISATION IS LOAD-BEARING, not tidiness. `AkaoBank::articulationForProgram` answers
// `programMap[p]` when it has an entry for p and `p % articulationCount()` otherwise. Appending twelve rows
// raises `articulationCount()`, so leaving programs 0..127 as "-1" would silently re-point EVERY melodic
// program in the song (an FF7 bank of 99 articulations becomes 111: program 100 played row 1 before and
// would play row 100 after). The map is therefore pinned to the ORIGINAL answer for every one-byte program
// before the rows are appended, and the kit's own rows are addressed at 128..139, which no melodic FF7
// model uses (a ProgramChange operand is one byte and the FF7 catalogue is 0..127).
#include "akseq/play/song_drum_bank.h"

#include "akseq/config/instrument_model.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <set>
#include <string>
#include <utility>

namespace akseq::play {
namespace {

using codec::akao::Event;
using codec::akao::Sequence;
using codec::akao::Track;

constexpr std::uint8_t kDrumOnOpcode = 0xEC;
constexpr int kDrumRecords = 12;             // a VERSION_1_0 kit is twelve 5-byte records
constexpr std::size_t kDrumRecordBytes = 5;  // articulation, relUnityKey, attenuation u16, pan
constexpr int kFirstDrumProgram = 128;       // where a one-byte operand stops being a melodic FF7 program
constexpr int kProgramValues = 256;          // a ProgramChange operand is one byte

std::string dec(std::size_t value) { return std::to_string(value); }

std::string hexOffset(std::uint32_t value) {
  char buffer[16];
  std::snprintf(buffer, sizeof buffer, "0x%03X", static_cast<unsigned>(value));
  return std::string(buffer);
}

// ONE KIT RECORD, as the Player reads it. `used` is "the five bytes are not all zero", which is the
// Player's own test (player.cpp:353-355): an all-zero record is an unused key, not "articulation 0".
struct KitRecord {
  std::uint8_t articulation = 0;
  std::uint8_t relUnityKey = 0;
  std::uint16_t attenuation = 0;
  std::uint8_t pan = 64;
  bool used = false;
};

struct KitTable {
  bool sawDrumOn = false;  // the sequence names a kit, whether or not one is readable
  bool found = false;
  std::uint32_t target = 0;  // sequence-relative offset of the kit (image offset is sequence.offset + this)
  std::array<KitRecord, kDrumRecords> records{};
};

// Walk the sequence for `0xEC` events exactly as the Player does and read the FIRST kit whose records lie
// inside the flattened image. Every valid distinct target is counted (a song may select several kits); an
// `0xEC` whose target runs off the image is skipped, again exactly as the Player skips it.
KitTable readFirstKit(const Sequence& sequence, std::span<const std::uint8_t> image,
                      std::set<std::uint32_t>* targets) {
  KitTable kit;
  for (const Track& track : sequence.tracks) {
    for (const Event& event : track.events) {
      if (event.opcode != kDrumOnOpcode) continue;
      kit.sawDrumOn = true;
      const auto relative = static_cast<std::int16_t>(
          static_cast<std::uint16_t>(event.raw[0] | (static_cast<std::uint16_t>(event.raw[1]) << 8)));
      const std::int64_t target = static_cast<std::int64_t>(event.offset) + 3 + relative;
      if (target < 0) continue;
      const std::int64_t at = static_cast<std::int64_t>(sequence.offset) + target;
      // The stride is the SEQUENCE's (five bytes for VERSION_1_0, six for VERSION_2's Parasite Eve kits),
      // so this bake reads the same records the Player and the model's own decode read.
      const std::size_t stride =
          sequence.drumKitRecordBytes >= 5 ? sequence.drumKitRecordBytes : kDrumRecordBytes;
      const std::int64_t end = at + static_cast<std::int64_t>(kDrumRecords) * static_cast<std::int64_t>(stride);
      if (at < 0 || end > static_cast<std::int64_t>(image.size())) continue;
      targets->insert(static_cast<std::uint32_t>(target));
      if (kit.found) continue;
      kit.found = true;
      kit.target = static_cast<std::uint32_t>(target);
      for (int k = 0; k < kDrumRecords; ++k) {
        const std::size_t o = static_cast<std::size_t>(at) + static_cast<std::size_t>(k) * stride;
        KitRecord& record = kit.records[static_cast<std::size_t>(k)];
        record.articulation = image[o + 0];
        record.relUnityKey = image[o + 1];
        record.attenuation = static_cast<std::uint16_t>(
            image[o + 2] | (static_cast<std::uint16_t>(image[o + 3]) << 8));
        record.pan = static_cast<std::uint8_t>(image[o + 4] & 0x7F);
        bool allZero = true;
        for (std::size_t b = 0; b < stride; ++b) {
          if (image[o + b] != 0) {
            allZero = false;
            break;
          }
        }
        record.used = !allZero;
      }
    }
  }
  return kit;
}

// THE NAMES MUST BE ROWS THE BAKE CAN FIND. `target_bake.cpp`'s `percussionRows` keeps an articulation only
// when `config::inferInstrumentKindFromName(name, -1, Melodic)` says Drum, and there is no GM patch here to
// force the answer - so this is checked rather than assumed. A change to a name that stops classifying is
// refused with the name, not left to silently drop a drum row.
bool namesClassifyAsDrums(std::string* error) {
  for (const char* name : kSongDrumRowNames) {
    if (config::inferInstrumentKindFromName(name, -1, config::InstrumentKind::Melodic) !=
        config::InstrumentKind::Drum) {
      *error = "song drum bank: the drum row name '" + std::string(name) +
               "' does not classify as Drum by name family, so the target bake would not find its row";
      return false;
    }
  }
  return true;
}

std::string rowNamesText() {
  std::string text;
  for (int k = 0; k < kDrumRecords; ++k) {
    if (!text.empty()) text += ", ";
    text += dec(static_cast<std::size_t>(k)) + " " + kSongDrumRowNames[k];
  }
  return text;
}

// THE COPY, WITH THE TWELVE ROWS AND THE PINNED MAP.
SongDrumBankResult appendKit(const AkaoBank& source, const KitTable& kit, int kitsFound,
                             std::uint32_t kitImageOffset) {
  SongDrumBankResult result;
  if (!namesClassifyAsDrums(&result.error)) return result;
  if (source.articulations.empty()) {
    result.error = "song drum bank: the source bank has no articulations, so the kit's records cannot be "
                   "resolved to sample rows";
    return result;
  }

  const std::size_t baseCount = source.articulations.size();
  AkaoBank copy = source;

  // A RECORD'S SOURCE ARTICULATION. A used record names one; a row this bank does not have is a refusal
  // (baking it against some other row would sound a different drum than the source). An UNUSED record has
  // no articulation of its own (its byte is zero, but that is not "articulation 0"), yet its POSITION must
  // exist because the bake maps `noteKey - 24` straight onto the row index; it copies the nearest used
  // record's articulation so the position is occupied. Both facts are reported.
  std::array<std::size_t, kDrumRecords> sourceArticulation{};
  // THE KEY EACH ROW'S BAKED NOTES MUST CARRY. The Player plays a drum record at
  // `pitchFor(relUnityKey, articulation)` (player.cpp:2647), not at the articulation's own unity key, so a
  // baked drum note that carried `articulation.unityKey` would play every drum at its sample's natural rate -
  // measured on 999 Unused, where hi-hats came out as tom-high/rsnare. `relUnityKey == 0` means "no record
  // pitch", for which the Player substitutes 60 (player.cpp:2647's own ternary).
  std::array<int, kDrumRecords> drumKey{};
  std::size_t usedRecords = 0;
  for (int k = 0; k < kDrumRecords; ++k) {
    if (kit.records[static_cast<std::size_t>(k)].used) ++usedRecords;
  }
  if (usedRecords == 0) {
    result.error = "song drum bank: all twelve records of the first kit are unused, so there is no drum "
                   "articulation to build the rows from";
    return result;
  }
  for (int k = 0; k < kDrumRecords; ++k) {
    const KitRecord& record = kit.records[static_cast<std::size_t>(k)];
    if (record.used) {
      if (static_cast<std::size_t>(record.articulation) >= baseCount) {
        result.error =
            "song drum bank: kit record " + dec(static_cast<std::size_t>(k)) + " names articulation " +
            dec(static_cast<std::size_t>(record.articulation)) + ", but the source bank has only " +
            dec(baseCount) + " articulation(s), so that drum cannot be sourced";
        return result;
      }
      sourceArticulation[static_cast<std::size_t>(k)] = record.articulation;
      drumKey[static_cast<std::size_t>(k)] =
          record.relUnityKey != 0 ? static_cast<int>(record.relUnityKey) : 60;
      continue;
    }
    // Nearest used record, backwards first then forwards, so the choice is deterministic and stated.
    int nearest = -1;
    for (int distance = 1; distance < kDrumRecords && nearest < 0; ++distance) {
      for (const int candidate : {k - distance, k + distance}) {
        if (candidate < 0 || candidate >= kDrumRecords) continue;
        if (!kit.records[static_cast<std::size_t>(candidate)].used) continue;
        nearest = candidate;
        break;
      }
    }
    sourceArticulation[static_cast<std::size_t>(k)] =
        nearest >= 0 ? sourceArticulation[static_cast<std::size_t>(nearest)] : 0;
    // The position's key follows the record whose articulation it borrows, so an unused slot that a song
    // nonetheless hits plays at that neighbour's record pitch rather than at a guessed one.
    drumKey[static_cast<std::size_t>(k)] = nearest >= 0 ? drumKey[static_cast<std::size_t>(nearest)] : 60;
  }

  // ---- APPEND THE TWELVE ROWS, IN KIT RECORD ORDER ----------------------------------------------------
  copy.articulations.reserve(baseCount + static_cast<std::size_t>(kDrumRecords));
  copy.articulationNames.resize(baseCount);
  for (int k = 0; k < kDrumRecords; ++k) {
    // A COPY OF THE RECORD'S SOURCE ARTICULATION. The addresses are the source bank's own, so the Player's
    // `upload` still supplies the bytes once and the appended row reads them where they already are;
    // nothing is duplicated in SPU RAM.
    AkaoArticulation row = source.articulations[sourceArticulation[static_cast<std::size_t>(k)]];
    row.drumUnityKey = drumKey[static_cast<std::size_t>(k)];
    copy.articulations.push_back(std::move(row));
    copy.articulationNames.resize(copy.articulations.size());
    copy.articulationNames.back() = kSongDrumRowNames[k];
  }

  // ---- PIN THE MELODIC MAP, THEN ADDRESS THE KIT ------------------------------------------------------
  //
  // `AkaoBank::articulationForProgram(p)` is `programMap[p]` when set, else `p % articulationCount()`. The
  // count just grew by twelve, so every program 0..255 is pinned to the answer it had before the rows
  // existed; the kit's own rows then take 128..139 and are the only entries that changed meaning. Entries
  // the caller already had above the one-byte range are preserved verbatim.
  const std::size_t oldMapSize = copy.programMap.size();
  std::vector<std::int32_t> pinned(static_cast<std::size_t>(kProgramValues), -1);
  for (int program = 0; program < kProgramValues; ++program) {
    std::int32_t mapped = -1;
    if (static_cast<std::size_t>(program) < oldMapSize) {
      mapped = copy.programMap[static_cast<std::size_t>(program)];
    }
    if (mapped < 0 || static_cast<std::size_t>(mapped) >= baseCount) {
      mapped = static_cast<std::int32_t>(static_cast<std::size_t>(program) % baseCount);
    }
    pinned[static_cast<std::size_t>(program)] = mapped;
  }
  if (oldMapSize > pinned.size()) {
    for (std::size_t program = pinned.size(); program < oldMapSize; ++program) {
      pinned.push_back(copy.programMap[program]);
    }
  }
  for (int k = 0; k < kDrumRecords; ++k) {
    pinned[static_cast<std::size_t>(kFirstDrumProgram + k)] =
        static_cast<std::int32_t>(baseCount + static_cast<std::size_t>(k));
  }
  copy.programMap = std::move(pinned);

  // ---- THE REPORT ------------------------------------------------------------------------------------
  const std::size_t appended = static_cast<std::size_t>(kDrumRecords);
  result.diagnostics.push_back(
      "song drum bank: " + dec(static_cast<std::size_t>(kitsFound)) +
      " distinct 0xEC drum kit(s) in the sequence; the first is at image offset " +
      hexOffset(kitImageOffset) + " (sequence-relative " + hexOffset(kit.target) + "), " +
      dec(usedRecords) + " of " + dec(appended) + " record(s) used; appended " + dec(appended) +
      " named drum articulation(s) at programs " + dec(static_cast<std::size_t>(kFirstDrumProgram)) + ".." +
      dec(static_cast<std::size_t>(kFirstDrumProgram + kDrumRecords - 1)) + " (bank articulations " +
      dec(baseCount) + ".." + dec(baseCount + appended - 1) + "), so the target bake has percussion rows");
  result.diagnostics.push_back(
      std::string("song drum bank rows, kit-record order: ") + rowNamesText() +
      "; every one is classified Drum by config::inferInstrumentKindFromName (the bake's row-finding rule)");
  {
    std::string rows;
    for (int k = 0; k < kDrumRecords; ++k) {
      if (!rows.empty()) rows += ", ";
      rows += dec(static_cast<std::size_t>(k)) + " " + kSongDrumRowNames[k] + " <- articulation " +
              dec(sourceArticulation[static_cast<std::size_t>(k)]) + " at record key " +
              dec(static_cast<std::size_t>(drumKey[static_cast<std::size_t>(k)]));
    }
    result.diagnostics.push_back("song drum bank rows (source articulation, kit-record key): " + rows);
  }

  const std::size_t unusedRecords = static_cast<std::size_t>(kDrumRecords) - usedRecords;
  if (unusedRecords > 0) {
    result.diagnostics.push_back(
        "song drum bank: " + dec(unusedRecords) +
        " of the twelve record(s) are unused (all-zero). Their rows are still appended, in position, "
        "copying the nearest used record's articulation: the bake addresses rows positionally "
        "(record = note key - 24), so dropping one would shift every later drum onto the wrong row. A note "
        "on an unused source record was silent and its baked row will sound the copied sample; that "
        "difference is the mode-less target's limit, not a silent choice");
  }
  if (kitsFound > 1) {
    result.diagnostics.push_back(
        "song drum bank: only the FIRST of the " + dec(static_cast<std::size_t>(kitsFound)) +
        " kits was appended and the other " + dec(static_cast<std::size_t>(kitsFound - 1)) +
        " share its twelve rows. The baked model carries no kit id per hit (the 0xEC marker and its record "
        "are both dropped by the bake), so a second kit cannot be distinguished positionally; this is "
        "reported rather than presented as a faithful second kit");
  }
  result.diagnostics.push_back(
      "song drum bank: the program map was pinned for programs 0.." + dec(static_cast<std::size_t>(kProgramValues - 1)) +
      " to the articulations they resolved to BEFORE the rows were appended. AkaoBank::articulationForProgram "
      "falls back to program % articulationCount(), so appending twelve rows without pinning would have "
      "re-pointed every melodic program (count " + dec(baseCount) + " -> " +
      dec(copy.articulations.size()) + ")");

  result.bank = std::make_shared<const AkaoBank>(std::move(copy));
  result.appendedArticulations = static_cast<int>(appended);
  for (int k = 0; k < kDrumRecords; ++k) {
    result.recordArticulations[static_cast<std::size_t>(k)] =
        static_cast<int>(sourceArticulation[static_cast<std::size_t>(k)]);
    result.recordKeys[static_cast<std::size_t>(k)] = drumKey[static_cast<std::size_t>(k)];
  }
  result.kitsFound = kitsFound;
  result.firstKitOnly = kitsFound > 1;
  result.error.clear();
  return result;
}

}  // namespace

SongDrumBankResult buildSongDrumBank(const AkaoBank& sourceBank, const Sequence& sequence,
                                     std::span<const std::uint8_t> image) {
  std::set<std::uint32_t> targets;
  const KitTable kit = readFirstKit(sequence, image, &targets);
  if (!kit.sawDrumOn) {
    SongDrumBankResult result;
    result.bank = std::make_shared<const AkaoBank>(sourceBank);
    result.diagnostics.push_back(
        "song drum bank: the sequence never writes 0xEC DrumOn, so it needs no drum rows; the bank was "
        "copied unchanged");
    return result;
  }
  if (!kit.found) {
    SongDrumBankResult result;
    result.error =
        "song drum bank: the sequence uses 0xEC DrumOn but none of its kit tables lies inside the " +
        dec(image.size()) +
        "-byte image supplied, so the kit's records cannot be read (a flattened PS1 host image was expected)";
    return result;
  }
  return appendKit(sourceBank, kit, static_cast<int>(targets.size()),
                   sequence.offset + kit.target);
}

}  // namespace akseq::play
