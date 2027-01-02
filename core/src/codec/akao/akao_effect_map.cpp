// Akao Sequencer — the FF7-model -> target-driver effect map. See `akao_effect_map.h` for the contract
// and the provenance of every rule; docs/83 Section 5 is the table this file implements.
#include "akseq/codec/akao/akao_effect_map.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace akseq::codec::akao {
namespace {

using config::AkaoVersion;

bool isV3(AkaoVersion version) noexcept {
  return version == AkaoVersion::V3_1 || version == AkaoVersion::V3_2;
}

std::string versionName(AkaoVersion version) { return std::string(config::akaoVersionName(version)); }

// One named class of lost event. The report must name every dropped class with its count (docs/83
// Section 5's report rules), so the counts are accumulated by class and emitted once at the end.
struct DropClass {
  const char* name = "";
  const char* why = "";
  int count = 0;
};

class DropTally {
 public:
  int& operator()(const char* name, const char* why) {
    for (DropClass& entry : classes_) {
      if (entry.name == name) return entry.count;
    }
    classes_.push_back(DropClass{name, why, 0});
    return classes_.back().count;
  }

  [[nodiscard]] int total() const noexcept {
    int sum = 0;
    for (const DropClass& entry : classes_) sum += entry.count;
    return sum;
  }

  void appendDiagnostics(std::vector<std::string>& diagnostics) const {
    for (const DropClass& entry : classes_) {
      if (entry.count == 0) continue;
      diagnostics.push_back("dropped " + std::to_string(entry.count) + " x " + entry.name + ": " +
                            entry.why);
    }
  }

 private:
  std::vector<DropClass> classes_;
};

Event baseEventCopy(const Event& source) {
  Event event;
  event.offset = source.offset;
  event.tick = source.tick;
  event.deltaTime = source.deltaTime;
  event.duration = source.duration;
  event.key = source.key;
  event.vibrato = source.vibrato;
  event.hasVibrato = source.hasVibrato;
  return event;
}

void setRaw(Event& event, int bytes, std::uint8_t b0 = 0, std::uint8_t b1 = 0,
            std::uint8_t b2 = 0) {
  event.raw = {b0, b1, b2};
  event.operandBytes = static_cast<std::uint8_t>(bytes);
}

void syncOperand(Event& event) {
  if (event.operandBytes >= 2) {
    event.operand = static_cast<std::int32_t>(event.raw[0]) |
                    (static_cast<std::int32_t>(event.raw[1]) << 8);
  } else if (event.operandBytes == 1) {
    event.operand = event.raw[0];
  } else {
    event.operand = 0;
  }
  event.signedOperand = event.operand;
}

std::uint16_t u16Of(std::uint8_t lo, std::uint8_t hi) {
  return static_cast<std::uint16_t>(lo | (static_cast<std::uint16_t>(hi) << 8));
}

std::uint8_t tuningByteFrom(int value) {
  return static_cast<std::uint8_t>(static_cast<std::int8_t>(std::clamp(value, -128, 127)));
}

// ---------------------------------------------------------------------------------------------------
// WRITTEN SPANS THE ONE-BYTE EXPLICIT FORMS CANNOT HOLD. V3.x writes an arbitrarily long held note as a
// NOTE byte followed by chained explicit-length TIE bytes - one `0xFC <ticks>` per additional chunk
// (1..256 ticks, byte 0 = 256) - and the FF9 importer's `Kind::Tie` fold turns the chain back into one
// note. A long REST is the same chain with `0xFD`. That is docs/71 Section 2's explicit-length family;
// the map used to DROP any written span over 256 ticks, which was a mapping bug, not a format limit.
//
// Chunking is deterministic and minimal-event: the first chunk is what the note byte itself can carry -
// 256 ticks in the explicit-length form, or the LARGEST delta-table value when one needs no more tie
// events (then the note stays a one-byte opcode); every following chunk is a full 256-tick explicit tie
// and the final chunk is the remainder. The note's total is exact: sum(chunks) == written.
// ---------------------------------------------------------------------------------------------------
constexpr std::int32_t kMaxExplicitSpanTicks = 256;
constexpr std::size_t kMaxExpansionChunks = 4096;  // a pathological span is refused, never allocated

struct SpanChunk {
  std::int32_t ticks = 0;
  bool deltaForm = false;  // first note chunk only: write the one-byte delta-table note opcode
  int deltaIndex = 0;      // its delta-table index when deltaForm
};

std::int32_t remainingChunkCount(std::int32_t remaining) noexcept {
  if (remaining <= 0) return 0;
  return (remaining + kMaxExplicitSpanTicks - 1) / kMaxExplicitSpanTicks;
}

// The explicit-length forms' one tick byte; byte 0 means 256 ticks.
std::uint8_t spanByte(std::int32_t ticks) noexcept {
  return ticks >= kMaxExplicitSpanTicks ? static_cast<std::uint8_t>(0)
                                        : static_cast<std::uint8_t>(ticks);
}

// The chunks of a NOTE whose written span is over 256 ticks (the caller guarantees `written > 256`).
std::vector<SpanChunk> splitLongNoteSpan(std::int32_t written,
                                         std::span<const std::uint16_t> table) {
  std::vector<SpanChunk> chunks;
  // The first chunk: 256 via the explicit-length note form, or the largest delta-table value when that
  // costs no extra tie event (the note opcode then stays one byte instead of two).
  const std::int32_t fewestTies = remainingChunkCount(written - kMaxExplicitSpanTicks);
  std::int32_t deltaFirst = 0;
  int deltaIndex = -1;
  for (std::size_t i = 0; i < table.size(); ++i) {
    const std::int32_t value = static_cast<std::int32_t>(table[i]);
    if (value <= 0 || value >= written) continue;
    if (remainingChunkCount(written - value) != fewestTies) continue;
    if (value > deltaFirst) {
      deltaFirst = value;
      deltaIndex = static_cast<int>(i);
    }
  }
  const std::int32_t first = deltaIndex >= 0 ? deltaFirst : kMaxExplicitSpanTicks;
  chunks.push_back(SpanChunk{first, deltaIndex >= 0, deltaIndex < 0 ? 0 : deltaIndex});
  std::int32_t remaining = written - first;
  while (remaining > kMaxExplicitSpanTicks) {
    chunks.push_back(SpanChunk{kMaxExplicitSpanTicks, false, 0});
    remaining -= kMaxExplicitSpanTicks;
  }
  if (remaining > 0) chunks.push_back(SpanChunk{remaining, false, 0});
  return chunks;
}

// The chunks of a long TIE or REST: every chunk is the explicit-length form (the caller guarantees
// `written > 256`; the format has no pitch to preserve, so there is no compact first chunk).
std::vector<SpanChunk> splitLongChainSpan(std::int32_t written) {
  std::vector<SpanChunk> chunks;
  std::int32_t remaining = written;
  while (remaining > kMaxExplicitSpanTicks) {
    chunks.push_back(SpanChunk{kMaxExplicitSpanTicks, false, 0});
    remaining -= kMaxExplicitSpanTicks;
  }
  chunks.push_back(SpanChunk{remaining, false, 0});
  return chunks;
}

bool spanFitsExpansion(std::int32_t written) noexcept {
  return written > 0 &&
         remainingChunkCount(written) <= static_cast<std::int32_t>(kMaxExpansionChunks);
}

}  // namespace

