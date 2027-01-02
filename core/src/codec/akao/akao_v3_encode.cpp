// Akao Sequencer — the shared AKAO VERSION_3_x sequence + collection writer. See `akao_v3_encode.h` for
// the contract, the `0xFE` representation and the two container forms.
#include "akseq/codec/akao/akao_v3_encode.h"

#include "akseq/config/instrument_standard.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <limits>
#include <map>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace akseq::codec::akao {
namespace {

using config::AkaoVersion;

constexpr std::uint32_t kFf8ArtSpace = 128;  // docs/62 Section 6.1: the FF8 art ids a song can name
constexpr std::uint32_t kFf9ArtSpace = 256;  // docs/72 Section 2: FF9's absolute 256-entry space
constexpr std::size_t kMaxSequenceBytes = 0x10000 + 3;  // blockSize is a u16, block = 4 + blockSize
constexpr std::uint32_t kMaxEvents = 200000;

template <class T>
Result<T> fail(Code code, std::string detail) {
  return Result<T>{.value = {}, .error = Error{code, std::move(detail), 0}};
}

void putU16(std::vector<std::uint8_t>& out, std::size_t at, std::uint16_t value) {
  out[at + 0] = static_cast<std::uint8_t>(value & 0xFF);
  out[at + 1] = static_cast<std::uint8_t>((value >> 8) & 0xFF);
}

void putU32(std::vector<std::uint8_t>& out, std::size_t at, std::uint32_t value) {
  out[at + 0] = static_cast<std::uint8_t>(value & 0xFF);
  out[at + 1] = static_cast<std::uint8_t>((value >> 8) & 0xFF);
  out[at + 2] = static_cast<std::uint8_t>((value >> 16) & 0xFF);
  out[at + 3] = static_cast<std::uint8_t>((value >> 24) & 0xFF);
}

void appendU16(std::vector<std::uint8_t>& out, std::uint16_t value) {
  out.push_back(static_cast<std::uint8_t>(value & 0xFF));
  out.push_back(static_cast<std::uint8_t>((value >> 8) & 0xFF));
}

bool allZero(const std::vector<std::uint8_t>& bytes, std::size_t begin, std::size_t end) {
  for (std::size_t i = begin; i < end; ++i) {
    if (bytes[i] != 0) return false;
  }
  return true;
}

// ---------------------------------------------------------------------------------------------------
// The ADSR base words from the eight AKAO envelope bytes.
//
// The FF8 importer composes a VOICE envelope from an art base plus a region's override bytes
// (`composeMelodicAdsr`, docs/62 Section 9.3); for a direct-art voice (`A1`, no region) the art words
// are used unchanged (docs/72 Section 7). AkaoBank keeps both the composed register and the eight raw
// fields, and the eight fields are the lossless half (an `A5`-class sequence edit can only change one
// field at a time). The composition below is exactly `adsrFromFields` in core/src/play/akao_bank.cpp,
// re-stated here so the encoder does not depend on the chip/player layer's translation unit (the bank
// source is compiled only when the chip layer is built, and an output driver has no business requiring
// the renderer).
std::array<std::uint8_t, 8> fieldsFromRegisterLocal(
    const chip::spu::EnvelopeRegister& reg) noexcept {
  std::array<std::uint8_t, 8> fields{};
  fields[0] = static_cast<std::uint8_t>((reg.attackShift << 2) | (reg.attackStep & 0x03));
  fields[1] = static_cast<std::uint8_t>(reg.decayShift & 0x0F);
  fields[2] = static_cast<std::uint8_t>(reg.sustainLevel & 0x0F);
  fields[3] = static_cast<std::uint8_t>((reg.sustainShift << 2) | (reg.sustainStep & 0x03));
  fields[4] = static_cast<std::uint8_t>(reg.releaseShift & 0x1F);
  fields[5] = static_cast<std::uint8_t>(reg.attackExponential ? 4 : 0);
  fields[6] = static_cast<std::uint8_t>((reg.sustainExponential ? 4 : 0) |
                                        (reg.sustainDecreasing ? 2 : 0));
  fields[7] = static_cast<std::uint8_t>(reg.releaseExponential ? 4 : 0);
  return fields;
}

std::array<std::uint8_t, 8> envelopeFieldsOf(const play::AkaoArticulation& art) noexcept {
  bool allZeroFields = true;
  for (const std::uint8_t byte : art.adsrFields) allZeroFields = allZeroFields && byte == 0;
  if (!allZeroFields) return art.adsrFields;
  return fieldsFromRegisterLocal(art.adsr);
}

std::uint16_t adsr1Word(const std::array<std::uint8_t, 8>& fields) noexcept {
  return static_cast<std::uint16_t>(
      ((fields[5] & 4u) ? 0x8000u : 0u) |
      (static_cast<std::uint16_t>(fields[0] & 0x7Fu) << 8) |
      (static_cast<std::uint16_t>(fields[1] & 0x0Fu) << 4) |
      static_cast<std::uint16_t>(fields[2] & 0x0Fu));
}

std::uint16_t adsr2Word(const std::array<std::uint8_t, 8>& fields) noexcept {
  return static_cast<std::uint16_t>(
      ((fields[6] & 4u) ? 0x8000u : 0u) | ((fields[6] & 2u) ? 0x4000u : 0u) |
      (static_cast<std::uint16_t>(fields[3] & 0x7Fu) << 6) |
      ((fields[7] & 4u) ? 0x0020u : 0u) | static_cast<std::uint16_t>(fields[4] & 0x1Fu));
}

// The inverse of `pitchMultiplierCents` in the FF8 importer (docs/62 Section 6.2's measured law):
//
//   raw > 0 : ratio = 1 + raw/32768      raw < 0 : ratio = u16(raw)/65536
//
// AkaoBank carries the ratio as a cents fine tune (`fineTuneCents`), so this is the round trip the
// importer's own comment says exists, bounded by the importer's -1200..+1200 clamp.
std::int16_t pitchRawForCents(int cents) {
  const double clamped = std::clamp(static_cast<double>(cents), -1200.0, 1200.0);
  const double ratio = std::pow(2.0, clamped / 1200.0);
  long raw = 0;
  if (ratio >= 1.0) {
    raw = std::lround((ratio - 1.0) * 32768.0);
    raw = std::clamp<long>(raw, 0, 32767);
  } else {
    raw = std::lround(ratio * 65536.0);
    raw = std::clamp<long>(raw, 0, 65535);
    const auto word = static_cast<std::uint16_t>(raw);
    return static_cast<std::int16_t>(static_cast<std::uint16_t>(word));  // two's-complement pattern
  }
  return static_cast<std::int16_t>(raw);
}

// THE PROGRAM -> ART ID RULE, stated once here rather than reached through `AkaoBank::articulationForProgram`
// so the encoder links in an `AKSEQ_NO_CHIP` tree too (that method lives in the player's translation unit).
std::size_t articulationForProgramLocal(const play::AkaoBank& bank, int program) noexcept {
  const std::size_t count = bank.articulations.size();
  if (count == 0) return 0;
  if (program >= 0 && static_cast<std::size_t>(program) < bank.programMap.size()) {
    const std::int32_t mapped = bank.programMap[static_cast<std::size_t>(program)];
    if (mapped >= 0 && static_cast<std::size_t>(mapped) < count) {
      return static_cast<std::size_t>(mapped);
    }
  }
  int folded = program % static_cast<int>(count);
  if (folded < 0) folded += static_cast<int>(count);
  return static_cast<std::size_t>(folded);
}

// ---------------------------------------------------------------------------------------------------
// Event widths. `0xFE` widths are the FF8 static table plus the V3_2 additions, as the FF9 importer
// carries them (`kFeWidth` in akakao_ff9_import.cpp; `FE 00` is "1 + payload", so the total is one more
// for the FE byte itself). The jump/loop family is resolved by the scanners, not by the table.
// ---------------------------------------------------------------------------------------------------
int feTotalWidth(std::uint8_t sub) noexcept {
  switch (sub) {
    case 0x06: return 4;  // FE 06 <s16>
    case 0x07: return 5;  // FE 07 <cond> <s16>
    case 0x08: return 5;  // FE 08 <count> <s16>
    case 0x09: return 5;  // FE 09 <count> <s16>
    case 0x12: return 4;  // FE 12 <len> <u16>
    case 0x13: return 2;
    case 0x1F: return 2;
    case 0x17: return 3;
    default: break;
  }
  constexpr std::array<std::uint8_t, 32> kFeWidth{
      3, 4, 3, 4, 1, 1, 0, 0, 0, 0, 2, 5, 3, 1, 2, 3,
      2, 1, 0, 0, 2, 3, 3, 0, 0, 4, 1, 1, 2, 1, 1, 0,
  };
  const std::size_t index = sub;
  if (index >= kFeWidth.size()) return 0;
  const int width = kFeWidth[index];
  return width > 0 ? 1 + width : 2;
}

// The bytes a target-vocabulary event occupies, including its opcode. 0 means "not V3.x vocabulary".
std::size_t eventBytes(const Event& event) noexcept {
  const std::uint8_t op = event.opcode;
  if (op < 0xA0) return 1;  // note / tie / rest, including the explicit-length forms' opcode byte...
  if (op == 0xFE) return static_cast<std::size_t>(feTotalWidth(event.raw[0]));
  if (op >= 0xF0 && op <= 0xFD) return 2;  // explicit-length note/tie/rest: opcode + ticks
  if (op == 0xFF) return 1;
  if (op >= 0xE0 && op <= 0xE7) {
    switch (op) {
      case 0xE1: return 2;
      case 0xE4:
      case 0xE5:
      case 0xE6: return 3;
      default: return 1;
    }
  }
  if (event.operandBytes > event.raw.size()) return 0;
  return 1 + static_cast<std::size_t>(event.operandBytes);
}

bool isBranch(const Event& event) noexcept {
  if (event.opcode != 0xFE || event.operandBytes > 2) return false;
  return event.raw[0] == 0x06 || event.raw[0] == 0x07 || event.raw[0] == 0x08 || event.raw[0] == 0x09;
}

// THE TIME BASE OF THE BYTE STREAM. Only notes/ties/rests advance a track's clock, through their delta;
// commands are instantaneous. A mapped model, however, carries every event's ABSOLUTE tick, and a converted
// source expresses "nothing playing" as a gap, not as a rest event. Writing the mapped events back to back
// therefore collapses the song: measured on 105 Vivi's Theme, an 11,696-tick converted timeline (171.9 s)
// re-imported as 62.1 s with the same note count because its 5,856-tick gaps were never written. This pass
// makes the written stream's clock match the model by filling every positive gap with explicit-length rests
// (0xFD, one byte of ticks, chained in chunks of at most 256) and padding each track to its endTick.
constexpr std::int32_t kMaxRestChunk = 256;  // the explicit form's byte: 0 means 256

// THE DELTA TABLE OF A NOTE/TIE/REST BYTE (docs/02 section 2.16): index = op % 11 for notes 0x00..0x83,
// (op - 0x84) % 11 for ties 0x84..0x8E, (op - 0x8F) % 11 for rests 0x8F..0x99.
constexpr std::array<std::uint16_t, 11> kV3DeltaTable{192, 96, 48, 24, 12, 6, 3, 32, 16, 8, 4};

// How many ticks the written byte itself advances a track's clock. The mapped model carries no
// deltaTime/duration for a converted song (both fields are 0), so the byte is the only source of truth:
// deriving it from the model fields would leave the conversion's own durations unaccounted for.
std::int32_t ticksFromEventByte(const Event& event) noexcept {
  const std::uint8_t op = event.opcode;
  if (op <= 0x83) return kV3DeltaTable[op % 11];
  if (op >= 0x84 && op <= 0x8E) return kV3DeltaTable[(op - 0x84) % 11];
  if (op >= 0x8F && op <= 0x99) return kV3DeltaTable[(op - 0x8F) % 11];
  if (op >= 0xF0 && op <= 0xFD) return event.raw[0] == 0 ? 256 : event.raw[0];
  return 0;  // commands do not advance the clock
}

int deltaTableIndexFor(std::int32_t ticks) noexcept {
  for (std::size_t i = 0; i < kV3DeltaTable.size(); ++i) {
    if (static_cast<std::int32_t>(kV3DeltaTable[i]) == ticks) return static_cast<int>(i);
  }
  return -1;
}

void fillTrackGaps(Track& track) {
  std::vector<Event> filled;
  filled.reserve(track.events.size() + 16);
  std::int32_t cursor = 0;
  std::int32_t soundingUntil = 0;
  std::size_t lastOwnIdx = std::numeric_limits<std::size_t>::max();
  const auto appendRest = [&filled](std::int32_t tick, std::int32_t ticks) {
    Event rest;
    const int tbl = deltaTableIndexFor(ticks);
    if (tbl >= 0) {
      rest.opcode = static_cast<std::uint8_t>(0x8F + tbl);
      rest.operandBytes = 0;
      rest.raw[0] = 0;
    } else {
      rest.opcode = 0xFD;  // explicit-length rest: operand byte is ticks (0 = 256)
      rest.operandBytes = 1;
      rest.raw[0] = ticks >= kMaxRestChunk ? 0 : static_cast<std::uint8_t>(ticks);
    }
    rest.category = Category::Rest;
    rest.mnemonic = "Rest (gap)";
    rest.tick = tick;
    rest.deltaTime = ticks;
    rest.duration = ticks;
    filled.push_back(rest);
  };
  const auto appendTie = [&filled](std::int32_t tick, std::int32_t ticks) {
    Event tie;
    const int tbl = deltaTableIndexFor(ticks);
    if (tbl >= 0) {
      tie.opcode = static_cast<std::uint8_t>(0x84 + tbl);
      tie.operandBytes = 0;
      tie.raw[0] = 0;
    } else {
      tie.opcode = 0xFC;  // explicit-length tie: operand byte is ticks (0 = 256)
      tie.operandBytes = 1;
      tie.raw[0] = ticks >= kMaxRestChunk ? 0 : static_cast<std::uint8_t>(ticks);
    }
    tie.category = Category::Tie;
    tie.mnemonic = "Tie (mid-note split)";
    tie.tick = tick;
    tie.deltaTime = ticks;
    tie.duration = ticks;
    tie.key = -1;
    filled.push_back(tie);
  };
  const auto fillRestsTo = [&appendRest](std::int32_t from, std::int32_t to) {
    std::int32_t at = from;
    while (at < to) {
      const std::int32_t rem = to - at;
      const std::int32_t chunk = (deltaTableIndexFor(rem) >= 0) ? rem : std::min<std::int32_t>(rem, kMaxRestChunk);
      appendRest(at, chunk);
      at += chunk;
    }
  };
  const auto fillTiesTo = [&appendTie](std::int32_t from, std::int32_t to) {
    std::int32_t at = from;
    while (at < to) {
      const std::int32_t rem = to - at;
      const std::int32_t chunk = (deltaTableIndexFor(rem) >= 0) ? rem : std::min<std::int32_t>(rem, kMaxRestChunk);
      appendTie(at, chunk);
      at += chunk;
    }
  };
  const auto setEventSpan = [](Event& ev, std::int32_t ticks) {
    const std::int32_t clamped = std::clamp<std::int32_t>(ticks, 1, kMaxRestChunk);
    const int tbl = deltaTableIndexFor(clamped);
    const std::uint8_t op = ev.opcode;
    if (op <= 0x83 || (op >= 0xF0 && op <= 0xFB)) {
      const int pc = (op <= 0x83) ? (op / 11) : (op - 0xF0);
      if (tbl >= 0) {
        ev.opcode = static_cast<std::uint8_t>(pc * 11 + tbl);
        ev.operandBytes = 0;
        ev.raw[0] = 0;
      } else {
        ev.opcode = static_cast<std::uint8_t>(0xF0 + pc);
        ev.operandBytes = 1;
        ev.raw[0] = clamped >= kMaxRestChunk ? 0 : static_cast<std::uint8_t>(clamped);
      }
    } else if ((op >= 0x84 && op <= 0x8E) || op == 0xFC) {
      if (tbl >= 0) {
        ev.opcode = static_cast<std::uint8_t>(0x84 + tbl);
        ev.operandBytes = 0;
        ev.raw[0] = 0;
      } else {
        ev.opcode = 0xFC;
        ev.operandBytes = 1;
        ev.raw[0] = clamped >= kMaxRestChunk ? 0 : static_cast<std::uint8_t>(clamped);
      }
    } else if ((op >= 0x8F && op <= 0x99) || op == 0xFD) {
      if (tbl >= 0) {
        ev.opcode = static_cast<std::uint8_t>(0x8F + tbl);
        ev.operandBytes = 0;
        ev.raw[0] = 0;
      } else {
        ev.opcode = 0xFD;
        ev.operandBytes = 1;
        ev.raw[0] = clamped >= kMaxRestChunk ? 0 : static_cast<std::uint8_t>(clamped);
      }
    } else {
      return;
    }
    ev.deltaTime = clamped;
    ev.duration = clamped;
  };
  for (const Event& event : track.events) {
    if (event.opcode == 0xA0) continue;  // the terminator is re-appended after the padding
    if (event.tick < cursor && lastOwnIdx < filled.size() &&
        filled[lastOwnIdx].category != Category::Rest &&
        filled[lastOwnIdx].tick < event.tick) {
      // A mid-note control (e.g. 0xA4 PitchSlide, 0xD8 Tuning, 0xA3 Volume, 0xB2 Release)
      // or an overlapping note lands before the previous note/tie finishes.
      // Shorten the preceding note/tie to event.tick so the control fires mid-note, and
      // keep soundingUntil intact for controls so trailing 0xFC ties continue the note.
      Event& owner = filled[lastOwnIdx];
      const std::int32_t firstSpan = event.tick - owner.tick;
      const std::int32_t origEnd = owner.tick + ticksFromEventByte(owner);
      if (firstSpan > 0 && firstSpan <= kMaxRestChunk) {
        setEventSpan(owner, firstSpan);
        cursor = event.tick;
        if (event.category == Category::Note) {
          soundingUntil = event.tick;
        } else {
          soundingUntil = std::max(soundingUntil, origEnd);
        }
      } else if (firstSpan > kMaxRestChunk) {
        setEventSpan(owner, kMaxRestChunk);
        cursor = owner.tick + kMaxRestChunk;
        fillTiesTo(cursor, event.tick);
        cursor = event.tick;
        if (!filled.empty()) lastOwnIdx = filled.size() - 1;
        if (event.category == Category::Note) {
          soundingUntil = event.tick;
        } else {
          soundingUntil = std::max(soundingUntil, origEnd);
        }
      }
    }
    if (event.tick > cursor) {
      if (soundingUntil > cursor) {
        const std::int32_t tieEnd = std::min(event.tick, soundingUntil);
        fillTiesTo(cursor, tieEnd);
        cursor = tieEnd;
        if (cursor >= soundingUntil) soundingUntil = 0;
        if (!filled.empty()) lastOwnIdx = filled.size() - 1;
      }
      if (event.tick > cursor) {
        fillRestsTo(cursor, event.tick);
        cursor = event.tick;
        soundingUntil = 0;
        if (!filled.empty()) lastOwnIdx = filled.size() - 1;
      }
    }
    filled.push_back(event);
    // Notes, ties and rests advance the clock by exactly what their byte says; everything else (0xA0..)
    // does not advance it at all.
    const std::int32_t span = ticksFromEventByte(event);
    if (span > 0) {
      lastOwnIdx = filled.size() - 1;
      cursor += span;
      if (event.category == Category::Rest) {
        soundingUntil = 0;
      } else {
        soundingUntil = std::max(soundingUntil, event.tick + span);
      }
    }
  }
  if (soundingUntil > cursor) {
    fillTiesTo(cursor, soundingUntil);
    cursor = soundingUntil;
    soundingUntil = 0;
  }
  // PAD TO THE TRACK'S DECLARED END. The END command itself does not advance the clock, so a track whose
  // last note ends early would otherwise shorten the song.
  if (track.endTick > cursor) {
    fillRestsTo(cursor, track.endTick);
    cursor = track.endTick;
  }
  Event end;
  end.opcode = 0xA0;
  end.category = Category::End;
  end.mnemonic = "End";
  end.tick = cursor;
  filled.push_back(end);
  track.events = std::move(filled);
  track.endTick = cursor;
}

// ---------------------------------------------------------------------------------------------------
// THE MODEL'S NOTES CARRY ABSOLUTE KEYS; A V3 NOTE BYTE CARRIES ONLY A PITCH CLASS. The octave comes
// from the track's `0xA5` OCTAVE command state, and every non-FF7 importer folds the octave into
// `Event::key` and emits no `0xA5` (the FF9 importer's `case 0xA5: octave = payload[0] & 0x0F` is what
// reads it back, docs/71 Section 3; the FF7/FF8/PSX importers do the same). Writing such a model
// unchanged transposes every note down by its octave - an absolute key 53 would play as pitch class 5 in
// octave 0 - so this pass derives the state each note needs:
//
//   * the note opcode's pitch-class part is rewritten from `Event::key % 12` (a delta-table note keeps
//     its duration index; an explicit-length note keeps its tick byte);
//   * when the desired octave differs from the state in force, `A5 <octave>` is inserted immediately
//     before the note. An explicit `0xA5` in the model still sets the state and is not duplicated when it
//     already matches; a model note with no absolute key (`Event::key < 0`, e.g. a hand-built FF7 byte
//     sequence) is left exactly as written.
//
// Commands cost no clock in the target vocabulary, so no timing changes: the inserted event carries the
// note's own tick and a zero delta. The source note's transpose state (0xC0/0xC1) is NOT consulted: the
// model's `Event::key` excludes transpose by convention, and the transpose commands carry across as
// identity events, so deriving octave/pitch class from the key alone is what makes both sides agree.
// ---------------------------------------------------------------------------------------------------
void applyAbsoluteNoteOctaves(std::vector<Track>& tracks) {
  for (Track& track : tracks) {
    std::set<std::uint32_t> branchTargets;
    for (const Event& ev : track.events) {
      if (isBranch(ev) && ev.target != 0) branchTargets.insert(ev.target);
    }
    std::vector<Event> rewritten;
    rewritten.reserve(track.events.size() + 16);
    int octave = 0;  // the V3 driver's per-track state at the start of a stream (the importer assumes 0)
    for (const Event& event : track.events) {
      const std::uint8_t op = event.opcode;
      const bool isTarget = (event.offset != 0 && branchTargets.count(event.offset) != 0);
      if (isTarget || op == 0xC8 || isBranch(event)) {
        // Force an explicit 0xA5 before the first note inside a loop/branch target so loop 2+
        // never inherits the octave left active at the loop's end.
        octave = -1;
      }
      if (op == 0xA5 && event.operandBytes >= 1) {
        octave = event.raw[0] & 0x0F;
        rewritten.push_back(event);
        continue;
      }
      const bool note = op <= 0x83 || (op >= 0xF0 && op <= 0xFB);
      if (!note || event.key < 0) {
        rewritten.push_back(event);
        continue;
      }
      const int desiredOctave = event.key / 12;
      const int desiredPitchClass = event.key % 12;
      if (desiredOctave != octave) {
        Event octaveEvent;
        octaveEvent.opcode = 0xA5;
        octaveEvent.operandBytes = 1;
        octaveEvent.raw[0] = static_cast<std::uint8_t>(desiredOctave & 0x0F);
        octaveEvent.category = Category::Control;
        octaveEvent.mnemonic = "Octave";
        octaveEvent.tick = event.tick;
        octaveEvent.deltaTime = 0;
        rewritten.push_back(std::move(octaveEvent));
        octave = desiredOctave;
      }
      Event noteEvent = event;
      if (op <= 0x83) {
        noteEvent.opcode = static_cast<std::uint8_t>(desiredPitchClass * 11 + op % 11);
      } else {
        noteEvent.opcode = static_cast<std::uint8_t>(0xF0 + desiredPitchClass);
      }
      rewritten.push_back(std::move(noteEvent));
    }
    track.events = std::move(rewritten);
  }
}

// ---------------------------------------------------------------------------------------------------
// THE VERSION_3_2 INSTRUMENT SET (docs/72 Section 3). Layout, relative to the set's base (the value at
// `seq + 0x30` is `base - 0x30`):
//
//   +0x00  16 x u16 slot pointers;   0xFFFF = unused slot
//   +0x20  region lists; a slot whose pointer is p has its records at base + 0x20 + p, each region an
//          8-byte record [art, keyLow, keyHigh, attack, sustainRate, sustainMode, releaseRate, volume],
//          terminated by an all-zero 8-byte record.
//
// The importer's reader accepts at most 64 records per list and stops at the first all-zero one
// (`akao_ff9_import.cpp` parseHeader), so the writer caps a slot at 63 regions - the 64th record has to be
// the terminator it finds.
// ---------------------------------------------------------------------------------------------------
constexpr std::size_t kV3InstrumentSlotCount = 16;
constexpr std::size_t kV3MaxRegionsPerSlot = 63;
constexpr std::size_t kV3RegionRecordBytes = 8;
constexpr std::size_t kV3SlotTableBytes = kV3InstrumentSlotCount * 2;

// One region resolved against the bank: `articulation` is an INDEX and becomes `startArt + index` only
// when the record is serialised, so the window is applied in one place (the same place the A1 rewrite is).
struct BuiltInstrumentRegion {
  std::size_t articulation = 0;
  std::uint8_t keyLow = 0;
  std::uint8_t keyHigh = 127;
  std::uint8_t attack = 0;
  std::uint8_t sustainRate = 0;
  std::uint8_t sustainMode = 3;
  std::uint8_t releaseRate = 0;
  std::uint8_t volume = 0;
};

struct BuiltInstrumentSet {
  std::vector<std::vector<BuiltInstrumentRegion>> slots;  // empty inner vector = unused slot
  int namedPrograms = 0;                                  // programs the sequence names (derivation only)
  int programsBeyondSlots = 0;                            // >16 named programs: the overflow keeps A1
  std::vector<std::string> diagnostics;
};

// The four region bytes whose composition over an articulation's own ADSR1/ADSR2 reproduces those words
// unchanged (docs/72 Section 7): the inverse stated in config::envelopeFromComposedRegisters. A -1 field
// in V3InstrumentRegionSpec resolves through this, so "declare no envelope" cannot change the sound.
std::array<std::uint8_t, 4> identityEnvelopeFor(const play::AkaoArticulation& articulation) noexcept {
  const std::array<std::uint8_t, 8> fields = envelopeFieldsOf(articulation);
  const config::InstrumentEnvelope envelope =
      config::envelopeFromComposedRegisters(adsr1Word(fields), adsr2Word(fields));
  return {static_cast<std::uint8_t>(envelope.attack), static_cast<std::uint8_t>(envelope.sustainRate),
          static_cast<std::uint8_t>(envelope.sustainMode),
          static_cast<std::uint8_t>(envelope.releaseRate)};
}

bool validInstrumentField(int value, int maximum) noexcept { return value >= 0 && value <= maximum; }

// The programs a converted sequence actually names: 0xA1 ProgramChange, and FE 0A the same with no attack
// (the writer rewrites both through the bank's program map, so both address a program of the model).
std::vector<int> namedProgramsOf(const std::vector<Track>& tracks) {
  std::vector<int> programs;
  const auto add = [&programs](int program) {
    if (std::find(programs.begin(), programs.end(), program) == programs.end()) {
      programs.push_back(program);
    }
  };
  for (const Track& track : tracks) {
    for (const Event& event : track.events) {
      if (event.opcode == 0xA1 && event.operandBytes >= 1) {
        add(event.raw[0]);
      } else if (event.opcode == 0xFE && event.operandBytes >= 2 && event.raw[0] == 0x0A) {
        add(event.raw[1]);
      }
    }
  }
  return programs;
}

Result<BuiltInstrumentSet> buildDeclaredInstrumentSet(const V3InstrumentSetSpec& spec,
                                                      const play::AkaoBank& bank) {
  if (spec.slots.size() > kV3InstrumentSlotCount) {
    return fail<BuiltInstrumentSet>(
        Code::UnsupportedValue,
        "the declared instrument set has " + std::to_string(spec.slots.size()) +
            " slots, but VERSION_3_2 has sixteen");
  }
  BuiltInstrumentSet set;
  set.slots.resize(spec.slots.size());
  for (std::size_t slot = 0; slot < spec.slots.size(); ++slot) {
    const V3InstrumentSlotSpec& declared = spec.slots[slot];
    const std::string where = "instrument slot " + std::to_string(slot);
    if (declared.regions.size() > kV3MaxRegionsPerSlot) {
      return fail<BuiltInstrumentSet>(
          Code::UnsupportedValue,
          where + " declares " + std::to_string(declared.regions.size()) + " regions; at most " +
              std::to_string(kV3MaxRegionsPerSlot) +
              " fit (the 64th record of a list is the format's terminator)");
    }
    std::vector<BuiltInstrumentRegion>& regions = set.slots[slot];
    regions.reserve(declared.regions.size());
    for (std::size_t index = 0; index < declared.regions.size(); ++index) {
      const V3InstrumentRegionSpec& region = declared.regions[index];
      const std::string record = where + " region " + std::to_string(index);
      if (region.articulation < 0 ||
          static_cast<std::size_t>(region.articulation) >= bank.articulations.size()) {
        return fail<BuiltInstrumentSet>(
            Code::UnsupportedValue,
            record + " names articulation " + std::to_string(region.articulation) + ", but the bank has " +
                std::to_string(bank.articulations.size()));
      }
      if (!validInstrumentField(region.keyLow, 127) || !validInstrumentField(region.keyHigh, 127) ||
          region.keyLow > region.keyHigh) {
        return fail<BuiltInstrumentSet>(
            Code::UnsupportedValue,
            record + " has key range " + std::to_string(region.keyLow) + ".." +
                std::to_string(region.keyHigh) + " (expected 0..127 with low<=high)");
      }
      if (region.volume < 0 || region.volume > config::kInstrumentVolumeMax) {
        return fail<BuiltInstrumentSet>(
            Code::UnsupportedValue,
            record + " has volume " + std::to_string(region.volume) + " (expected 0.." +
                std::to_string(config::kInstrumentVolumeMax) + ")");
      }
      const std::array<std::uint8_t, 4> identity =
          identityEnvelopeFor(bank.articulations[static_cast<std::size_t>(region.articulation)]);
      const int attack = region.attack < 0 ? identity[0] : region.attack;
      const int sustainRate = region.sustainRate < 0 ? identity[1] : region.sustainRate;
      const int sustainMode = region.sustainMode < 0 ? identity[2] : region.sustainMode;
      const int releaseRate = region.releaseRate < 0 ? identity[3] : region.releaseRate;
      if (!validInstrumentField(attack, 255) || !validInstrumentField(sustainRate, 127) ||
          !validInstrumentField(releaseRate, 31) ||
          (sustainMode != 0 && sustainMode != 3 && sustainMode != 5 && sustainMode != 7)) {
        return fail<BuiltInstrumentSet>(
            Code::UnsupportedValue,
            record + " has an out-of-range envelope (attack 0..255 with bit 7 = exponential, sustainRate "
                     "0..127, sustainMode 0/3/5/7, releaseRate 0..31)");
      }
      BuiltInstrumentRegion built;
      built.articulation = static_cast<std::size_t>(region.articulation);
      built.keyLow = static_cast<std::uint8_t>(region.keyLow);
      built.keyHigh = static_cast<std::uint8_t>(region.keyHigh);
      built.attack = static_cast<std::uint8_t>(attack);
      built.sustainRate = static_cast<std::uint8_t>(sustainRate);
      built.sustainMode = static_cast<std::uint8_t>(sustainMode);
      built.releaseRate = static_cast<std::uint8_t>(releaseRate);
      built.volume = static_cast<std::uint8_t>(region.volume);
      regions.push_back(built);
    }
  }
  return Result<BuiltInstrumentSet>{.value = std::move(set), .error = {}};
}

// THE FALLBACK, used when the caller declares no set: one slot per program the sequence names, in
// first-use order, each a single full-range region at that program's articulation. This is a well-formed
// instrument set (the target's own shape) and it is additive - the direct `A1` selection is untouched - so
// it is a strict improvement over the old empty set without changing what the song sounds like.
BuiltInstrumentSet deriveInstrumentSet(const std::vector<Track>& tracks, const play::AkaoBank& bank) {
  BuiltInstrumentSet set;
  if (bank.articulations.empty()) return set;
  const std::vector<int> programs = namedProgramsOf(tracks);
  set.namedPrograms = static_cast<int>(programs.size());
  const std::size_t slotCount = std::min(programs.size(), kV3InstrumentSlotCount);
  set.programsBeyondSlots = static_cast<int>(programs.size() - slotCount);
  for (std::size_t slot = 0; slot < slotCount; ++slot) {
    const std::size_t articulation = articulationForProgramLocal(bank, programs[slot]);
    BuiltInstrumentRegion region;
    region.articulation = articulation;
    const std::array<std::uint8_t, 4> identity = identityEnvelopeFor(bank.articulations[articulation]);
    region.attack = identity[0];
    region.sustainRate = identity[1];
    region.sustainMode = identity[2];
    region.releaseRate = identity[3];
    region.volume = config::kInstrumentVolumeUnity;  // 0 = no scaling (docs/79 Section 79.3.1)
    set.slots.push_back(std::vector<BuiltInstrumentRegion>{region});
  }
  if (set.programsBeyondSlots > 0) {
    set.diagnostics.push_back(
        std::to_string(set.programsBeyondSlots) +
        " more program(s) than the sixteen instrument slots; they keep their direct A1 art selection "
        "(docs/104 Section 4.5.4)");
  }
  return set;
}

// The set's bytes: the 16-pointer table plus every non-empty slot's region list, exactly as docs/72
// Section 3 lays them out. `startArt` is applied here, the one place the writer turns an articulation
// index into the absolute id a record carries.
Result<std::vector<std::uint8_t>> serialiseInstrumentSet(const BuiltInstrumentSet& set,
                                                         const V3EncodeOptions& options,
                                                         std::size_t articulationCount) {
  std::vector<std::uint8_t> bytes;
  bytes.reserve(kV3SlotTableBytes + set.slots.size() * 4 * kV3RegionRecordBytes);
  for (std::size_t slot = 0; slot < kV3InstrumentSlotCount; ++slot) {
    appendU16(bytes, 0xFFFF);
  }
  std::size_t listCursor = 0;  // relative to base + 0x20, which is where the first list starts
  for (std::size_t slot = 0; slot < set.slots.size(); ++slot) {
    const std::vector<BuiltInstrumentRegion>& regions = set.slots[slot];
    if (regions.empty()) continue;  // unused: stays 0xFFFF
    if (listCursor > 0xFFFFu) {
      return fail<std::vector<std::uint8_t>>(Code::UnsupportedValue,
                                             "the instrument set's region lists pass the 16-bit slot pointer");
    }
    putU16(bytes, slot * 2, static_cast<std::uint16_t>(listCursor));
    for (const BuiltInstrumentRegion& region : regions) {
      if (region.articulation >= articulationCount) {
        return fail<std::vector<std::uint8_t>>(
            Code::UnsupportedValue, "an instrument region names an articulation the bank does not hold");
      }
      const std::uint64_t art = static_cast<std::uint64_t>(options.startArt) + region.articulation;
      if (art > 0xFFu) {
        return fail<std::vector<std::uint8_t>>(
            Code::UnsupportedValue,
            "an instrument region's art id " + std::to_string(art) +
                " does not fit the record's one-byte field (startArt " +
                std::to_string(options.startArt) + " + articulation " + std::to_string(region.articulation) +
                ")");
      }
      bytes.push_back(static_cast<std::uint8_t>(art));
      bytes.push_back(region.keyLow);
      bytes.push_back(region.keyHigh);
      bytes.push_back(region.attack);
      bytes.push_back(region.sustainRate);
      bytes.push_back(region.sustainMode);
      bytes.push_back(region.releaseRate);
      bytes.push_back(region.volume);
    }
    for (std::size_t i = 0; i < kV3RegionRecordBytes; ++i) bytes.push_back(0);  // terminator
    listCursor += regions.size() * kV3RegionRecordBytes + kV3RegionRecordBytes;
  }
  return Result<std::vector<std::uint8_t>>{.value = std::move(bytes), .error = {}};
}

std::size_t stripRedundantControls(std::vector<Track>& tracks, int aggressiveness) {
  std::size_t dropped = 0;
  auto isDedupOp = [](std::uint8_t op) noexcept {
    return op == 0xA3 || op == 0xA8 || op == 0xAA || op == 0xD8;
  };
  auto isLevelOp = [](std::uint8_t op) noexcept {
    return op == 0xA3 || op == 0xA8;
  };
  auto isAdsrOp = [](std::uint8_t op) noexcept {
    return (op >= 0xAD && op <= 0xB2) || op == 0xB7 || op == 0xBB || op == 0xBF;
  };

  for (Track& track : tracks) {
    std::set<std::uint32_t> branchTargets;
    for (const Event& ev : track.events) {
      if (isBranch(ev) && ev.target != 0) branchTargets.insert(ev.target);
    }
    std::set<std::int32_t> noteTicks;
    std::set<std::int32_t> progTicks;
    std::int32_t lastNoteEnd = -1;
    std::vector<std::pair<std::int32_t, std::int32_t>> noteSpans;
    for (const Event& ev : track.events) {
      if (ev.category == Category::Note) {
        noteTicks.insert(ev.tick);
        const std::int32_t span = ticksFromEventByte(ev);
        if (span > 0) {
          noteSpans.emplace_back(ev.tick, ev.tick + span);
          lastNoteEnd = std::max(lastNoteEnd, ev.tick + span);
        }
      } else if (ev.opcode == 0xA1) {
        progTicks.insert(ev.tick);
      }
    }
    auto isMidNote = [&](std::int32_t tick) -> bool {
      if (noteTicks.count(tick) != 0) return false;
      for (const auto& [st, en] : noteSpans) {
        if (tick > st && tick < en) return true;
        if (st > tick) break;
      }
      return false;
    };

    // First remove same-tick duplicate dedup controls (keeping the last value at that tick).
    std::vector<bool> keep(track.events.size(), true);
    for (std::size_t i = 0; i < track.events.size(); ++i) {
      const Event& ev = track.events[i];
      if (!isDedupOp(ev.opcode) || ev.operandBytes == 0) continue;
      if (ev.offset != 0 && branchTargets.count(ev.offset) != 0) continue;
      for (std::size_t j = i + 1; j < track.events.size(); ++j) {
        const Event& nxt = track.events[j];
        if (nxt.tick != ev.tick) break;
        if (nxt.opcode == ev.opcode && nxt.operandBytes > 0) {
          keep[i] = false;
          ++dropped;
          break;
        }
      }
    }

    int lastVal[256];
    std::int32_t lastTick[256];
    std::fill(std::begin(lastVal), std::end(lastVal), -1);
    std::fill(std::begin(lastTick), std::end(lastTick), -100000);
    std::vector<Event> rebuilt;
    rebuilt.reserve(track.events.size());
    for (std::size_t i = 0; i < track.events.size(); ++i) {
      if (!keep[i]) continue;
      const Event& ev = track.events[i];
      const bool isTarget = (ev.offset != 0 && branchTargets.count(ev.offset) != 0);
      if (isTarget || ev.opcode == 0xC8 || isBranch(ev)) {
        std::fill(std::begin(lastVal), std::end(lastVal), -1);
        std::fill(std::begin(lastTick), std::end(lastTick), -100000);
      }
      if (!isTarget && ev.operandBytes > 0) {
        const std::uint8_t op = ev.opcode;
        const int val = static_cast<int>(ev.raw[0]);
        if (isDedupOp(op)) {
          const bool midNote = isMidNote(ev.tick);
          // Level 0 (lossless): drop consecutive identical operand writes.
          if (lastVal[op] == val) {
            ++dropped;
            continue;
          }
          // Level 3: drop mid-note level splits (keep note-boundary controls).
          if (aggressiveness >= 3 && isLevelOp(op) && midNote) {
            ++dropped;
            continue;
          }
          // Level 2: drop non-zero mid-note 0xD8 fractional tuning tweaks (keep 0xA4 & resets).
          if (aggressiveness >= 2 && op == 0xD8 && val != 0 && midNote) {
            ++dropped;
            continue;
          }
          // Level 1/2: thin small or rapid mid-note level changes.
          if (aggressiveness >= 1 && isLevelOp(op) && midNote && lastVal[op] >= 0) {
            const int minStep = (aggressiveness >= 2) ? 8 : 4;
            const int minGap = (aggressiveness >= 2) ? 12 : 6;
            if (std::abs(val - lastVal[op]) < minStep || (ev.tick - lastTick[op]) < minGap) {
              ++dropped;
              continue;
            }
          }
          lastVal[op] = val;
          lastTick[op] = ev.tick;
        } else if (aggressiveness >= 3 && isAdsrOp(op) && progTicks.count(ev.tick) != 0) {
          ++dropped;
          continue;
        }
      }
      rebuilt.push_back(ev);
    }
    track.events = std::move(rebuilt);
  }
  return dropped;
}

}  // namespace

