// Akao Sequencer — the MIDI import ANALYSIS pass (docs/153 §153.2).
//
// What this is FOR. The import modal has to show the user what the file actually contains before asking
// what to do with it: which channels sound, which instruments they resolve to, how much modulation is in
// there and whether the file sets its own pitch/modulation calibration (RPN 0/5, RPN 1/2, GM2 NRPN), what
// the tempo/meter/marker maps are, where a whole-song loop is declared, and which features have no
// representation at all. Conversion then runs from the same parse (midi_smf.h), so the report the user
// approved and the bytes written cannot come from two different readings of the file.
//
// Everything here is derived from the parsed events — no file I/O beyond the shared parser, no model
// mutation, deterministic line order.

#include "akseq/midi/midi_import.h"

#include "akseq/config/target_effects.h"

#include "akseq/midi/midi_modulation.h"
#include "akseq/midi/midi_pitch.h"

#include "midi_smf.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <sstream>
#include <utility>
#include <string>
#include <string_view>
#include <vector>

namespace akseq::midi {
namespace {

using detail::EvKind;
using detail::ParsedFile;
using detail::RawEvent;

constexpr int kChannels = 16;

std::string normalizedText(std::string_view text) {
  std::string out;
  out.reserve(text.size());
  for (const char c : text) {
    const auto uc = static_cast<unsigned char>(c);
    if (std::isalnum(uc) != 0) out.push_back(static_cast<char>(std::tolower(uc)));
  }
  return out;
}

bool isLoopStartText(std::string_view text) {
  const std::string normalized = normalizedText(text);
  return normalized == "loopstart" || normalized == "loopbegin" || normalized == "loopstartpoint";
}

bool isLoopEndText(std::string_view text) {
  const std::string normalized = normalizedText(text);
  return normalized == "loopend" || normalized == "loopfinish" || normalized == "loopendpoint";
}

bool sysexIsReset(const std::vector<std::uint8_t>& bytes) {
  // GM reset: F0 7E <dev> 09 01 F7. GS reset: F0 41 <dev> 42 12 40 00 7F 00 41 F7.
  // XG reset: F0 43 <dev> 4C 00 00 7E 00 F7. The device byte is ignored (7F is "all devices"; a file may
  // name a channel). The framing bytes are already stripped by the parser, so compare windowed payloads.
  if (bytes.size() >= 4 && bytes[0] == 0x7E && bytes[2] == 0x09 && bytes[3] == 0x01) return true;
  if (bytes.size() >= 10 && bytes[0] == 0x41 && bytes[3] == 0x42 && bytes[4] == 0x12 &&
      bytes[5] == 0x40 && bytes[6] == 0x00 && bytes[7] == 0x7F && bytes[8] == 0x00) {
    return true;
  }
  if (bytes.size() >= 8 && bytes[0] == 0x43 && bytes[3] == 0x4C && bytes[4] == 0x00 &&
      bytes[5] == 0x00 && bytes[6] == 0x7E) {
    return true;
  }
  return false;
}

// One channel's running MIDI state, the way the file sets it. The analysis reports the END state plus the
// extremes; per-event state changes mid-song are the conversion's business (docs/153 §153.4 requires the
// calibration to be read as a timeline, which the converter does at event time).
struct ChannelState {
  int notes = 0;
  // Sounding spans: note-ons waiting for their note-off, for the peak-voices measurement.
  std::vector<std::pair<int, std::int32_t>> sounding;
  int peakNotes = 0;
  // Completed sounding spans and the CC 1 stream, for the modulation detector (docs/153 §153.3).
  std::vector<MidiNoteSpan> spans;
  std::vector<MidiCcPoint> cc1;
  // The pitch-bend stream, for the slide-gesture detector (docs/153 §153.3).
  std::vector<MidiBendPoint> bends;
  int programChanges = 0;
  int bankMsb = 0;
  int bankLsb = 0;
  int program = -1;
  int bendEvents = 0;
  int bendMin = 8192;
  int bendMax = 8192;
  int bendLast = 8192;
  int rpnMsb = -1;
  int rpnLsb = -1;
  int rpnValue = -1;
  int nrpnMsb = -1;
  int nrpnLsb = -1;
  int nrpnValue = -1;
  int dataMsb = 0;
  int dataLsb = 0;
  // WHICH PARAMETER SPACE DATA ENTRY (CC 6/38) CURRENTLY TARGETS. MIDI's data entry applies to the RPN or
  // the NRPN selected LAST, and selecting one does not clear the other's selection. Without this flag a
  // file that sets GM2 NRPN 0x0109 after an RPN would write that NRPN's data into the RPN's value (a
  // measured test failure: the fine-tune value disappeared when a later NRPN data entry overwrote it).
  bool dataEntryIsNrpn = false;
  int bendSemitones = 2;
  int modulationDepthCents = 50;
  int fineTuneCents = 0;
  int coarseTuneSemitones = 0;
  int sustainEvents = 0;
  int channelPressureEvents = 0;
  int polyPressureEvents = 0;
  int modulationEvents = 0;
  int nrpnVibratoRate = -1;
  int nrpnVibratoDepth = -1;
  int nrpnVibratoDelay = -1;
  int ccCounts[128] = {};
};

bool channelIsActive(const ChannelState& state) {
  return state.notes > 0 || state.programChanges > 0 || state.bendEvents > 0 ||
         state.modulationEvents > 0 || state.sustainEvents > 0 || state.ccCounts[7] > 0 ||
         state.ccCounts[10] > 0 || state.ccCounts[11] > 0 || state.channelPressureEvents > 0 ||
         state.polyPressureEvents > 0 || state.program >= 0;
}

void applySelectedRpn(ChannelState& state) {
  if (state.rpnMsb < 0 || state.rpnLsb < 0) {
    state.rpnValue = -1;
    return;
  }
  const int combined = (state.rpnMsb << 7) | state.rpnLsb;
  state.rpnValue = combined == ((0x7F << 7) | 0x7F) ? -1 : combined;
}

void applySelectedNrpn(ChannelState& state) {
  if (state.nrpnMsb < 0 || state.nrpnLsb < 0) {
    state.nrpnValue = -1;
    return;
  }
  const int combined = (state.nrpnMsb << 7) | state.nrpnLsb;
  state.nrpnValue = combined == ((0x7F << 7) | 0x7F) ? -1 : combined;
}

void applyDataEntry(ChannelState& state, int value14) {
  if (state.dataEntryIsNrpn) {
    // GM2 NRPN vibrato parameters (MSB 0x01; LSB 0x08 rate / 0x09 depth / 0x0A delay).
    if (state.nrpnValue == (0x01 << 7 | 0x08)) {
      state.nrpnVibratoRate = value14;
    } else if (state.nrpnValue == (0x01 << 7 | 0x09)) {
      state.nrpnVibratoDepth = value14;
    } else if (state.nrpnValue == (0x01 << 7 | 0x0A)) {
      state.nrpnVibratoDelay = value14;
    }
    return;
  }
  if (state.rpnValue == 0) {
    // RPN 0 bend range: MSB = whole semitones, LSB = cents/100 (docs/143 §2).
    state.bendSemitones =
        std::clamp(static_cast<int>(state.dataMsb) + static_cast<int>(state.dataLsb) / 100, 0, 24);
  } else if (state.rpnValue == 1) {
    // RPN 1 fine tuning: 14-bit, 8192 = centre, ~100 cents over the half range.
    state.fineTuneCents = std::clamp((value14 - 8192) * 100 / 8192, -100, 100);
  } else if (state.rpnValue == 2) {
    // RPN 2 coarse tuning: 14-bit, 8192 = centre, one semitone per 128 steps.
    state.coarseTuneSemitones = (value14 - 8192) / 128;
  } else if (state.rpnValue == 5) {
    // RPN 5 modulation depth range: MSB = semitones, LSB = cents (GM2 default 0 st + 50 c).
    state.modulationDepthCents =
        std::clamp(static_cast<int>(state.dataMsb) * 100 + static_cast<int>(state.dataLsb), 0, 1200);
  }
}

int dataEntryValue(const ChannelState& state) { return (state.dataMsb << 7) | state.dataLsb; }

double bpmOf(const detail::TempoChange& change) {
  if (change.usPerBeat == 0) return 120.0;
  return 60000000.0 / static_cast<double>(change.usPerBeat);
}

std::string joinNames(const std::vector<std::string>& names) {
  std::ostringstream out;
  for (std::size_t i = 0; i < names.size(); ++i) {
    if (i != 0) out << ", ";
    out << names[i];
  }
  return out.str();
}

}  // namespace

bool analyzeMidiFile(const std::string& path, const config::InstrumentModel& model,
                     const std::string& targetDriverId, MidiAnalysis& out, std::string* error) {
  ParsedFile parsed;
  if (!detail::loadAndParseMidiFile(path, parsed, error)) return false;

  out = MidiAnalysis{};
  out.songName = parsed.songName;
  out.format = parsed.format;
  out.division = parsed.division;
  out.declaredTracks = parsed.declaredTracks;
  out.foundTracks = parsed.foundTracks;

  std::array<ChannelState, kChannels> channels{};

  std::int32_t lastTick = 0;
  for (const RawEvent& event : parsed.events) {
    lastTick = std::max(lastTick, event.tick);
    ChannelState& state = channels[static_cast<std::size_t>(event.ch)];
    switch (event.kind) {
      case EvKind::NoteOn:
        ++state.notes;
        ++out.noteCount;
        state.sounding.emplace_back(static_cast<int>(event.a), event.tick);
        state.peakNotes = std::max(state.peakNotes, static_cast<int>(state.sounding.size()));
        break;
      case EvKind::NoteOff: {
        // Close the earliest matching note-on, the same pairing law the converter uses. The completed span
        // feeds the modulation detector (docs/153 §153.3): an onset can only be "late" relative to a note
        // that actually sounds.
        auto match = std::find_if(state.sounding.begin(), state.sounding.end(),
                                  [&event](const std::pair<int, std::int32_t>& note) {
                                    return note.first == static_cast<int>(event.a);
                                  });
        if (match != state.sounding.end()) {
          state.spans.emplace_back(match->second, event.tick);
          state.sounding.erase(match);
        }
        break;
      }
      case EvKind::Program:
        ++state.programChanges;
        state.program = event.a;
        break;
      case EvKind::Bend:
        ++state.bendEvents;
        state.bendLast = static_cast<int>(event.a) | (static_cast<int>(event.b) << 7);
        state.bendMin = std::min(state.bendMin, state.bendLast);
        state.bendMax = std::max(state.bendMax, state.bendLast);
        state.bends.push_back(MidiBendPoint{
            event.tick,
            (static_cast<double>(state.bendLast) - 8192.0) / 8192.0 * state.bendSemitones * 100.0});
        break;
      case EvKind::ChannelPressure:
        ++state.channelPressureEvents;
        break;
      case EvKind::PolyPressure:
        ++state.polyPressureEvents;
        break;
      case EvKind::Control: {
        const std::uint8_t cc = event.a;
        if (cc < 128) ++state.ccCounts[cc];
        switch (cc) {
          case 0: state.bankMsb = event.b; break;
          case 32: state.bankLsb = event.b; break;
          case 1:
            ++state.modulationEvents;
            state.cc1.push_back(MidiCcPoint{event.tick, static_cast<int>(event.b)});
            break;
          case 6:
            state.dataMsb = event.b;
            applyDataEntry(state, dataEntryValue(state));
            break;
          case 38:
            state.dataLsb = event.b;
            applyDataEntry(state, dataEntryValue(state));
            break;
          case 64:
            if (event.b >= 64) ++state.sustainEvents;
            break;
          case 98:
            state.nrpnLsb = event.b;
            state.dataEntryIsNrpn = true;
            applySelectedNrpn(state);
            break;
          case 99:
            state.nrpnMsb = event.b;
            state.dataEntryIsNrpn = true;
            applySelectedNrpn(state);
            break;
          case 100:
            state.rpnLsb = event.b;
            state.dataEntryIsNrpn = false;
            applySelectedRpn(state);
            break;
          case 101:
            state.rpnMsb = event.b;
            state.dataEntryIsNrpn = false;
            applySelectedRpn(state);
            break;
          default:
            break;
        }
        break;
      }
    }
  }
  out.lastTick = lastTick;
  // Notes the file never closed still have a span up to the last event: the detector should see them.
  for (ChannelState& state : channels) {
    for (const auto& note : state.sounding) {
      state.spans.emplace_back(note.second, lastTick);
    }
    std::sort(state.spans.begin(), state.spans.end(),
              [](const MidiNoteSpan& a, const MidiNoteSpan& b) { return a.startTick < b.startTick; });
  }

  // ---- per-channel report --------------------------------------------------------------------
  for (int ch = 0; ch < kChannels; ++ch) {
    const ChannelState& state = channels[static_cast<std::size_t>(ch)];
    if (!channelIsActive(state)) continue;
    MidiChannelAnalysis channel;
    channel.channel = ch;
    channel.notes = state.notes;
    channel.peakNotes = state.peakNotes;
    out.peakNotes = std::max(out.peakNotes, state.peakNotes);
    channel.programChanges = state.programChanges;
    channel.bankMsb = state.bankMsb;
    channel.bankLsb = state.bankLsb;
    channel.bendEvents = state.bendEvents;
    channel.bendMin = state.bendMin;
    channel.bendMax = state.bendMax;
    channel.bendLast = state.bendLast;
    channel.bendSemitones = state.bendSemitones;
    channel.modulationDepthCents = state.modulationDepthCents;
    channel.fineTuneCents = state.fineTuneCents;
    channel.coarseTuneSemitones = state.coarseTuneSemitones;
    channel.sustainEvents = state.sustainEvents;
    channel.channelPressureEvents = state.channelPressureEvents;
    channel.polyPressureEvents = state.polyPressureEvents;
    channel.modulationEvents = state.modulationEvents;
    channel.nrpnVibratoRate = state.nrpnVibratoRate;
    channel.nrpnVibratoDepth = state.nrpnVibratoDepth;
    channel.nrpnVibratoDelay = state.nrpnVibratoDelay;
    // CC 1 modulation shape (docs/153 §153.3). The tick->seconds factor comes from the file's first tempo
    // only; it is a rate ESTIMATE for the report and the target operand, not a playback time.
    if (!state.cc1.empty()) {
      const double bpm = parsed.tempos.empty()
                             ? 120.0
                             : 60000000.0 / static_cast<double>(parsed.tempos.front().usPerBeat);
      const double secondsPerTick = 60.0 / (std::max(bpm, 1.0) * 48.0);
      const MidiVibratoDetection detection =
          detectMidiVibrato(state.cc1, state.spans, secondsPerTick, channel.modulationDepthCents);
      channel.vibratoDetected = detection.detected;
      channel.vibratoConstant = detection.constant;
      channel.vibratoDelayTicks = detection.delayTicks;
      channel.vibratoDelaySpread = detection.delaySpread;
      channel.vibratoRateHz = detection.rateHz;
      channel.vibratoDepthCents = detection.depthCents;
      channel.vibratoRampCount = detection.rampCount;
    }
    // Pitch slide gestures (docs/153 §153.3), with the detector's default thresholds.
    channel.pitchSlideCount = static_cast<int>(
        detectPitchGestures(state.bends, 2, 1).size());
    for (int cc = 0; cc < 128; ++cc) channel.ccCounts[cc] = state.ccCounts[cc];
    if (state.program >= 0) {
      // Resolve through the instrument definitions' GM settings, the same law the importer uses (§153.3).
      const config::Instrument* instrument = model.instrumentForGm(state.bankMsb, state.program);
      if (instrument != nullptr) {
        channel.program = instrument->program;
        channel.programName = instrument->name;
        channel.programResolved = true;
      } else {
        channel.program = state.program;
      }
    }
    out.channels.push_back(std::move(channel));
    ++out.activeChannels;
  }

  // ---- tempo / meter maps (sorted: tempo events arrive track by track) -----------------------
  std::vector<detail::TempoChange> tempos = parsed.tempos;
  std::stable_sort(tempos.begin(), tempos.end(),
                   [](const detail::TempoChange& a, const detail::TempoChange& b) {
                     return a.tick < b.tick;
                   });
  double lastBpm = -1.0;
  for (const detail::TempoChange& change : tempos) {
    const double bpm = bpmOf(change);
    if (std::fabs(bpm - lastBpm) < 0.0001) continue;  // redundant repeats of the same tempo
    out.tempoChanges.push_back(MidiTempoPoint{change.tick, bpm});
    lastBpm = bpm;
  }
  std::vector<detail::MeterChange> meters = parsed.meters;
  std::stable_sort(meters.begin(), meters.end(),
                   [](const detail::MeterChange& a, const detail::MeterChange& b) {
                     return a.tick < b.tick;
                   });
  for (const detail::MeterChange& meter : meters) {
    out.meterChanges.push_back(MidiMeterPoint{meter.tick, meter.numerator, meter.denominator});
  }

  // ---- texts and loop points ------------------------------------------------------------------
  for (const detail::MidiMetaText& text : parsed.texts) {
    out.texts.push_back(MidiTextItem{text.tick, text.type, text.text});
  }
  {
    bool foundStart = false;
    bool foundEnd = false;
    std::int32_t startTick = 0;
    std::int32_t endTick = 0;
    for (const MidiTextItem& text : out.texts) {
      if (isLoopStartText(text.text)) {
        foundStart = true;
        startTick = text.tick;
      } else if (isLoopEndText(text.text)) {
        foundEnd = true;
        endTick = text.tick;
      }
    }
    if (foundStart) {
      out.loopPoints.push_back(MidiLoopPoint{
          startTick, foundEnd ? endTick : lastTick,
          foundEnd ? "marker" : "marker (open end)"});
    }
  }
  // RPG Maker's CC 111 loop start (loop end = end of song) and EMIDI's CC 116/117 pair. These are read
  // from the event stream directly rather than from per-channel counts so their TICKS are known.
  {
    bool cc111Found = false;
    std::int32_t cc111Start = 0;
    bool cc116Found = false;
    std::int32_t cc116Start = 0;
    bool cc117Found = false;
    std::int32_t cc117End = 0;
    for (const RawEvent& event : parsed.events) {
      if (event.kind != EvKind::Control) continue;
      if (event.a == 111) {
        if (!cc111Found) cc111Start = event.tick;
        cc111Found = true;
      } else if (event.a == 116) {
        if (!cc116Found) cc116Start = event.tick;
        cc116Found = true;
      } else if (event.a == 117) {
        if (!cc117Found) cc117End = event.tick;
        cc117Found = true;
      }
    }
    if (cc111Found) {
      out.loopPoints.push_back(MidiLoopPoint{cc111Start, lastTick, "cc111"});
    }
    if (cc116Found) {
      out.loopPoints.push_back(MidiLoopPoint{cc116Start, cc117Found ? cc117End : lastTick, "cc116"});
    }
  }

  // ---- estimate the duration from the tempo map ----------------------------------------------
  if (lastTick > 0) {
    double seconds = 0.0;
    double bpm = 120.0;
    std::int32_t previousTick = 0;
    constexpr double kTicksPerQuarter = 48.0;  // the parser rescales every tick to the model's 48 PPQN
    for (const MidiTempoPoint& point : out.tempoChanges) {
      if (point.tick > lastTick) break;
      const std::int32_t span = point.tick - previousTick;
      if (span > 0) seconds += (static_cast<double>(span) / kTicksPerQuarter) * 60.0 / bpm;
      previousTick = point.tick;
      bpm = point.bpm;
    }
    seconds += (static_cast<double>(lastTick - previousTick) / kTicksPerQuarter) * 60.0 / bpm;
    out.estimatedSeconds = seconds;
  }

  // ---- the dropped-feature ledger ------------------------------------------------------------
  int channelPressure = 0;
  int polyPressure = 0;
  for (const MidiChannelAnalysis& channel : out.channels) {
    channelPressure += channel.channelPressureEvents;
    polyPressure += channel.polyPressureEvents;
  }
  if (channelPressure > 0) {
    out.dropped.push_back(MidiDroppedFeature{
        "channel pressure (aftertouch)", channelPressure,
        "no AKAO representation; the modal can map it to expression or vibrato depth (docs/153 §153.3)"});
  }
  if (polyPressure > 0) {
    out.dropped.push_back(MidiDroppedFeature{
        "polyphonic aftertouch", polyPressure, "no AKAO representation and no per-note route"});
  }
  if (parsed.keySignatureCount > 0) {
    out.dropped.push_back(MidiDroppedFeature{
        "key signature meta events", parsed.keySignatureCount, "not modelled (docs/149 §4.3)"});
  }
  if (parsed.smpteOffsetCount > 0) {
    out.dropped.push_back(MidiDroppedFeature{
        "SMPTE offset meta events", parsed.smpteOffsetCount,
        "SMPTE division is rejected; the offset has no model field"});
  }
  if (parsed.sequencerSpecificCount > 0) {
    out.dropped.push_back(MidiDroppedFeature{
        "sequencer-specific meta events", parsed.sequencerSpecificCount, "not interpreted"});
  }
  if (parsed.unknownMetaCount > 0) {
    out.dropped.push_back(MidiDroppedFeature{
        "unrecognised meta events", parsed.unknownMetaCount, "not interpreted"});
  }
  int resets = 0;
  int unrecognisedSysex = 0;
  for (const detail::SysexEvent& sysex : parsed.sysex) {
    if (sysexIsReset(sysex.bytes)) {
      ++resets;
    } else {
      ++unrecognisedSysex;
    }
  }
  if (resets > 0) {
    out.dropped.push_back(MidiDroppedFeature{
        "GM/GS/XG reset SysEx", resets,
        "channel state resets are honoured by the importer; the SysEx itself is not carried"});
  }
  if (unrecognisedSysex > 0) {
    out.dropped.push_back(MidiDroppedFeature{
        "unrecognised SysEx", unrecognisedSysex, "not interpreted and not carried (no SysEx model)"});
  }

  // ---- the deterministic report lines --------------------------------------------------------
  {
    std::ostringstream line;
    line << "format " << out.format << ", " << out.division << " ticks per quarter, "
         << out.declaredTracks << " declared track(s), " << out.foundTracks << " MTrk chunk(s), "
         << out.activeChannels << " active channel(s), " << out.noteCount << " note(s)";
    out.lines.push_back(line.str());
  }
  {
    std::ostringstream line;
    line << "tempo changes: " << out.tempoChanges.size() << ", meter changes: " << out.meterChanges.size()
         << ", text/marker events: " << out.texts.size() << ", estimated length: "
         << static_cast<int>(std::lround(out.estimatedSeconds)) << " s";
    out.lines.push_back(line.str());
  }
  {
    std::ostringstream line;
    line << "peak simultaneous notes: " << out.peakNotes;
    for (const MidiChannelAnalysis& channel : out.channels) {
      if (channel.peakNotes > 1) line << ", channel " << channel.channel << " peaks at " << channel.peakNotes;
    }
    out.lines.push_back(line.str());
  }
  for (const MidiLoopPoint& loop : out.loopPoints) {
    std::ostringstream line;
    line << "loop point (" << loop.kind << "): ticks " << loop.startTick << ".." << loop.endTick;
    out.lines.push_back(line.str());
  }
  for (const MidiChannelAnalysis& channel : out.channels) {
    std::ostringstream line;
    line << "channel " << channel.channel << ": " << channel.notes << " note(s)";
    if (channel.program >= 0) {
      line << ", program " << channel.program;
      if (channel.programResolved) line << " (" << channel.programName << ")";
    }
    if (channel.bendEvents > 0) line << ", " << channel.bendEvents << " bend event(s)";
    if (channel.modulationEvents > 0) line << ", " << channel.modulationEvents << " CC1 event(s)";
    if (channel.sustainEvents > 0) line << ", " << channel.sustainEvents << " pedal press(es)";
    out.lines.push_back(line.str());
  }
  for (const MidiChannelAnalysis& channel : out.channels) {
    if (!channel.vibratoDetected) continue;
    std::ostringstream line;
    line << "channel " << channel.channel << ": CC 1 modulation detected";
    if (channel.vibratoConstant) {
      line << ", on from the first note (delay 0)";
    } else if (channel.vibratoDelayTicks > 0) {
      line << ", onset " << channel.vibratoDelayTicks << " tick(s) after the note"
           << (channel.vibratoDelaySpread > 24 ? " (inconsistent)" : "");
    }
    if (channel.vibratoRateHz > 0.0) {
      line << ", rate " << static_cast<int>(std::lround(channel.vibratoRateHz * 10.0)) / 10.0 << " Hz";
    }
    line << ", depth " << static_cast<int>(std::lround(channel.vibratoDepthCents)) << " cents";
    if (channel.vibratoRampCount > 0) line << ", " << channel.vibratoRampCount << " ramp(s)";
    out.lines.push_back(line.str());
  }
  for (const MidiChannelAnalysis& channel : out.channels) {
    if (channel.pitchSlideCount <= 0) continue;
    std::ostringstream line;
    line << "channel " << channel.channel << ": " << channel.pitchSlideCount
         << " pitch slide gesture(s) detected";
    out.lines.push_back(line.str());
  }
  for (const MidiChannelAnalysis& channel : out.channels) {
    if (channel.bendSemitones != 2) {
      std::ostringstream line;
      line << "channel " << channel.channel << ": RPN 0 bend range " << channel.bendSemitones
           << " st (file; GM default 2)";
      out.lines.push_back(line.str());
    }
    if (channel.modulationDepthCents != 50) {
      std::ostringstream line;
      line << "channel " << channel.channel << ": RPN 5 modulation depth "
           << channel.modulationDepthCents << " c (file; GM default 50)";
      out.lines.push_back(line.str());
    }
    if (channel.fineTuneCents != 0 || channel.coarseTuneSemitones != 0) {
      std::ostringstream line;
      line << "channel " << channel.channel << ": tuning " << channel.coarseTuneSemitones
           << " st " << channel.fineTuneCents << " c (RPN 2/1)";
      out.lines.push_back(line.str());
    }
    if (channel.nrpnVibratoRate >= 0 || channel.nrpnVibratoDepth >= 0 ||
        channel.nrpnVibratoDelay >= 0) {
      std::ostringstream line;
      line << "channel " << channel.channel << ": GM2 NRPN vibrato rate=" << channel.nrpnVibratoRate
           << " depth=" << channel.nrpnVibratoDepth << " delay=" << channel.nrpnVibratoDelay;
      out.lines.push_back(line.str());
    }
  }
  for (const MidiDroppedFeature& dropped : out.dropped) {
    std::ostringstream line;
    line << dropped.feature << ": " << dropped.count << " (" << dropped.reason << ")";
    out.lines.push_back(line.str());
  }
  {
    const config::TargetEffectCapabilities* capabilities =
        config::targetEffectCapabilities(targetDriverId);
    std::ostringstream line;
    if (capabilities == nullptr) {
      line << "target '" << targetDriverId
           << "': no capability row, so only baked/dropped choices are available";
    } else {
      std::vector<std::string> native;
      for (std::size_t i = 0; i < config::kMidiEffectFamilyCount; ++i) {
        const auto family = static_cast<config::MidiEffectFamily>(i);
        if (config::supportsNative(*capabilities, family)) native.emplace_back(
            config::midiEffectFamilyName(family));
      }
      line << "target " << capabilities->driverId << ": " << native.size()
           << " offerable effect famil(ies): " << joinNames(native);
    }
    out.lines.push_back(line.str());
  }
  return true;
}

}  // namespace akseq::midi
