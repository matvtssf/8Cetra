// Akao Sequencer — Standard MIDI File (SMF) Import and Export.
// Open-source permissive implementation.

#include "akseq/midi/midi_io.h"
#include "akseq/edit/effect_lanes.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <fstream>
#include <map>
#include <string_view>
#include <vector>

namespace akseq::midi {
namespace {

constexpr double kFreqV1 = 0x43D1;
constexpr double kClockPer8 = 33868800.0 / 8.0;

std::uint16_t bpmToAkaoPeriod(double bpm, std::int32_t ppqn) {
  if (bpm <= 0.0) return 25800;
  // bpm = 60 / (ppqn * (65536 / period) * (freq / clock))
  // period = (bpm * ppqn * 65536 * freq) / (60 * clock)
  const double period = (bpm * ppqn * 65536.0 * (kFreqV1 / kClockPer8)) / 60.0;
  return static_cast<std::uint16_t>(std::clamp<int>(static_cast<int>(std::lround(period)), 1, 65535));
}

double akaoPeriodToBpm(std::uint16_t period, std::int32_t ppqn) {
  if (period == 0) return 120.0;
  const double bpm = 60.0 / (ppqn * (65536.0 / static_cast<double>(period)) * (kFreqV1 / kClockPer8));
  if (bpm < 20.0 || bpm > 400.0) return 120.0;
  return bpm;
}

void writeU16BE(std::vector<std::uint8_t>& buf, std::uint16_t val) {
  buf.push_back(static_cast<std::uint8_t>((val >> 8) & 0xFF));
  buf.push_back(static_cast<std::uint8_t>(val & 0xFF));
}

void writeU32BE(std::vector<std::uint8_t>& buf, std::uint32_t val) {
  buf.push_back(static_cast<std::uint8_t>((val >> 24) & 0xFF));
  buf.push_back(static_cast<std::uint8_t>((val >> 16) & 0xFF));
  buf.push_back(static_cast<std::uint8_t>((val >> 8) & 0xFF));
  buf.push_back(static_cast<std::uint8_t>(val & 0xFF));
}

void writeVLQ(std::vector<std::uint8_t>& buf, std::uint32_t val) {
  std::uint32_t buffer = val & 0x7F;
  while ((val >>= 7) > 0) {
    buffer <<= 8;
    buffer |= 0x80;
    buffer += (val & 0x7F);
  }
  while (true) {
    buf.push_back(static_cast<std::uint8_t>(buffer & 0xFF));
    if (buffer & 0x80) {
      buffer >>= 8;
    } else {
      break;
    }
  }
}

bool readVLQ(const std::uint8_t* data, std::size_t size, std::size_t& pos, std::uint32_t& out) {
  out = 0;
  for (int i = 0; i < 4; ++i) {
    if (pos >= size) return false;
    std::uint8_t b = data[pos++];
    out = (out << 7) | (b & 0x7F);
    if ((b & 0x80) == 0) return true;
  }
  return true;
}

std::uint16_t readU16BE(const std::uint8_t* data, std::size_t pos) {
  return static_cast<std::uint16_t>((data[pos] << 8) | data[pos + 1]);
}

std::uint32_t readU32BE(const std::uint8_t* data, std::size_t pos) {
  return (static_cast<std::uint32_t>(data[pos]) << 24) |
         (static_cast<std::uint32_t>(data[pos + 1]) << 16) |
         (static_cast<std::uint32_t>(data[pos + 2]) << 8) |
         static_cast<std::uint32_t>(data[pos + 3]);
}

struct RawMidiEvent {
  std::int32_t tick = 0;
  std::uint8_t status = 0;
  std::uint8_t data1 = 0;
  std::uint8_t data2 = 0;
  std::vector<std::uint8_t> metaData;
};

// THE CHANNEL HAS TO BE PER EVENT, not `t % 16`, because a drum track must go to MIDI's channel 10
// (index 9) whatever track it came from. General MIDI puts the kit there and ignores the program on
// it, which is the only way a drum part plays as percussion at all: on any other channel note 35 is
// Fretless Bass. Before this, an FF5 drum track exported as pitched notes on a melodic channel --
// the user's "we really do need to support bank numbers and drum note numbers if they are to play
// in an assigned drum kit".
struct ChannelPlan {
  std::vector<std::uint8_t> trackChannel;  // per sequence track, 0..15
  bool anyDrum = false;
};

constexpr std::uint8_t kMidiDrumChannel = 9;  // zero-based; "channel 10" in every MIDI document

// MELODIC TRACKS TAKE THE LOW CHANNELS AND SKIP 10. A track is a drum track when the model labels
// its current program a drum; a track that never changes program keeps the melodic default.
ChannelPlan planChannels(const codec::akao::Sequence& seq,
                         const config::InstrumentModel& model) {
  ChannelPlan plan;
  plan.trackChannel.assign(seq.tracks.size(), 0);

  std::vector<bool> isDrumTrack(seq.tracks.size(), false);
  for (std::size_t t = 0; t < seq.tracks.size(); ++t) {
    const auto& track = seq.tracks[t];
    for (const auto& e : track.events) {
      if (e.category != codec::akao::Category::Control) continue;
      if (e.opcode != 0xA1 && e.opcode != 0xF2) continue;
      const auto* inst = model.instrumentForProgram(e.operand);
      if (inst != nullptr && inst->kind == config::InstrumentKind::Drum) {
        isDrumTrack[t] = true;
      }
    }
  }

  std::uint8_t next = 0;
  for (std::size_t t = 0; t < seq.tracks.size(); ++t) {
    if (isDrumTrack[t]) {
      plan.trackChannel[t] = kMidiDrumChannel;
      plan.anyDrum = true;
      continue;
    }
    if (next == kMidiDrumChannel) ++next;  // channel 10 is the kit's, never a melodic track's
    plan.trackChannel[t] = next;
    if (next < 15) ++next;
  }
  return plan;
}
}  // namespace

bool exportMidi(const std::string& path,
                const codec::akao::Sequence& seq,
                const config::InstrumentModel& model,
                const edit::NoteVelocities* velocities,
                std::string* error) {
  std::ofstream out(path, std::ios::binary);
  if (!out) {
    if (error) *error = "Failed to open output file: " + path;
    return false;
  }

  const std::size_t numTracks = seq.tracks.empty() ? 1 : seq.tracks.size();
  const ChannelPlan channels = planChannels(seq, model);
  std::vector<std::uint8_t> fileBytes;

  // MIDI's key range is 0..127; the FF7/AKAO key space runs to 191, so a large positive per-instrument
  // transpose can place a part where MIDI cannot name the note. The clamp below used to be silent, which
  // let a transpose look as though it had taken effect. Count them first and put the number IN THE FILE
  // as a text meta event: the export has no warning channel of its own (`error` means failure), and a
  // reader of the MIDI file is the person who needs to know.
  std::size_t clampedKeys = 0;
  for (const auto& track : seq.tracks) {
    for (const auto& e : track.events) {
      if (e.category == codec::akao::Category::Note && (e.key < 0 || e.key > 127)) ++clampedKeys;
    }
  }

  // Header chunk: "MThd", size 6, format 1, numTracks, division = kPpqn (48)
  fileBytes.insert(fileBytes.end(), {'M', 'T', 'h', 'd'});
  writeU32BE(fileBytes, 6);
  writeU16BE(fileBytes, 1);
  writeU16BE(fileBytes, static_cast<std::uint16_t>(numTracks));
  writeU16BE(fileBytes, static_cast<std::uint16_t>(seq.ppqn > 0 ? seq.ppqn : codec::akao::kPpqn));

  for (std::size_t t = 0; t < numTracks; ++t) {
    std::vector<std::uint8_t> trackBytes;
    // FROM THE PLAN, not `t % 16`: a drum track goes to channel 10 whatever track index it has.
    const std::uint8_t channel =
        t < channels.trackChannel.size() ? channels.trackChannel[t] : static_cast<std::uint8_t>(t % 16);
    // THE KIT THIS TRACK IS PLAYING, as a program number, so a drum note can be turned into the
    // note the ASSIGNED kit piece asks for. -1 means "no drum program selected on this track yet".
    int activeDrumProgram = -1;

    std::vector<RawMidiEvent> rawEvents;

    // THE WARNING TRAVELS IN THE FILE. Only the first track carries it, once, and only when there is
    // something to warn about - an export with every key inside 0..127 is byte-for-byte what it was.
    if (t == 0 && clampedKeys > 0) {
      RawMidiEvent warning;
      warning.tick = 0;
      warning.status = 0xFF;
      warning.data1 = 0x01;  // text event
      const std::string text =
          "8Cetra: " + std::to_string(clampedKeys) +
          " note(s) were clamped into MIDI's 0..127 key range. A per-instrument transpose places the "
          "notation, so a part moved past the range is at the limit rather than where the transpose "
          "asked for.";
      warning.metaData.assign(text.begin(), text.end());
      rawEvents.push_back(warning);
    }

    if (t < seq.tracks.size()) {
      const auto& track = seq.tracks[t];
      for (const auto& e : track.events) {
        if (e.category == codec::akao::Category::Note) {
          int vel = velocities ? velocities->get(static_cast<std::uint8_t>(t), e.offset) : 100;
          if (vel <= 0) vel = 100;
          // A DRUM NOTE'S BYTE IS A KIT PIECE, NOT A PITCH. On a drum track the key is meaningless
          // (`akao_seq.cpp` reads it as `kDrumOctave * 12 + rel`, and the player throws the octave
          // away), so what gets written is the note the ASSIGNED kit piece asks for -- `kick` 35,
          // `crash` 49. Without this a drum part arrived as pitched notes: key 24 plays C1, and on
          // channel 10 note 24 is not a kit piece at all.
          const bool drum = activeDrumProgram >= 0;
          const int key = drum ? model.drumNoteForProgram(activeDrumProgram) : std::clamp(e.key, 0, 127);
          RawMidiEvent noteOn;
          noteOn.tick = e.tick;
          noteOn.status = static_cast<std::uint8_t>(0x90 | channel);
          noteOn.data1 = static_cast<std::uint8_t>(std::clamp(key, 0, 127));
          // Clamped keys are counted above and named in the file's text meta event; the note still has to
          // go somewhere, and the limit is the honest place for it (the alternative - dropping it - hides
          // the transpose just as quietly).
          noteOn.data2 = static_cast<std::uint8_t>(std::clamp(vel, 1, 127));
          rawEvents.push_back(noteOn);

          RawMidiEvent noteOff;
          noteOff.tick = e.tick + std::max<std::int32_t>(e.duration, 1);
          noteOff.status = static_cast<std::uint8_t>(0x80 | channel);
          noteOff.data1 = noteOn.data1;
          noteOff.data2 = 0;
          rawEvents.push_back(noteOff);
        } else if (e.category == codec::akao::Category::Control) {
          if (e.opcode == 0xA1 || e.opcode == 0xF2) {
            // Program Change
            const int prog = e.operand;
            const auto* row = model.instrumentForProgram(prog);
            const bool rowIsDrum = row != nullptr && row->kind == config::InstrumentKind::Drum;
            // THE KIT, AND ONLY THE KIT. A drum's note number is NOT a program: writing 35 as a
            // Program Change would select Fretless Bass on the very channel that expects a kit. So a
            // drum program selects a KIT -- the standard kit unless the row asks for another -- and
            // the piece it plays comes from the note instead.
            int gmPatch = rowIsDrum ? 0 : prog % 128;
            int gmBank = 0;

            if (const auto* inst = row) {
              if (inst->generalMidiPatch >= 0 && inst->generalMidiPatch <= 127) {
                gmPatch = inst->generalMidiPatch;
              }
              gmBank = inst->generalMidiBank;
            } else if (const auto* s = model.sampleById(prog)) {
              if (s->generalMidiPatch >= 0 && s->generalMidiPatch <= 127) {
                gmPatch = s->generalMidiPatch;
              }
              gmBank = s->generalMidiBank;
            }
            // The kit this track is now playing, so the notes below resolve against it. Set even
            // when the row had no kit program: the DRUM FLAG is what decides, not the patch value.
            if (rowIsDrum) activeDrumProgram = prog;

            if (gmBank > 0) {
              RawMidiEvent bankSelect;
              bankSelect.tick = e.tick;
              bankSelect.status = static_cast<std::uint8_t>(0xB0 | channel);
              bankSelect.data1 = 0;  // CC 0: Bank Select MSB
              bankSelect.data2 = static_cast<std::uint8_t>(gmBank & 0x7F);
              rawEvents.push_back(bankSelect);
            }

            RawMidiEvent pc;
            pc.tick = e.tick;
            pc.status = static_cast<std::uint8_t>(0xC0 | channel);
            pc.data1 = static_cast<std::uint8_t>(gmPatch & 0x7F);
            pc.data2 = 0;
            rawEvents.push_back(pc);
          } else if (e.opcode == 0xA3) {
            // Volume
            RawMidiEvent cc;
            cc.tick = e.tick;
            cc.status = static_cast<std::uint8_t>(0xB0 | channel);
            cc.data1 = 7;
            cc.data2 = static_cast<std::uint8_t>(std::clamp<int>(e.operand, 0, 127));
            rawEvents.push_back(cc);
          } else if (e.opcode == 0xAA) {
            // Pan
            RawMidiEvent cc;
            cc.tick = e.tick;
            cc.status = static_cast<std::uint8_t>(0xB0 | channel);
            cc.data1 = 10;
            cc.data2 = static_cast<std::uint8_t>(std::clamp<int>(e.operand, 0, 127));
            rawEvents.push_back(cc);
          }
        } else if (e.category == codec::akao::Category::Tempo && e.opcode == 0xE8) {
          std::uint16_t period = static_cast<std::uint16_t>(e.raw[0] | (e.raw[1] << 8));
          double bpm = akaoPeriodToBpm(period, seq.ppqn);
          std::uint32_t usPerBeat = static_cast<std::uint32_t>(std::lround(60000000.0 / bpm));

          RawMidiEvent tempo;
          tempo.tick = e.tick;
          tempo.status = 0xFF;
          tempo.data1 = 0x51;
          tempo.metaData = {
              static_cast<std::uint8_t>((usPerBeat >> 16) & 0xFF),
              static_cast<std::uint8_t>((usPerBeat >> 8) & 0xFF),
              static_cast<std::uint8_t>(usPerBeat & 0xFF)};
          rawEvents.push_back(tempo);
        }
      }
    }

    std::stable_sort(rawEvents.begin(), rawEvents.end(), [](const RawMidiEvent& a, const RawMidiEvent& b) {
      if (a.tick != b.tick) return a.tick < b.tick;
      // Control changes and program changes before notes at the same tick
      return (a.status & 0xF0) != 0x90 && (b.status & 0xF0) == 0x90;
    });

    std::int32_t currentTick = 0;
    for (const auto& ev : rawEvents) {
      std::uint32_t delta = static_cast<std::uint32_t>(std::max<std::int32_t>(ev.tick - currentTick, 0));
      writeVLQ(trackBytes, delta);
      currentTick = ev.tick;

      if (ev.status == 0xFF) {
        // Meta event
        trackBytes.push_back(0xFF);
        trackBytes.push_back(ev.data1);
        writeVLQ(trackBytes, static_cast<std::uint32_t>(ev.metaData.size()));
        trackBytes.insert(trackBytes.end(), ev.metaData.begin(), ev.metaData.end());
      } else {
        trackBytes.push_back(ev.status);
        trackBytes.push_back(ev.data1);
        std::uint8_t type = ev.status & 0xF0;
        if (type != 0xC0 && type != 0xD0) {
          trackBytes.push_back(ev.data2);
        }
      }
    }

    // End of track: delta 0, FF 2F 00
    writeVLQ(trackBytes, 0);
    trackBytes.insert(trackBytes.end(), {0xFF, 0x2F, 0x00});

    // Write "MTrk" and size
    fileBytes.insert(fileBytes.end(), {'M', 'T', 'r', 'k'});
    writeU32BE(fileBytes, static_cast<std::uint32_t>(trackBytes.size()));
    fileBytes.insert(fileBytes.end(), trackBytes.begin(), trackBytes.end());
  }

  out.write(reinterpret_cast<const char*>(fileBytes.data()), static_cast<std::streamsize>(fileBytes.size()));
  return out.good();
}

bool importMidi(const std::string& path,
                codec::akao::Sequence& outSeq,
                const config::InstrumentModel& model,
                std::string* error) {
  std::ifstream in(path, std::ios::binary);
  if (!in) {
    if (error) *error = "Failed to open MIDI file: " + path;
    return false;
  }

  std::vector<std::uint8_t> data((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
  if (data.size() < 14 || data[0] != 'M' || data[1] != 'T' || data[2] != 'h' || data[3] != 'd') {
    if (error) *error = "Not a valid MIDI file (missing MThd header)";
    return false;
  }

  // The format field (data[8..9]) is deliberately NOT read: both format 0 and format 1 import the same
  // way here, and reading it into an unused local only produced a warning (C4189).
  std::uint16_t numTracks = readU16BE(data.data(), 10);
  std::uint16_t division = readU16BE(data.data(), 12);
  if (division == 0 || (division & 0x8000)) division = 48;  // fallback for SMPTE

  const double tickScale = static_cast<double>(codec::akao::kPpqn) / static_cast<double>(division);

  outSeq = codec::akao::Sequence{};
  outSeq.ppqn = codec::akao::kPpqn;
  outSeq.reverbType = 1;  // Studio Small (standard FF7 reverb preset)
  outSeq.tracks.resize(codec::akao::kMaxModelTracks);  // Model-wide ceiling (64; MIDI is not AKAO-format-bound)

  std::size_t pos = 14;

  struct SoundingNote {
    int channel = 0;
    int key = 0;
    std::int32_t startTick = 0;
    std::uint8_t velocity = 64;
  };

  std::array<std::optional<SoundingNote>, codec::akao::kMaxModelTracks> trackSounding{};
  std::vector<int> channelTracks[16];
  for (int c = 0; c < 16; ++c) {
    channelTracks[c].push_back(c);
  }

  int defaultPianoProg = 52;
  if (const auto* inst = model.instrumentForGm(0, 0)) {
    defaultPianoProg = inst->program;
  }

  int currentBank[16]{};
  int currentProgram[16];
  int currentVol[16];
  int currentPan[16];
  for (int c = 0; c < 16; ++c) {
    currentProgram[c] = defaultPianoProg;
    currentVol[c] = -1;
    currentPan[c] = -1;
  }

  int totalAllocatedTracks = 16;

  for (std::uint16_t t = 0; t < numTracks && pos + 8 <= data.size(); ++t) {
    if (data[pos] != 'M' || data[pos + 1] != 'T' || data[pos + 2] != 'r' || data[pos + 3] != 'k') {
      break;
    }
    std::uint32_t trackLen = readU32BE(data.data(), pos + 4);
    pos += 8;
    std::size_t trackEnd = std::min(data.size(), pos + trackLen);

    std::uint32_t currentMidiTick = 0;
    std::uint8_t runningStatus = 0;

    while (pos < trackEnd) {
      std::uint32_t delta = 0;
      if (!readVLQ(data.data(), trackEnd, pos, delta)) break;
      currentMidiTick += delta;
      std::int32_t akaoTick = static_cast<std::int32_t>(std::lround(currentMidiTick * tickScale));

      if (pos >= trackEnd) break;
      std::uint8_t status = data[pos];
      if (status & 0x80) {
        runningStatus = status;
        ++pos;
      } else {
        status = runningStatus;
      }

      if (status == 0xFF) {
        // Meta event
        if (pos >= trackEnd) break;
        std::uint8_t metaType = data[pos++];
        std::uint32_t metaLen = 0;
        if (!readVLQ(data.data(), trackEnd, pos, metaLen)) break;
        if (pos + metaLen > trackEnd) break;

        if (metaType == 0x51 && metaLen == 3) {
          // Set Tempo
          std::uint32_t usPerBeat = (data[pos] << 16) | (data[pos + 1] << 8) | data[pos + 2];
          double bpm = usPerBeat > 0 ? (60000000.0 / usPerBeat) : 120.0;
          std::uint16_t period = bpmToAkaoPeriod(bpm, codec::akao::kPpqn);

          codec::akao::Event tempoEvent;
          tempoEvent.tick = akaoTick;
          tempoEvent.opcode = 0xE8;
          tempoEvent.category = codec::akao::Category::Tempo;
          tempoEvent.mnemonic = "Tempo";
          tempoEvent.raw = {static_cast<std::uint8_t>(period & 0xFF),
                            static_cast<std::uint8_t>((period >> 8) & 0xFF), 0};
          outSeq.tracks[0].events.push_back(tempoEvent);
        } else if (metaType == 0x2F) {
          // End of Track
          pos += metaLen;
          break;
        }
        pos += metaLen;
        continue;
      }

      if (status == 0xF0 || status == 0xF7) {
        // SysEx
        std::uint32_t sysexLen = 0;
        if (!readVLQ(data.data(), trackEnd, pos, sysexLen)) break;
        pos += sysexLen;
        continue;
      }

      std::uint8_t type = status & 0xF0;
      std::uint8_t ch = status & 0x0F;

      if (type == 0x80 || (type == 0x90 && pos + 1 < trackEnd && data[pos + 1] == 0)) {
        // Note Off
        if (pos + 1 >= trackEnd) break;
        std::uint8_t key = data[pos++];
        std::uint8_t vel = data[pos++];
        (void)vel;

        // Find track playing this key on this channel
        for (int trk : channelTracks[ch]) {
          if (trackSounding[trk] && trackSounding[trk]->key == key) {
            std::int32_t startTick = trackSounding[trk]->startTick;
            std::int32_t dur = std::max<std::int32_t>(akaoTick - startTick, 1);

            codec::akao::Event noteEv;
            noteEv.tick = startTick;
            noteEv.category = codec::akao::Category::Note;
            noteEv.mnemonic = "Note";
            noteEv.key = key;
            noteEv.duration = dur;
            noteEv.deltaTime = dur;
            noteEv.opcode = static_cast<std::uint8_t>((key % 12) * 11);

            outSeq.tracks[trk].events.push_back(noteEv);
            trackSounding[trk].reset();
            break;
          }
        }
      } else if (type == 0x90) {
        // Note On
        if (pos + 1 >= trackEnd) break;
        std::uint8_t key = data[pos++];
        std::uint8_t vel = data[pos++];

        // Voice allocation:
        // 1. Look for a free track already assigned to this channel
        int chosenTrack = -1;
        for (int trk : channelTracks[ch]) {
          if (!trackSounding[trk].has_value()) {
            chosenTrack = trk;
            break;
          }
        }

        // 2. If all assigned tracks are busy, allocate a new track up to the model ceiling (64)
        if (chosenTrack == -1 && totalAllocatedTracks < codec::akao::kMaxModelTracks) {
          chosenTrack = totalAllocatedTracks++;
          channelTracks[ch].push_back(chosenTrack);

          // Inherit channel's current Program Change
          codec::akao::Event pc;
          pc.tick = akaoTick;
          pc.opcode = 0xA1;
          pc.category = codec::akao::Category::Control;
          pc.mnemonic = "ProgramChange";
          pc.operand = currentProgram[ch];
          pc.raw[0] = static_cast<std::uint8_t>(currentProgram[ch] & 0xFF);
          outSeq.tracks[chosenTrack].events.push_back(pc);

          // Inherit Volume
          if (currentVol[ch] >= 0) {
            codec::akao::Event v;
            v.tick = akaoTick;
            v.opcode = 0xA3;
            v.category = codec::akao::Category::Control;
            v.mnemonic = "Volume";
            v.operand = currentVol[ch];
            v.raw[0] = static_cast<std::uint8_t>(currentVol[ch]);
            outSeq.tracks[chosenTrack].events.push_back(v);
          }

          // Inherit Pan
          if (currentPan[ch] >= 0) {
            codec::akao::Event p;
            p.tick = akaoTick;
            p.opcode = 0xAA;
            p.category = codec::akao::Category::Control;
            p.mnemonic = "Pan";
            p.operand = currentPan[ch];
            p.raw[0] = static_cast<std::uint8_t>(currentPan[ch]);
            outSeq.tracks[chosenTrack].events.push_back(p);
          }
        }

        // 3. Priority voice-stealing if all 24 voices are exhausted:
        // Steal the oldest sounding note on this channel
        if (chosenTrack == -1) {
          int oldestTrack = channelTracks[ch].front();
          std::int32_t earliestStart = 2000000000;
          for (int trk : channelTracks[ch]) {
            if (trackSounding[trk] && trackSounding[trk]->startTick < earliestStart) {
              earliestStart = trackSounding[trk]->startTick;
              oldestTrack = trk;
            }
          }
          chosenTrack = oldestTrack;
          // Finish the older note
          if (trackSounding[chosenTrack]) {
            std::int32_t startTick = trackSounding[chosenTrack]->startTick;
            std::int32_t dur = std::max<std::int32_t>(akaoTick - startTick, 1);
            codec::akao::Event oldNote;
            oldNote.tick = startTick;
            oldNote.category = codec::akao::Category::Note;
            oldNote.mnemonic = "Note";
            oldNote.key = trackSounding[chosenTrack]->key;
            oldNote.duration = dur;
            oldNote.deltaTime = dur;
            oldNote.opcode = static_cast<std::uint8_t>((oldNote.key % 12) * 11);
            outSeq.tracks[chosenTrack].events.push_back(oldNote);
          }
        }

        trackSounding[chosenTrack] = SoundingNote{ch, key, akaoTick, vel};
      } else if (type == 0xB0) {
        // Control Change
        if (pos + 1 >= trackEnd) break;
        std::uint8_t cc = data[pos++];
        std::uint8_t val = data[pos++];

        if (cc == 0) {
          // Bank Select MSB
          currentBank[ch] = val;
        } else if (cc == 7) {
          // Volume
          currentVol[ch] = val;
          for (int trk : channelTracks[ch]) {
            codec::akao::Event ev;
            ev.tick = akaoTick;
            ev.opcode = 0xA3;
            ev.category = codec::akao::Category::Control;
            ev.mnemonic = "Volume";
            ev.operand = val;
            ev.raw[0] = val;
            outSeq.tracks[trk].events.push_back(ev);
          }
        } else if (cc == 10) {
          // Pan
          currentPan[ch] = val;
          for (int trk : channelTracks[ch]) {
            codec::akao::Event ev;
            ev.tick = akaoTick;
            ev.opcode = 0xAA;
            ev.category = codec::akao::Category::Control;
            ev.mnemonic = "Pan";
            ev.operand = val;
            ev.raw[0] = val;
            outSeq.tracks[trk].events.push_back(ev);
          }
        }
      } else if (type == 0xC0) {
        // Program Change
        if (pos >= trackEnd) break;
        std::uint8_t patch = data[pos++];

        int bank = currentBank[ch];
        int program = patch;

        // Map GM bank and patch to AKAO instrument program
        if (const auto* inst = model.instrumentForGm(bank, patch)) {
          program = inst->program;
        } else if (const auto* s = model.sampleForGm(bank, patch)) {
          program = s->id;
        }

        currentProgram[ch] = program;
        for (int trk : channelTracks[ch]) {
          codec::akao::Event pc;
          pc.tick = akaoTick;
          pc.opcode = 0xA1;
          pc.category = codec::akao::Category::Control;
          pc.mnemonic = "ProgramChange";
          pc.operand = program;
          pc.raw[0] = static_cast<std::uint8_t>(program & 0xFF);
          outSeq.tracks[trk].events.push_back(pc);
        }
      } else if (type == 0xA0 || type == 0xE0) {
        pos += 2;
      } else if (type == 0xD0) {
        pos += 1;
      }
    }
    pos = trackEnd;
  }

  // Flush any lingering unclosed notes with a default duration of 24 ticks
  for (int trk = 0; trk < codec::akao::kMaxModelTracks; ++trk) {
    if (trackSounding[trk]) {
      codec::akao::Event noteEv;
      noteEv.tick = trackSounding[trk]->startTick;
      noteEv.category = codec::akao::Category::Note;
      noteEv.mnemonic = "Note";
      noteEv.key = trackSounding[trk]->key;
      noteEv.duration = 24;
      noteEv.deltaTime = 24;
      noteEv.opcode = static_cast<std::uint8_t>((trackSounding[trk]->key % 12) * 11);
      outSeq.tracks[trk].events.push_back(noteEv);
    }
  }

  // Remove trailing unused tracks
  while (outSeq.tracks.size() > 16 && outSeq.tracks.back().events.empty()) {
    outSeq.tracks.pop_back();
  }

  // Sort events by tick in each track and compute track endTicks and sequence length
  std::int32_t maxEndTick = 0;
  std::size_t totalNotes = 0;
  for (std::size_t t = 0; t < outSeq.tracks.size(); ++t) {
    auto& track = outSeq.tracks[t];

    bool hasPc = false;
    bool hasNotes = false;
    for (const auto& ev : track.events) {
      if (ev.category == codec::akao::Category::Note) hasNotes = true;
      if (ev.category == codec::akao::Category::Control && (ev.opcode == 0xA1 || ev.opcode == 0xF2)) {
        hasPc = true;
      }
    }
    if (hasNotes && !hasPc) {
      codec::akao::Event pc;
      pc.tick = 0;
      pc.opcode = 0xA1;
      pc.category = codec::akao::Category::Control;
      pc.mnemonic = "ProgramChange";
      int prog = currentProgram[t % 16];
      pc.operand = prog;
      pc.raw[0] = static_cast<std::uint8_t>(prog & 0xFF);
      track.events.push_back(pc);
    }

    if (hasNotes) {
      bool hasReverb = false;
      for (const auto& ev : track.events) {
        if (ev.opcode == 0xC2) {
          hasReverb = true;
          break;
        }
      }
      if (!hasReverb) {
        codec::akao::Event revOn;
        revOn.tick = 0;
        revOn.opcode = 0xC2;
        revOn.category = codec::akao::Category::Control;
        revOn.mnemonic = "ReverbOn";
        track.events.push_back(revOn);

        codec::akao::Event revDepth;
        revDepth.tick = 0;
        revDepth.opcode = 0xEA;
        revDepth.category = codec::akao::Category::Control;
        revDepth.mnemonic = "ReverbDepth";
        revDepth.operand = 10240;
        revDepth.raw = {0x00, 0x28, 0};
        track.events.push_back(revDepth);
      }
    }

    std::stable_sort(track.events.begin(), track.events.end(), [](const codec::akao::Event& a, const codec::akao::Event& b) {
      return a.tick < b.tick;
    });

    std::int32_t tEnd = 0;
    for (const auto& e : track.events) {
      if (e.category == codec::akao::Category::Note) {
        tEnd = std::max(tEnd, e.tick + e.duration);
        ++totalNotes;
      } else {
        tEnd = std::max(tEnd, e.tick);
      }
    }
    track.endTick = tEnd;
    maxEndTick = std::max(maxEndTick, tEnd);
  }

  outSeq.noteCount = totalNotes;
  outSeq.length = static_cast<std::uint32_t>(maxEndTick);

  return true;
}

}  // namespace akseq::midi