Result<V3SequenceBlock> encodeV3Sequence(const Sequence& sequence, const play::AkaoBank* bank,
                                         const V3EncodeOptions& options) {
  V3SequenceBlock block;
  if (options.version != AkaoVersion::V3_1 && options.version != AkaoVersion::V3_2) {
    return fail<V3SequenceBlock>(Code::UnsupportedValue,
                                 "the V3 sequence writer needs VERSION_3_1 or VERSION_3_2, not " +
                                     std::string(config::akaoVersionName(options.version)));
  }
  if (sequence.tracks.empty()) {
    return fail<V3SequenceBlock>(Code::UnsupportedValue, "the sequence has no tracks");
  }
  if (sequence.tracks.size() > static_cast<std::size_t>(kV3MaxTracks)) {
    return fail<V3SequenceBlock>(
        Code::UnsupportedValue,
        "the V3.x track mask is one u32, so at most 32 tracks fit; this model has " +
            std::to_string(sequence.tracks.size()));
  }
  std::size_t rawEventCount = 0;
  for (const Track& track : sequence.tracks) rawEventCount += track.events.size();
  if (rawEventCount > kMaxEvents) {
    return fail<V3SequenceBlock>(Code::EventLimit,
                                 "the sequence carries " + std::to_string(rawEventCount) + " events");
  }

  // The A1 / FE 0A rewrite: a program becomes the absolute art id of the articulation the bank selects.
  const auto artIdFor = [&](int program) -> Result<std::uint8_t> {
    const std::size_t art =
        bank != nullptr ? articulationForProgramLocal(*bank, program)
                        : (program < 0 ? 0u : static_cast<std::size_t>(program));
    const std::uint64_t absolute = static_cast<std::uint64_t>(options.startArt) + art;
    if (absolute > 0xFF) {
      return fail<std::uint8_t>(Code::UnsupportedValue,
                                "program " + std::to_string(program) + " maps to art id " +
                                    std::to_string(absolute) + ", which does not fit a byte");
    }
    return Result<std::uint8_t>{.value = static_cast<std::uint8_t>(absolute), .error = {}};
  };

  std::vector<Track> tracks;
  std::vector<std::vector<std::size_t>> widths;
  std::vector<std::uint32_t> trackStarts;
  std::vector<std::vector<std::uint32_t>> offsets;
  std::uint32_t instrRel = 0;
  std::uint32_t instrOffset = 0;
  std::vector<std::uint8_t> instrumentSetBytes;
  std::uint32_t total = 0;
  int emittedEvents = 0;
  int appliedLevel = 0;
  std::uint32_t initialOverflowBytes = 0;

  for (int level = 0; level <= 3; ++level) {
    tracks = sequence.tracks;
    applyAbsoluteNoteOctaves(tracks);
    (void)stripRedundantControls(tracks, level);
    for (std::size_t t = 0; t < tracks.size(); ++t) {
      fillTrackGaps(tracks[t]);
    }

    widths.assign(tracks.size(), {});
    emittedEvents = 0;
    for (std::size_t t = 0; t < tracks.size(); ++t) {
      widths[t].reserve(tracks[t].events.size());
      for (const Event& event : tracks[t].events) {
        const std::size_t bytes = eventBytes(event);
        if (bytes == 0) {
          return fail<V3SequenceBlock>(Code::UnsupportedValue,
                                       "event opcode 0x" + std::to_string(event.opcode) +
                                           " is not in the V3.x vocabulary (operandBytes " +
                                           std::to_string(event.operandBytes) + ")");
        }
        widths[t].push_back(bytes);
      }
      emittedEvents += static_cast<int>(tracks[t].events.size());
    }

    trackStarts.assign(tracks.size(), 0);
    offsets.assign(tracks.size(), {});
    std::uint32_t cursor = kV3TrackTableOffset + static_cast<std::uint32_t>(tracks.size()) * 2;
    for (std::size_t t = 0; t < tracks.size(); ++t) {
      trackStarts[t] = cursor;
      offsets[t].reserve(tracks[t].events.size());
      for (const std::size_t bytes : widths[t]) {
        offsets[t].push_back(cursor);
        cursor += static_cast<std::uint32_t>(bytes);
      }
    }

    instrRel = 0;
    instrOffset = 0;
    instrumentSetBytes.clear();
    block.instrumentSlots = 0;
    block.instrumentRegions = 0;
    block.diagnostics.clear();
    if (options.version == AkaoVersion::V3_2) {
      if (options.instrumentSet == nullptr &&
          options.instrumentSetMode == V3InstrumentSetMode::Declared) {
        return fail<V3SequenceBlock>(
            Code::UnsupportedValue,
            "instrumentSetMode is Declared but no instrument set was supplied to the writer");
      }
      const bool declared = options.instrumentSet != nullptr;
      const bool derive =
          !declared && options.instrumentSetMode == V3InstrumentSetMode::DerivePerProgram;
      BuiltInstrumentSet built;
      if (declared) {
        if (bank == nullptr) {
          return fail<V3SequenceBlock>(
              Code::UnsupportedValue,
              "an instrument set names bank articulations, but no bank was supplied to the writer");
        }
        auto declaredSet = buildDeclaredInstrumentSet(*options.instrumentSet, *bank);
        if (!declaredSet.ok()) {
          return fail<V3SequenceBlock>(declaredSet.error.code, declaredSet.error.detail);
        }
        built = std::move(declaredSet.value);
      } else if (derive && bank != nullptr) {
        built = deriveInstrumentSet(tracks, *bank);
      }
      const std::size_t articulationCount = bank != nullptr ? bank->articulations.size() : 0;
      auto serialised = serialiseInstrumentSet(built, options, articulationCount);
      if (!serialised.ok()) {
        return fail<V3SequenceBlock>(serialised.error.code, serialised.error.detail);
      }
      instrumentSetBytes = std::move(serialised.value);
      for (std::size_t slot = 0; slot < built.slots.size(); ++slot) {
        if (built.slots[slot].empty()) continue;
        ++block.instrumentSlots;
        block.instrumentRegions += static_cast<int>(built.slots[slot].size());
      }
      for (std::string& line : built.diagnostics) block.diagnostics.push_back(std::move(line));
      instrOffset = cursor;
      instrRel = instrOffset - 0x30;
      cursor += static_cast<std::uint32_t>(instrumentSetBytes.size());
    } else if (options.instrumentSet != nullptr ||
               options.instrumentSetMode != V3InstrumentSetMode::Empty) {
      block.diagnostics.push_back(
          "the FF8 overlay carries no instrument set; the V3_2 instrument-set request was ignored");
    }

    const std::uint32_t minimum = std::max(options.minimumBlockBytes, 4u);
    total = std::max(cursor, minimum);
    appliedLevel = level;
    if (level == 0) initialOverflowBytes = total;
    if (total <= kMaxSequenceBytes && total - 4 <= 0xFFFFu) break;
  }

  if (appliedLevel > 0 && total <= kMaxSequenceBytes) {
    block.diagnostics.push_back(
        "V3 sequence size fit: compacted level " + std::to_string(appliedLevel) +
        " (" + std::to_string(initialOverflowBytes) + " -> " + std::to_string(total) +
        " bytes, saving " + std::to_string(initialOverflowBytes - total) +
        " bytes to fit u16 limit " + std::to_string(kMaxSequenceBytes) + ")");
  }
  if (total > kMaxSequenceBytes) {
    return fail<V3SequenceBlock>(Code::UnsupportedValue,
                                 "the sequence block needs " + std::to_string(total) +
                                     " bytes but the u16 size field holds at most " +
                                     std::to_string(kMaxSequenceBytes));
  }
  if (total - 4 > 0xFFFFu) {
    return fail<V3SequenceBlock>(Code::UnsupportedValue, "the sequence block size runs past 16 bits");
  }

  // The identity -> byte-offset table branch displacements are written against. Identities are the
  // mapped sequence's `Event::offset` values (see `akao_effect_map.h`), and 0 means "no destination".
  std::map<std::uint32_t, std::uint32_t> identityToOffset;
  for (std::size_t t = 0; t < tracks.size(); ++t) {
    for (std::size_t i = 0; i < tracks[t].events.size(); ++i) {
      const std::uint32_t identity = tracks[t].events[i].offset;
      if (identity == 0) continue;
      identityToOffset.emplace(identity, offsets[t][i]);
    }
  }

  block.bytes.assign(total, 0);
  block.bytes[0] = 'A';
  block.bytes[1] = 'K';
  block.bytes[2] = 'A';
  block.bytes[3] = 'O';
  putU16(block.bytes, 0x04, options.sequenceId);
  const auto blockSize = static_cast<std::uint16_t>(total - 4);
  putU16(block.bytes, 0x06, blockSize);
  putU16(block.bytes, 0x08, options.reverbType);
  // +0x0A: the FF8 header's timestamp-ish half-word is zero in every measured song (docs/62 Section 3).
  putU16(block.bytes, 0x0A, 0);
  putU32(block.bytes, 0x0C, 0);
  putU32(block.bytes, 0x10, options.masterVolume);
  putU32(block.bytes, 0x14, options.collectionId);  // associated sample-set id = collection id
  putU32(block.bytes, 0x18, 0);
  putU32(block.bytes, 0x1C, 0);
  std::uint64_t trackBits = 0;
  for (std::size_t t = 0; t < tracks.size() && t < 64; ++t) trackBits |= (1ull << t);
  // VERSION_3_x header field is 32 bits wide (format constraint; the model's 64-bit mask may exceed it
  // for PS2-family sources, which cannot target FF9 anyway — the encoder caps elsewhere).
  putU32(block.bytes, 0x20, static_cast<std::uint32_t>(trackBits & 0xFFFFFFFFull));
  putU32(block.bytes, 0x24, 0);
  putU32(block.bytes, 0x28, 0);
  putU32(block.bytes, 0x2C, 0);
  // Drum kit: none is written (the V3.x kit is a structure outside the sequence and a converted source's
  // drums are baked as programs). The instrument-set offset is zero for FF8 and a minimal empty set for
  // FF9 — see the layout note above.
  putU32(block.bytes, 0x30, instrRel);
  putU32(block.bytes, 0x34, 0);
  putU32(block.bytes, 0x38, 0);
  putU32(block.bytes, 0x3C, 0);
  if (instrOffset != 0) {
    std::copy(instrumentSetBytes.begin(), instrumentSetBytes.end(), block.bytes.begin() + instrOffset);
  }
  for (std::size_t t = 0; t < tracks.size(); ++t) {
    const std::uint32_t slot = kV3TrackTableOffset + static_cast<std::uint32_t>(t) * 2;
    const std::uint32_t relative = trackStarts[t] - slot;
    if (relative > 0xFFFFu) {
      return fail<V3SequenceBlock>(Code::UnsupportedValue,
                                   "track " + std::to_string(t + 1) +
                                       " needs a track pointer past 16 bits");
    }
    putU16(block.bytes, slot, static_cast<std::uint16_t>(relative));
  }

  // Pass 3: emit. Branch displacements are resolved here because only now is every destination's byte
  // offset known.
  int droppedBranches = 0;
  for (std::size_t t = 0; t < tracks.size(); ++t) {
    for (std::size_t i = 0; i < tracks[t].events.size(); ++i) {
      const Event& event = tracks[t].events[i];
      const std::uint8_t op = event.opcode;
      std::vector<std::uint8_t>& out = block.bytes;
      std::size_t at = offsets[t][i];

      if (op < 0xA0) {
        out[at] = op;
        continue;
      }
      if (op == 0xFE) {
        const std::uint8_t sub = event.raw[0];
        out[at] = 0xFE;
        out[at + 1] = sub;
        switch (sub) {
          case 0x00:  // FE 00 <u16 period>
            out[at + 2] = event.raw[1];
            out[at + 3] = event.raw[2];
            break;
          case 0x01: {  // FE 01 <duration> <u16 target period>
            out[at + 2] = event.raw[1];
            const auto target = static_cast<std::uint16_t>(event.target);
            out[at + 3] = static_cast<std::uint8_t>(target & 0xFF);
            out[at + 4] = static_cast<std::uint8_t>(target >> 8);
            break;
          }
          case 0x02:
            out[at + 2] = event.raw[1];
            out[at + 3] = event.raw[2];
            break;
          case 0x03: {  // FE 03 <duration> <u16 target depth>
            out[at + 2] = event.raw[1];
            const auto target = static_cast<std::uint16_t>(event.target);
            out[at + 3] = static_cast<std::uint8_t>(target & 0xFF);
            out[at + 4] = static_cast<std::uint8_t>(target >> 8);
            break;
          }
          case 0x04:
          case 0x05:
            break;  // drum mode: two bytes; no kit is written (the map drops these for converted songs)
          case 0x06:  // FE 06 <s16 relative to the operand address (pc + 2)>
          case 0x07:  // FE 07 <cond> <s16 relative to the operand address (pc + 3)>
          case 0x08:  // FE 08 <count> <s16>
          case 0x09: {
            const auto found = identityToOffset.find(event.target);
            if (event.target == 0 || found == identityToOffset.end()) {
              ++droppedBranches;
              block.diagnostics.push_back(
                  "branch at byte " + std::to_string(at) + " (FE " +
                  std::to_string(static_cast<int>(sub)) +
                  ") has no resolvable destination; it was written with a zero displacement");
              break;
            }
            const std::uint32_t payload = (sub == 0x06) ? static_cast<std::uint32_t>(at + 2)
                                                        : static_cast<std::uint32_t>(at + 3);
            const std::int64_t relative =
                static_cast<std::int64_t>(found->second) - static_cast<std::int64_t>(payload);
            if (relative < -32768 || relative > 32767) {
              return fail<V3SequenceBlock>(Code::UnsupportedValue,
                                           "a branch displacement does not fit its signed 16-bit field");
            }
            const auto word = static_cast<std::uint16_t>(static_cast<std::int16_t>(relative));
            if (sub == 0x06) {
              out[at + 2] = static_cast<std::uint8_t>(word & 0xFF);
              out[at + 3] = static_cast<std::uint8_t>(word >> 8);
            } else {
              out[at + 2] = event.raw[1];  // condition / count
              out[at + 3] = static_cast<std::uint8_t>(word & 0xFF);
              out[at + 4] = static_cast<std::uint8_t>(word >> 8);
            }
            break;
          }
          case 0x0A: {  // FE 0A <art id>
            const auto art = artIdFor(event.raw[1]);
            if (!art.ok()) return fail<V3SequenceBlock>(art.error.code, art.error.detail);
            out[at + 2] = art.value;
            break;
          }
          case 0x10:  // FE 10 <byte>; FE 11 has no operand
            out[at + 2] = event.raw[1];
            break;
          case 0x11:
            break;
          case 0x12:  // FE 12 <duration> <target>
            out[at + 2] = event.raw[1];
            out[at + 3] = event.raw[2];
            break;
          case 0x13:  // end alias
          case 0x1F:  // end alias
            break;
          case 0x15:
          case 0x16:  // the two FF7 operands carried across
            out[at + 2] = event.raw[1];
            out[at + 3] = event.raw[2];
            break;
          case 0x17:  // pan-offset set
            out[at + 2] = event.raw[1];
            break;
          case 0x1A:  // FF8 LegatoOn (cut suppression on)
          case 0x1B:  // FF8 LegatoOff (cut suppression off)
            break;
          default:
            return fail<V3SequenceBlock>(
                Code::UnsupportedValue,
                "FE sub-opcode 0x" + std::to_string(static_cast<int>(sub)) +
                    " has no writer rule in this encoder (the effect map never emits it)");
        }
        continue;
      }
      if (op >= 0xF0 && op <= 0xFD) {  // explicit-length note/tie/rest: opcode + one tick byte
        out[at] = op;
        out[at + 1] = event.raw[0];
        continue;
      }
      if (op == 0xFF) {
        out[at] = 0xFF;
        continue;
      }
      if (op >= 0xE0 && op <= 0xE7) {
        out[at] = op;
        const std::size_t operands = eventBytes(event) - 1;
        for (std::size_t k = 0; k < operands && k < event.raw.size(); ++k) {
          out[at + 1 + k] = event.raw[k];
        }
        continue;
      }
      // The shared 0xA0..0xDF block: opcode plus its operand bytes.
      out[at] = op;
      for (std::size_t k = 0; k < event.operandBytes; ++k) out[at + 1 + k] = event.raw[k];
      if (op == 0xA1) {
        const auto art = artIdFor(event.raw[0]);
        if (!art.ok()) return fail<V3SequenceBlock>(art.error.code, art.error.detail);
        out[at + 1] = art.value;
      }
    }
  }

  block.blockSize = blockSize;
  block.tracks = static_cast<int>(tracks.size());
  block.events = emittedEvents;
  if (droppedBranches != 0) {
    block.diagnostics.push_back(std::to_string(droppedBranches) +
                                " branch event(s) written with a zero displacement because their "
                                "destination did not survive the mapping");
  }
  return Result<V3SequenceBlock>{.value = std::move(block), .error = {}};
}

