// Akao Sequencer — control-event editing for source-byte documents (2026-11-20 input-driver audit; see the
// header for the ruling and the contracts). Everything here edits MODEL fields on the dialect's own events:
// never an AKAO byte offset, never a splice into the source stream.

#include "akseq/edit/source_control.h"

#include "akseq/codec/snes/ninspc_to_akao.h"  // ninSpcTempoPeriodFor: the measured N-SPC tempo law
#include "akseq/edit/effect_lanes.h"          // ninSpcDialectOf: Standard ($E0 base) vs Earlier ($DA base)
#include "akseq/edit/source_effects.h"
#include "akseq/edit/source_notes.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace akseq::edit {
namespace {

using codec::akao::Category;
using codec::akao::Event;
using codec::akao::Sequence;
using codec::akao::SourceDriver;
using codec::akao::Track;

bool isTimed(const Event& event) noexcept {
  return event.category == Category::Note || event.category == Category::Tie ||
         event.category == Category::Rest;
}

// The family's name, for a refusal that says WHICH driver has no such command. A sentence naming the driver is
// actionable; a sentence about "the source" is not (docs/158 §158.8).
std::string sourceDriverName(SourceDriver driver) {
  switch (driver) {
    case SourceDriver::NinSnes: return "N-SPC";
    case SourceDriver::SuzukiSnes: return "Suzuki SPC700";
    case SourceDriver::LufiaSnes: return "Neverland SPC700";
    case SourceDriver::Nes: return "NES 2A03";
    default: return "AKAO";
  }
}

std::size_t indexOfOffset(const Track& track, std::uint32_t offset) {
  for (std::size_t i = 0; i < track.events.size(); ++i) {
    if (track.events[i].offset == offset) return i;
  }
  return static_cast<std::size_t>(-1);
}

// The decoder's convenience fields, so a consumer that reads `operand` after an edit sees what a fresh decode
// of the same bytes would see (the same rule the AKAO `refreshOperandConvenience` follows).
void refreshOperandFields(Event& event) {
  if (event.operandBytes == 0) {
    event.operand = 0;
    event.signedOperand = 0;
  } else if (event.operandBytes == 1) {
    event.operand = event.raw[0];
    event.signedOperand = static_cast<std::int8_t>(event.raw[0]);
  } else if (event.operandBytes == 2) {
    const std::uint16_t value = static_cast<std::uint16_t>(event.raw[0] | (event.raw[1] << 8));
    event.operand = value;
    event.signedOperand = static_cast<std::int16_t>(value);
  } else {
    event.operand = event.raw[0];
    event.signedOperand = static_cast<std::int16_t>(event.raw[1] | (event.raw[2] << 8));
  }
}

// WHICH NEVERLAND COMMAND CARRIES ITS LENGTH FIRST. Those are the ones whose second field is a real field (a
// value, a target, a depth); every other multi-byte Neverland command starts with its SUB-OPCODE, so writing a
// caller's "second field" there would rewrite the command itself. (Decoded in lufia_spc.cpp: $F0..$F7 all take
// `dur, arg`; $FF takes `sub, arg`.)
bool lufiaLengthFirst(std::uint8_t opcode) noexcept {
  switch (opcode) {
    case 0xF0:
    case 0xF1:
    case 0xF2:
    case 0xF3:
    case 0xF4:
    case 0xF6:
    case 0xF7:
      return true;
    default:
      return false;
  }
}

// The raw byte a caller's AKAO-layout operand index names on this event. Returns -1 when the event cannot carry
// that field, which is a capability answer, not a source-read-only one.
int rawIndexFor(const Sequence& sequence, const Event& event, int operandIndex) {
  if (operandIndex < 0 || event.operandBytes == 0) return -1;
  if (sequence.driver != SourceDriver::LufiaSnes) {
    return operandIndex < event.operandBytes ? operandIndex : -1;
  }
  // A NEVERLAND COMMAND'S VALUE IS ITS LAST BYTE (notes/commands are length-prefixed). Index 0 is the value;
  // index 1 is the command's own length byte, and only for a command that HAS one.
  if (operandIndex == 0) return event.operandBytes - 1;
  if (operandIndex == 1 && event.operandBytes >= 2 && lufiaLengthFirst(event.opcode)) return 0;
  return -1;
}

// Branch targets are event INDICES, so a delete shifts them. Captured by the events' own offsets, restored
// after the erase (the same contract `source_notes.cpp` follows).
struct BranchCapture {
  std::uint32_t branchOffset = 0;
  std::uint32_t targetOffset = 0;
};

std::map<std::uint32_t, std::size_t> indexByOffset(const Track& track) {
  std::map<std::uint32_t, std::size_t> out;
  for (std::size_t i = 0; i < track.events.size(); ++i) {
    const Event& event = track.events[i];
    if (event.offset == 0) continue;  // synthesized events share offset 0 and are never branch targets
    out.emplace(event.offset, i);
  }
  return out;
}

std::vector<BranchCapture> captureBranches(const Track& track) {
  const std::map<std::uint32_t, std::size_t> byOffset = indexByOffset(track);
  std::vector<BranchCapture> out;
  for (const Event& event : track.events) {
    if (event.category != Category::Loop && event.category != Category::Jump) continue;
    if (event.mnemonic != nullptr && std::string(event.mnemonic) == "LoopStart") continue;
    if (event.target >= track.events.size()) continue;
    const std::uint32_t targetOffset = track.events[event.target].offset;
    if (targetOffset == 0) continue;
    out.push_back(BranchCapture{event.offset, targetOffset});
  }
  return out;
}

void restoreBranches(Track& track, const std::vector<BranchCapture>& captures) {
  if (captures.empty()) return;
  const std::map<std::uint32_t, std::size_t> index = indexByOffset(track);
  for (const BranchCapture& capture : captures) {
    const auto branch = index.find(capture.branchOffset);
    const auto target = index.find(capture.targetOffset);
    if (branch == index.end() || target == index.end()) continue;
    track.events[branch->second].target = static_cast<std::uint32_t>(target->second);
  }
}

void shiftBranchesForErase(Track& track, std::size_t first, std::size_t last) {
  for (Event& event : track.events) {
    if (event.category != Category::Loop && event.category != Category::Jump) continue;
    if (event.target > last) {
      event.target -= static_cast<std::uint32_t>(last - first + 1);
    } else if (event.target >= first) {
      event.target = static_cast<std::uint32_t>(first);
    }
  }
}

// The track list is in tick order for the writers, which pad forward and never rewind. A move re-inserts at the
// first event with a LATER tick, so two events on one tick keep their relative order.
void resortByTick(Track& track) {
  std::stable_sort(track.events.begin(), track.events.end(),
                   [](const Event& a, const Event& b) { return a.tick < b.tick; });
}

SourceControlResult failControl(SourceControlResult result, std::string detail) {
  result.detail = std::move(detail);
  return result;
}

// The AKAO effect opcodes the mixer/rack insert gestures ask for, mapped onto the tab families the dialect
// command tables know. Anything else is answered with a sentence that names the command.
std::optional<EffectKind> effectKindForAkaoOpcode(std::uint8_t opcode, const char* mnemonic) {  switch (opcode) {
    case 0xA3:  // Volume
    case 0xA8:  // Expression (the dialect's track volume)
    case 0xE0:  // the model's own volume command
      return EffectKind::Volume;
    case 0xAA:  // Pan
    case 0xAB:  // Pan fade target
      return EffectKind::Pan;
    default:
      break;
  }
  if (mnemonic != nullptr) {
    const std::string_view name(mnemonic);
    if (name == "Volume" || name == "Expression") return EffectKind::Volume;
    if (name == "Pan") return EffectKind::Pan;
  }
  return std::nullopt;
}

}  // namespace

