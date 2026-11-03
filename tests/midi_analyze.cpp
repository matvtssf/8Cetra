// Tests for the MIDI import ANALYSIS pass (docs/153 §153.2).
//
// The modal is built on this data, so the assertions are about the facts it must get right:
//   * file-level facts (format, division, track counts, active channels, notes, tempo/meter);
//   * markers/text and the whole-song loop conventions (loopStart/loopEnd text, CC 111, CC 116/117);
//   * the file's OWN calibration: RPN 0 bend range, RPN 5 modulation depth, RPN 1/2 tuning, GM2 NRPN
//     vibrato values — the numbers the modal shows instead of assuming GM defaults;
//   * the dropped-feature ledger: aftertouch, key signature, SMPTE offset, SysEx (recognised reset
//     versus unrecognised), which the old parser walked past in silence;
//   * determinism: analysing the same bytes twice produces identical report lines.
// Fixture-free: SMFs are built in memory and written to a temp path.

#include "akseq/config/instrument_model.h"
#include "akseq/midi/midi_import.h"

#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

namespace fs = std::filesystem;

namespace {

int g_checks = 0;
int g_failures = 0;

void check(bool cond, const std::string& what) {
  ++g_checks;
  if (!cond) {
    ++g_failures;
    std::printf("  FAIL: %s\n", what.c_str());
  }
}

std::vector<std::uint8_t> vlq(std::uint32_t value) {
  std::vector<std::uint8_t> out;
  std::uint32_t buffer = value & 0x7F;
  while ((value >>= 7) > 0) {
    buffer <<= 8;
    buffer |= 0x80;
    buffer += (value & 0x7F);
  }
  while (true) {
    out.push_back(static_cast<std::uint8_t>(buffer & 0xFF));
    if ((buffer & 0x80) != 0) {
      buffer >>= 8;
    } else {
      break;
    }
  }
  return out;
}

struct TrackBuilder {
  std::vector<std::uint8_t> bytes;
  std::uint32_t tick = 0;