Result<V3CollectionBlock> encodeV3Collection(const play::AkaoBank& bank,
                                             const V3EncodeOptions& options) {
  V3CollectionBlock block;
  if (options.version != AkaoVersion::V3_1 && options.version != AkaoVersion::V3_2) {
    return fail<V3CollectionBlock>(Code::UnsupportedValue,
                                   "the V3 collection writer needs VERSION_3_1 or VERSION_3_2");
  }
  const std::size_t arts = bank.articulations.size();
  if (arts == 0) {
    return fail<V3CollectionBlock>(Code::UnsupportedValue, "the bank has no articulations");
  }
  if (bank.samples.empty()) {
    return fail<V3CollectionBlock>(Code::UnsupportedValue, "the bank has no sample payload");
  }
  const std::uint32_t artSpace =
      options.version == AkaoVersion::V3_1 ? kFf8ArtSpace : kFf9ArtSpace;
  if (static_cast<std::uint64_t>(options.startArt) + arts > artSpace) {
    return fail<V3CollectionBlock>(
        Code::UnsupportedValue,
        std::string(config::akaoVersionName(options.version)) + " has " +
            std::to_string(artSpace) + " art ids, but the collection would need ids " +
            std::to_string(options.startArt) + ".." +
            std::to_string(static_cast<std::uint64_t>(options.startArt) + arts - 1));
  }

  // The sample section is 16-byte block sized in both formats (docs/62 Section 6.4); pad rather than
  // leaving a partial block, which would make the last sample unaddressable.
  std::vector<std::uint8_t> samples = bank.samples;
  if (samples.size() % 16 != 0) samples.resize(samples.size() + (16 - samples.size() % 16), 0);
  if (samples.size() > 0xFFFFFFFFull) {
    return fail<V3CollectionBlock>(Code::UnsupportedValue, "the sample section is larger than 4 GiB");
  }
  block.sampleSize = static_cast<std::uint32_t>(samples.size());
  block.startArt = options.startArt;
  block.arts = static_cast<int>(arts);
  block.spuDest = options.spuDest;

  block.bytes.assign(0x40 + arts * 0x10, 0);
  block.bytes[0] = 'A';
  block.bytes[1] = 'K';
  block.bytes[2] = 'A';
  block.bytes[3] = 'O';
  putU32(block.bytes, 0x04, options.collectionId);
  putU32(block.bytes, 0x10, options.spuDest);
  putU32(block.bytes, 0x14, block.sampleSize);
  putU32(block.bytes, 0x18, options.startArt);
  putU32(block.bytes, 0x1C, static_cast<std::uint32_t>(arts));

  bool reportedUnaligned = false;
  bool reportedOutside = false;
  for (std::size_t i = 0; i < arts; ++i) {
    const play::AkaoArticulation& articulation = bank.articulations[i];
    std::uint32_t sampleRel = 0;
    std::uint32_t loopRel = 0;
    if (articulation.spuStart >= bank.spuDest) {
      sampleRel = articulation.spuStart - bank.spuDest;
    } else if (!reportedOutside) {
      block.diagnostics.push_back(
          "an articulation's absolute sample address is below the bank's SPU destination; it was "
          "written as sample 0 rather than underflowing");
      reportedOutside = true;
    }
    if (articulation.spuLoop >= articulation.spuStart &&
        articulation.spuLoop - bank.spuDest < block.sampleSize) {
      loopRel = articulation.spuLoop - bank.spuDest;
    } else {
      loopRel = sampleRel;  // one-shot: the loop offset equals the sample offset (docs/62 Section 5.3)
    }
    if (sampleRel >= block.sampleSize) {
      if (!reportedOutside) {
        block.diagnostics.push_back(
            "an articulation's sample address is past the bank's sample section; it was written as "
            "sample 0");
        reportedOutside = true;
      }
      sampleRel = 0;
      loopRel = 0;
    }
    if ((sampleRel % 16) != 0 && !reportedUnaligned) {
      block.diagnostics.push_back(
          "an articulation's sample offset is not 16-byte aligned; the measured FF8/FF9 collections "
          "are all aligned, so this bank will not match the format's own alignment rule");
      reportedUnaligned = true;
    }
    const std::array<std::uint8_t, 8> fields = envelopeFieldsOf(articulation);
    const std::int16_t pitchRaw = pitchRawForCents(articulation.fineTuneCents);
    const std::uint16_t unity =
        static_cast<std::uint16_t>(std::clamp(articulation.unityKey, 0, 0xFFFF));
    const std::size_t at = 0x40 + i * 0x10;
    putU32(block.bytes, at + 0x00, sampleRel);
    putU32(block.bytes, at + 0x04, loopRel);
    putU16(block.bytes, at + 0x08, static_cast<std::uint16_t>(pitchRaw));
    putU16(block.bytes, at + 0x0A, unity);
    putU16(block.bytes, at + 0x0C, adsr1Word(fields));
    putU16(block.bytes, at + 0x0E, adsr2Word(fields));
  }
  block.bytes.insert(block.bytes.end(), samples.begin(), samples.end());

  // FF8's descriptor[4] excludes up to three trailing all-zero 16-byte blocks of the sample section
  // (docs/62 Section 2.2, measured 86/86). The bytes stay in the overlay; only the declared size shrinks.
  std::uint32_t trim = 0;
  if (options.trimTrailingZeroBlocks) {
    while (trim < 0x30 && block.sampleSize > trim + 16 &&
           allZero(samples, samples.size() - trim - 16, samples.size() - trim)) {
      trim += 16;
    }
  }
  block.declaredSize = static_cast<std::uint32_t>(0x40 + arts * 0x10) + block.sampleSize - trim;
  return Result<V3CollectionBlock>{.value = std::move(block), .error = {}};
}