std::uint16_t rescaleTempoToV3(std::uint16_t ff7Tempo) noexcept {
  if (ff7Tempo == 0) return 0;
  const std::uint64_t scaled = static_cast<std::uint64_t>(ff7Tempo) * kV3TempoDivisorMicro;
  const std::uint64_t rounded = (scaled + kFf7TempoDivisorMicro / 2) / kFf7TempoDivisorMicro;
  return static_cast<std::uint16_t>(std::clamp<std::uint64_t>(rounded, 1, 0xFFFFu));
}

std::uint16_t rescaleTempoToFf7(std::uint16_t v3Tempo) noexcept {
  if (v3Tempo == 0) return 0;
  const std::uint64_t scaled = static_cast<std::uint64_t>(v3Tempo) * kFf7TempoDivisorMicro;
  const std::uint64_t rounded = (scaled + kV3TempoDivisorMicro / 2) / kV3TempoDivisorMicro;
  return static_cast<std::uint16_t>(std::clamp<std::uint64_t>(rounded, 1, 0xFFFFu));
}

std::uint8_t tuningToV3(std::uint8_t ff7Raw) noexcept {
  const int raw = static_cast<int>(static_cast<std::int8_t>(ff7Raw));
  const double ff7Ratio = std::pow(2.0, static_cast<double>(raw) / 128.0);
  // V3.x unit: ratio = 1 + t/128 (see the header's law note).
  const int t = static_cast<int>(std::lround(128.0 * (ff7Ratio - 1.0)));
  return tuningByteFrom(t);
}

std::uint8_t tuningToFf7(std::uint8_t v3Raw) noexcept {
  const int raw = static_cast<int>(static_cast<std::int8_t>(v3Raw));
  const double v3Ratio = 1.0 + static_cast<double>(raw) / 128.0;
  if (v3Ratio <= 0.0) return static_cast<std::uint8_t>(0x80);  // -128: no pitch
  const int r = static_cast<int>(std::lround(128.0 * std::log2(v3Ratio)));
  return tuningByteFrom(r);
}

