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

#include "akseq/hexdoc/hex_document.h"

#include "akseq/codec/snes/akao_snes_v1.h"  // SpcFile, loadSpc, kSpc* layout, Ff4Song
#include "akseq/codec/snes/akao_snes_v3.h"  // probeFf5Spc, decodeFf5SpcSong, readFf5SampleDirectory

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <cstring>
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

std::string outsideMessage(std::string_view what) {
  return std::string(what) +
         ": the input is not what the builder needs, so no bytes are shown rather than a misleading "
         "document.";
}
std::string joinLine(std::string first, std::string second) {
  if (first.empty()) return second;
  if (second.empty()) return first;
  return first + " — " + second;
}

// "C4" from the model's key (key = octave * 12 + pitch class). THE OCTAVE AND THE SPELLING MUST MATCH THE
// PIANO ROLL, which is the surface a musician reads the same note on: `piano_roll.cpp` labels a row with
// `"C" + (key / 12 - 1)`, so MIDI 60 is C4 and a key below 12 prints a negative octave (key 4 = "E-1"). Two
// views of one model naming the same note an octave apart was a real defect found in review; the unit test
// and `--selftest-hex` now pin the convention.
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
// names cannot drift from `akao::deltaTimeTable()`.
const char* lengthName(std::int32_t ticks) {
  static const char* const kNames[11] = {"whole",      "half",           "quarter",
                                         "eighth",     "16th",           "32nd",
                                         "64th",       "quarter triplet", "eighth triplet",
                                         "16th triplet", "32nd triplet"};
  const std::span<const std::uint16_t> table = akseq::codec::akao::deltaTimeTable();
  for (std::size_t i = 0; i < table.size(); ++i) {
    if (static_cast<std::int32_t>(table[i]) == ticks) return kNames[i];
  }
  return nullptr;
}

std::string lengthText(std::int32_t ticks) {
  if (const char* name = lengthName(ticks)) return std::string(name) + ", " + dec(ticks) + " ticks";
  return dec(ticks) + " ticks";
}

std::string noteText(std::int32_t key, std::int32_t deltaTime) {
  return noteName(key) + " (" + lengthText(deltaTime) + ")";
}

ExplanationField makeField(std::string name, std::string value, std::string detail = {}) {
  ExplanationField field;
  field.name = std::move(name);
  field.value = std::move(value);
  field.detail = std::move(detail);
  return field;
}

std::string sizeText(std::size_t size) { return decSize(size) + " byte(s)"; }

// --- AKAO event knowledge ---------------------------------------------------------------------
//
// The opcode table itself is `opcodeInfo`, asked rather than remembered (that accessor exists
// because a converter once got thirteen opcodes wrong from a copied table). What is not in the
// table is the OPERAND's meaning, which is per-command and is what these two functions carry.

bool isBranchOpcode(std::uint8_t opcode) {
  // The four opcodes whose trailing two bytes are a signed 16-bit offset measured from the end of
  // the instruction (akao_seq.cpp, the `case 0xEE`/`0xEF`/`0xF0`/`0xF1` site and `measureCoverage`).
  return opcode == 0xEE || opcode == 0xEF || opcode == 0xF0 || opcode == 0xF1;
}

std::string eventTitle(int trackNumber, const Event& event, const Sequence& sequence) {
  const std::string where =
      "Track " + dec(trackNumber) + ", tick " + dec(event.tick) + ": ";
  switch (event.category) {
    case Category::Note:
      return where + "note " + noteText(event.key, event.deltaTime);
    case Category::Tie:
      return where + "tie " + lengthText(event.deltaTime);
    case Category::Rest:
      return where + "rest " + lengthText(event.deltaTime);
    case Category::Control:
    case Category::Loop:
    case Category::Jump:
    case Category::End:
    case Category::Tempo:
    case Category::Meter:
    case Category::Unknown:
      break;
  }
  std::string text = where + event.mnemonic;
  if (isBranchOpcode(event.opcode)) {
    if (event.opcode == 0xF0 || event.opcode == 0xF1) {
      text += " count " + dec(event.raw[0]);
    }
    text += " to sequence " + hex(event.target) + " (address " +
            hex(sequence.vma + event.target) + ")";
  } else if (event.operandBytes >= 1) {
    text += " " + dec(event.operand);
    if (event.operandBytes >= 2 && event.signedOperand != event.operand) {
      text += " (signed " + dec(event.signedOperand) + ")";
    }
  }
  return text;
}

std::string branchRule(const Sequence& sequence, const Event& event) {
  const std::uint32_t after =
      event.offset + 1u + static_cast<std::uint32_t>(event.operandBytes);
  return "The two trailing operand bytes are a SIGNED 16-bit offset measured from the byte AFTER "
         "the instruction, not from the instruction's first byte: after " + hex(after) + " the "
         "offset " + dec(event.signedOperand) + " gives sequence-relative target " +
         hex(event.target) + " (PSX address " + hex(sequence.vma + event.target) + "). " +
         (event.opcode == 0xEE
              ? "0xEE is unconditional: the decoder always follows it."
              : event.opcode == 0xEF
                    ? "0xEF is the CPU-conditional branch this decoder follows as NOT taken; the "
                      "destination below is the arm it does not walk on the first pass."
                    : event.opcode == 0xF0
                          ? "0xF0 LoopBranch is taken on the LAST pass of the enclosing loop."
                          : "0xF1 LoopBreak is a conditional early exit from the enclosing loop.");
}

std::string eventDetail(const Event& event) {
  switch (event.opcode) {
    case 0xA0:
      return "End of track: the driver stops reading this stream at this byte, so nothing after it "
             "in the stream belongs to this track.";
    case 0xA1:
      return "ProgramChange: one operand byte selects the instrument (program) this track's voice "
             "uses. Every note after it sounds with that program until the next change.";
    case 0xA2:
      return "NextNoteLength: the operand overrides the delta of the NEXT note, tie or rest; that "
             "event's own encoded length index is ignored once.";
    case 0xA3:
      return "Volume: one operand, the track's volume in the driver's 0..127 range. 0 is silence, "
             "not 'unset'.";
    case 0xA4:
      return "PitchSlide: the first operand is the slide in semitones and the second its length in "
             "ticks; the driver glides the current note's pitch by that amount.";
    case 0xA5:
      return "Octave: bits 0..3 of the operand replace the octave register that note bytes are "
             "multiplied by (key = octave * 12 + pitch class).";
    case 0xA6:
      return "OctaveUp: increments the track's octave register by one.";
    case 0xA7:
      return "OctaveDown: decrements the track's octave register by one.";
    case 0xA8:
      return "Expression: one operand, a secondary volume in the 0..127 range, applied on top of "
             "the track volume.";
    case 0xAA:
      return "Pan: one operand; 0x40 is centre and larger values move the voice right in the "
             "driver's panning table.";
    case 0xB3:
      return "ResetAdsr: reloads the selected instrument's own envelope, discarding any per-track "
             "ADSR commands written before it.";
    case 0xC2:
      return "ReverbOn: routes this track into the PS1 SPU reverb unit.";
    case 0xC3:
      return "ReverbOff: removes this track from the reverb unit.";
    case 0xC8:
      return "LoopStart: opens a counted loop; the decoder records the loop point and continues "
             "into the loop body.";
    case 0xC9:
      return "LoopUntil: closes the counted loop opened by the matching LoopStart. Its operand is "
             "the pass count, and the format reads 0 as 256 passes (there is no infinite count).";
    case 0xCA:
      return "LoopAgain: jumps back to the enclosing LoopStart unconditionally, so the decoder's "
             "single-path walk stops there having reached a byte it has already decoded.";
    case 0xCC:
      return "SlurOn: the next note is not detached, so it sounds over the previous note.";
    case 0xCD:
      return "SlurOff: ends the slur run.";
    case 0xD0:
      return "LegatoOn: notes are not shortened by the driver's release gap.";
    case 0xD1:
      return "LegatoOff: ends the legato run.";
    case 0xE8:
      return "Tempo: the two operand bytes are the 16-bit period the player converts into BPM; the "
             "whole song shares one tempo, so this event is sequencer state rather than a voice.";
    case 0xEA:
      return "ReverbDepth: sets the reverb's wet depth for this track.";
    case 0xEC:
      return "DrumOn: switches this track into drum mode, where the note byte's pitch class "
             "selects a kit record instead of a pitched key.";
    case 0xED:
      return "DrumOff: returns the track to pitched notes.";
    case 0xEE:
    case 0xEF:
    case 0xF0:
    case 0xF1:
      return std::string();  // the branch rule needs the sequence; filled in by the caller
    case 0xF2:
      return "ProgramChangeNoAttack: selects a program without re-attacking the voice's envelope.";
    case 0xFD:
      return "TimeSignature: two operands describing the metre; the notation views read it as a "
             "metre marker.";
    case 0xFE:
      return "Measure: marks a measure boundary; the notation views step over it.";
    default:
      break;
  }
  switch (event.category) {
    case Category::Note:
      return "";
    case Category::Tie:
      return "Tie: this byte extends the previous note instead of starting a new one. The tie "
             "carries its own length, which is how this driver holds long notes.";
    case Category::Rest:
      return "Rest: advances the track's clock by the encoded length and sounds nothing.";
    case Category::Control:
      return "Control command '" + std::string(event.mnemonic) +
             "': the decoder's opcode table gives it " + dec(event.operandBytes) +
             " operand byte(s). Its operand's musical meaning belongs to the driver command it "
             "names (docs/02 section 2.13 lists the VERSION_1_0 set).";
    case Category::Loop:
      return "Loop command '" + std::string(event.mnemonic) +
             "': a control-flow marker with no pitch or duration of its own. The decoder records "
             "the loop point and, for a counted loop, walks the body once.";
    case Category::Jump:
      return "Branch command '" + std::string(event.mnemonic) +
             "': a control-flow transfer. The destination is computed in the detail of its "
             "operand bytes.";
    case Category::End:
      return "End of track: the driver stops reading this stream here.";
    case Category::Tempo:
      return "Tempo command '" + std::string(event.mnemonic) +
             "': sequencer state rather than a voice parameter; the whole song shares one tempo.";
    case Category::Meter:
      return "Metre command '" + std::string(event.mnemonic) +
             "': a notation marker with no effect on the sound.";
    case Category::Unknown:
      return "A recognised AKAO opcode whose meaning this build has not established; the decoder "
             "keeps its mnemonic and operand width so the walk stays in step.";
  }
  return "AKAO event.";
}

std::vector<ExplanationField> eventFields(const Event& event, const Sequence& sequence) {
  std::vector<ExplanationField> fields;
  fields.push_back(makeField("Category", akseq::codec::akao::categoryName(event.category)));
  fields.push_back(makeField("Opcode", hexByte(event.opcode)));
  fields.push_back(makeField("Sequence offset", hex(event.offset)));
  fields.push_back(makeField("Tick", dec(event.tick)));
  if (event.category == Category::Note || event.category == Category::Tie ||
      event.category == Category::Rest) {
    if (event.category == Category::Note) fields.push_back(makeField("Key", dec(event.key)));
    fields.push_back(makeField("Length", lengthText(event.deltaTime)));
    if (event.category != Category::Rest) {
      fields.push_back(makeField("Sounding ticks", dec(event.duration)));
    }
    return fields;
  }
  if (event.operandBytes >= 1) {
    fields.push_back(makeField("Operand", quotedHex(static_cast<std::uint64_t>(
                                               static_cast<std::uint32_t>(event.operand)))));
    if (event.operandBytes >= 2 && event.signedOperand != event.operand) {
      fields.push_back(makeField("Signed operand", dec(event.signedOperand)));
    }
    fields.push_back(makeField("Operand bytes", dec(event.operandBytes)));
  }
  if (isBranchOpcode(event.opcode)) {
    fields.push_back(makeField("Target (sequence)", hex(event.target)));
    fields.push_back(makeField("Target (address)", hex(sequence.vma + event.target)));
  }
  return fields;
}