Result<V3Encoded> encodeV3Song(const Sequence& targetVocabularySequence, const play::AkaoBank& bank,
                               const V3EncodeOptions& options) {
  V3Encoded encoded;
  if (options.form == V3Form::Ff8Overlay && options.version != AkaoVersion::V3_1) {
    return fail<V3Encoded>(Code::UnsupportedValue,
                           "the FF8 overlay form is VERSION_3_1 only; choose V3_2 for the FF9 tail");
  }
  if (options.form == V3Form::Ff9TextTail && options.version != AkaoVersion::V3_2) {
    return fail<V3Encoded>(Code::UnsupportedValue,
                           "the FF9 text-tail form is VERSION_3_2 only; choose V3_1 for the overlay");
  }

  // THE CAPABILITY RULE (docs/109 section 7): when the caller supplies the measured capability of the
  // driver base, translate/drop the LFO modulators that would render silently on it and refuse the
  // commands it cannot execute. A null pointer keeps the writer byte-identical to the pre-capability
  // output (the default, and what every writer test without capabilities asserts).
  V3CapabilityReport capabilityReport;
  Sequence adjustedSequence;
  const Sequence* sequenceToWrite = &targetVocabularySequence;
  if (options.version == AkaoVersion::V3_2 && options.driverCapabilities != nullptr) {
    auto adjusted = applyDriverCapabilities(targetVocabularySequence, *options.driverCapabilities,
                                            capabilityReport);
    if (!adjusted.ok()) {
      return fail<V3Encoded>(adjusted.error.code, adjusted.error.detail);
    }
    adjustedSequence = std::move(adjusted.value);
    sequenceToWrite = &adjustedSequence;
  }
  auto sequence = encodeV3Sequence(*sequenceToWrite, &bank, options);
  if (!sequence.ok()) {
    return fail<V3Encoded>(sequence.error.code, sequence.error.detail);
  }
  auto collection = encodeV3Collection(bank, options);
  if (!collection.ok()) {
    return fail<V3Encoded>(collection.error.code, collection.error.detail);
  }
  encoded.version = options.version;
  encoded.form = options.form;
  encoded.sequence = std::move(sequence.value);
  encoded.collection = std::move(collection.value);
  encoded.translatedModulatorForms = capabilityReport.translatedForms;
  encoded.droppedModulatorEvents = capabilityReport.droppedModulatorEvents;
  for (const std::string& line : capabilityReport.diagnostics) {
    encoded.diagnostics.push_back(line);
  }

  if (options.form == V3Form::Ff8Overlay) {
    const std::uint32_t collectionOffset =
        kV3Ff8OverlayDescriptorSize + 4 + encoded.sequence.blockSize;
    encoded.sequenceOffset = kV3Ff8OverlayDescriptorSize;
    encoded.collectionOffset = collectionOffset;
    encoded.bytes.assign(kV3Ff8OverlayDescriptorSize, 0);
    putU32(encoded.bytes, 0x00, 2);  // descriptor[0]: format id, 2 in every measured overlay
    putU32(encoded.bytes, 0x04, kV3Ff8OverlayDescriptorSize);  // descriptor[1]: sequence offset
    putU32(encoded.bytes, 0x08, encoded.sequence.blockSize);   // descriptor[2]: sequence block size
    putU32(encoded.bytes, 0x0C, collectionOffset);             // descriptor[3]
    putU32(encoded.bytes, 0x10, encoded.collection.declaredSize);  // descriptor[4]
    encoded.bytes.insert(encoded.bytes.end(), encoded.sequence.bytes.begin(),
                         encoded.sequence.bytes.end());
    encoded.bytes.insert(encoded.bytes.end(), encoded.collection.bytes.begin(),
                         encoded.collection.bytes.end());
  } else {
    encoded.sequenceOffset = kV3Ff9SequenceOffset;
    encoded.collectionOffset = kV3Ff9CollectionOffset;
    const std::size_t total =
        static_cast<std::size_t>(kV3Ff9CollectionOffset) + encoded.collection.bytes.size() +
        kV3Ff9TrailingPad;
    encoded.bytes.assign(total, 0);
    std::copy(encoded.sequence.bytes.begin(), encoded.sequence.bytes.end(),
              encoded.bytes.begin() + kV3Ff9SequenceOffset);
    std::copy(encoded.collection.bytes.begin(), encoded.collection.bytes.end(),
              encoded.bytes.begin() + kV3Ff9CollectionOffset);
    encoded.diagnostics.push_back(
        "FF9 text tail: sequence block at tail offset 0 (text 0xF0000 / VMA 0x80100000), collection "
        "at tail offset 0x20000 (text 0x110000 / VMA 0x80120000), 0x20 trailing zero pad; the caller "
        "prepends the user's 0xF0000-byte base text and wraps the PSF header");
  }
  for (const std::string& line : encoded.sequence.diagnostics) encoded.diagnostics.push_back(line);
  for (const std::string& line : encoded.collection.diagnostics) {
    encoded.diagnostics.push_back(line);
  }
  return Result<V3Encoded>{.value = std::move(encoded), .error = {}};
}

}  // namespace akseq::codec::akao