SourceControlResult moveSourceControlEvent(Sequence& sequence, std::size_t trackIndex, std::uint32_t offset,
                                           std::int32_t newTick) {
  SourceControlResult result;
  if (trackIndex >= sequence.tracks.size()) {
    return failControl(result, "the track is out of range");
  }
  Track& track = sequence.tracks[trackIndex];
  const std::size_t index = indexOfOffset(track, offset);
  if (index == static_cast<std::size_t>(-1)) {
    return failControl(result, "no event sits at that address");
  }
  if (isTimed(track.events[index])) {
    return failControl(result, "that event is a timed note; moving it is the note gesture's job");
  }
  const std::int32_t wanted = std::max<std::int32_t>(0, newTick);
  const std::int32_t before = track.events[index].tick;
  if (wanted == before) {
    result.okValue = true;
    result.eventIndex = index;
    result.offset = offset;
    result.tick = before;
    result.detail = "the event is already at that tick";
    return result;
  }
  Event moved = track.events[index];
  moved.tick = wanted;
  track.events.erase(track.events.begin() + static_cast<std::ptrdiff_t>(index));
  const std::vector<BranchCapture> branches = captureBranches(track);
  std::size_t position = track.events.size();
  for (std::size_t i = 0; i < track.events.size(); ++i) {
    if (track.events[i].tick > wanted) {
      position = i;
      break;
    }
  }
  track.events.insert(track.events.begin() + static_cast<std::ptrdiff_t>(position), moved);
  // The move is a REORDER, so the branch indices shift exactly as a delete+insert does.
  for (Event& event : track.events) {
    if (event.category != Category::Loop && event.category != Category::Jump) continue;
    if (position < index && event.target > position && event.target <= index) event.target -= 1;
    if (position > index && event.target >= index && event.target < position) event.target += 1;
  }
  restoreBranches(track, branches);
  track.endTick = std::max(track.endTick, wanted);
  result.okValue = true;
  result.eventIndex = position;
  result.offset = offset;
  result.tick = wanted;
  result.detail = "moved from tick " + std::to_string(before) + " to " + std::to_string(wanted);
  return result;
}