// The detail of an AKAO note byte: the format rule, plus what the *written* delta is when an
// earlier 0xA2/0xDC changed it away from what this byte alone encodes.
std::string noteDetail(const Event& event) {
  const std::span<const std::uint16_t> table = akseq::codec::akao::deltaTimeTable();
  const std::int32_t fromByte =
      static_cast<std::int32_t>(table[static_cast<std::size_t>(event.opcode % 11)]);
  const std::string rule =
      "A note byte is pitch class * 11 + length index: this byte 0x" +
      std::string(hexByte(event.opcode)).substr(2) + " = class " +
      dec(static_cast<std::int32_t>(event.opcode) / 11) + ", index " +
      dec(static_cast<std::int32_t>(event.opcode) % 11) +
      ", so the delta-time table gives " + lengthText(fromByte) + ".";
  const std::string overridden =
      event.deltaTime == fromByte
          ? std::string()
          : " The written delta is " + lengthText(event.deltaTime) +
                " instead: an earlier 0xA2 NextNoteLength or 0xDC FixedDuration overrode the "
                "length this byte encodes.";
  if (event.category == Category::Note) {
    return rule + overridden + " The driver cuts two ticks off the sounding span, so the note "
                               "sounds " +
           dec(event.duration) + " ticks. Key " + dec(event.key) +
           " is octave * 12 + pitch class.";
  }
  if (event.category == Category::Tie) {
    return "A tie byte is class 12 (0x84..0x8E) over the same eleven lengths; it has no attack "
           "and extends the previous note by its own delta. " +
           rule + overridden;
  }
  return "A rest byte is class 13 (0x8F..0x99) over the same eleven lengths; the track clock "
         "advances by its delta and no voice sounds. " +
         rule + overridden;
}

