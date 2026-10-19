// THE HEX VIEWER'S DATA MODEL, implemented: bytes plus the meaning of every byte.
//
// The contract and the WHY of this module live in `akseq/hexdoc/hex_document.h`; this file is the
// format knowledge. Three principles run through every builder below:
//
//   1. A CLICK MUST ALWAYS GET A SENTENCE. Every byte of every document resolves to either a note
//      (a field, an opcode, an operand, a tag line), a region (a named span such as "track 3
//      stream" or "ARAM"), or an honest "outside every region" explanation. The user's request was
//      an explanation of "what effect/function/note/etc" a clicked hex number is; a dump with empty
//      answers would not meet it.
//
//   2. THE FORMAT'S OWN RELATIVITY IS KEPT, NOT SMOOTHED AWAY. Two offsets in this project are
//      relative and get it wrong quietly when treated as absolute:
//        * AKAO V1 `Event::offset` / `Track::offset` / `Event::target` are indexes into the SEQUENCE,
//          not the program image (the decoder walks `image.subspan(seq.offset, seq.length)`), so
//          image index = seq.offset + event.offset and PSX address = seq.vma + event.offset;
//        * a track pointer entry at sequence-relative p stores a value measured from the END of its
//          own two-byte slot, so the stream start is `p + 2 + readLe16(seq[p])`.
//      Both are computed in one place below and the note's detail spells the arithmetic out, so a
//      reader who is checking the hex sees the rule rather than a number that merely agrees.
//
//   3. A FALLBACK IS A REGION, NOT A PER-BYTE STRING. A 64 KiB ARAM or a whole cartridge has no
//      per-byte meaning to give; those are regions ("ARAM", "cartridge image") whose detail is the
//      honest sentence. Only bytes whose format defines a field get their own note, so a document
//      never allocates 64 KiB of explanation strings to say "unused".
//
//   4. THE PROSE IS LOCALIZED THROUGH THE CATALOG, THE IDENTIFIERS ARE NOT. Titles, details, region
//      names and field names are `hexdoc.*` keys in `locales/en.txt` / `locales/ja.txt` (docs/07);
//      opcode mnemonics, register names (MVOLL, DIR ...), hex spellings, note names (E4) and file
//      format signatures stay as identifiers in both languages. A document is built with the locale
//      that is current when it is built — the shell rebuilds the views on a language change — so
//      `explain()` is a pure read of already-localized text; only its out-of-range and fallback
//      sentences are translated at call time.

#include "akseq/hexdoc/hex_document.h"