  void add(std::uint32_t at, const std::vector<std::uint8_t>& event) {
    const std::uint32_t delta = at - tick;
    for (std::uint8_t b : vlq(delta)) bytes.push_back(b);
    tick = at;
    bytes.insert(bytes.end(), event.begin(), event.end());
  }
  void noteOn(std::uint32_t at, std::uint8_t ch, std::uint8_t key, std::uint8_t vel) {
    add(at, {static_cast<std::uint8_t>(0x90 | ch), key, vel});
  }
  void noteOff(std::uint32_t at, std::uint8_t ch, std::uint8_t key) {
    add(at, {static_cast<std::uint8_t>(0x80 | ch), key, 64});
  }
  void cc(std::uint32_t at, std::uint8_t ch, std::uint8_t controller, std::uint8_t value) {
    add(at, {static_cast<std::uint8_t>(0xB0 | ch), controller, value});
  }
  void pc(std::uint32_t at, std::uint8_t ch, std::uint8_t patch) {
    add(at, {static_cast<std::uint8_t>(0xC0 | ch), patch});
  }
  void bend(std::uint32_t at, std::uint8_t ch, std::uint16_t value) {
    add(at, {static_cast<std::uint8_t>(0xE0 | ch), static_cast<std::uint8_t>(value & 0x7F),
             static_cast<std::uint8_t>((value >> 7) & 0x7F)});
  }
  void channelPressure(std::uint32_t at, std::uint8_t ch, std::uint8_t value) {
    add(at, {static_cast<std::uint8_t>(0xD0 | ch), value});
  }
  void polyPressure(std::uint32_t at, std::uint8_t ch, std::uint8_t key, std::uint8_t value) {
    add(at, {static_cast<std::uint8_t>(0xA0 | ch), key, value});
  }
  void tempo(std::uint32_t at, std::uint32_t usPerBeat) {
    add(at, {0xFF, 0x51, 0x03, static_cast<std::uint8_t>((usPerBeat >> 16) & 0xFF),
             static_cast<std::uint8_t>((usPerBeat >> 8) & 0xFF),
             static_cast<std::uint8_t>(usPerBeat & 0xFF)});
  }
  void meter(std::uint32_t at, std::uint8_t numerator, std::uint8_t denominatorPow2) {
    add(at, {0xFF, 0x58, 0x04, numerator, denominatorPow2, 24, 8});
  }
  void marker(std::uint32_t at, const std::string& text) {
    std::vector<std::uint8_t> event = {0xFF, 0x06};
    for (std::uint8_t b : vlq(static_cast<std::uint32_t>(text.size()))) event.push_back(b);
    event.insert(event.end(), text.begin(), text.end());
    add(at, event);
  }
  void keySignature(std::uint32_t at) {
    add(at, {0xFF, 0x59, 0x02, 0x00, 0x00});
  }
  void smpteOffset(std::uint32_t at) {
    add(at, {0xFF, 0x54, 0x05, 0x00, 0x00, 0x00, 0x00, 0x00});
  }
  void sysex(std::uint32_t at, const std::vector<std::uint8_t>& payload) {
    std::vector<std::uint8_t> event = {0xF0};
    for (std::uint8_t b : vlq(static_cast<std::uint32_t>(payload.size()))) event.push_back(b);
    event.insert(event.end(), payload.begin(), payload.end());
    add(at, event);
  }
};

void appendU32(std::vector<std::uint8_t>& out, std::uint32_t v) {
  out.push_back(static_cast<std::uint8_t>((v >> 24) & 0xFF));
  out.push_back(static_cast<std::uint8_t>((v >> 16) & 0xFF));
  out.push_back(static_cast<std::uint8_t>((v >> 8) & 0xFF));
  out.push_back(static_cast<std::uint8_t>(v & 0xFF));
}

std::vector<std::uint8_t> assemble(std::uint16_t format, std::uint16_t division,
                                   const std::vector<std::vector<std::uint8_t>>& tracks) {
  std::vector<std::uint8_t> out = {'M', 'T', 'h', 'd'};
  appendU32(out, 6);
  out.push_back(static_cast<std::uint8_t>(format >> 8));
  out.push_back(static_cast<std::uint8_t>(format & 0xFF));
  out.push_back(static_cast<std::uint8_t>((tracks.size() >> 8) & 0xFF));
  out.push_back(static_cast<std::uint8_t>(tracks.size() & 0xFF));
  out.push_back(static_cast<std::uint8_t>(division >> 8));
  out.push_back(static_cast<std::uint8_t>(division & 0xFF));
  for (const auto& track : tracks) {
    out.insert(out.end(), {'M', 'T', 'r', 'k'});
    appendU32(out, static_cast<std::uint32_t>(track.size()));
    out.insert(out.end(), track.begin(), track.end());
  }
  return out;
}

bool writeBytes(const std::string& path, const std::vector<std::uint8_t>& bytes) {
  std::ofstream out(path, std::ios::binary);
  out.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
  return out.good();
}

std::vector<std::uint8_t> finish(TrackBuilder& b) {
  b.add(b.tick + 0, {0xFF, 0x2F, 0x00});
  return b.bytes;
}

const akseq::midi::MidiChannelAnalysis* channelOf(const akseq::midi::MidiAnalysis& analysis,
                                                  int channel) {
  for (const auto& item : analysis.channels) {
    if (item.channel == channel) return &item;
  }
  return nullptr;
}

akseq::config::InstrumentModel makeModel() {
  akseq::config::InstrumentNames names;
  akseq::config::InstrumentModel model = akseq::config::modelFromBank(10, names);
  if (auto* instrument = const_cast<akseq::config::Instrument*>(model.instrumentForProgram(0))) {
    instrument->name = "Grand Piano";
    instrument->generalMidiPatch = 0;
    instrument->generalMidiBank = 0;
  }
  return model;
}

const char* kTmp = "test_midi_analyze_tmp.mid";

bool runAnalysis(const std::vector<std::uint8_t>& bytes, akseq::midi::MidiAnalysis& analysis,
                 const std::string& target = "ff7", std::string* error = nullptr) {
  const akseq::config::InstrumentModel model = makeModel();
  if (!writeBytes(kTmp, bytes)) return false;
  const bool ok = akseq::midi::analyzeMidiFile(kTmp, model, target, analysis, error);
  fs::remove(kTmp);
  return ok;
}

// One file exercising every analysis feature the modal shows.
std::vector<std::uint8_t> buildCorpus() {
  TrackBuilder conductor;
  conductor.sysex(0, {0x7E, 0x7F, 0x09, 0x01, 0xF7});  // GM System On: a recognised reset
  conductor.tempo(0, 500000);                          // 120 BPM
  conductor.meter(0, 3, 2);                            // 3/4
  conductor.marker(0, "loopStart");
  conductor.keySignature(0);
  conductor.smpteOffset(0);
  conductor.sysex(48, {0x41, 0x10, 0x42, 0x12, 0x40, 0x00, 0x7F, 0x00});  // GS-ish, not a reset
  conductor.marker(96, "loopEnd");

  TrackBuilder melody;
  melody.pc(0, 0, 0);  // GM patch 0 -> the model's "Grand Piano"
  // RPN 0 = 12 semitones bend range.
  melody.cc(0, 0, 101, 0);
  melody.cc(0, 0, 100, 0);
  melody.cc(0, 0, 6, 12);
  melody.cc(0, 0, 38, 0);
  // RPN 5 = 200 cents modulation depth (MSB 2 semitones + 0 cents).
  melody.cc(0, 0, 101, 0);
  melody.cc(0, 0, 100, 5);
  melody.cc(0, 0, 6, 2);
  melody.cc(0, 0, 38, 0);
  // RPN 2 coarse tuning = +1 semitone (data 8320 = 65 << 7; centre is 8192).
  melody.cc(0, 0, 101, 0);
  melody.cc(0, 0, 100, 2);
  melody.cc(0, 0, 6, 65);
  melody.cc(0, 0, 38, 0);
  // RPN 1 fine tuning = +50 cents (data 12288 = 96 << 7; centre is 8192).
  melody.cc(0, 0, 101, 0);
  melody.cc(0, 0, 100, 1);
  melody.cc(0, 0, 6, 96);
  melody.cc(0, 0, 38, 0);
  // GM2 NRPN 0x0109 = vibrato depth, value 0x2000.
  melody.cc(0, 0, 99, 1);
  melody.cc(0, 0, 98, 9);
  melody.cc(0, 0, 6, 0x40);
  melody.cc(0, 0, 38, 0);
  melody.cc(0, 0, 1, 0);  // CC1 modulation
  melody.bend(0, 0, 8192);
  melody.noteOn(0, 0, 60, 100);
  melody.noteOn(0, 0, 64, 100);
  melody.bend(1, 0, 12000);
  melody.cc(10, 0, 1, 40);
  melody.cc(20, 0, 1, 80);
  melody.noteOff(24, 0, 60);
  melody.cc(30, 0, 1, 120);
  melody.cc(40, 0, 64, 127);  // sustain down
  melody.channelPressure(50, 0, 64);
  melody.polyPressure(52, 0, 60, 80);
  // A pitch slide: four rising bend points over 36 ticks while the second note sounds. With the channel's
  // 12-semitone range this is ~496 cents, a real gesture (docs/153 §153.3).
  melody.bend(60, 0, 13000);
  melody.bend(72, 0, 14500);
  melody.bend(84, 0, 15500);
  melody.bend(96, 0, 16383);
  melody.noteOff(96, 0, 64);

  TrackBuilder drums;
  drums.noteOn(0, 9, 35, 110);
  drums.noteOff(12, 9, 35);

  return assemble(1, 48, {finish(conductor), finish(melody), finish(drums)});
}

// ---------------------------------------------------------------------------
// The tests
// ---------------------------------------------------------------------------

void testCorpusFacts() {
  std::string error;
  akseq::midi::MidiAnalysis analysis;
  check(runAnalysis(buildCorpus(), analysis, "ff7", &error), "corpus analyses: " + error);

  check(analysis.format == 1, "format reported as 1");
  check(analysis.division == 48, "division reported as 48");
  check(analysis.declaredTracks == 3 && analysis.foundTracks == 3, "three declared and found tracks");
  check(analysis.noteCount == 3, "three note-ons counted, got " + std::to_string(analysis.noteCount));
  check(analysis.activeChannels == 2, "channels 0 and 9 are active, got " +
                                          std::to_string(analysis.activeChannels));
  check(!analysis.channels.empty(), "per-channel analysis is present");
  const auto* melody = channelOf(analysis, 0);
  check(melody != nullptr, "channel 0 has an analysis row");
  if (melody != nullptr) {
    check(melody->notes == 2, "channel 0 has two notes");
    check(melody->program == 0 && melody->programResolved, "channel 0's GM 0 resolved to the model");
    check(melody->programName == "Grand Piano", "the resolved instrument's name is reported");
  }
  const auto* drums = channelOf(analysis, 9);
  check(drums != nullptr && drums->notes == 1, "the drum channel's note is reported");
}

void testCalibration() {
  akseq::midi::MidiAnalysis analysis;
  check(runAnalysis(buildCorpus(), analysis), "calibration corpus analyses");
  const auto* melody = channelOf(analysis, 0);
  check(melody != nullptr, "channel 0 exists for calibration checks");
  if (melody == nullptr) return;
  check(melody->bendSemitones == 12, "RPN 0 read: 12 semitone bend range, got " +
                                         std::to_string(melody->bendSemitones));
  check(melody->modulationDepthCents == 200,
        "RPN 5 read: 200 cent modulation depth, got " +
            std::to_string(melody->modulationDepthCents));
  check(melody->coarseTuneSemitones == 1,
        "RPN 2 read: +1 semitone coarse tuning, got " +
            std::to_string(melody->coarseTuneSemitones));
  check(melody->fineTuneCents == 50,
        "RPN 1 read: +50 cents fine tuning, got " + std::to_string(melody->fineTuneCents));
  check(melody->nrpnVibratoDepth == 0x2000,
        "GM2 NRPN 0x0109 read: vibrato depth 0x2000, got " +
            std::to_string(melody->nrpnVibratoDepth));
  check(melody->modulationEvents == 4, "four CC1 events counted");
  check(melody->sustainEvents == 1, "the pedal press is counted");
  check(melody->bendEvents == 6 && melody->bendMax == 16383,
        "bend gestures are summarised (6 bends, maximum wheel value 16383)");
  check(melody->channelPressureEvents == 1, "channel pressure counted");
  check(melody->polyPressureEvents == 1, "poly pressure counted");
  // CC 1 modulation shape (docs/153 §153.3): the corpus turns modulation on 10 ticks after the note, with
  // a rising 0/40/80/120 stream, so the detector must report a delay and a depth, and no rate.
  check(melody->vibratoDetected, "the CC 1 stream is reported as modulation");
  check(!melody->vibratoConstant, "it starts after the first note, so it is not constant");
  check(melody->vibratoDelayTicks == 10,
        "the detected modulation delay is 10 ticks, got " +
            std::to_string(melody->vibratoDelayTicks));
  check(melody->vibratoDepthCents > 40.0,
        "the modulation depth is reported in cents, got " +
            std::to_string(melody->vibratoDepthCents));
  check(melody->vibratoRateHz == 0.0, "a depth ramp is not claimed to be an LFO");
  check(melody->vibratoRampCount >= 1, "the rising stream is counted as a depth ramp");
  check(melody->pitchSlideCount == 1,
        "the rising bend run is reported as one pitch-slide gesture, got " +
            std::to_string(melody->pitchSlideCount));
  // The report must say the values came from the FILE, not from the GM defaults it replaced.
  bool calibrationLine = false;
  for (const std::string& line : analysis.lines) {
    if (line.find("RPN 0 bend range 12 st") != std::string::npos) calibrationLine = true;
  }
  check(calibrationLine, "the report names the bend range the file set");
  bool modulationLine = false;
  for (const std::string& line : analysis.lines) {
    if (line.find("CC 1 modulation detected") != std::string::npos) modulationLine = true;
  }
  check(modulationLine, "the report names the detected modulation and its delay");
}

void testMeterTempoLoop() {
  akseq::midi::MidiAnalysis analysis;
  check(runAnalysis(buildCorpus(), analysis), "map corpus analyses");
  check(analysis.tempoChanges.size() == 1, "one deduplicated tempo change");
  if (!analysis.tempoChanges.empty()) {
    check(analysis.tempoChanges[0].bpm > 119.9 && analysis.tempoChanges[0].bpm < 120.1,
          "tempo is 120 BPM");
  }
  check(analysis.meterChanges.size() == 1, "one meter change");
  if (!analysis.meterChanges.empty()) {
    check(analysis.meterChanges[0].numerator == 3 && analysis.meterChanges[0].denominator == 4,
          "meter is 3/4");
  }
  check(analysis.texts.size() == 2, "two markers captured, got " +
                                        std::to_string(analysis.texts.size()));
  check(!analysis.loopPoints.empty(), "a loop point was derived from the markers");
  if (!analysis.loopPoints.empty()) {
    check(analysis.loopPoints[0].kind == "marker" && analysis.loopPoints[0].startTick == 0 &&
              analysis.loopPoints[0].endTick == 96,
          "the marker pair is 0..96");
  }
  check(analysis.estimatedSeconds > 0.9 && analysis.estimatedSeconds < 1.1,
        "estimated length is about one second at 120 BPM");
}

void testDroppedLedger() {
  akseq::midi::MidiAnalysis analysis;
  check(runAnalysis(buildCorpus(), analysis), "ledger corpus analyses");
  auto find = [&analysis](const std::string& needle) -> const akseq::midi::MidiDroppedFeature* {
    for (const auto& item : analysis.dropped) {
      if (item.feature.find(needle) != std::string::npos) return &item;
    }
    return nullptr;
  };
  const auto* pressure = find("channel pressure");
  check(pressure != nullptr && pressure->count == 1, "channel pressure is in the dropped ledger");
  const auto* poly = find("polyphonic aftertouch");
  check(poly != nullptr && poly->count == 1, "poly pressure is in the dropped ledger");
  const auto* key = find("key signature");
  check(key != nullptr && key->count == 1, "key signature is in the dropped ledger");
  const auto* smpte = find("SMPTE offset");
  check(smpte != nullptr && smpte->count == 1, "SMPTE offset is in the dropped ledger");
  const auto* reset = find("reset SysEx");
  check(reset != nullptr && reset->count == 1, "the GM reset SysEx is recognised");
  const auto* sysex = find("unrecognised SysEx");
  check(sysex != nullptr && sysex->count == 1, "the unrecognised SysEx is counted separately");
}

void testTargetSummaryAndDeterminism() {
  akseq::midi::MidiAnalysis first;
  akseq::midi::MidiAnalysis second;
  check(runAnalysis(buildCorpus(), first, "ff7"), "first analysis runs");
  check(runAnalysis(buildCorpus(), second, "ff7"), "second analysis runs");
  check(first.lines == second.lines, "analysing the same bytes twice gives identical report lines");
  bool targetLine = false;
  for (const std::string& line : first.lines) {
    if (line.find("target ff7:") != std::string::npos &&
        line.find("vibrato") != std::string::npos) {
      targetLine = true;
    }
  }
  check(targetLine, "the report names the target and its offerable families");
  akseq::midi::MidiAnalysis unknown;
  check(runAnalysis(buildCorpus(), unknown, "no-such-driver"),
        "an unknown target still analyses the file");
  bool unknownLine = false;
  for (const std::string& line : unknown.lines) {
    if (line.find("no capability row") != std::string::npos) unknownLine = true;
  }
  check(unknownLine, "an unknown target is named honestly, not guessed");
}

void testPeakVoices() {
  // The modal's voice-budget warning depends on the GLOBAL simultaneous voice count; the old analysis
  // reported the maximum of the per-channel peaks, so two monophonic channels at once said 1 (audit
  // finding).
  {
    TrackBuilder a;
    a.pc(0, 0, 0);
    a.noteOn(0, 0, 60, 100);
    a.noteOff(96, 0, 60);
    TrackBuilder b;
    b.pc(0, 1, 0);
    b.noteOn(24, 1, 64, 100);
    b.noteOff(120, 1, 64);
    akseq::midi::MidiAnalysis analysis;
    check(runAnalysis(assemble(1, 48, {finish(a), finish(b)}), analysis, "ff7"),
          "peak: two-channel file analysed");
    check(analysis.peakNotes == 2, "the global peak counts both channels at once, got " +
                                       std::to_string(analysis.peakNotes));
  }
  // A note held by CC 64 is still sounding when the other channel's note starts; the peak must include it
  // and the pedal release closes it (audit finding: the analysis ignored sustain holds).
  {
    TrackBuilder a;
    a.pc(0, 0, 0);
    a.noteOn(0, 0, 60, 100);
    a.cc(0, 0, 64, 127);   // pedal down while the note sounds
    a.noteOff(48, 0, 60);  // key released, pedal still holds it
    a.cc(96, 0, 64, 0);    // pedal up: the note ends here
    TrackBuilder b;
    b.pc(0, 1, 0);
    b.noteOn(72, 1, 64, 100);
    b.noteOff(120, 1, 64);
    akseq::midi::MidiAnalysis analysis;
    check(runAnalysis(assemble(1, 48, {finish(a), finish(b)}), analysis, "ff7"),
          "peak: pedal-hold file analysed");
    check(analysis.peakNotes == 2,
          "a pedal-held note is counted while the other channel sounds, got " +
              std::to_string(analysis.peakNotes));
  }
}

void testMalformedFails() {
  akseq::midi::MidiAnalysis analysis;
  std::string error;
  check(!runAnalysis({}, analysis, "ff7", &error), "an empty file fails");
  check(!error.empty(), "the failure carries a sentence");
  check(!runAnalysis({'M', 'T', 'h', 'd'}, analysis, "ff7", &error),
        "a truncated header fails");
  // A valid file with an unrelated RIFF wrapper is still refused when there is no MThd.
  check(!runAnalysis({'R', 'I', 'F', 'F', 0, 0, 0, 0}, analysis, "ff7", &error),
        "a RIFF stream with no MThd fails");
}

}  // namespace

int main() {
  std::printf("== analysis: file facts ==\n");
  testCorpusFacts();
  std::printf("== analysis: calibration ==\n");
  testCalibration();
  std::printf("== analysis: tempo, meter, markers, loop ==\n");
  testMeterTempoLoop();
  std::printf("== analysis: dropped-feature ledger ==\n");
  testDroppedLedger();
  std::printf("== analysis: global peak voices ==\n");
  testPeakVoices();
  std::printf("== analysis: target summary + determinism ==\n");
  testTargetSummaryAndDeterminism();
  std::printf("== analysis: malformed files fail ==\n");
  testMalformedFails();
  std::printf("\nchecks: %d passed, %d failed\n", g_checks - g_failures, g_failures);
  return g_failures == 0 ? 0 : 1;
}