SourceControlResult deleteSourceControlEvent(Sequence& sequence, std::size_t trackIndex,
                                             std::uint32_t offset) {
  SourceControlResult result;
  if (trackIndex >= sequence.tracks.size()) {
    return failControl(result, "the track is out of range");
  }
  Track& track = sequence.tracks[trackIndex];
  const std::size_t index = indexOfOffset(track, offset);
  if (index == static_cast<std::size_t>(-1)) {
    return failControl(result, "no event sits at that address");
  }
  if (isTimed(track.events[index])) {
    return failControl(result, "that event is a timed note; deleting it is the note gesture's job");
  }
  const std::vector<BranchCapture> branches = captureBranches(track);
  track.events.erase(track.events.begin() + static_cast<std::ptrdiff_t>(index));
  shiftBranchesForErase(track, index, index);
  restoreBranches(track, branches);
  result.okValue = true;
  result.eventIndex = index < track.events.size() ? index : 0;
  result.offset = offset;
  result.detail = "the command was removed";
  return result;
}

SourceControlResult setSourceControlOperand(Sequence& sequence, std::size_t trackIndex, std::uint32_t offset,
                                            int operandIndex, int value) {
  SourceControlResult result;
  if (trackIndex >= sequence.tracks.size()) {
    return failControl(result, "the track is out of range");
  }
  Track& track = sequence.tracks[trackIndex];
  const std::size_t index = indexOfOffset(track, offset);
  if (index == static_cast<std::size_t>(-1)) {
    return failControl(result, "no event sits at that address");
  }
  Event& event = track.events[index];
  if (isTimed(event)) {
    return failControl(result, "that event is a timed note; resizing it is the note gesture's job");
  }
  const int rawIndex = rawIndexFor(sequence, event, operandIndex);
  if (rawIndex < 0) {
    return failControl(result, sequence.driver == SourceDriver::LufiaSnes
                                  ? "this Neverland command has no such field to write"
                                  : "this command has no such operand byte");
  }
  const std::uint8_t byte = static_cast<std::uint8_t>(std::clamp(value, 0, 255));
  event.raw[static_cast<std::size_t>(rawIndex)] = byte;
  refreshOperandFields(event);
  // A Neverland length byte IS the command's duration, so the model's own timing fields follow it: leaving
  // them stale would make the event's tick and its written length disagree.
  if (sequence.driver == SourceDriver::LufiaSnes && rawIndex == 0 && event.operandBytes >= 2 &&
      lufiaLengthFirst(event.opcode) && event.category == Category::Control) {
    event.duration = byte;
    event.deltaTime = byte;
  }
  result.okValue = true;
  result.eventIndex = index;
  result.offset = offset;
  result.tick = event.tick;
  result.detail = "operand " + std::to_string(rawIndex) + " is now " + std::to_string(byte);
  return result;
}

