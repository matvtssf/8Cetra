// Akao Sequencer — Standard MIDI File (SMF) Import and Export.
// Open-source permissive implementation.

#include "akseq/midi/midi_io.h"
#include "akseq/midi/midi_import.h"
#include "akseq/edit/effect_lanes.h"
#include "akseq/play/timeline_expand.h"

#include <algorithm>
#include <array>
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
  std::vector<std::uint8_t> melodicChannel;  // per sequence track, 0..8, 10..15 (or kMidiDrumChannel if no melodic notes)
  std::vector<bool> hasAnyDrum;
  std::vector<bool> hasAnyMelodic;
  std::vector<bool> channelShared;
  std::size_t drumTrackCount = 0;
};

constexpr std::uint8_t kMidiDrumChannel = 9;  // zero-based; "channel 10" in every MIDI document
constexpr int kSf2DrumNoteFirst = 35;
constexpr int kSf2DrumNoteLast = 81;
constexpr double kPitchBendRangeSemitones = 24.0;
constexpr double kPitchBendRangeSixteenths = kPitchBendRangeSemitones * 16.0;

int computeDrumKitPreset(const config::InstrumentModel& model, int prog) {
  std::map<int, int> noteCounts;
  for (const auto& inst : model.instruments) {
    if (inst.kind != config::InstrumentKind::Drum) continue;
    const int note = model.drumNoteForProgram(inst.program);
    if (note < kSf2DrumNoteFirst || note > kSf2DrumNoteLast) continue;
    const int kitPreset = noteCounts[note]++;
    if (inst.program == prog) return kitPreset;
  }
  return 0;
}

ChannelPlan planChannels(const play::ExpandedTimeline& expanded,
                         const config::InstrumentModel& model) {
  ChannelPlan plan;
  const std::size_t n = expanded.tracks.size();
  plan.melodicChannel.assign(n, 0);
  plan.hasAnyDrum.assign(n, false);

  plan.hasAnyMelodic.assign(n, false);
  for (std::size_t t = 0; t < n; ++t) {
    bool currentlyDrum = false;
    for (const auto& e : expanded.tracks[t].events) {
      if (e.opcode == 0xA1 || e.opcode == 0xF2 || e.opcode == 0xF4) {
        const int prog = e.opcode == 0xF4 ? static_cast<int>(e.raw[0]) : e.operand;
        const auto* inst = model.instrumentForProgram(prog);
        currentlyDrum = (inst != nullptr && inst->kind == config::InstrumentKind::Drum);
      } else if (e.category == codec::akao::Category::Note) {
        if (currentlyDrum) {
          plan.hasAnyDrum[t] = true;
        } else {
          plan.hasAnyMelodic[t] = true;
        }
      }
    }
    if (plan.hasAnyDrum[t]) ++plan.drumTrackCount;
  }

  std::array<int, 16> channelUsers{};
  std::uint8_t next = 0;
  for (std::size_t t = 0; t < n; ++t) {
    if (!plan.hasAnyMelodic[t]) {
      plan.melodicChannel[t] = kMidiDrumChannel;
      continue;
    }
    if (next == kMidiDrumChannel) ++next;
    plan.melodicChannel[t] = next;
    ++channelUsers[next];
    if (next < 15) ++next;
  }
  plan.channelShared.assign(n, false);
  for (std::size_t t = 0; t < n; ++t) {
    const std::uint8_t ch = plan.melodicChannel[t];
    plan.channelShared[t] = (ch != kMidiDrumChannel && channelUsers[ch] > 1);
  }
  return plan;
}

void pushCC(std::vector<RawMidiEvent>& out, std::int32_t tick, std::uint8_t channel,
            std::uint8_t ccNum, int value) {
  RawMidiEvent cc;
  cc.tick = tick;
  cc.status = static_cast<std::uint8_t>(0xB0 | channel);
  cc.data1 = ccNum;
  cc.data2 = static_cast<std::uint8_t>(std::clamp(value, 0, 127));
  out.push_back(cc);
}