#include "akseq/codec/snes/akao_snes_v1.h"  // SpcFile, loadSpc, kSpc* layout, Ff4Song
#include "akseq/codec/snes/akao_snes_v3.h"  // probeFf5Spc, decodeFf5SpcSong, readFf5SampleDirectory
#include "akseq/loc/loc.h"                  // tr / Substitution: the user-visible prose

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <initializer_list>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace akseq::hexdoc {
namespace {

using akseq::codec::akao::Category;
using akseq::codec::akao::Event;
using akseq::codec::akao::Sequence;
using akseq::codec::akao::Track;
using akseq::loc::Substitution;
using akseq::loc::tr;

// --- constants that are format facts, not this file's invention --------------------------------

constexpr std::uint32_t kAkaoHeaderBytes = 0x14;  // signature + id + size + reverb + stamp + mask
constexpr std::uint32_t kAkaoPointerTable = 0x14;
constexpr std::size_t kAkaoPointerEntry = 2;

constexpr std::size_t kSpcHeaderBytes = 0x100;
constexpr std::size_t kSpcSignatureBytes = 27;  // "SNES-SPC700 Sound File Data"
constexpr std::size_t kSpcAramTop = 0x100 + 0x10000;
constexpr std::size_t kSpcDspTop = kSpcAramTop + 0x80;

constexpr std::size_t kINesHeaderBytes = 16;
constexpr std::size_t kINesTrainerBytes = 512;
constexpr std::size_t kINesPrgBankBytes = 16 * 1024;
constexpr std::size_t kINesChrBankBytes = 8 * 1024;

constexpr std::size_t kSnesHeaderBytes = 0x40;
constexpr std::size_t kSnesLoRomHeader = 0x7FC0;
constexpr std::size_t kSnesHiRomHeader = 0xFFC0;
constexpr std::size_t kSnesCopierHeader = 512;

// A FILE FORMAT'S OWN MAGIC IS AN IDENTIFIER, not prose: it is shown byte-for-byte in both
// languages because a translated signature would be a different signature.
const char* const kSpcSignature = "SNES-SPC700 Sound File Data";

// --- text helpers -----------------------------------------------------------------------------
//
// Hex is uppercase and un-padded ("0x1C14") because that is what the user's own examples and the
// rest of the project's reports use; padding is only for columns where alignment is the point.

std::string hex(std::uint64_t value) {
  char buffer[24] = {};
  std::snprintf(buffer, sizeof(buffer), "0x%llX", static_cast<unsigned long long>(value));
  return buffer;
}

std::string hexByte(std::uint8_t value) {
  char buffer[8] = {};
  std::snprintf(buffer, sizeof(buffer), "0x%02X", static_cast<unsigned int>(value));
  return buffer;
}

std::string dec(std::int64_t value) { return std::to_string(value); }
std::string decSize(std::size_t value) { return std::to_string(value); }

std::string quotedHex(std::uint64_t value) {
  // Two operands to one field value: the decimal and the hex a hex viewer shows side by side.
  return std::to_string(static_cast<long long>(value)) + " (" + hex(value) + ")";
}

std::string asciiText(std::span<const std::uint8_t> bytes) {
  std::string text;
  for (const std::uint8_t value : bytes) {
    if (value == 0) break;
    text.push_back((value >= 0x20 && value < 0x7F) ? static_cast<char>(value) : '.');
  }
  while (!text.empty() && (text.back() == ' ' || text.back() == '.')) text.pop_back();
  return text;
}

bool startsWith(std::span<const std::uint8_t> bytes, std::string_view signature) {
  if (bytes.size() < signature.size()) return false;
  for (std::size_t i = 0; i < signature.size(); ++i) {
    if (bytes[i] != static_cast<std::uint8_t>(signature[i])) return false;
  }
  return true;
}

std::uint32_t readLe16(std::span<const std::uint8_t> bytes, std::size_t at) {
  if (at + 2 > bytes.size()) return 0;
  return static_cast<std::uint32_t>(bytes[at]) |
         (static_cast<std::uint32_t>(bytes[at + 1]) << 8);
}

std::uint32_t readLe32(std::span<const std::uint8_t> bytes, std::size_t at) {
  if (at + 4 > bytes.size()) return 0;
  return static_cast<std::uint32_t>(bytes[at]) |
         (static_cast<std::uint32_t>(bytes[at + 1]) << 8) |
         (static_cast<std::uint32_t>(bytes[at + 2]) << 16) |
         (static_cast<std::uint32_t>(bytes[at + 3]) << 24);
}

std::uint8_t byteAt(std::span<const std::uint8_t> bytes, std::size_t at) {
  return at < bytes.size() ? bytes[at] : 0;
}

int digitsForAddress(std::uint32_t baseAddress) { return baseAddress > 0xFFFFFFu ? 8 : 6; }

DocumentInfo makeInfo(std::string kind, std::string title, std::string subtitle) {
  DocumentInfo info;
  info.kind = std::move(kind);
  info.title = std::move(title);
  info.subtitle = std::move(subtitle);
  return info;
}

std::string joinLine(std::string first, std::string second) {
  if (first.empty()) return second;
  if (second.empty()) return first;
  return first + " — " + second;
}

// Join already-localized sentences with exactly one space. The catalog carries sentences without
// leading/trailing spaces (locgen trims values), so the spacing is the code's job.
std::string spaceJoin(std::initializer_list<std::string> sentences) {
  std::string text;
  for (const std::string& sentence : sentences) {
    if (sentence.empty()) continue;
    if (!text.empty()) text += ' ';
    text += sentence;
  }
  return text;
}

// "C4" from the model's key (key = octave * 12 + pitch class). THE OCTAVE AND THE SPELLING MUST MATCH THE
// PIANO ROLL, which is the surface a musician reads the same note on: `piano_roll.cpp` labels a row with
// `"C" + (key / 12 - 1)`, so MIDI 60 is C4 and a key below 12 prints a negative octave (key 4 = "E-1"). Two
// views of one model naming the same note an octave apart was a real defect found in review; the unit test
// and `--selftest-hex` now pin the convention. A NOTE NAME IS AN IDENTIFIER: it is not translated.
std::string noteName(std::int32_t key) {
  static const char* const kPitchNames[12] = {"C",  "C#", "D",  "D#", "E",  "F",
                                              "F#", "G",  "G#", "A",  "A#", "B"};
  if (key < 0) return "?";
  const std::int32_t pitch = key % 12;
  // No separator, exactly like the piano roll's own label: a negative octave must read "E-1", not "E--1".
  return std::string(kPitchNames[pitch]) + dec(key / 12 - 1);
}

// The musical name of a delta, derived from the format's own eleven-length table rather than a
// second copy of the values: index 0..6 are the binary lengths and 7..10 the triplet forms, so the
// names cannot drift from `akao::deltaTimeTable()`. The WORDS are catalog text; the table is not.
const char* lengthNameKey(std::int32_t ticks) {
  static const char* const kKeys[11] = {
      "hexdoc.length.whole",         "hexdoc.length.half",           "hexdoc.length.quarter",
      "hexdoc.length.eighth",        "hexdoc.length.16th",           "hexdoc.length.32nd",
      "hexdoc.length.64th",          "hexdoc.length.quarterTriplet", "hexdoc.length.eighthTriplet",
      "hexdoc.length.16thTriplet",   "hexdoc.length.32ndTriplet"};
  const std::span<const std::uint16_t> table = akseq::codec::akao::deltaTimeTable();
  for (std::size_t i = 0; i < table.size(); ++i) {
    if (static_cast<std::int32_t>(table[i]) == ticks) return kKeys[i];
  }
  return nullptr;
}

std::string lengthName(std::int32_t ticks) {
  if (const char* key = lengthNameKey(ticks)) return tr(key);
  return std::string();
}

std::string lengthText(std::int32_t ticks) {
  if (const char* key = lengthNameKey(ticks)) {
    return tr("hexdoc.length.withTicks", {{"name", tr(key)}, {"ticks", dec(ticks)}});
  }
  return tr("hexdoc.length.ticksOnly", {{"ticks", dec(ticks)}});
}

std::string noteText(std::int32_t key, std::int32_t deltaTime) {
  return tr("hexdoc.noteText", {{"note", noteName(key)}, {"length", lengthText(deltaTime)}});
}

ExplanationField makeField(std::string name, std::string value, std::string detail = {}) {
  ExplanationField field;
  field.name = std::move(name);
  field.value = std::move(value);
  field.detail = std::move(detail);
  return field;
}

std::string sizeText(std::size_t size) {
  return tr("hexdoc.sizeBytes", {{"count", decSize(size)}});
}

std::string emptyText() { return tr("hexdoc.emptyValue"); }

// AKAO `Category` as the pane's own label. The enum's names ("Note") are prose on screen; the enum
// itself is not shown anywhere.
std::string categoryLabel(Category category) {
  switch (category) {
    case Category::Note: return tr("hexdoc.category.note");
    case Category::Tie: return tr("hexdoc.category.tie");
    case Category::Rest: return tr("hexdoc.category.rest");
    case Category::Control: return tr("hexdoc.category.control");
    case Category::Loop: return tr("hexdoc.category.loop");
    case Category::Jump: return tr("hexdoc.category.jump");
    case Category::End: return tr("hexdoc.category.end");
    case Category::Tempo: return tr("hexdoc.category.tempo");
    case Category::Meter: return tr("hexdoc.category.meter");
    case Category::Unknown: return tr("hexdoc.category.unknown");
  }
  return tr("hexdoc.category.unknown");
}

// --- AKAO event knowledge ---------------------------------------------------------------------
//
// The opcode table itself is `opcodeInfo`, asked rather than remembered (that accessor exists
// because a converter once got thirteen opcodes wrong from a copied table). What is not in the
// table is the OPERAND's meaning, which is per-command and is what these functions carry.

bool isBranchOpcode(std::uint8_t opcode) {
  // The four opcodes whose trailing two bytes are a signed 16-bit offset measured from the end of
  // the instruction (akao_seq.cpp, the `case 0xEE`/`0xEF`/`0xF0`/`0xF1` site and `measureCoverage`).
  return opcode == 0xEE || opcode == 0xEF || opcode == 0xF0 || opcode == 0xF1;
}

std::string eventTitle(int trackNumber, const Event& event, const Sequence& sequence) {
  switch (event.category) {
    case Category::Note:
      return tr("hexdoc.title.note", {{"track", dec(trackNumber)},
                                      {"tick", dec(event.tick)},
                                      {"note", noteText(event.key, event.deltaTime)}});
    case Category::Tie:
      return tr("hexdoc.title.tie", {{"track", dec(trackNumber)},
                                     {"tick", dec(event.tick)},
                                     {"length", lengthText(event.deltaTime)}});
    case Category::Rest:
      return tr("hexdoc.title.rest", {{"track", dec(trackNumber)},
                                      {"tick", dec(event.tick)},
                                      {"length", lengthText(event.deltaTime)}});
    case Category::Control:
    case Category::Loop:
    case Category::Jump:
    case Category::End:
    case Category::Tempo:
    case Category::Meter:
    case Category::Unknown:
      break;
  }
  std::string text = tr("hexdoc.title.event", {{"track", dec(trackNumber)},
                                               {"tick", dec(event.tick)},
                                               {"mnemonic", event.mnemonic}});
  if (isBranchOpcode(event.opcode)) {
    if (event.opcode == 0xF0 || event.opcode == 0xF1) {
      text = tr("hexdoc.title.branchCount", {{"base", text}, {"count", dec(event.raw[0])}});
    }
    text = tr("hexdoc.title.branch", {{"base", text},
                                      {"target", hex(event.target)},
                                      {"address", hex(sequence.vma + event.target)}});
  } else if (event.operandBytes >= 1) {
    // The English appends " N" and, only for a wider operand whose signed reading differs, the
    // signed value in parentheses; the catalog templates keep that order so a translation can
    // move the clauses freely.
    if (event.operandBytes >= 2 && event.signedOperand != event.operand) {
      text = tr("hexdoc.title.eventOperandSigned",
                {{"base", text},
                 {"operand", dec(event.operand)},
                 {"signed", dec(event.signedOperand)}});
    } else {
      text = tr("hexdoc.title.eventOperand",
                {{"base", text}, {"operand", dec(event.operand)}});
    }
  }
  return text;
}

std::string branchRule(const Sequence& sequence, const Event& event) {
  const std::uint32_t after =
      event.offset + 1u + static_cast<std::uint32_t>(event.operandBytes);
  const std::string rule = tr("hexdoc.branch.rule", {{"after", hex(after)},
                                                     {"offset", dec(event.signedOperand)},
                                                     {"target", hex(event.target)},
                                                     {"address", hex(sequence.vma + event.target)}});
  const char* variant = "hexdoc.branch.unconditional";
  if (event.opcode == 0xEF) variant = "hexdoc.branch.conditional";
  if (event.opcode == 0xF0) variant = "hexdoc.branch.loopBranch";
  if (event.opcode == 0xF1) variant = "hexdoc.branch.loopBreak";
  return rule + " " + tr(variant);
}

std::string eventDetail(const Event& event) {
  switch (event.opcode) {
    case 0xA0: return tr("hexdoc.detail.end");
    case 0xA1: return tr("hexdoc.detail.programChange");
    case 0xA2: return tr("hexdoc.detail.nextNoteLength");
    case 0xA3: return tr("hexdoc.detail.volume");
    case 0xA4: return tr("hexdoc.detail.pitchSlide");
    case 0xA5: return tr("hexdoc.detail.octave");
    case 0xA6: return tr("hexdoc.detail.octaveUp");
    case 0xA7: return tr("hexdoc.detail.octaveDown");
    case 0xA8: return tr("hexdoc.detail.expression");
    case 0xAA: return tr("hexdoc.detail.pan");
    case 0xB3: return tr("hexdoc.detail.resetAdsr");
    case 0xC2: return tr("hexdoc.detail.reverbOn");
    case 0xC3: return tr("hexdoc.detail.reverbOff");
    case 0xC8: return tr("hexdoc.detail.loopStart");
    case 0xC9: return tr("hexdoc.detail.loopUntil");
    case 0xCA: return tr("hexdoc.detail.loopAgain");
    case 0xCC: return tr("hexdoc.detail.slurOn");
    case 0xCD: return tr("hexdoc.detail.slurOff");
    case 0xD0: return tr("hexdoc.detail.legatoOn");
    case 0xD1: return tr("hexdoc.detail.legatoOff");
    case 0xE8: return tr("hexdoc.detail.tempo");
    case 0xEA: return tr("hexdoc.detail.reverbDepth");
    case 0xEC: return tr("hexdoc.detail.drumOn");
    case 0xED: return tr("hexdoc.detail.drumOff");
    case 0xEE:
    case 0xEF:
    case 0xF0:
    case 0xF1:
      return std::string();  // the branch rule needs the sequence; filled in by the caller
    case 0xF2: return tr("hexdoc.detail.programChangeNoAttack");
    case 0xFD: return tr("hexdoc.detail.timeSignature");
    case 0xFE: return tr("hexdoc.detail.measure");
    default: break;
  }
  switch (event.category) {
    case Category::Note:
      return "";
    case Category::Tie:
      return tr("hexdoc.detail.tie");
    case Category::Rest:
      return tr("hexdoc.detail.rest");
    case Category::Control:
      return tr("hexdoc.detail.control",
                {{"mnemonic", event.mnemonic}, {"operands", dec(event.operandBytes)}});
    case Category::Loop:
      return tr("hexdoc.detail.loop", {{"mnemonic", event.mnemonic}});
    case Category::Jump:
      return tr("hexdoc.detail.jump", {{"mnemonic", event.mnemonic}});
    case Category::End:
      return tr("hexdoc.detail.endShort");
    case Category::Tempo:
      return tr("hexdoc.detail.tempoCommand", {{"mnemonic", event.mnemonic}});
    case Category::Meter:
      return tr("hexdoc.detail.meter", {{"mnemonic", event.mnemonic}});
    case Category::Unknown:
      return tr("hexdoc.detail.unknown");
  }
  return tr("hexdoc.detail.event");
}

std::vector<ExplanationField> eventFields(const Event& event, const Sequence& sequence) {
  std::vector<ExplanationField> fields;
  fields.push_back(makeField(tr("hexdoc.field.category"), categoryLabel(event.category)));
  fields.push_back(makeField(tr("hexdoc.field.opcode"), hexByte(event.opcode)));
  fields.push_back(makeField(tr("hexdoc.field.sequenceOffset"), hex(event.offset)));
  fields.push_back(makeField(tr("hexdoc.field.tick"), dec(event.tick)));
  if (event.category == Category::Note || event.category == Category::Tie ||
      event.category == Category::Rest) {
    if (event.category == Category::Note) {
      fields.push_back(makeField(tr("hexdoc.field.key"), dec(event.key)));
    }
    fields.push_back(makeField(tr("hexdoc.field.length"), lengthText(event.deltaTime)));
    if (event.category != Category::Rest) {
      fields.push_back(makeField(tr("hexdoc.field.soundingTicks"), dec(event.duration)));
    }
    return fields;
  }
  if (event.operandBytes >= 1) {
    fields.push_back(makeField(tr("hexdoc.field.operand"), quotedHex(static_cast<std::uint64_t>(
                                                                static_cast<std::uint32_t>(event.operand)))));
    if (event.operandBytes >= 2 && event.signedOperand != event.operand) {
      fields.push_back(makeField(tr("hexdoc.field.signedOperand"), dec(event.signedOperand)));
    }
    fields.push_back(makeField(tr("hexdoc.field.operandBytes"), dec(event.operandBytes)));
  }
  if (isBranchOpcode(event.opcode)) {
    fields.push_back(makeField(tr("hexdoc.field.targetSequence"), hex(event.target)));
    fields.push_back(makeField(tr("hexdoc.field.targetAddress"), hex(sequence.vma + event.target)));
  }
  return fields;
}

// The detail of an AKAO note byte: the format rule, plus what the *written* delta is when an
// earlier 0xA2/0xDC changed it away from what this byte alone encodes.
std::string noteDetail(const Event& event) {
  const std::span<const std::uint16_t> table = akseq::codec::akao::deltaTimeTable();
  const std::int32_t fromByte =
      static_cast<std::int32_t>(table[static_cast<std::size_t>(event.opcode % 11)]);
  const std::string rule = tr("hexdoc.note.rule", {{"opcode", hexByte(event.opcode)},
                                                   {"class", dec(static_cast<std::int32_t>(event.opcode) / 11)},
                                                   {"index", dec(static_cast<std::int32_t>(event.opcode) % 11)},
                                                   {"length", lengthText(fromByte)}});
  const std::string overridden =
      event.deltaTime == fromByte
          ? std::string()
          : tr("hexdoc.note.overridden", {{"length", lengthText(event.deltaTime)}});
  if (event.category == Category::Note) {
    return spaceJoin({rule, overridden,
                      tr("hexdoc.note.sounding",
                         {{"duration", dec(event.duration)}, {"key", dec(event.key)}})});
  }
  if (event.category == Category::Tie) {
    return spaceJoin({tr("hexdoc.note.tie"), rule, overridden});
  }
  return spaceJoin({tr("hexdoc.note.rest"), rule, overridden});
}

// The detail of one AKAO operand byte.
std::string operandDetail(const Event& event, std::uint8_t index, const Sequence& sequence) {
  const std::uint8_t count = event.operandBytes;
  if (isBranchOpcode(event.opcode)) {
    if ((event.opcode == 0xF0 || event.opcode == 0xF1) && index == 0) {
      return tr("hexdoc.operand.loopCount");
    }
    return branchRule(sequence, event);
  }
  const char* widthKey = "hexdoc.operand.width1";
  if (count == 2) widthKey = "hexdoc.operand.width2";
  if (count >= 3) widthKey = "hexdoc.operand.width3";
  return tr("hexdoc.operand.detail", {{"index", dec(index + 1)},
                                      {"count", dec(count)},
                                      {"mnemonic", event.mnemonic},
                                      {"width", tr(widthKey)}});
}

// --- S-DSP register map and the SNES cartridge header's own words -------------------------------
//
// The S-DSP register NAMES (MVOLL, DIR, ...) and the model IDs are identifiers and are shown
// unchanged in both languages; only the sentences ABOUT them are catalog text.
const char* dspRegisterName(int reg) noexcept {
  static const char* const kVoices[10] = {"VOL L",  "VOL R", "PITCH L", "PITCH H", "SRCN",
                                          "ADSR1",  "ADSR2", "GAIN",    "ENVX",    "OUTX"};
  static const char* const kMain[8] = {"MVOLL", "MVOLR", "EVOLL", "EVOLR",
                                       "KON",   "KOFF",  "FLG",   "ENDX"};
  static const char* const kCtrl[8] = {"EFB", nullptr, "PMON", "NON",
                                       "EON", "DIR",   "ESA",  "EDL"};
  const int offset = reg & 0x0F;
  const int block = reg >> 4;
  if (offset <= 9) return kVoices[offset];
  if (offset == 0x0F) return "FIR tap";
  if (offset == 0x0C) return kMain[block];
  if (offset == 0x0D) return kCtrl[block];
  return nullptr;
}

std::string dspRegisterDetail(int reg) {
  const int offset = reg & 0x0F;
  const int block = reg >> 4;
  if (offset == 0) return tr("hexdoc.dsp.detail.volL");
  if (offset == 1) return tr("hexdoc.dsp.detail.volR");
  if (offset == 2) return tr("hexdoc.dsp.detail.pitchL");
  if (offset == 3) return tr("hexdoc.dsp.detail.pitchH");
  if (offset == 4) return tr("hexdoc.dsp.detail.srcn");
  if (offset == 5) return tr("hexdoc.dsp.detail.adsr1");
  if (offset == 6) return tr("hexdoc.dsp.detail.adsr2");
  if (offset == 7) return tr("hexdoc.dsp.detail.gain");
  if (offset == 8) return tr("hexdoc.dsp.detail.envx");
  if (offset == 9) return tr("hexdoc.dsp.detail.outx");
  if (offset == 0x0F) return tr("hexdoc.dsp.detail.fir");
  if (offset == 0x0C) {
    switch (block) {
      case 0: return tr("hexdoc.dsp.detail.mvoll");
      case 1: return tr("hexdoc.dsp.detail.mvolr");
      case 2: return tr("hexdoc.dsp.detail.evoll");
      case 3: return tr("hexdoc.dsp.detail.evolr");
      case 4: return tr("hexdoc.dsp.detail.kon");
      case 5: return tr("hexdoc.dsp.detail.koff");
      case 6: return tr("hexdoc.dsp.detail.flg");
      default: return tr("hexdoc.dsp.detail.endx");
    }
  }
  if (offset == 0x0D) {
    switch (block) {
      case 0: return tr("hexdoc.dsp.detail.efb");
      case 2: return tr("hexdoc.dsp.detail.pmon");
      case 3: return tr("hexdoc.dsp.detail.non");
      case 4: return tr("hexdoc.dsp.detail.eon");
      case 5: return tr("hexdoc.dsp.detail.dir");
      case 6: return tr("hexdoc.dsp.detail.esa");
      case 7: return tr("hexdoc.dsp.detail.edl");
      default: return tr("hexdoc.dsp.detail.unusedGlobal");
    }
  }
  return tr("hexdoc.dsp.detail.unused");
}

struct SnesHeaderLocation {
  bool found = false;
  bool hiRom = false;
  std::size_t headerOffset = 0;
  std::size_t copierSkip = 0;
};

bool isSnesMapMode(std::uint8_t mode) {
  // The map-mode byte values a real internal header uses (LoROM/HiROM, with and without the
  // extra-RAM/fast variants). Anything else means the 0x7FC0/0xFFC0 window is not a header.
  switch (mode) {
    case 0x20:
    case 0x21:
    case 0x22:
    case 0x23:
    case 0x25:
    case 0x30:
    case 0x35:
      return true;
    default:
      return false;
  }
}

bool snesHeaderValid(std::span<const std::uint8_t> rom, std::size_t headerOffset) {
  if (headerOffset + kSnesHeaderBytes > rom.size()) return false;
  if (!isSnesMapMode(byteAt(rom, headerOffset + 0x15))) return false;
  const std::uint32_t complement = readLe16(rom, headerOffset + 0x1C);
  const std::uint32_t checksum = readLe16(rom, headerOffset + 0x1E);
  return ((complement + checksum) & 0xFFFFu) == 0xFFFFu;
}

SnesHeaderLocation locateSnesHeader(std::span<const std::uint8_t> rom) {
  SnesHeaderLocation out;
  out.copierSkip = (rom.size() % 0x8000u == kSnesCopierHeader) ? kSnesCopierHeader : 0;
  if (snesHeaderValid(rom, out.copierSkip + kSnesLoRomHeader)) {
    out.found = true;
    out.headerOffset = out.copierSkip + kSnesLoRomHeader;
    return out;
  }
  if (snesHeaderValid(rom, out.copierSkip + kSnesHiRomHeader)) {
    out.found = true;
    out.hiRom = true;
    out.headerOffset = out.copierSkip + kSnesHiRomHeader;
    return out;
  }
  return out;
}

// The SNES header's size code: a power of two in KiB (0x08 = 256 KiB, 0x0A = 1 MiB). The table is
// the hardware's own; a code outside it is described rather than guessed at.
std::string snesRomSizeText(std::uint8_t code) {
  if (code >= 0x07 && code <= 0x0D) {
    const std::uint32_t kib = 1u << code;
    if (kib >= 1024) {
      return tr("hexdoc.snes.romSize.mib",
                {{"mib", dec(kib / 1024)}, {"code", hexByte(code)}});
    }
    return tr("hexdoc.snes.romSize.kib", {{"kib", dec(kib)}, {"code", hexByte(code)}});
  }
  return tr("hexdoc.snes.romSize.unknown", {{"code", hexByte(code)}});
}

std::string snesSramSizeText(std::uint8_t code) {
  if (code == 0) return tr("hexdoc.snes.sram.none");
  if (code <= 0x0A) {
    return tr("hexdoc.snes.sram.kib", {{"kib", dec(1ull << code)}, {"code", hexByte(code)}});
  }
  return tr("hexdoc.snes.sram.unknown", {{"code", hexByte(code)}});
}

std::string snesRegionText(std::uint8_t code) {
  static const char* const kRegionKeys[16] = {
      "hexdoc.snes.region.japan",     "hexdoc.snes.region.usa",      "hexdoc.snes.region.europe",
      "hexdoc.snes.region.sweden",    "hexdoc.snes.region.finland",  "hexdoc.snes.region.denmark",
      "hexdoc.snes.region.france",    "hexdoc.snes.region.netherlands",
      "hexdoc.snes.region.norway",    "hexdoc.snes.region.poland",   "hexdoc.snes.region.germany",
      "hexdoc.snes.region.italy",     "hexdoc.snes.region.china",    "hexdoc.snes.region.indonesia",
      "hexdoc.snes.region.korea",     "hexdoc.snes.region.international"};
  const std::string name =
      code < 16 ? tr(kRegionKeys[code]) : tr("hexdoc.snes.region.unknown");
  const std::string timing =
      (code & 0x01) != 0 ? tr("hexdoc.snes.timing.pal") : tr("hexdoc.snes.timing.ntsc");
  return tr("hexdoc.snes.region.line", {{"name", name}, {"code", hexByte(code)},
                                        {"timing", timing}});
}

std::string cartridgeTypeText(std::uint8_t code) {
  if (code == 0) return tr("hexdoc.cart.romOnly");
  if (code == 0x02) return tr("hexdoc.cart.romSram");
  if (code == 0x03) return tr("hexdoc.cart.romSramCoprocessor");
  if (code == 0x05) return tr("hexdoc.cart.romRamCoprocessor");
  return tr("hexdoc.cart.unknown", {{"code", hexByte(code)}});
}

}  // namespace

// ============================================================================
// class plumbing
// ============================================================================
//
// Out-of-line and explicitly defaulted: the contract declares them, so a future change to the
// member set cannot silently change the ABI of every caller (the widget stores documents by
// value) without this file recompiling.

HexDocument::HexDocument() = default;
HexDocument::HexDocument(const HexDocument&) = default;
HexDocument& HexDocument::operator=(const HexDocument&) = default;
HexDocument::HexDocument(HexDocument&&) noexcept = default;
HexDocument& HexDocument::operator=(HexDocument&&) noexcept = default;
HexDocument::~HexDocument() = default;

void HexDocument::setInfo(DocumentInfo info) { info_ = std::move(info); }

void HexDocument::setBytes(std::vector<std::uint8_t> bytes) { bytes_ = std::move(bytes); }

void HexDocument::addRegion(Region region) { regions_.push_back(std::move(region)); }

void HexDocument::addNote(Note note) { notes_.push_back(std::move(note)); }

void HexDocument::addTimelineTrack(std::vector<TimedEvent> events) {
  timelines_.push_back(std::move(events));
}

// Sort and validate, so no builder can ship a note for a byte that does not exist or a timeline
// that is out of order. Regions are NOT sorted: `regionAt`'s rule is "greatest begin, last added
// among equals", which is exactly insertion order plus nesting, and sorting would change the
// "last added among equals" answer.
void HexDocument::finish() {
  std::stable_sort(notes_.begin(), notes_.end(),
                   [](const Note& left, const Note& right) { return left.offset < right.offset; });
  std::erase_if(notes_, [this](const Note& note) { return note.offset >= bytes_.size(); });

  const std::uint32_t documentSize = static_cast<std::uint32_t>(
      std::min<std::size_t>(bytes_.size(), static_cast<std::size_t>(0xFFFFFFFFu)));
  for (Region& region : regions_) {
    if (region.end > documentSize) region.end = documentSize;
    if (region.begin > region.end) region.begin = region.end;
  }
  std::erase_if(regions_, [](const Region& region) { return region.begin >= region.end; });

  bool hasTimeline = false;
  for (std::vector<TimedEvent>& timeline : timelines_) {
    std::stable_sort(timeline.begin(), timeline.end(),
                     [](const TimedEvent& left, const TimedEvent& right) {
                       return left.tick < right.tick;
                     });
    for (TimedEvent& span : timeline) {
      if (span.end > documentSize) span.end = documentSize;
      if (span.begin > span.end) span.begin = span.end;
    }
    std::erase_if(timeline, [](const TimedEvent& span) { return span.begin >= span.end; });
    if (!timeline.empty()) hasTimeline = true;
  }
  info_.hasTimeline = hasTimeline;
  if (info_.addressDigits <= 0) info_.addressDigits = 6;
}

// ============================================================================
// reading
// ============================================================================

bool HexDocument::empty() const noexcept { return bytes_.empty(); }

const DocumentInfo& HexDocument::info() const noexcept { return info_; }

const std::vector<std::uint8_t>& HexDocument::bytes() const noexcept { return bytes_; }

std::uint32_t HexDocument::baseAddress() const noexcept { return info_.baseAddress; }

const std::vector<Region>& HexDocument::regions() const noexcept { return regions_; }

std::size_t HexDocument::noteCount() const noexcept { return notes_.size(); }

const Region* HexDocument::regionAt(std::uint64_t offset) const noexcept {
  const Region* best = nullptr;
  for (const Region& region : regions_) {
    if (offset < region.begin || offset >= region.end) continue;
    // GREATEST begin wins (the most specific span); among equal begins the last added wins,
    // because `>=` lets a later region replace an earlier one at the same nesting depth.
    if (best == nullptr || region.begin >= best->begin) best = &region;
  }
  return best;
}

ByteRole HexDocument::roleAt(std::uint64_t offset) const noexcept {
  if (offset >= bytes_.size()) return ByteRole::Unknown;
  const auto found = std::lower_bound(notes_.begin(), notes_.end(), offset,
                                      [](const Note& note, std::uint64_t wanted) {
                                        return note.offset < wanted;
                                      });
  if (found != notes_.end() && found->offset == offset) return found->role;
  if (const Region* region = regionAt(offset)) return region->role;
  return ByteRole::Unknown;
}

std::uint32_t HexDocument::addressAt(std::uint64_t offset) const noexcept {
  if (offset < bytes_.size()) {
    const auto found = std::lower_bound(notes_.begin(), notes_.end(), offset,
                                        [](const Note& note, std::uint64_t wanted) {
                                          return note.offset < wanted;
                                        });
    if (found != notes_.end() && found->offset == offset) return found->address;
    if (const Region* region = regionAt(offset)) {
      // Region.address is the address of the region's FIRST byte (Region's own contract), so the
      // byte inside it is the base plus the distance from the region's begin. Returning the
      // region's first address for a later byte would name the wrong ARAM page for the user.
      return static_cast<std::uint32_t>(region->address + (offset - region->begin));
    }
  }
  const std::uint64_t address = static_cast<std::uint64_t>(info_.baseAddress) + offset;
  return static_cast<std::uint32_t>(std::min<std::uint64_t>(address, 0xFFFFFFFFu));
}

// The click answer. A NOTE and a REGION carry text that was localized when the document was built;
// the out-of-range and "nothing describes this byte" sentences are translated here, so they follow
// the locale that is current at the click rather than the one the shell happened to build under.
ByteExplanation HexDocument::explain(std::uint64_t offset) const {
  ByteExplanation out;
  if (offset >= bytes_.size()) {
    out.offset = static_cast<std::uint32_t>(std::min<std::uint64_t>(offset, 0xFFFFFFFFu));
    out.address = addressAt(offset);
    out.role = ByteRole::Unknown;
    out.title = tr("hexdoc.explain.outOfRange.title",
                   {{"offset", hex(offset)}, {"size", sizeText(bytes_.size())}});
    out.detail = tr("hexdoc.explain.outOfRange.detail");
    return out;
  }

  out.offset = static_cast<std::uint32_t>(offset);
  out.address = addressAt(offset);
  const auto found = std::lower_bound(notes_.begin(), notes_.end(), offset,
                                      [](const Note& note, std::uint64_t wanted) {
                                        return note.offset < wanted;
                                      });
  const Note* note = found != notes_.end() && found->offset == offset ? &*found : nullptr;
  const Region* region = regionAt(offset);
  out.role = note != nullptr ? note->role : (region != nullptr ? region->role : ByteRole::Unknown);
  const std::string noAnnotation = tr("hexdoc.explain.noAnnotation");
  if (note != nullptr) {
    out.fields = note->fields;
    out.track = note->track;
    out.tick = note->tick;
    out.title = hex(out.address) + ": " + note->title;
    out.detail = note->detail;
  } else if (region != nullptr) {
    out.title = hex(out.address) + ": " + region->name;
    out.detail = region->detail;
  } else {
    out.title = hex(out.address) + ": " + noAnnotation;
    out.detail = tr("hexdoc.explain.noRegion.detail");
  }
  if (out.title.empty()) out.title = hex(out.address) + ": " + noAnnotation;
  if (out.detail.empty()) out.detail = tr("hexdoc.explain.noMeaning");
  return out;
}

std::vector<LiveSpan> HexDocument::spansAtTick(std::int32_t tick) const {
  std::vector<LiveSpan> spans;
  if (!info_.hasTimeline) return spans;
  for (std::size_t track = 0; track < timelines_.size(); ++track) {
    const std::vector<TimedEvent>& timeline = timelines_[track];
    if (timeline.empty()) continue;
    // The last event whose tick is at or before T: that is the event the stream is executing at
    // T. `upper_bound` on tick gives the first event AFTER T, so the one before it is the answer.
    const auto after = std::upper_bound(
        timeline.begin(), timeline.end(), tick,
        [](std::int32_t wanted, const TimedEvent& event) { return wanted < event.tick; });
    if (after == timeline.begin()) continue;  // the track has not started at T
    const TimedEvent& event = *(after - 1);
    if (event.begin >= event.end) continue;
    LiveSpan span;
    span.begin = event.begin;
    span.end = event.end;
    span.track = static_cast<int>(track);
    spans.push_back(span);
  }
  return spans;
}

// ============================================================================
// 1. AKAO VERSION_1_0 sequence image
// ============================================================================

HexDocument HexDocument::sequenceImage(const Sequence& seq, std::span<const std::uint8_t> image,
                                       std::string title, std::string subtitle) {
  HexDocument document;
  if (image.empty()) {
    document.setInfo(makeInfo("sequence-image", std::move(title),
                              joinLine(std::move(subtitle), tr("hexdoc.seq.empty"))));
    return document;
  }
  if (seq.offset >= image.size()) {
    document.setInfo(makeInfo(
        "sequence-image", std::move(title),
        joinLine(std::move(subtitle),
                 tr("hexdoc.seq.pastEnd",
                    {{"offset", hex(seq.offset)}, {"size", sizeText(image.size())}}))));
    return document;
  }

  document.setBytes(std::vector<std::uint8_t>(image.begin(), image.end()));

  // THE DOCUMENT IS THE WHOLE IMAGE, whose byte 0 has address `seq.vma - seq.offset`: this is the
  // formula the header's contract states, and it is why the base is not simply seq.vma. A PS-X EXE
  // text image is loaded at its VMA; the AKAO header sits seq.offset bytes into it, so offset 0 of
  // the document is that many address units below the sequence's own address.
  const std::uint32_t baseAddress = seq.vma >= seq.offset ? seq.vma - seq.offset : 0;
  DocumentInfo info;
  info.title = std::move(title);
  info.subtitle = std::move(subtitle);
  info.kind = "sequence-image";
  info.baseAddress = baseAddress;
  info.addressDigits = digitsForAddress(baseAddress);
  info.hasTimeline = !seq.tracks.empty();
  document.setInfo(std::move(info));

  auto add = [&document](std::uint32_t offset, std::uint32_t address, ByteRole role,
                         std::string noteTitle, std::string detail,
                         std::vector<ExplanationField> fields = {}, int track = -1,
                         std::int32_t tick = -1) {
    HexDocument::Note note;
    note.offset = offset;
    note.address = address;
    note.role = role;
    note.title = std::move(noteTitle);
    note.detail = std::move(detail);
    note.fields = std::move(fields);
    note.track = track;
    note.tick = tick;
    document.addNote(std::move(note));
  };
  auto region = [&document](std::uint32_t begin, std::uint32_t end, std::uint32_t address,
                            ByteRole role, std::string name, std::string detail) {
    Region span;
    span.begin = begin;
    span.end = end;
    span.address = address;
    span.role = role;
    span.name = std::move(name);
    span.detail = std::move(detail);
    document.addRegion(std::move(span));
  };

  const std::uint32_t imageSize = static_cast<std::uint32_t>(image.size());
  const std::size_t sequenceAvailable = image.size() - seq.offset;
  const std::size_t length = std::min<std::size_t>(seq.length, sequenceAvailable);
  const auto lengthU = static_cast<std::uint32_t>(length);

  // One base region for everything, so a byte outside the sequence still has a name rather than a
  // bare "no annotation": the player's program text is real data, just not AKAO structure.
  region(0, imageSize, baseAddress, ByteRole::Unknown, tr("hexdoc.region.programImage"),
         tr("hexdoc.region.programImage.detail", {{"offset", hex(seq.offset)}}));

  const std::uint8_t* sequenceBytes = image.data() + seq.offset;
  const std::span<const std::uint8_t> sequence(sequenceBytes, length);

  std::vector<bool> claimed(length, false);

  // --- header, byte by byte ----------------------------------------------------------------
  const std::uint32_t headerBytes = std::min<std::uint32_t>(kAkaoHeaderBytes, lengthU);
  if (headerBytes > 0) {
    region(static_cast<std::uint32_t>(seq.offset), static_cast<std::uint32_t>(seq.offset) + headerBytes,
           seq.vma, ByteRole::Header, tr("hexdoc.region.akaoHeader"),
           tr("hexdoc.region.akaoHeader.detail"));
  }

  const std::uint32_t id = readLe16(sequence, 0x04);
  const std::uint32_t declaredSize = readLe16(sequence, 0x06);
  const std::uint32_t declaredLength = 0x10u + declaredSize;
  const std::uint32_t reverb = readLe16(sequence, 0x08);
  const std::uint32_t trackBits = readLe32(sequence, kAkaoHeaderBytes - 4);
  const std::string stamp = akseq::codec::akao::timestampText(seq);
  const int trackCount = static_cast<int>(seq.tracks.size());

  for (std::uint32_t at = 0; at < headerBytes; ++at) {
    const std::uint32_t imageOffset = static_cast<std::uint32_t>(seq.offset) + at;
    const std::uint32_t address = seq.vma + at;
    const std::uint8_t value = byteAt(sequence, at);
    claimed[at] = true;
    if (at < 0x04) {
      const char letter = static_cast<char>(value);
      add(imageOffset, address, ByteRole::Header,
          tr("hexdoc.header.signature", {{"index", dec(at + 1)},
                                         {"letter", std::string(1, letter)},
                                         {"hex", hexByte(value)}}),
          tr("hexdoc.header.signature.detail"),
          {makeField(tr("hexdoc.field.field"), tr("hexdoc.value.signature")),
           makeField(tr("hexdoc.field.value"), hexByte(value))});
    } else if (at < 0x06) {
      add(imageOffset, address, ByteRole::Header,
          tr("hexdoc.header.id",
             {{"index", dec(at - 3)}, {"hex", hexByte(value)}, {"id", dec(id)}}),
          tr("hexdoc.header.id.detail"),
          {makeField(tr("hexdoc.field.sequenceId"), dec(id))});
    } else if (at < 0x08) {
      add(imageOffset, address, ByteRole::Header,
          tr("hexdoc.header.size",
             {{"index", dec(at - 5)}, {"hex", hexByte(value)}, {"length", hex(declaredLength)}}),
          tr("hexdoc.header.size.detail"),
          {makeField(tr("hexdoc.field.size"), dec(declaredSize)),
           makeField(tr("hexdoc.field.length"), hex(declaredLength))});
    } else if (at < 0x0A) {
      add(imageOffset, address, ByteRole::Header,
          tr("hexdoc.header.reverb",
             {{"index", dec(at - 7)}, {"hex", hexByte(value)}, {"type", dec(reverb)}}),
          tr("hexdoc.header.reverb.detail"),
          {makeField(tr("hexdoc.field.reverbType"), dec(reverb))});
    } else if (at < 0x10) {
      add(imageOffset, address, ByteRole::Header,
          tr("hexdoc.header.timestamp", {{"index", dec(at - 9)}, {"hex", hexByte(value)}}),
          tr("hexdoc.header.timestamp.detail", {{"stamp", stamp}}),
          {makeField(tr("hexdoc.field.timestamp"), stamp)});
    } else {
      add(imageOffset, address, ByteRole::Header,
          tr("hexdoc.header.trackBits", {{"index", dec(at - 15)}, {"hex", hexByte(value)}}),
          tr("hexdoc.header.trackBits.detail",
             {{"bits", dec(trackBits)},
              {"bitsHex", hex(trackBits)},
              {"tracks", dec(trackCount)}}),
          {makeField(tr("hexdoc.field.trackBits"), hex(trackBits)),
           makeField(tr("hexdoc.field.tracks"), dec(trackCount))});
    }
  }

  // --- track pointer table ----------------------------------------------------------------
  const std::size_t pointerEntries = seq.tracks.size();
  const std::size_t pointerBytes = std::min<std::size_t>(
      pointerEntries * kAkaoPointerEntry, length > kAkaoPointerTable ? length - kAkaoPointerTable : 0);
  if (pointerBytes > 0) {
    region(static_cast<std::uint32_t>(seq.offset + kAkaoPointerTable),
           static_cast<std::uint32_t>(seq.offset + kAkaoPointerTable + pointerBytes), seq.vma + kAkaoPointerTable,
           ByteRole::PointerTable, tr("hexdoc.region.pointerTable"),
           tr("hexdoc.region.pointerTable.detail"));
  }
  for (std::size_t trackIndex = 0; trackIndex < pointerEntries; ++trackIndex) {
    const std::uint32_t slot = static_cast<std::uint32_t>(kAkaoPointerTable +
                                                          trackIndex * kAkaoPointerEntry);
    const std::uint32_t stored = readLe16(sequence, slot);
    const std::uint32_t destination = slot + 2u + stored;
    for (std::uint32_t within = 0; within < kAkaoPointerEntry; ++within) {
      const std::uint32_t relative = slot + within;
      if (relative >= length) break;
      claimed[relative] = true;
      const std::uint8_t value = byteAt(sequence, relative);
      add(static_cast<std::uint32_t>(seq.offset) + relative, seq.vma + relative, ByteRole::PointerTable,
          tr("hexdoc.title.pointer",
             {{"track", dec(trackIndex + 1)},
              {"half", tr(within == 0 ? "hexdoc.pointer.low" : "hexdoc.pointer.high")},
              {"value", hexByte(value)},
              {"destination", hex(destination)}}),
          tr("hexdoc.pointer.detail",
             {{"slot", hex(slot)},
              {"stored", hex(stored)},
              {"destination", hex(destination)},
              {"imageOffset", hex(static_cast<std::uint32_t>(seq.offset) + destination)},
              {"address", hex(seq.vma + destination)}}),
          {makeField(tr("hexdoc.field.track"), dec(trackIndex + 1)),
           makeField(tr("hexdoc.field.storedOffset"), hex(stored)),
           makeField(tr("hexdoc.field.streamStartsAt"), hex(destination)),
           makeField(tr("hexdoc.field.address"), hex(seq.vma + destination))});
    }
  }

  // --- every decoded event, byte by byte ---------------------------------------------------
  std::vector<std::vector<HexDocument::TimedEvent>> timelines;
  timelines.reserve(seq.tracks.size());
  for (std::size_t trackIndex = 0; trackIndex < seq.tracks.size(); ++trackIndex) {
    const Track& track = seq.tracks[trackIndex];
    const int trackNumber = static_cast<int>(trackIndex) + 1;
    std::uint32_t trackEnd = track.offset;
    std::vector<HexDocument::TimedEvent> timeline;
    timeline.reserve(track.events.size());

    for (const Event& event : track.events) {
      if (event.offset >= length) continue;
      const std::uint32_t imageOffset = static_cast<std::uint32_t>(seq.offset) + event.offset;
      const std::uint32_t address = seq.vma + event.offset;
      const std::uint32_t width = 1u + static_cast<std::uint32_t>(event.operandBytes);
      trackEnd = std::max(trackEnd, event.offset + width);
      for (std::uint32_t within = 0; within < width && event.offset + within < length; ++within) {
        claimed[event.offset + within] = true;
      }

      // A NOTE'S RULE IS ITS OWN FUNCTION. `eventDetail` returns empty for `Category::Note` because the
      // rule needs the EVENT's delta and key, and this caller is where those are in hand — an earlier
      // version skipped `noteDetail` here entirely, so every note byte showed the generic "the format does
      // not assign it a field" fallback while its TITLE named the note. The pane's job is exactly this
      // explanation, so a note with no rule is a defect, not a cosmetic gap.
      std::string detail = eventDetail(event);
      if (event.category == Category::Note) {
        detail = noteDetail(event);
      } else if (detail.empty() && isBranchOpcode(event.opcode)) {
        detail = branchRule(seq, event);
      }
      add(imageOffset, address, ByteRole::Opcode, eventTitle(trackNumber, event, seq), detail,
          eventFields(event, seq), static_cast<int>(trackIndex), event.tick);

      for (std::uint8_t operand = 0; operand < event.operandBytes; ++operand) {
        const std::uint32_t relative = event.offset + 1u + operand;
        if (relative >= length) break;
        const std::uint32_t operandOffset = static_cast<std::uint32_t>(seq.offset) + relative;
        const std::uint32_t operandAddress = seq.vma + relative;
        const std::uint8_t value = byteAt(sequence, relative);
        std::string operandTitle =
            tr("hexdoc.title.operand",
               {{"track", dec(trackNumber)},
                {"tick", dec(event.tick)},
                {"mnemonic", event.mnemonic},
                {"index", dec(operand + 1)},
                {"count", dec(event.operandBytes)},
                {"value", dec(value)},
                {"hex", hexByte(value)}});
        std::vector<ExplanationField> operandFields = {
            makeField(tr("hexdoc.field.operandIndex"), dec(operand + 1)),
            makeField(tr("hexdoc.field.value"), dec(value)),
            makeField(tr("hexdoc.field.hex"), hexByte(value))};
        if (isBranchOpcode(event.opcode)) {
          operandFields.push_back(
              makeField(tr("hexdoc.field.targetSequence"), hex(event.target)));
          operandFields.push_back(
              makeField(tr("hexdoc.field.targetAddress"), hex(seq.vma + event.target)));
        }
        add(operandOffset, operandAddress, ByteRole::Operand, std::move(operandTitle),
            operandDetail(event, operand, seq), std::move(operandFields),
            static_cast<int>(trackIndex), event.tick);
      }

      HexDocument::TimedEvent span;
      span.tick = event.tick;
      span.begin = imageOffset;
      span.end = imageOffset + width;
      timeline.push_back(span);
    }

    // The track's own span: from its first stream byte to the last decoded byte. The gap bytes
    // inside it (branch-only destinations, alignment) are what the Unmapped run regions below
    // name honestly.
    if (track.offset < length) {
      const std::uint32_t begin = static_cast<std::uint32_t>(seq.offset) + track.offset;
      const std::uint32_t end =
          static_cast<std::uint32_t>(seq.offset) + std::min<std::uint32_t>(trackEnd, lengthU);
      if (end > begin) {
        const char* stateKey = track.reachedEnd
                                   ? "hexdoc.state.ended"
                                   : track.loops ? "hexdoc.state.loops" : "hexdoc.state.unresolved";
        region(begin, end, seq.vma + track.offset, ByteRole::Unmapped,
               tr("hexdoc.region.trackStream", {{"track", dec(trackNumber)}}),
               tr("hexdoc.region.trackStream.detail",
                  {{"track", dec(trackNumber)},
                   {"events", decSize(track.events.size())},
                   {"tick", dec(track.endTick)},
                   {"state", tr(stateKey)}}));
      }
    }
    timelines.push_back(std::move(timeline));
  }

  // --- bytes inside the declared sequence that no decoded thing claims ----------------------
  //
  // The walk follows ONE arm of each conditional branch, so a destination reachable only through
  // 0xEF/0xF0/0xF1 is never decoded (`measureCoverage` measures the gap). Those bytes are inside
  // a decoded frame but not reached: Unmapped, with a sentence saying exactly that.
  std::size_t runStart = 0;
  while (runStart < length) {
    if (claimed[runStart]) {
      ++runStart;
      continue;
    }
    std::size_t runEnd = runStart;
    while (runEnd < length && !claimed[runEnd]) ++runEnd;
    const std::uint32_t begin = static_cast<std::uint32_t>(seq.offset + runStart);
    const std::uint32_t end = static_cast<std::uint32_t>(seq.offset + runEnd);
    region(begin, end, seq.vma + static_cast<std::uint32_t>(runStart), ByteRole::Unmapped,
           tr("hexdoc.region.unreached"), tr("hexdoc.region.unreached.detail"));
    add(begin, seq.vma + static_cast<std::uint32_t>(runStart), ByteRole::Unmapped,
        tr("hexdoc.title.unreached", {{"count", decSize(runEnd - runStart)}}),
        tr("hexdoc.detail.unreached"),
        {makeField(tr("hexdoc.field.bytes"), decSize(runEnd - runStart))});
    runStart = runEnd;
  }

  for (std::vector<HexDocument::TimedEvent>& timeline : timelines) {
    document.addTimelineTrack(std::move(timeline));
  }
  document.finish();
  return document;
}

// ============================================================================
// 2. PSF container
// ============================================================================

HexDocument HexDocument::psfContainer(std::span<const std::uint8_t> fileBytes,
                                     const akseq::psf::Psf& parsed, std::string title) {
  HexDocument document;
  const std::size_t headerBytes = akseq::psf::kHeaderSize;
  if (fileBytes.size() < headerBytes) {
    document.setInfo(makeInfo(
        "psf", std::move(title),
        joinLine(std::string(),
                 tr("hexdoc.psf.tooSmall", {{"size", sizeText(fileBytes.size())}}))));
    return document;
  }

  const std::uint64_t expected =
      static_cast<std::uint64_t>(headerBytes) + parsed.header.reservedSize + parsed.header.programSize;
  if (expected > fileBytes.size()) {
    document.setInfo(makeInfo(
        "psf", std::move(title),
        joinLine(std::string(),
                 tr("hexdoc.psf.inconsistent",
                    {{"expected", hex(expected)},
                     {"header", dec(headerBytes)},
                     {"reserved", dec(parsed.header.reservedSize)},
                     {"program", dec(parsed.header.programSize)},
                     {"size", sizeText(fileBytes.size())}}))));
    return document;
  }

  document.setBytes(std::vector<std::uint8_t>(fileBytes.begin(), fileBytes.end()));
  const std::size_t reservedStart = headerBytes;
  const std::size_t programStart = reservedStart + parsed.header.reservedSize;
  const std::size_t tagStart = programStart + parsed.header.programSize;
  const std::size_t totalSize = fileBytes.size();
  const auto u64ToU32 = [](std::size_t value) {
    return static_cast<std::uint32_t>(std::min<std::size_t>(value, 0xFFFFFFFFu));
  };

  DocumentInfo info;
  info.title = std::move(title);
  info.kind = "psf";
  info.baseAddress = 0;
  info.addressDigits = 6;  // file-offset document: base 0, so the contract's 6-digit default

  info.subtitle = tr("hexdoc.psf.subtitle",
                     {{"reserved", decSize(parsed.header.reservedSize)},
                      {"program", decSize(parsed.header.programSize)},
                      {"decompressed", decSize(parsed.exe.size())},
                      {"tags", decSize(parsed.tags.items.size())},
                      {"size", sizeText(totalSize)}});
  document.setInfo(std::move(info));

  auto add = [&document](std::uint32_t offset, ByteRole role, std::string noteTitle,
                         std::string detail, std::vector<ExplanationField> fields = {}) {
    HexDocument::Note note;
    note.offset = offset;
    note.address = offset;
    note.role = role;
    note.title = std::move(noteTitle);
    note.detail = std::move(detail);
    note.fields = std::move(fields);
    document.addNote(std::move(note));
  };
  auto region = [&document](std::uint32_t begin, std::uint32_t end, ByteRole role, std::string name,
                            std::string detail) {
    Region span;
    span.begin = begin;
    span.end = end;
    span.address = begin;
    span.role = role;
    span.name = std::move(name);
    span.detail = std::move(detail);
    document.addRegion(std::move(span));
  };

  region(0, 16, ByteRole::Container, tr("hexdoc.region.psfHeader"),
         tr("hexdoc.region.psfHeader.detail"));

  // --- the 16 header bytes, field by field --------------------------------------------------
  const std::uint8_t version = fileBytes[3];
  const std::uint32_t reservedSize = readLe32(fileBytes, 4);
  const std::uint32_t programSize = readLe32(fileBytes, 8);
  const std::uint32_t storedCrc = readLe32(fileBytes, 12);
  for (std::uint32_t at = 0; at < 16; ++at) {
    const std::uint8_t value = fileBytes[at];
    if (at < 3) {
      add(at, ByteRole::Container,
          tr("hexdoc.psf.signature", {{"index", dec(at + 1)},
                                      {"letter", std::string(1, static_cast<char>(value))},
                                      {"hex", hexByte(value)}}),
          tr("hexdoc.psf.signature.detail"),
          {makeField(tr("hexdoc.field.field"), tr("hexdoc.value.signature"))});
    } else if (at == 3) {
      add(at, ByteRole::Container,
          tr("hexdoc.psf.version",
             {{"hex", hexByte(value)},
              {"flavour", tr(version == akseq::psf::kPsf1Version ? "hexdoc.opt.psf1"
                                                                 : "hexdoc.opt.notPsf1")}}),
          tr("hexdoc.psf.version.detail"),
          {makeField(tr("hexdoc.field.version"), hexByte(version))});
    } else if (at < 8) {
      add(at, ByteRole::Container,
          tr("hexdoc.psf.reservedSize",
             {{"index", dec(at - 3)}, {"hex", hexByte(value)}, {"reserved", dec(reservedSize)}}),
          tr("hexdoc.psf.reservedSize.detail"),
          {makeField(tr("hexdoc.field.reservedSize"), quotedHex(reservedSize))});
    } else if (at < 12) {
      add(at, ByteRole::Container,
          tr("hexdoc.psf.programSize",
             {{"index", dec(at - 7)}, {"hex", hexByte(value)}, {"program", dec(programSize)}}),
          tr("hexdoc.psf.programSize.detail"),
          {makeField(tr("hexdoc.field.programSize"), quotedHex(programSize))});
    } else {
      add(at, ByteRole::Container,
          tr("hexdoc.psf.crc", {{"index", dec(at - 11)},
                                {"hex", hexByte(value)},
                                {"crc", hex(storedCrc)}}),
          tr("hexdoc.psf.crc.detail"),
          {makeField(tr("hexdoc.field.crc32"), hex(storedCrc))});
    }
  }

  // --- reserved bytes -----------------------------------------------------------------------
  if (reservedSize > 0) {
    region(u64ToU32(reservedStart), u64ToU32(programStart), ByteRole::Container,
           tr("hexdoc.region.psfReserved"),
           tr("hexdoc.region.psfReserved.detail", {{"reserved", dec(reservedSize)}}));
    add(u64ToU32(reservedStart), ByteRole::Container,
        tr("hexdoc.psf.reservedNote", {{"size", sizeText(reservedSize)}}),
        tr("hexdoc.psf.reservedNote.detail"));
  }

  // --- the stored program -------------------------------------------------------------------
  if (programSize > 0) {
    region(u64ToU32(programStart), u64ToU32(tagStart), ByteRole::ContainerData,
           tr("hexdoc.region.psfProgram",
              {{"header", parsed.program.size() >= 2
                              ? hexByte(parsed.program[0]) + " " + hexByte(parsed.program[1])
                              : tr("hexdoc.psf.bytesShort")}}),
           tr("hexdoc.region.psfProgram.detail", {{"size", sizeText(programSize)}}));
    const bool zlibHeader = parsed.program.size() >= 2 && parsed.program[0] == 0x78 &&
                            ((static_cast<unsigned int>(parsed.program[0]) << 8) +
                             parsed.program[1]) % 31 == 0;
    std::string compression;
    if (zlibHeader) {
      compression = tr("hexdoc.psf.zlib",
                       {{"first", hexByte(parsed.program[0]) + " " + hexByte(parsed.program[1])},
                        {"size", sizeText(parsed.exe.size())}});
    } else {
      compression = tr("hexdoc.psf.uncompressed",
                       {{"first", parsed.program.size() >= 2
                                      ? hexByte(parsed.program[0]) + " " + hexByte(parsed.program[1])
                                      : tr("hexdoc.psf.payloadShort")},
                        {"size", sizeText(programSize)}});
    }
    add(u64ToU32(programStart), ByteRole::ContainerData,
        tr("hexdoc.psf.programNote",
           {{"size", sizeText(programSize)},
            {"compression", tr(zlibHeader ? "hexdoc.opt.zlib" : "hexdoc.opt.uncompressed")}}),
        compression,
        {makeField(tr("hexdoc.field.storedSize"), quotedHex(programSize)),
         makeField(tr("hexdoc.field.decompressedSize"), decSize(parsed.exe.size())),
         makeField(tr("hexdoc.field.compression"),
                   tr(zlibHeader ? "hexdoc.opt.zlib" : "hexdoc.opt.uncompressed"))});
  }

  // --- the tag section ----------------------------------------------------------------------
  if (tagStart < totalSize) {
    const bool hasTagSignature = startsWith(fileBytes.subspan(tagStart), "[TAG]");
    region(u64ToU32(tagStart), u64ToU32(totalSize), ByteRole::Container,
           tr(hasTagSignature ? "hexdoc.region.psfTagSection" : "hexdoc.region.psfTrailing"),
           tr(hasTagSignature ? "hexdoc.region.psfTagSection.detail"
                              : "hexdoc.region.psfTrailing.detail"));
    if (hasTagSignature) {
      add(u64ToU32(tagStart), ByteRole::Container, tr("hexdoc.psf.tagSignature"),
          tr("hexdoc.psf.tagSignature.detail",
             {{"tags", decSize(parsed.tags.items.size())}}),
          {makeField(tr("hexdoc.field.tags"), decSize(parsed.tags.items.size()))});
    }

    // Every raw line, with its OWN offset: `parsed.tags` merges repeated names, so it cannot say
    // where a line sits, and the hex view needs the offset rather than the merged value.
    std::size_t cursor = tagStart + (hasTagSignature ? akseq::psf::kTagSignatureSize : 0);
    while (cursor < totalSize) {
      std::size_t lineEnd = cursor;
      while (lineEnd < totalSize && fileBytes[lineEnd] != 0x0A) ++lineEnd;
      const std::size_t lineStop = lineEnd;  // exclusive of the newline
      const std::size_t regionEnd = lineEnd < totalSize ? lineEnd + 1 : lineEnd;

      std::size_t nameBegin = cursor;
      while (nameBegin < lineStop && fileBytes[nameBegin] <= 0x20) ++nameBegin;
      if (nameBegin < lineStop) {
        std::size_t equals = nameBegin;
        while (equals < lineStop && fileBytes[equals] != '=') ++equals;
        if (equals < lineStop) {
          std::size_t nameEnd = equals;
          while (nameEnd > nameBegin && fileBytes[nameEnd - 1] <= 0x20) --nameEnd;
          std::size_t valueBegin = equals + 1;
          while (valueBegin < lineStop && fileBytes[valueBegin] <= 0x20) ++valueBegin;
          std::size_t valueEnd = lineStop;
          while (valueEnd > valueBegin && fileBytes[valueEnd - 1] <= 0x20) --valueEnd;
          const std::string name(reinterpret_cast<const char*>(fileBytes.data() + nameBegin),
                                 nameEnd - nameBegin);
          const std::string value(reinterpret_cast<const char*>(fileBytes.data() + valueBegin),
                                  valueEnd - valueBegin);
          const char* meaningKey = "hexdoc.psf.tag.generic";
          if (name == "title") {
            meaningKey = "hexdoc.psf.tag.title";
          } else if (name == "artist") {
            meaningKey = "hexdoc.psf.tag.artist";
          } else if (name == "length") {
            meaningKey = "hexdoc.psf.tag.length";
          } else if (name == "fade") {
            meaningKey = "hexdoc.psf.tag.fade";
          } else if (name == "utf8") {
            meaningKey = "hexdoc.psf.tag.utf8";
          } else if (name == "_lib") {
            meaningKey = "hexdoc.psf.tag.lib";
          }
          region(u64ToU32(cursor), u64ToU32(regionEnd), ByteRole::Container,
                 tr("hexdoc.region.tag", {{"key", name}}),
                 tr("hexdoc.psf.tag.regionDetail", {{"key", name}, {"value", value}}));
          add(u64ToU32(nameBegin), ByteRole::Container,
              tr("hexdoc.psf.tag.line", {{"key", name}, {"value", value}}),
              tr(meaningKey),
              {makeField(tr("hexdoc.field.key"), name),
               makeField(tr("hexdoc.field.value"), value),
               makeField(tr("hexdoc.field.bytes"), decSize(lineStop - cursor))});
        } else {
          add(u64ToU32(nameBegin), ByteRole::Container, tr("hexdoc.psf.tag.unparsed"),
              tr("hexdoc.psf.tag.unparsed.detail"));
        }
      }
      if (lineEnd >= totalSize) break;
      cursor = lineEnd + 1;
    }
  }

  document.finish();
  return document;
}

// ============================================================================
// 3. SPC snapshot: the 0x100 header, ARAM and the S-DSP registers
// ============================================================================

HexDocument HexDocument::spcContainer(std::span<const std::uint8_t> fileBytes, std::string title) {
  HexDocument document;
  if (fileBytes.size() < akseq::codec::snes::kSpcMinSize) {
    // Short files fall back to the header-only view below when there is at least a full header;
    // less than that is not a partial snapshot but a different file.
    if (fileBytes.size() < kSpcHeaderBytes) {
      document.setInfo(makeInfo(
          "spc", std::move(title),
          joinLine(std::string(),
                   tr("hexdoc.spc.tooSmall", {{"size", sizeText(fileBytes.size())}}))));
      return document;
    }
  }
  if (fileBytes.size() >= kSpcSignatureBytes &&
      !startsWith(fileBytes, kSpcSignature)) {
    document.setInfo(makeInfo("spc", std::move(title),
                              joinLine(std::string(), tr("hexdoc.spc.badSignature"))));
    return document;
  }

  document.setBytes(std::vector<std::uint8_t>(fileBytes.begin(), fileBytes.end()));
  const std::size_t totalSize = fileBytes.size();
  const auto u32 = [](std::size_t value) {
    return static_cast<std::uint32_t>(std::min<std::size_t>(value, 0xFFFFFFFFu));
  };
  const akseq::base::Result<akseq::codec::snes::SpcFile> loaded =
      akseq::codec::snes::loadSpc(fileBytes);
  const bool isSnapshot = loaded.ok();

  // The DocumentInfo is completed and installed at the END of this function: the decoded song
  // branch is what writes the subtitle, and installing a moved-from struct again would ship an
  // empty kind. `finish()` derives hasTimeline from the timeline tracks set here.
  DocumentInfo info;
  info.title = std::move(title);
  info.kind = "spc";
  info.baseAddress = 0;
  info.addressDigits = 6;  // file offsets: base 0, so the contract's 6-digit default

  auto add = [&document](std::uint32_t offset, std::uint32_t address, ByteRole role,
                         std::string noteTitle, std::string detail,
                         std::vector<ExplanationField> fields = {}, int track = -1,
                         std::int32_t tick = -1) {
    HexDocument::Note note;
    note.offset = offset;
    note.address = address;
    note.role = role;
    note.title = std::move(noteTitle);
    note.detail = std::move(detail);
    note.fields = std::move(fields);
    note.track = track;
    note.tick = tick;
    document.addNote(std::move(note));
  };
  auto region = [&document](std::uint32_t begin, std::uint32_t end, std::uint32_t address,
                            ByteRole role, std::string name, std::string detail) {
    Region span;
    span.begin = begin;
    span.end = end;
    span.address = address;
    span.role = role;
    span.name = std::move(name);
    span.detail = std::move(detail);
    document.addRegion(std::move(span));
  };

  std::string subtitle;
  if (!isSnapshot) {
    subtitle = tr("hexdoc.spc.short",
                  {{"size", sizeText(totalSize)},
                   {"code", std::string(akseq::base::codeName(loaded.error.code))},
                   {"detail", loaded.error.detail}});
  }

  // --- the 0x100-byte header ----------------------------------------------------------------
  if (totalSize > 0) {
    const std::uint32_t headerEnd = u32(std::min<std::size_t>(totalSize, kSpcHeaderBytes));
    region(0, headerEnd, 0, ByteRole::Header, tr("hexdoc.region.spcHeader"),
           tr("hexdoc.region.spcHeader.detail"));
    add(0, 0, ByteRole::Header, tr("hexdoc.spc.signature"),
        tr("hexdoc.spc.signature.detail"),
        {makeField(tr("hexdoc.field.signature"), kSpcSignature)});

    // The 0x1B..0x25 area: marker bytes and the ID666 tag-format version. The layout is the one
    // docs/44 section 2.1 measured on 68 snapshots (0x1E..0x20 = ".30", 0x21..0x23 = 1A 1A 1A,
    // 0x24 = version minor); loadSpc reads the CPU state from 0x25.
    if (totalSize >= 0x1D) {
      region(0x1B, u32(std::min<std::size_t>(totalSize, 0x1D)), 0x1B, ByteRole::Header,
             tr("hexdoc.region.id666Markers"), tr("hexdoc.region.id666Markers.detail"));
      add(0x1B, 0x1B, ByteRole::Header,
          tr("hexdoc.spc.marker2", {{"first", hexByte(byteAt(fileBytes, 0x1B))},
                                    {"second", hexByte(byteAt(fileBytes, 0x1C))}}),
          tr("hexdoc.spc.marker2.detail"));
    }
    if (totalSize >= 0x25) {
      const std::string tagVersion = asciiText(fileBytes.subspan(0x1D, 4));
      region(0x1D, 0x25, 0x1D, ByteRole::Header, tr("hexdoc.region.id666Version"),
             tr("hexdoc.region.id666Version.detail"));
      add(0x1D, 0x1D, ByteRole::Header,
          tr("hexdoc.spc.tagFormat", {{"format", tagVersion}}),
          tr("hexdoc.spc.tagFormat.detail"),
          {makeField(tr("hexdoc.field.tagFormat"), tagVersion)});
      add(0x21, 0x21, ByteRole::Header,
          tr("hexdoc.spc.marker3", {{"first", hexByte(byteAt(fileBytes, 0x21))},
                                    {"second", hexByte(byteAt(fileBytes, 0x22))},
                                    {"third", hexByte(byteAt(fileBytes, 0x23))}}),
          tr("hexdoc.spc.marker3.detail"));
      add(0x24, 0x24, ByteRole::Header,
          tr("hexdoc.spc.versionMinor", {{"hex", hexByte(byteAt(fileBytes, 0x24))}}),
          tr("hexdoc.spc.versionMinor.detail"));
    }
  }

  // --- CPU registers ------------------------------------------------------------------------
  if (totalSize >= 0x2C) {
    const std::uint32_t pc = readLe16(fileBytes, 0x25);
    const std::uint8_t a = byteAt(fileBytes, 0x27);
    const std::uint8_t x = byteAt(fileBytes, 0x28);
    const std::uint8_t y = byteAt(fileBytes, 0x29);
    const std::uint8_t psw = byteAt(fileBytes, 0x2A);
    const std::uint8_t sp = byteAt(fileBytes, 0x2B);
    region(0x25, 0x2C, 0x25, ByteRole::Header, tr("hexdoc.region.cpu"),
           tr("hexdoc.region.cpu.detail"));
    add(0x25, 0x25, ByteRole::Header, tr("hexdoc.spc.pc", {{"value", hex(pc)}}),
        tr("hexdoc.spc.pc.detail"), {makeField(tr("hexdoc.field.pc"), hex(pc))});
    add(0x27, 0x27, ByteRole::Header, tr("hexdoc.spc.regA", {{"value", hexByte(a)}}),
        tr("hexdoc.spc.regA.detail"), {makeField(tr("hexdoc.field.a"), hexByte(a))});
    add(0x28, 0x28, ByteRole::Header, tr("hexdoc.spc.regX", {{"value", hexByte(x)}}),
        tr("hexdoc.spc.regX.detail"), {makeField(tr("hexdoc.field.x"), hexByte(x))});
    add(0x29, 0x29, ByteRole::Header, tr("hexdoc.spc.regY", {{"value", hexByte(y)}}),
        tr("hexdoc.spc.regY.detail"), {makeField(tr("hexdoc.field.y"), hexByte(y))});
    add(0x2A, 0x2A, ByteRole::Header, tr("hexdoc.spc.psw", {{"value", hexByte(psw)}}),
        tr("hexdoc.spc.psw.detail"), {makeField(tr("hexdoc.field.psw"), hexByte(psw))});
    add(0x2B, 0x2B, ByteRole::Header, tr("hexdoc.spc.sp", {{"value", hexByte(sp)}}),
        tr("hexdoc.spc.sp.detail"), {makeField(tr("hexdoc.field.sp"), hexByte(sp))});
  }

  // --- ID666 title / game title -------------------------------------------------------------
  if (totalSize >= akseq::codec::snes::kSpcTitleOffset + akseq::codec::snes::kSpcTitleSize) {
    const std::string songTitle =
        asciiText(fileBytes.subspan(akseq::codec::snes::kSpcTitleOffset,
                                    akseq::codec::snes::kSpcTitleSize));
    region(u32(akseq::codec::snes::kSpcTitleOffset),
           u32(akseq::codec::snes::kSpcTitleOffset + akseq::codec::snes::kSpcTitleSize),
           u32(akseq::codec::snes::kSpcTitleOffset), ByteRole::Header,
           tr("hexdoc.region.id666Title"), tr("hexdoc.region.id666Title.detail"));
    add(u32(akseq::codec::snes::kSpcTitleOffset), u32(akseq::codec::snes::kSpcTitleOffset),
        ByteRole::Header,
        tr("hexdoc.spc.songTitle", {{"title", songTitle.empty() ? tr("hexdoc.emptyValue") : songTitle}}),
        tr("hexdoc.spc.songTitle.detail"),
        {makeField(tr("hexdoc.field.title"), songTitle)});
  }
  if (totalSize >= 0x4E + 32) {
    const std::string gameTitle = asciiText(fileBytes.subspan(0x4E, 32));
    region(0x4E, 0x6E, 0x4E, ByteRole::Header, tr("hexdoc.region.id666GameTitle"),
           tr("hexdoc.region.id666GameTitle.detail"));
    add(0x4E, 0x4E, ByteRole::Header,
        tr("hexdoc.spc.gameTitle", {{"title", gameTitle.empty() ? tr("hexdoc.emptyValue") : gameTitle}}),
        tr("hexdoc.spc.gameTitle.detail"),
        {makeField(tr("hexdoc.field.gameTitle"), gameTitle)});
  }
  if (totalSize > 0x6E) {
    region(0x6E, u32(std::min<std::size_t>(totalSize, kSpcHeaderBytes)), 0x6E, ByteRole::Header,
           tr("hexdoc.region.id666Extended"), tr("hexdoc.region.id666Extended.detail"));
  }

  // --- ARAM: file offset 0x100 + ARAM address ----------------------------------------------
  if (totalSize > akseq::codec::snes::kSpcAramOffset) {
    const std::size_t aramTop = std::min<std::size_t>(totalSize, kSpcAramTop);
    region(u32(akseq::codec::snes::kSpcAramOffset), u32(aramTop), 0, ByteRole::Ram,
           tr("hexdoc.region.aram"), tr("hexdoc.region.aram.detail"));
    add(u32(akseq::codec::snes::kSpcAramOffset), 0, ByteRole::Ram, tr("hexdoc.spc.aramStart"),
        tr("hexdoc.spc.aramStart.detail"),
        {makeField(tr("hexdoc.field.aramAddress"), "0x0000")});
  }

  // --- S-DSP registers ----------------------------------------------------------------------
  const std::size_t dspAvailable =
      totalSize > akseq::codec::snes::kSpcDspOffset
          ? std::min<std::size_t>(totalSize - akseq::codec::snes::kSpcDspOffset,
                                  akseq::codec::snes::kSpcDspSize)
          : 0;
  if (dspAvailable > 0) {
    region(u32(akseq::codec::snes::kSpcDspOffset),
           u32(akseq::codec::snes::kSpcDspOffset + dspAvailable),
           u32(akseq::codec::snes::kSpcDspOffset), ByteRole::Dsp, tr("hexdoc.region.dsp"),
           tr("hexdoc.region.dsp.detail"));
    for (std::size_t reg = 0; reg < dspAvailable; ++reg) {
      const std::uint8_t value = fileBytes[akseq::codec::snes::kSpcDspOffset + reg];
      const std::uint32_t offset = u32(akseq::codec::snes::kSpcDspOffset + reg);
      const int registerIndex = static_cast<int>(reg);
      const char* name = dspRegisterName(registerIndex);
      const int block = registerIndex >> 4;
      const int within = registerIndex & 0x0F;
      std::vector<ExplanationField> fields = {makeField(tr("hexdoc.field.register"), hex(reg)),
                                              makeField(tr("hexdoc.field.value"), hexByte(value))};
      if (name == nullptr) {
        add(offset, offset, ByteRole::Dsp,
            tr("hexdoc.dsp.title.unused",
               {{"register", hex(reg)}, {"value", hexByte(value)}}),
            tr("hexdoc.dsp.detail.padding"),
            std::move(fields));
        continue;
      }
      if (within <= 9) {
        fields.push_back(makeField(tr("hexdoc.field.voice"), dec(block)));
        add(offset, offset, ByteRole::Dsp,
            tr("hexdoc.dsp.title.voice",
               {{"register", hex(reg)},
                {"voice", dec(block)},
                {"name", name},
                {"value", hexByte(value)}}),
            dspRegisterDetail(registerIndex), std::move(fields));
      } else if (within == 0x0F) {
        fields.push_back(makeField(tr("hexdoc.field.firTap"), dec(block)));
        add(offset, offset, ByteRole::Dsp,
            tr("hexdoc.dsp.title.fir",
               {{"register", hex(reg)},
                {"tap", dec(block)},
                {"name", name},
                {"value", hexByte(value)}}),
            dspRegisterDetail(registerIndex), std::move(fields));
      } else {
        add(offset, offset, ByteRole::Dsp,
            tr("hexdoc.dsp.title.global",
               {{"register", hex(reg)}, {"name", name}, {"value", hexByte(value)}}),
            dspRegisterDetail(registerIndex), std::move(fields));
      }
    }
  }

  // Helpers for annotations whose addresses are ARAM addresses: the file offset is 0x100 + the
  // ARAM address, and the note's `address` (what the explanation pane prints) is the ARAM address
  // itself, because that is what a reader of an SPC works with.
  auto aramRegion = [&region, &u32](std::uint32_t begin, std::uint32_t end, ByteRole role,
                                    std::string name, std::string detail) {
    region(u32(0x100u + begin), u32(0x100u + end), begin, role, std::move(name),
           std::move(detail));
  };
  auto aramNote = [&add, &u32](std::uint32_t aramAddress, ByteRole role, std::string noteTitle,
                               std::string detail, std::vector<ExplanationField> fields = {},
                               int track = -1, std::int32_t tick = -1) {
    add(u32(0x100u + aramAddress), aramAddress, role, std::move(noteTitle), std::move(detail),
        std::move(fields), track, tick);
  };
  // A category word for the FF5 note classes. `ff5NoteClassName` returns the English class name
  // that kFf5Index12IsTie chooses; the shown word is that class's catalog text.
  auto ff5ClassLabel = [](akseq::codec::snes::Ff5NoteClass cls) {
    const char* className = akseq::codec::snes::ff5NoteClassName(cls);
    if (cls == akseq::codec::snes::Ff5NoteClass::Note) return tr("hexdoc.ff5class.note");
    if (std::string_view(className) == "tie") return tr("hexdoc.ff5class.tie");
    return tr("hexdoc.ff5class.rest");
  };

  if (isSnapshot) {
    const akseq::codec::snes::SpcFile& spc = loaded.value;
    const akseq::codec::snes::Ff5Probe probe = akseq::codec::snes::probeFf5Spc(spc);

    if (probe.isFf5) {
      // --- AKAO SNES V3 (FF5) -------------------------------------------------------------
      const akseq::base::Result<akseq::codec::snes::Ff5Song> decoded =
          akseq::codec::snes::decodeFf5SpcSong(fileBytes);
      if (decoded.ok()) {
        const akseq::codec::snes::Ff5Song& song = decoded.value;
        std::vector<bool> claimed(0x10000, false);
        std::array<std::vector<HexDocument::TimedEvent>, 8> timelines;

        // The zero page holds the driver's LIVE track cursors, not the song's starts (trap 2 in
        // akao_snes_v3.h): a snapshot is taken mid-song, so a cursor can be deep inside a pass.
        aramRegion(0x0C, 0x1C, ByteRole::PointerTable, tr("hexdoc.region.ff5Cursors"),
                   tr("hexdoc.region.ff5Cursors.detail"));
        for (int track = 0; track < 8; ++track) {
          const std::uint32_t at = 0x0C + 2u * static_cast<std::uint32_t>(track);
          const std::uint32_t value = readLe16(spc.aram, at);
          aramNote(at, ByteRole::PointerTable,
                   tr("hexdoc.spc.ff5.cursor",
                      {{"track", dec(track + 1)},
                       {"cursor", value == 0
                                      ? tr("hexdoc.value.unused0000")
                                      : tr("hexdoc.value.aram", {{"address", hex(value)}})}}),
                   tr("hexdoc.spc.ff5.cursor.detail"),
                   {makeField(tr("hexdoc.field.track"), dec(track + 1)),
                    makeField(tr("hexdoc.field.liveCursor"), hex(value))});
        }

        // The relocation header the game copies in front of the song: [base][8 starts][end].
        if (song.trueTrackStartsRecovered && song.songHeaderAddress != 0 &&
            song.songDataStartAddress > song.songHeaderAddress &&
            song.songDataStartAddress <= 0x10000) {
          const std::uint32_t headerAddress = song.songHeaderAddress;
          aramRegion(headerAddress, song.songDataStartAddress, ByteRole::PointerTable,
                     tr("hexdoc.region.ff5Relocation"), tr("hexdoc.region.ff5Relocation.detail"));
          aramNote(headerAddress, ByteRole::PointerTable,
                   tr("hexdoc.spc.ff5.songBase",
                      {{"address", hex(readLe16(spc.aram, headerAddress))}}),
                   tr("hexdoc.spc.ff5.songBase.detail"));
          for (int track = 0; track < 8; ++track) {
            const std::uint32_t at = headerAddress + 2u + 2u * static_cast<std::uint32_t>(track);
            const std::uint32_t romWord = readLe16(spc.aram, at);
            const std::uint32_t trueStart = song.trueTrackStarts[static_cast<std::size_t>(track)];
            const bool used = trueStart != 0;
            aramNote(at, ByteRole::PointerTable,
                     used ? tr("hexdoc.spc.ff5.trackStartUsed",
                               {{"track", dec(track + 1)},
                                {"romWord", hex(romWord)},
                                {"aram", hex(trueStart)}})
                          : tr("hexdoc.spc.ff5.trackStartUnused",
                               {{"track", dec(track + 1)}, {"romWord", hex(romWord)}}),
                     used ? tr("hexdoc.spc.ff5.trackStartUsed.detail", {{"aram", hex(trueStart)}})
                          : tr("hexdoc.spc.ff5.trackStartUnused.detail"),
                     {makeField(tr("hexdoc.field.track"), dec(track + 1)),
                      makeField(tr("hexdoc.field.romWord"), hex(romWord)),
                      makeField(tr("hexdoc.field.aramStart"), hex(trueStart))});
          }
          const std::uint32_t endAt = headerAddress + 0x12;
          aramNote(endAt, ByteRole::PointerTable,
                   tr("hexdoc.spc.ff5.songEnd",
                      {{"address", hex(readLe16(spc.aram, endAt))}}),
                   tr("hexdoc.spc.ff5.songEnd.detail"));
        }

        std::uint32_t songBegin = song.songDataStartAddress;
        for (const akseq::codec::snes::Ff5Track& track : song.tracks) {
          if (track.startAddress == 0) continue;
          if (songBegin == 0 || track.startAddress < songBegin) songBegin = track.startAddress;
        }
        std::uint32_t songEnd = song.dataEndAddress;
        if (song.songEndAddress > songBegin && song.songEndAddress < 0xD200) {
          songEnd = std::max(songEnd, static_cast<std::uint32_t>(song.songEndAddress));
        }
        songEnd = std::min<std::uint32_t>(songEnd, 0x10000);
        // The song's own range first; each track's stream nests inside it and wins `regionAt` by
        // having a greater begin.
        if (songBegin != 0 && songEnd > songBegin) {
          aramRegion(songBegin, songEnd, ByteRole::Unmapped, tr("hexdoc.region.ff5SongData"),
                     tr("hexdoc.region.ff5SongData.detail",
                        {{"begin", hex(songBegin)},
                         {"end", hex(songEnd)},
                         {"origin", tr(song.trueTrackStartsRecovered
                                           ? "hexdoc.spc.origin.trueStart"
                                           : "hexdoc.spc.origin.liveCursor")}}));
        }

        for (const akseq::codec::snes::Ff5Track& track : song.tracks) {
          const int trackNumber = track.index + 1;
          if (track.startAddress == 0) continue;
          std::uint32_t trackEnd = track.startAddress;
          std::vector<HexDocument::TimedEvent>& timeline =
              timelines[static_cast<std::size_t>(track.index) & 7u];

          for (const akseq::codec::snes::Ff5Note& note : track.notes) {
            if (note.address >= 0x10000) continue;
            claimed[note.address] = true;
            trackEnd = std::max(trackEnd, static_cast<std::uint32_t>(note.address) + 1u);
            const std::string classLabel = ff5ClassLabel(note.cls);
            const bool isNote = note.cls == akseq::codec::snes::Ff5NoteClass::Note;
            const std::string noteTitle =
                isNote ? tr("hexdoc.spc.title.note",
                            {{"track", dec(trackNumber)},
                             {"tick", dec(note.tick)},
                             {"class", classLabel},
                             {"note", noteName(note.key)},
                             {"ticks", dec(note.duration)}})
                       : tr("hexdoc.spc.title.class",
                            {{"track", dec(trackNumber)},
                             {"tick", dec(note.tick)},
                             {"class", classLabel},
                             {"ticks", dec(note.duration)}});
            std::string detail = tr("hexdoc.spc.ff5.noteDetail", {{"key", dec(note.key)}});
            if (!isNote) {
              detail = spaceJoin({detail,
                                  tr("hexdoc.spc.ff5.classCaveat", {{"class", classLabel}})});
            }
            aramNote(note.address, ByteRole::Opcode, std::move(noteTitle), std::move(detail),
                     {makeField(tr("hexdoc.field.track"), dec(trackNumber)),
                      makeField(tr("hexdoc.field.tick"), dec(note.tick)),
                      makeField(tr("hexdoc.field.key"), dec(note.key)),
                      makeField(tr("hexdoc.field.duration"),
                                tr("hexdoc.value.ticks", {{"ticks", dec(note.duration)}})),
                      makeField(tr("hexdoc.field.class"), classLabel),
                      makeField(tr("hexdoc.field.opcode"), hexByte(note.opcode))},
                     track.index, note.tick);
            HexDocument::TimedEvent span;
            span.tick = note.tick;
            span.begin = u32(0x100u + note.address);
            span.end = span.begin + 1u;
            timeline.push_back(span);
          }

          for (const akseq::codec::snes::Ff5Event& event : track.events) {
            if (event.address >= 0x10000) continue;
            const std::uint32_t width = 1u + event.operandBytes;
            for (std::uint32_t byte = 0; byte < width && event.address + byte < 0x10000; ++byte) {
              claimed[event.address + byte] = true;
            }
            trackEnd = std::max(trackEnd, static_cast<std::uint32_t>(event.address) + width);
            std::string operands;
            for (std::uint8_t operand = 0; operand < event.operandBytes; ++operand) {
              if (!operands.empty()) operands += ' ';
              operands += dec(event.raw[operand]);
            }
            const std::string eventTitleText =
                operands.empty()
                    ? tr("hexdoc.spc.title.command",
                         {{"track", dec(trackNumber)},
                          {"tick", dec(event.tick)},
                          {"mnemonic", event.mnemonic}})
                    : tr("hexdoc.spc.title.commandOperands",
                         {{"track", dec(trackNumber)},
                          {"tick", dec(event.tick)},
                          {"mnemonic", event.mnemonic},
                          {"operands", operands}});
            aramNote(event.address, ByteRole::Opcode, eventTitleText,
                     tr("hexdoc.spc.ff5.commandDetail"),
                     {makeField(tr("hexdoc.field.track"), dec(trackNumber)),
                      makeField(tr("hexdoc.field.tick"), dec(event.tick)),
                      makeField(tr("hexdoc.field.opcode"), hexByte(event.opcode)),
                      makeField(tr("hexdoc.field.operands"), dec(event.operandBytes))},
                     track.index, event.tick);
            for (std::uint8_t operand = 0; operand < event.operandBytes; ++operand) {
              const std::uint32_t at = static_cast<std::uint32_t>(event.address) + 1u + operand;
              if (at >= 0x10000) break;
              aramNote(at, ByteRole::Operand,
                       tr("hexdoc.spc.title.operand",
                          {{"track", dec(trackNumber)},
                           {"tick", dec(event.tick)},
                           {"mnemonic", event.mnemonic},
                           {"index", dec(operand + 1)},
                           {"count", dec(event.operandBytes)},
                           {"value", dec(event.raw[operand])}}),
                       tr("hexdoc.spc.operandDetail.command"),
                       {makeField(tr("hexdoc.field.operandIndex"), dec(operand + 1)),
                        makeField(tr("hexdoc.field.value"), dec(event.raw[operand]))},
                       track.index, event.tick);
            }
            HexDocument::TimedEvent span;
            span.tick = event.tick;
            span.begin = u32(0x100u + event.address);
            span.end = span.begin + width;
            timeline.push_back(span);
          }

          if (trackEnd > track.startAddress) {
            const char* stateKey = track.reachedEnd
                                       ? "hexdoc.state.shortEnded"
                                       : track.loopsForever ? "hexdoc.state.shortLoops"
                                                            : "hexdoc.state.shortUnresolved";
            aramRegion(track.startAddress, std::min(trackEnd, 0x10000u), ByteRole::Unmapped,
                       tr("hexdoc.region.trackStream", {{"track", dec(trackNumber)}}),
                       tr("hexdoc.spc.ff5.trackDetail",
                          {{"track", dec(trackNumber)},
                           {"commands", decSize(track.events.size())},
                           {"notes", decSize(track.notes.size())},
                           {"tick", dec(track.endTick)},
                           {"state", tr(stateKey)}}));
          }
        }

        // The driver's own tables, as `locateFf5Tables` found them.
        const akseq::codec::snes::Ff5Tables& tables = song.tables;
        if (tables.noteLengthAddress != 0 && tables.noteLengths.size() == 15) {
          aramRegion(tables.noteLengthAddress, tables.noteLengthAddress + 15u, ByteRole::Driver,
                     tr("hexdoc.region.ff5NoteLengths"),
                     tr("hexdoc.spc.noteLengths.detail",
                        {{"address", hex(tables.noteLengthAddress)},
                         {"source", tr(tables.noteLengthFromDriver
                                           ? "hexdoc.spc.tableSource.driver"
                                           : "hexdoc.spc.tableSource.document")}}));
          for (std::size_t i = 0; i < tables.noteLengths.size(); ++i) {
            aramNote(tables.noteLengthAddress + static_cast<std::uint32_t>(i), ByteRole::Driver,
                     tr("hexdoc.spc.noteLengthItem",
                        {{"index", dec(i)}, {"ticks", dec(tables.noteLengths[i])}}),
                     tr("hexdoc.spc.noteLengthItem.detail",
                        {{"index", dec(i)}, {"ticks", dec(tables.noteLengths[i])}}),
                     {makeField(tr("hexdoc.field.index"), dec(i)),
                      makeField(tr("hexdoc.field.ticks"), dec(tables.noteLengths[i]))});
          }
        }
        if (tables.commandLengthAddress != 0 && tables.commandLengths.size() == 46) {
          aramRegion(tables.commandLengthAddress, tables.commandLengthAddress + 46u,
                     ByteRole::Driver, tr("hexdoc.region.ff5CommandLengths"),
                     tr("hexdoc.spc.commandLengths.detail",
                        {{"address", hex(tables.commandLengthAddress)}}));
          for (std::size_t i = 0; i < tables.commandLengths.size(); ++i) {
            const std::uint8_t opcode = static_cast<std::uint8_t>(0xD2 + i);
            aramNote(tables.commandLengthAddress + static_cast<std::uint32_t>(i),
                     ByteRole::Driver,
                     tr("hexdoc.spc.commandWidthItem",
                        {{"opcode", hexByte(opcode)}, {"width", dec(tables.commandLengths[i])}}),
                     tr("hexdoc.spc.commandWidth.detail", {{"opcode", hexByte(opcode)}}),
                     {makeField(tr("hexdoc.field.command"), hexByte(opcode)),
                      makeField(tr("hexdoc.field.operands"), dec(tables.commandLengths[i]))});
          }
        }
        if (tables.handlerTableAddress != 0 && tables.handlerAddresses.size() == 46) {
          aramRegion(tables.handlerTableAddress, tables.handlerTableAddress + 92u,
                     ByteRole::Driver, tr("hexdoc.region.ff5Handlers"),
                     tr("hexdoc.region.ff5Handlers.detail"));
          aramNote(tables.handlerTableAddress, ByteRole::Driver,
                   tr("hexdoc.spc.handlerTable",
                      {{"address", hex(tables.handlerTableAddress)}}),
                   tr("hexdoc.spc.handlerTable.detail"));
        }

        // The sample directory and each sample's measured BRR range.
        const std::vector<akseq::codec::snes::Ff5SampleDirectoryEntry> directory =
            akseq::codec::snes::readFf5SampleDirectory(spc);
        const std::uint32_t directoryBase = static_cast<std::uint32_t>(spc.dsp[0x5D]) << 8;
        if (!directory.empty() &&
            directoryBase + directory.size() * 4u <= 0x10000) {
          aramRegion(directoryBase,
                     directoryBase + static_cast<std::uint32_t>(directory.size()) * 4u,
                     ByteRole::PointerTable, tr("hexdoc.region.ff5SampleDirectory"),
                     tr("hexdoc.spc.sampleDirectory.detail",
                        {{"address", hex(directoryBase)}}));
          for (const akseq::codec::snes::Ff5SampleDirectoryEntry& entry : directory) {
            const std::uint32_t at = directoryBase + 4u * static_cast<std::uint32_t>(entry.index);
            if (!entry.present) {
              aramNote(at, ByteRole::PointerTable,
                       tr("hexdoc.spc.sampleEmpty",
                          {{"index", dec(entry.index)}, {"start", hex(entry.start)}}),
                       tr("hexdoc.spc.sampleEmpty.detail"));
              continue;
            }
            aramNote(at, ByteRole::PointerTable,
                     tr("hexdoc.spc.sampleEntry",
                        {{"index", dec(entry.index)},
                         {"start", hex(entry.start)},
                         {"loop", hex(entry.loop)}}),
                     tr("hexdoc.spc.sampleEntry.detail",
                        {{"start", hex(entry.start)},
                         {"end", hex(static_cast<std::uint32_t>(entry.start) + entry.lengthBytes)},
                         {"length", decSize(entry.lengthBytes)}}),
                     {makeField(tr("hexdoc.field.index"), dec(entry.index)),
                      makeField(tr("hexdoc.field.startAram"), hex(entry.start)),
                      makeField(tr("hexdoc.field.loopAram"), hex(entry.loop)),
                      makeField(tr("hexdoc.field.length"), decSize(entry.lengthBytes)),
                      makeField(tr("hexdoc.field.resident"),
                                tr(entry.resident ? "hexdoc.yes" : "hexdoc.no"))});
            if (entry.lengthBytes > 0 && entry.start >= 0x200 &&
                static_cast<std::uint32_t>(entry.start) + entry.lengthBytes <= 0x10000) {
              aramRegion(entry.start, static_cast<std::uint32_t>(entry.start) + entry.lengthBytes,
                         ByteRole::Sample,
                         tr("hexdoc.region.sample", {{"index", dec(entry.index)}}),
                         tr("hexdoc.region.sample.detail",
                            {{"size", decSize(entry.lengthBytes)}, {"start", hex(entry.start)}}));
            }
          }
        }

        // The echo ring buffer the S-DSP is using, from the ESA/EDL registers.
        const std::uint32_t echoStart = static_cast<std::uint32_t>(spc.dsp[0x6D] & 0xFF) << 8;
        const std::uint32_t echoBytes = static_cast<std::uint32_t>(spc.dsp[0x7D] & 0x0F) * 0x800u;
        if (echoBytes > 0 && echoStart + echoBytes <= 0x10000) {
          aramRegion(echoStart, echoStart + echoBytes, ByteRole::Ram,
                     tr("hexdoc.region.ff5Echo"),
                     tr("hexdoc.spc.echo.detail",
                        {{"esa", hexByte(spc.dsp[0x6D])},
                         {"start", hex(echoStart)},
                         {"edl", hexByte(spc.dsp[0x7D])},
                         {"units", dec(echoBytes / 0x800u)},
                         {"size", decSize(echoBytes)}}));
          aramNote(echoStart, ByteRole::Ram,
                   tr("hexdoc.spc.echoStart", {{"start", hex(echoStart)}}),
                   tr("hexdoc.spc.echoStart.detail"),
                   {makeField(tr("hexdoc.field.startAram"), hex(echoStart)),
                    makeField(tr("hexdoc.field.bytes"), decSize(echoBytes))});
        }

        // Unreached bytes inside the song's range: the same honest sentence as the PS1 path.
        if (songBegin < songEnd) {
          std::uint32_t runStart = songBegin;
          while (runStart < songEnd) {
            if (claimed[runStart]) {
              ++runStart;
              continue;
            }
            std::uint32_t runEnd = runStart;
            while (runEnd < songEnd && !claimed[runEnd]) ++runEnd;
            aramRegion(runStart, runEnd, ByteRole::Unmapped, tr("hexdoc.region.ff5Unreached"),
                       tr("hexdoc.region.ff5Unreached.detail"));
            runStart = runEnd;
          }
        }

        for (std::vector<HexDocument::TimedEvent>& timeline : timelines) {
          document.addTimelineTrack(std::move(timeline));
        }

        std::size_t usedTracks = 0;
        for (const akseq::codec::snes::Ff5Track& track : song.tracks) {
          if (track.startAddress != 0) ++usedTracks;
        }
        subtitle = tr("hexdoc.spc.ff5.subtitle",
                      {{"tracks", decSize(usedTracks)},
                       {"notes", decSize(song.noteCount)},
                       {"lengths", hex(tables.noteLengthAddress)},
                       {"commands", hex(tables.commandLengthAddress)},
                       {"samples", decSize(directory.size())}});
        if (!song.trueTrackStartsRecovered) {
          subtitle = spaceJoin({subtitle, tr("hexdoc.spc.ff5.liveCursors")});
        }
      } else {
        subtitle = tr("hexdoc.spc.ff5.refused",
                      {{"code", std::string(akseq::base::codeName(decoded.error.code))},
                       {"detail", decoded.error.detail}});
      }
    } else if (probe.looksLikeFf4Header) {
      // --- AKAO SNES V1 (FF4) -------------------------------------------------------------
      const akseq::base::Result<akseq::codec::snes::Ff4Song> decoded =
          akseq::codec::snes::decodeSpcSong(fileBytes);
      if (decoded.ok()) {
        const akseq::codec::snes::Ff4Song& song = decoded.value;
        std::vector<bool> claimed(0x10000, false);
        std::array<std::vector<HexDocument::TimedEvent>, 8> timelines;

        aramRegion(0x2000, 0x2010, ByteRole::PointerTable, tr("hexdoc.region.ff4Pointers"),
                   tr("hexdoc.region.ff4Pointers.detail"));
        for (int track = 0; track < 8; ++track) {
          const std::uint32_t at = 0x2000 + 2u * static_cast<std::uint32_t>(track);
          const std::uint32_t value = readLe16(spc.aram, at);
          aramNote(at, ByteRole::PointerTable,
                   tr("hexdoc.spc.ff4.pointer",
                      {{"track", dec(track + 1)},
                       {"pointer", value == 0
                                       ? tr("hexdoc.value.unused0000")
                                       : tr("hexdoc.value.aram", {{"address", hex(value)}})}}),
                   value == 0 ? tr("hexdoc.spc.ff4.pointerUnused.detail")
                              : tr("hexdoc.spc.ff4.pointerUsed.detail",
                                   {{"address", hex(value)}}),
                   {makeField(tr("hexdoc.field.track"), dec(track + 1)),
                    makeField(tr("hexdoc.field.pointer"), hex(value))});
        }

        std::uint32_t rangeBegin = 0;
        std::uint32_t rangeEnd = 0;
        for (const akseq::codec::snes::Ff4Track& track : song.tracks) {
          if (track.startAddress == 0) continue;
          if (rangeBegin == 0 || track.startAddress < rangeBegin) rangeBegin = track.startAddress;
          for (const akseq::codec::snes::Ff4Event& event : track.events) {
            rangeEnd = std::max(rangeEnd, static_cast<std::uint32_t>(event.address) + 1u +
                                              event.operandBytes);
          }
        }
        rangeEnd = std::min(rangeEnd, 0x10000u);
        if (rangeBegin != 0 && rangeEnd > rangeBegin) {
          aramRegion(rangeBegin, rangeEnd, ByteRole::Unmapped, tr("hexdoc.region.ff4SongData"),
                     tr("hexdoc.region.ff4SongData.detail"));
        }

        for (const akseq::codec::snes::Ff4Track& track : song.tracks) {
          const int trackNumber = track.index + 1;
          if (track.startAddress == 0) continue;
          std::uint32_t trackEnd = track.startAddress;
          std::vector<HexDocument::TimedEvent>& timeline =
              timelines[static_cast<std::size_t>(track.index) & 7u];
          for (const akseq::codec::snes::Ff4Event& event : track.events) {
            if (event.address >= 0x10000) continue;
            const std::uint32_t width = 1u + event.operandBytes;
            for (std::uint32_t byte = 0; byte < width && event.address + byte < 0x10000; ++byte) {
              claimed[event.address + byte] = true;
            }
            trackEnd = std::max(trackEnd, static_cast<std::uint32_t>(event.address) + width);
            std::string operands;
            for (std::uint8_t operand = 0; operand < event.operandBytes; ++operand) {
              if (!operands.empty()) operands += ' ';
              operands += dec(event.raw[operand]);
            }
            const std::string eventTitleText =
                operands.empty()
                    ? tr("hexdoc.spc.title.command",
                         {{"track", dec(trackNumber)},
                          {"tick", dec(event.tick)},
                          {"mnemonic", event.mnemonic}})
                    : tr("hexdoc.spc.title.commandOperands",
                         {{"track", dec(trackNumber)},
                          {"tick", dec(event.tick)},
                          {"mnemonic", event.mnemonic},
                          {"operands", operands}});
            aramNote(event.address, ByteRole::Opcode, eventTitleText,
                     tr("hexdoc.spc.ff4.commandDetail"),
                     {makeField(tr("hexdoc.field.track"), dec(trackNumber)),
                      makeField(tr("hexdoc.field.tick"), dec(event.tick)),
                      makeField(tr("hexdoc.field.opcode"), hexByte(event.opcode)),
                      makeField(tr("hexdoc.field.operands"), dec(event.operandBytes))},
                     track.index, event.tick);
            for (std::uint8_t operand = 0; operand < event.operandBytes; ++operand) {
              const std::uint32_t at = static_cast<std::uint32_t>(event.address) + 1u + operand;
              if (at >= 0x10000) break;
              aramNote(at, ByteRole::Operand,
                       tr("hexdoc.spc.title.operand",
                          {{"track", dec(trackNumber)},
                           {"tick", dec(event.tick)},
                           {"mnemonic", event.mnemonic},
                           {"index", dec(operand + 1)},
                           {"count", dec(event.operandBytes)},
                           {"value", dec(event.raw[operand])}}),
                       tr("hexdoc.spc.operandDetail.event"),
                       {makeField(tr("hexdoc.field.operandIndex"), dec(operand + 1)),
                        makeField(tr("hexdoc.field.value"), dec(event.raw[operand]))},
                       track.index, event.tick);
            }
            HexDocument::TimedEvent span;
            span.tick = event.tick;
            span.begin = u32(0x100u + event.address);
            span.end = span.begin + width;
            timeline.push_back(span);
          }
          if (trackEnd > track.startAddress) {
            const char* stateKey = track.reachedEnd
                                       ? "hexdoc.state.shortEnded"
                                       : track.loopsForever ? "hexdoc.state.shortLoops"
                                                            : "hexdoc.state.shortUnresolved";
            aramRegion(track.startAddress, std::min(trackEnd, 0x10000u), ByteRole::Unmapped,
                       tr("hexdoc.region.trackStream", {{"track", dec(trackNumber)}}),
                       tr("hexdoc.spc.ff4.trackDetail",
                          {{"track", dec(trackNumber)},
                           {"events", decSize(track.events.size())},
                           {"tick", dec(track.endTick)},
                           {"state", tr(stateKey)}}));
          }
        }

        // The driver's tables: the note lengths (u16 each), the command operand widths and the
        // tuning words, all at the addresses `decodeSpcSong` located them at.
        const akseq::codec::snes::Ff4Tables& tables = song.tables;
        if (tables.noteLengthAddress != 0 && tables.noteLengths.size() == 15) {
          aramRegion(tables.noteLengthAddress, tables.noteLengthAddress + 30u, ByteRole::Driver,
                     tr("hexdoc.region.ff5NoteLengths"),
                     tr("hexdoc.spc.ff4.noteLengths.detail",
                        {{"address", hex(tables.noteLengthAddress)}}));
          for (std::size_t i = 0; i < tables.noteLengths.size(); ++i) {
            aramNote(tables.noteLengthAddress + static_cast<std::uint32_t>(2 * i),
                     ByteRole::Driver,
                     tr("hexdoc.spc.noteLengthItem",
                        {{"index", dec(i)}, {"ticks", dec(tables.noteLengths[i])}}),
                     tr("hexdoc.spc.noteLengthItem.detail",
                        {{"index", dec(i)}, {"ticks", dec(tables.noteLengths[i])}}),
                     {makeField(tr("hexdoc.field.index"), dec(i)),
                      makeField(tr("hexdoc.field.ticks"), dec(tables.noteLengths[i]))});
          }
        }
        if (tables.commandLengthAddress != 0 && tables.commandLengths.size() == 48) {
          aramRegion(tables.commandLengthAddress, tables.commandLengthAddress + 48u,
                     ByteRole::Driver, tr("hexdoc.region.ff5CommandLengths"),
                     tr("hexdoc.spc.ff4.commandLengths.detail"));
          for (std::size_t i = 0; i < tables.commandLengths.size(); ++i) {
            const std::uint8_t opcode = static_cast<std::uint8_t>(0xD2 + i);
            aramNote(tables.commandLengthAddress + static_cast<std::uint32_t>(i), ByteRole::Driver,
                     tr("hexdoc.spc.commandWidthItem",
                        {{"opcode", hexByte(opcode)}, {"width", dec(tables.commandLengths[i])}}),
                     tr("hexdoc.spc.ff4.commandWidth.detail"),
                     {makeField(tr("hexdoc.field.operands"), dec(tables.commandLengths[i]))});
          }
        }
        if (tables.tuningAddress != 0 && tables.tuningFromDriver) {
          aramRegion(tables.tuningAddress, tables.tuningAddress + 16u, ByteRole::Driver,
                     tr("hexdoc.region.ff4Tuning"),
                     tr("hexdoc.region.ff4Tuning.detail",
                        {{"address", hex(tables.tuningAddress)}}));
          aramNote(tables.tuningAddress, ByteRole::Driver,
                   tr("hexdoc.spc.tuningTable", {{"address", hex(tables.tuningAddress)}}),
                   tr("hexdoc.spc.tuningTable.detail"));
        }

        if (rangeBegin < rangeEnd) {
          std::uint32_t runStart = rangeBegin;
          while (runStart < rangeEnd) {
            if (claimed[runStart]) {
              ++runStart;
              continue;
            }
            std::uint32_t runEnd = runStart;
            while (runEnd < rangeEnd && !claimed[runEnd]) ++runEnd;
            aramRegion(runStart, runEnd, ByteRole::Unmapped, tr("hexdoc.region.ff4Unreached"),
                       tr("hexdoc.region.ff4Unreached.detail"));
            runStart = runEnd;
          }
        }

        for (std::vector<HexDocument::TimedEvent>& timeline : timelines) {
          document.addTimelineTrack(std::move(timeline));
        }

        subtitle = tr("hexdoc.spc.ff4.subtitle",
                      {{"tracks", decSize(song.tracks.size())},
                       {"commands", decSize(song.commandCounts.size())}});
      } else {
        subtitle = tr("hexdoc.spc.ff4.refused",
                      {{"code", std::string(akseq::base::codeName(decoded.error.code))},
                       {"detail", decoded.error.detail}});
      }
    } else {
      subtitle = tr("hexdoc.spc.generic",
                    {{"reason", probe.reason.empty() ? tr("hexdoc.spc.generic.reason") : probe.reason}});
    }
  }

  if (subtitle.empty()) {
    subtitle = tr("hexdoc.spc.subtitle", {{"size", sizeText(totalSize)}});
  }
  info.subtitle = std::move(subtitle);
  document.setInfo(std::move(info));

  // Bytes past the canonical 0x10200 are real file content (some tools append), but nothing in the
  // .spc format defines them.
  if (totalSize > kSpcDspTop) {
    region(u32(kSpcDspTop), u32(totalSize), u32(kSpcDspTop), ByteRole::Unknown,
           tr("hexdoc.region.trailing"), tr("hexdoc.region.trailing.detail"));
  }

  document.finish();
  return document;
}

// ============================================================================
// 4. NES iNES image
// ============================================================================

HexDocument HexDocument::nesRom(std::span<const std::uint8_t> romBytes,
                                const akseq::codec::nes::NesRomProbe& probe, std::string title) {
  HexDocument document;
  if (romBytes.size() < kINesHeaderBytes) {
    document.setInfo(makeInfo(
        "nes-rom", std::move(title),
        joinLine(std::string(),
                 tr("hexdoc.nes.tooSmall", {{"size", sizeText(romBytes.size())}}))));
    return document;
  }
  if (!startsWith(romBytes, "NES") || romBytes[3] != 0x1A) {
    document.setInfo(makeInfo("nes-rom", std::move(title),
                              joinLine(std::string(), tr("hexdoc.nes.badSignature"))));
    return document;
  }

  document.setBytes(std::vector<std::uint8_t>(romBytes.begin(), romBytes.end()));
  const std::size_t totalSize = romBytes.size();
  const auto u32 = [](std::size_t value) {
    return static_cast<std::uint32_t>(std::min<std::size_t>(value, 0xFFFFFFFFu));
  };
  // The header fields are read from the BYTES rather than from the probe's parsed copy: the probe
  // is an IDENTIFICATION result (which game, which bank, the evidence text), while the hex view
  // must show what the file actually says. A caller that passes a hand-built probe for a different
  // question therefore cannot make the grid lie about the bytes.
  const auto prgBanks = static_cast<std::size_t>(romBytes[4]);
  const auto chrBanks = static_cast<std::size_t>(romBytes[5]);
  const bool hasTrainer = (romBytes[6] & 0x04) != 0;
  const int mapper = (((romBytes[7] >> 4) & 0x0F) << 4) | ((romBytes[6] >> 4) & 0x0F);
  const std::size_t trainerStart = kINesHeaderBytes;
  const std::size_t prgStart = trainerStart + (hasTrainer ? kINesTrainerBytes : 0);
  const std::size_t prgBytes = prgBanks * kINesPrgBankBytes;
  const std::size_t chrStart = prgStart + prgBytes;
  const std::size_t chrBytes = chrBanks * kINesChrBankBytes;

  DocumentInfo info;
  info.title = std::move(title);
  info.kind = "nes-rom";
  info.baseAddress = 0;
  info.addressDigits = 6;  // file-offset document: base 0, so the contract's 6-digit default

  info.subtitle = tr("hexdoc.nes.subtitle",
                     {{"prg", dec(prgBanks)},
                      {"chr", dec(chrBanks)},
                      {"mapper", dec(mapper)},
                      {"trainer", hasTrainer ? tr("hexdoc.nes.trainerSuffix") : std::string()},
                      {"bank", hex(probe.engineBankFileOffset)},
                      {"game", akseq::codec::nes::nesGameId(probe.game)},
                      {"detail", probe.detail}});
  document.setInfo(std::move(info));

  auto add = [&document](std::uint32_t offset, ByteRole role, std::string noteTitle,
                         std::string detail, std::vector<ExplanationField> fields = {}) {
    HexDocument::Note note;
    note.offset = offset;
    note.address = offset;
    note.role = role;
    note.title = std::move(noteTitle);
    note.detail = std::move(detail);
    note.fields = std::move(fields);
    document.addNote(std::move(note));
  };
  auto region = [&document](std::uint32_t begin, std::uint32_t end, ByteRole role,
                            std::string name, std::string detail) {
    Region span;
    span.begin = begin;
    span.end = end;
    span.address = begin;
    span.role = role;
    span.name = std::move(name);
    span.detail = std::move(detail);
    document.addRegion(std::move(span));
  };

  region(0, 16, ByteRole::RomHeader, tr("hexdoc.region.inesHeader"),
         tr("hexdoc.region.inesHeader.detail"));

  const std::uint8_t flags6 = romBytes[6];
  const std::uint8_t flags7 = romBytes[7];
  const int mapperLow = (flags6 >> 4) & 0x0F;
  const int mapperHigh = (flags7 >> 4) & 0x0F;
  const std::string mirroring =
      tr((flags6 & 0x01) != 0 ? "hexdoc.opt.vertical" : "hexdoc.opt.horizontal");
  const bool battery = (flags6 & 0x02) != 0;
  const bool fourScreen = (flags6 & 0x08) != 0;
  const std::string nes20 = tr((flags7 & 0x0C) == 0x08 ? "hexdoc.opt.nes20"
                                                        : "hexdoc.opt.ines10");

  add(0, ByteRole::RomHeader, tr("hexdoc.nes.signature"), tr("hexdoc.nes.signature.detail"),
      {makeField(tr("hexdoc.field.signature"), "NES 0x1A")});
  add(3, ByteRole::RomHeader, tr("hexdoc.nes.terminator"),
      tr("hexdoc.nes.terminator.detail"));
  add(4, ByteRole::RomHeader,
      tr("hexdoc.nes.prgSize", {{"banks", dec(prgBanks)}, {"size", sizeText(prgBytes)}}),
      tr("hexdoc.nes.prgSize.detail"),
      {makeField(tr("hexdoc.field.prgBanks"), dec(prgBanks))});
  add(5, ByteRole::RomHeader,
      tr("hexdoc.nes.chrSize", {{"banks", dec(chrBanks)}, {"size", sizeText(chrBanks * 8192)}}),
      tr("hexdoc.nes.chrSize.detail"),
      {makeField(tr("hexdoc.field.chrBanks"), dec(chrBanks))});
  add(6, ByteRole::RomHeader,
      tr("hexdoc.nes.flags6",
         {{"value", hexByte(flags6)},
          {"mirroring", mirroring},
          {"battery", battery ? tr("hexdoc.nes.flags6.battery") : std::string()},
          {"trainer", hasTrainer ? tr("hexdoc.nes.flags6.trainer") : std::string()},
          {"fourScreen", fourScreen ? tr("hexdoc.nes.flags6.fourScreen") : std::string()},
          {"mapperLow", dec(mapperLow)}}),
      tr("hexdoc.nes.flags6.detail"),
      {makeField(tr("hexdoc.field.mirroring"), mirroring),
       makeField(tr("hexdoc.field.battery"), tr(battery ? "hexdoc.yes" : "hexdoc.no")),
       makeField(tr("hexdoc.field.trainer"), tr(hasTrainer ? "hexdoc.yes" : "hexdoc.no")),
       makeField(tr("hexdoc.field.mapperLow"), dec(mapperLow))});
  add(7, ByteRole::RomHeader,
      tr("hexdoc.nes.flags7",
         {{"value", hexByte(flags7)}, {"mapperHigh", dec(mapperHigh)}, {"flavour", nes20}}),
      tr("hexdoc.nes.flags7.detail"),
      {makeField(tr("hexdoc.field.mapperHigh"), dec(mapperHigh)),
       makeField(tr("hexdoc.field.mapper"), dec(mapper)),
       makeField(tr("hexdoc.field.headerFlavour"), nes20)});
  for (std::uint32_t at = 8; at < 16; ++at) {
    add(at, ByteRole::RomHeader,
        tr("hexdoc.nes.remaining", {{"index", dec(at)}, {"hex", hexByte(romBytes[at])}}),
        tr("hexdoc.nes.remaining.detail"));
  }

  if (hasTrainer) {
    region(u32(trainerStart), u32(std::min<std::size_t>(totalSize, trainerStart + kINesTrainerBytes)),
           ByteRole::RomData, tr("hexdoc.region.trainer"),
           tr("hexdoc.region.trainer.detail"));
    add(u32(trainerStart), ByteRole::RomData, tr("hexdoc.nes.trainerNote"),
        tr("hexdoc.nes.trainerNote.detail"),
        {makeField(tr("hexdoc.field.bytes"), dec(kINesTrainerBytes))});
  }
  if (prgBytes > 0) {
    region(u32(prgStart), u32(std::min<std::size_t>(totalSize, prgStart + prgBytes)),
           ByteRole::RomData, tr("hexdoc.region.prg", {{"banks", dec(prgBanks)}}),
           tr("hexdoc.region.prg.detail"));
    // No note at prgStart on purpose: when the probe identified an engine bank there, its region
    // (same begin, added later) is the more specific answer, and a note here would outrank it.
  }
  if (chrBytes > 0 && chrStart < totalSize) {
    region(u32(chrStart), u32(std::min<std::size_t>(totalSize, chrStart + chrBytes)),
           ByteRole::RomData, tr("hexdoc.region.chr", {{"banks", dec(chrBanks)}}),
           tr("hexdoc.region.chr.detail"));
    add(u32(chrStart), ByteRole::RomData,
        tr("hexdoc.nes.chrNote", {{"banks", dec(chrBanks)}, {"size", sizeText(chrBytes)}}),
        tr("hexdoc.nes.chrNote.detail"));
  }
  if (probe.engineBankFileOffset != 0 &&
      static_cast<std::size_t>(probe.engineBankFileOffset) + kINesPrgBankBytes <= totalSize &&
      probe.game != akseq::codec::nes::NesGame::Unknown) {
    region(u32(probe.engineBankFileOffset),
           u32(probe.engineBankFileOffset + kINesPrgBankBytes), ByteRole::Driver,
           tr("hexdoc.region.engineBank",
              {{"game", akseq::codec::nes::nesGameId(probe.game)}}),
           tr("hexdoc.region.engineBank.detail"));
    add(u32(probe.engineBankFileOffset), ByteRole::Driver,
        tr("hexdoc.nes.engineNote",
           {{"game", akseq::codec::nes::nesGameId(probe.game)},
            {"offset", hex(probe.engineBankFileOffset)}}),
        tr("hexdoc.nes.engineNote.detail", {{"detail", probe.detail}}),
        {makeField(tr("hexdoc.field.engine"), akseq::codec::nes::nesGameId(probe.game)),
         makeField(tr("hexdoc.field.bankFileOffset"), hex(probe.engineBankFileOffset))});
  }
  const std::size_t covered = prgStart + prgBytes + chrBytes;
  if (covered < totalSize) {
    region(u32(covered), u32(totalSize), ByteRole::Unknown, tr("hexdoc.region.trailing"),
           tr("hexdoc.region.trailing.detail"));
  }

  document.finish();
  return document;
}

// ============================================================================
// 5. Super Famicom cartridge image
// ============================================================================

HexDocument HexDocument::snesRom(std::span<const std::uint8_t> romBytes, std::string title) {
  HexDocument document;
  if (romBytes.empty()) {
    document.setInfo(makeInfo("snes-rom", std::move(title),
                              joinLine(std::string(), tr("hexdoc.snes.empty"))));
    return document;
  }

  document.setBytes(std::vector<std::uint8_t>(romBytes.begin(), romBytes.end()));
  const std::size_t totalSize = romBytes.size();
  const auto u32 = [](std::size_t value) {
    return static_cast<std::uint32_t>(std::min<std::size_t>(value, 0xFFFFFFFFu));
  };
  const SnesHeaderLocation header = locateSnesHeader(romBytes);

  DocumentInfo info;
  info.title = std::move(title);
  info.kind = "snes-rom";
  info.baseAddress = 0;
  info.addressDigits = 6;  // file-offset document: base 0, so the contract's 6-digit default

  // info is installed once, at the end of whichever branch runs: the subtitle depends on whether
  // a header was found, and installing a moved-from struct a second time would ship an empty kind.

  auto add = [&document](std::uint32_t offset, ByteRole role, std::string noteTitle,
                         std::string detail, std::vector<ExplanationField> fields = {}) {
    HexDocument::Note note;
    note.offset = offset;
    note.address = offset;
    note.role = role;
    note.title = std::move(noteTitle);
    note.detail = std::move(detail);
    note.fields = std::move(fields);
    document.addNote(std::move(note));
  };
  auto region = [&document](std::uint32_t begin, std::uint32_t end, ByteRole role,
                            std::string name, std::string detail) {
    Region span;
    span.begin = begin;
    span.end = end;
    span.address = begin;
    span.role = role;
    span.name = std::move(name);
    span.detail = std::move(detail);
    document.addRegion(std::move(span));
  };

  // The whole cartridge first, so every byte has an honest home; the internal header (when found)
  // nests inside it and wins `regionAt` by having the greater begin.
  region(0, u32(totalSize), ByteRole::RomData, tr("hexdoc.region.cartridge"),
         tr("hexdoc.region.cartridge.detail"));
  if (header.copierSkip != 0) {
    region(0, u32(std::min<std::size_t>(totalSize, header.copierSkip)), ByteRole::RomData,
           tr("hexdoc.region.copier", {{"bytes", dec(header.copierSkip)}}),
           tr("hexdoc.region.copier.detail"));
    add(0, ByteRole::RomData, tr("hexdoc.snes.copierNote"),
        tr("hexdoc.snes.copierNote.detail"));
  }

  const std::string honestMusic = tr("hexdoc.snes.honestMusic");

  if (!header.found) {
    info.subtitle = tr("hexdoc.snes.subtitle.headerless",
                       {{"size", sizeText(totalSize)}, {"honest", honestMusic}});
    document.setInfo(std::move(info));
    document.finish();
    return document;
  }

  const std::size_t h = header.headerOffset;
  const std::span<const std::uint8_t> headerBytes = romBytes.subspan(h, kSnesHeaderBytes);
  const std::string gameTitle = asciiText(headerBytes.subspan(0, 21));
  const std::uint8_t mapMode = headerBytes[0x15];
  const std::uint8_t cartType = headerBytes[0x16];
  const std::uint8_t romSizeCode = headerBytes[0x17];
  const std::uint8_t sramCode = headerBytes[0x18];
  const std::uint8_t regionCode = headerBytes[0x19];
  const std::uint8_t developerId = headerBytes[0x1A];
  const std::uint8_t version = headerBytes[0x1B];
  const std::uint32_t complement = readLe16(headerBytes, 0x1C);
  const std::uint32_t checksum = readLe16(headerBytes, 0x1E);
  const std::uint32_t resetVector = readLe16(headerBytes, 0x3C);
  const std::uint32_t irqVector = readLe16(headerBytes, 0x3E);
  const std::string layout = tr(header.hiRom ? "hexdoc.snes.hirom" : "hexdoc.snes.lorom");
  const std::string layoutShort =
      tr(header.hiRom ? "hexdoc.snes.layout.hirom" : "hexdoc.snes.layout.lorom");

  const std::string subtitleArgs = layout;
  (void)subtitleArgs;
  if (header.copierSkip != 0) {
    info.subtitle = tr("hexdoc.snes.subtitle.romCopier",
                       {{"layout", layout},
                        {"offset", hex(h)},
                        {"copierBytes", dec(header.copierSkip)},
                        {"title", gameTitle},
                        {"mapMode", hexByte(mapMode)},
                        {"romSize", snesRomSizeText(romSizeCode)},
                        {"checksum", hex(checksum)},
                        {"honest", honestMusic}});
  } else {
    info.subtitle = tr("hexdoc.snes.subtitle.rom",
                       {{"layout", layout},
                        {"offset", hex(h)},
                        {"title", gameTitle},
                        {"mapMode", hexByte(mapMode)},
                        {"romSize", snesRomSizeText(romSizeCode)},
                        {"checksum", hex(checksum)},
                        {"honest", honestMusic}});
  }
  document.setInfo(std::move(info));

  region(u32(h), u32(h + kSnesHeaderBytes), ByteRole::RomHeader,
         tr("hexdoc.region.snesHeader", {{"layout", layoutShort}}),
         tr("hexdoc.region.snesHeader.detail"));

  add(u32(h), ByteRole::RomHeader,
      tr("hexdoc.snes.gameTitle", {{"title", gameTitle}}),
      tr("hexdoc.snes.gameTitle.detail"), {makeField(tr("hexdoc.field.title"), gameTitle)});
  add(u32(h + 0x15), ByteRole::RomHeader,
      tr("hexdoc.snes.mapMode", {{"hex", hexByte(mapMode)}, {"layout", layoutShort}}),
      tr("hexdoc.snes.mapMode.detail", {{"offset", hex(h)}}),
      {makeField(tr("hexdoc.field.mapMode"), hexByte(mapMode))});
  add(u32(h + 0x16), ByteRole::RomHeader,
      tr("hexdoc.snes.cartType", {{"type", cartridgeTypeText(cartType)}}),
      tr("hexdoc.snes.cartType.detail"),
      {makeField(tr("hexdoc.field.cartridgeType"), hexByte(cartType))});
  add(u32(h + 0x17), ByteRole::RomHeader,
      tr("hexdoc.snes.romSize", {{"size", snesRomSizeText(romSizeCode)}}),
      tr("hexdoc.snes.romSize.detail"),
      {makeField(tr("hexdoc.field.romSize"), hexByte(romSizeCode))});
  add(u32(h + 0x18), ByteRole::RomHeader,
      tr("hexdoc.snes.sramSize", {{"size", snesSramSizeText(sramCode)}}),
      tr("hexdoc.snes.sramSize.detail"),
      {makeField(tr("hexdoc.field.sramSize"), hexByte(sramCode))});
  add(u32(h + 0x19), ByteRole::RomHeader,
      tr("hexdoc.snes.region", {{"region", snesRegionText(regionCode)}}),
      tr("hexdoc.snes.region.detail"),
      {makeField(tr("hexdoc.field.region"), hexByte(regionCode))});
  add(u32(h + 0x1A), ByteRole::RomHeader,
      tr("hexdoc.snes.developer", {{"hex", hexByte(developerId)}}),
      tr("hexdoc.snes.developer.detail"),
      {makeField(tr("hexdoc.field.developerId"), hexByte(developerId))});
  add(u32(h + 0x1B), ByteRole::RomHeader,
      tr("hexdoc.snes.version", {{"version", dec(version)}}),
      tr("hexdoc.snes.version.detail"),
      {makeField(tr("hexdoc.field.version"), dec(version))});
  add(u32(h + 0x1C), ByteRole::RomHeader,
      tr("hexdoc.snes.complementLow", {{"hex", hexByte(headerBytes[0x1C])}}),
      tr("hexdoc.snes.complementLow.detail"),
      {makeField(tr("hexdoc.field.complement"), hex(complement))});
  add(u32(h + 0x1D), ByteRole::RomHeader,
      tr("hexdoc.snes.complementHigh", {{"hex", hexByte(headerBytes[0x1D])}}),
      tr("hexdoc.snes.complementHigh.detail"),
      {makeField(tr("hexdoc.field.complement"), hex(complement))});
  add(u32(h + 0x1E), ByteRole::RomHeader,
      tr("hexdoc.snes.checksumLow", {{"hex", hexByte(headerBytes[0x1E])}}),
      tr("hexdoc.snes.checksumLow.detail",
         {{"checksum", hex(checksum)}, {"complement", hex(complement)}}),
      {makeField(tr("hexdoc.field.checksum"), hex(checksum))});
  add(u32(h + 0x1F), ByteRole::RomHeader,
      tr("hexdoc.snes.checksumHigh", {{"hex", hexByte(headerBytes[0x1F])}}),
      tr("hexdoc.snes.checksumHigh.detail"),
      {makeField(tr("hexdoc.field.checksum"), hex(checksum))});
  region(u32(h + 0x20), u32(h + 0x40), ByteRole::RomHeader, tr("hexdoc.region.vectors"),
         tr("hexdoc.region.vectors.detail"));
  add(u32(h + 0x3C), ByteRole::RomHeader,
      tr("hexdoc.snes.reset", {{"address", hex(resetVector)}}),
      tr("hexdoc.snes.reset.detail"),
      {makeField(tr("hexdoc.field.resetVector"), hex(resetVector))});
  add(u32(h + 0x3D), ByteRole::RomHeader,
      tr("hexdoc.snes.resetHigh", {{"hex", hexByte(headerBytes[0x3D])}}),
      tr("hexdoc.snes.resetHigh.detail"),
      {makeField(tr("hexdoc.field.resetVector"), hex(resetVector))});
  add(u32(h + 0x3E), ByteRole::RomHeader,
      tr("hexdoc.snes.irq", {{"address", hex(irqVector)}}),
      tr("hexdoc.snes.irq.detail"),
      {makeField(tr("hexdoc.field.irqVector"), hex(irqVector))});
  add(u32(h + 0x3F), ByteRole::RomHeader,
      tr("hexdoc.snes.irqHigh", {{"hex", hexByte(headerBytes[0x3F])}}),
      tr("hexdoc.snes.irqHigh.detail"),
      {makeField(tr("hexdoc.field.irqVector"), hex(irqVector))});

  document.finish();
  return document;
}

}  // namespace akseq::hexdoc