SourceControlResult replaceSourceControlEvent(Sequence& sequence, std::size_t trackIndex,
                                              std::uint32_t offset, std::uint8_t opcode,
                                              std::span<const std::uint8_t> operands,
                                              const char* mnemonic) {
  (void)mnemonic;  // the dialect's own command keeps its own name; only its value is written
  SourceControlResult result;
  if (trackIndex >= sequence.tracks.size()) {
    return failControl(result, "the track is out of range");
  }
  Track& track = sequence.tracks[trackIndex];
  const std::size_t index = indexOfOffset(track, offset);
  if (index == static_cast<std::size_t>(-1)) {
    return failControl(result, "no event sits at that address");
  }
  Event& event = track.events[index];
  if (isTimed(event)) {
    return failControl(result, "that event is a timed note; a command cannot be written over it");
  }
  if (opcode == event.opcode) {
    // The same command: its operand bytes are the edit, exactly as the AKAO primitive would write them.
    for (std::size_t i = 0; i < operands.size() && i < event.raw.size(); ++i) {
      event.raw[i] = operands[i];
    }
    if (operands.size() > event.operandBytes) {
      event.operandBytes = static_cast<std::uint8_t>(std::min<std::size_t>(operands.size(), 3));
    }
    refreshOperandFields(event);
    result.okValue = true;
    result.eventIndex = index;
    result.offset = offset;
    result.tick = event.tick;
    result.detail = "the command's operands were rewritten";
    return result;
  }
  // A DIFFERENT command: the AKAO opcode cannot be written into a source model. The gesture that reaches this
  // is "change the level of this node" (the rack's Volume/Expression toggle), so the level - the last operand -
  // is written into the dialect's own value byte and the command itself is kept.
  if (operands.empty()) {
    return failControl(result, "that command cannot be replaced on this document");
  }
  auto written = setSourceControlOperand(sequence, trackIndex, offset, 0, operands.back());
  if (!written.ok()) return written;
  written.detail = std::string("the dialect's own command was kept and its value set to ") +
                   std::to_string(operands.back());
  return written;
}

SourceControlResult insertSourceControlEvent(Sequence& sequence, std::size_t trackIndex, std::int32_t tick,
                                             std::uint8_t opcode,
                                             std::span<const std::uint8_t> operands,
                                             const char* mnemonic) {
  SourceControlResult result;
  if (trackIndex >= sequence.tracks.size()) {
    return failControl(result, "the track is out of range");
  }
  const std::optional<EffectKind> kind = effectKindForAkaoOpcode(opcode, mnemonic);
  if (!kind.has_value()) {
    const std::string what = mnemonic != nullptr ? std::string("'") + mnemonic + "'" : "that command";
    return failControl(result,
                       what + " has no " + sourceDriverName(sequence.driver) +
                           " command this editor can add; the dialect's own commands are editable where the "
                           "song already uses them");
  }
  SourceEffectResult added = addSourceEffect(sequence, trackIndex, *kind, tick);
  if (!added.ok()) return failControl(result, added.detail);
  Event& inserted = sequence.tracks[trackIndex].events[added.insertedIndex];
  if (!operands.empty()) {
    const int valueIndex = static_cast<int>(inserted.operandBytes) - 1;
    if (valueIndex >= 0) {
      inserted.raw[static_cast<std::size_t>(valueIndex)] = operands.back();
      refreshOperandFields(inserted);
    }
  }
  result.okValue = true;
  result.eventIndex = added.insertedIndex;
  result.offset = inserted.offset;
  result.tick = inserted.tick;
  result.detail = std::string(inserted.mnemonic != nullptr ? inserted.mnemonic : "command") + " added";
  return result;
}

