// Akao Sequencer — Final Fantasy III (NES, 1990) music decoder. See nes_ff3.h for the format
// and walk semantics; this file is the walker and the verbatim driver tables.
//
// Table sources (Entroper... everything8215 `ff3j.asm`, docs/38 quotes the same bytes):
//   * durations          36:8805  (16 ticks; identical values to FF2's table)
//   * noise keys         36:87BD  (48 entries; docs/38 §2.6)
//   * note frequencies   36:872D  (72 words; octave 0 C = $06AB = C2)

#include "akseq/codec/nes/nes_ff3.h"

#include <array>
#include <cmath>
#include <limits>
#include <set>
#include <unordered_set>

#include "akseq/chip/spu_adsr.h"

namespace akseq::codec::nes {

namespace {

constexpr std::uint16_t kFf3NoteFreqs[72] = {
    0x06AB, 0x064D, 0x05F3, 0x059D, 0x054C, 0x0501, 0x04B8, 0x0474,
    0x0434, 0x03F7, 0x03BE, 0x0388, 0x0355, 0x0326, 0x02F9, 0x02CE,
    0x02A6, 0x0280, 0x025C, 0x023A, 0x0219, 0x01FB, 0x01DE, 0x01C4,
    0x01AA, 0x0193, 0x017C, 0x0167, 0x0152, 0x013F, 0x012D, 0x011C,
    0x010C, 0x00FD, 0x00EF, 0x00E1, 0x00D5, 0x00C9, 0x00BE, 0x00B3,
    0x00A9, 0x009F, 0x0096, 0x008E, 0x0086, 0x007E, 0x0077, 0x0070,
    0x006A, 0x0064, 0x005E, 0x0059, 0x0054, 0x004F, 0x004B, 0x0046,
    0x0042, 0x003E, 0x003B, 0x0038, 0x0034, 0x0031, 0x002F, 0x002C,
    0x0029, 0x0027, 0x0025, 0x0023, 0x0021, 0x001F, 0x001D, 0x001B,
};

constexpr std::uint16_t kFf3Durations[kFf3LengthCodeCount] = {
    0x60, 0x48, 0x30, 0x24, 0x20, 0x18, 0x12, 0x10,
    0x0C, 0x09, 0x08, 0x06, 0x04, 0x03, 0x02, 0x01,
};

constexpr std::uint8_t kFf3NoiseKeys[72] = {
    // octave 0 (white)                octave 1 (white, wraps immediately)
    0x00, 0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08, 0x09, 0x0A, 0x0B,
    0x0C, 0x0E, 0x0F, 0x0F, 0x0F, 0x0F, 0x0F, 0x0F, 0x0F, 0x0F, 0x0F, 0x0F,
    // octaves 2-3 (periodic, bit 7 set)
    0x80, 0x81, 0x82, 0x83, 0x84, 0x85, 0x86, 0x87, 0x88, 0x89, 0x8A, 0x8B,
    0x8C, 0x8E, 0x8F, 0x8F, 0x8F, 0x8F, 0x8F, 0x8F, 0x8F, 0x8F, 0x8F, 0x8F,
    // octave 4: closed hi-hat         octave 5: snare drum
    0x04, 0x04, 0x04, 0x04, 0x04, 0x04, 0x04, 0x04, 0x04, 0x04, 0x04, 0x04,
    0x0B, 0x0B, 0x0B, 0x0B, 0x0B, 0x0B, 0x0B, 0x0B, 0x0B, 0x0B, 0x0B, 0x0B,
};

[[nodiscard]] bool inWindow(std::span<const std::uint8_t> bank, std::uint16_t cpuAddr) noexcept {
  const std::uint32_t index = static_cast<std::uint32_t>(cpuAddr) - kFf3BankBase;
  return index < bank.size();
}

template <class T>
Result<T> fail(Code code, std::string detail, std::uint64_t offset = 0) {
  Result<T> r{};
  r.error = Error{code, std::move(detail), offset};
  return r;
}

}  // namespace

std::span<const std::uint16_t, 72> ff3NoteFreqs() noexcept {
  return std::span<const std::uint16_t, 72>{kFf3NoteFreqs, 72};
}

std::span<const std::uint16_t, kFf3LengthCodeCount> ff3Durations() noexcept {
  return std::span<const std::uint16_t, kFf3LengthCodeCount>{kFf3Durations, kFf3LengthCodeCount};
}

std::span<const std::uint8_t, 72> ff3NoiseKeys() noexcept {
  return std::span<const std::uint8_t, 72>{kFf3NoiseKeys, 72};
}

Result<Ff3Track> decodeFf3Track(std::span<const std::uint8_t> bank, std::uint16_t startOffset,
                                Ff3Channel channel) {
  Ff3Track track;
  track.channel = channel;
  track.present = true;
  track.startOffset = startOffset;
  if (!inWindow(bank, startOffset)) {
    return fail<Ff3Track>(Code::TrackOutOfRange, "FF3 stream start outside the bank window",
                          startOffset);
  }

  int tempo = 150;
  bool tempoSeen = false;
  int channelVolume = 15;
  int octave = 0;
  int dutyPercent = 125;
  int volumeEnvIndex = -1;
  int pitchEnvIndex = -1;
  std::int32_t tick = 0;

  // TWO loop levels (docs/38 §5): `$FB` arms a level (counter = n), `$FC` decrements the INNER
  // level and jumps while non-zero, `$FD` is the volta — when the inner counter's bit0 is set it
  // ends the inner level and jumps. Counted loops replay under their counters (bounded);
  // revisits of a `$FB`/`$FE` are the song's infinite loop and stop the walk.
  std::vector<int> counters;  // innermost last; at most kFf3LoopLevels deep
  // The bank offset of the `$FB` that armed each level (parallel to `counters`), so a re-entered
  // armed loop can be distinguished from a legitimate counted replay.
  std::vector<std::size_t> armedFbs;
  std::unordered_set<std::size_t> loopCommandsSeen;

  // EXACT CYCLE DETECTION ON THE DRIVER'S WHOLE CONTROL STATE, the rule that fixed FF2 (docs/37 §8) and
  // that FF3 never received. FF3 has TWO loop levels (docs/38 §2.3), so its state at an instruction
  // boundary is the offset plus BOTH counters; a revisit of a state the walk has already been in is a
  // state the driver never leaves, and that — not a heuristic about `$FB`/`$FE` — is the song's infinite
  // loop. A counted `$FC`/`$FD` replay changes a counter, so it is a NEW state and the walk follows the
  // body exactly as often as the driver plays it, which is what keeps the volta's odd-pass break exact.
  // Without this, FF3's five tracks stopped at five different ticks and the kick and noise layers fell
  // silent early (measured: song 42 = 4620/3396/2388/828/396).
  std::set<std::array<int, 3>> statesVisited;
  const auto stateKey = [&](std::size_t at) {
    std::array<int, 3> key = {static_cast<int>(at), -1, -1};
    for (std::size_t i = 0; i < counters.size() && i < 2; ++i) key[i + 1] = counters[i];
    return key;
  };

  std::size_t offset = static_cast<std::size_t>(startOffset - kFf3BankBase);
  const auto pushEvent = [&](std::uint8_t opcode, std::uint16_t at, const char* mnemonic,
                             std::uint8_t operand1 = 0, std::uint8_t operand2 = 0,
                             std::uint8_t operandCount = 0) {
    Ff3Event event;
    event.offset = at;
    event.tick = tick;
    event.opcode = opcode;
    event.mnemonic = mnemonic;
    event.operands[0] = operand1;
    event.operands[1] = operand2;
    event.operandBytes = operandCount;
    track.events.push_back(event);
  };
  const auto recordNote = [&](std::uint8_t b, std::uint16_t at) {
    const std::uint8_t pitchClass = static_cast<std::uint8_t>(b >> 4);
    const std::uint8_t lengthCode = static_cast<std::uint8_t>(b & 0x0F);
    Ff3Note note;
    note.tick = tick;
    note.lengthTicks = kFf3Durations[lengthCode];
    note.lengthCode = lengthCode;
    note.octave = static_cast<std::uint8_t>(octave);
    note.offset = at;
    switch (channel) {
      case Ff3Channel::Noise:
        // The note byte's HIGH nibble + octave index the noise table (docs/38 §2.6's mapping is
        // octave*12 + key over the 48-entry table); the driver indexes with the full octave.
        note.key = kFf3NoiseKeys[static_cast<std::size_t>(octave) * 12 + pitchClass];
        break;
      case Ff3Channel::Kick:
        note.key = 0;  // the kick has no pitch (docs/38 §3)
        break;
      default:
        note.key = kFf3BaseMidiKey + octave * 12 + pitchClass;
        break;
    }
    track.notes.push_back(note);
    pushEvent(b, at, "Note");
  };

  while (true) {
    if (offset >= bank.size()) {
      return fail<Ff3Track>(Code::TrackOutOfRange, "FF3 walk left the bank window", offset);
    }
    // THE CYCLE TEST, before the instruction executes (see `statesVisited` above).
    if (!statesVisited.insert(stateKey(offset)).second) {
      track.loopsForever = true;
      track.loopDest = static_cast<std::uint16_t>(offset + kFf3BankBase);
      track.loopTick = tick;
      break;
    }
    if (track.events.size() + track.notes.size() >= kFf3MaxEventsPerTrack) {
      track.budgetExhausted = true;
      break;
    }
    const std::uint8_t opcode = bank[offset];
    const std::uint16_t at = static_cast<std::uint16_t>(offset + kFf3BankBase);

    if (opcode < 0xC0) {
      // Note (docs/38 §2.2). FF3 requires ties to follow immediately, so a note's total length is
      // exactly this byte's duration; auto-release at 3/4 is the consumer's rule.
      recordNote(opcode, at);
      tick += kFf3Durations[opcode & 0x0F];
      ++offset;
      continue;
    }

    if (opcode < 0xD0) {
      // Rest (docs/38 §2.2): silences immediately; the timeline advances.
      pushEvent(opcode, at, "Rest");
      tick += kFf3Durations[opcode & 0x0F];
      ++offset;
      continue;
    }

    if (opcode < 0xE0) {
      // Tie (docs/38 §2.2): MUST immediately follow its note; extends the sounding length.
      const int ticks = kFf3Durations[opcode & 0x0F];
      if (track.notes.empty()) {
        track.diagnostics.push_back("a tie without a preceding note");
      } else {
        track.notes.back().lengthTicks += ticks;
      }
      pushEvent(opcode, at, "Tie");
      tick += ticks;
      ++offset;
      continue;
    }

    if (opcode == 0xE0) {
      // Tempo (docs/38 §2.4): direct BPM; the accumulator ticks at >= 150.
      if (offset + 1 >= bank.size()) {
        return fail<Ff3Track>(Code::TrackOutOfRange, "FF3 tempo operand past the bank", offset);
      }
      tempo = bank[offset + 1];
      tempoSeen = true;
      pushEvent(opcode, at, "Tempo", bank[offset + 1], 0, 1);
      offset += 2;
      continue;
    }

    if (opcode < 0xEF) {
      // Channel volume $E1-$EE = 2..15 (docs/38 §2.3); only applied with a volume envelope.
      channelVolume = opcode - 0xE0 + 1;
      pushEvent(opcode, at, "Volume");
      ++offset;
      continue;
    }

    if (opcode < 0xF5) {
      // Octave $EF-$F4 (docs/38 §2.3): 0-5.
      octave = opcode - 0xEF;
      pushEvent(opcode, at, "Octave");
      ++offset;
      continue;
    }

    if (opcode < 0xF8) {
      // Timbre + envelopes (docs/38 §2.3): duty + volume-envelope index + pitch-envelope index.
      if (offset + 2 >= bank.size()) {
        return fail<Ff3Track>(Code::TrackOutOfRange, "FF3 timbre operands past the bank", offset);
      }
      dutyPercent = opcode == 0xF5 ? 125 : (opcode == 0xF6 ? 25 : 50);
      volumeEnvIndex = bank[offset + 1];
      pitchEnvIndex = bank[offset + 2];
      pushEvent(opcode, at, "Timbre", bank[offset + 1], bank[offset + 2], 2);
      offset += 3;
      continue;
    }

    if (opcode == 0xF8) {
      // Hardware sweep (docs/38 §2.5): the raw $4001 byte (docs/38 records its semitone law).
      if (offset + 1 >= bank.size()) {
        return fail<Ff3Track>(Code::TrackOutOfRange, "FF3 sweep operand past the bank", offset);
      }
      pushEvent(opcode, at, "Sweep", bank[offset + 1], 0, 1);
      offset += 2;
      continue;
    }

    if (opcode == 0xF9 || opcode == 0xFA) {
      // Noise presets (docs/38 §2.3): they set OCTAVE + ENVELOPE + VOLUME, not just a flag —
      // $F9 = closed hi-hat (octave 4, envelope 0, volume 8); $FA = snare (octave 5, envelope 1,
      // volume 15).
      if (opcode == 0xF9) {
        octave = 4;
        volumeEnvIndex = 0;
        channelVolume = 8;
      } else {
        octave = 5;
        volumeEnvIndex = 1;
        channelVolume = 15;
      }
      pushEvent(opcode, at, opcode == 0xF9 ? "HiHatPreset" : "SnarePreset");
      ++offset;
      continue;
    }

    if (opcode == 0xFB) {
      // Loop begin (docs/38 §2.3): arm a level; two deep.
      if (offset + 1 >= bank.size()) {
        return fail<Ff3Track>(Code::TrackOutOfRange, "FF3 $FB operand past the bank", offset);
      }
      const bool firstEncounter = loopCommandsSeen.insert(offset).second;
      // No heuristic here any more: a `$FB` re-entered in the same driver STATE is caught by the exact
      // `(offset, counters)` test at the top of the walk, and a `$FB` whose level already expired is a
      // legitimate counted replay that re-arms.
      if (firstEncounter) {
        Ff3LoopEdge edge;
        edge.kind = Ff3LoopEdge::Kind::Begin;
        edge.atOffset = at;
        edge.count = bank[offset + 1];
        track.loopEdges.push_back(edge);
        pushEvent(opcode, at, "LoopBegin", bank[offset + 1], 0, 1);
      }
      if (counters.size() >= kFf3LoopLevels) {
        track.diagnostics.push_back("a third loop level was armed; the driver cannot represent it");
        counters.pop_back();
        armedFbs.pop_back();
      }
      counters.push_back(bank[offset + 1]);
      armedFbs.push_back(offset);
      offset += 2;
      continue;
    }

    if (opcode == 0xFC || opcode == 0xFD) {
      if (offset + 2 >= bank.size()) {
        return fail<Ff3Track>(Code::TrackOutOfRange, "FF3 loop end past the bank window", offset);
      }
      const std::uint16_t dest = static_cast<std::uint16_t>(
          static_cast<int>(bank[offset + 1]) | (static_cast<int>(bank[offset + 2]) << 8));
      if (!inWindow(bank, dest)) {
        return fail<Ff3Track>(Code::TrackOutOfRange, "FF3 loop end outside the bank window", dest);
      }
      const bool firstEncounter = loopCommandsSeen.insert(offset).second;
      if (firstEncounter) {
        Ff3LoopEdge edge;
        edge.kind = opcode == 0xFC ? Ff3LoopEdge::Kind::End : Ff3LoopEdge::Kind::Volta;
        edge.atOffset = at;
        edge.destOffset = dest;
        track.loopEdges.push_back(edge);
        pushEvent(opcode, at, opcode == 0xFC ? "LoopEnd" : "Volta");
      }
      bool jump = false;
      if (counters.empty()) {
        // A loop end with no armed level: faithful to nothing — record and move on.
        track.diagnostics.push_back("a loop end without an armed loop");
      } else if (opcode == 0xFC) {
        counters.back() -= 1;
        jump = counters.back() != 0;
        if (!jump) {
          counters.pop_back();
          armedFbs.pop_back();
        }
      } else {
        // Volta: the inner counter's bit0 set means an odd pass — end the inner loop and jump.
        jump = (counters.back() & 0x01) != 0;
        if (jump) {
          counters.pop_back();
          armedFbs.pop_back();
        }
      }
      if (jump) {
        // Counted replays re-enter their `$FB` (which re-arms its level, exactly like the
        // driver's counter write) — the walk stops only at `$FE` cycles and `$FF`.
        offset = static_cast<std::size_t>(dest - kFf3BankBase);
      } else {
        offset += 3;
      }
      continue;
    }

    if (opcode == 0xFE) {
      if (offset + 2 >= bank.size()) {
        return fail<Ff3Track>(Code::TrackOutOfRange, "FF3 goto past the bank window", offset);
      }
      const std::uint16_t dest = static_cast<std::uint16_t>(
          static_cast<int>(bank[offset + 1]) | (static_cast<int>(bank[offset + 2]) << 8));
      if (!inWindow(bank, dest)) {
        return fail<Ff3Track>(Code::TrackOutOfRange, "FF3 goto outside the bank window", dest);
      }
      const bool firstEncounter = loopCommandsSeen.insert(offset).second;
      // A forward goto is followed; whether a goto CLOSES the song's cycle is decided by the exact
      // `(offset, counters)` test when the destination is reached.
      if (firstEncounter) {
        Ff3LoopEdge edge;
        edge.kind = Ff3LoopEdge::Kind::Goto;
        edge.atOffset = at;
        edge.destOffset = dest;
        track.loopEdges.push_back(edge);
      }
      pushEvent(opcode, at, "Goto");
      offset = static_cast<std::size_t>(dest - kFf3BankBase);
      continue;
    }

    // $FF: end of THIS channel (docs/38 §2.3) — the other channels continue.
    pushEvent(opcode, at, "End");
    track.reachedEnd = true;
    ++offset;
    break;
  }

  track.tempo = tempo;
  track.tempoSeen = tempoSeen;
  track.channelVolume = channelVolume;
  track.octave = octave;
  track.dutyPercent = dutyPercent;
  track.volumeEnvIndex = volumeEnvIndex;
  track.pitchEnvIndex = pitchEnvIndex;
  track.endTick = tick;
  if (track.budgetExhausted) {
    track.diagnostics.push_back("event budget exhausted; the walk stopped mid-stream");
  }
  return Result<Ff3Track>{std::move(track), Error{}};
}

Result<Ff3Song> decodeFf3Song(std::span<const std::uint8_t> bank,
                              const std::array<std::uint16_t, kFf3ChannelCount>& streamOffsets,
                              std::uint8_t trackNumber) {
  if (trackNumber > 0x40) {
    return fail<Ff3Song>(Code::UnsupportedValue, "FF3 track number outside $00-$40", trackNumber);
  }

  Ff3Song song;
  song.trackNumber = trackNumber;
  song.streamOffsets = streamOffsets;

  const Ff3Channel channels[kFf3ChannelCount] = {Ff3Channel::Square1, Ff3Channel::Square2,
                                                 Ff3Channel::Triangle, Ff3Channel::Noise,
                                                 Ff3Channel::Kick};
  for (int i = 0; i < kFf3ChannelCount; ++i) {
    const std::uint16_t stream = streamOffsets[static_cast<std::size_t>(i)];
    Ff3Track track;
    track.channel = channels[i];
    if (stream == 0xFFFF) {
      track.present = false;
      song.tracks.push_back(std::move(track));
      continue;
    }
    Result<Ff3Track> decoded = decodeFf3Track(bank, stream, channels[i]);
    if (!decoded.ok()) {
      return fail<Ff3Song>(decoded.error.code, decoded.error.detail, decoded.error.offset);
    }
    song.noteCount += decoded->notes.size();
    song.tracks.push_back(*std::move(decoded));
  }

  // THE TEMPO IS THE DRIVER'S, NOT THE CHANNEL'S. `$E0` writes the song's own tempo register ($7F45), so a
  // channel whose stream never sends one still plays at whatever tempo the song set (docs/38 §2.4). Each
  // channel is decoded on its own, so without this a channel with no `$E0` would keep the 150 default, and
  // an envelope replayed at that interval would run 10 % fast in a 165 BPM song (the interval is
  // `ff3EnvelopeStepTicks`, which scales with the tempo). When the channels agree on one tempo it is
  // propagated to all of them; a song whose channels disagree keeps each channel's own value, which is the
  // honest limit of a per-track model - the real tempo would have to be followed over time.
  int songTempo = 0;
  bool agree = true;
  for (const Ff3Track& track : song.tracks) {
    if (!track.tempoSeen) continue;
    if (songTempo == 0) {
      songTempo = track.tempo;
    } else if (track.tempo != songTempo) {
      agree = false;
    }
  }
  if (agree && songTempo > 0) {
    for (Ff3Track& track : song.tracks) {
      track.tempo = songTempo;
      if (!track.tempoSeen) {
        track.diagnostics.push_back("no $E0 in this channel; the song's own tempo is used");
      }
    }
  }
  return Result<Ff3Song>{std::move(song), Error{}};
}

Result<std::vector<Ff3AsrEnvelope>> decodeFf3VolumeEnvelopes(std::span<const std::uint8_t> window) {
  // THE DIRECTORY AND ITS DATA LIVE IN BANK $36, at $9A7C and above (ff3j.asm: "pointers to volume
  // envelope data", 33 entries from $9A7C to $9ACC). `window` is that bank's $8000-$9FFF image, which is NOT
  // the music bank the streams come from - the caller has to pass both.
  constexpr std::uint16_t kDirectory = 0x9A7C;
  constexpr std::size_t kEntryBytes = 2;
  // The driver's own record shape: three pointers (attack, decay, release), then the attack run INLINE.
  constexpr std::size_t kEntryHeader = 6;

  const auto inWindow = [&](std::uint16_t address, std::size_t bytes) {
    return address >= kFf3BankBase &&
           static_cast<std::size_t>(address - kFf3BankBase) + bytes <= window.size();
  };
  const auto readLe16 = [&](std::uint16_t address) {
    const std::size_t at = address - kFf3BankBase;
    return static_cast<std::uint16_t>(window[at] | (window[at + 1] << 8));
  };
  // A run ends at $FF. The 256-byte cap stops a malformed table from walking the bank.
  const auto readRun = [&](std::uint16_t address, std::vector<std::uint8_t>& out) {
    for (std::size_t i = 0; i < 256; ++i) {
      if (!inWindow(static_cast<std::uint16_t>(address + i), 1)) return false;
      const std::uint8_t value = window[address - kFf3BankBase + i];
      if (value == 0xFF) return true;
      out.push_back(value);
    }
    return false;
  };

  if (!inWindow(kDirectory, kFf3VolumeEnvelopeCount * kEntryBytes)) {
    return fail<std::vector<Ff3AsrEnvelope>>(
        Code::TrackOutOfRange, "the FF3 volume-envelope directory is outside the bank window", kDirectory);
  }
  std::vector<Ff3AsrEnvelope> envelopes;
  envelopes.reserve(kFf3VolumeEnvelopeCount);
  for (int index = 0; index < kFf3VolumeEnvelopeCount; ++index) {
    const std::uint16_t entry = readLe16(static_cast<std::uint16_t>(kDirectory + index * kEntryBytes));
    if (!inWindow(entry, kEntryHeader + 1)) {
      return fail<std::vector<Ff3AsrEnvelope>>(
          Code::TrackOutOfRange, "an FF3 volume envelope's entry is outside the bank window", entry);
    }
    Ff3AsrEnvelope envelope;
    envelope.entry = entry;
    const std::uint16_t decayAt = readLe16(static_cast<std::uint16_t>(entry + 2));
    const std::uint16_t releaseAt = readLe16(static_cast<std::uint16_t>(entry + 4));
    if (!readRun(static_cast<std::uint16_t>(entry + kEntryHeader), envelope.attack) ||
        !readRun(decayAt, envelope.decay) || !readRun(releaseAt, envelope.release)) {
      return fail<std::vector<Ff3AsrEnvelope>>(
          Code::TrackOutOfRange, "an FF3 volume envelope's run is not terminated by $FF", entry);
    }
    envelopes.push_back(std::move(envelope));
  }
  return Result<std::vector<Ff3AsrEnvelope>>{std::move(envelopes), Error{}};
}

std::vector<Ff3EnvelopeStep> ff3EnvelopeSteps(const Ff3AsrEnvelope& envelope, std::int32_t startTick,
                                              double stepTicks, std::int32_t releaseTick) {
  std::vector<Ff3EnvelopeStep> steps;
  if (!(stepTicks > 0.0)) return steps;

  // The attack run first, one level per call, then the decay run continuing straight on - which is what the
  // driver does: it stores the run value, increments that channel's offset, and moves to the decay state
  // when it reads the run's $FF terminator. The terminator is not a level.
  //
  // Each step's tick is ROUNDED from the fractional position `from + i * stepTicks`, not accumulated, so a
  // frame of 2.2 master ticks stays 2.2 ticks per call over a long run instead of drifting to 2.
  const auto tickAt = [](double from, std::size_t index, double interval) {
    return static_cast<std::int32_t>(std::llround(from + static_cast<double>(index) * interval));
  };
  const auto appendRun = [&](const std::vector<std::uint8_t>& run, double from) {
    for (std::size_t i = 0; i < run.size(); ++i) {
      Ff3EnvelopeStep step;
      step.tick = tickAt(from, i, stepTicks);
      step.level = run[i];
      steps.push_back(step);
    }
  };
  appendRun(envelope.attack, static_cast<double>(startTick));
  const double afterAttack =
      static_cast<double>(startTick) + static_cast<double>(envelope.attack.size()) * stepTicks;
  appendRun(envelope.decay, afterAttack);

  // The release run is laid so it ENDS at `releaseTick`, so its first step is as many call intervals before
  // that as the run is long. A release that would start before the attack finished is placed immediately
  // after it instead of overlapping it.
  if (envelope.release.empty()) return steps;
  const double releaseStart = std::max(
      afterAttack,
      static_cast<double>(releaseTick) - static_cast<double>(envelope.release.size() - 1) * stepTicks);
  appendRun(envelope.release, releaseStart);
  return steps;
}

double ff3EnvelopeStepTicks(double bpm) noexcept {
  // The frame law (nes_hub.h): one NES frame is `kNesTicksToMaster` (2) master ticks at the reference
  // tempo, and a tick lasts `150/bpm` frames, so a frame is `bpm/150` ticks. The reference tempo is
  // `kFf3FrameLawBpm` = the import's `kNesFrameLawBpm` (nes_to_akao.cpp), kept here as a literal because
  // this header must not depend on the hub's.
  constexpr double kFrameLawBpm = 150.0;
  constexpr double kMasterTicksPerNesTick = 2.0;
  if (!(bpm > 0.0)) bpm = kFrameLawBpm;
  return kMasterTicksPerNesTick * bpm / kFrameLawBpm;
}

std::int32_t ff3EnvelopeTicks(const Ff3AsrEnvelope& envelope, std::int32_t stepTicks) {
  if (stepTicks <= 0) return 0;
  const std::size_t steps = envelope.attack.size() + envelope.decay.size();
  if (steps == 0) return 0;
  return static_cast<std::int32_t>(steps) * stepTicks;
}

namespace {

// The AKAO field encoding (see play::adsrFromFields): [0] attack rate 7-bit (shift<<2|step), [1] decay
// shift 4-bit, [2] sustain level 4-bit, [3] sustain rate 7-bit, [4] release 5-bit, [5..7] modes.
std::array<std::uint8_t, 8> adsrFieldsFor(std::uint8_t decayShift, std::uint8_t sustainLevel,
                                          std::uint8_t sustainRate, std::uint8_t sustainMode) {
  std::array<std::uint8_t, 8> fields = {0, 15, 15, 127, 0, 1, 1, 4};
  fields[1] = static_cast<std::uint8_t>(decayShift & 0x0F);
  fields[2] = static_cast<std::uint8_t>(sustainLevel & 0x0F);
  fields[3] = static_cast<std::uint8_t>(sustainRate & 0x7F);
  fields[6] = sustainMode;
  return fields;
}

chip::spu::EnvelopeRegister registerFor(const std::array<std::uint8_t, 8>& fields) {
  const std::uint16_t adsr1 = static_cast<std::uint16_t>(
      (static_cast<std::uint16_t>(fields[1] & 0x0F) << 4) | static_cast<std::uint16_t>(fields[2] & 0x0F));
  const std::uint16_t adsr2 = static_cast<std::uint16_t>(
      ((fields[6] & 4u) ? 0x8000u : 0u) | ((fields[6] & 2u) ? 0x4000u : 0u) |
      (static_cast<std::uint16_t>(fields[3] & 0x7F) << 6) | static_cast<std::uint16_t>(fields[4] & 0x1F));
  return chip::spu::EnvelopeRegister::fromRegister(
      (static_cast<std::uint32_t>(adsr2) << 16) | adsr1);
}

}  // namespace

double adsrFallToSilenceMs(const std::array<std::uint8_t, 8>& fields, unsigned sampleRate) {
  chip::spu::Envelope env;
  env.configure(registerFor(fields));
  env.keyOn();
  const unsigned limit = sampleRate * 10;  // ten seconds is longer than any FF3 envelope run
  for (unsigned i = 0; i < limit; ++i) {
    env.tick();
    if (env.currentLevel() <= 0) return static_cast<double>(i) * 1000.0 / static_cast<double>(sampleRate);
  }
  return -1.0;  // holds for ever: a sustained envelope, not a fadeout
}

double adsrLevelAtSeconds(const std::array<std::uint8_t, 8>& fields, double seconds,
                          unsigned sampleRate) {
  chip::spu::Envelope env;
  env.configure(registerFor(fields));
  env.keyOn();
  const unsigned samples = static_cast<unsigned>(std::max(seconds, 0.0) * static_cast<double>(sampleRate));
  for (unsigned i = 0; i < samples; ++i) env.tick();
  return static_cast<double>(env.currentLevel());
}

Ff3EnvelopeAdsr adsrForFf3Envelope(const Ff3AsrEnvelope& envelope, double stepIntervalSeconds,
                                   double noteSeconds, unsigned sampleRate) {
  Ff3EnvelopeAdsr result;
  if (stepIntervalSeconds <= 0.0 || noteSeconds <= 0.0 || sampleRate == 0) return result;
  std::vector<std::uint8_t> levels;
  levels.insert(levels.end(), envelope.attack.begin(), envelope.attack.end());
  levels.insert(levels.end(), envelope.decay.begin(), envelope.decay.end());
  if (levels.empty()) return result;

  // THE TARGET CURVE. The driver holds each run value for one call, so level `i` occupies
  // [i*step, (i+1)*step) and the curve ends at `span` - the shorter of the envelope's own window and the
  // note. Levels are 0..15 and the SPU's are 0..0x7FFF, so one level step is 0x800 apart.
  const double span = std::min(static_cast<double>(levels.size()) * stepIntervalSeconds, noteSeconds);
  if (span <= 0.0) result.missSeconds = 1.0;
  const auto levelAt = [&](double t) -> double {
    if (t >= span) return static_cast<double>(levels.back()) * 0x800;
    const std::size_t index = std::min(static_cast<std::size_t>(t / stepIntervalSeconds),
                                       levels.size() - 1);
    return static_cast<double>(levels[index]) * 0x800;
  };
  constexpr int kPoints = 32;
  std::array<double, kPoints> target{};
  std::array<double, kPoints> targetTimes{};
  for (int i = 0; i < kPoints; ++i) {
    targetTimes[static_cast<std::size_t>(i)] = span * static_cast<double>(i) / (kPoints - 1);
    target[static_cast<std::size_t>(i)] = levelAt(targetTimes[static_cast<std::size_t>(i)]);
  }

  // THE SEARCH. The SPU's decay is exponential and the driver's runs are not, so no register value is
  // exactly right; the one with the least error is what gets written.
  //
  // It is a search over the SPU MODEL, not over a formula: the model in chip/spu_adsr.h is the same one
  // the player and every SPU test use, so "the closest ADSR" means the closest thing the hardware will
  // actually do. The decay segment carries the fall to the sustain floor, the sustain segment carries
  // the fall from that floor to silence.
  //
  // THE SUSTAIN MODES ARE THE DECREASING ONES ONLY (4 = decreasing linear, 6 = decreasing exponential).
  // This is the fix for the defect the user heard, not a refinement: with the increasing modes (0-3) in
  // the search, the least-error fit for a fade-to-silence envelope was `[0, 10, 2, 31, 0, 1, 0, 4]` - the
  // fall was right and then the sustain segment RAMPED BACK UP toward maximum, so the hit swelled again
  // instead of fading. Measured on the exported bank's own articulation (`psfinfo --audition`, 5 ms RMS
  // after the onset): 0.171 0.150 0.130 ... 0.037, then 0.049 0.114 0.166 0.173. An envelope whose job is
  // a fadeout must be monotone, so the modes that can turn around are not candidates at all.
  const std::size_t sampleCount = static_cast<std::size_t>(span * static_cast<double>(sampleRate));

  double best = std::numeric_limits<double>::infinity();
  std::array<std::uint8_t, 8> bestFields = result.fields;
  for (int shift = 0; shift <= 15; ++shift) {
    for (int level = 0; level <= 15; ++level) {
      for (int mode = 4; mode <= 6; mode += 2) {
        for (int rate = 0; rate <= 0x1F; ++rate) {
          const std::array<std::uint8_t, 8> fields =
              adsrFieldsFor(static_cast<std::uint8_t>(shift), static_cast<std::uint8_t>(level),
                            static_cast<std::uint8_t>(rate), static_cast<std::uint8_t>(mode));
          chip::spu::Envelope env;
          env.configure(registerFor(fields));
          env.keyOn();
          double error = 0.0;
          std::size_t point = 0;
          for (std::size_t i = 0; i < sampleCount; ++i) {
            env.tick();
            const double t = static_cast<double>(i) / static_cast<double>(sampleRate);
            while (point + 1 < static_cast<std::size_t>(kPoints) - 1 &&
                   t >= targetTimes[point + 1]) {
              ++point;
            }
            const double diff = static_cast<double>(env.currentLevel()) - target[point];
            error += diff * diff;
          }
          error /= static_cast<double>(std::max<std::size_t>(sampleCount, 1));
          if (error < best) {
            best = error;
            bestFields = fields;
          }
        }
      }
    }
  }
  result.fields = bestFields;
  result.missSeconds = std::sqrt(best) / 0x7FFF;
  return result;
}

}  // namespace akseq::codec::nes
