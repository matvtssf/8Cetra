// Akao Sequencer — Conker's Bad Fur Day / GoldenEye 007: the COMPACT-SEQUENCE WRITER.
//
// WHAT THIS IS. The canonical model (48 ppqn, `codec::akao::Sequence`) turned back into the SDK's compact-sequence
// byte stream - the dialect `conker_format.cpp` reads and `csplayer.c` plays. It exists for the export button: the
// N64 writer's MML dialect (SM64/OoT/MM) cannot express this family, and before this the product refused an edited
// Conker/GoldenEye document outright (docs/220's open list, docs/222 §7).
//
// THE FORMAT, from the reader's own laws (`conker_format.cpp`, `conker.h`):
//   header   16 x u32 track offsets (0 = inactive), then u32 division; each payload starts at its offset.
//   event    var-length delta (big-endian 7-bit continuation), then a status byte.
//            0x8n/0x9n/0xAn/0xBn/0xEn take data1+data2, 0xCn/0xDn take data1; a note-on (0x9n) then carries a
//              var-length DURATION - the compact dialect states a note's whole length up front, so the model's
//              note + the ties that follow it are FOLDED into that duration here.
//            0xFF 0x51 rr gg bb: tempo, microseconds per quarter.
//            0xFF 0x2E aa bb:  loop-start marker (the engine ignores it; the jump comes from 0x2D).
//            0xFF 0x2D count current <u32 back>: loop end. `current = 0xFF` repeats forever and `back` is the
//              distance from AFTER these six bytes to the byte the cursor must stand on at the section start.
//            0xFF 0x2F: end of track.
//
// THE SECTION LAWS, which the placement below exists for (`conker_format.cpp`'s walk, `ge_expand.py`'s model):
//   * a loop end's target is the byte the cursor STANDS ON at the top of an iteration, and the section's start
//     tick is the tick the clock reads when the cursor arrives there - i.e. the tick of the last event BEFORE
//     the marker. The marker is therefore written with a ZERO delta at the current clock, and the section's
//     deltas carry the rest: the section replays [P, H) where P is that arrival tick, exactly as the source does;
//   * the loop end is written when the clock reaches H, its own delta advancing the clock from the previous
//     event's tick to H.
//
// THE CONVERSION LAW (measured against the corpus, `tests/n64_goldeneye.cpp` section [5]):
//   * compact ticks = model ticks * `tickScale` (8: 48 ppqn -> division 384, GoldenEye's division on all 59
//     sequences), so timing is exact and the tempo meta is the model's tempo unchanged;
//   * a model note's velocity is the channel's last `0xA8` Expression (the import's `bakedExpression` is the
//     identity), so every note reaches the stream with the velocity the document says;
//   * the model's channel controls map back to the CCs this family states: `0xA3` -> CC7 (volume), `0xAA` -> CC10
//     (pan), `0xEA` -> CC91 (the wet fraction; `0xC2` is derived from it and is not written);
//   * `0xA1` ProgramChange -> the compact program change, `0xE8` Tempo -> `FF 51`, `0xC0`/`0xD8`
//     transpose+tuning -> a pitch bend of (whole*100 + tuning*100/128) cents at `bendRangeCents`;
//   * the model's ONE song loop becomes a track-local pair on every channel that carries it (the compact
//     player's loops are per track, so that is the faithful shape);
//   * anything the dialect cannot express is COUNTED in the report, never silently dropped: a rest only
//     advances the clock, a `0xC2` is implied by its `0xEA`, an event past the loop end can never play, and a
//     delta that would have to go backwards is clamped (and named).
//
// EVERY TRACK IS MONOPHONIC IN THE MODEL and a compact track is not (the player allocates a voice per note-on),
// so the caller passes `channelOfTrack` - the import's own model-track -> source-channel map
// (`ConkerFxUsage::modelTrackChannel`) - and the writer MERGES the voices of one channel back into that channel's
// track. Without a map, model track i becomes channel i, and more than 16 tracks is a named refusal.