MappedSequence mapEffects(const Sequence& source, AkaoVersion targetVersion,
                          const play::AkaoBank* bank) {
  MappedSequence out;
  out.sequence = source;
  out.sequence.tracks.clear();
  out.sequence.noteCount = 0;
  out.sequence.diagnostics = source.diagnostics;
  out.report = EffectMapReport{};

  std::size_t sourceEvents = 0;
  for (const Track& track : source.tracks) sourceEvents += track.events.size();

  if (!isV3(targetVersion)) {
    out.sequence.tracks = source.tracks;
    out.report.dropped = static_cast<int>(sourceEvents);
    out.report.diagnostics.push_back(
        "effect map: " + versionName(targetVersion) +
        " is not a V3.x vocabulary; the source model was copied unchanged and every event is counted "
        "dropped (an output driver must not call the V3 map for this target)");
    return out;
  }

  const std::span<const std::uint16_t> table = deltaTimeTable();
  const bool convertedSong = bank != nullptr && !bank->articulations.empty();

  DropTally drops;
  int tuningEvents = 0;
  int tempoEvents = 0;
  int tempoSlideEvents = 0;
  int explicitLengthNotes = 0;
  int longNotesExpanded = 0;
  int longTiesExpanded = 0;
  int longRestsExpanded = 0;

  const auto noteDuration = [&table](int durationIndex) -> std::int32_t {
    if (durationIndex < 0 || static_cast<std::size_t>(durationIndex) >= table.size()) return 0;
    return table[static_cast<std::size_t>(durationIndex)];
  };

  // ---------------------------------------------------------------- pass A: translate each event
  std::vector<std::vector<Event>> mapped;
  std::vector<std::vector<std::size_t>> sourceIndexOf;  // mapped event -> source event index
  mapped.reserve(source.tracks.size());
  sourceIndexOf.reserve(source.tracks.size());

  for (const Track& track : source.tracks) {
    std::vector<Event> events;
    std::vector<std::size_t> origins;
    events.reserve(track.events.size());
    origins.reserve(track.events.size());
    const auto keep = [&events, &origins](Event event, std::size_t sourceIndex) {
      events.push_back(std::move(event));
      origins.push_back(sourceIndex);
    };

    for (std::size_t si = 0; si < track.events.size(); ++si) {
      const Event& sourceEvent = track.events[si];
      const std::uint8_t op = sourceEvent.opcode;

      // ---- notes, ties and rests (0x00..0x99): the V3.x streams use the same 11-entry table and add
      // explicit-length forms for anything it cannot express (docs/71 Section 2).
      if (op < 0xA0) {
        Event event = baseEventCopy(sourceEvent);
        if (op <= 0x83) {
          const int durationIndex = op % 11;
          const std::int32_t written = sourceEvent.deltaTime > 0 ? sourceEvent.deltaTime
                                                                 : noteDuration(durationIndex);
          if (written == noteDuration(durationIndex)) {
            event.opcode = op;
            setRaw(event, sourceEvent.operandBytes, sourceEvent.raw[0], sourceEvent.raw[1],
                   sourceEvent.raw[2]);
            event.category = Category::Note;
            event.mnemonic = "Note";
            event.deltaTime = written;
            keep(std::move(event), si);
            out.report.identity++;
          } else if (written >= 1 && written <= 256) {
            event.opcode = static_cast<std::uint8_t>(0xF0 + op / 11);
            setRaw(event, 1, written == 256 ? static_cast<std::uint8_t>(0)
                                           : static_cast<std::uint8_t>(written));
            event.category = Category::Note;
            event.mnemonic = "Note (explicit length)";
            event.deltaTime = written;
            keep(std::move(event), si);
            out.report.converted++;
            explicitLengthNotes++;
          } else if (spanFitsExpansion(written)) {
            // A LONG NOTE IS A NOTE BYTE PLUS CHAINED TIES, not a drop. The target expresses an
            // arbitrarily long held note this way and the FF9 importer's tie fold turns the chain back
            // into one note of the whole written span (docs/71 Section 2).
            const int pitchClass = op / 11;
            const std::vector<SpanChunk> chunks = splitLongNoteSpan(written, table);
            std::int32_t at = 0;
            for (std::size_t c = 0; c < chunks.size(); ++c) {
              Event chunkEvent = baseEventCopy(sourceEvent);
              chunkEvent.tick = sourceEvent.tick + at;
              chunkEvent.deltaTime = chunks[c].ticks;
              chunkEvent.duration = c == 0 ? written : chunks[c].ticks;
              chunkEvent.key = c == 0 ? sourceEvent.key : -1;
              if (c == 0) {
                chunkEvent.category = Category::Note;
                if (chunks[c].deltaForm) {
                  chunkEvent.opcode = static_cast<std::uint8_t>(pitchClass * 11 + chunks[c].deltaIndex);
                  setRaw(chunkEvent, 0);
                  chunkEvent.mnemonic = "Note (long, delta-table first chunk)";
                } else {
                  chunkEvent.opcode = static_cast<std::uint8_t>(0xF0 + pitchClass);
                  setRaw(chunkEvent, 1, spanByte(chunks[c].ticks));
                  chunkEvent.mnemonic = "Note (long, explicit length)";
                  ++explicitLengthNotes;
                }
              } else {
                chunkEvent.opcode = 0xFC;  // explicit-length Tie: the note byte's continuation
                setRaw(chunkEvent, 1, spanByte(chunks[c].ticks));
                chunkEvent.category = Category::Tie;
                chunkEvent.mnemonic = "Tie (long note continuation)";
                ++explicitLengthNotes;
              }
              keep(std::move(chunkEvent), si);
              at += chunks[c].ticks;
            }
            out.report.converted++;
            ++longNotesExpanded;
          } else {
            drops("written span over the expansion limit",
                  "the note is longer than the 256-tick chunks the V3.x tie chain is limited to here "
                  "(more than 4096 chained events)")++;
          }
        } else if (op <= 0x8E) {
          const int durationIndex = (op - 0x84) % 11;
          const std::int32_t written = sourceEvent.deltaTime > 0 ? sourceEvent.deltaTime
                                                                 : noteDuration(durationIndex);
          if (written == noteDuration(durationIndex)) {
            event.opcode = op;
            setRaw(event, sourceEvent.operandBytes, sourceEvent.raw[0], sourceEvent.raw[1],
                   sourceEvent.raw[2]);
            event.category = Category::Tie;
            event.mnemonic = "Tie";
            event.deltaTime = written;
            keep(std::move(event), si);
            out.report.identity++;
          } else if (written >= 1 && written <= 256) {
            event.opcode = 0xFC;
            setRaw(event, 1, written == 256 ? static_cast<std::uint8_t>(0)
                                           : static_cast<std::uint8_t>(written));
            event.category = Category::Tie;
            event.mnemonic = "Tie (explicit length)";
            event.deltaTime = written;
            keep(std::move(event), si);
            out.report.converted++;
            explicitLengthNotes++;
          } else if (spanFitsExpansion(written)) {
            // A LONG TIE IS A CHAIN OF EXPLICIT-LENGTH TIES (docs/71 Section 2): the tie holds the
            // previous note; splitting it into 0xFC chunks changes nothing about what sounds.
            const std::vector<SpanChunk> chunks = splitLongChainSpan(written);
            std::int32_t at = 0;
            for (const SpanChunk& chunk : chunks) {
              Event chunkEvent = baseEventCopy(sourceEvent);
              chunkEvent.tick = sourceEvent.tick + at;
              chunkEvent.deltaTime = chunk.ticks;
              chunkEvent.duration = chunk.ticks;
              chunkEvent.key = -1;
              chunkEvent.opcode = 0xFC;
              setRaw(chunkEvent, 1, spanByte(chunk.ticks));
              chunkEvent.category = Category::Tie;
              chunkEvent.mnemonic = "Tie (long, explicit length)";
              keep(std::move(chunkEvent), si);
              at += chunk.ticks;
              ++explicitLengthNotes;
            }
            out.report.converted++;
            ++longTiesExpanded;
          } else {
            drops("written span over the expansion limit",
                  "the tie is longer than the 256-tick chunks the V3.x tie chain is limited to here "
                  "(more than 4096 chained events)")++;
          }
        } else if (op <= 0x99) {
          const int durationIndex = (op - 0x8F) % 11;
          const std::int32_t written = sourceEvent.deltaTime > 0 ? sourceEvent.deltaTime
                                                                 : noteDuration(durationIndex);
          if (written == noteDuration(durationIndex)) {
            event.opcode = op;
            setRaw(event, sourceEvent.operandBytes, sourceEvent.raw[0], sourceEvent.raw[1],
                   sourceEvent.raw[2]);
            event.category = Category::Rest;
            event.mnemonic = "Rest";
            event.deltaTime = written;
            keep(std::move(event), si);
            out.report.identity++;
          } else if (written >= 1 && written <= 256) {
            event.opcode = 0xFD;
            setRaw(event, 1, written == 256 ? static_cast<std::uint8_t>(0)
                                           : static_cast<std::uint8_t>(written));
            event.category = Category::Rest;
            event.mnemonic = "Rest (explicit length)";
            event.deltaTime = written;
            keep(std::move(event), si);
            out.report.converted++;
            explicitLengthNotes++;
          } else if (spanFitsExpansion(written)) {
            // A LONG REST IS A CHAIN OF EXPLICIT-LENGTH RESTS (docs/71 Section 2); it already releases
            // the voice, so splitting it into 0xFD chunks cannot resurrect a note.
            const std::vector<SpanChunk> chunks = splitLongChainSpan(written);
            std::int32_t at = 0;
            for (const SpanChunk& chunk : chunks) {
              Event chunkEvent = baseEventCopy(sourceEvent);
              chunkEvent.tick = sourceEvent.tick + at;
              chunkEvent.deltaTime = chunk.ticks;
              chunkEvent.duration = chunk.ticks;
              chunkEvent.opcode = 0xFD;
              setRaw(chunkEvent, 1, spanByte(chunk.ticks));
              chunkEvent.category = Category::Rest;
              chunkEvent.mnemonic = "Rest (long, explicit length)";
              keep(std::move(chunkEvent), si);
              at += chunk.ticks;
              ++explicitLengthNotes;
            }
            out.report.converted++;
            ++longRestsExpanded;
          } else {
            drops("written span over the expansion limit",
                  "the rest is longer than the 256-tick chunks the V3.x rest chain is limited to here "
                  "(more than 4096 chained events)")++;
          }
        } else {
          // 0x9A..0x9F: undefined by the format; never reached in a correctly aligned stream.
          drops("undefined byte 0x9A..0x9F", "the format leaves these bytes undefined")++;
        }
        continue;
      }

      // ---- the shared command block 0xA0..0xCB: identity (docs/77 Section 2).
      if (op <= 0xCB) {
        Event event = baseEventCopy(sourceEvent);
        event.opcode = op;
        setRaw(event, sourceEvent.operandBytes, sourceEvent.raw[0], sourceEvent.raw[1],
               sourceEvent.raw[2]);
        event.category = sourceEvent.category;
        event.mnemonic = sourceEvent.mnemonic;
        syncOperand(event);
        keep(std::move(event), si);
        out.report.identity++;
        continue;
      }

      // ---- 0xCC slur/legato on: V3.x 0xCC is the real SlurOn, so the byte and its semantics carry.
      if (op == 0xCC) {
        Event event = baseEventCopy(sourceEvent);
        event.opcode = 0xCC;
        setRaw(event, 0);
        event.category = Category::Control;
        event.mnemonic = "SlurOn";
        keep(std::move(event), si);
        out.report.identity++;
        continue;
      }

      // ---- 0xCD slur/legato off: IDENTITY. The old comment here called it a V3.x no-op on the
      // strength of the FF8 driver's handler table (docs/64 Section 6.2) and dropped it, which was
      // wrong for V3_2: measured on the real driver this round (a synthetic `CC, note, note, CD, note`
      // stream in 315 Slew of Love Letters' own image, which carries the slur handlers), the boundary
      // after `CD` writes a KEYOFF and a KEYON - a release and re-attack - while the boundary before it
      // only writes a new PITCH (the sounding voice is retuned). So `CD` really does end the slur on
      // VERSION_3_2 and must travel. See docs/109.
      if (op == 0xCD) {
        Event event = baseEventCopy(sourceEvent);
        event.opcode = 0xCD;
        setRaw(event, 0);
        event.category = Category::Control;
        event.mnemonic = "SlurOff";
        keep(std::move(event), si);
        out.report.identity++;
        continue;
      }

      // ---- noise with delay 0xCE/0xCF: identity.
      if (op == 0xCE || op == 0xCF) {
        Event event = baseEventCopy(sourceEvent);
        event.opcode = op;
        setRaw(event, sourceEvent.operandBytes, sourceEvent.raw[0], sourceEvent.raw[1],
               sourceEvent.raw[2]);
        event.category = Category::Control;
        event.mnemonic = sourceEvent.mnemonic;
        syncOperand(event);
        keep(std::move(event), si);
        out.report.identity++;
        continue;
      }

      // ---- 0xD0/0xD1 full-length-note mode (LegatoOn/LegatoOff):
      // FF8 (VERSION_3_1): real switch is FE 1A / FE 1B (`track+0x30` bit 0x40, docs/64 §6.2).
      // FF9 (VERSION_3_2): literal no-ops because V3_2 already plays full written span without a -2 cut.
      if (op == 0xD0 || op == 0xD1) {
        if (targetVersion == AkaoVersion::V3_1) {
          Event event = baseEventCopy(sourceEvent);
          event.opcode = 0xFE;
          setRaw(event, 1, op == 0xD0 ? static_cast<std::uint8_t>(0x1A)
                                      : static_cast<std::uint8_t>(0x1B));
          event.category = Category::Control;
          event.mnemonic = op == 0xD0 ? "LegatoOn" : "LegatoOff";
          syncOperand(event);
          keep(std::move(event), si);
          out.report.relocated++;
          continue;
        }
        drops("0xD0/0xD1 full-length-note mode",
              "VERSION_3_2 already plays full written note durations without a -2 cut (no-op in V3_2)")++;
        continue;
      }

      if (op >= 0xD2 && op <= 0xDC) {
        Event event = baseEventCopy(sourceEvent);
        if (op == 0xD8 || op == 0xD9) {
          // The tuning LAW differs: FF7's byte is an octave exponent (2^(raw/128)), the V3.x byte is a
          // signed pitch multiplier. Rescale the unit and say so in the report.
          event.opcode = op;
          setRaw(event, 1, tuningToV3(sourceEvent.raw[0]));
          event.category = Category::Control;
          event.mnemonic = op == 0xD8 ? "Tuning" : "TuningRel";
          syncOperand(event);
          keep(std::move(event), si);
          out.report.converted++;
          tuningEvents++;
        } else {
          event.opcode = op;
          setRaw(event, sourceEvent.operandBytes, sourceEvent.raw[0], sourceEvent.raw[1],
                 sourceEvent.raw[2]);
          event.category = sourceEvent.category;
          event.mnemonic = sourceEvent.mnemonic;
          syncOperand(event);
          keep(std::move(event), si);
          out.report.identity++;
        }
        continue;
      }

      if (op >= 0xDD && op <= 0xDF) {
        Event event = baseEventCopy(sourceEvent);
        event.opcode = op;
        setRaw(event, sourceEvent.operandBytes, sourceEvent.raw[0], sourceEvent.raw[1],
               sourceEvent.raw[2]);
        event.category = sourceEvent.category;
        event.mnemonic = sourceEvent.mnemonic;
        syncOperand(event);
        keep(std::move(event), si);
        out.report.identity++;
        continue;
      }

      // ---- 0xE0..0xE7: not in the FF7 vocabulary the model speaks; no V3.x equivalent either.
      if (op <= 0xE7) {
        drops("0xE0..0xE7 (unimplemented in both vocabularies)",
              "these bytes have no FF7-model meaning and no shared V3.x meaning")++;
        continue;
      }

      // ---- tempo: FF7 0xE8/0xE9 -> V3.x FE 00/01 with the divisor rescaled exactly.
      if (op == 0xE8) {
        Event event = baseEventCopy(sourceEvent);
        const std::uint16_t period = rescaleTempoToV3(u16Of(sourceEvent.raw[0], sourceEvent.raw[1]));
        event.opcode = 0xFE;
        setRaw(event, 3, 0x00, static_cast<std::uint8_t>(period & 0xFF),
               static_cast<std::uint8_t>(period >> 8));
        event.category = Category::Tempo;
        event.mnemonic = "Tempo";
        syncOperand(event);
        keep(std::move(event), si);
        out.report.converted++;
        tempoEvents++;
        continue;
      }
      if (op == 0xE9) {
        Event event = baseEventCopy(sourceEvent);
        const std::uint16_t target =
            rescaleTempoToV3(u16Of(sourceEvent.raw[1], sourceEvent.raw[2]));
        event.opcode = 0xFE;
        setRaw(event, 2, 0x01, sourceEvent.raw[0]);
        event.category = Category::Tempo;
        event.mnemonic = "TempoFade";
        syncOperand(event);
        event.target = target;  // the u16 target; the writer composes FE 01 <len> <lo> <hi>
        keep(std::move(event), si);
        out.report.converted++;
        tempoSlideEvents++;
        continue;
      }

      // ---- reverb depth and slide: FE 02/03 (relocated; the u16 is the same SPU depth register).
      if (op == 0xEA) {
        Event event = baseEventCopy(sourceEvent);
        event.opcode = 0xFE;
        setRaw(event, 3, 0x02, sourceEvent.raw[0], sourceEvent.raw[1]);
        event.category = Category::Control;
        event.mnemonic = "ReverbDepth";
        syncOperand(event);
        keep(std::move(event), si);
        out.report.relocated++;
        continue;
      }
      if (op == 0xEB) {
        Event event = baseEventCopy(sourceEvent);
        event.opcode = 0xFE;
        setRaw(event, 2, 0x03, sourceEvent.raw[0]);
        event.category = Category::Control;
        event.mnemonic = "ReverbDepthFade";
        syncOperand(event);
        event.target = u16Of(sourceEvent.raw[1], sourceEvent.raw[2]);
        keep(std::move(event), si);
        out.report.relocated++;
        continue;
      }

      // ---- drum mode 0xEC/0xED: the V3.x kit is a structure this writer does not emit, and a converted
      // source's drums are baked as programs. Named with the reason that applies to this model.
      if (op == 0xEC || op == 0xED) {
        if (convertedSong) {
          drops("0xEC/0xED drum mode",
                "converted-source drums are baked as programs and this encoder writes no V3.x drum kit, "
                "so the mode switch itself is lost")++;
        } else {
          drops("0xEC/0xED drum mode",
                "the V3.x drum kit is a structure outside the sequence and this encoder does not write "
                "one; the kit cannot travel")++;
        }
        continue;
      }

      // ---- jump / conditional jump / loop branch / break: FE 06/07/08/09. The destination is carried
      // in Event::target and the displacement is composed by the writer.
      if (op == 0xEE || op == 0xEF) {
        Event event = baseEventCopy(sourceEvent);
        event.opcode = 0xFE;
        if (op == 0xEE) {
          setRaw(event, 3, 0x06);
          event.mnemonic = "Jump";
          event.category = Category::Jump;
        } else {
          setRaw(event, 2, 0x07, sourceEvent.raw[0]);
          event.mnemonic = "CpuConditionalJump";
          event.category = Category::Jump;
        }
        syncOperand(event);
        keep(std::move(event), si);
        out.report.relocated++;
        continue;
      }
      if (op == 0xF0 || op == 0xF1) {
        Event event = baseEventCopy(sourceEvent);
        event.opcode = 0xFE;
        setRaw(event, 2, op == 0xF0 ? 0x08 : 0x09, sourceEvent.raw[0]);
        event.mnemonic = op == 0xF0 ? "LoopBranch" : "LoopBreak";
        event.category = Category::Loop;
        syncOperand(event);
        keep(std::move(event), si);
        out.report.relocated++;
        continue;
      }

      // ---- program change without attack: FE 0A.
      if (op == 0xF2) {
        Event event = baseEventCopy(sourceEvent);
        event.opcode = 0xFE;
        setRaw(event, 2, 0x0A, sourceEvent.raw[0]);
        event.category = Category::Control;
        event.mnemonic = "ProgramChangeNoAttack";
        syncOperand(event);
        keep(std::move(event), si);
        out.report.relocated++;
        continue;
      }

      // ---- overlay / alternate voices: no V3.x representation (docs/64 Section 6.11 measured that the
      // overlay pair does not exist as an opcode in FF8's BGM player).
      if (op >= 0xF4 && op <= 0xF7) {
        drops("0xF4..0xF7 overlay voice",
              "V3.x's BGM player has no overlay/alternate voice commands at all (docs/64 Section 6.11)")++;
        continue;
      }
      if (op == 0xF8 || op == 0xF9) {
        drops("0xF8/0xF9 alternate voice",
              "V3.x's BGM player has no overlay/alternate voice commands at all (docs/64 Section 6.11)")++;
        continue;
      }
      if (op == 0xF3 || (op >= 0xFA && op <= 0xFC) || op == 0xFF) {
        drops("0xF3/0xFA..0xFC/0xFF (unimplemented)",
              "neither the FF7 model nor the V3.x vocabulary gives these bytes a meaning")++;
        continue;
      }

      // ---- time signature and measure: FF7 0xFD/0xFE -> V3.x FE 15/16 (relocated, operands carried).
      if (op == 0xFD || op == 0xFE) {
        Event event = baseEventCopy(sourceEvent);
        event.opcode = 0xFE;
        setRaw(event, 3, op == 0xFD ? 0x15 : 0x16, sourceEvent.raw[0], sourceEvent.raw[1]);
        event.category = Category::Meter;
        event.mnemonic = op == 0xFD ? "TimeSignature" : "Measure";
        syncOperand(event);
        keep(std::move(event), si);
        out.report.relocated++;
        continue;
      }

      // Anything else has no established shared meaning.
      drops("unmapped command", "no established V3.x equivalent for this byte")++;
    }

    mapped.push_back(std::move(events));
    sourceIndexOf.push_back(std::move(origins));
  }

  // ---------------------------------------------------------------- pass B: identity numbering
  //
  // The mapped sequence's `Event::offset` is an identity, not a byte offset (see the header). Every
  // surviving event gets one, in track order, which is also the order the byte layout follows.
  std::vector<std::vector<int>> identity;
  std::vector<std::vector<int>> identityBySource;
  identity.reserve(mapped.size());
  identityBySource.reserve(mapped.size());
  // Identities start at 1: 0 is the model's "no destination", so a branch that legitimately targets the
  // very first surviving event must not be mistaken for an unresolved one.
  int nextIdentity = 1;
  std::size_t flatSourceIndex = 0;
  std::vector<int> indexToIdentity(sourceEvents, -1);
  std::vector<std::pair<std::uint32_t, int>> offsetToIdentity;
  std::vector<std::pair<std::uint32_t, int>> trackStartToIdentity;
  for (std::size_t t = 0; t < mapped.size(); ++t) {
    std::vector<int> perTrack;
    perTrack.reserve(mapped[t].size());
    for (std::size_t i = 0; i < mapped[t].size(); ++i) {
      perTrack.push_back(nextIdentity++);
    }
    std::vector<int> bySource(source.tracks[t].events.size(), -1);
    for (std::size_t i = 0; i < mapped[t].size(); ++i) {
      // FIRST RETAINED EVENT WINS. A long-span expansion turns one source event into a note plus a
      // chain of ties; a branch that targets that source event must land on the NOTE (the start of the
      // held span), not on its last continuation chunk.
      int& slot = bySource[sourceIndexOf[t][i]];
      if (slot < 0) slot = perTrack[i];
    }
    if (!perTrack.empty() && source.tracks[t].offset != 0) {
      trackStartToIdentity.emplace_back(source.tracks[t].offset, perTrack.front());
    }
    for (std::size_t si = 0; si < source.tracks[t].events.size(); ++si) {
      const std::uint32_t offset = source.tracks[t].events[si].offset;
      if (offset != 0 && bySource[si] >= 0) offsetToIdentity.emplace_back(offset, bySource[si]);
      if (flatSourceIndex < indexToIdentity.size() && bySource[si] >= 0) {
        indexToIdentity[flatSourceIndex] = bySource[si];
      }
      ++flatSourceIndex;
    }
    identity.push_back(std::move(perTrack));
    identityBySource.push_back(std::move(bySource));
  }

  const auto resolveTarget = [&](const Event& origin, std::size_t trackIndex,
                                 std::size_t sourceIndex) -> int {
    const std::uint32_t destination = origin.target;
    if (destination == 0) return 0;
    for (const auto& [offset, id] : offsetToIdentity) {
      if (offset == destination) return id;
    }
    for (const auto& [offset, id] : trackStartToIdentity) {
      if (offset == destination) return id;
    }
    // An image-less model keeps branch destinations as INDEXES into the event list (see
    // `layoutImageLessSequence`), so accept that convention too.
    if (static_cast<std::size_t>(destination) < indexToIdentity.size() &&
        indexToIdentity[static_cast<std::size_t>(destination)] >= 0) {
      return indexToIdentity[static_cast<std::size_t>(destination)];
    }
    // The destination event was dropped with the rest of its class: retarget to the first SURVIVING
    // event at or after the destination's own position, which is "continue from here". Finding the
    // destination by its byte offset (or by the image-less index convention) matters: the next
    // surviving event may well be BEFORE the branch that names it.
    const std::vector<Event>& events = source.tracks[trackIndex].events;
    std::size_t destinationIndex = sourceIndex;
    bool foundDestination = false;
    for (std::size_t j = 0; j < events.size(); ++j) {
      if (events[j].offset != 0 && events[j].offset == destination) {
        destinationIndex = j;
        foundDestination = true;
        break;
      }
    }
    if (!foundDestination && static_cast<std::size_t>(destination) < events.size()) {
      destinationIndex = static_cast<std::size_t>(destination);
    }
    for (std::size_t j = destinationIndex; j < identityBySource[trackIndex].size(); ++j) {
      if (identityBySource[trackIndex][j] >= 0) return identityBySource[trackIndex][j];
    }
    return -1;
  };

  // ---------------------------------------------------------------- pass C: emit the mapped model
  for (std::size_t t = 0; t < mapped.size(); ++t) {
    Track track = source.tracks[t];
    track.events.clear();
    track.events.reserve(mapped[t].size());
    track.loopPoint = 0;  // source byte offsets; the mapped sequence has no byte layout yet
    track.loopEnd = 0;
    track.reachedEnd = false;
    for (std::size_t i = 0; i < mapped[t].size(); ++i) {
      Event event = mapped[t][i];
      event.offset = static_cast<std::uint32_t>(identity[t][i]);
      const bool branch = event.opcode == 0xFE &&
                          (event.raw[0] == 0x06 || event.raw[0] == 0x07 ||
                           event.raw[0] == 0x08 || event.raw[0] == 0x09);
      if (branch) {
        const std::size_t sourceIndex = sourceIndexOf[t][i];
        const Event& origin = source.tracks[t].events[sourceIndex];
        const int target = resolveTarget(origin, t, sourceIndex);
        if (target < 0) {
          event.target = 0;
          out.report.diagnostics.push_back(
              "a branch destination could not be resolved after mapping (source target " +
              std::to_string(origin.target) +
              "); the branch is written with a zero displacement rather than guessed");
        } else {
          event.target = static_cast<std::uint32_t>(target);
        }
      }
      track.events.push_back(std::move(event));
      if (track.events.back().category == Category::End) track.reachedEnd = true;
    }
    out.sequence.noteCount += static_cast<std::size_t>(
        std::count_if(track.events.begin(), track.events.end(),
                      [](const Event& event) { return event.category == Category::Note; }));
    out.sequence.tracks.push_back(std::move(track));
  }

  out.sequence.trackBits = 0;
  for (std::size_t t = 0; t < out.sequence.tracks.size() && t < 32; ++t) {
    out.sequence.trackBits |= (1ull << t);
  }

  // ---------------------------------------------------------------- report
  out.report.dropped = drops.total();
  drops.appendDiagnostics(out.report.diagnostics);
  if (tempoEvents != 0 || tempoSlideEvents != 0) {
    out.report.diagnostics.push_back(
        "tempo rescaled by the measured divisor pair 218.453333/214.998204 (exact integer ratio " +
        std::to_string(kV3TempoDivisorMicro) + "/" + std::to_string(kFf7TempoDivisorMicro) + "): " +
        std::to_string(tempoEvents) + " tempo, " + std::to_string(tempoSlideEvents) +
        " tempo-slide event(s)");
  }
  if (tuningEvents != 0) {
    out.report.diagnostics.push_back(
        "0xD8/0xD9 tuning rescaled from the measured FF7 octave law 2^(raw/128) to the V3.x signed "
        "pitch multiplier 1+raw/128: " +
        std::to_string(tuningEvents) +
        " event(s); the V3.x centre is INFERRED (docs/64 Section 6.3), so this is a law conversion "
        "with a stated uncertainty rather than a bit-exact copy");
  }
  if (explicitLengthNotes != 0) {
    out.report.diagnostics.push_back(
        std::to_string(explicitLengthNotes) +
        " note/tie/rest event(s) used the V3.x explicit-length forms (0xF0..0xFB/0xFC/0xFD) because "
        "their written duration is not in the 11-entry delta table");
  }
  // THE LONG-SPAN EXPANSION IS REPORTED, NOT DROPPED. A source event over the explicit byte's 256 ticks
  // becomes a note plus a chain of 0xFC ties (or a chain of 0xFD rests), which the target plays as one
  // held note/rest of the whole written span (akao_ff9_import.cpp's `Kind::Tie` fold).
  const int longSpans = longNotesExpanded + longTiesExpanded + longRestsExpanded;
  if (longSpans != 0) {
    out.report.diagnostics.push_back(
        "expanded " + std::to_string(longNotesExpanded) + " long note(s), " +
        std::to_string(longTiesExpanded) + " long tie(s) and " + std::to_string(longRestsExpanded) +
        " long rest(s) into V3.x explicit-length chains (a note or rest byte plus chained 0xFC tie / "
        "0xFD rest events) instead of dropping them");
  }
  out.report.diagnostics.push_back("effect map to " + versionName(targetVersion) +
                                   ": identity=" + std::to_string(out.report.identity) +
                                   ", relocated=" + std::to_string(out.report.relocated) +
                                   ", converted=" + std::to_string(out.report.converted) +
                                   ", approximated=" + std::to_string(out.report.approximated) +
                                   ", dropped=" + std::to_string(out.report.dropped));
  return out;
}

}  // namespace akseq::codec::akao