void pushPitchBend(std::vector<RawMidiEvent>& out, std::int32_t tick, std::uint8_t channel,
                   double offsetSixteenths) {
  const double norm = std::clamp(offsetSixteenths / kPitchBendRangeSixteenths, -1.0, 1.0);
  const int val = std::clamp(static_cast<int>(std::lround(8192.0 + norm * 8191.0)), 0, 16383);
  RawMidiEvent pb;
  pb.tick = tick;
  pb.status = static_cast<std::uint8_t>(0xE0 | channel);
  pb.data1 = static_cast<std::uint8_t>(val & 0x7F);
  pb.data2 = static_cast<std::uint8_t>((val >> 7) & 0x7F);
  out.push_back(pb);
}

int midiEventSortRank(std::uint8_t status) {
  if (status == 0xFF) return 0;
  const std::uint8_t type = status & 0xF0;
  if (type == 0x80) return 1;  // NoteOff before Program/Control/NoteOn at the same tick
  if (type == 0x90) return 3;  // NoteOn last
  return 2;                    // Control, Program Change, Pitch Bend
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

  const play::ExpandedTimeline expanded = play::buildExpandedTimeline(seq);
  const std::size_t numTracks = expanded.tracks.empty() ? 1 : expanded.tracks.size();
  const ChannelPlan channels = planChannels(expanded, model);
  const std::int32_t ppqn = seq.ppqn > 0 ? seq.ppqn : codec::akao::kPpqn;
  std::vector<std::uint8_t> fileBytes;

  // Prepare tick-ordered expanded events per track and count clamped melodic keys (after transpose).
  std::vector<std::vector<codec::akao::Event>> orderedTracks(numTracks);
  std::size_t clampedKeys = 0;
  for (std::size_t t = 0; t < expanded.tracks.size(); ++t) {
    orderedTracks[t] = expanded.tracks[t].events;
    if (!std::is_sorted(orderedTracks[t].begin(), orderedTracks[t].end(),
                        [](const auto& a, const auto& b) { return a.tick < b.tick; })) {
      std::stable_sort(orderedTracks[t].begin(), orderedTracks[t].end(),
                       [](const auto& a, const auto& b) { return a.tick < b.tick; });
    }
    bool currentlyDrum = false;
    int transposeSemis = 0;
    for (const auto& e : orderedTracks[t]) {
      if (e.opcode == 0xA1 || e.opcode == 0xF2 || e.opcode == 0xF4) {
        const int prog = e.opcode == 0xF4 ? static_cast<int>(e.raw[0]) : e.operand;
        const auto* inst = model.instrumentForProgram(prog);
        currentlyDrum = (inst != nullptr && inst->kind == config::InstrumentKind::Drum);
      } else if (e.opcode == 0xC0) {
        transposeSemis = static_cast<int>(static_cast<std::int8_t>(e.raw[0]));
      } else if (e.category == codec::akao::Category::Note && !currentlyDrum) {
        const int k = e.key + transposeSemis;
        if (k < 0 || k > 127) ++clampedKeys;
      }
    }
  }

  // Collect global Tempo (0xE8) and Time Signature (0xFD) meta events onto Track 0 (Format 1 standard).
  std::vector<RawMidiEvent> globalMetaEvents;
  for (std::size_t t = 0; t < expanded.tracks.size(); ++t) {
    for (const auto& e : orderedTracks[t]) {
      if (e.category == codec::akao::Category::Tempo && e.opcode == 0xE8) {
        const std::uint16_t period = static_cast<std::uint16_t>(e.raw[0] | (e.raw[1] << 8));
        const double bpm = akaoPeriodToBpm(period, ppqn);
        const std::uint32_t usPerBeat = static_cast<std::uint32_t>(std::lround(60000000.0 / bpm));
        RawMidiEvent tempo;
        tempo.tick = e.tick;
        tempo.status = 0xFF;
        tempo.data1 = 0x51;
        tempo.metaData = {
            static_cast<std::uint8_t>((usPerBeat >> 16) & 0xFF),
            static_cast<std::uint8_t>((usPerBeat >> 8) & 0xFF),
            static_cast<std::uint8_t>(usPerBeat & 0xFF)};
        globalMetaEvents.push_back(tempo);
      } else if (e.opcode == 0xFD && e.raw[1] > 0) {
        const std::uint8_t ticksPerBeat = e.raw[0] > 0 ? e.raw[0] : static_cast<std::uint8_t>(ppqn);
        const std::uint8_t numer = e.raw[1];
        std::uint8_t denomPow = 2;  // quarter note
        if (ticksPerBeat <= ppqn / 2) denomPow = 3;
        else if (ticksPerBeat >= ppqn * 2) denomPow = 1;
        RawMidiEvent ts;
        ts.tick = e.tick;
        ts.status = 0xFF;
        ts.data1 = 0x58;
        ts.metaData = {numer, denomPow, 24, 8};
        globalMetaEvents.push_back(ts);
      }
    }
  }

  // Header chunk: "MThd", size 6, format 1, numTracks, division = ppqn
  fileBytes.insert(fileBytes.end(), {'M', 'T', 'h', 'd'});
  writeU32BE(fileBytes, 6);
  writeU16BE(fileBytes, 1);
  writeU16BE(fileBytes, static_cast<std::uint16_t>(numTracks));
  writeU16BE(fileBytes, static_cast<std::uint16_t>(ppqn));

  for (std::size_t t = 0; t < numTracks; ++t) {
    std::vector<std::uint8_t> trackBytes;
    const std::uint8_t melodicCh =
        t < channels.melodicChannel.size() ? channels.melodicChannel[t] : static_cast<std::uint8_t>(t % 16);
    const bool channelShared = t < channels.channelShared.size() ? channels.channelShared[t] : false;
    const bool singleDrumTrack = (channels.drumTrackCount == 1);

    std::vector<RawMidiEvent> rawEvents;
    std::size_t lastNoteOffIndex = static_cast<std::size_t>(-1);

    if (t == 0) {
      if (clampedKeys > 0) {
        RawMidiEvent warning;
        warning.tick = 0;
        warning.status = 0xFF;
        warning.data1 = 0x01;
        const std::string text =
            "8Cetra: " + std::to_string(clampedKeys) +
            " note(s) were clamped into MIDI's 0..127 key range. A per-instrument transpose places the "
            "notation, so a part moved past the range is at the limit rather than where the transpose "
            "asked for.";
        warning.metaData.assign(text.begin(), text.end());
        rawEvents.push_back(warning);
      }
      rawEvents.insert(rawEvents.end(), globalMetaEvents.begin(), globalMetaEvents.end());
    }

    int activeDrumProgram = -1;
    int lastDrumKitPreset = -1;
    int currentMelodicBank = 0;
    int trackVol = 127;
    int trackExpr = 127;
    int trackPan = 64;
    int vibratoDepth = 0;
    int reverbDepthScaled = 64;
    bool reverbOn = false;
    bool slurActive = false;
    std::int32_t prevNoteEndTick = -1;
    int transposeSemis = 0;
    double transposeFracSixteenths = 0.0;
    double tuningSixteenths = 0.0;
    double pitchSlideSixteenths = 0.0;
    bool rpnBendRangeEmitted = false;
    bool pitchBendDirty = false;
    std::int32_t lastTrackPbTick = -1;

    auto ensurePitchBendRange = [&]() {
      if (rpnBendRangeEmitted || melodicCh == kMidiDrumChannel) return;
      rpnBendRangeEmitted = true;
      pushCC(rawEvents, 0, melodicCh, 101, 0);
      pushCC(rawEvents, 0, melodicCh, 100, 0);
      pushCC(rawEvents, 0, melodicCh, 6, static_cast<int>(kPitchBendRangeSemitones));
      pushCC(rawEvents, 0, melodicCh, 38, 0);
    };

    auto emitTrackPitchBend = [&](std::int32_t tick, std::uint8_t ch, double sixteenths) {
      if (ch == kMidiDrumChannel) return;
      ensurePitchBendRange();
      pushPitchBend(rawEvents, tick, ch, sixteenths);
      lastTrackPbTick = tick;
    };

    auto activeCcChannel = [&]() -> int {
      if (activeDrumProgram >= 0) {
        return singleDrumTrack ? static_cast<int>(kMidiDrumChannel) : -1;
      }
      return melodicCh == kMidiDrumChannel ? -1 : static_cast<int>(melodicCh);
    };

    for (const auto& e : orderedTracks[t]) {
      if (e.category == codec::akao::Category::Note && e.key >= 0) {
        const bool drum = activeDrumProgram >= 0;
        const std::uint8_t noteCh = drum ? kMidiDrumChannel : melodicCh;
        const std::int32_t hold = std::max<std::int32_t>(e.duration, 1);

        int vel = velocities ? velocities->get(static_cast<std::uint8_t>(t), e.offset) : 100;
        if (vel <= 0) vel = 100;
        if (drum && !singleDrumTrack) {
          const int level = (trackVol * trackExpr) / 127;
          vel = std::clamp((vel * level) / 127, 1, 127);
        }

        // Reset transient 0xA4 pitch slide on every note-on (matching player.cpp).
        pitchSlideSixteenths = 0.0;
        if (!drum && noteCh != kMidiDrumChannel &&
            (pitchBendDirty || (channelShared && lastTrackPbTick != e.tick))) {
          emitTrackPitchBend(e.tick, noteCh, transposeFracSixteenths + tuningSixteenths);
        }
        pitchBendDirty = false;

        // A KIT ROW WITH ITS OWN KEY MAP KEEPS THE NOTE'S KEY. Hub-first families (GC/Wii JAudio) project
        // each drum key as a one-key region on the kit row, and the sequence's notes carry those keys;
        // collapsing them through `drumNoteForProgram` sent every hit to the fallback note (39) and the
        // SF2's kit zones never answered. Rows without regions (one articulation per piece) keep the
        // row's own note.
        const config::Instrument* drumRow = drum && activeDrumProgram >= 0
                                                ? model.instrumentForProgram(activeDrumProgram)
                                                : nullptr;
        const int rawKey = drumRow != nullptr && !drumRow->regions.empty()
                               ? std::clamp(e.key + transposeSemis, 0, 127)
                               : (drum ? model.drumNoteForProgram(activeDrumProgram)
                                       : (e.key + transposeSemis));
        const std::uint8_t midiKey = static_cast<std::uint8_t>(std::clamp(rawKey, 0, 127));

        const bool slurred = slurActive && prevNoteEndTick >= e.tick;
        if (slurred && lastNoteOffIndex < rawEvents.size() && rawEvents[lastNoteOffIndex].data1 == midiKey) {
          // Same-pitch slur extends the sounding note without retriggering.
          rawEvents[lastNoteOffIndex].tick = std::max(rawEvents[lastNoteOffIndex].tick, e.tick + hold);
          prevNoteEndTick = e.tick + hold;
          continue;
        }

        RawMidiEvent noteOn;
        noteOn.tick = e.tick;
        noteOn.status = static_cast<std::uint8_t>(0x90 | noteCh);
        noteOn.data1 = midiKey;
        noteOn.data2 = static_cast<std::uint8_t>(std::clamp(vel, 1, 127));
        rawEvents.push_back(noteOn);

        RawMidiEvent noteOff;
        noteOff.tick = e.tick + hold;
        noteOff.status = static_cast<std::uint8_t>(0x80 | noteCh);
        noteOff.data1 = midiKey;
        noteOff.data2 = 0;
        lastNoteOffIndex = rawEvents.size();
        rawEvents.push_back(noteOff);
        prevNoteEndTick = e.tick + hold;
      } else if (e.category == codec::akao::Category::Tie && lastNoteOffIndex < rawEvents.size()) {
        const std::int32_t newEnd = e.tick + std::max<std::int32_t>(e.deltaTime, 0);
        rawEvents[lastNoteOffIndex].tick = std::max(rawEvents[lastNoteOffIndex].tick, newEnd);
        prevNoteEndTick = std::max(prevNoteEndTick, newEnd);
      } else if (e.category == codec::akao::Category::Control) {
        if (e.opcode == 0xA1 || e.opcode == 0xF2 || e.opcode == 0xF4) {
          const int prog = e.opcode == 0xF4 ? static_cast<int>(e.raw[0]) : e.operand;
          const auto* row = model.instrumentForProgram(prog);
          const bool rowIsDrum = row != nullptr && row->kind == config::InstrumentKind::Drum;

          if (rowIsDrum) {
            if (activeDrumProgram < 0 && melodicCh != kMidiDrumChannel) {
              pitchSlideSixteenths = 0.0;
              if (pitchBendDirty || channelShared) {
                emitTrackPitchBend(e.tick, melodicCh,
                                   channelShared ? 0.0 : (transposeFracSixteenths + tuningSixteenths));
                pitchBendDirty = false;
              }
              if (channelShared && currentMelodicBank != 0) {
                pushCC(rawEvents, e.tick, melodicCh, 0, 0);
                currentMelodicBank = 0;
              }
            }
            activeDrumProgram = prog;
            const int kitPreset = computeDrumKitPreset(model, prog);
            if (kitPreset != lastDrumKitPreset) {
              RawMidiEvent pc;
              pc.tick = e.tick;
              pc.status = static_cast<std::uint8_t>(0xC0 | kMidiDrumChannel);
              pc.data1 = static_cast<std::uint8_t>(std::clamp(kitPreset, 0, 127));
              pc.data2 = 0;
              rawEvents.push_back(pc);
              lastDrumKitPreset = kitPreset;
            }
          } else {
            activeDrumProgram = -1;
            int gmPatch = prog % 128;
            int gmBank = 0;
            if (const auto* inst = row) {
              if (inst->generalMidiPatch >= 0 && inst->generalMidiPatch <= 127) {
                gmPatch = inst->generalMidiPatch;
              }
              gmBank = std::clamp(inst->generalMidiBank, 0, 127);
            } else if (const auto* s = model.sampleById(prog)) {
              if (s->generalMidiPatch >= 0 && s->generalMidiPatch <= 127) {
                gmPatch = s->generalMidiPatch;
              }
              gmBank = std::clamp(s->generalMidiBank, 0, 127);
            }
            if (melodicCh != kMidiDrumChannel) {
              if (gmBank != currentMelodicBank || channelShared) {
                pushCC(rawEvents, e.tick, melodicCh, 0, gmBank);
                currentMelodicBank = gmBank;
              }
              RawMidiEvent pc;
              pc.tick = e.tick;
              pc.status = static_cast<std::uint8_t>(0xC0 | melodicCh);
              pc.data1 = static_cast<std::uint8_t>(gmPatch & 0x7F);
              pc.data2 = 0;
              rawEvents.push_back(pc);
            }
          }
        } else if (e.opcode == 0xED) {
          activeDrumProgram = -1;
          pitchSlideSixteenths = 0.0;
          pitchBendDirty = false;
        } else if (e.opcode == 0xA3) {
          trackVol = std::clamp<int>(e.operand, 0, 127);
          if (const int ch = activeCcChannel(); ch >= 0) {
            pushCC(rawEvents, e.tick, static_cast<std::uint8_t>(ch), 7, trackVol);
          }
        } else if (e.opcode == 0xA8) {
          trackExpr = std::clamp<int>(e.operand, 0, 127);
          if (const int ch = activeCcChannel(); ch >= 0) {
            pushCC(rawEvents, e.tick, static_cast<std::uint8_t>(ch), 11, trackExpr);
          }
        } else if (e.opcode == 0xA9 || e.opcode == 0xAB) {
          const int length = e.raw[0] == 0 ? 256 : static_cast<int>(e.raw[0]);
          const int target = static_cast<int>(e.raw[1] & 0x7F);
          const bool isPan = (e.opcode == 0xAB);
          const int start = isPan ? trackPan : trackExpr;
          const int steps = std::clamp(length, 1, 64);
          if (const int ch = activeCcChannel(); ch >= 0) {
            for (int s = 1; s <= steps; ++s) {
              const int val = start + (target - start) * s / steps;
              const std::int32_t tick = e.tick + (length * s) / steps;
              pushCC(rawEvents, tick, static_cast<std::uint8_t>(ch), isPan ? 10 : 11, val);
            }
          }
          if (isPan) trackPan = target;
          else trackExpr = target;
        } else if (e.opcode == 0xAA) {
          trackPan = std::clamp<int>(e.operand, 0, 127);
          if (const int ch = activeCcChannel(); ch >= 0) {
            pushCC(rawEvents, e.tick, static_cast<std::uint8_t>(ch), 10, trackPan);
          }
        } else if (e.opcode == 0xB5) {
          vibratoDepth = std::clamp<int>(e.raw[0], 0, 127);
          if (const int ch = activeCcChannel(); ch >= 0) {
            pushCC(rawEvents, e.tick, static_cast<std::uint8_t>(ch), 1, vibratoDepth);
          }
        } else if (e.opcode == 0xB6) {
          vibratoDepth = 0;
          if (const int ch = activeCcChannel(); ch >= 0) {
            pushCC(rawEvents, e.tick, static_cast<std::uint8_t>(ch), 1, 0);
          }
        } else if (e.opcode == 0xDD) {
          const int length = e.raw[0] == 0 ? 256 : static_cast<int>(e.raw[0]);
          const int target = static_cast<int>(e.raw[1] & 0x7F);
          const int steps = std::clamp(length, 1, 64);
          if (const int ch = activeCcChannel(); ch >= 0) {
            for (int s = 1; s <= steps; ++s) {
              const int val = vibratoDepth + (target - vibratoDepth) * s / steps;
              const std::int32_t tick = e.tick + (length * s) / steps;
              pushCC(rawEvents, tick, static_cast<std::uint8_t>(ch), 1, val);
            }
          }
          vibratoDepth = target;
        } else if (e.opcode == 0xCC || e.opcode == 0xCD) {
          slurActive = (e.opcode == 0xCC);
          if (const int ch = activeCcChannel(); ch >= 0) {
            pushCC(rawEvents, e.tick, static_cast<std::uint8_t>(ch), 68, slurActive ? 127 : 0);
          }
        } else if (e.opcode == 0xDA || e.opcode == 0xDB) {
          const bool on = (e.opcode == 0xDA);
          if (const int ch = activeCcChannel(); ch >= 0) {
            pushCC(rawEvents, e.tick, static_cast<std::uint8_t>(ch), 65, on ? 127 : 0);
            if (on) {
              const int speed = e.raw[0] == 0 ? 127 : std::clamp<int>(e.raw[0], 1, 127);
              pushCC(rawEvents, e.tick, static_cast<std::uint8_t>(ch), 5, speed);
            }
          }
        } else if (e.opcode == codec::akao::kSustainPedalOpcode) {
          if (const int ch = activeCcChannel(); ch >= 0) {
            pushCC(rawEvents, e.tick, static_cast<std::uint8_t>(ch), 64, e.operand != 0 ? 127 : 0);
          }
        } else if (e.opcode == 0xC2 || e.opcode == 0xC3 || e.opcode == 0xEA) {
          if (e.opcode == 0xC2) reverbOn = true;
          else if (e.opcode == 0xC3) reverbOn = false;
          else {
            const int raw16 = static_cast<int>(e.raw[0] | (e.raw[1] << 8));
            reverbDepthScaled = std::clamp((raw16 * 127) / 32767, 0, 127);
          }
          if (const int ch = activeCcChannel(); ch >= 0) {
            pushCC(rawEvents, e.tick, static_cast<std::uint8_t>(ch), 91, reverbOn ? reverbDepthScaled : 0);
          }
        } else if (e.opcode == 0xC0) {
          transposeSemis = static_cast<int>(static_cast<std::int8_t>(e.raw[0]));
          transposeFracSixteenths =
              e.operandBytes >= 2 ? static_cast<double>(e.raw[1] & 0x0F) : 0.0;
          pitchSlideSixteenths = 0.0;
          pitchBendDirty = false;
          if (activeDrumProgram < 0 && melodicCh != kMidiDrumChannel &&
              (transposeFracSixteenths != 0.0 || rpnBendRangeEmitted || channelShared)) {
            emitTrackPitchBend(e.tick, melodicCh, transposeFracSixteenths + tuningSixteenths);
          }
        } else if (e.opcode == 0xD8) {
          const int raw = static_cast<int>(static_cast<std::int8_t>(e.raw[0]));
          tuningSixteenths = (static_cast<double>(raw) / 128.0) * 12.0 * 16.0;
          if (activeDrumProgram < 0 && melodicCh != kMidiDrumChannel) {
            emitTrackPitchBend(e.tick, melodicCh,
                               pitchSlideSixteenths + transposeFracSixteenths + tuningSixteenths);
          }
        } else if (e.opcode == 0xA4) {
          if (activeDrumProgram < 0 && melodicCh != kMidiDrumChannel) {
            const int length = e.raw[0] == 0 ? 256 : static_cast<int>(e.raw[0]);
            const int semitones = static_cast<int>(static_cast<std::int8_t>(e.raw[1]));
            const double start = pitchSlideSixteenths;
            const double target = start + static_cast<double>(semitones) * 16.0;
            const int steps = std::clamp(length, 1, 64);
            ensurePitchBendRange();
            for (int s = 1; s <= steps; ++s) {
              const double val = start + (target - start) * static_cast<double>(s) / static_cast<double>(steps);
              const std::int32_t tick = e.tick + (length * s) / steps;
              pushPitchBend(rawEvents, tick, melodicCh, val + transposeFracSixteenths + tuningSixteenths);
              lastTrackPbTick = tick;
            }
            pitchSlideSixteenths = target;
            pitchBendDirty = true;
          }
        }
      }
    }

    if (pitchBendDirty && melodicCh != kMidiDrumChannel) {
      std::int32_t endResetTick = 0;
      for (const auto& ev : rawEvents) {
        if (ev.tick > endResetTick) endResetTick = ev.tick;
      }
      emitTrackPitchBend(endResetTick, melodicCh,
                         channelShared ? 0.0 : (transposeFracSixteenths + tuningSixteenths));
      pitchBendDirty = false;
      pitchSlideSixteenths = 0.0;
    }

    std::stable_sort(rawEvents.begin(), rawEvents.end(), [](const RawMidiEvent& a, const RawMidiEvent& b) {
      if (a.tick != b.tick) return a.tick < b.tick;
      return midiEventSortRank(a.status) < midiEventSortRank(b.status);
    });

    std::int32_t currentTick = 0;
    for (const auto& ev : rawEvents) {
      std::uint32_t delta = static_cast<std::uint32_t>(std::max<std::int32_t>(ev.tick - currentTick, 0));
      writeVLQ(trackBytes, delta);
      if (ev.tick > currentTick) currentTick = ev.tick;

      if (ev.status == 0xFF) {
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
                std::string* error,
                edit::NoteVelocities* velocities,
                std::vector<std::string>* report) {
  // docs/143: the conversion lives in midi_import.cpp (the target-aware pipeline). This overload is the
  // merged-default compatibility shim: no target, no analysis, today's byte-for-byte behaviour.
  return importMidi(path, outSeq, model, MidiImportOptions{}, error, velocities, report, nullptr);
}

bool importMidi(const std::string& path,
                codec::akao::Sequence& outSeq,
                const config::InstrumentModel& model,
                const MidiImportOptions& options,
                std::string* error,
                edit::NoteVelocities* velocities,
                std::vector<std::string>* report,
                std::vector<std::string>* applied) {
  MidiImportResult result;
  if (!importMidiFile(path, model, options, result, error)) return false;
  outSeq = std::move(result.sequence);
  if (velocities != nullptr) *velocities = std::move(result.velocities);
  if (report != nullptr) *report = std::move(result.report);
  if (applied != nullptr) *applied = std::move(result.applied);
  return true;
}

}  // namespace akseq::midi