#include "akseq/codec/n64/conker_import.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace akseq::codec::n64 {

namespace {

using base::Code;

template <class T>
Result<T> fail(Code code, std::string detail) {
  Result<T> result;
  result.error = Error{code, std::move(detail), 0};
  return result;
}

// The reader's byte reader treats 0xFE as its BACK-REFERENCE code (a literal 0xFE is written `FE FE`), so every byte
// a reader consumes through `get()` must be escaped here - the var-length groups and the tempo's three operands.
// The loop-end's six bytes are read PHYSICALLY (`physical()`, no window, no escape), so they are written raw.
void putByte(std::uint8_t value, std::vector<std::uint8_t>& out) {
  out.push_back(value);
  if (value == 0xFE) out.push_back(0xFE);
}

// The reader's var-length: big-endian 7-bit groups, the high bit meaning "more follows".
void putVarLen(std::uint32_t value, std::vector<std::uint8_t>& out) {
  std::uint8_t buffer[5] = {0, 0, 0, 0, 0};
  int count = 0;
  buffer[count++] = static_cast<std::uint8_t>(value & 0x7F);
  while ((value >>= 7) != 0) {
    buffer[count++] = static_cast<std::uint8_t>((value & 0x7F) | 0x80);
  }
  for (int i = count - 1; i >= 0; --i) putByte(buffer[i], out);
}

constexpr int kCompactTracks = kConkerMaxTracks;
constexpr int kCompactHeaderBytes = static_cast<int>(kConkerSequenceHeaderBytes);
constexpr std::uint8_t kMetaTempo = 0x51;
constexpr std::uint8_t kMetaLoopStart = 0x2E;
constexpr std::uint8_t kMetaLoopEnd = 0x2D;
constexpr std::uint8_t kMetaEndOfTrack = 0x2F;

// The model opcodes this family's import emits (`conker_import.cpp`, measured).
constexpr std::uint8_t kOpExpression = 0xA8;
constexpr std::uint8_t kOpVolume = 0xA3;
constexpr std::uint8_t kOpPan = 0xAA;
constexpr std::uint8_t kOpReverbOn = 0xC2;
constexpr std::uint8_t kOpReverbDepth = 0xEA;
constexpr std::uint8_t kOpProgramChange = 0xA1;
constexpr std::uint8_t kOpTempo = 0xE8;
constexpr std::uint8_t kOpTranspose = 0xC0;
constexpr std::uint8_t kOpTuning = 0xD8;
constexpr std::uint8_t kOpLoopStart = 0xC8;
constexpr std::uint8_t kOpLoopAgain = 0xCA;

// One model event bound for one compact channel, with the channel-merge order baked in.
struct Planned {
  std::int32_t tick = 0;
  const codec::akao::Event* event = nullptr;
  int sourceTrack = 0;
  std::size_t sourceIndex = 0;
};

// A channel's stream being assembled.
struct ChannelStream {
  std::vector<std::uint8_t> bytes;
  std::int32_t clock = 0;         // the compact tick the stream has reached
  std::size_t loopStartByte = 0;  // the byte the loop end jumps back to (the marker's delta byte)
};

int scaled(std::int32_t modelTicks, int scale) {
  const std::int64_t value = static_cast<std::int64_t>(modelTicks) * scale;
  return static_cast<int>(std::clamp<std::int64_t>(value, 0, 0x0FFFFFFF));
}

// Advance the stream's clock to `to` and write the delta. A model event that runs backwards cannot be written as
// a forward delta; the event keeps the clock and the clamp is COUNTED (never silent).
void putDelta(std::int32_t to, ChannelStream& stream, const char* what, int channel,
              ConkerWriteReport& report) {
  if (to < stream.clock) {
    ++report.droppedEvents;
    report.diagnostics.push_back("channel " + std::to_string(channel) + ": " + what + " at tick " +
                                 std::to_string(to) + " is before the stream's clock " +
                                 std::to_string(stream.clock) +
                                 "; written at the clock instead (a delta cannot go backwards)");
    return;
  }
  putVarLen(static_cast<std::uint32_t>(to - stream.clock), stream.bytes);
  stream.clock = to;
}

void putLoopEnd(ChannelStream& stream, std::int32_t loopEnd, int channel, ConkerWriteReport& report) {
  putDelta(loopEnd, stream, "loop end", channel, report);
  stream.bytes.push_back(0xFF);
  stream.bytes.push_back(kMetaLoopEnd);
  stream.bytes.push_back(0x00);  // count: the source's own byte; `current` does the jumping
  stream.bytes.push_back(0xFF);  // current: repeat forever
  const std::uint32_t distance = static_cast<std::uint32_t>(stream.bytes.size() + 4u - stream.loopStartByte);
  stream.bytes.push_back(static_cast<std::uint8_t>((distance >> 24) & 0xFF));
  stream.bytes.push_back(static_cast<std::uint8_t>((distance >> 16) & 0xFF));
  stream.bytes.push_back(static_cast<std::uint8_t>((distance >> 8) & 0xFF));
  stream.bytes.push_back(static_cast<std::uint8_t>(distance & 0xFF));
  ++report.loopTracks;
}

}  // namespace