// The detail of one AKAO operand byte.
std::string operandDetail(const Event& event, std::uint8_t index, const Sequence& sequence) {
  const std::uint8_t count = event.operandBytes;
  if (isBranchOpcode(event.opcode)) {
    if ((event.opcode == 0xF0 || event.opcode == 0xF1) && index == 0) {
      return "The FIRST operand of a 0xF0/0xF1 is a pass count byte (0 means 256), not part of the "
             "destination. The next two bytes carry the signed 16-bit offset.";
    }
    return branchRule(sequence, event);
  }
  const std::string width =
      count == 1 ? "The opcode table gives this command one operand byte."
                 : count == 2
                       ? "The opcode table gives this command two operand bytes, which the decoder "
                         "reads together as one little-endian 16-bit value."
                       : "The opcode table gives this command three operand bytes: a leading byte "
                         "field followed by a 16-bit value.";
  return "Operand " + dec(index + 1) + " of " + dec(count) + " for '" + event.mnemonic +
         "'. " + width;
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

ByteExplanation HexDocument::explain(std::uint64_t offset) const {
  ByteExplanation out;
  if (offset >= bytes_.size()) {
    out.offset = static_cast<std::uint32_t>(std::min<std::uint64_t>(offset, 0xFFFFFFFFu));
    out.address = addressAt(offset);
    out.role = ByteRole::Unknown;
    out.title = "Offset " + hex(offset) + " is outside this " + sizeText(bytes_.size()) +
                " document";
    out.detail =
        "The document has no byte at that offset, so there is nothing in the format to explain. "
        "A click past the end is a view bug rather than unknown data.";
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
    out.title = hex(out.address) + ": no annotation for this byte";
    out.detail =
        "No note and no region covers this byte: it lies outside every span this document "
        "describes, so the format has nothing to say about it here.";
  }
  if (out.title.empty()) out.title = hex(out.address) + ": no annotation for this byte";
  if (out.detail.empty()) {
    out.detail = "No decoded meaning for this byte; the format does not assign it a field.";
  }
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
                              joinLine(std::move(subtitle),
                                       "No AKAO image: the program image is empty, so there is no "
                                       "sequence to annotate.")));
    return document;
  }
  if (seq.offset >= image.size()) {
    document.setInfo(makeInfo(
        "sequence-image", std::move(title),
        joinLine(std::move(subtitle),
                 "No AKAO image: the decoded sequence starts at image offset " + hex(seq.offset) +
                     ", past the end of the " + sizeText(image.size()) + " image.")));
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
  region(0, imageSize, baseAddress, ByteRole::Unknown, "program image",
         "The flattened program image the sequence was decoded from. Only the AKAO sequence "
         "inside it (starting at " +
             hex(seq.offset) + ") has format structure, so these bytes carry no annotation.");

  const std::uint8_t* sequenceBytes = image.data() + seq.offset;
  const std::span<const std::uint8_t> sequence(sequenceBytes, length);

  std::vector<bool> claimed(length, false);

  // --- header, byte by byte ----------------------------------------------------------------
  const std::uint32_t headerBytes = std::min<std::uint32_t>(kAkaoHeaderBytes, lengthU);
  if (headerBytes > 0) {
    region(static_cast<std::uint32_t>(seq.offset), static_cast<std::uint32_t>(seq.offset) + headerBytes,
           seq.vma, ByteRole::Header, "AKAO sequence header",
           "The VERSION_1_0 header: \"AKAO\" signature, id, size, reverb type, BCD timestamp and "
           "the 24-bit track mask. The track pointer table follows at +0x14.");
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
          "AKAO signature byte " + dec(at + 1) + "/4: '" + std::string(1, letter) + "' (" +
              hexByte(value) + ")",
          "The four bytes \"AKAO\" identify a VERSION_1_0 sequence header. `findSequences` scans "
          "the program image for exactly these bytes, so this is where the sequence begins.",
          {makeField("Field", "signature"), makeField("Value", hexByte(value))});
    } else if (at < 0x06) {
      add(imageOffset, address, ByteRole::Header,
          "Sequence id byte " + dec(at - 3) + "/2: " + hexByte(value) + " (id " + dec(id) + ")",
          "A 16-bit identifier the driver reads; the decoder exposes it as Sequence::id. It does "
          "not affect playback in this build.",
          {makeField("Sequence id", dec(id))});
    } else if (at < 0x08) {
      add(imageOffset, address, ByteRole::Header,
          "Declared size byte " + dec(at - 5) + "/2: " + hexByte(value) + " (length " +
              hex(declaredLength) + ")",
          "The size field counts the sequence WITHOUT its first 16 bytes, so the stream occupies "
          "0x10 + size bytes from the header's first byte. The decoder validates that the whole "
          "declared length fits inside the image.",
          {makeField("Size", dec(declaredSize)), makeField("Length", hex(declaredLength))});
    } else if (at < 0x0A) {
      add(imageOffset, address, ByteRole::Header,
          "Reverb type byte " + dec(at - 7) + "/2: " + hexByte(value) + " (type " + dec(reverb) +
              ")",
          "Selects one of the PS1 SPU's reverb presets; the player maps the number to its preset "
          "table. FF7 songs use small values (0..9).",
          {makeField("Reverb type", dec(reverb))});
    } else if (at < 0x10) {
      add(imageOffset, address, ByteRole::Header,
          "Timestamp byte " + dec(at - 9) + "/6: " + hexByte(value),
          "The header carries a 6-byte BCD date: year, month, day, hour, minute, second, with the "
          "year offset from 1900. It decodes to \"" +
              stamp + "\".",
          {makeField("Timestamp", stamp)});
    } else {
      add(imageOffset, address, ByteRole::Header,
          "Track allocation bits byte " + dec(at - 15) + "/4: " + hexByte(value),
          "A bitmask of present tracks: bit v means track v exists. Only 24 bits are meaningful in "
          "VERSION_1_0, and the pointer table after the header has one 2-byte entry per set bit. "
          "This sequence has " +
              dec(trackBits) + " (0x" + hex(trackBits).substr(2) + "), i.e. " + dec(trackCount) +
              " track(s).",
          {makeField("Track bits", hex(trackBits)), makeField("Tracks", dec(trackCount))});
    }
  }

  // --- track pointer table ----------------------------------------------------------------
  const std::size_t pointerEntries = seq.tracks.size();
  const std::size_t pointerBytes = std::min<std::size_t>(
      pointerEntries * kAkaoPointerEntry, length > kAkaoPointerTable ? length - kAkaoPointerTable : 0);
  if (pointerBytes > 0) {
    region(static_cast<std::uint32_t>(seq.offset + kAkaoPointerTable),
           static_cast<std::uint32_t>(seq.offset + kAkaoPointerTable + pointerBytes), seq.vma + kAkaoPointerTable,
           ByteRole::PointerTable, "track pointer table",
           "One 2-byte entry per track. THE VALUE IS MEASURED FROM THE END OF ITS OWN SLOT, not "
           "from the table start: stream start = slot + 2 + stored value (sequence-relative).");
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
          "Track " + dec(trackIndex + 1) + " pointer " + (within == 0 ? "low" : "high") +
              " byte: " + hexByte(value) + " -> stream at sequence " + hex(destination),
          "The entry is at " + hex(slot) + " and its value is " + hex(stored) +
              ". The pointer is relative to the END of the two-byte slot, so the stream starts at "
              "slot " + hex(slot) + " + 2 + " + hex(stored) + " = sequence " + hex(destination) +
              ", image offset " + hex(static_cast<std::uint32_t>(seq.offset) + destination) +
              ", address " + hex(seq.vma + destination) + ".",
          {makeField("Track", dec(trackIndex + 1)), makeField("Stored offset", hex(stored)),
           makeField("Stream starts at", hex(destination)),
           makeField("Address", hex(seq.vma + destination))});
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
            "Track " + dec(trackNumber) + ", tick " + dec(event.tick) + ": " + event.mnemonic +
            " operand " + dec(operand + 1) + "/" + dec(event.operandBytes) + " = " + dec(value) +
            " (" + hexByte(value) + ")";
        std::vector<ExplanationField> operandFields = {
            makeField("Operand index", dec(operand + 1)), makeField("Value", dec(value)),
            makeField("Hex", hexByte(value))};
        if (isBranchOpcode(event.opcode)) {
          operandFields.push_back(makeField("Target (sequence)", hex(event.target)));
          operandFields.push_back(makeField("Target (address)", hex(seq.vma + event.target)));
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
        region(begin, end, seq.vma + track.offset, ByteRole::Unmapped,
               "track " + dec(trackNumber) + " stream",
               "Decoded track " + dec(trackNumber) + ": " + decSize(track.events.size()) +
                   " event(s), ends at tick " + dec(track.endTick) +
                   (track.reachedEnd ? " (terminated at End)"
                                     : track.loops ? " (loops: the walk returned to a decoded byte)"
                                                   : " (unresolved: the walk left no terminator)") +
                   ". Bytes of this span that no event claims are unreached, not unknown.");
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
           "unreached bytes",
           "Not reached by the decoder: a conditional-branch-only destination or an unused gap. "
           "The decoder follows one arm of 0xEF/0xF0/0xF1, so bytes reachable only through the "
           "other arm never appear in the decoded model; alignment padding looks the same.");
    add(begin, seq.vma + static_cast<std::uint32_t>(runStart), ByteRole::Unmapped,
        "Not reached by the decoder: " + decSize(runEnd - runStart) +
            " byte(s) inside the declared sequence",
        "These bytes are inside the sequence's declared length but no decoded event, header field "
        "or track pointer claims them. Either a conditional branch's other arm or unused alignment "
        "lives here; the format itself assigns them no meaning that this build can assert.",
        {makeField("Bytes", decSize(runEnd - runStart))});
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
                 "Not a PSF: the file is " + sizeText(fileBytes.size()) +
                     ", smaller than the 16-byte PSF container header, so no field can be read.")));
    return document;
  }

  const std::uint64_t expected =
      static_cast<std::uint64_t>(headerBytes) + parsed.header.reservedSize + parsed.header.programSize;
  if (expected > fileBytes.size()) {
    document.setInfo(makeInfo(
        "psf", std::move(title),
        joinLine(std::string(),
                 "Inconsistent PSF: the parsed header describes " + hex(expected) + " bytes (" +
                     dec(headerBytes) + " header + " + dec(parsed.header.reservedSize) +
                     " reserved + " + dec(parsed.header.programSize) + " program) but the buffer is " +
                     sizeText(fileBytes.size()) + "; not annotating a file whose parsed model and "
                     "bytes disagree.")));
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

  info.subtitle = "PSF1 container: " + decSize(parsed.header.reservedSize) + " reserved byte(s), " +
                  decSize(parsed.header.programSize) + " stored program byte(s) decompressing to " +
                  decSize(parsed.exe.size()) + ", " + decSize(parsed.tags.items.size()) +
                  " tag(s), " + sizeText(totalSize) + ".";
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

  region(0, 16, ByteRole::Container, "PSF container header",
         "The 16-byte PSF1 header: signature, version, reserved size, stored program size and the "
         "CRC-32 of the STORED (compressed) program bytes.");

  // --- the 16 header bytes, field by field --------------------------------------------------
  const std::uint8_t version = fileBytes[3];
  const std::uint32_t reservedSize = readLe32(fileBytes, 4);
  const std::uint32_t programSize = readLe32(fileBytes, 8);
  const std::uint32_t storedCrc = readLe32(fileBytes, 12);
  for (std::uint32_t at = 0; at < 16; ++at) {
    const std::uint8_t value = fileBytes[at];
    if (at < 3) {
      add(at, ByteRole::Container,
          std::string("PSF signature byte ") + dec(at + 1) + "/3: '" +
              std::string(1, static_cast<char>(value)) + "' (" + hexByte(value) + ")",
          "The first three bytes of a PSF1 file must be \"PSF\"; `parse` refuses anything else. "
          "They are followed by a version byte rather than a fourth signature character.",
          {makeField("Field", "signature")});
    } else if (at == 3) {
      add(at, ByteRole::Container,
          "Version byte: " + hexByte(value) + " (" +
              (version == akseq::psf::kPsf1Version ? "PSF1, PlayStation" : "not PSF1") + ")",
          "0x01 means the PlayStation PSF1 container this project reads; PSF2 and the other "
          "console variants use different versions and are out of scope.",
          {makeField("Version", hexByte(version))});
    } else if (at < 8) {
      add(at, ByteRole::Container,
          "Reserved size byte " + dec(at - 3) + "/4: " + hexByte(value) + " (R = " +
              dec(reservedSize) + ")",
          "Little-endian u32: how many reserved bytes follow the 16-byte header. The container "
          "reads and preserves them verbatim; their conventional contents are undocumented.",
          {makeField("Reserved size", quotedHex(reservedSize))});
    } else if (at < 12) {
      add(at, ByteRole::Container,
          "Program size byte " + dec(at - 7) + "/4: " + hexByte(value) + " (N = " +
              dec(programSize) + ")",
          "Little-endian u32: the STORED program length, i.e. after compression. The spec caps it "
          "at 2033664 bytes; `parse` refuses anything larger.",
          {makeField("Program size", quotedHex(programSize))});
    } else {
      add(at, ByteRole::Container,
          "CRC-32 byte " + dec(at - 11) + "/4: " + hexByte(value) + " (0x" +
              hex(storedCrc).substr(2) + ")",
          "Little-endian u32 CRC-32 over the STORED program bytes, not the decompressed ones; "
          "`parse` recomputes it and refuses a mismatch.",
          {makeField("CRC-32", hex(storedCrc))});
    }
  }

  // --- reserved bytes -----------------------------------------------------------------------
  if (reservedSize > 0) {
    region(u64ToU32(reservedStart), u64ToU32(programStart), ByteRole::Container,
           "reserved bytes (R)",
           dec(reservedSize) +
               " bytes read and preserved verbatim by the container. No field of the PSF1 format "
               "is defined inside them, so they are shown as data rather than given a meaning.");
    add(u64ToU32(reservedStart), ByteRole::Container,
        "Reserved area: " + sizeText(reservedSize) + " after the 16-byte header",
        "R bytes from the header's reserved-size field. The PSF contract is that a writer copies "
        "them unchanged; this build does not interpret them.");
  }

  // --- the stored program -------------------------------------------------------------------
  if (programSize > 0) {
    region(u64ToU32(programStart), u64ToU32(tagStart), ByteRole::ContainerData,
           "program payload (" + (parsed.program.size() >= 2 ? hexByte(parsed.program[0]) + " " +
                                                              hexByte(parsed.program[1])
                                                            : std::string("N bytes")) +
               ")",
           "The stored program: " + sizeText(programSize) +
               ". The payload is normally a zlib stream whose decompressed content is a PS-X EXE "
               "image; the tag section follows it.");
    const bool zlibHeader = parsed.program.size() >= 2 && parsed.program[0] == 0x78 &&
                            ((static_cast<unsigned int>(parsed.program[0]) << 8) +
                             parsed.program[1]) % 31 == 0;
    std::string compression;
    if (zlibHeader) {
      compression = "zlib stream (header " + hexByte(parsed.program[0]) + " " +
                    hexByte(parsed.program[1]) + "): decompresses to " +
                    sizeText(parsed.exe.size()) + ", the flattened PS-X EXE image.";
    } else {
      compression = "stored uncompressed: the first two bytes " +
                    (parsed.program.size() >= 2
                         ? hexByte(parsed.program[0]) + " " + hexByte(parsed.program[1])
                         : std::string("(payload too short)")) +
                    " are not a zlib header (0x78 0x..), so the " + sizeText(programSize) +
                    " are taken as the program itself.";
    }
    add(u64ToU32(programStart), ByteRole::ContainerData,
        "Stored program: " + sizeText(programSize) + ", " + (zlibHeader ? "zlib" : "uncompressed"),
        compression,
        {makeField("Stored size", quotedHex(programSize)),
         makeField("Decompressed size", decSize(parsed.exe.size())),
         makeField("Compression", zlibHeader ? "zlib" : "uncompressed")});
  }

  // --- the tag section ----------------------------------------------------------------------
  if (tagStart < totalSize) {
    const bool hasTagSignature = startsWith(fileBytes.subspan(tagStart), "[TAG]");
    region(u64ToU32(tagStart), u64ToU32(totalSize), ByteRole::Container,
           hasTagSignature ? "tag section ([TAG])" : "bytes after the program",
           hasTagSignature
               ? "The tag section: the five-byte \"[TAG]\" signature followed by key = value lines. "
                 "The player reads title/artist/length/fade from here."
               : "Trailing bytes after the program that do NOT begin with \"[TAG]\": presumably an "
                 "absent tag section. They are preserved verbatim, not interpreted.");
    if (hasTagSignature) {
      add(u64ToU32(tagStart), ByteRole::Container, "[TAG] tag-section signature",
          "Five bytes that open the tag section. Canonically the first tag text follows on the "
          "same line (no newline after the signature), and this file has " +
              decSize(parsed.tags.items.size()) + " tag(s).",
          {makeField("Tags", decSize(parsed.tags.items.size()))});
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
          std::string meaning =
              "A PSF tag line in the container's plain-text tag section: name = value. The player "
              "reads it as metadata, not as emulated state.";
          if (name == "title") {
            meaning = "The song title the playlist shows for this file.";
          } else if (name == "artist") {
            meaning = "The track's artist/composer credit, shown in the playlist.";
          } else if (name == "length") {
            meaning = "Playback length before the fade, as a time value (\"ss\", \"mm:ss\" or with "
                      "fractional seconds).";
          } else if (name == "fade") {
            meaning = "Fade-out time added after `length`, in the same time syntax.";
          } else if (name == "utf8") {
            meaning = "Non-standard flag used by PSF rips to declare that the tag text is UTF-8 "
                      "rather than CP932; present in all 90 FF7 fixtures.";
          } else if (name == "_lib") {
            meaning = "Names a library file the player must ALSO load (the driver/sample bank); a "
                      "self-contained export carries no _lib.";
          }
          region(u64ToU32(cursor), u64ToU32(regionEnd), ByteRole::Container, "tag: " + name,
                 "PSF tag \"" + name + "\" = \"" + value + "\".");
          add(u64ToU32(nameBegin), ByteRole::Container, "tag \"" + name + "\" = \"" + value + "\"",
              meaning, {makeField("Key", name), makeField("Value", value),
                        makeField("Bytes", decSize(lineStop - cursor))});
        } else {
          add(u64ToU32(nameBegin), ByteRole::Container, "unparsed tag line",
              "A non-empty line in the tag section with no '='; the PSF tag parser stores only "
              "name = value lines, so this text is preserved but not a tag.");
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

namespace {

// The S-DSP register map. The names are the hardware's own; the offsets below are what docs/24
// section 1 and docs/44 section 5.2 use, including the two the project had to correct (EON is
// $4D, not $3D — $3D is NON — and EFB is $0D, not $4D). A register with no name is padding.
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

const char* dspRegisterDetail(int reg) noexcept {
  const int offset = reg & 0x0F;
  const int block = reg >> 4;
  if (offset == 0) return "Voice volume, left channel: a signed 8-bit multiplier, positive only.";
  if (offset == 1) return "Voice volume, right channel.";
  if (offset == 2)
    return "Voice pitch rate, low byte. The rate is the 14-bit pair (PITCH L, PITCH H); 0x1000 is "
           "unity, i.e. the sample plays at its recorded rate.";
  if (offset == 3) return "Voice pitch rate, high byte (bits 0..5); bits 6..7 are unused.";
  if (offset == 4)
    return "Sample source number: the index into the sample directory (DIR) this voice reads.";
  if (offset == 5)
    return "ADSR envelope 1: bit 7 = decay enabled, bits 4..6 = attack rate, bit 3 = attack mode "
           "(linear/exponential), bits 0..2 = decay rate.";
  if (offset == 6) return "ADSR envelope 2: bits 5..7 = sustain level, bits 0..4 = sustain rate.";
  if (offset == 7)
    return "Direct gain, used when ADSR1's decay bit is clear: bits 0..4 = rate, bit 5 = mode, "
           "bits 6..7 unused.";
  if (offset == 8) return "Current envelope value 0..127, written by the hardware each sample.";
  if (offset == 9) return "Current voice output, signed 8-bit, written by the hardware (read-only).";
  if (offset == 0x0F)
    return "Echo FIR filter coefficient (signed 8-bit). The eight taps filter the echo feedback "
           "path; FIR taps are shared by every voice.";
  if (offset == 0x0C) {
    switch (block) {
      case 0: return "Main output volume, left channel, 0..127.";
      case 1: return "Main output volume, right channel, 0..127.";
      case 2: return "Echo output volume, left channel, 0..127.";
      case 3: return "Echo output volume, right channel, 0..127.";
      case 4: return "Key-on flags: setting bit v starts voice v; the DSP clears the written bits "
                     "after one sample.";
      case 5: return "Key-off flags: setting bit v releases voice v; cleared after one sample.";
      case 6: return "DSP flags: bits 0..4 noise clock, bit 5 echo write disable, bit 6 mute, "
                     "bit 7 soft reset.";
      default: return "End-of-sample flags: bit v is set when voice v's sample has ended "
                      "(read-only).";
    }
  }
  if (offset == 0x0D) {
    switch (block) {
      case 0: return "Echo feedback volume 0..127; the echo input is multiplied by EFB/128.";
      case 2: return "Pitch modulation mask: bit v makes voice v's pitch modulate voice v+1.";
      case 3: return "Noise mask: bit v replaces voice v's waveform with the noise generator.";
      case 4: return "Echo enable mask: bit v routes voice v's output into the echo unit. FF5's "
                     "37 distinct masks live here.";
      case 5: return "Sample directory page: the 4-byte directory entries begin at ARAM "
                     "(DIR << 8).";
      case 6: return "Echo buffer start page: the echo ring buffer begins at ARAM (ESA << 8).";
      case 7: return "Echo delay: bits 0..3 give the buffer length in 0x800-byte (16 ms) units; "
                     "bits 4..7 are unused.";
      default: return "Unused global register.";
    }
  }
  return "Unused register in the S-DSP register map.";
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
    if (kib >= 1024) return std::to_string(kib / 1024) + " MiB (code " + hexByte(code) + ")";
    return std::to_string(kib) + " KiB (code " + hexByte(code) + ")";
  }
  return "size code " + hexByte(code) + " (outside the documented 0x07..0x0D range)";
}

std::string snesSramSizeText(std::uint8_t code) {
  if (code == 0) return "none (code 0x00)";
  if (code <= 0x0A) return std::to_string(1u << code) + " KiB (code " + hexByte(code) + ")";
  return "SRAM size code " + hexByte(code) + " (outside the documented range)";
}

std::string snesRegionText(std::uint8_t code) {
  static const char* const kRegions[16] = {
      "Japan",         "USA/North America", "Europe",     "Sweden",     "Finland",
      "Denmark",       "France",            "Netherlands", "Norway",    "Poland",
      "Germany",       "Italy",             "China",      "Indonesia", "South Korea",
      "international"};
  const std::string name = code < 16 ? kRegions[code] : "unknown region code";
  const std::string timing = (code & 0x01) != 0 ? "50 Hz PAL" : "60 Hz NTSC";
  return name + " (code " + hexByte(code) + "), " + timing;
}

std::string cartridgeTypeText(std::uint8_t code) {
  if (code == 0) return "ROM only (0x00)";
  if (code == 0x02) return "ROM + SRAM (0x02)";
  if (code == 0x03) return "ROM + SRAM + co-processor (0x03)";
  if (code == 0x05) return "ROM + RAM + co-processor (0x05)";
  return "cartridge type " + hexByte(code) + " (not in the common set)";
}

}  // namespace

HexDocument HexDocument::spcContainer(std::span<const std::uint8_t> fileBytes, std::string title) {
  HexDocument document;
  if (fileBytes.size() < akseq::codec::snes::kSpcMinSize) {
    // Short files fall back to the header-only view below when there is at least a full header;
    // less than that is not a partial snapshot but a different file.
    if (fileBytes.size() < kSpcHeaderBytes) {
      document.setInfo(makeInfo(
          "spc", std::move(title),
          joinLine(std::string(), "Not a .spc: the file is " + sizeText(fileBytes.size()) +
                                      ", smaller than the 0x100-byte SPC header; the 64 KiB ARAM "
                                      "block and DSP register file cannot be there, so no bytes are "
                                      "shown.")));
      return document;
    }
  }
  if (fileBytes.size() >= kSpcSignatureBytes &&
      !startsWith(fileBytes, kSpcSignature)) {
    document.setInfo(makeInfo(
        "spc", std::move(title),
        joinLine(std::string(),
                 "Not an SPC snapshot: the 27-byte signature \"SNES-SPC700 Sound File Data\" is "
                 "missing at offset 0, which `loadSpc` refuses as BadSignature.")));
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
    subtitle = "Short .spc: the file is " + sizeText(totalSize) +
               ", but a complete snapshot is 0x10200 bytes (64 KiB ARAM plus 128 DSP registers); "
               "loadSpc refused it with " +
               std::string(akseq::base::codeName(loaded.error.code)) + " (" + loaded.error.detail +
               "). Only the header bytes present are annotated.";
  }

  // --- the 0x100-byte header ----------------------------------------------------------------
  if (totalSize > 0) {
    const std::uint32_t headerEnd = u32(std::min<std::size_t>(totalSize, kSpcHeaderBytes));
    region(0, headerEnd, 0, ByteRole::Header, "SPC snapshot header",
           "The .spc container's 0x100-byte header: the 27-byte signature, the ID666 tag fields "
           "and the SPC700's register state at dump time. ARAM begins at file offset 0x100.");
    add(0, 0, ByteRole::Header, "SPC signature: \"SNES-SPC700 Sound File Data\"",
        "The 27 bytes `loadSpc` compares exactly. A .spc is a snapshot of the SPC700's state, so "
        "the file is the console's own memory rather than a music format.",
        {makeField("Signature", "SNES-SPC700 Sound File Data")});

    // The 0x1B..0x25 area: marker bytes and the ID666 tag-format version. The layout is the one
    // docs/44 section 2.1 measured on 68 snapshots (0x1E..0x20 = ".30", 0x21..0x23 = 1A 1A 1A,
    // 0x24 = version minor); loadSpc reads the CPU state from 0x25.
    if (totalSize >= 0x1D) {
      region(0x1B, u32(std::min<std::size_t>(totalSize, 0x1D)), 0x1B, ByteRole::Header,
             "ID666 marker bytes",
             "Two 0x1A bytes separate the signature from the ID666 tag-format version.");
      add(0x1B, 0x1B, ByteRole::Header,
          "ID666 marker byte: " + hexByte(byteAt(fileBytes, 0x1B)) + " " +
              hexByte(byteAt(fileBytes, 0x1C)),
          "Canonical dumps carry 0x1A 0x1A here; the snapshot format uses 0x1A as a field "
          "separator in this header.");
    }
    if (totalSize >= 0x25) {
      const std::string tagVersion = asciiText(fileBytes.subspan(0x1D, 4));
      region(0x1D, 0x25, 0x1D, ByteRole::Header, "ID666 tag-format version",
             "The four ASCII characters naming the ID666 tag format, and the marker/version bytes "
             "between it and the CPU state.");
      add(0x1D, 0x1D, ByteRole::Header,
          "ID666 tag format: \"" + tagVersion + "\"",
          "Four ASCII bytes; \"0.30\" is the common form (docs/44 section 2.1 measured \"0.30\" in "
          "all 68 fixtures). It names which optional ID666 tag fields the header claims to carry.",
          {makeField("Tag format", tagVersion)});
      add(0x21, 0x21, ByteRole::Header,
          "ID666 marker bytes: " + hexByte(byteAt(fileBytes, 0x21)) + " " +
              hexByte(byteAt(fileBytes, 0x22)) + " " + hexByte(byteAt(fileBytes, 0x23)),
          "Canonical dumps carry 0x1A 0x1A 0x1A here, immediately before the version-minor byte.");
      add(0x24, 0x24, ByteRole::Header,
          "Version minor byte: " + hexByte(byteAt(fileBytes, 0x24)),
          "docs/44 section 2.1: this byte is 0x1E in all 68 fixtures and is the version-minor "
          "byte, NOT the ID666-presence flag it is sometimes described as.");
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
    region(0x25, 0x2C, 0x25, ByteRole::Header, "SPC700 CPU registers",
           "The SPC700's register state at the moment of the dump: PC, A, X, Y, PSW and SP. "
           "`loadSpc` reads PC from 0x25, which is the offset the format actually uses.");
    add(0x25, 0x25, ByteRole::Header, "Initial program counter: 0x" + hex(pc).substr(2),
        "Little-endian u16 at 0x25: where the SPC700 begins executing when the snapshot is "
        "loaded. `loadSpc` reads exactly this offset (the published 0x26 layout is one byte late "
        "and reads a different value in every fixture).",
        {makeField("PC", hex(pc))});
    add(0x27, 0x27, ByteRole::Header, "Register A: " + hexByte(a),
        "The SPC700 accumulator at dump time.", {makeField("A", hexByte(a))});
    add(0x28, 0x28, ByteRole::Header, "Register X: " + hexByte(x),
        "The SPC700 X index register at dump time.", {makeField("X", hexByte(x))});
    add(0x29, 0x29, ByteRole::Header, "Register Y: " + hexByte(y),
        "The SPC700 Y index register at dump time.", {makeField("Y", hexByte(y))});
    add(0x2A, 0x2A, ByteRole::Header, "Program status word: " + hexByte(psw),
        "The SPC700's flags (N V P B H I Z C) at dump time.", {makeField("PSW", hexByte(psw))});
    add(0x2B, 0x2B, ByteRole::Header, "Stack pointer: " + hexByte(sp),
        "The SPC700 stack pointer at dump time; a real stack reads near 0xFF.", {makeField("SP", hexByte(sp))});
  }

  // --- ID666 title / game title -------------------------------------------------------------
  if (totalSize >= akseq::codec::snes::kSpcTitleOffset + akseq::codec::snes::kSpcTitleSize) {
    const std::string songTitle = asciiText(fileBytes.subspan(akseq::codec::snes::kSpcTitleOffset, akseq::codec::snes::kSpcTitleSize));
    region(u32(akseq::codec::snes::kSpcTitleOffset), u32(akseq::codec::snes::kSpcTitleOffset + akseq::codec::snes::kSpcTitleSize), u32(akseq::codec::snes::kSpcTitleOffset),
           ByteRole::Header, "ID666 song title",
           "The 32-byte ID666 song-title field; `loadSpc` reads it into SpcFile::title.");
    add(u32(akseq::codec::snes::kSpcTitleOffset), u32(akseq::codec::snes::kSpcTitleOffset), ByteRole::Header,
        "ID666 song title: \"" + (songTitle.empty() ? std::string("(empty)") : songTitle) + "\"",
        "32 NUL-padded bytes at file offset 0x2E. This is metadata the emulator wrote, not "
        "console state.",
        {makeField("Title", songTitle)});
  }
  if (totalSize >= 0x4E + 32) {
    const std::string gameTitle = asciiText(fileBytes.subspan(0x4E, 32));
    region(0x4E, 0x6E, 0x4E, ByteRole::Header, "ID666 game title",
           "The 32-byte ID666 game-title field, conventionally at file offset 0x4E.");
    add(0x4E, 0x4E, ByteRole::Header,
        "ID666 game title: \"" + (gameTitle.empty() ? std::string("(empty)") : gameTitle) + "\"",
        "The cartridge's title as the snapshot's tag recorded it; a real FF4 fixture carries "
        "the game name here.", {makeField("Game title", gameTitle)});
  }
  if (totalSize > 0x6E) {
    region(0x6E, u32(std::min<std::size_t>(totalSize, kSpcHeaderBytes)), 0x6E, ByteRole::Header,
           "ID666 extended tag fields",
           "The rest of the 0x100-byte header: the optional ID666 fields (dumper, comments, "
           "date dumped, song length, fade length, artist ...). They are tag text, so they are "
           "not interpreted as emulated state here.");
  }

  // --- ARAM: file offset 0x100 + ARAM address ----------------------------------------------
  std::size_t aramTop = 0;
  if (totalSize > akseq::codec::snes::kSpcAramOffset) {
    aramTop = std::min<std::size_t>(totalSize, kSpcAramTop);
    region(u32(akseq::codec::snes::kSpcAramOffset), u32(aramTop), 0, ByteRole::Ram,
           "ARAM (64 KiB audio RAM)",
           "The SPC700's 64 KiB of audio RAM. THE FILE OFFSET IS 0x100 + THE ARAM ADDRESS, so "
           "file offset 0x1D14 is ARAM $1C14; the driver, the song data and the samples all live "
           "here at the addresses the hardware used.");
    add(u32(akseq::codec::snes::kSpcAramOffset), 0, ByteRole::Ram,
        "ARAM $0000: start of the 64 KiB audio RAM",
        "ARAM addresses run $0000..$FFFF and are stored at file offset 0x100 + address. The "
        "SPC700 zero page at $00..$FF holds the driver's state; its own code usually loads from "
        "$0200 upward.",
        {makeField("ARAM address", "0x0000")});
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
           u32(akseq::codec::snes::kSpcDspOffset), ByteRole::Dsp, "S-DSP registers",
           "The S-DSP's 128 hardware registers: 8 voice blocks of 16 bytes plus the global "
           "volume/echo/noise/directory registers interleaved at stride 0x10. These are the "
           "registers the DSP is executing with in this snapshot.");
    for (std::size_t reg = 0; reg < dspAvailable; ++reg) {
      const std::uint8_t value = fileBytes[akseq::codec::snes::kSpcDspOffset + reg];
      const std::uint32_t offset = u32(akseq::codec::snes::kSpcDspOffset + reg);
      const int registerIndex = static_cast<int>(reg);
      const char* name = dspRegisterName(registerIndex);
      const int block = registerIndex >> 4;
      const int within = registerIndex & 0x0F;
      std::vector<ExplanationField> fields = {makeField("Register", hex(reg)),
                                              makeField("Value", hexByte(value))};
      if (name == nullptr) {
        add(offset, offset, ByteRole::Dsp,
            "S-DSP register " + hex(reg) + ": unused (" + hexByte(value) + ")",
            "This address has no function in the S-DSP register map; the hardware keeps the last "
            "value written there and nothing reads it, so the byte is padding.",
            std::move(fields));
        continue;
      }
      if (within <= 9) {
        fields.push_back(makeField("Voice", dec(block)));
        add(offset, offset, ByteRole::Dsp,
            "S-DSP register " + hex(reg) + " (voice " + dec(block) + "): " + name + " = " +
                hexByte(value),
            dspRegisterDetail(registerIndex), std::move(fields));
      } else if (within == 0x0F) {
        fields.push_back(makeField("FIR tap", dec(block)));
        add(offset, offset, ByteRole::Dsp,
            "S-DSP register " + hex(reg) + " (FIR tap " + dec(block) + "): " + name + " = " +
                hexByte(value),
            dspRegisterDetail(registerIndex), std::move(fields));
      } else {
        add(offset, offset, ByteRole::Dsp,
            "S-DSP register " + hex(reg) + ": " + name + " = " + hexByte(value),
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
        aramRegion(0x0C, 0x1C, ByteRole::PointerTable, "zero-page track cursors",
                   "The eight u16 at dp $0C+2t are the driver's LIVE track cursors — where each "
                   "track had got to when the snapshot was taken, not necessarily its start.");
        for (int track = 0; track < 8; ++track) {
          const std::uint32_t at = 0x0C + 2u * static_cast<std::uint32_t>(track);
          const std::uint32_t value = readLe16(spc.aram, at);
          aramNote(at, ByteRole::PointerTable,
                   "Track " + dec(track + 1) + " live cursor: " +
                       (value == 0 ? std::string("unused (0x0000)") : "ARAM " + hex(value)),
                   "dp $0C + 2t is read by the driver's own interpreter (MOV A,$0C+X / MOVW "
                   "$2C,YA at ARAM $05A7). It points at the byte the track would execute next, so "
                   "a snapshot of a playing song shows a mid-pass value here; the song's true "
                   "start comes from the relocation header when one was recovered.",
                   {makeField("Track", dec(track + 1)), makeField("Live cursor", hex(value))});
        }

        // The relocation header the game copies in front of the song: [base][8 starts][end].
        if (song.trueTrackStartsRecovered && song.songHeaderAddress != 0 &&
            song.songDataStartAddress > song.songHeaderAddress &&
            song.songDataStartAddress <= 0x10000) {
          const std::uint32_t headerAddress = song.songHeaderAddress;
          aramRegion(headerAddress, song.songDataStartAddress, ByteRole::PointerTable,
                     "song relocation header",
                     "The header the game copies ahead of the song data: a data base, eight track "
                     "starts and the song end as 16-bit ROM addresses. Only DIFFERENCES between "
                     "the words are used, so the ROM is not needed to relocate them.");
          aramNote(headerAddress, ByteRole::PointerTable,
                   "Song data base (ROM address): " + hex(readLe16(spc.aram, headerAddress)),
                   "The 16-bit ROM address the song's data was copied from; the other words in "
                   "this header are relative to it.");
          for (int track = 0; track < 8; ++track) {
            const std::uint32_t at = headerAddress + 2u + 2u * static_cast<std::uint32_t>(track);
            const std::uint32_t romWord = readLe16(spc.aram, at);
            const std::uint32_t trueStart = song.trueTrackStarts[static_cast<std::size_t>(track)];
            aramNote(at, ByteRole::PointerTable,
                     "Track " + dec(track + 1) + " start: ROM " + hex(romWord) +
                         (trueStart == 0 ? " (unused)" : " -> ARAM " + hex(trueStart)),
                     trueStart == 0
                         ? "A zero start (or the end marker) means this track slot is unused."
                         : "The game relocates the ROM word by the difference from the base word, "
                           "so the track begins at ARAM " + hex(trueStart) +
                               ", which is what this build decodes from.",
                     {makeField("Track", dec(track + 1)), makeField("ROM word", hex(romWord)),
                      makeField("ARAM start", hex(trueStart))});
          }
          const std::uint32_t endAt = headerAddress + 0x12;
          aramNote(endAt, ByteRole::PointerTable,
                   "Song end (ROM address): " + hex(readLe16(spc.aram, endAt)),
                   "The last word of the relocation header: the song data's end as a 16-bit ROM "
                   "address, relocated like the track starts.");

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
          aramRegion(songBegin, songEnd, ByteRole::Unmapped, "song data (AKAO SNES V3 sequence)",
                     "The song's own ARAM range: the sequence bytes the driver interprets, from " +
                         hex(songBegin) + (song.trueTrackStartsRecovered
                                              ? " (track 0's true start, after the relocation header)"
                                              : " (the lowest live track cursor)") +
                         " to " + hex(songEnd) +
                         ". Gaps that no decoded event claims are unreached bytes, not plain data.");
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
            const char* className = akseq::codec::snes::ff5NoteClassName(note.cls);
            std::string noteTitle = "Track " + dec(trackNumber) + " @ tick " + dec(note.tick) +
                                ": " + className;
            if (note.cls == akseq::codec::snes::Ff5NoteClass::Note) {
              noteTitle += " " + noteName(note.key);
            }
            noteTitle += " (" + dec(note.duration) + " ticks)";
            std::string detail =
                "An FF5 note byte: noteIndex = opcode / 15, durationIndex = opcode % 15 indexes "
                "the driver's 15-byte duration table (ARAM $192F), and the track clock advances "
                "by that length. Key " +
                dec(note.key) + " = octave * 12 + noteIndex + transpose.";
            if (note.cls != akseq::codec::snes::Ff5NoteClass::Note) {
              detail += " The class's NAME is the one open question docs/44 section 3.2 leaves "
                        "flagged; this build calls it '" +
                        std::string(className) + "' per kFf5Index12IsTie.";
            }
            aramNote(note.address, ByteRole::Opcode, std::move(noteTitle), std::move(detail),
                     {makeField("Track", dec(trackNumber)), makeField("Tick", dec(note.tick)),
                      makeField("Key", dec(note.key)),
                      makeField("Duration", dec(note.duration) + " ticks"),
                      makeField("Class", className), makeField("Opcode", hexByte(note.opcode))},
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
            std::string eventTitleText = "Track " + dec(trackNumber) + " @ tick " + dec(event.tick) +
                                ": " + event.mnemonic;
            for (std::uint8_t operand = 0; operand < event.operandBytes; ++operand) {
              eventTitleText += " " + dec(event.raw[operand]);
            }
            aramNote(event.address, ByteRole::Opcode, std::move(eventTitleText),
                     "An AKAO SNES V3 command byte (0xD2..0xFF). Its operand count comes from the "
                     "driver's own command-length table, located in this snapshot; the meaning of "
                     "each operand is the command's business.",
                     {makeField("Track", dec(trackNumber)), makeField("Tick", dec(event.tick)),
                      makeField("Opcode", hexByte(event.opcode)),
                      makeField("Operands", dec(event.operandBytes))},
                     track.index, event.tick);
            for (std::uint8_t operand = 0; operand < event.operandBytes; ++operand) {
              const std::uint32_t at = static_cast<std::uint32_t>(event.address) + 1u + operand;
              if (at >= 0x10000) break;
              aramNote(at, ByteRole::Operand,
                       "Track " + dec(trackNumber) + " @ tick " + dec(event.tick) + ": " +
                           event.mnemonic + " operand " + dec(operand + 1) + "/" +
                           dec(event.operandBytes) + " = " + dec(event.raw[operand]),
                       "One operand byte of the command above it; the decoder consumes exactly the "
                       "width the driver's command-length table records.",
                       {makeField("Operand index", dec(operand + 1)),
                        makeField("Value", dec(event.raw[operand]))},
                       track.index, event.tick);
            }
            HexDocument::TimedEvent span;
            span.tick = event.tick;
            span.begin = u32(0x100u + event.address);
            span.end = span.begin + width;
            timeline.push_back(span);
          }

          if (trackEnd > track.startAddress) {
            aramRegion(track.startAddress, std::min(trackEnd, 0x10000u), ByteRole::Unmapped,
                       "track " + dec(trackNumber) + " stream",
                       "Decoded FF5 track " + dec(trackNumber) + ": " +
                           decSize(track.events.size()) + " command(s), " +
                           decSize(track.notes.size()) + " note byte(s), ends at tick " +
                           dec(track.endTick) +
                           (track.reachedEnd ? " (ended)"
                                             : track.loopsForever ? " (loops)"
                                                                  : " (unresolved)") +
                           ". Bytes of this span that no event claims are unreached, not unknown.");
          }
        }

        // The driver's own tables, as `locateFf5Tables` found them.
        const akseq::codec::snes::Ff5Tables& tables = song.tables;
        if (tables.noteLengthAddress != 0 && tables.noteLengths.size() == 15) {
          aramRegion(tables.noteLengthAddress, tables.noteLengthAddress + 15u, ByteRole::Driver,
                     "driver note-length table",
                     "The 15 one-byte note lengths at ARAM " + hex(tables.noteLengthAddress) +
                         ", indexed by opcode % 15 (PPQN 48). " +
                         (tables.noteLengthFromDriver
                              ? "Read from the driver's own bytes."
                              : "The documented fallback: the driver's copy was not located."));
          for (std::size_t i = 0; i < tables.noteLengths.size(); ++i) {
            aramNote(tables.noteLengthAddress + static_cast<std::uint32_t>(i), ByteRole::Driver,
                     "Note-length index " + dec(i) + " = " + dec(tables.noteLengths[i]) + " ticks",
                     "A note byte with durationIndex " + dec(i) + " advances the track clock by " +
                         dec(tables.noteLengths[i]) + " ticks.",
                     {makeField("Index", dec(i)),
                      makeField("Ticks", dec(tables.noteLengths[i]))});
          }
        }
        if (tables.commandLengthAddress != 0 && tables.commandLengths.size() == 46) {
          aramRegion(tables.commandLengthAddress, tables.commandLengthAddress + 46u,
                     ByteRole::Driver, "driver command-length table",
                     "The 46 operand widths for commands 0xD2..0xFF at ARAM " +
                         hex(tables.commandLengthAddress) + " (index = opcode - 0xD2).");
          for (std::size_t i = 0; i < tables.commandLengths.size(); ++i) {
            const std::uint8_t opcode = static_cast<std::uint8_t>(0xD2 + i);
            aramNote(tables.commandLengthAddress + static_cast<std::uint32_t>(i),
                     ByteRole::Driver,
                     "Command " + hexByte(opcode) + " operand width: " +
                         dec(tables.commandLengths[i]),
                     "How many operand bytes the driver consumes after command " + hexByte(opcode) +
                         ". A wrong width desynchronises the rest of the track, so the decoder "
                         "walks by this table rather than by a hardcoded copy.",
                     {makeField("Command", hexByte(opcode)),
                      makeField("Operands", dec(tables.commandLengths[i]))});
          }
        }
        if (tables.handlerTableAddress != 0 && tables.handlerAddresses.size() == 46) {
          aramRegion(tables.handlerTableAddress, tables.handlerTableAddress + 92u,
                     ByteRole::Driver, "driver command handler table",
                     "The 46 split 16-bit handler addresses (low bytes at base+2i, high at "
                     "base+2i+1); every one must land in the driver's code range $0200..$18FF. "
                     "This is where the driver's dispatch is proved to be the driver's.");
          aramNote(tables.handlerTableAddress, ByteRole::Driver,
                   "Command handler table: 46 entries from ARAM " + hex(tables.handlerTableAddress),
                   "One 16-bit code address per command 0xD2..0xFF. The decoder reads this table to "
                   "prove the operand-width table belongs to the same driver image.");
        }

        // The sample directory and each sample's measured BRR range.
        const std::vector<akseq::codec::snes::Ff5SampleDirectoryEntry> directory =
            akseq::codec::snes::readFf5SampleDirectory(spc);
        const std::uint32_t directoryBase = static_cast<std::uint32_t>(spc.dsp[0x5D]) << 8;
        if (!directory.empty() &&
            directoryBase + directory.size() * 4u <= 0x10000) {
          aramRegion(directoryBase,
                     directoryBase + static_cast<std::uint32_t>(directory.size()) * 4u,
                     ByteRole::PointerTable, "S-DSP sample directory",
                     "The 4-byte directory entries at ARAM " + hex(directoryBase) +
                         " (DSP DIR register $5D). Each entry is a u16 BRR start and a u16 LOOP "
                         "ADDRESS — not a length; the length is measured by walking 9-byte BRR "
                         "blocks to the END flag (docs/44 trap 6).");
          for (const akseq::codec::snes::Ff5SampleDirectoryEntry& entry : directory) {
            const std::uint32_t at = directoryBase + 4u * static_cast<std::uint32_t>(entry.index);
            if (!entry.present) {
              aramNote(at, ByteRole::PointerTable,
                       "Sample directory entry " + dec(entry.index) + ": empty (" +
                           hex(entry.start) + ")",
                       "A directory slot with no sample: the start word is 0xFFFF (or 0).");
              continue;
            }
            aramNote(at, ByteRole::PointerTable,
                     "Sample directory entry " + dec(entry.index) + ": start " + hex(entry.start) +
                         ", loop " + hex(entry.loop),
                     "BRR sample " + hex(entry.start) + ".." +
                         hex(static_cast<std::uint32_t>(entry.start) + entry.lengthBytes) + " (" +
                         decSize(entry.lengthBytes) + " measured). The second word is the loop "
                         "ADDRESS: for contiguous samples each entry's end is the next entry's "
                         "start, which is why the chaining looks like garbage when read as lengths.",
                     {makeField("Index", dec(entry.index)),
                      makeField("Start (ARAM)", hex(entry.start)),
                      makeField("Loop (ARAM)", hex(entry.loop)),
                      makeField("Length", decSize(entry.lengthBytes)),
                      makeField("Resident", entry.resident ? "yes" : "no")});
            if (entry.lengthBytes > 0 && entry.start >= 0x200 &&
                static_cast<std::uint32_t>(entry.start) + entry.lengthBytes <= 0x10000) {
              aramRegion(entry.start, static_cast<std::uint32_t>(entry.start) + entry.lengthBytes,
                         ByteRole::Sample, "sample " + dec(entry.index) + " BRR data",
                         "BRR sample data: " + decSize(entry.lengthBytes) + " bytes at ARAM " +
                             hex(entry.start) + ", ending at the block that carries the END flag.");
            }
          }
        }

        // The echo ring buffer the S-DSP is using, from the ESA/EDL registers.
        const std::uint32_t echoStart = static_cast<std::uint32_t>(spc.dsp[0x6D] & 0xFF) << 8;
        const std::uint32_t echoBytes = static_cast<std::uint32_t>(spc.dsp[0x7D] & 0x0F) * 0x800u;
        if (echoBytes > 0 && echoStart + echoBytes <= 0x10000) {
          aramRegion(echoStart, echoStart + echoBytes, ByteRole::Ram, "S-DSP echo buffer",
                     "The echo unit's ring buffer: ESA $6D = " + hexByte(spc.dsp[0x6D]) +
                         " puts its start at ARAM " + hex(echoStart) + ", and EDL $7D = " +
                         hexByte(spc.dsp[0x7D]) + " gives " + dec(echoBytes / 0x800u) +
                         " x 0x800 bytes = " + decSize(echoBytes) + " (16 ms per 0x800).");
          aramNote(echoStart, ByteRole::Ram, "Echo buffer start: ARAM " + hex(echoStart),
                   "The hardware's echo delay line begins here; its length is EDL * 0x800 bytes. "
                   "This memory is audio, not code or sequence data.",
                   {makeField("Start (ARAM)", hex(echoStart)),
                    makeField("Bytes", decSize(echoBytes))});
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
            aramRegion(runStart, runEnd, ByteRole::Unmapped, "unreached song bytes",
                       "Not reached by the decoder: a conditional-branch-only destination or an "
                       "unused gap in the song data. The walk follows one arm of $FA/$F9, so the "
                       "other arm's destination never appears in the decoded model.");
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
        subtitle = "FF5 (AKAO SNES V3) snapshot decoded: " + decSize(usedTracks) +
                   " track(s), " + decSize(song.noteCount) + " note(s); driver tables at " +
                   hex(tables.noteLengthAddress) + "/" + hex(tables.commandLengthAddress) + ", " +
                   decSize(directory.size()) +
                   " sample-directory entries — ARAM events annotated at their own addresses.";
        if (!song.trueTrackStartsRecovered) {
          subtitle += " The snapshot's live cursors were used as track starts: no relocation "
                      "header could be recovered.";
        }
      } else {
        subtitle = "FF5 (AKAO SNES V3) snapshot, but the song decode was refused with " +
                   std::string(akseq::base::codeName(decoded.error.code)) + " (" +
                   decoded.error.detail + "); only the generic .spc container is annotated.";
      }
    } else if (probe.looksLikeFf4Header) {
      // --- AKAO SNES V1 (FF4) -------------------------------------------------------------
      const akseq::base::Result<akseq::codec::snes::Ff4Song> decoded =
          akseq::codec::snes::decodeSpcSong(fileBytes);
      if (decoded.ok()) {
        const akseq::codec::snes::Ff4Song& song = decoded.value;
        std::vector<bool> claimed(0x10000, false);
        std::array<std::vector<HexDocument::TimedEvent>, 8> timelines;

        aramRegion(0x2000, 0x2010, ByteRole::PointerTable, "song track pointer table",
                   "FF4's song header: eight little-endian u16 track pointers at ARAM $2000; "
                   "0x0000 means the track is unused. FF5 does NOT use this layout.");
        for (int track = 0; track < 8; ++track) {
          const std::uint32_t at = 0x2000 + 2u * static_cast<std::uint32_t>(track);
          const std::uint32_t value = readLe16(spc.aram, at);
          aramNote(at, ByteRole::PointerTable,
                   "Track " + dec(track + 1) + " pointer: " +
                       (value == 0 ? std::string("unused (0x0000)") : "ARAM " + hex(value)),
                   value == 0 ? "A zero pointer means the driver never starts this track."
                              : "The track's stream begins at ARAM " + hex(value) +
                                    "; the decoder walks from here.",
                   {makeField("Track", dec(track + 1)), makeField("Pointer", hex(value))});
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
          aramRegion(rangeBegin, rangeEnd, ByteRole::Unmapped, "song data (AKAO SNES V1 sequence)",
                     "The song's own ARAM range as the decoded model spans it. Commands are "
                     "annotated at their own addresses; the FF4 decoder does not carry an address "
                     "for each NOTE, which is why note bytes are not annotated individually.");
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
            std::string eventTitleText = "Track " + dec(trackNumber) + " @ tick " + dec(event.tick) +
                                ": " + event.mnemonic;
            for (std::uint8_t operand = 0; operand < event.operandBytes; ++operand) {
              eventTitleText += " " + dec(event.raw[operand]);
            }
            aramNote(event.address, ByteRole::Opcode, std::move(eventTitleText),
                     "An AKAO SNES V1 command/event byte. Its operand width comes from the FF4 "
                     "driver's own command-length table, located in the snapshot.",
                     {makeField("Track", dec(trackNumber)), makeField("Tick", dec(event.tick)),
                      makeField("Opcode", hexByte(event.opcode)),
                      makeField("Operands", dec(event.operandBytes))},
                     track.index, event.tick);
            for (std::uint8_t operand = 0; operand < event.operandBytes; ++operand) {
              const std::uint32_t at = static_cast<std::uint32_t>(event.address) + 1u + operand;
              if (at >= 0x10000) break;
              aramNote(at, ByteRole::Operand,
                       "Track " + dec(trackNumber) + " @ tick " + dec(event.tick) + ": " +
                           event.mnemonic + " operand " + dec(operand + 1) + "/" +
                           dec(event.operandBytes) + " = " + dec(event.raw[operand]),
                       "One operand byte of the event above it; the decoder consumes exactly the "
                       "width the driver's command-length table records.",
                       {makeField("Operand index", dec(operand + 1)),
                        makeField("Value", dec(event.raw[operand]))},
                       track.index, event.tick);
            }
            HexDocument::TimedEvent span;
            span.tick = event.tick;
            span.begin = u32(0x100u + event.address);
            span.end = span.begin + width;
            timeline.push_back(span);
          }
          if (trackEnd > track.startAddress) {
            aramRegion(track.startAddress, std::min(trackEnd, 0x10000u), ByteRole::Unmapped,
                       "track " + dec(trackNumber) + " stream",
                       "Decoded FF4 track " + dec(trackNumber) + ": " +
                           decSize(track.events.size()) + " event(s), ends at tick " +
                           dec(track.endTick) +
                           (track.reachedEnd ? " (ended)"
                                             : track.loopsForever ? " (loops)"
                                                                  : " (unresolved)") +
                           ". Note bytes are not addressable in this decoder, so they are not "
                           "annotated here.");
          }
        }

        // The driver's tables: the note lengths (u16 each), the command operand widths and the
        // tuning words, all at the addresses `decodeSpcSong` located them at.
        const akseq::codec::snes::Ff4Tables& tables = song.tables;
        if (tables.noteLengthAddress != 0 && tables.noteLengths.size() == 15) {
          aramRegion(tables.noteLengthAddress, tables.noteLengthAddress + 30u, ByteRole::Driver,
                     "driver note-length table",
                     "The 15 little-endian u16 note lengths at ARAM " +
                         hex(tables.noteLengthAddress) + ", indexed by the note byte's duration "
                         "index (PPQN 48).");
          for (std::size_t i = 0; i < tables.noteLengths.size(); ++i) {
            aramNote(tables.noteLengthAddress + static_cast<std::uint32_t>(2 * i),
                     ByteRole::Driver,
                     "Note-length index " + dec(i) + " = " + dec(tables.noteLengths[i]) + " ticks",
                     "A note byte with durationIndex " + dec(i) + " advances the track clock by " +
                         dec(tables.noteLengths[i]) + " ticks.",
                     {makeField("Index", dec(i)),
                      makeField("Ticks", dec(tables.noteLengths[i]))});
          }
        }
        if (tables.commandLengthAddress != 0 && tables.commandLengths.size() == 48) {
          aramRegion(tables.commandLengthAddress, tables.commandLengthAddress + 48u,
                     ByteRole::Driver, "driver command-length table",
                     "The 48 operand widths for the FF4 driver's own command space, which starts "
                     "at command 0xD2 (index = command - 0xD2).");
          for (std::size_t i = 0; i < tables.commandLengths.size(); ++i) {
            aramNote(tables.commandLengthAddress + static_cast<std::uint32_t>(i), ByteRole::Driver,
                     "Command " + hexByte(static_cast<std::uint8_t>(0xD2 + i)) +
                         " operand width: " + dec(tables.commandLengths[i]),
                     "How many operand bytes the driver consumes after that command; a wrong width "
                     "desynchronises the rest of the track.",
                     {makeField("Operands", dec(tables.commandLengths[i]))});
          }
        }
        if (tables.tuningAddress != 0 && tables.tuningFromDriver) {
          aramRegion(tables.tuningAddress, tables.tuningAddress + 16u, ByteRole::Driver,
                     "driver tuning table",
                     "Eight little-endian u16 tuning words at ARAM " + hex(tables.tuningAddress) +
                         " used by the FF4 driver's pitch path.");
          aramNote(tables.tuningAddress, ByteRole::Driver,
                   "Tuning table: 8 x u16 from ARAM " + hex(tables.tuningAddress),
                   "The driver's own pitch tuning words; their meaning is per-note arithmetic, not "
                   "a sample's own tuning.");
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
            aramRegion(runStart, runEnd, ByteRole::Unmapped, "unreached song bytes",
                       "Not reached by the decoder: a branch-only destination, a note byte (whose "
                       "address the FF4 model does not carry) or an unused gap.");
            runStart = runEnd;
          }
        }

        for (std::vector<HexDocument::TimedEvent>& timeline : timelines) {
          document.addTimelineTrack(std::move(timeline));
        }

        subtitle = "FF4 (AKAO SNES V1) snapshot decoded: " + decSize(song.tracks.size()) +
                   " track(s), " + decSize(song.commandCounts.size()) + " distinct command(s); "
                   "the eight track pointers at ARAM $2000 and the driver's commands are "
                   "annotated at their own addresses. The FF4 decoder records addresses for "
                   "COMMANDS only, so per-note bytes are not annotated — an honest limit of that "
                   "model, not of this view.";
      } else {
        subtitle = "FF4 (AKAO SNES V1) snapshot, but the song decode was refused with " +
                   std::string(akseq::base::codeName(decoded.error.code)) + " (" +
                   decoded.error.detail + "); only the generic .spc container is annotated.";
      }
    } else {
      subtitle = "Generic .spc container annotations only: the driver inside was not recognised "
                 "as FF5 (AKAO V3) or FF4 (AKAO V1). " +
                 (probe.reason.empty() ? std::string("The V3 driver image did not match and no "
                                                     "eight-pointer track header was found at "
                                                     "ARAM $2000.")
                                       : probe.reason);
    }
  }

  if (subtitle.empty()) {
    subtitle = "SPC snapshot: " + sizeText(totalSize) +
               " = 0x100 header + 64 KiB ARAM + 128 S-DSP registers, annotated by name.";
  }
  info.subtitle = std::move(subtitle);
  document.setInfo(std::move(info));

  // Bytes past the canonical 0x10200 are real file content (some tools append), but nothing in the
  // .spc format defines them.
  if (totalSize > kSpcDspTop) {
    region(u32(kSpcDspTop), u32(totalSize), u32(kSpcDspTop), ByteRole::Unknown,
           "trailing bytes",
           "Bytes past the canonical 0x10200-byte snapshot (0x100 header + 64 KiB ARAM + 128 DSP "
           "registers). The .spc format does not define them.");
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
        joinLine(std::string(), "Not an iNES image: the file is " + sizeText(romBytes.size()) +
                                    ", smaller than the 16-byte iNES header.")));
    return document;
  }
  if (!startsWith(romBytes, "NES") || romBytes[3] != 0x1A) {
    document.setInfo(makeInfo(
        "nes-rom", std::move(title),
        joinLine(std::string(), "Not an iNES image: the \"NES\" + 0x1A signature is missing at "
                                    "offset 0, so the header fields would be invented.")));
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

  info.subtitle = "iNES image: " + dec(prgBanks) + " PRG x 16 KiB, " + dec(chrBanks) +
                  " CHR x 8 KiB, mapper " + dec(mapper) +
                  (hasTrainer ? ", 512-byte trainer" : "") + "; engine bank " +
                  hex(probe.engineBankFileOffset) + " (" +
                  akseq::codec::nes::nesGameId(probe.game) + "). " + probe.detail;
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

  region(0, 16, ByteRole::RomHeader, "iNES header",
         "The 16-byte iNES container header: signature, PRG/CHR bank counts, flags and mapper "
         "number. This describes the cartridge image, not the music inside it.");

  const std::uint8_t flags6 = romBytes[6];
  const std::uint8_t flags7 = romBytes[7];
  const int mapperLow = (flags6 >> 4) & 0x0F;
  const int mapperHigh = (flags7 >> 4) & 0x0F;
  const std::string mirroring = (flags6 & 0x01) != 0 ? "vertical" : "horizontal";
  const bool battery = (flags6 & 0x02) != 0;
  const bool fourScreen = (flags6 & 0x08) != 0;
  const std::string nes20 =
      (flags7 & 0x0C) == 0x08 ? "NES 2.0 header (flags7 bits 2-3 = 10)" : "iNES 1.0 header";

  add(0, ByteRole::RomHeader, "iNES signature: \"NES\" + 0x1A",
      "Bytes 0..3 of every iNES image. \"NES\" followed by MS-DOS EOF (0x1A) is the container's "
      "own magic; it says nothing about which game the cartridge holds.",
      {makeField("Signature", "NES 0x1A")});
  add(3, ByteRole::RomHeader, "iNES signature terminator: 0x1A",
      "The fourth signature byte, the DOS end-of-file character the format borrowed.");
  add(4, ByteRole::RomHeader,
      "PRG-ROM size: " + dec(prgBanks) + " x 16 KiB banks (" + sizeText(prgBytes) + ")",
      "The program (CPU) ROM: 16 KiB units here, and the music driver's code and tables live "
      "somewhere inside it — the probe's `engineBankFileOffset` names the bank it identified.",
      {makeField("PRG banks (16 KiB)", dec(prgBanks))});
  add(5, ByteRole::RomHeader,
      "CHR-ROM size: " + dec(chrBanks) + " x 8 KiB banks (" + sizeText(chrBanks * 8192) + ")",
      "The character (PPU) ROM. 0 means 8 KiB of CHR-RAM, which a cartridge without CHR-ROM "
      "uses instead.",
      {makeField("CHR banks (8 KiB)", dec(chrBanks))});
  add(6, ByteRole::RomHeader,
      "Flags 6: " + hexByte(flags6) + " = mirroring " + mirroring +
          (battery ? ", battery-backed RAM" : "") + (hasTrainer ? ", trainer present" : "") +
          (fourScreen ? ", four-screen" : "") + ", mapper low nibble " + dec(mapperLow),
      "Bit 0 = mirroring (0 horizontal, 1 vertical), bit 1 = battery-backed PRG RAM, bit 2 = a "
      "512-byte trainer precedes the PRG data, bit 3 = four-screen nametable layout, bits 4..7 = "
      "the low nibble of the mapper number.",
      {makeField("Mirroring", mirroring), makeField("Battery", battery ? "yes" : "no"),
       makeField("Trainer", hasTrainer ? "yes" : "no"),
       makeField("Mapper low nibble", dec(mapperLow))});
  add(7, ByteRole::RomHeader,
      "Flags 7: " + hexByte(flags7) + "; mapper high nibble " + dec(mapperHigh) + ", " + nes20,
      "Bits 4..7 = the high nibble of the mapper number (mapper = high << 4 | low). Bits 2..3 "
      "are 0b10 in an NES 2.0 image; in iNES 1.0 those bits are expected to be zero. Bits 0..1 "
      "are console-type bits a plain iNES image ignores.",
      {makeField("Mapper high nibble", dec(mapperHigh)), makeField("Mapper", dec(mapper)),
       makeField("Header flavour", nes20)});
  for (std::uint32_t at = 8; at < 16; ++at) {
    add(at, ByteRole::RomHeader,
        "iNES header byte " + dec(at) + ": " + hexByte(romBytes[at]),
        "Reserved in a plain iNES 1.0 header (normally 0). NES 2.0 reassigns these bytes (mapper "
        "sub-number, PRG/CHR RAM shifts, console type), and this build reads only the 1.0 fields.");
  }

  if (hasTrainer) {
    region(u32(trainerStart), u32(std::min<std::size_t>(totalSize, trainerStart + kINesTrainerBytes)),
           ByteRole::RomData, "trainer (512 bytes)",
           "A 512-byte block the loader runs before the program. It is game-specific; the iNES "
           "header's flags6 bit 2 announced it.");
    add(u32(trainerStart), ByteRole::RomData, "Trainer: 512 bytes before the PRG ROM",
        "Some dumped cartridges carried a 512-byte trainer; its presence is a header flag, and "
        "the PRG banks therefore start after it.",
        {makeField("Bytes", dec(kINesTrainerBytes))});
  }
  if (prgBytes > 0) {
    region(u32(prgStart), u32(std::min<std::size_t>(totalSize, prgStart + prgBytes)),
           ByteRole::RomData, "PRG-ROM (" + dec(prgBanks) + " x 16 KiB)",
           "The 6502 program ROM. The music driver's code and pointer tables are inside these "
           "banks; no per-note meaning is annotated for the ROM bytes themselves.");
    // No note at prgStart on purpose: when the probe identified an engine bank there, its region
    // (same begin, added later) is the more specific answer, and a note here would outrank it.

  }
  if (chrBytes > 0 && chrStart < totalSize) {
    region(u32(chrStart), u32(std::min<std::size_t>(totalSize, chrStart + chrBytes)),
           ByteRole::RomData, "CHR-ROM (" + dec(chrBanks) + " x 8 KiB)",
           "The character (PPU) ROM: graphics tiles, not music data.");
    add(u32(chrStart), ByteRole::RomData,
        "CHR-ROM: " + dec(chrBanks) + " bank(s) of 8 KiB (" + sizeText(chrBytes) + ")",
        "The PPU's pattern data begins here.");
  }
  if (probe.engineBankFileOffset != 0 &&
      static_cast<std::size_t>(probe.engineBankFileOffset) + kINesPrgBankBytes <= totalSize &&
      probe.game != akseq::codec::nes::NesGame::Unknown) {
    region(u32(probe.engineBankFileOffset),
           u32(probe.engineBankFileOffset + kINesPrgBankBytes), ByteRole::Driver,
           std::string("engine bank (") + akseq::codec::nes::nesGameId(probe.game) + ")",
           "The 16 KiB bank in which this build identified the game's own music engine. The "
           "engine's decoders read their song tables at fixed addresses inside this bank; "
           "`decodeNesRomSong` is what turns a song from here into the editing model.");
    add(u32(probe.engineBankFileOffset), ByteRole::Driver,
        std::string("Engine bank: ") + akseq::codec::nes::nesGameId(probe.game) + " driver at " +
            hex(probe.engineBankFileOffset),
        "Probed by table signature, not by file name or header text: " + probe.detail,
        {makeField("Engine", akseq::codec::nes::nesGameId(probe.game)),
         makeField("Bank file offset", hex(probe.engineBankFileOffset))});
  }
  const std::size_t covered = prgStart + prgBytes + chrBytes;
  if (covered < totalSize) {
    region(u32(covered), u32(totalSize), ByteRole::Unknown, "trailing bytes",
           "Bytes after the PRG+CHR data the header describes; the iNES format does not define "
           "them (some dumps append data).");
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
    document.setInfo(makeInfo(
        "snes-rom", std::move(title),
        joinLine(std::string(), "Empty input: there are no cartridge bytes to annotate.")));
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
  region(0, u32(totalSize), ByteRole::RomData, "cartridge image",
         "The cartridge image as loaded. This build converts a ROM's music into its editing "
         "model and does not retain the music's per-note ROM addresses, so only the container "
         "header is annotated here — not individual notes or songs.");
  if (header.copierSkip != 0) {
    region(0, u32(std::min<std::size_t>(totalSize, header.copierSkip)), ByteRole::RomData,
           "copier header (" + dec(header.copierSkip) + " bytes)",
           "A 512-byte header some copier/ripping tools prepend (detected by the file size being "
           "0x8000 * N + 512). It is not cartridge data; every internal offset below is relative "
           "to the cartridge, i.e. after these bytes.");
    add(0, ByteRole::RomData, "Copier header: 512 bytes before the cartridge",
        "The file is 512 bytes longer than a whole number of 32 KiB cartridge banks, which is the "
        "copier header's signature; the SNES internal header is therefore at 0x7FC0 + 0x200.");
  }

  const std::string honestMusic =
      "No per-song annotations: this build converts a ROM's music into its editing model and does "
      "not retain the music's ROM addresses per note.";

  if (!header.found) {
    info.subtitle =
        std::string("No valid SNES internal header found: the map-mode and checksum/complement "
                    "tests failed at both 0x7FC0 (LoROM) and 0xFFC0 (HiROM), so the whole ") +
        sizeText(totalSize) + " are shown as cartridge data. " + honestMusic;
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

  info.subtitle = std::string(header.hiRom ? "SNES HiROM" : "SNES LoROM") +
                  " cartridge at file offset " + hex(h) +
                  (header.copierSkip != 0 ? " (after a 512-byte copier header)" : "") +
                  ": title \"" + gameTitle + "\", map mode " + hexByte(mapMode) + ", " +
                  snesRomSizeText(romSizeCode) + ", checksum " + hex(checksum) +
                  ". Only the cartridge header is annotated; " + honestMusic;
  document.setInfo(std::move(info));

  region(u32(h), u32(h + kSnesHeaderBytes), ByteRole::RomHeader,
         std::string("SNES internal header (") + (header.hiRom ? "HiROM" : "LoROM") + ")",
         "The cartridge's own 0x40-byte header: game title, map mode, memory sizes, region, "
         "checksum and the interrupt vectors. Its validity is what proves the header is here: the "
         "map-mode byte is one the hardware defines and checksum + complement = 0xFFFF.");

  add(u32(h), ByteRole::RomHeader, "Game title: \"" + gameTitle + "\"",
      "21 ASCII bytes at the start of the internal header; a real cartridge's title, padded with "
      "spaces. Used by emulators and ROM managers to label the image.",
      {makeField("Title", gameTitle)});
  add(u32(h + 0x15), ByteRole::RomHeader,
      "Map mode: " + hexByte(mapMode) + " (" + (header.hiRom ? "HiROM" : "LoROM") + " layout)",
      "Bits 0-3 put the ROM in the LoROM/HiROM address map and enable the option bits; the values "
      "0x20/0x21/0x22/0x23/0x25/0x30/0x35 are the ones a valid header uses. This build found the "
      "header at " +
          hex(h) + " using it.",
      {makeField("Map mode", hexByte(mapMode))});
  add(u32(h + 0x16), ByteRole::RomHeader, "Cartridge type: " + cartridgeTypeText(cartType),
      "Which extra chips (if any) the cartridge carries: plain ROM, SRAM, or a co-processor.",
      {makeField("Cartridge type", hexByte(cartType))});
  add(u32(h + 0x17), ByteRole::RomHeader, "ROM size: " + snesRomSizeText(romSizeCode),
      "A power-of-two code for the cartridge's ROM size: the size in KiB is 2^code (0x0B = 2 MiB, "
      "for example).",
      {makeField("ROM size", hexByte(romSizeCode))});
  add(u32(h + 0x18), ByteRole::RomHeader, "SRAM size: " + snesSramSizeText(sramCode),
      "The battery-backed save-RAM size, as a power-of-two code; 0 means the cartridge has none.",
      {makeField("SRAM size", hexByte(sramCode))});
  add(u32(h + 0x19), ByteRole::RomHeader, "Region: " + snesRegionText(regionCode),
      "The region byte names the market and, through its low bit, the TV timing the cartridge "
      "expects (60 Hz NTSC or 50 Hz PAL).",
      {makeField("Region", hexByte(regionCode))});
  add(u32(h + 0x1A), ByteRole::RomHeader, "Developer id: " + hexByte(developerId),
      "The cartridge manufacturer's ID byte, assigned by Nintendo.",
      {makeField("Developer id", hexByte(developerId))});
  add(u32(h + 0x1B), ByteRole::RomHeader, "Mask ROM version: " + dec(version),
      "The revision number of the mask ROM; 0 is the first release.",
      {makeField("Version", dec(version))});
  add(u32(h + 0x1C), ByteRole::RomHeader,
      "Checksum complement (low byte): " + hexByte(headerBytes[0x1C]),
      "The 16-bit one's complement of the checksum, stored little-endian at header + 0x1C. The "
      "two words must add to 0xFFFF.",
      {makeField("Complement", hex(complement))});
  add(u32(h + 0x1D), ByteRole::RomHeader,
      "Checksum complement (high byte): " + hexByte(headerBytes[0x1D]),
      "High byte of the 16-bit complement at header + 0x1C.", {makeField("Complement", hex(complement))});
  add(u32(h + 0x1E), ByteRole::RomHeader,
      "Checksum (low byte): " + hexByte(headerBytes[0x1E]),
      "The cartridge checksum, little-endian at header + 0x1E. Here checksum " + hex(checksum) +
          " + complement " + hex(complement) + " = 0xFFFF, which is what identified this window "
          "as a header.",
      {makeField("Checksum", hex(checksum))});
  add(u32(h + 0x1F), ByteRole::RomHeader,
      "Checksum (high byte): " + hexByte(headerBytes[0x1F]),
      "High byte of the 16-bit checksum at header + 0x1E.", {makeField("Checksum", hex(checksum))});
  region(u32(h + 0x20), u32(h + 0x40), ByteRole::RomHeader, "interrupt vectors",
         "The native and emulation-mode 6502 vectors (COP, BRK, ABORT, NMI, IRQ). The reset and "
         "IRQ/BRK entries at +0x3C..+0x3F are the two that matter to a loader.");
  add(u32(h + 0x3C), ByteRole::RomHeader,
      "Emulation RESET vector: " + hex(resetVector),
      "The 16-bit address the 65816 starts executing at out of reset (emulation mode), stored "
      "little-endian at header + 0x3C.",
      {makeField("RESET vector", hex(resetVector))});
  add(u32(h + 0x3D), ByteRole::RomHeader,
      "Emulation RESET vector (high byte): " + hexByte(headerBytes[0x3D]),
      "High byte of the reset vector at header + 0x3C.", {makeField("RESET vector", hex(resetVector))});
  add(u32(h + 0x3E), ByteRole::RomHeader,
      "Emulation IRQ/BRK vector: " + hex(irqVector),
      "The 16-bit address of the IRQ/BRK handler, stored little-endian at header + 0x3E.",
      {makeField("IRQ/BRK vector", hex(irqVector))});
  add(u32(h + 0x3F), ByteRole::RomHeader,
      "Emulation IRQ/BRK vector (high byte): " + hexByte(headerBytes[0x3F]),
      "High byte of the IRQ/BRK vector at header + 0x3E.",
      {makeField("IRQ/BRK vector", hex(irqVector))});

  document.finish();
  return document;
}

}  // namespace akseq::hexdoc