// THE SONG TEMPO IN THE DIALECT'S OWN COMMAND (N-SPC). The measured law is BPM = 625 * operand / 256
// (docs/132 §2.3), so the inverse is a round; the command is vcmd base + 0x08 ($E8 Standard, $E2 Earlier),
// which is what the bridge converts (`Category::Tempo`, raw[0]) and what the N-SPC writer re-emits.
namespace {

std::optional<std::uint8_t> ninSpcTempoOperandFor(double bpm) {
  if (!(bpm >= 20.0 && bpm <= 400.0)) return std::nullopt;
  const long operand = std::lround(bpm * 256.0 / 625.0);
  if (operand < 1 || operand > 255) return std::nullopt;
  return static_cast<std::uint8_t>(operand);
}

std::uint8_t ninSpcTempoOpcode(const Sequence& sequence) noexcept {
  return ninSpcDialectOf(sequence) == NinSpcDialect::Earlier ? 0xE2 : 0xE8;
}

// Insert a model event at its tick and remap the branch indices that the shifted positions move.
std::size_t insertModelEvent(Track& track, Event event) {
  std::size_t position = track.events.size();
  for (std::size_t i = 0; i < track.events.size(); ++i) {
    if (track.events[i].tick > event.tick) {
      position = i;
      break;
    }
  }
  for (Event& other : track.events) {
    if (other.category != Category::Loop && other.category != Category::Jump) continue;
    if (other.target >= position) other.target += 1;
  }
  track.events.insert(track.events.begin() + static_cast<std::ptrdiff_t>(position), event);
  return position;
}

std::string unsupportedTempoDriver(SourceDriver driver) {
  return sourceDriverName(driver) +
         " tempo is not wired for editing yet; the N-SPC tempo law is the one measured so far";
}

}  // namespace

SourceControlResult setSourceTempo(Sequence& sequence, double bpm) {
  SourceControlResult result;
  if (sequence.driver != SourceDriver::NinSnes) {
    return failControl(result, unsupportedTempoDriver(sequence.driver));
  }
  const std::optional<std::uint8_t> operand = ninSpcTempoOperandFor(bpm);
  if (!operand.has_value()) {
    return failControl(result, "that tempo is outside the range the N-SPC tempo command can name");
  }
  for (std::size_t t = 0; t < sequence.tracks.size(); ++t) {
    auto& events = sequence.tracks[t].events;
    for (std::size_t i = 0; i < events.size(); ++i) {
      Event& event = events[i];
      if (event.category != Category::Tempo || event.operandBytes < 1) continue;
      if (event.mnemonic == nullptr || std::string_view(event.mnemonic) != "Tempo") continue;
      event.raw[0] = *operand;
      event.operand = *operand;
      result.okValue = true;
      result.eventIndex = i;
      result.offset = event.offset;
      result.tick = event.tick;
      result.detail = "tempo is now operand " + std::to_string(*operand);
      return result;
    }
  }
  return failControl(result,
                     "this song's N-SPC stream declares no tempo command to change; Insert > Tempo Change "
                     "adds one");
}

SourceControlResult insertSourceTempo(Sequence& sequence, std::size_t trackIndex, std::int32_t tick,
                                      double bpm) {
  SourceControlResult result;
  if (sequence.driver != SourceDriver::NinSnes) {
    return failControl(result, unsupportedTempoDriver(sequence.driver));
  }
  if (trackIndex >= sequence.tracks.size()) {
    return failControl(result, "the track is out of range");
  }
  const std::optional<std::uint8_t> operand = ninSpcTempoOperandFor(bpm);
  if (!operand.has_value()) {
    return failControl(result, "that tempo is outside the range the N-SPC tempo command can name");
  }
  Event event;
  event.category = Category::Tempo;
  event.mnemonic = "Tempo";
  event.opcode = ninSpcTempoOpcode(sequence);
  event.operandBytes = 1;
  event.raw = {*operand, 0, 0};
  event.operand = *operand;
  event.signedOperand = *operand;
  event.tick = std::max<std::int32_t>(0, tick);
  event.offset = nextSyntheticEventOffset(sequence.tracks[trackIndex]);  // unique, never a branch target
  const std::size_t position = insertModelEvent(sequence.tracks[trackIndex], event);
  result.okValue = true;
  result.eventIndex = position;
  result.tick = event.tick;
  result.detail = "a tempo command was added at tick " + std::to_string(event.tick);
  return result;
}

}  // namespace akseq::edit