Result<std::vector<std::uint8_t>> writeConkerSequence(const codec::akao::Sequence& model,
                                                      const std::vector<int>* channelOfTrack,
                                                      const ConkerWriteOptions& options,
                                                      ConkerWriteReport* reportOut) {
  ConkerWriteReport report;
  const auto finish = [&report, reportOut]() {
    if (reportOut != nullptr) *reportOut = report;
  };
  if (model.tracks.empty()) {
    finish();
    return fail<std::vector<std::uint8_t>>(Code::NoSequence, "the document carries no track to write");
  }
  if (options.tickScale < 1 || options.compactDivision < 1) {
    finish();
    return fail<std::vector<std::uint8_t>>(Code::UnsupportedValue,
                                           "the writer's tick scale/division must be positive (" +
                                               std::to_string(options.tickScale) + "/" +
                                               std::to_string(options.compactDivision) + ")");
  }

  // ---- 1. merge the model tracks into at most 16 compact channels ------------------------------------
  std::array<std::vector<Planned>, kCompactTracks> channels;
  for (std::size_t trackIndex = 0; trackIndex < model.tracks.size(); ++trackIndex) {
    int channel = static_cast<int>(trackIndex);
    if (channelOfTrack != nullptr) {
      if (trackIndex >= channelOfTrack->size()) {
        finish();
        return fail<std::vector<std::uint8_t>>(
            Code::UnsupportedValue,
            "the channel map names " + std::to_string(channelOfTrack->size()) + " track(s) but the document has " +
                std::to_string(model.tracks.size()));
      }
      channel = (*channelOfTrack)[trackIndex];
    }
    if (channel < 0 || channel >= kCompactTracks) {
      finish();
      return fail<std::vector<std::uint8_t>>(
          Code::UnsupportedValue, "model track " + std::to_string(trackIndex) + " maps to channel " +
                                      std::to_string(channel) + "; the compact dialect has 0..15");
    }
    const codec::akao::Track& track = model.tracks[trackIndex];
    if (track.events.empty()) continue;
    ++report.mergedTracks;
    for (std::size_t i = 0; i < track.events.size(); ++i) {
      Planned planned;
      planned.tick = track.events[i].tick;
      planned.event = &track.events[i];
      planned.sourceTrack = static_cast<int>(trackIndex);
      planned.sourceIndex = i;
      channels[static_cast<std::size_t>(channel)].push_back(planned);
    }
  }
  // Stable by tick, then by source order: a channel's voices keep the order the document states, and same-tick
  // events keep the control-before-note sub-order the import wrote.
  for (std::vector<Planned>& events : channels) {
    std::stable_sort(events.begin(), events.end(), [](const Planned& a, const Planned& b) {
      if (a.tick != b.tick) return a.tick < b.tick;
      if (a.sourceTrack != b.sourceTrack) return a.sourceTrack < b.sourceTrack;
      return a.sourceIndex < b.sourceIndex;
    });
  }

  // ---- 2. the song loop (one 0xC8/0xCA pair in the model; per-channel pairs in the dialect) ----------
  std::int32_t modelLoopStart = -1;
  std::int32_t modelLoopEnd = -1;
  for (const std::vector<Planned>& events : channels) {
    for (const Planned& planned : events) {
      const codec::akao::Event& event = *planned.event;
      if (event.category != codec::akao::Category::Loop) continue;
      if (event.opcode == kOpLoopStart && modelLoopStart < 0) {
        modelLoopStart = event.tick;
      } else if (event.opcode == kOpLoopAgain && modelLoopStart >= 0 && event.tick > modelLoopStart) {
        modelLoopEnd = event.tick;
      }
    }
    if (modelLoopEnd > modelLoopStart) break;
  }
  const bool hasLoop = modelLoopStart >= 0 && modelLoopEnd > modelLoopStart;

  // ---- 3. one byte stream per channel ----------------------------------------------------------------
  std::array<ChannelStream, kCompactTracks> streams;
  for (int channel = 0; channel < kCompactTracks; ++channel) {
    const std::vector<Planned>& events = channels[static_cast<std::size_t>(channel)];
    if (events.empty()) continue;
    ChannelStream& stream = streams[static_cast<std::size_t>(channel)];
    const std::uint8_t status = static_cast<std::uint8_t>(channel & 0x0F);
    const std::int32_t loopStart = hasLoop ? scaled(modelLoopStart, options.tickScale) : -1;
    const std::int32_t loopEnd = hasLoop ? scaled(modelLoopEnd, options.tickScale) : -1;
    bool loopOpened = false;
    bool loopClosed = false;
    int lastVelocity = -1;
    ++report.tracks;

    for (std::size_t i = 0; i < events.size(); ++i) {
      const Planned& planned = events[i];
      const codec::akao::Event& event = *planned.event;
      const int tick = scaled(planned.tick, options.tickScale);

      // THE LOOP END, at `H`, before any event at or past it.
      if (hasLoop && loopOpened && !loopClosed && tick >= loopEnd) {
        putLoopEnd(stream, loopEnd, channel, report);
        loopClosed = true;
      }
      // THE LOOP-START MARKER, with a ZERO delta at the clock the cursor stands on: that clock IS the section's
      // start tick in this dialect (a jump target's arrival tick), so the section the engine replays is [P, H).
      if (hasLoop && !loopOpened && tick >= loopStart) {
        putDelta(stream.clock, stream, "loop start", channel, report);
        stream.loopStartByte = stream.bytes.size();
        stream.bytes.push_back(0xFF);
        stream.bytes.push_back(kMetaLoopStart);
        stream.bytes.push_back(0x00);
        stream.bytes.push_back(0x00);
        loopOpened = true;
      }
      if (event.category == codec::akao::Category::End) break;
      if (event.category == codec::akao::Category::Loop) continue;
      if (event.category == codec::akao::Category::Tie) {
        ++report.ties;  // folded into its note's duration; not a byte in this dialect
        continue;
      }
      if (event.category == codec::akao::Category::Rest) {
        ++report.rests;  // only advances the clock; the next delta carries it
        continue;
      }
      if (hasLoop && loopClosed) {
        ++report.droppedEvents;
        report.diagnostics.push_back("channel " + std::to_string(channel) + ": a " + event.mnemonic +
                                     " at tick " + std::to_string(planned.tick) +
                                     " is past the song loop end and can never play");
      }
      if (event.category == codec::akao::Category::Note) {
        // The note's whole length: its own duration plus the ties that follow it at the same key and tick.
        std::int32_t modelLength = std::max<std::int32_t>(1, event.duration);
        std::size_t next = i + 1;
        std::int32_t tieTick = planned.tick + modelLength;
        while (next < events.size()) {
          const codec::akao::Event& tie = *events[next].event;
          if (tie.category != codec::akao::Category::Tie) break;
          if (tie.key != event.key || tie.tick != tieTick) break;
          modelLength += std::max<std::int32_t>(1, tie.duration);
          tieTick = planned.tick + modelLength;
          ++next;
        }
        putDelta(tick, stream, "note", channel, report);
        int velocity = lastVelocity;
        if (velocity < 0) {
          velocity = 100;
          ++report.droppedEvents;
          report.diagnostics.push_back("channel " + std::to_string(channel) + ": the note at tick " +
                                       std::to_string(planned.tick) +
                                       " has no preceding Expression; written at velocity 100");
        }
        stream.bytes.push_back(static_cast<std::uint8_t>(0x90 | status));
        stream.bytes.push_back(static_cast<std::uint8_t>(std::clamp<int>(event.key, 0, 127)));
        stream.bytes.push_back(static_cast<std::uint8_t>(std::clamp(velocity, 1, 127)));
        putVarLen(static_cast<std::uint32_t>(scaled(modelLength, options.tickScale)), stream.bytes);
        ++report.notes;
        i = next - 1;  // the ties are consumed
        continue;
      }
      switch (event.opcode) {
        case kOpExpression:
          lastVelocity = std::clamp(static_cast<int>(event.operand), 0, 127);
          break;
        case kOpVolume:
          putDelta(tick, stream, "volume", channel, report);
          stream.bytes.push_back(static_cast<std::uint8_t>(0xB0 | status));
          stream.bytes.push_back(7);
          stream.bytes.push_back(static_cast<std::uint8_t>(std::clamp<int>(event.operand, 0, 127)));
          ++report.volumeEvents;
          break;
        case kOpPan:
          putDelta(tick, stream, "pan", channel, report);
          stream.bytes.push_back(static_cast<std::uint8_t>(0xB0 | status));
          stream.bytes.push_back(10);
          stream.bytes.push_back(static_cast<std::uint8_t>(std::clamp<int>(event.operand, 0, 127)));
          ++report.panEvents;
          break;
        case kOpReverbDepth:
          putDelta(tick, stream, "reverb depth", channel, report);
          stream.bytes.push_back(static_cast<std::uint8_t>(0xB0 | status));
          stream.bytes.push_back(91);
          stream.bytes.push_back(static_cast<std::uint8_t>(std::clamp<int>(event.operand, 0, 127)));
          ++report.reverbEvents;
          break;
        case kOpReverbOn:
          ++report.derivedEvents;  // the send is the depth event's own value
          break;
        case kOpProgramChange:
          putDelta(tick, stream, "program change", channel, report);
          stream.bytes.push_back(static_cast<std::uint8_t>(0xC0 | status));
          stream.bytes.push_back(static_cast<std::uint8_t>(std::clamp<int>(event.operand, 0, 127)));
          ++report.programChanges;
          break;
        case kOpTempo: {
          // The model's period is `round(60000000 / micros * 214.998204)` in two little-endian bytes.
          const int period = static_cast<int>(event.operand & 0xFFFF);
          if (period <= 0) {
            ++report.droppedEvents;
            report.diagnostics.push_back("channel " + std::to_string(channel) +
                                         ": a Tempo event states period 0; no meta written");
            break;
          }
          const double micros = 60000000.0 * 214.998204 / static_cast<double>(period);
          const int value = static_cast<int>(std::llround(std::clamp(micros, 1.0, 16777215.0)));
          putDelta(tick, stream, "tempo", channel, report);
          stream.bytes.push_back(0xFF);
          stream.bytes.push_back(kMetaTempo);
          putByte(static_cast<std::uint8_t>((value >> 16) & 0xFF), stream.bytes);
          putByte(static_cast<std::uint8_t>((value >> 8) & 0xFF), stream.bytes);
          putByte(static_cast<std::uint8_t>(value & 0xFF), stream.bytes);
          ++report.tempoEvents;
          break;
        }
        case kOpTranspose:
        case kOpTuning: {
          // The model carries the bend as a CARRY (whole semitones in 0xC0, a 1/128-semitone residual in 0xD8);
          // the dialect's 0xEn is a 14-bit wheel position around 8192 at the bank's own bend range.
          const int whole = event.opcode == kOpTranspose ? static_cast<int>(event.signedOperand) : 0;
          const int residual = event.opcode == kOpTuning ? static_cast<int>(event.signedOperand) : 0;
          const double cents = static_cast<double>(whole) * 100.0 + static_cast<double>(residual) * 100.0 / 128.0;
          const double range = static_cast<double>(std::max(1, options.bendRangeCents));
          const int raw = static_cast<int>(std::llround(8192.0 + cents / range * 8192.0));
          const int clamped = std::clamp(raw, 0, 16383);
          putDelta(tick, stream, "bend", channel, report);
          stream.bytes.push_back(static_cast<std::uint8_t>(0xE0 | status));
          stream.bytes.push_back(static_cast<std::uint8_t>(clamped & 0x7F));
          stream.bytes.push_back(static_cast<std::uint8_t>((clamped >> 7) & 0x7F));
          ++report.bends;
          break;
        }
        default:
          ++report.droppedEvents;
          report.diagnostics.push_back("channel " + std::to_string(channel) + ": opcode 0x" +
                                       std::to_string(static_cast<int>(event.opcode)) + " (" + event.mnemonic +
                                       ") has no compact-dialect byte; dropped");
          break;
      }
    }
    // A loop whose end the events never reached (a channel that stops before `H`) is closed at `H`.
    if (hasLoop && loopOpened && !loopClosed) {
      putLoopEnd(stream, loopEnd, channel, report);
      loopClosed = true;
    }
    // A channel whose only event was the model's End still gets a valid track (a silent song is a song).
    putVarLen(0, stream.bytes);
    stream.bytes.push_back(0xFF);
    stream.bytes.push_back(kMetaEndOfTrack);
  }

  // ---- 4. the header and the payloads ----------------------------------------------------------------
  std::vector<std::uint8_t> out(static_cast<std::size_t>(kCompactHeaderBytes), 0u);
  std::uint32_t cursor = static_cast<std::uint32_t>(kCompactHeaderBytes);
  for (int channel = 0; channel < kCompactTracks; ++channel) {
    ChannelStream& stream = streams[static_cast<std::size_t>(channel)];
    if (stream.bytes.empty()) continue;
    const std::uint32_t offset = cursor;
    out[0 + channel * 4] = static_cast<std::uint8_t>((offset >> 24) & 0xFF);
    out[1 + channel * 4] = static_cast<std::uint8_t>((offset >> 16) & 0xFF);
    out[2 + channel * 4] = static_cast<std::uint8_t>((offset >> 8) & 0xFF);
    out[3 + channel * 4] = static_cast<std::uint8_t>(offset & 0xFF);
    out.insert(out.end(), stream.bytes.begin(), stream.bytes.end());
    cursor += static_cast<std::uint32_t>(stream.bytes.size());
  }
  if (cursor == static_cast<std::uint32_t>(kCompactHeaderBytes)) {
    finish();
    return fail<std::vector<std::uint8_t>>(Code::NoSequence,
                                           "every track was empty: the document has nothing to write");
  }
  const std::uint32_t division = static_cast<std::uint32_t>(options.compactDivision);
  out[64] = static_cast<std::uint8_t>((division >> 24) & 0xFF);
  out[65] = static_cast<std::uint8_t>((division >> 16) & 0xFF);
  out[66] = static_cast<std::uint8_t>((division >> 8) & 0xFF);
  out[67] = static_cast<std::uint8_t>(division & 0xFF);
  if (report.notes == 0) {
    report.diagnostics.push_back("the document carries no note: the stream is written with its controls only");
  }
  finish();
  return Result<std::vector<std::uint8_t>>{std::move(out), Error{}};
}

}  // namespace akseq::codec::n64
