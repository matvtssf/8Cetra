// Akao Sequencer — Final Fantasy II (NES, 1988) music decoder. See nes_ff2.h for the format and
// walk semantics; this file is the walker, the verbatim duration table, and the envelope decoders.
//
// Table source: the everything8215 disassembly `ff2j.asm` (`0D/9CFD`, docs/37 §2.2), quoted in
// Quantam's spec v1.0 — the ONE fixed duration table (whole = 96 ticks).

#include "akseq/codec/nes/nes_ff2.h"

#include <set>
#include <unordered_set>
#include <utility>

namespace akseq::codec::nes {

namespace {

constexpr std::uint16_t kFf2Durations[kFf2LengthCodeCount] = {
    0x60, 0x48, 0x30, 0x24, 0x20, 0x18, 0x12, 0x10,
    0x0C, 0x09, 0x08, 0x06, 0x04, 0x03, 0x02, 0x01,
};

// The NTSC frame rate; the accumulator ticks every `75/operand` frames (docs/37 §2.4).
constexpr double kNtscFrameHz = 60.0988;

[[nodiscard]] bool inWindow(std::span<const std::uint8_t> bank, std::uint16_t cpuAddr) noexcept {
  const std::uint32_t index = static_cast<std::uint32_t>(cpuAddr) - kFf2BankBase;
  return index < bank.size();
}

template <class T>
Result<T> fail(Code code, std::string detail, std::uint64_t offset = 0) {
  Result<T> r{};
  r.error = Error{code, std::move(detail), offset};
  return r;
}

}  // namespace

std::span<const std::uint16_t, kFf2LengthCodeCount> ff2Durations() noexcept {
  return std::span<const std::uint16_t, kFf2LengthCodeCount>{kFf2Durations, kFf2LengthCodeCount};
}

double ff2TickSeconds(int tempoOperand) noexcept {
  if (tempoOperand <= 0) tempoOperand = 1;
  return 75.0 / (kNtscFrameHz * static_cast<double>(tempoOperand));
}

double ff2TempoToBpm(int tempoOperand) noexcept {
  return 2.0 * static_cast<double>(tempoOperand);
}

Result<Ff2VolumeEnvelope> decodeFf2VolumeEnvelope(std::span<const std::uint8_t> bank,
                                                  std::uint16_t address) {
  Ff2VolumeEnvelope env;
  env.address = address;
  if (address == 0xFFFF) return Result<Ff2VolumeEnvelope>{std::move(env), Error{}};
  if (!inWindow(bank, address)) {
    return fail<Ff2VolumeEnvelope>(Code::TrackOutOfRange,
                                   "FF2 volume envelope address outside the bank window", address);
  }
  env.present = true;
  std::size_t offset = static_cast<std::size_t>(address - kFf2BankBase);
  for (int guard = 0; guard < 256; ++guard) {
    const std::uint8_t b = bank[offset];
    if (b == 0x00) return Result<Ff2VolumeEnvelope>{std::move(env), Error{}};
    if ((b & 0xF0) == 0x00) {
      // `0o`: loop back o bytes; the loop runs forever from there (docs/37 §3.1).
      env.loopOffset = static_cast<int>(offset - static_cast<std::size_t>(address - kFf2BankBase)) -
                       static_cast<int>(b & 0x0F);
      return Result<Ff2VolumeEnvelope>{std::move(env), Error{}};
    }
    Ff2VolumeEnvelope::Step step;
    step.value = b & 0x0F;
    step.waitFrames = b >> 4;
    env.steps.push_back(step);
    ++offset;
    if (offset >= bank.size()) break;
  }
  return fail<Ff2VolumeEnvelope>(Code::EventLimit, "FF2 volume envelope did not terminate",
                                 address);
}

Result<Ff2PitchEnvelope> decodeFf2PitchEnvelope(std::span<const std::uint8_t> bank,
                                                std::uint16_t address) {
  Ff2PitchEnvelope env;
  env.address = address;
  if (address == 0xFFFF) return Result<Ff2PitchEnvelope>{std::move(env), Error{}};
  if (!inWindow(bank, address)) {
    return fail<Ff2PitchEnvelope>(Code::TrackOutOfRange,
                                  "FF2 pitch envelope address outside the bank window", address);
  }
  env.present = true;
  const std::size_t start = static_cast<std::size_t>(address - kFf2BankBase);
  std::size_t offset = start;
  // TWO BYTES PER ENTRY (`LLLL nooo`), and the terminator is a whole byte:
  //   00       end of envelope
  //   0o (<= 0F) loop: subtract o from the envelope's byte offset, so the destination is `cur - o`
  //              in the same 0-based bytes this walk counts in.
  //   LLLL nooo: field = `first << 8 | second`, sign = the field's bit 11, magnitude = field >> 3
  //              (the spec's "n:o in sign-magnitude format" with the magnitude shifted right 3),
  //              wait = the first byte's high nibble.
  // The spec's first example, `F0 49 41 02` = "+0 for 15, -1 for 4, +1 for 4, loop", is what this
  // parses — and its `02` returns to the `49` pair, i.e. "loop back 2 entries" as the gloss says.
  // ITS SECOND EXAMPLE IS NOT: `49 42 4A 42 4A 42 4B 44 4C 02` is glossed as an alternating vibrato
  // of growing depth, but bit 11 of every pair is set, so the written format says five negative
  // offsets of growing size (-40, -72, -72, -104, -128) — a one-way accelerating slide. The
  // DEFINITION is what this follows, because it is what a conversion has to implement; the example's
  // prose is unreconciled and is recorded in tests/nes_ff2.cpp and nes_ff2.h rather than bent to.
  for (int guard = 0; guard < 256; ++guard) {
    if (offset >= bank.size()) break;
    const std::uint8_t lead = bank[offset];
    if (lead == 0x00) return Result<Ff2PitchEnvelope>{std::move(env), Error{}};
    if (lead <= 0x0F) {
      env.loopOffset = static_cast<int>(offset) - static_cast<int>(lead & 0x7F);
      if (env.loopOffset < static_cast<int>(start)) env.loopOffset = -1;  // outside the envelope
      return Result<Ff2PitchEnvelope>{std::move(env), Error{}};
    }
    if (offset + 1 >= bank.size()) break;
    const std::uint16_t field =
        static_cast<std::uint16_t>((static_cast<std::uint16_t>(lead) << 8) | bank[offset + 1]);
    const int magnitude = static_cast<int>((field & 0x07FFu) >> 3);
    Ff2PitchEnvelope::Step step;
    step.delta = (field & 0x0800u) != 0 ? static_cast<std::int16_t>(-magnitude)
                                        : static_cast<std::int16_t>(magnitude);
    step.waitFrames = static_cast<std::uint8_t>(lead >> 4);
    env.steps.push_back(step);
    offset += 2;
  }
  return fail<Ff2PitchEnvelope>(Code::EventLimit, "FF2 pitch envelope did not terminate",
                                address);
}

Result<Ff2Track> decodeFf2Track(std::span<const std::uint8_t> bank, std::uint16_t startOffset,
                                Ff2Channel channel) {
  Ff2Track track;
  track.channel = channel;
  track.present = true;
  track.startOffset = startOffset;
  if (!inWindow(bank, startOffset)) {
    return fail<Ff2Track>(Code::TrackOutOfRange, "FF2 stream start outside the bank window",
                          startOffset);
  }

  int tempoOperand = 75;
  int channelVolume = 15;
  int octave = 0;
  int loopCounter = 0;
  std::int32_t tick = 0;
  Ff2Instrument instrument;
  bool instrumentSeen = false;
  int notesBeforeInstrument = 0;

  // EXACT CYCLE DETECTION ON THE DRIVER'S OWN CONTROL STATE. FF2 keeps exactly one loop counter per
  // channel (docs/37 §2.3), so the driver's entire control state at an instruction boundary is
  // `(offset, loopCounter)`. A revisit of a pair the walk has already been in is a state the driver
  // can never leave — that is the song's infinite loop, and the walk stops there.
  //
  // This is the rule that gets BOTH structures right, and neither of the two earlier rules did:
  //
  //  * a counted `$FC` loop replays its body with a DIFFERENT counter on every pass (`2 -> 1 -> 0`),
  //    so its replays are new states and the walk follows the body exactly as often as the driver
  //    plays it (this is what keeps `$FD`'s odd-pass break exact);
  //  * the song's outer `$FE` closes onto a state already visited — most often the `$F8` itself
  //    (docs/37 §4: the Main Theme's `FE 09 A0` "jumps back onto the `F8` itself, which resets the
  //    counter") — and THAT is the cycle, so the walk stops at the first such goto instead of
  //    unrolling the song's outer loop twice.
  //
  // Measured on the real ROM: every channel of a song now ends on the SAME tick (song 18 = 2544,
  // song 19 = 4038 at 1 tick per frame), which is what a per-channel walker must produce for a song
  // whose channels loop together; the previous rule unrolled the outer loop and ended at 4848/7302.
  std::set<std::pair<std::size_t, int>> statesVisited;
  // Every `$FE` edge, so the one that closes the cycle can be marked infinite (the landing needs it).
  std::unordered_set<std::size_t> gotoSeen;
  // Loop-command offsets whose edge has already been recorded (the edges are recorded ONCE, even
  // though a counted loop's end is reached on every pass).
  std::unordered_set<std::size_t> loopMarkers;

  std::size_t offset = static_cast<std::size_t>(startOffset - kFf2BankBase);
  const auto pushEvent = [&](std::uint8_t opcode, std::uint16_t at, const char* mnemonic,
                             std::uint8_t operand = 0) {
    Ff2Event event;
    event.offset = at;
    event.tick = tick;
    event.opcode = opcode;
    event.mnemonic = mnemonic;
    event.operand = operand;
    track.events.push_back(event);
  };

  while (true) {
    if (offset >= bank.size()) {
      return fail<Ff2Track>(Code::TrackOutOfRange, "FF2 walk left the bank window", offset);
    }
    if (track.events.size() + track.notes.size() >= kFf2MaxEventsPerTrack) {
      track.budgetExhausted = true;
      break;
    }
    const std::uint8_t opcode = bank[offset];
    const std::uint16_t at = static_cast<std::uint16_t>(offset + kFf2BankBase);

    // THE CYCLE TEST, before the instruction executes: this (offset, counter) pair is the driver's
    // whole control state, and a pair it has already been in is a state it never leaves. The last
    // control transfer that brought us here is then the song's infinite loop.
    if (!statesVisited.insert({offset, loopCounter}).second) {
      track.loopsForever = true;
      track.loopDest = at;
      track.loopTick = tick;
      // Mark the `$FE` that closed the cycle, so the landing can emit the song's outer loop instead
      // of a branch it cannot encode.
      for (auto it = track.loopEdges.rbegin(); it != track.loopEdges.rend(); ++it) {
        if (it->kind == Ff2LoopEdge::Kind::Goto && it->destOffset == at) {
          it->infinite = true;
          break;
        }
      }
      break;
    }

    if (opcode < 0xC0) {
      // Note (docs/37 §2.2): high nibble = pitch class, low nibble = the fixed duration table.
      // Envelope positions reset here (and only here).
      const std::uint8_t pitchClass = static_cast<std::uint8_t>(opcode >> 4);
      const std::uint8_t lengthCode = static_cast<std::uint8_t>(opcode & 0x0F);
      if (!instrumentSeen) ++notesBeforeInstrument;
      Ff2Note note;
      note.tick = tick;
      note.key = kFf2BaseMidiKey + octave * 12 + pitchClass;
      note.lengthTicks = kFf2Durations[lengthCode];
      note.lengthCode = lengthCode;
      note.octave = static_cast<std::uint8_t>(octave);
      note.offset = at;
      track.notes.push_back(note);
      pushEvent(opcode, at, "Note");
      tick += note.lengthTicks;
      ++offset;
      continue;
    }

    if (opcode < 0xD0) {
      // Rest (docs/37 §2.2): properly silences the preceding note on every channel.
      pushEvent(opcode, at, "Rest");
      tick += kFf2Durations[opcode & 0x0F];
      ++offset;
      continue;
    }

    if (opcode < 0xE0) {
      // Tie / tied length (docs/37 §2.2): only the tick counter moves; the sounding note is
      // untouched and EXTENDED. Unlike FF3, the tie need not follow its note, so the extension
      // applies to the most recent note when there is one.
      const int ticks = kFf2Durations[opcode & 0x0F];
      if (!track.notes.empty()) track.notes.back().lengthTicks += ticks;
      pushEvent(opcode, at, "Tie");
      tick += ticks;
      ++offset;
      continue;
    }

    if (opcode == 0xE0) {
      // Global tempo (docs/37 §2.3): BPM = 2 * operand; the accumulator is song-global, recorded
      // here as the value in force for this track's pass.
      if (offset + 1 >= bank.size()) {
        return fail<Ff2Track>(Code::TrackOutOfRange, "FF2 tempo operand past the bank", offset);
      }
      tempoOperand = bank[offset + 1];
      pushEvent(opcode, at, "Tempo", bank[offset + 1]);
      offset += 2;
      continue;
    }

    if (opcode < 0xF0) {
      // Channel volume $E1-$EF = 1-15, squares only (docs/37 §2.3: "$e1 = 1, $ef = 15"). On the
      // triangle this byte range is the tempo-corruption trap (docs/37 §3.2): decoded faithfully,
      // flagged loudly.
      channelVolume = opcode - 0xE0;
      pushEvent(opcode, at, "Volume");
      if (channel == Ff2Channel::Triangle) {
        track.diagnostics.push_back(
            "a volume command on the triangle would corrupt the global tempo accumulator");
      }
      ++offset;
      continue;
    }

    if (opcode < 0xF6) {
      // Octave $F0-$F5 (docs/37 §2.3): MUST be set before the first note; six octaves.
      octave = opcode - 0xF0;
      pushEvent(opcode, at, "Octave");
      ++offset;
      continue;
    }

    if (opcode == 0xF6) {
      // Timbre + envelopes (docs/37 §2.3): ctrl byte, volume envelope address, pitch envelope
      // address (little-endian words, $FFFF = none). Six bytes total.
      if (offset + 5 >= bank.size()) {
        return fail<Ff2Track>(Code::TrackOutOfRange, "FF2 $F6 operands past the bank", offset);
      }
      instrument.ctrl = bank[offset + 1];
      instrument.volumeEnvelope =
          static_cast<std::uint16_t>(bank[offset + 2] | (bank[offset + 3] << 8));
      instrument.pitchEnvelope =
          static_cast<std::uint16_t>(bank[offset + 4] | (bank[offset + 5] << 8));
      // DECODE THE VOLUME ENVELOPE HERE, where the bank is still in hand — the landing works from the
      // decoded model and has no bank span. A malformed address is not fatal: the envelope records
      // itself as present=false and the static `$E1-$EF` level stands alone.
      instrument.volume = Ff2VolumeEnvelope{};
      if (instrument.volumeEnvelope != 0xFFFF) {
        const Result<Ff2VolumeEnvelope> decoded =
            decodeFf2VolumeEnvelope(bank, instrument.volumeEnvelope);
        if (decoded.ok()) {
          instrument.volume = *decoded;
        } else {
          track.diagnostics.push_back("an FF2 volume envelope at $" +
                                      std::to_string(instrument.volumeEnvelope) +
                                      " did not decode: " + decoded.error.detail);
        }
      }
      // AND THE PITCH ENVELOPE, which this branch used to leave undecoded: `decodeFf2PitchEnvelope`
      // existed and had a unit test, but nothing ever called it, so every FF2 vibrato stopped at the
      // bare `$FFFF`/address in `instrument.pitchEnvelope` and there was no way for the hub to emit
      // one. Decoded here, where the bank span is still in hand, exactly like the volume envelope.
      instrument.pitch = Ff2PitchEnvelope{};
      if (instrument.pitchEnvelope != 0xFFFF) {
        const Result<Ff2PitchEnvelope> decoded =
            decodeFf2PitchEnvelope(bank, instrument.pitchEnvelope);
        if (decoded.ok()) {
          instrument.pitch = *decoded;
        } else {
          track.diagnostics.push_back("an FF2 pitch envelope at $" +
                                      std::to_string(instrument.pitchEnvelope) +
                                      " did not decode: " + decoded.error.detail);
        }
      }
      instrumentSeen = true;
      pushEvent(opcode, at, "Timbre");
      // The payload travels with the event so the hub landing can transcribe the change where it
      // happened instead of only as the track's final state.
      track.events.back().instrument = instrument;
      if (channel == Ff2Channel::Triangle && instrument.volumeEnvelope != 0xFFFF) {
        // docs/37 §3.2's RAM alias: the triangle's volume-envelope slot IS square 1's
        // pitch-envelope slot; a non-$FFFF value here is the alias in action.
        track.diagnostics.push_back("triangle carries a volume envelope address (the $B6/$BA RAM "
                                    "alias will clobber square 1's pitch envelope)");
      }
      offset += 6;
      continue;
    }

    if (opcode < 0xFC) {
      // Loop begin (docs/37 §2.3): `$F7 nn` arms nn; `$F8-$FB` arm 2-5. One counter per channel.
      const int count = opcode == 0xF7 ? (offset + 1 < bank.size()
                                              ? static_cast<int>(bank[offset + 1])
                                              : 0)
                                       : (opcode - 0xF6);
      if (opcode == 0xF7 && offset + 1 >= bank.size()) {
        return fail<Ff2Track>(Code::TrackOutOfRange, "FF2 $F7 operand past the bank", offset);
      }
      loopCounter = count;
      Ff2LoopEdge edge;
      edge.kind = Ff2LoopEdge::Kind::Begin;
      edge.atOffset = at;
      edge.count = count;
      track.loopEdges.push_back(edge);
      pushEvent(opcode, at, "LoopBegin", static_cast<std::uint8_t>(count & 0xFF));
      // Nothing to record for the cycle set: arming a counter is not a control STATE. A `$FE` that
      // lands on this `$F8` is caught by the (offset, counter) test at the top of the walk, which is
      // what stops the song's outer loop there.
      offset += opcode == 0xF7 ? 2 : 1;
      continue;
    }

    if (opcode == 0xFC || opcode == 0xFD) {
      // Loop end / odd break (docs/37 §2.3). `FC`: decrement; jump while non-zero — and the
      // driver decrements a ZERO counter to $FF, which is how the loop-as-subroutine idiom gets
      // its 255 plays, so the emulation wraps exactly the same way. `FD`: if the counter is ODD,
      // END the loop (counter cleared) and jump. Both are COUNTER-driven: a counted loop's body
      // replays under the counter, so a revisited FC/FD is normal and must not stop the walk
      // (the budget caps a pathological cycle).
      if (offset + 2 >= bank.size()) {
        return fail<Ff2Track>(Code::TrackOutOfRange, "FF2 loop end past the bank window", offset);
      }
      const std::uint16_t dest = static_cast<std::uint16_t>(
          static_cast<int>(bank[offset + 1]) | (static_cast<int>(bank[offset + 2]) << 8));
      if (!inWindow(bank, dest)) {
        return fail<Ff2Track>(Code::TrackOutOfRange, "FF2 loop end outside the bank window", dest);
      }
      const bool firstEncounter = loopMarkers.insert(offset).second;
      if (firstEncounter) {
        Ff2LoopEdge edge;
        edge.kind = opcode == 0xFC ? Ff2LoopEdge::Kind::End : Ff2LoopEdge::Kind::OddBreak;
        edge.atOffset = at;
        edge.destOffset = dest;
        track.loopEdges.push_back(edge);
        pushEvent(opcode, at, opcode == 0xFC ? "LoopEnd" : "OddBreak");
      }
      bool jump = false;
      if (opcode == 0xFC) {
        loopCounter = (loopCounter - 1) & 0xFF;
        jump = loopCounter != 0;
      } else {
        jump = (loopCounter & 0x01) != 0;
        if (jump) loopCounter = 0;  // `FD` ENDS the loop when it takes the branch
      }
      if (jump) {
        offset = static_cast<std::size_t>(dest - kFf2BankBase);
      } else {
        offset += 3;
      }
      continue;
    }

    if (opcode == 0xFE) {
      // Goto (docs/37 §2.3). The walk follows it unconditionally; whether it CLOSES the song's cycle
      // is decided by the (offset, counter) test at the top of the loop when the destination is
      // reached, which is also where the edge is marked infinite.
      if (offset + 2 >= bank.size()) {
        return fail<Ff2Track>(Code::TrackOutOfRange, "FF2 goto past the bank window", offset);
      }
      const std::uint16_t dest = static_cast<std::uint16_t>(
          static_cast<int>(bank[offset + 1]) | (static_cast<int>(bank[offset + 2]) << 8));
      if (!inWindow(bank, dest)) {
        return fail<Ff2Track>(Code::TrackOutOfRange, "FF2 goto outside the bank window", dest);
      }
      // The edge is recorded ONCE per command offset: a goto that is re-reached before the cycle
      // closes (it cannot be, with exact state detection, but a malformed stream could) must not
      // multiply the landing's edge table.
      if (gotoSeen.insert(offset).second) {
        Ff2LoopEdge edge;
        edge.kind = Ff2LoopEdge::Kind::Goto;
        edge.atOffset = at;
        edge.destOffset = dest;
        track.loopEdges.push_back(edge);
      }
      pushEvent(opcode, at, "Goto");
      offset = static_cast<std::size_t>(dest - kFf2BankBase);
      continue;
    }

    // $FF: end of track — the FIRST channel to reach it stops the whole track and resumes the
    // previously playing one (docs/37 §1, §2.3).
    pushEvent(opcode, at, "End");
    track.reachedEnd = true;
    ++offset;
    break;
  }

  track.tempoOperand = tempoOperand;
  track.channelVolume = channelVolume;
  track.octave = octave;
  track.instrument = instrument;
  track.notesBeforeInstrument = notesBeforeInstrument;
  track.endTick = tick;
  if (track.budgetExhausted) {
    track.diagnostics.push_back("event budget exhausted; the walk stopped mid-stream");
  }
  if (notesBeforeInstrument > 0) {
    track.diagnostics.push_back("notes played before any $F6 timbre command (the driver's default "
                                "instrument)");
  }
  return Result<Ff2Track>{std::move(track), Error{}};
}

Result<Ff2Song> decodeFf2Song(std::span<const std::uint8_t> bank, std::uint8_t trackNumber) {
  if (trackNumber >= kFf2TrackCount) {
    return fail<Ff2Song>(Code::UnsupportedValue, "FF2 track number outside 0..30", trackNumber);
  }
  // The pointer table at $9E0D (docs/37 §1.1): 31 words, each a track-header address.
  const std::size_t tableIndex = static_cast<std::size_t>(kFf2TrackTableCpu - kFf2BankBase) +
                                 static_cast<std::size_t>(trackNumber) * 2;
  if (tableIndex + 1 >= bank.size()) {
    return fail<Ff2Song>(Code::TrackOutOfRange, "FF2 track table past the bank window",
                         kFf2TrackTableCpu);
  }
  const std::uint16_t header =
      static_cast<std::uint16_t>(bank[tableIndex] | (bank[tableIndex + 1] << 8));
  if (!inWindow(bank, header)) {
    return fail<Ff2Song>(Code::TrackOutOfRange, "FF2 track header outside the bank window", header);
  }

  Ff2Song song;
  song.trackNumber = trackNumber;
  song.headerOffsets = {header, header, header};

  const std::size_t headerIndex = static_cast<std::size_t>(header - kFf2BankBase);
  if (headerIndex + 5 >= bank.size()) {
    return fail<Ff2Song>(Code::TrackOutOfRange, "FF2 track header past the bank window", header);
  }
  const Ff2Channel channels[kFf2ChannelCount] = {Ff2Channel::Square1, Ff2Channel::Square2,
                                                 Ff2Channel::Triangle};
  for (int i = 0; i < kFf2ChannelCount; ++i) {
    const std::uint16_t stream = static_cast<std::uint16_t>(
        bank[headerIndex + i * 2] | (bank[headerIndex + i * 2 + 1] << 8));
    song.headerOffsets[static_cast<std::size_t>(i)] = stream;
    Ff2Track track;
    track.channel = channels[i];
    if (stream == 0xFFFF) {
      // Absent channel (track 0, Silence, is all three) — a named state, not an error.
      track.present = false;
      song.tracks.push_back(std::move(track));
      continue;
    }
    Result<Ff2Track> decoded = decodeFf2Track(bank, stream, channels[i]);
    if (!decoded.ok()) {
      return fail<Ff2Song>(decoded.error.code, decoded.error.detail, decoded.error.offset);
    }
    song.noteCount += decoded->notes.size();
    song.tracks.push_back(*std::move(decoded));
  }
  return Result<Ff2Song>{std::move(song), Error{}};
}

}  // namespace akseq::codec::nes
