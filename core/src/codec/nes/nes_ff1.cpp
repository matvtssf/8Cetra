// Akao Sequencer — Final Fantasy (NES, 1987) music decoder. See nes_ff1.h for the format and
// the walk semantics; this file is the walker and the verbatim driver tables.
//
// Every table below is a verbatim copy of the driver's own LUT in Entroper/FF1Disassembly
// `bank_0D.asm` (docs/36 quotes the same bytes), with the disassembly's line numbers in the
// comments so a future re-check is a one-look diff:
//   * lut_NoteFreqs   $B2F9  lines 2034-2038
//   * lut_NoteLengths $B359  lines 2049-2054
//   * lut_EnvSpeeds   $B3B9  line 2069
//   * lut_EnvPatterns $B3C9  lines 2086-2132

#include "akseq/codec/nes/nes_ff1.h"

#include <unordered_set>

namespace akseq::codec::nes {

namespace {

constexpr std::uint16_t kFf1NoteFreqs[kFf1FreqCount] = {
    //       C     C#    D     D#    E     F     F#    G     G#    A     A#    B
    0x0357, 0x0327, 0x02FA, 0x02CF, 0x02A7, 0x0281, 0x025D, 0x023B, 0x021B, 0x01FC, 0x01E0, 0x01C5,
    0x01AB, 0x0193, 0x017D, 0x0167, 0x0153, 0x0140, 0x012E, 0x011D, 0x010D, 0x00FE, 0x00F0, 0x00E2,
    0x00D6, 0x00CA, 0x00BE, 0x00B4, 0x00AA, 0x00A0, 0x0097, 0x008F, 0x0087, 0x007F, 0x0078, 0x0071,
    0x006B, 0x0065, 0x005F, 0x005A, 0x0055, 0x0050, 0x004C, 0x0047, 0x0043, 0x0040, 0x003C, 0x0039,
};

constexpr std::uint8_t kFf1TempoLengths[kFf1TempoTableCount * kFf1LengthCodeCount] = {
    // tempo $F9
    0xC0, 0x60, 0x30, 0x18, 0x0C, 0x90, 0x48, 0x24, 0xC0, 0x60, 0x30, 0x18, 0x0C, 0x90, 0x48, 0x24,
    // tempo $FA
    0x78, 0x3C, 0x1E, 0x0F, 0x07, 0x5A, 0x28, 0x14, 0x78, 0x3C, 0x1E, 0x0F, 0x07, 0x5A, 0x28, 0x14,
    // tempo $FB
    0x90, 0x60, 0x48, 0x30, 0x24, 0x18, 0x12, 0x0C, 0x09, 0x06, 0x03, 0x03, 0x04, 0x10, 0x08, 0x08,
    // tempo $FC
    0x78, 0x50, 0x3C, 0x28, 0x1E, 0x14, 0x0F, 0x0A, 0x07, 0x05, 0x03, 0x02, 0x0E, 0x0D, 0x07, 0x06,
    // tempo $FD
    0x6C, 0x48, 0x36, 0x24, 0x1B, 0x12, 0x0E, 0x09, 0x07, 0x04, 0x03, 0x03, 0x0E, 0x60, 0x40, 0x30,
    // tempo $FE
    0x60, 0x40, 0x30, 0x20, 0x18, 0x10, 0x0C, 0x08, 0x06, 0x04, 0x02, 0x02, 0x0B, 0x0A, 0x06, 0x05,
};

constexpr std::uint8_t kFf1EnvSpeeds[kFf1EnvSpeedCount] = {
    0x80, 0x60, 0x40, 0x30, 0x20, 0x18, 0x10, 0x0C,
    0x08, 0x06, 0x04, 0x03, 0x02, 0x01, 0x00, 0x00,
};

constexpr std::uint8_t kFf1EnvPatterns[kFf1EnvPatternCount * kFf1EnvPatternSize] = {
    // $E0 gradual decay from F
    0x0F, 0x0F, 0x0E, 0x0E, 0x0D, 0x0D, 0x0C, 0x0C, 0x0B, 0x0B, 0x0A, 0x0A, 0x09, 0x09, 0x08, 0x08,
    0x07, 0x07, 0x06, 0x06, 0x05, 0x05, 0x04, 0x04, 0x03, 0x03, 0x02, 0x02, 0x01, 0x01, 0x00, 0x00,
    // $E1 gradual decay from C
    0x0C, 0x0C, 0x0C, 0x0B, 0x0B, 0x0B, 0x0A, 0x0A, 0x0A, 0x09, 0x09, 0x09, 0x08, 0x08, 0x08, 0x07,
    0x07, 0x06, 0x06, 0x06, 0x05, 0x05, 0x04, 0x04, 0x03, 0x03, 0x02, 0x02, 0x01, 0x01, 0x00, 0x00,
    // $E2 gradual decay from 8
    0x08, 0x08, 0x08, 0x08, 0x07, 0x07, 0x07, 0x07, 0x06, 0x06, 0x06, 0x06, 0x05, 0x05, 0x05, 0x05,
    0x04, 0x04, 0x04, 0x04, 0x03, 0x03, 0x03, 0x03, 0x02, 0x02, 0x02, 0x02, 0x01, 0x01, 0x00, 0x00,
    // $E3 gradual decay from 4
    0x04, 0x04, 0x04, 0x04, 0x04, 0x04, 0x04, 0x04, 0x03, 0x03, 0x03, 0x03, 0x03, 0x03, 0x03, 0x03,
    0x03, 0x03, 0x03, 0x03, 0x03, 0x03, 0x03, 0x02, 0x02, 0x02, 0x02, 0x02, 0x02, 0x00, 0x00, 0x00,
    // $E4 fade from F->8->F
    0x0F, 0x0F, 0x0E, 0x0E, 0x0D, 0x0D, 0x0C, 0x0C, 0x0B, 0x0B, 0x0A, 0x0A, 0x09, 0x09, 0x08, 0x08,
    0x08, 0x08, 0x09, 0x09, 0x0A, 0x0A, 0x0B, 0x0B, 0x0C, 0x0C, 0x0D, 0x0D, 0x0E, 0x0E, 0x0F, 0x0F,
    // $E5 fade from C->4->B
    0x0C, 0x0C, 0x0B, 0x0B, 0x0A, 0x0A, 0x09, 0x09, 0x08, 0x08, 0x07, 0x07, 0x06, 0x06, 0x05, 0x05,
    0x04, 0x04, 0x05, 0x05, 0x06, 0x06, 0x07, 0x07, 0x08, 0x08, 0x09, 0x09, 0x0A, 0x0A, 0x0B, 0x0B,
    // $E6 fade from 8->1->8
    0x08, 0x08, 0x07, 0x07, 0x06, 0x06, 0x05, 0x05, 0x04, 0x04, 0x03, 0x03, 0x02, 0x02, 0x01, 0x01,
    0x01, 0x01, 0x02, 0x02, 0x03, 0x03, 0x04, 0x04, 0x05, 0x05, 0x06, 0x06, 0x07, 0x07, 0x08, 0x08,
    // $E7 hold, then decay from F
    0x0F, 0x0F, 0x0F, 0x0F, 0x0F, 0x0F, 0x0F, 0x0F, 0x0E, 0x0E, 0x0C, 0x0C, 0x0B, 0x0B, 0x0A, 0x0A,
    0x09, 0x09, 0x08, 0x08, 0x07, 0x07, 0x06, 0x06, 0x05, 0x05, 0x04, 0x04, 0x04, 0x03, 0x03, 0x03,
    // $E8 hold, then decay from C
    0x0C, 0x0C, 0x0C, 0x0C, 0x0C, 0x0C, 0x0C, 0x0C, 0x0B, 0x0B, 0x0A, 0x0A, 0x09, 0x09, 0x08, 0x08,
    0x06, 0x06, 0x05, 0x05, 0x04, 0x04, 0x04, 0x03, 0x03, 0x03, 0x02, 0x02, 0x02, 0x02, 0x02, 0x02,
    // $E9 hold, then decay from 4
    0x04, 0x04, 0x04, 0x04, 0x04, 0x04, 0x04, 0x04, 0x04, 0x03, 0x03, 0x03, 0x03, 0x03, 0x03, 0x03,
    0x03, 0x03, 0x02, 0x02, 0x02, 0x02, 0x02, 0x02, 0x02, 0x02, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01,
    // $EA fade from 8->F->8
    0x08, 0x08, 0x09, 0x09, 0x0A, 0x0A, 0x0B, 0x0B, 0x0C, 0x0C, 0x0D, 0x0D, 0x0E, 0x0E, 0x0F, 0x0F,
    0x0F, 0x0F, 0x0E, 0x0E, 0x0D, 0x0D, 0x0C, 0x0C, 0x0B, 0x0B, 0x0A, 0x0A, 0x09, 0x09, 0x08, 0x08,
    // $EB fade from 4->C->4
    0x04, 0x04, 0x05, 0x05, 0x06, 0x06, 0x07, 0x07, 0x08, 0x08, 0x09, 0x09, 0x0A, 0x0A, 0x0B, 0x0B,
    0x0C, 0x0B, 0x0A, 0x0A, 0x09, 0x09, 0x08, 0x08, 0x07, 0x07, 0x06, 0x06, 0x05, 0x05, 0x04, 0x04,
    // $EC decay from F with tremolo
    0x0F, 0x0E, 0x0D, 0x0C, 0x0B, 0x0A, 0x09, 0x08, 0x09, 0x0A, 0x0B, 0x0C, 0x0B, 0x0A, 0x09, 0x08,
    0x07, 0x06, 0x05, 0x04, 0x05, 0x06, 0x07, 0x08, 0x07, 0x06, 0x05, 0x04, 0x03, 0x02, 0x01, 0x00,
    // $ED decay from C with tremolo
    0x0C, 0x0C, 0x0B, 0x0B, 0x0A, 0x0A, 0x09, 0x08, 0x09, 0x0A, 0x0B, 0x0C, 0x0B, 0x0A, 0x09, 0x08,
    0x07, 0x06, 0x05, 0x04, 0x05, 0x06, 0x07, 0x08, 0x07, 0x06, 0x05, 0x04, 0x03, 0x02, 0x01, 0x00,
    // $EE fade C->4->B with tremolo
    0x0C, 0x0B, 0x0A, 0x09, 0x08, 0x07, 0x06, 0x05, 0x04, 0x05, 0x06, 0x07, 0x08, 0x07, 0x06, 0x05,
    0x04, 0x05, 0x06, 0x07, 0x08, 0x07, 0x06, 0x05, 0x04, 0x05, 0x06, 0x07, 0x08, 0x09, 0x0A, 0x0B,
    // $EF fade in then out with tremolo
    0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08, 0x09, 0x0A, 0x0B, 0x0C, 0x0B, 0x0A, 0x09, 0x08,
    0x07, 0x06, 0x05, 0x04, 0x05, 0x06, 0x07, 0x08, 0x09, 0x08, 0x07, 0x06, 0x05, 0x04, 0x03, 0x01,
};

[[nodiscard]] bool inWindow(std::span<const std::uint8_t> bank, std::uint16_t cpuAddr) noexcept {
  const std::uint32_t index = static_cast<std::uint32_t>(cpuAddr) - kFf1BankBase;
  return index < bank.size();
}

template <class T>
Result<T> fail(Code code, std::string detail, std::uint64_t offset = 0) {
  Result<T> r{};
  r.error = Error{code, std::move(detail), offset};
  return r;
}

}  // namespace

std::span<const std::uint16_t, kFf1FreqCount> ff1NoteFreqs() noexcept {
  return std::span<const std::uint16_t, kFf1FreqCount>{kFf1NoteFreqs, kFf1FreqCount};
}

std::span<const std::uint8_t, kFf1TempoTableCount * kFf1LengthCodeCount> ff1TempoLengths() noexcept {
  return std::span<const std::uint8_t, kFf1TempoTableCount * kFf1LengthCodeCount>{
      kFf1TempoLengths, kFf1TempoTableCount * kFf1LengthCodeCount};
}

std::span<const std::uint8_t, kFf1EnvSpeedCount> ff1EnvSpeeds() noexcept {
  return std::span<const std::uint8_t, kFf1EnvSpeedCount>{kFf1EnvSpeeds, kFf1EnvSpeedCount};
}

std::span<const std::uint8_t, kFf1EnvPatternCount * kFf1EnvPatternSize> ff1EnvPatterns() noexcept {
  return std::span<const std::uint8_t, kFf1EnvPatternCount * kFf1EnvPatternSize>{
      kFf1EnvPatterns, kFf1EnvPatternCount * kFf1EnvPatternSize};
}

std::uint8_t ff1EnvelopeVolumeAt(int pattern, int speed, int steps) noexcept {
  // The driver's traversal (`MusicPlay` $B155-$B1A8, docs/36 §4): a fraction accumulator adds the
  // 8.3 speed every frame; each time it reaches 8 the whole part advances the position; the
  // position clamps at $1F and the last entry is sustained. The pattern restarts at every note-on
  // — the caller passes steps since the note-on.
  if (pattern < 0 || pattern >= kFf1EnvPatternCount) return 0;
  if (speed < 0 || speed >= kFf1EnvSpeedCount) speed = kFf1EnvSpeedCount - 1;
  if (steps < 0) steps = 0;
  const std::uint8_t rate = kFf1EnvSpeeds[static_cast<std::size_t>(speed)];
  int position = 0;
  int fraction = 0;
  for (int frame = 0; frame < steps; ++frame) {
    fraction += rate;
    if (fraction >= 8) {
      position += fraction >> 3;
      fraction &= 7;
      if (position > kFf1EnvPatternSize - 1) position = kFf1EnvPatternSize - 1;
    }
  }
  return kFf1EnvPatterns[static_cast<std::size_t>(pattern) * kFf1EnvPatternSize +
                         static_cast<std::size_t>(position)];
}

Result<Ff1Track> decodeFf1Track(std::span<const std::uint8_t> bank, std::uint16_t startOffset,
                                Ff1Channel channel) {
  Ff1Track track;
  track.channel = channel;
  track.startOffset = startOffset;

  if (!inWindow(bank, startOffset)) {
    return fail<Ff1Track>(Code::TrackOutOfRange, "FF1 stream start outside the bank window",
                          startOffset);
  }

  // The per-channel walker state. Tempo/env/octave are channel state (docs/36 §2.2) and their
  // final values are recorded on the track.
  int tempoTable = 0;
  int envPattern = 0;
  int envSpeedIndex = 0;
  int octave = 0;
  int buggedNotes = 0;
  std::int32_t tick = 0;

  // Driver-exact loop emulation (docs/36 §2.2). The driver has ONE loop counter per channel
  // (`Music_LoopCode`'s ch_loopctr), so counted loops cannot nest. A counted `$Dn` (n>0) REPLAYS
  // its body: the counter arms to n on the first encounter, every later encounter decrements it
  // and jumps while it is non-zero — the body plays n+1 times, which is the format's own bound,
  // so the replay is finite and the decoded notes are exactly what the driver plays. An infinite
  // `$D0` has no bound, so the walk stops when control returns to a `$D0` it has already
  // processed — that repetition belongs to the loop edge and the consumer (docs/39 §6.2: the
  // decoder does not unroll infinite loops). Loop edges and their events are recorded ONCE, on
  // the first encounter, so a replayed body does not duplicate them.
  int loopCounter = 0;
  std::unordered_set<std::size_t> loopCommandsSeen;

  std::size_t offset = static_cast<std::size_t>(startOffset - kFf1BankBase);
  const auto pushEvent = [&](std::uint8_t opcode, std::uint16_t at, const char* mnemonic,
                             std::uint8_t operand = 0) {
    Ff1Event event;
    event.offset = at;
    event.tick = tick;
    event.opcode = opcode;
    event.mnemonic = mnemonic;
    // The command's own operand where it has one (only `$F8` does in this engine): the hub landing
    // (nes_hub.cpp) needs the source's own byte, not a re-derivation of it.
    event.operand = operand;
    track.events.push_back(event);
  };

  while (true) {
    if (offset >= bank.size()) {
      // A malformed stream can walk off the window's end; that is a named failure, not a read
      // past the buffer.
      return fail<Ff1Track>(Code::TrackOutOfRange, "FF1 walk left the bank window", offset);
    }
    if (track.events.size() + track.notes.size() >= kFf1MaxEventsPerTrack) {
      track.budgetExhausted = true;
      break;
    }
    const std::uint8_t opcode = bank[offset];
    const std::uint16_t at = static_cast<std::uint16_t>(offset + kFf1BankBase);

    if (opcode < 0xC0) {
      // Note (docs/36 §2.2): high nibble = pitch class, low nibble = length code into the
      // CURRENT tempo's table. The envelope restarts here (driver behaviour the converter applies).
      const std::uint8_t pitchClass = static_cast<std::uint8_t>(opcode >> 4);
      const std::uint8_t lengthCode = static_cast<std::uint8_t>(opcode & 0x0F);
      const int lengthFrames =
          kFf1TempoLengths[static_cast<std::size_t>(tempoTable) * kFf1LengthCodeCount + lengthCode];
      Ff1Note note;
      note.tick = tick;
      note.lengthFrames = lengthFrames;
      note.lengthCode = lengthCode;
      note.octave = static_cast<std::uint8_t>(octave);
      note.offset = at;
      if (octave > kFf1OctaveCount - 1) {
        // A bugged `$DC-$DF` is in force: the driver reads past its frequency table and sounds
        // garbage (docs/36 §2.2). The model refuses to invent the pitch.
        note.key = -1;
        ++buggedNotes;
      } else {
        note.key = kFf1BaseMidiKey + octave * 12 + pitchClass;
      }
      track.notes.push_back(note);
      pushEvent(opcode, at, "Note");
      tick += lengthFrames;
      ++offset;
      continue;
    }

    if (opcode < 0xD0) {
      // Rest (docs/36 §2.2): advances the timeline on every channel, silences only the triangle.
      // No envelope restart (Music_ApplyLength_Rest, docs/36 §4).
      const std::uint8_t lengthCode = static_cast<std::uint8_t>(opcode & 0x0F);
      const int lengthFrames =
          kFf1TempoLengths[static_cast<std::size_t>(tempoTable) * kFf1LengthCodeCount + lengthCode];
      pushEvent(opcode, at, "Rest");
      tick += lengthFrames;
      ++offset;
      continue;
    }

    if (opcode < 0xD8) {
      // Loop (docs/36 §2.2): `$D0` infinite, `$D1-$D7` counted; a 2-byte little-endian absolute
      // destination follows. The command sits at the body's END. Plays are NORMALISED on the
      // edge: counted `$Dn` plays its body n+1 times (`Music_LoopCode` sets the counter to n and
      // jumps, so one play has already happened before the counter starts). The edge and its
      // event are recorded ONCE, on the first encounter, so a replayed body does not duplicate
      // them.
      if (offset + 2 >= bank.size()) {
        return fail<Ff1Track>(Code::TrackOutOfRange, "FF1 loop destination past the bank window",
                              offset);
      }
      const std::uint16_t dest =
          static_cast<std::uint16_t>(static_cast<int>(bank[offset + 1]) |
                                     (static_cast<int>(bank[offset + 2]) << 8));
      if (!inWindow(bank, dest)) {
        return fail<Ff1Track>(Code::TrackOutOfRange, "FF1 loop destination outside the bank window",
                              dest);
      }
      const int count = opcode & 0x0F;
      const bool firstEncounter = loopCommandsSeen.insert(offset).second;
      if (firstEncounter) {
        Ff1LoopEdge edge;
        edge.atOffset = at;
        edge.bodyBegin = dest;
        edge.infinite = count == 0;
        edge.plays = count == 0 ? 0 : count + 1;
        track.loopEdges.push_back(edge);
        pushEvent(opcode, at, count == 0 ? "LoopInfinite" : "Loop");
      }
      if (count == 0) {
        // Infinite: the walk follows the jump the first time and stops when control comes back
        // to this same command — the repetition belongs to the edge and the consumer.
        if (!firstEncounter) {
          track.loopsForever = true;
          track.loopDest = dest;
          track.loopTick = tick;
          break;
        }
      } else if (loopCounter != 0) {
        // Counted, counter armed: driver-exact decrement (`Music_LoopCode`), jump while non-zero.
        --loopCounter;
        if (loopCounter == 0) {
          // The loop has played out: skip the command and continue after it.
          offset += 3;
          continue;
        }
      } else {
        // Counted, counter idle (first encounter, or a re-entry after expiry inside an outer
        // `$D0` replay): arm it to n, exactly what the driver's `ch_loopctr == 0` path does.
        loopCounter = count;
      }
      const std::size_t destIndex = static_cast<std::size_t>(dest - kFf1BankBase);
      offset = destIndex;
      continue;
    }

    if (opcode < 0xE0) {
      // Octave select (docs/36 §2.2). `$DC-$DF` mask `$07` but index past the four-octave table —
      // recorded, and notes under it decode with key -1.
      octave = opcode & 0x07;
      pushEvent(opcode, at, octave > kFf1OctaveCount - 1 ? "OctaveBugged" : "Octave");
      ++offset;
      continue;
    }

    if (opcode < 0xF0) {
      // Envelope pattern select (docs/36 §4): squares only; the triangle carries the state but
      // ignores it (it has no volume).
      envPattern = opcode & 0x0F;
      pushEvent(opcode, at, "EnvPattern");
      ++offset;
      continue;
    }

    if (opcode == 0xFF) {
      // End of song (docs/36 §2.2): `$80` into music_track; every channel silences next frame.
      // Only the Ending track's three streams use it.
      pushEvent(opcode, at, "End");
      track.reachedEnd = true;
      ++offset;
      break;
    }

    if (opcode == 0xF8) {
      // Envelope speed (docs/36 §4): one operand, low nibble indexes lut_EnvSpeeds.
      if (offset + 1 >= bank.size()) {
        return fail<Ff1Track>(Code::TrackOutOfRange, "FF1 envelope speed past the bank", offset);
      }
      envSpeedIndex = bank[offset + 1] & 0x0F;
      pushEvent(opcode, at, "EnvSpeed", bank[offset + 1]);
      offset += 2;
      continue;
    }

    if (opcode >= 0xF9) {
      // Tempo select (docs/36 §3): `$F9-$FE` -> tables 0..5, PER CHANNEL (`Music_SetTempo` writes
      // `ch_lentblptr,X`).
      tempoTable = (opcode - 0x09) & 0x0F;
      pushEvent(opcode, at, "Tempo");
      ++offset;
      continue;
    }

    // $F0-$F7: "does absolutly nothing" (the disassembly's own comment) — consumed, one byte.
    pushEvent(opcode, at, "NOP");
    ++offset;
  }

  track.tempoTable = tempoTable;
  track.envPattern = envPattern;
  track.envSpeedIndex = envSpeedIndex;
  track.octave = octave;
  track.buggedNotes = buggedNotes;
  track.endTick = tick;
  if (track.budgetExhausted) {
    track.diagnostics.push_back("event budget exhausted; the walk stopped mid-stream");
  }
  if (buggedNotes > 0) {
    track.diagnostics.push_back("notes played under a bugged $DC-$DF octave decoded with key -1");
  }
  return Result<Ff1Track>{std::move(track), Error{}};
}

Result<Ff1Song> decodeFf1Song(std::span<const std::uint8_t> bank,
                              const std::array<std::uint16_t, kFf1ChannelCount>& streamOffsets,
                              std::uint8_t trackNumber) {
  // Track ids are 1..24 (docs/36 §1: 24 pointer-table entries; `Music_NewSong` subtracts 1 to
  // index and masks the request byte with $3F).
  if (trackNumber == 0 || trackNumber > 24) {
    return fail<Ff1Song>(Code::UnsupportedValue, "FF1 track number outside 1..24", trackNumber);
  }

  Ff1Song song;
  song.trackNumber = trackNumber;
  song.streamOffsets = streamOffsets;

  const Ff1Channel channels[kFf1ChannelCount] = {Ff1Channel::Square1, Ff1Channel::Square2,
                                                 Ff1Channel::Triangle};
  for (int i = 0; i < kFf1ChannelCount; ++i) {
    Result<Ff1Track> track = decodeFf1Track(bank, streamOffsets[static_cast<std::size_t>(i)],
                                            channels[i]);
    if (!track.ok()) {
      return fail<Ff1Song>(track.error.code, track.error.detail, track.error.offset);
    }
    song.noteCount += track->notes.size();
    song.tracks.push_back(*std::move(track));
  }
  return Result<Ff1Song>{std::move(song), Error{}};
}

}  // namespace akseq::codec::nes
