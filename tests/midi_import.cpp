// Tests for the target-aware MIDI import pipeline (docs/143).
// Builds SMF files in memory, writes them to a temp path, and asserts the conversion laws:
// strict parsing, target-driven velocity, the ramp detector, RPN 0 sensitivity, the sustain
// pedal, drum-channel routing and GM-definition patch matching.

#include "akseq/config/instrument_model.h"
#include "akseq/midi/midi_import.h"
#include "akseq/midi/midi_io.h"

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

// One MTrk under construction: events added in tick order.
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
  void sysex(std::uint32_t at, const std::vector<std::uint8_t>& payload) {
    std::vector<std::uint8_t> event = {0xF0};
    for (std::uint8_t b : vlq(static_cast<std::uint32_t>(payload.size()))) event.push_back(b);
    event.insert(event.end(), payload.begin(), payload.end());
    add(at, event);
  }
  void marker(std::uint32_t at, const std::string& text) {
    std::vector<std::uint8_t> event = {0xFF, 0x06};
    for (std::uint8_t b : vlq(static_cast<std::uint32_t>(text.size()))) event.push_back(b);
    event.insert(event.end(), text.begin(), text.end());
    add(at, event);
  }
  // A per-MTrk name (meta 0x03): the only human label a Format-1 part carries, and what the patch
  // report names ("Strings 1", "Flute Alt", ...).
  void trackName(std::uint32_t at, const std::string& text) {
    std::vector<std::uint8_t> event = {0xFF, 0x03};
    for (std::uint8_t b : vlq(static_cast<std::uint32_t>(text.size()))) event.push_back(b);
    event.insert(event.end(), text.begin(), text.end());
    add(at, event);
  }
  void meter(std::uint32_t at, std::uint8_t numerator, std::uint8_t denominatorPow2) {
    add(at, {0xFF, 0x58, 0x04, numerator, denominatorPow2, 24, 8});
  }
  void tempo(std::uint32_t at, std::uint32_t usPerBeat) {
    std::vector<std::uint8_t> event = {0xFF, 0x51, 0x03,
                                       static_cast<std::uint8_t>((usPerBeat >> 16) & 0xFF),
                                       static_cast<std::uint8_t>((usPerBeat >> 8) & 0xFF),
                                       static_cast<std::uint8_t>(usPerBeat & 0xFF)};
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

// A finished MTrk: the builder's bytes plus the End-of-Track meta.
std::vector<std::uint8_t> finish(TrackBuilder& b) {
  b.add(b.tick + 0, {0xFF, 0x2F, 0x00});
  return b.bytes;
}

const akseq::codec::akao::Event* findEvent(const akseq::codec::akao::Track& track,
                                           std::uint8_t opcode,
                                           akseq::codec::akao::Category category) {
  for (const auto& e : track.events) {
    if (e.opcode == opcode && e.category == category) return &e;
  }
  return nullptr;
}

// A note's opcode is (key % 12) * 11 — decorative in the model — so notes are found by category.
const akseq::codec::akao::Event* findNote(const akseq::codec::akao::Track& track) {
  for (const auto& e : track.events) {
    if (e.category == akseq::codec::akao::Category::Note) return &e;
  }
  return nullptr;
}

int countEvents(const akseq::codec::akao::Track& track, std::uint8_t opcode,
                akseq::codec::akao::Category category) {
  int n = 0;
  for (const auto& e : track.events) {
    if (e.opcode == opcode && e.category == category) ++n;
  }
  return n;
}

// How many events with this opcode exist across the whole imported sequence (the model has no channel
// object: an opcode is per track, so a cross-track count is the whole-song answer).
int countAcrossTracks(const akseq::codec::akao::Sequence& seq, std::uint8_t opcode) {
  int n = 0;
  for (const auto& track : seq.tracks) {
    for (const auto& e : track.events) {
      if (e.opcode == opcode) ++n;
    }
  }
  return n;
}

struct Fixture {
  akseq::config::InstrumentNames names;
  akseq::config::InstrumentModel model;

  Fixture() {
    using namespace akseq::config;
    model = modelFromBank(10, names);
    if (auto* i = const_cast<Instrument*>(model.instrumentForProgram(0))) {
      i->name = "Grand Piano";
      i->generalMidiPatch = 0;
      i->generalMidiBank = 0;
    }
    if (auto* i = const_cast<Instrument*>(model.instrumentForProgram(1))) {
      i->name = "Violin";
      i->generalMidiPatch = 40;
      i->generalMidiBank = 0;
    }
    if (auto* i = const_cast<Instrument*>(model.instrumentForProgram(2))) {
      i->name = "Bank 1 Piano";
      i->generalMidiPatch = 0;
      i->generalMidiBank = 1;
    }
    if (auto* i = const_cast<Instrument*>(model.instrumentForProgram(3))) {
      i->name = "Kick";
      i->kind = InstrumentKind::Drum;
      i->drumNote = 35;
    }
    if (auto* i = const_cast<Instrument*>(model.instrumentForProgram(4))) {
      i->name = "Crash";
      i->kind = InstrumentKind::Drum;
      i->drumNote = 49;
    }
  }
};

const char* kTmp = "test_midi_import_tmp.mid";

bool runImport(const std::vector<std::uint8_t>& bytes, akseq::midi::MidiImportResult& result,
               const std::string& target = "", std::string* error = nullptr) {
  Fixture fix;
  if (!writeBytes(kTmp, bytes)) return false;
  akseq::midi::MidiImportOptions options;
  options.targetDriverId = target;
  const bool ok = akseq::midi::importMidiFile(kTmp, fix.model, options, result, error);
  fs::remove(kTmp);
  return ok;
}

// The same, with a caller-built model (the GM-ambiguity test needs six instruments on one GM patch).
bool runImportWithModel(const std::vector<std::uint8_t>& bytes,
                        const akseq::config::InstrumentModel& model,
                        akseq::midi::MidiImportResult& result, const std::string& target = "",
                        std::string* error = nullptr) {
  if (!writeBytes(kTmp, bytes)) return false;
  akseq::midi::MidiImportOptions options;
  options.targetDriverId = target;
  const bool ok = akseq::midi::importMidiFile(kTmp, model, options, result, error);
  fs::remove(kTmp);
  return ok;
}

std::string reportText(const akseq::midi::MidiImportResult& result) {
  std::string text;
  for (const std::string& line : result.report) {
    text += line;
    text += '\n';
  }
  return text;
}

bool runImportWithOptions(const std::vector<std::uint8_t>& bytes,
                          const akseq::config::InstrumentModel& model,
                          const akseq::midi::MidiImportOptions& options,
                          akseq::midi::MidiImportResult& result, std::string* error = nullptr) {
  if (!writeBytes(kTmp, bytes)) return false;
  const bool ok = akseq::midi::importMidiFile(kTmp, model, options, result, error);
  fs::remove(kTmp);
  return ok;
}

const akseq::codec::akao::Event* findNoteAt(const akseq::codec::akao::Track& track,
                                            std::int32_t tick) {
  for (const auto& event : track.events) {
    if (event.category == akseq::codec::akao::Category::Note && event.tick == tick) return &event;
  }
  return nullptr;
}

// ---------------------------------------------------------------------------
// The tests
// ---------------------------------------------------------------------------

void testFormat0MultiChannel() {
  using namespace akseq::codec::akao;
  TrackBuilder t;  // events in tick order: the format is a delta-time stream
  t.pc(0, 0, 0);
  t.noteOn(0, 0, 60, 100);
  t.pc(0, 1, 40);           // GM 40 = violin, mapped through the model definition
  t.noteOn(0, 9, 35, 110);  // channel 10: the kick
  t.noteOff(24, 9, 35);
  t.noteOn(24, 1, 67, 90);
  t.noteOff(48, 0, 60);
  t.noteOff(96, 1, 67);
  std::string err;
  akseq::midi::MidiImportResult result;
  check(runImport(assemble(0, 48, {finish(t)}), result, "", &err), "format 0 imports: " + err);

  const auto& seq = result.sequence;
  check(seq.tracks.size() == 3, "three channels become exactly three tracks, got " +
                                    std::to_string(seq.tracks.size()));
  check(seq.noteCount == 3, "three notes counted");

  // Track 0: channel 0, piano program, the note.
  const Event* pc0 = findEvent(seq.tracks[0], 0xA1, Category::Control);
  check(pc0 != nullptr && pc0->operand == 0, "channel 0 resolves GM 0 to the model's program 0");
  const Event* note0 = findNote(seq.tracks[0]);
  check(note0 != nullptr && note0->key == 60 && note0->duration == 48, "note 60 lasts 48 ticks");

  // Track 1: channel 1, violin program from the instrument definition.
  const Event* pc1 = findEvent(seq.tracks[1], 0xA1, Category::Control);
  check(pc1 != nullptr && pc1->operand == 1,
        "channel 1's GM 40 matches the instrument definition (program 1)");

  // Track 2: channel 10 routed to the kick by drum note number.
  const Event* pc2 = findEvent(seq.tracks[2], 0xA1, Category::Control);
  check(pc2 != nullptr && pc2->operand == 3, "channel 10's note 35 selects the Kick row");
  const Event* note2 = findNote(seq.tracks[2]);
  check(note2 != nullptr && note2->key == 35, "the drum note keeps its kit-piece key");

  // The merged default stamps reverb on note tracks.
  check(findEvent(seq.tracks[0], 0xC2, Category::Control) != nullptr,
        "merged default stamps ReverbOn on note tracks");
  check(findEvent(seq.tracks[0], 0xEA, Category::Control) != nullptr, "and a reverb depth");

  bool hasReport = false;
  for (const auto& line : result.report) {
    if (line.find("format 0") != std::string::npos) hasReport = true;
  }
  check(hasReport, "the report names the format");
}

void testFormat2AndSmpteRejected() {
  TrackBuilder t;
  t.tempo(0, 500000);
  t.noteOn(0, 0, 60, 100);
  t.noteOff(48, 0, 60);

  std::string err;
  akseq::midi::MidiImportResult result;
  check(!runImport(assemble(2, 48, {finish(t)}), result, "", &err),
        "format 2 is rejected, not stacked at tick 0");
  check(err.find("Format 2") != std::string::npos, "the error names the format: " + err);

  err.clear();
  check(!runImport(assemble(0, 0xE728, {finish(t)}), result, "", &err),
        "SMPTE division is rejected, not collapsed to 48 PPQN");
  check(err.find("SMPTE") != std::string::npos, "the error names SMPTE: " + err);
}

void testTruncationFails() {
  std::vector<std::uint8_t> bytes = assemble(0, 48, {{0x00, 0x90, 60, 100}});
  bytes.resize(bytes.size() - 2);  // cut the event short
  bytes[12] = 0;
  bytes[13] = 48;
  std::string err;
  akseq::midi::MidiImportResult result;
  check(!runImport(bytes, result, "", &err), "a truncated file fails");
  check(err.find("truncated") != std::string::npos || err.find("Truncated") != std::string::npos,
        "the error says what is wrong: " + err);
}

void testRmiAccepted() {
  TrackBuilder t;
  t.noteOn(0, 0, 60, 100);
  t.noteOff(48, 0, 60);
  std::vector<std::uint8_t> midi = assemble(0, 48, {finish(t)});
  std::vector<std::uint8_t> riff = {'R', 'I', 'F', 'F'};
  appendU32(riff, static_cast<std::uint32_t>(4 + 8 + midi.size()));
  riff.insert(riff.end(), {'R', 'M', 'I', 'D'});
  riff.insert(riff.end(), {'d', 'a', 't', 'a'});
  appendU32(riff, static_cast<std::uint32_t>(midi.size()));
  riff.insert(riff.end(), midi.begin(), midi.end());

  std::string err;
  akseq::midi::MidiImportResult result;
  check(runImport(riff, result, "", &err), "a RIFF-wrapped .rmi imports: " + err);
  check(result.sequence.noteCount == 1, "its note arrives");
}

void testVelocityByTarget() {
  using namespace akseq::codec::akao;
  TrackBuilder t;
  t.noteOn(0, 0, 60, 40);
  t.noteOff(48, 0, 60);

  // Impulse Tracker: the per-note table, keyed by the note event's offset.
  akseq::midi::MidiImportResult result;
  check(runImport(assemble(0, 48, {finish(t)}), result, "it"), "it target imports");
  check(result.velocities.size() == 1, "the velocity table has one entry");
  const Event* note = findNote(result.sequence.tracks[0]);
  check(note != nullptr, "the note exists");
  check(result.velocities.get(0, note->offset) == 40,
        "velocity 40 lands in the table at the note's offset");
  check(findEvent(result.sequence.tracks[0], 0xA8, Category::Control) == nullptr,
        "no Expression is baked when the target keeps velocity");

  // FF10: the velocity rides the note event, Cue::b's source.
  result = akseq::midi::MidiImportResult{};
  check(runImport(assemble(0, 48, {finish(t)}), result, "ffx"), "ffx target imports");
  const Event* ffxNote = findNote(result.sequence.tracks[0]);
  check(ffxNote != nullptr && ffxNote->operandBytes == 1 && ffxNote->operand == 40,
        "velocity 40 rides the FF10 note byte");

  // Merged default: baked into Expression, the sony_seq law 127*(v/127)^2.
  result = akseq::midi::MidiImportResult{};
  check(runImport(assemble(0, 48, {finish(t)}), result, ""), "merged default imports");
  const Event* baked = findEvent(result.sequence.tracks[0], 0xA8, Category::Control);
  check(baked != nullptr && baked->operand == 13,
        "velocity 40 bakes Expression 13 (127*(40/127)^2), got " +
            std::to_string(baked ? baked->operand : -1));
}

void testRampDetector() {
  using namespace akseq::codec::akao;
  TrackBuilder t;
  t.pc(0, 0, 0);
  t.noteOn(0, 0, 60, 100);
  // A one-directional drift: five events, 16 ticks apart, 5 levels each.
  t.cc(0, 0, 7, 100);
  t.cc(16, 0, 7, 95);
  t.cc(32, 0, 7, 90);
  t.cc(48, 0, 7, 85);
  t.cc(64, 0, 7, 80);
  t.noteOff(200, 0, 60);
  // An isolated jump afterwards: a single value set, not a ramp.
  t.cc(300, 0, 7, 30);

  akseq::midi::MidiImportResult result;
  check(runImport(assemble(0, 48, {finish(t)}), result, ""), "the ramp file imports");
  const auto& track = result.sequence.tracks[0];
  // Volume ramps are STEPPED, never fades: the AKAO model has no volume-fade opcode, so a "fade" would have
  // left 0xA3 Volume at the ramp start (0 in a fade-in) and permanently muted the track (audit finding). The
  // ramp's points survive as individual 0xA3 sets and the report says why.
  const Event* set = nullptr;
  for (const auto& e : track.events) {
    if (e.opcode == 0xA3 && e.category == Category::Control && e.tick == 0) set = &e;
  }
  check(set != nullptr && set->operand == 100, "the ramp starts with a Volume 100 set");
  const Event* lastRampSet = nullptr;
  for (const auto& e : track.events) {
    if (e.opcode == 0xA3 && e.category == Category::Control && e.tick == 64) lastRampSet = &e;
  }
  check(lastRampSet != nullptr && lastRampSet->operand == 80,
        "the last ramp point is a Volume 80 set, not a fade");
  check(findEvent(track, 0xA9, Category::Control) == nullptr,
        "a CC 7 ramp never becomes an ExpressionFade");
  bool steppedReport = false;
  for (const std::string& line : result.report) {
    if (line.find("volume ramps on 1 channel") != std::string::npos) steppedReport = true;
  }
  check(steppedReport, "the report says the volume ramp was written as stepped sets");
  const Event* jump = nullptr;
  for (const auto& e : track.events) {
    if (e.opcode == 0xA3 && e.category == Category::Control && e.tick == 300) jump = &e;
  }
  check(jump != nullptr && jump->operand == 30, "the isolated jump is a single value set");

  // A wobble is not a slide: big steps both ways stay three sets, no fade.
  TrackBuilder w;
  w.pc(0, 0, 0);
  w.noteOn(0, 0, 60, 100);
  w.cc(0, 0, 7, 100);
  w.cc(10, 0, 7, 30);
  w.cc(20, 0, 7, 100);
  w.noteOff(64, 0, 60);
  result = akseq::midi::MidiImportResult{};
  check(runImport(assemble(0, 48, {finish(w)}), result, ""), "the wobble file imports");
  check(findEvent(result.sequence.tracks[0], 0xA9, Category::Control) == nullptr,
        "a wobble never becomes a ramp");
  check(countEvents(result.sequence.tracks[0], 0xA3, Category::Control) == 3,
        "the wobble is three sets");

  // Native targets get 1:1 translation: every change is a set, never a fade.
  TrackBuilder o;
  o.pc(0, 0, 0);
  o.noteOn(0, 0, 60, 100);
  o.cc(0, 0, 7, 100);
  o.cc(16, 0, 7, 95);
  o.cc(32, 0, 7, 90);
  o.noteOff(64, 0, 60);
  result = akseq::midi::MidiImportResult{};
  check(runImport(assemble(0, 48, {finish(o)}), result, "ffx"), "the 1:1 file imports");
  check(countEvents(result.sequence.tracks[0], 0xA3, Category::Control) == 3,
        "ffx gets every volume change as a set");
  check(findEvent(result.sequence.tracks[0], 0xA9, Category::Control) == nullptr,
        "ffx never gets fades");
}

void testRpnSensitivity() {
  using namespace akseq::codec::akao;
  // RPN 0, coarse 12: a half-range bend is 6 semitones.
  TrackBuilder t;
  t.pc(0, 0, 0);
  t.noteOn(0, 0, 60, 100);
  t.cc(0, 0, 101, 0);
  t.cc(0, 0, 100, 0);
  t.cc(0, 0, 6, 12);
  t.bend(16, 0, 8192 + 4096);
  t.noteOff(200, 0, 60);
  akseq::midi::MidiImportResult result;
  check(runImport(assemble(0, 48, {finish(t)}), result, ""), "the RPN file imports");
  const Event* slide = findEvent(result.sequence.tracks[0], 0xA4, Category::Control);
  check(slide != nullptr, "the bend became a PitchSlide");
  check(slide != nullptr && slide->raw[0] == 1, "the slide is instantaneous");
  check(slide != nullptr && static_cast<std::int8_t>(slide->raw[1]) == 6,
        "RPN 0 coarse 12 makes a half-range bend 6 semitones, got " +
            std::to_string(slide ? static_cast<int>(static_cast<std::int8_t>(slide->raw[1])) : -99));

  // GM's own default: the same bend without RPN is 1 semitone.
  TrackBuilder d;
  d.pc(0, 0, 0);
  d.noteOn(0, 0, 60, 100);
  d.bend(16, 0, 8192 + 4096);
  d.noteOff(200, 0, 60);
  result = akseq::midi::MidiImportResult{};
  check(runImport(assemble(0, 48, {finish(d)}), result, ""), "the default-sensitivity file imports");
  const Event* defaultSlide = findEvent(result.sequence.tracks[0], 0xA4, Category::Control);
  check(defaultSlide != nullptr && static_cast<std::int8_t>(defaultSlide->raw[1]) == 1,
        "GM's 2-semitone default makes the same bend 1 semitone");

  // A bend with nothing sounding is applied at the next note onset.
  TrackBuilder h;
  h.pc(0, 0, 0);
  h.cc(0, 0, 101, 0);
  h.cc(0, 0, 100, 0);
  h.cc(0, 0, 6, 12);
  h.bend(0, 0, 8192 + 4096);
  h.noteOn(48, 0, 60, 100);
  h.noteOff(200, 0, 60);
  result = akseq::midi::MidiImportResult{};
  check(runImport(assemble(0, 48, {finish(h)}), result, ""), "the held-bend file imports");
  const Event* held = findEvent(result.sequence.tracks[0], 0xA4, Category::Control);
  check(held != nullptr && held->tick == 48 && static_cast<std::int8_t>(held->raw[1]) == 6,
        "a bend held before a note-on plays the note bent");
}

void testSustainPedal() {
  using namespace akseq::codec::akao;
  TrackBuilder t;
  t.pc(0, 0, 0);
  t.noteOn(0, 0, 60, 100);
  t.cc(24, 0, 64, 127);
  t.noteOff(48, 0, 60);   // the key lifts, the pedal holds
  t.cc(96, 0, 64, 0);     // the pedal lifts: the note closes here
  akseq::midi::MidiImportResult result;
  check(runImport(assemble(0, 48, {finish(t)}), result, ""), "the sustain file imports");
  const Event* note = findNote(result.sequence.tracks[0]);
  check(note != nullptr && note->duration == 96,
        "the pedal holds the note to the pedal release, got duration " +
            std::to_string(note ? note->duration : -1));

  // Without the pedal the same file gives the plain key-off.
  TrackBuilder p;
  p.pc(0, 0, 0);
  p.noteOn(0, 0, 60, 100);
  p.noteOff(48, 0, 60);
  result = akseq::midi::MidiImportResult{};
  check(runImport(assemble(0, 48, {finish(p)}), result, ""), "the plain file imports");
  const Event* plain = findNote(result.sequence.tracks[0]);
  check(plain != nullptr && plain->duration == 48, "without the pedal the key-off ends the note");
}

void testBankSelectAndTrimming() {
  using namespace akseq::codec::akao;
  TrackBuilder t;
  t.cc(0, 0, 0, 1);  // bank MSB 1
  t.cc(0, 0, 32, 0); // bank LSB (kept, the match is by MSB)
  t.pc(0, 0, 0);     // GM 0 on bank 1 = the model's Bank 1 Piano
  t.noteOn(0, 0, 60, 100);
  t.noteOff(48, 0, 60);
  TrackBuilder u;
  u.pc(0, 1, 40);
  u.noteOn(0, 1, 67, 100);
  u.noteOff(48, 1, 67);
  akseq::midi::MidiImportResult result;
  check(runImport(assemble(1, 48, {finish(t), finish(u)}), result, ""), "the bank file imports");
  check(result.sequence.tracks.size() == 2,
        "two channels give two tracks — empty tracks are trimmed away entirely, got " +
            std::to_string(result.sequence.tracks.size()));
  const Event* pc = findEvent(result.sequence.tracks[0], 0xA1, Category::Control);
  check(pc != nullptr && pc->operand == 2,
        "bank MSB 1 + patch 0 matches the bank-1 instrument definition, got " +
            std::to_string(pc ? pc->operand : -1));
}

void testPolyphonyAndStealing() {
  using namespace akseq::codec::akao;
  TrackBuilder t;
  t.pc(0, 0, 0);
  t.noteOn(0, 0, 60, 100);
  t.noteOn(0, 0, 64, 100);
  t.noteOn(0, 0, 67, 100);
  t.noteOff(48, 0, 60);
  t.noteOff(48, 0, 64);
  t.noteOff(48, 0, 67);
  akseq::midi::MidiImportResult result;
  check(runImport(assemble(0, 48, {finish(t)}), result, ""), "the chord imports");
  check(result.sequence.tracks.size() == 3, "a three-note chord splits into three tracks");
  // THE DURATIONS TOO, not only the track count: the three note-offs land in onset order, which is the order
  // that used to delete the whole sounding tail (see testOverlappingNoteDurations). A chord whose notes are
  // all one tick long is the same defect as a melody whose notes cut off.
  int notes = 0;
  int full = 0;
  for (const auto& track : result.sequence.tracks) {
    for (const auto& e : track.events) {
      if (e.category != Category::Note) continue;
      ++notes;
      if (e.duration == 48) ++full;
    }
  }
  check(notes == 3 && full == 3,
        "every chord note keeps its full 48-tick length, got " + std::to_string(full) + " of " +
            std::to_string(notes));
}

// THE 2026-11-04 "notes cut off quickly" DEFECT (docs/153 §153.11i). A polyphonic channel released in
// ONSET order (the first-started note's note-off arrives first) made the importer's note-off handler call
// `sounding.erase(find_if(...), sounding.end())` — the RANGE overload — which deleted the released note AND
// every note still sounding after it in the list. Those notes' own note-offs then found no match, so their
// model events kept duration 0 and the Player cut them the instant they started. On the user's `test.mid`
// that was 53 of 209 notes at duration 0 and 59 shortened. Both release orders are asserted here so the
// fix cannot be a special case for one.
void testOverlappingNoteDurations() {
  using namespace akseq::codec::akao;
  {
    // FIFO: the oldest sounding note is released first — the defect's shape.
    TrackBuilder t;
    t.pc(0, 0, 0);
    t.noteOn(0, 0, 60, 100);
    t.noteOn(24, 0, 64, 100);
    t.noteOn(48, 0, 67, 100);
    t.noteOff(48, 0, 60);
    t.noteOff(72, 0, 64);
    t.noteOff(96, 0, 67);
    akseq::midi::MidiImportResult result;
    check(runImport(assemble(0, 48, {finish(t)}), result, ""), "fifo releases: the file imports");
    check(result.sequence.tracks.size() == 3, "fifo releases: three overlapping notes split into three tracks");
    int notes = 0;
    int full = 0;
    for (const auto& track : result.sequence.tracks) {
      for (const auto& e : track.events) {
        if (e.category != Category::Note) continue;
        ++notes;
        if (e.duration == 48) ++full;
      }
    }
    check(notes == 3 && full == 3,
          "fifo releases: every overlapping note keeps its full 48-tick length, got " + std::to_string(full) +
              " of " + std::to_string(notes));
  }
  {
    // LIFO: the newest note is released first. This order happened to work before the fix; it is asserted so
    // a future change to the sounding list cannot fix one order and break the other.
    TrackBuilder t;
    t.pc(0, 0, 0);
    t.noteOn(0, 0, 60, 100);
    t.noteOn(24, 0, 64, 100);
    t.noteOn(48, 0, 67, 100);
    t.noteOff(72, 0, 67);
    t.noteOff(96, 0, 64);
    t.noteOff(120, 0, 60);
    akseq::midi::MidiImportResult result;
    check(runImport(assemble(0, 48, {finish(t)}), result, ""), "lifo releases: the file imports");
    int notes = 0;
    int zero = 0;
    std::int32_t total = 0;
    for (const auto& track : result.sequence.tracks) {
      for (const auto& e : track.events) {
        if (e.category != Category::Note) continue;
        ++notes;
        total += e.duration;
        if (e.duration == 0) ++zero;
      }
    }
    // The three lengths are 24, 72 and 120 ticks (notes released at 72/96/120 from onsets 48/24/0).
    check(notes == 3 && zero == 0 && total == 216,
          "lifo releases: the three notes keep 24/72/120 ticks (no zero-length note), got total " +
              std::to_string(total) + " with " + std::to_string(zero) + " zero-length");
  }
}

// THE CONTROLLERS BELONG TO THEIR CHANNEL (2026-11-04 user question: "verify that the CC's are assigned to
// their appropriate channels/tracks"). The AKAO model has tracks and no channels, so the importer's job is:
// every CC of channel N lands on the model track(s) that channel N owns — and on none of another channel's.
// Three channels with distinct programs and distinct CC7/10/11/91 values and TIMES (so a leak cannot be
// mistaken for the same value on the right channel), one of them polyphonic (it owns two tracks and BOTH must
// carry its controllers), plus a CC 121 reset on channel 0. Expected mapping: CC7 -> 0xA3 Volume,
// CC11 -> 0xA8 Expression, CC10 -> 0xAA Pan, CC91 -> 0xC2 ReverbOn + 0xEA ReverbDepth, CC121 -> defaults.
//
// CC11 is asserted as a SUBSET because Expression is also where the importer bakes note VELOCITY at every
// note onset (docs/143 §3) — a velocity-derived 0xA8 is expected and is not a CC. Notes here use velocity 64
// so the baked value (32) cannot collide with any CC11 value used below (50/90/110) or with the reset
// default (127).
void testControllerAssignmentPerChannel() {
  using namespace akseq::codec::akao;
  TrackBuilder t;
  t.pc(0, 0, 0);   // channel 0: GM patch 0 -> model program 0
  t.pc(0, 1, 40);  // channel 1: GM patch 40 -> the fixture's "Violin" = model program 1
  t.pc(0, 2, 73);  // channel 2: no matching definition -> model program 73
  const std::uint8_t vel = 64;
  // Distinct state per channel at tick 0, and a later change on a DIFFERENT controller per channel.
  t.cc(0, 0, 7, 100);
  t.cc(0, 0, 10, 20);
  t.cc(0, 0, 11, 90);
  t.cc(0, 0, 91, 64);
  t.cc(0, 1, 7, 40);
  t.cc(0, 1, 10, 100);
  t.cc(0, 1, 11, 50);
  t.cc(0, 1, 91, 0);   // reverb OFF at tick 0: no C2/EA until the change below
  t.cc(0, 2, 7, 70);
  t.cc(0, 2, 10, 80);
  t.cc(0, 2, 11, 110);
  // NOTE: channel 2's reverb is set at tick 96, AFTER its tracks exist (so the walk itself emits it).
  t.noteOn(0, 0, 60, vel);
  t.noteOn(0, 1, 67, vel);
  t.noteOn(0, 2, 72, vel);
  t.noteOn(0, 2, 76, vel);  // channel 2 is polyphonic: it owns two tracks, both must carry its CCs
  t.cc(48, 0, 7, 30);
  t.cc(48, 1, 10, 30);
  t.cc(48, 2, 11, 60);
  t.noteOff(96, 0, 60);
  t.noteOff(96, 1, 67);
  t.noteOff(96, 2, 76);
  t.noteOn(96, 0, 62, vel);
  t.noteOn(96, 2, 79, vel);  // overlaps 72 -> the second channel-2 track
  t.cc(96, 2, 91, 90);       // channel 2 reverb ON here
  t.noteOff(192, 0, 62);
  t.cc(192, 0, 121, 0);      // reset all controllers on channel 0 -> CC7/11/10 defaults
  t.noteOff(192, 2, 72);
  t.noteOff(192, 2, 79);
  t.cc(192, 1, 91, 32);      // channel 1 reverb ON here, after the tick-0 OFF
  t.noteOn(192, 1, 65, vel);
  t.noteOff(288, 1, 65);
  t.cc(288, 2, 7, 10);
  t.noteOn(288, 2, 84, vel);
  t.noteOff(384, 2, 84);
  akseq::midi::MidiImportResult result;
  check(runImport(assemble(0, 48, {finish(t)}), result, ""), "cc assignment: the three-channel file imports");
  if (result.sequence.tracks.empty()) return;

  struct Expect {
    std::uint8_t opcode;
    std::vector<std::pair<std::int32_t, int>> events;  // (tick, operand); for C2 the operand is 0
  };
  auto expectedFor = [](int channel) {
    if (channel == 0) {
      return std::vector<Expect>{{0xA3, {{0, 100}, {48, 30}, {192, 100}}},
                                 {0xAA, {{0, 20}, {192, 64}}},
                                 {0xC2, {{0, 0}}},
                                 {0xEA, {{0, 64 << 7}}}};
    }
    if (channel == 1) {
      return std::vector<Expect>{{0xA3, {{0, 40}}},
                                 {0xAA, {{0, 100}, {48, 30}}},
                                 {0xC2, {{192, 0}}},
                                 {0xEA, {{192, 32 << 7}}}};
    }
    return std::vector<Expect>{{0xA3, {{0, 70}, {288, 10}}},
                               {0xAA, {{0, 80}}},
                               {0xC2, {{96, 0}}},
                               {0xEA, {{96, 90 << 7}}}};
  };
  // CC11 expectations are a subset of the 0xA8 stream (velocity is baked into the same opcode).
  auto expectedCc11 = [](int channel) {
    if (channel == 0) return std::vector<std::pair<std::int32_t, int>>{{0, 90}, {192, 127}};
    if (channel == 1) return std::vector<std::pair<std::int32_t, int>>{{0, 50}};
    return std::vector<std::pair<std::int32_t, int>>{{0, 110}, {48, 60}};
  };
  auto eventsOf = [](const Track& track, std::uint8_t opcode) {
    std::vector<std::pair<std::int32_t, int>> out;
    for (const Event& e : track.events) {
      if (e.category == Category::Control && e.opcode == opcode) out.emplace_back(e.tick, e.operand);
    }
    return out;
  };
  auto containsPair = [](const std::vector<std::pair<std::int32_t, int>>& haystack,
                         const std::pair<std::int32_t, int>& needle) {
    for (const auto& item : haystack) {
      if (item == needle) return true;
    }
    return false;
  };

  int channelTracks[3] = {0, 0, 0};
  int failures = 0;
  for (const Track& track : result.sequence.tracks) {
    int program = -1;
    for (const Event& e : track.events) {
      if (e.category == Category::Control && e.opcode == 0xA1) program = e.operand;
    }
    // 40 is resolved through the fixture's GM definitions to model program 1 (the Violin).
    const int channel = program == 0 ? 0 : (program == 1 ? 1 : (program == 73 ? 2 : -1));
    if (channel < 0) continue;
    ++channelTracks[channel];
    for (const Expect& want : expectedFor(channel)) {
      const auto got = eventsOf(track, want.opcode);
      if (got != want.events) {
        ++failures;
        std::printf("    FAIL: program %d (channel %d) opcode 0x%02X: expected %zu event(s), got %zu",
                    program, channel, want.opcode, want.events.size(), got.size());
        for (const auto& [tick, value] : got) std::printf(" (tick %d = %d)", tick, value);
        std::printf("\n");
      }
    }
    const auto expressions = eventsOf(track, 0xA8);
    for (const auto& cc11 : expectedCc11(channel)) {
      if (!containsPair(expressions, cc11)) {
        ++failures;
        std::printf("    FAIL: program %d (channel %d) lacks CC11 -> Expression %d at tick %d\n", program,
                    channel, cc11.second, cc11.first);
      }
    }
    // AND NO OTHER CHANNEL'S UNIQUE VALUES. The controller values and ticks above are per-channel distinct,
    // so a match here is a real cross-channel leak rather than a coincidence.
    for (int other = 0; other < 3; ++other) {
      if (other == channel) continue;
      for (const Expect& foreign : expectedFor(other)) {
        const auto got = eventsOf(track, foreign.opcode);
        for (const auto& [tick, value] : foreign.events) {
          if (containsPair(got, {tick, value})) {
            ++failures;
            std::printf("    FAIL: channel %d's track carries channel %d's 0x%02X %d at tick %d\n", channel,
                        other, foreign.opcode, value, tick);
          }
        }
      }
      for (const auto& cc11 : expectedCc11(other)) {
        if (containsPair(expressions, cc11)) {
          ++failures;
          std::printf("    FAIL: channel %d's track carries channel %d's CC11 %d at tick %d\n", channel, other,
                      cc11.second, cc11.first);
        }
      }
    }
  }
  check(failures == 0, "cc assignment: every controller lands on its own channel's tracks at the right tick");
  check(channelTracks[0] == 1 && channelTracks[1] == 1 && channelTracks[2] == 2,
        "cc assignment: channels 0/1 own one track and the polyphonic channel 2 owns two, got " +
            std::to_string(channelTracks[0]) + "/" + std::to_string(channelTracks[1]) + "/" +
            std::to_string(channelTracks[2]));
}
// THE CLOUD SMILES DEFECT AT MODEL LEVEL (docs/153 §153.11k): two single-patch source tracks share one
// MIDI channel and alternate, exactly like the user's channel 0 (Flute Alt GM 73 / Trumpet GM 56 / Harp
// GM 46). Each part must keep its own lane and the lane must carry exactly ONE program: before the fix
// the second part's Program Change was fanned onto the first part's lane and re-voiced its later notes.
void testSourceTrackPatchesAndLaneImmutability() {
  using namespace akseq::codec::akao;
  using namespace akseq::config;
  // The FF7 catalogue's own numbers for these two GM patches: GM 73 = program 46 "flute", GM 56 =
  // program 49 "trumpet". A caller-built model keeps this test independent of the shared Fixture (and of
  // the other tests' expectation that GM 73 is UNKNOWN to it).
  InstrumentModel model = modelFromBank(128, InstrumentNames{});
  {
    auto* flute = const_cast<Instrument*>(model.instrumentForProgram(46));
    check(flute != nullptr, "source parts: the model has the FF7 flute row");
    if (flute != nullptr) {
      flute->name = "flute";
      flute->generalMidiPatch = 73;
      flute->generalMidiBank = 0;
    }
    auto* trumpet = const_cast<Instrument*>(model.instrumentForProgram(49));
    check(trumpet != nullptr, "source parts: the model has the FF7 trumpet row");
    if (trumpet != nullptr) {
      trumpet->name = "trumpet";
      trumpet->generalMidiPatch = 56;
      trumpet->generalMidiBank = 0;
    }
  }
  TrackBuilder a;
  a.trackName(0, "Part A (flute)");
  a.pc(0, 0, 73);
  a.noteOn(0, 0, 60, 100);
  a.noteOff(48, 0, 60);
  a.noteOn(48, 0, 62, 100);
  a.noteOff(96, 0, 62);
  a.noteOn(96, 0, 64, 100);
  a.noteOff(144, 0, 64);
  a.noteOn(144, 0, 65, 100);
  a.noteOff(192, 0, 65);
  TrackBuilder b;
  b.trackName(0, "Part B (trumpet)");
  b.pc(0, 0, 56);
  b.noteOn(192, 0, 67, 100);
  b.noteOff(240, 0, 67);
  b.noteOn(240, 0, 69, 100);
  b.noteOff(288, 0, 69);
  std::string err;
  akseq::midi::MidiImportResult result;
  check(runImportWithModel(assemble(1, 48, {finish(a), finish(b)}), model, result, "ff7", &err),
        "source parts: the two-track one-channel file imports: " + err);
  check(result.sequence.tracks.size() == 2,
        "source parts: two parts on one MIDI channel keep two lanes, got " +
            std::to_string(result.sequence.tracks.size()));

  bool fluteLaneFound = false;
  bool trumpetLaneFound = false;
  bool laneWithTwoPrograms = false;
  int lanesWithProgramChange = 0;
  for (const Track& track : result.sequence.tracks) {
    int pcs = 0;
    int program = -1;
    bool hasFluteKey = false;
    bool hasTrumpetKey = false;
    for (const Event& event : track.events) {
      if (event.category == Category::Control && event.opcode == 0xA1) {
        ++pcs;
        if (program >= 0 && event.operand != program) laneWithTwoPrograms = true;
        program = event.operand;
      }
      if (event.category == Category::Note) {
        if (event.key == 60) hasFluteKey = true;
        if (event.key == 67) hasTrumpetKey = true;
      }
    }
    if (pcs > 0) ++lanesWithProgramChange;
    if (hasFluteKey) {
      fluteLaneFound = true;
      check(program == 46, "source parts: the flute part's lane carries FF7 program 46 (its own GM 73), got " +
                               std::to_string(program));
      check(!hasTrumpetKey, "source parts: the flute lane does not also hold the trumpet's notes");
    }
    if (hasTrumpetKey) {
      trumpetLaneFound = true;
      check(program == 49, "source parts: the trumpet part's lane carries FF7 program 49 (its own GM 56), got " +
                               std::to_string(program));
      check(!hasFluteKey, "source parts: the trumpet lane does not also hold the flute's notes");
    }
  }
  check(fluteLaneFound && trumpetLaneFound, "source parts: both parts' notes arrive");
  check(lanesWithProgramChange == 2, "source parts: each lane gets its own Program Change, got " +
                                         std::to_string(lanesWithProgramChange));
  check(!laneWithTwoPrograms, "source parts: no lane carries two programs (the re-voicing defect)");
  check(result.sequence.noteCount == 6, "source parts: all six notes are imported, got " +
                                            std::to_string(result.sequence.noteCount));

  const std::string report = reportText(result);
  check(report.find("patch: source track 0 \"Part A (flute)\": GM 73 bank 0 -> program 46 \"flute\"") !=
            std::string::npos,
        "source parts: the report names the flute part, its GM pair and the program it resolved to");
  check(report.find("patch: source track 1 \"Part B (trumpet)\": GM 56 bank 0 -> program 49 \"trumpet\"") !=
            std::string::npos,
        "source parts: the report names the trumpet part, its GM pair and the program it resolved to");
  check(report.find("a used lane never changes program") != std::string::npos,
        "source parts: the report states the lane immutability law");
}

// THE PATCH REPORT THE USER ASKED FOR (docs/153 §153.11k): GM 48 is claimed by six FF7 instruments (the
// six string sounds, banks 0..5); the old line said "22 of 22 resolved" and named nothing. The report must
// name the resolved program AND its instrument AND all six claimants.
void testGmAmbiguityReportNamesCandidates() {
  using namespace akseq::codec::akao;
  using namespace akseq::config;
  InstrumentModel model = modelFromBank(128, InstrumentNames{});
  struct Row {
    int program;
    int bank;
    const char* name;
  };
  const Row rows[] = {{42, 0, "strings"}, {60, 1, "gSTR"},     {62, 2, "Jstr"},
                      {67, 3, "Jstr"},    {83, 4, "stringsN"}, {84, 5, "stringsF"}};
  for (const Row& row : rows) {
    auto* instrument = const_cast<Instrument*>(model.instrumentForProgram(row.program));
    check(instrument != nullptr, "GM 48: the model has program " + std::to_string(row.program));
    if (instrument == nullptr) continue;
    instrument->generalMidiPatch = 48;
    instrument->generalMidiBank = row.bank;
    instrument->name = row.name;
  }
  TrackBuilder t;
  t.trackName(0, "Strings 1");
  t.pc(0, 7, 48);
  t.noteOn(0, 7, 60, 100);
  t.noteOff(96, 7, 60);
  t.noteOn(96, 7, 64, 100);
  t.noteOff(192, 7, 64);
  std::string err;
  akseq::midi::MidiImportResult result;
  check(runImportWithModel(assemble(0, 48, {finish(t)}), model, result, "ff7", &err),
        "GM 48: the strings file imports: " + err);
  check(result.sequence.tracks.size() == 1, "GM 48: the two-note part is one lane, got " +
                                                std::to_string(result.sequence.tracks.size()));
  const Event* pc = findEvent(result.sequence.tracks[0], 0xA1, Category::Control);
  check(pc != nullptr && pc->operand == 42,
        "GM 48: bank 0 resolves to the first claimant, program 42 (got " +
            std::to_string(pc != nullptr ? pc->operand : -1) + ")");

  const std::string report = reportText(result);
  check(report.find("patches: 1 program change(s) on 1 source track(s), 1 resolved through the "
                    "instrument definitions' GM settings (catalogue not named)") != std::string::npos,
        "GM 48: the summary counts the change, the resolution, and that no catalogue was named");
  check(report.find("patch: source track 0 \"Strings 1\": GM 48 bank 0 -> program 42 \"strings\"") !=
            std::string::npos,
        "GM 48: the per-track line names the source and the resolved instrument");
  check(report.find("patch ambiguity: GM 48 bank 0 -> program 42 \"strings\"") != std::string::npos,
        "GM 48: the ambiguity line names the resolution it made");
  check(report.find("6 instruments claim GM 48") != std::string::npos,
        "GM 48: the ambiguity line counts all six claimants");
  check(report.find("60 gSTR (bank 1)") != std::string::npos &&
            report.find("84 stringsF (bank 5)") != std::string::npos,
        "GM 48: the ambiguity line names the other claimants and their banks");
}

// THE BARE-LAUNCH DEFECT, PINNED IN THE CORE (docs/160). On a first launch no song has ever loaded, so the
// shell handed the importer an EMPTY instrument model. Nothing could resolve the file's GM programs, so the
// raw GM number was written as the program -- which is the only honest number when no catalogue declares the
// patch -- but the report said "resolved" and the modal showed `program 57` with no instrument. The core now
// (a) still writes the file's own number and (b) counts the unresolved changes, so the shell can tell the user
// that the number is a GM number rather than a resolved driver program.
void testEmptyModelKeepsTheGmNumberAndReportsItUnresolved() {
  using namespace akseq::codec::akao;
  const akseq::config::InstrumentModel emptyModel;  // exactly what a bare launch holds
  TrackBuilder t;
  t.trackName(0, "Trombone");
  t.pc(0, 0, 57);
  t.noteOn(0, 0, 60, 100);
  t.noteOff(48, 0, 60);
  std::string err;
  akseq::midi::MidiImportResult result;
  check(runImportWithModel(assemble(0, 48, {finish(t)}), emptyModel, result, "ff7", &err),
        "empty model: the program-change file imports: " + err);
  const Event* pc = findEvent(result.sequence.tracks[0], 0xA1, Category::Control);
  check(pc != nullptr && pc->operand == 57,
        "empty model: GM 57 is written as program 57, got " +
            std::to_string(pc != nullptr ? pc->operand : -1));
  const std::string report = reportText(result);
  check(report.find("patches: 1 program change(s) on 1 source track(s), 0 resolved through the "
                    "instrument definitions' GM settings (catalogue not named)") != std::string::npos,
        "empty model: the summary resolves nothing and says no catalogue was named");
  check(report.find("patches: 1 program change(s) found no instrument for their GM patch; the GM number "
                    "was written as the program (each is named below)") != std::string::npos,
        "empty model: the unresolved summary counts the change");
  check(report.find("patch: source track 0 \"Trombone\": GM 57 bank 0 -> no instrument declares this GM "
                    "patch (the GM number is used as the program)") != std::string::npos,
        "empty model: the per-change line says why the GM number itself was written");
  bool appliedLine = false;
  for (const std::string& line : result.applied) {
    if (line == "patches: catalogue not named") appliedLine = true;
  }
  check(appliedLine, "empty model: the applied line says the catalogue is not named");
}

// A CATALOGUE THAT DECLARES THE PATCH RESOLVES IT (docs/160). The trombone is this project's own example:
// FF7 program 33 is "trombone" and its instrument definitions declare GM patch 57, so a MIDI file that
// selects GM 57 must be written as program 33, not as 57.
void testCatalogueResolvesTheGmPatchToItsProgram() {
  using namespace akseq::codec::akao;
  using namespace akseq::config;
  InstrumentModel model = modelFromBank(128, InstrumentNames{});
  auto* trombone = const_cast<Instrument*>(model.instrumentForProgram(33));
  check(trombone != nullptr, "catalogue: the model has program 33");
  if (trombone != nullptr) {
    trombone->name = "trombone";
    trombone->generalMidiPatch = 57;
    trombone->generalMidiBank = 0;
  }
  TrackBuilder t;
  t.trackName(0, "Trombone");
  t.pc(0, 0, 57);
  t.noteOn(0, 0, 60, 100);
  t.noteOff(48, 0, 60);
  akseq::midi::MidiImportOptions options;
  options.targetDriverId = "ff7";
  akseq::midi::MidiImportResult result;
  std::string err;
  check(runImportWithOptions(assemble(0, 48, {finish(t)}), model, options, result, &err),
        "catalogue: the file imports: " + err);
  const Event* pc = findEvent(result.sequence.tracks[0], 0xA1, Category::Control);
  check(pc != nullptr && pc->operand == 33,
        "catalogue: GM 57 resolves to program 33 (the trombone), got " +
            std::to_string(pc != nullptr ? pc->operand : -1));
  const std::string report = reportText(result);
  check(report.find("GM 57 bank 0 -> program 33 \"trombone\"") != std::string::npos,
        "catalogue: the per-change line names the resolved program and its instrument");
  check(report.find("found no instrument") == std::string::npos,
        "catalogue: a resolved change produces no unresolved summary");
}

// THE HEADER NAMES THE CATALOGUE IN FORCE (docs/160). The importer receives a resolved model and cannot know
// which table produced it, so the label the caller passes is quoted in the patches header -- the line a user
// reads to tell "the FF7 catalogue matched GM 73 to program 46" from "the GM number was written as-is".
void testPatchHeaderNamesTheCatalogueInForce() {
  using namespace akseq::codec::akao;
  Fixture fix;
  TrackBuilder t;
  t.trackName(0, "Piano");
  t.pc(0, 0, 0);  // the fixture's GM 0 is program 0 "Grand Piano"
  t.noteOn(0, 0, 60, 100);
  t.noteOff(48, 0, 60);
  akseq::midi::MidiImportOptions options;
  options.targetDriverId = "ff7";
  options.choices.patches.catalogLabel = "test catalogue";
  akseq::midi::MidiImportResult result;
  std::string err;
  check(runImportWithOptions(assemble(0, 48, {finish(t)}), fix.model, options, result, &err),
        "label: the file imports: " + err);
  const std::string report = reportText(result);
  check(report.find("patches: 1 program change(s) on 1 source track(s), 1 resolved through test "
                    "catalogue") != std::string::npos,
        "label: the patches header names the catalogue the caller passed");
  bool appliedLine = false;
  for (const std::string& line : result.applied) {
    if (line == "patches: catalogue = test catalogue") appliedLine = true;
  }
  check(appliedLine, "label: the applied line names the catalogue");
}

// THE STANDARD GM NUMBERING AS THE FALLBACK CATALOGUE (docs/160): program N IS GM patch N, so an import
// through `standardGeneralMidiModel` writes the file's own GM numbers unchanged. That is the honest answer
// for a target with no program-indexed instrument list (an IT/SF2-oriented export), and it is what makes the
// Impulse Tracker instrument header's MIDI-program field agree with the file.
void testGeneralMidiCatalogueWritesTheGmNumberUnchanged() {
  using namespace akseq::codec::akao;
  using namespace akseq::config;
  const InstrumentModel gmModel = standardGeneralMidiModel();
  check(gmModel.instruments.size() == 175,
        "GM numbering: the catalogue has 128 programs and 47 kit pieces, got " +
            std::to_string(gmModel.instruments.size()));
  TrackBuilder t;
  t.trackName(0, "Trombone part");
  t.pc(0, 0, 57);
  t.noteOn(0, 0, 60, 100);
  t.noteOff(48, 0, 60);
  akseq::midi::MidiImportOptions options;
  options.targetDriverId = "ff7";
  options.choices.patches.catalogLabel = "the standard General MIDI numbering";
  akseq::midi::MidiImportResult result;
  std::string err;
  check(runImportWithOptions(assemble(0, 48, {finish(t)}), gmModel, options, result, &err),
        "GM numbering: the file imports: " + err);
  const Event* pc = findEvent(result.sequence.tracks[0], 0xA1, Category::Control);
  check(pc != nullptr && pc->operand == 57,
        "GM numbering: program 57 is GM patch 57, so the file's number is written unchanged, got " +
            std::to_string(pc != nullptr ? pc->operand : -1));
  const std::string report = reportText(result);
  check(report.find("patches: 1 program change(s) on 1 source track(s), 1 resolved through the standard "
                    "General MIDI numbering") != std::string::npos,
        "GM numbering: the header names the GM catalogue the caller passed");
  check(report.find("GM 57 bank 0 -> program 57 \"Trombone\"") != std::string::npos,
        "GM numbering: the per-change line names the GM program and GM's own instrument name");
}

// THE USER'S SLUR REQUEST AT MODEL LEVEL (docs/153 §153.11k): a monophonic legato part gets the driver's
// 0xCC/0xCD pair around each run; the 1-tick rescue gaps are closed so the run is a real retune; a chord
// and a held voice under a moving line are refused with the reason in the report; the choice Off writes
// nothing.
void testAutoSlurInference() {
  using namespace akseq::codec::akao;
  Fixture fix;
  // A string-like part whose legato notes are written ONE model tick apart, which is exactly the shape
  // the user's 72-TPQ file acquires at the model's 48 PPQN. The gap after tick 144 is a real rest.
  TrackBuilder strings;
  strings.trackName(0, "Strings");
  strings.noteOn(0, 0, 60, 100);
  strings.noteOff(47, 0, 60);
  strings.noteOn(48, 0, 62, 100);
  strings.noteOff(95, 0, 62);
  strings.noteOn(96, 0, 64, 100);
  strings.noteOff(144, 0, 64);
  strings.noteOn(192, 0, 65, 100);
  strings.noteOff(240, 0, 65);
  strings.noteOn(240, 0, 67, 100);
  strings.noteOff(288, 0, 67);
  std::string err;
  akseq::midi::MidiImportResult result;
  check(runImport(assemble(0, 48, {finish(strings)}), result, "ff7", &err),
        "auto-slur: the legato part imports: " + err);
  check(result.sequence.tracks.size() == 1,
        "auto-slur: one monophonic part stays one lane, got " +
            std::to_string(result.sequence.tracks.size()));
  const Track& lane = result.sequence.tracks[0];
  check(countEvents(lane, 0xCC, Category::Control) == 2,
        "auto-slur: two runs are framed by two SlurOn, got " +
            std::to_string(countEvents(lane, 0xCC, Category::Control)));
  check(countEvents(lane, 0xCD, Category::Control) == 2,
        "auto-slur: and two SlurOff, got " + std::to_string(countEvents(lane, 0xCD, Category::Control)));
  bool slurOnAt0 = false;
  bool slurOnAt192 = false;
  bool slurOffAt144 = false;
  bool slurOffAt288 = false;
  for (const Event& event : lane.events) {
    if (event.category != Category::Control) continue;
    if (event.opcode == 0xCC && event.tick == 0) slurOnAt0 = true;
    if (event.opcode == 0xCC && event.tick == 192) slurOnAt192 = true;
    if (event.opcode == 0xCD && event.tick == 144) slurOffAt144 = true;
    if (event.opcode == 0xCD && event.tick == 288) slurOffAt288 = true;
  }
  check(slurOnAt0 && slurOnAt192, "auto-slur: each run's SlurOn sits on its first note's tick");
  check(slurOffAt144 && slurOffAt288,
        "auto-slur: each SlurOff sits at the run's LAST note end (the retune window, not its start)");
  const Event* first = findNoteAt(lane, 0);
  const Event* second = findNoteAt(lane, 48);
  check(first != nullptr && first->duration == 48,
        "auto-slur: the one-tick rescue gap is closed so the first note reaches the second's onset");
  check(second != nullptr && second->duration == 48, "auto-slur: the second note is closed into the third");
  const std::string report = reportText(result);
  check(report.find("slur: wrote 2 run(s), 5 note(s) slurred") != std::string::npos,
        "auto-slur: the report counts the runs and slurred notes");
  check(report.find("closed 2 one-tick legato gap(s)") != std::string::npos,
        "auto-slur: the report names the closed rescue gaps");

  // A CHORD refuses the whole part: two notes on one tick are two voices, and one slur retunes one.
  {
    TrackBuilder chord;
    chord.trackName(0, "Piano");
    chord.noteOn(0, 0, 60, 100);
    chord.noteOn(0, 0, 64, 100);
    chord.noteOff(96, 0, 60);
    chord.noteOff(96, 0, 64);
    akseq::midi::MidiImportResult chordResult;
    check(runImport(assemble(0, 48, {finish(chord)}), chordResult, "ff7", &err),
          "auto-slur: the chord part imports: " + err);
    check(countAcrossTracks(chordResult.sequence, 0xCC) == 0 &&
              countAcrossTracks(chordResult.sequence, 0xCD) == 0,
          "auto-slur: a chordal part gets no slur commands");
    check(reportText(chordResult).find("refused - two notes start on tick 0") != std::string::npos,
          "auto-slur: the chord refusal names the chord");
  }

  // A HELD VOICE UNDER A MOVING LINE is also refused: the first note is still sounding when the third
  // starts, which one track cannot voice as a slur.
  {
    TrackBuilder held;
    held.trackName(0, "Harp");
    held.noteOn(0, 0, 60, 100);
    held.noteOn(48, 0, 62, 100);
    held.noteOn(96, 0, 64, 100);
    held.noteOff(96, 0, 62);
    held.noteOff(144, 0, 64);
    held.noteOff(300, 0, 60);
    akseq::midi::MidiImportResult heldResult;
    check(runImport(assemble(0, 48, {finish(held)}), heldResult, "ff7", &err),
          "auto-slur: the overlapping part imports: " + err);
    check(countAcrossTracks(heldResult.sequence, 0xCC) == 0,
          "auto-slur: an overlapping part gets no slur commands");
    check(reportText(heldResult).find("still sounds when the note at tick") != std::string::npos,
          "auto-slur: the overlap refusal says which held note blocks it");
  }

  // The choice Off writes no inferred slur, and says so in the applied lines.
  {
    akseq::midi::MidiImportOptions options;
    options.targetDriverId = "ff7";
    options.choices.autoSlur = akseq::midi::MidiAutoSlur::Off;
    akseq::midi::MidiImportResult offResult;
    check(runImportWithOptions(assemble(0, 48, {finish(strings)}), fix.model, options, offResult,
                               &err),
          "auto-slur: the Off choice imports: " + err);
    check(countAcrossTracks(offResult.sequence, 0xCC) == 0,
          "auto-slur: Off writes no inferred SlurOn");
    bool saidOff = false;
    for (const std::string& line : offResult.applied) {
      if (line.find("slur: auto-inference off") != std::string::npos) saidOff = true;
    }
    check(saidOff, "auto-slur: the applied line says auto-inference is off");
  }

  // AN OVERLAPPING ONE-VOICE PART IS MERGED ONTO ONE LANE, and the merge leaves exactly ONE Program
  // Change on that lane: two identical birth PCs read like the old double-PC defect even though the
  // operands are the same. This is the Cloud Smiles strings case (two lanes before the merge).
  {
    TrackBuilder overlapping;
    overlapping.trackName(0, "Strings merge");
    overlapping.pc(0, 0, 40);  // GM 40 = the fixture's violin, program 1
    overlapping.noteOn(0, 0, 60, 100);
    overlapping.noteOn(50, 0, 62, 100);
    overlapping.noteOff(60, 0, 60);
    overlapping.noteOff(110, 0, 62);
    overlapping.noteOn(110, 0, 64, 100);
    overlapping.noteOff(160, 0, 64);
    akseq::midi::MidiImportResult merged;
    check(runImport(assemble(0, 48, {finish(overlapping)}), merged, "ff7", &err),
          "auto-slur: the overlapping part imports: " + err);
    check(merged.sequence.tracks.size() == 1,
          "auto-slur: the legato-overlapping part is merged onto one lane, got " +
              std::to_string(merged.sequence.tracks.size()));
    const Track& mergedLane = merged.sequence.tracks[0];
    check(countEvents(mergedLane, 0xA1, Category::Control) == 1,
          "auto-slur: the merged lane keeps exactly one Program Change, got " +
              std::to_string(countEvents(mergedLane, 0xA1, Category::Control)));
    check(countEvents(mergedLane, 0xCC, Category::Control) == 1 &&
              countEvents(mergedLane, 0xCD, Category::Control) == 1,
          "auto-slur: the merged part's three legato notes become one slur run");
    const Event* trimmed = findNoteAt(mergedLane, 0);
    check(trimmed != nullptr && trimmed->duration == 50,
          "auto-slur: the merge trims the overlap to the next onset");
  }
}

void testOldApiShim() {
  Fixture fix;
  TrackBuilder t;
  t.tempo(0, 500000);
  t.noteOn(0, 0, 60, 100);
  t.noteOff(48, 0, 60);
  check(writeBytes(kTmp, assemble(0, 48, {finish(t)})), "temp file written");
  akseq::codec::akao::Sequence seq;
  std::string err;
  akseq::edit::NoteVelocities velocities;
  std::vector<std::string> report;
  const bool ok = akseq::midi::importMidi(kTmp, seq, fix.model, &err, &velocities, &report);
  fs::remove(kTmp);
  check(ok, "the old importMidi signature still works: " + err);
  check(seq.noteCount == 1, "and imports the note");
  check(!report.empty(), "and hands back the report");
}

void testVibratoMapping() {
  using namespace akseq::codec::akao;
  Fixture fix;
  TrackBuilder t;
  t.pc(0, 0, 0);
  t.noteOn(0, 0, 60, 100);
  t.cc(48, 0, 1, 0);    // modulation still off a beat in
  t.cc(96, 0, 1, 100);  // ... and then it turns on: the user's "delay and vibrato later" case
  t.cc(120, 0, 1, 110);
  t.noteOff(240, 0, 60);
  const std::vector<std::uint8_t> bytes = assemble(0, 48, {finish(t)});
  check(writeBytes(kTmp, bytes), "vibrato: temp file written");

  auto countAcrossTracks = [](const akseq::codec::akao::Sequence& seq, std::uint8_t opcode) {
    int n = 0;
    for (const auto& track : seq.tracks) {
      for (const auto& e : track.events) {
        if (e.opcode == opcode) ++n;
      }
    }
    return n;
  };
  auto firstEvent = [](const akseq::codec::akao::Sequence& seq,
                       std::uint8_t opcode) -> const akseq::codec::akao::Event* {
    for (const auto& track : seq.tracks) {
      for (const auto& e : track.events) {
        if (e.opcode == opcode) return &e;
      }
    }
    return nullptr;
  };

  // 1. The default choice drops CC 1, exactly as the old import did.
  {
    akseq::midi::MidiImportResult result;
    std::string err;
    akseq::midi::MidiImportOptions options;
    check(akseq::midi::importMidiFile(kTmp, fix.model, options, result, &err),
          "vibrato: default import runs: " + err);
    check(countAcrossTracks(result.sequence, 0xB4) == 0, "vibrato: default writes no 0xB4");
  }

  // 2. ff7 + driver vibrato + detected delay: one arm at the detected 96 ticks, depth from CC 1.
  {
    akseq::midi::MidiImportResult result;
    std::string err;
    akseq::midi::MidiImportOptions options;
    options.targetDriverId = "ff7";
    options.choices.vibrato.how = akseq::midi::MidiEffectChoice::Native;
    check(akseq::midi::importMidiFile(kTmp, fix.model, options, result, &err),
          "vibrato: native import runs: " + err);
    const auto* arm = firstEvent(result.sequence, 0xB4);
    check(arm != nullptr, "vibrato: a 0xB4 arm was written");
    if (arm != nullptr) {
      check(arm->raw[0] == 96,
            "vibrato: the detected delay is 96 ticks, got " + std::to_string(arm->raw[0]));
      check(arm->raw[1] == 1, "vibrato: a depth-automation stream keeps the default rate code 1");
      check(arm->raw[2] == 6, "vibrato: the default shape is the sine form 6");
    }
    check(countAcrossTracks(result.sequence, 0xB5) >= 2,
          "vibrato: depth events follow the CC 1 stream");
    bool reportLine = false;
    for (const std::string& line : result.report) {
      if (line.find("CC 1 mapped") != std::string::npos) reportLine = true;
    }
    check(reportLine, "vibrato: the report names the mapping and the delay");
  }

  // 3. Delay modes: zero and custom are honoured.
  {
    akseq::midi::MidiImportResult result;
    akseq::midi::MidiImportOptions options;
    options.targetDriverId = "ff7";
    options.choices.vibrato.how = akseq::midi::MidiEffectChoice::Native;
    options.choices.vibrato.delayMode = akseq::midi::MidiVibratoChoice::DelayMode::Zero;
    check(akseq::midi::importMidiFile(kTmp, fix.model, options, result), "vibrato: zero-delay runs");
    const auto* arm = firstEvent(result.sequence, 0xB4);
    check(arm != nullptr && arm->raw[0] == 0, "vibrato: delay 0 starts the LFO with the note");

    akseq::midi::MidiImportResult custom;
    options.choices.vibrato.delayMode = akseq::midi::MidiVibratoChoice::DelayMode::Custom;
    options.choices.vibrato.customDelay = 24;
    check(akseq::midi::importMidiFile(kTmp, fix.model, options, custom),
          "vibrato: custom-delay runs");
    const auto* customArm = firstEvent(custom.sequence, 0xB4);
    check(customArm != nullptr && customArm->raw[0] == 24, "vibrato: the custom delay is written");
  }

  // 4. A target with no vibrato (ffx) refuses the native form instead of writing a command it drops.
  {
    akseq::midi::MidiImportResult result;
    std::string err;
    akseq::midi::MidiImportOptions options;
    options.targetDriverId = "ffx";
    options.choices.vibrato.how = akseq::midi::MidiEffectChoice::Native;
    check(akseq::midi::importMidiFile(kTmp, fix.model, options, result, &err),
          "vibrato: ffx import runs: " + err);
    check(countAcrossTracks(result.sequence, 0xB4) == 0, "vibrato: ffx writes no 0xB4");
    bool droppedLine = false;
    for (const std::string& line : result.applied) {
      if (line.find("no vibrato command") != std::string::npos) droppedLine = true;
    }
    check(droppedLine, "vibrato: the report says the target has no vibrato command");
  }

  fs::remove(kTmp);
}

void testPitchSlideMapping() {
  using namespace akseq::codec::akao;
  Fixture fix;
  TrackBuilder t;
  // The file declares a 12-semitone bend range (RPN 0), then slides the wheel full up over four steps.
  t.cc(0, 0, 101, 0);
  t.cc(0, 0, 100, 0);
  t.cc(0, 0, 6, 12);
  t.cc(0, 0, 38, 0);
  t.pc(0, 0, 0);
  t.noteOn(0, 0, 60, 100);
  const std::uint16_t wheel[] = {8192, 10240, 12288, 14336, 16128};
  for (int i = 0; i < 5; ++i) t.bend(static_cast<std::uint32_t>(24 + i * 24), 0, wheel[i]);
  t.noteOff(240, 0, 60);
  const std::vector<std::uint8_t> bytes = assemble(0, 48, {finish(t)});
  check(writeBytes(kTmp, bytes), "pitch: temp file written");

  auto collect = [](const akseq::codec::akao::Sequence& seq, std::uint8_t opcode) {
    std::vector<const akseq::codec::akao::Event*> found;
    for (const auto& track : seq.tracks) {
      for (const auto& e : track.events) {
        if (e.opcode == opcode) found.push_back(&e);
      }
    }
    return found;
  };

  // 1. Default (Match current behaviour): every bend is an instant 0xA4 + 0xD8 step.
  {
    akseq::midi::MidiImportResult result;
    akseq::midi::MidiImportOptions options;
    options.targetDriverId = "ff7";
    check(akseq::midi::importMidiFile(kTmp, fix.model, options, result), "pitch: default runs");
    const auto slides = collect(result.sequence, 0xA4);
    check(slides.size() == 4, "pitch: the default writes one instant step per moving bend, got " +
                                  std::to_string(slides.size()));
    bool instant = true;
    for (const auto* slide : slides) {
      if (slide->raw[0] != 1) instant = false;
    }
    check(instant, "pitch: every default step has the instant length 1");
  }

  // 2. ff7 + driver slide: ONE length-carrying 0xA4 for the whole gesture, with the 12-semitone step.
  {
    akseq::midi::MidiImportResult result;
    akseq::midi::MidiImportOptions options;
    options.targetDriverId = "ff7";
    options.choices.pitch.how = akseq::midi::MidiEffectChoice::Native;
    check(akseq::midi::importMidiFile(kTmp, fix.model, options, result), "pitch: native slide runs");
    const auto slides = collect(result.sequence, 0xA4);
    check(slides.size() == 1, "pitch: the gesture is written as one 0xA4, got " +
                                  std::to_string(slides.size()));
    if (!slides.empty()) {
      check(slides[0]->raw[0] == 96, "pitch: the slide carries its 96-tick length, got " +
                                         std::to_string(slides[0]->raw[0]));
      check(slides[0]->raw[1] == 12, "pitch: and its 12-semitone step");
    }
    const auto tunings = collect(result.sequence, 0xD8);
    check(!tunings.empty() && tunings.back()->operand == -4,
          "pitch: the residual tuning lands the last point exactly (-4 units)");
    check(!tunings.empty() && tunings.back()->tick == 120,
          "pitch: the residual is written at the gesture's end");
    bool applied = false;
    for (const std::string& line : result.applied) {
      if (line.find("pitch: 1 slide gesture") != std::string::npos) applied = true;
    }
    check(applied, "pitch: the applied line says the slide was folded");
  }

  // 3. A target without a pitch-slide command falls back to instant steps and says so.
  {
    akseq::midi::MidiImportResult result;
    akseq::midi::MidiImportOptions options;
    options.targetDriverId = "ffx";
    options.choices.pitch.how = akseq::midi::MidiEffectChoice::Native;
    check(akseq::midi::importMidiFile(kTmp, fix.model, options, result), "pitch: ffx runs");
    check(collect(result.sequence, 0xA4).size() == 4,
          "pitch: ffx keeps the per-event instant steps");
    bool saysSo = false;
    for (const std::string& line : result.applied) {
      if (line.find("no pitch-slide command") != std::string::npos) saysSo = true;
    }
    check(saysSo, "pitch: the applied line names the target's missing command");
  }

  fs::remove(kTmp);
}

void testPedalAftertouchLegatoReset() {
  using namespace akseq::codec::akao;
  Fixture fix;

  auto collect = [](const akseq::codec::akao::Sequence& seq, std::uint8_t opcode) {
    std::vector<const akseq::codec::akao::Event*> found;
    for (const auto& track : seq.tracks) {
      for (const auto& e : track.events) {
        if (e.opcode == opcode) found.push_back(&e);
      }
    }
    return found;
  };

  // 1. Sustain pedal as model 0xFB events (only where the target keeps the pedal: ffx's row does).
  {
    TrackBuilder t;
    t.pc(0, 0, 0);
    t.noteOn(0, 0, 60, 100);
    t.cc(12, 0, 64, 127);
    t.noteOff(24, 0, 60);
    t.cc(48, 0, 64, 0);
    check(writeBytes(kTmp, assemble(0, 48, {finish(t)})), "pedal: temp file written");
    akseq::midi::MidiImportResult result;
    akseq::midi::MidiImportOptions options;
    options.targetDriverId = "ffx";
    options.choices.sustainPedal = akseq::midi::MidiEffectChoice::Native;
    check(akseq::midi::importMidiFile(kTmp, fix.model, options, result), "pedal: ffx import runs");
    const auto pedals = collect(result.sequence, 0xFB);
    check(pedals.size() == 2, "pedal: a down and an up event are written, got " +
                                  std::to_string(pedals.size()));
    if (pedals.size() == 2) {
      check(pedals[0]->raw[0] == 1 && pedals[1]->raw[0] == 0, "pedal: down then up");
    }
    bool saysSo = false;
    for (const std::string& line : result.report) {
      if (line.find("0xFB pedal") != std::string::npos) saysSo = true;
    }
    check(saysSo, "pedal: the report says the lengths stay baked");
    fs::remove(kTmp);
  }

  // 2. Channel pressure -> expression (off by default, on when chosen).
  {
    TrackBuilder t;
    t.pc(0, 0, 0);
    t.noteOn(0, 0, 60, 100);
    t.channelPressure(12, 0, 70);
    t.noteOff(24, 0, 60);
    check(writeBytes(kTmp, assemble(0, 48, {finish(t)})), "aftertouch: temp file written");
    akseq::midi::MidiImportResult result;
    akseq::midi::MidiImportOptions options;
    options.targetDriverId = "ff7";
    options.choices.aftertouch = akseq::midi::MidiEffectChoice::Native;
    check(akseq::midi::importMidiFile(kTmp, fix.model, options, result), "aftertouch: import runs");
    bool level = false;
    for (const auto* expression : collect(result.sequence, 0xA8)) {
      if (expression->operand == 70) level = true;
    }
    check(level, "aftertouch: the pressure value became an expression level");
    bool applied = false;
    for (const std::string& line : result.applied) {
      if (line.find("aftertouch: channel pressure mapped") != std::string::npos) applied = true;
    }
    check(applied, "aftertouch: the applied line names the mapping");
    fs::remove(kTmp);
  }

  // 3. CC 68 legato -> 0xCC/0xCD slur commands on a target that has them.
  {
    TrackBuilder t;
    t.pc(0, 0, 0);
    t.noteOn(0, 0, 60, 100);
    t.cc(12, 0, 68, 127);
    t.cc(24, 0, 68, 0);
    t.noteOff(48, 0, 60);
    check(writeBytes(kTmp, assemble(0, 48, {finish(t)})), "legato: temp file written");
    akseq::midi::MidiImportResult result;
    akseq::midi::MidiImportOptions options;
    options.targetDriverId = "ff7";
    options.choices.legato = akseq::midi::MidiEffectChoice::Native;
    check(akseq::midi::importMidiFile(kTmp, fix.model, options, result), "legato: import runs");
    check(collect(result.sequence, 0xCC).size() == 1, "legato: one slur-on is written");
    check(collect(result.sequence, 0xCD).size() == 1, "legato: one slur-off is written");
    fs::remove(kTmp);
  }

  // 4. GM reset SysEx returns the channel to the defaults before the next note.
  {
    TrackBuilder t;
    t.pc(0, 0, 40);  // violin, first
    t.sysex(24, {0x7E, 0x7F, 0x09, 0x01, 0xF7});  // GM System On at tick 24
    t.noteOn(24, 0, 60, 100);
    t.noteOff(48, 0, 60);
    check(writeBytes(kTmp, assemble(0, 48, {finish(t)})), "reset: temp file written");
    akseq::midi::MidiImportResult result;
    akseq::midi::MidiImportOptions options;
    options.targetDriverId = "ff7";
    check(akseq::midi::importMidiFile(kTmp, fix.model, options, result), "reset: import runs");
    bool pianoAfterReset = false;
    for (const auto* program : collect(result.sequence, 0xA1)) {
      if (program->operand == 0) pianoAfterReset = true;
    }
    check(pianoAfterReset, "reset: the note after the reset plays the default piano program");
    bool reported = false;
    for (const std::string& line : result.report) {
      if (line.find("reset SysEx: 1") != std::string::npos) reported = true;
    }
    check(reported, "reset: the report names the honoured reset");
    fs::remove(kTmp);
  }
}

void testStructureLoops() {
  using namespace akseq::codec::akao;
  Fixture fix;

  auto collect = [](const akseq::codec::akao::Sequence& seq, std::uint8_t opcode) {
    std::vector<const akseq::codec::akao::Event*> found;
    for (const auto& track : seq.tracks) {
      for (const auto& e : track.events) {
        if (e.opcode == opcode) found.push_back(&e);
      }
    }
    return found;
  };
  auto noteEvents = [](const akseq::codec::akao::Sequence& seq) {
    int n = 0;
    for (const auto& track : seq.tracks) {
      for (const auto& e : track.events) {
        if (e.category == Category::Note) ++n;
      }
    }
    return n;
  };

  // 1. The file's own loop markers become a whole-song 0xC8/0xCA pair plus editor markers.
  {
    TrackBuilder t;
    t.pc(0, 0, 0);
    t.marker(48, "loopStart");
    t.marker(144, "loopEnd");
    t.noteOn(0, 0, 60, 100);
    t.noteOn(96, 0, 64, 100);
    t.noteOff(192, 0, 60);
    t.noteOff(192, 0, 64);
    check(writeBytes(kTmp, assemble(0, 48, {finish(t)})), "loop: temp file written");
    akseq::midi::MidiImportResult result;
    akseq::midi::MidiImportOptions options;
    options.targetDriverId = "ff7";
    options.choices.repeats.how = akseq::midi::MidiEffectChoice::Native;
    options.choices.repeats.preferFileMarkers = true;
    check(akseq::midi::importMidiFile(kTmp, fix.model, options, result), "loop: import runs");
    check(collect(result.sequence, 0xC8).size() == 1, "loop: one LoopStart is written");
    check(collect(result.sequence, 0xCA).size() == 1, "loop: one LoopAgain is written");
    bool loopMarker = false;
    for (const auto& marker : result.sequence.markers) {
      if (marker.name == "Loop Start") loopMarker = true;
    }
    check(loopMarker, "loop: the editor markers carry Loop Start");
    bool reported = false;
    for (const std::string& line : result.report) {
      if (line.find("song loop:") != std::string::npos) reported = true;
    }
    check(reported, "loop: the report names the imported song loop");
    fs::remove(kTmp);
  }

  // 2. Repeated bars fold into a counted 0xC8/0xC9 loop on a target that can carry it.
  {
    TrackBuilder t;
    t.pc(0, 0, 0);
    t.noteOn(0, 0, 60, 100);
    t.noteOff(48, 0, 60);
    t.noteOn(96, 0, 64, 100);
    t.noteOff(144, 0, 64);
    t.noteOn(192, 0, 60, 100);  // bar 2 repeats bar 1
    t.noteOff(240, 0, 60);
    t.noteOn(288, 0, 64, 100);
    t.noteOff(336, 0, 64);
    check(writeBytes(kTmp, assemble(0, 48, {finish(t)})), "repeats: temp file written");
    akseq::midi::MidiImportResult result;
    akseq::midi::MidiImportOptions options;
    options.targetDriverId = "ff7";
    options.choices.repeats.how = akseq::midi::MidiEffectChoice::Native;
    options.choices.repeats.preferFileMarkers = false;
    check(akseq::midi::importMidiFile(kTmp, fix.model, options, result), "repeats: import runs");
    check(collect(result.sequence, 0xC8).size() == 1, "repeats: one LoopStart is written");
    const auto loopUntil = collect(result.sequence, 0xC9);
    check(loopUntil.size() == 1, "repeats: one LoopUntil is written");
    check(!loopUntil.empty() && loopUntil[0]->operand == 2, "repeats: the pass count is 2");
    check(noteEvents(result.sequence) == 2, "repeats: the duplicated bar's notes were removed");
    bool applied = false;
    for (const std::string& line : result.applied) {
      if (line.find("repeated bars folded") != std::string::npos) applied = true;
    }
    check(applied, "repeats: the applied line says the bars were folded");
    fs::remove(kTmp);
  }

  // 3. A target that expands counted loops keeps the notation written out and says so.
  {
    TrackBuilder t;
    t.pc(0, 0, 0);
    t.noteOn(0, 0, 60, 100);
    t.noteOff(48, 0, 60);
    t.noteOn(96, 0, 64, 100);
    t.noteOff(144, 0, 64);
    t.noteOn(192, 0, 60, 100);
    t.noteOff(240, 0, 60);
    t.noteOn(288, 0, 64, 100);
    t.noteOff(336, 0, 64);
    check(writeBytes(kTmp, assemble(0, 48, {finish(t)})), "repeats: ffx temp file written");
    akseq::midi::MidiImportResult result;
    akseq::midi::MidiImportOptions options;
    options.targetDriverId = "ffx";
    options.choices.repeats.how = akseq::midi::MidiEffectChoice::Native;
    options.choices.repeats.preferFileMarkers = false;
    check(akseq::midi::importMidiFile(kTmp, fix.model, options, result), "repeats: ffx import runs");
    check(collect(result.sequence, 0xC8).empty(), "repeats: ffx writes no counted loop");
    check(noteEvents(result.sequence) == 4, "repeats: ffx keeps every written note");
    fs::remove(kTmp);
  }
}

void testAuditRegressions() {
  using namespace akseq::codec::akao;
  Fixture fix;

  auto countOpcode = [](const akseq::codec::akao::Sequence& seq, std::uint8_t opcode) {
    int n = 0;
    for (const auto& track : seq.tracks) {
      for (const auto& e : track.events) {
        if (e.opcode == opcode) ++n;
      }
    }
    return n;
  };
  auto findOpcode = [](const akseq::codec::akao::Sequence& seq, std::uint8_t opcode) {
    std::vector<const akseq::codec::akao::Event*> found;
    for (const auto& track : seq.tracks) {
      for (const auto& e : track.events) {
        if (e.opcode == opcode) found.push_back(&e);
      }
    }
    return found;
  };

  // 1. A file that relies on the GM default 2-semitone bend range (no RPN 0) must still detect its slide:
  //    the prepass used to start the range at 0 (audit finding).
  {
    TrackBuilder t;
    t.pc(0, 0, 0);
    t.noteOn(0, 0, 60, 100);
    const std::uint16_t wheel[] = {8192, 10000, 12000, 14000, 16383};
    for (int i = 0; i < 5; ++i) t.bend(static_cast<std::uint32_t>(24 + i * 24), 0, wheel[i]);
    t.noteOff(240, 0, 60);
    check(writeBytes(kTmp, assemble(0, 48, {finish(t)})), "audit: default-range file written");
    akseq::midi::MidiImportResult result;
    akseq::midi::MidiImportOptions options;
    options.targetDriverId = "ff7";
    options.choices.pitch.how = akseq::midi::MidiEffectChoice::Native;
    check(akseq::midi::importMidiFile(kTmp, fix.model, options, result), "audit: default-range import");
    const auto slides = findOpcode(result.sequence, 0xA4);
    check(slides.size() == 1, "audit: the GM-default gesture is folded into one slide, got " +
                                  std::to_string(slides.size()));
    if (!slides.empty()) {
      check(slides[0]->raw[1] == 2, "audit: the GM default range gives a 2-semitone slide");
    }
    fs::remove(kTmp);
  }

  // 2. A slide longer than the 255-tick length byte is CHAINED, not clamped.
  {
    TrackBuilder t;
    t.cc(0, 0, 101, 0);
    t.cc(0, 0, 100, 0);
    t.cc(0, 0, 6, 12);
    t.cc(0, 0, 38, 0);
    t.pc(0, 0, 0);
    t.noteOn(0, 0, 60, 100);
    for (int i = 0; i <= 8; ++i) {
      t.bend(static_cast<std::uint32_t>(24 + i * 48), 0,
             static_cast<std::uint16_t>(8192 + i * 992));
    }
    t.noteOff(520, 0, 60);
    check(writeBytes(kTmp, assemble(0, 48, {finish(t)})), "audit: long-slide file written");
    akseq::midi::MidiImportResult result;
    akseq::midi::MidiImportOptions options;
    options.targetDriverId = "ff7";
    options.choices.pitch.how = akseq::midi::MidiEffectChoice::Native;
    check(akseq::midi::importMidiFile(kTmp, fix.model, options, result), "audit: long-slide import");
    const auto slides = findOpcode(result.sequence, 0xA4);
    check(slides.size() == 2, "audit: a 384-tick slide becomes two chained 0xA4 segments, got " +
                                  std::to_string(slides.size()));
    if (slides.size() == 2) {
      check(slides[0]->raw[0] == 255, "audit: the first segment carries 255 ticks");
      check(slides[1]->raw[0] == 129, "audit: the second carries the remaining 129 ticks");
      check(slides[0]->raw[1] + slides[1]->raw[1] == 12, "audit: the chained steps sum to 12");
    }
    fs::remove(kTmp);
  }

  // 3. A target with no cents law (ff4) must still get a NON-ZERO canonical depth operand.
  {
    TrackBuilder t;
    t.pc(0, 0, 0);
    t.noteOn(0, 0, 60, 100);
    t.cc(0, 0, 1, 100);  // modulation already on at the first note
    t.noteOff(240, 0, 60);
    check(writeBytes(kTmp, assemble(0, 48, {finish(t)})), "audit: ff4 vibrato file written");
    akseq::midi::MidiImportResult result;
    akseq::midi::MidiImportOptions options;
    options.targetDriverId = "ff4";
    options.choices.vibrato.how = akseq::midi::MidiEffectChoice::Native;
    options.choices.vibrato.depthFollowsController = false;
    check(akseq::midi::importMidiFile(kTmp, fix.model, options, result), "audit: ff4 vibrato import");
    const auto depths = findOpcode(result.sequence, 0xB5);
    check(!depths.empty() && depths[0]->operand > 0,
          "audit: ff4 gets a canonical non-zero vibrato depth, got " +
              std::to_string(depths.empty() ? -1 : depths[0]->operand));
    fs::remove(kTmp);
  }

  // 4. CC 91 = 0 (reverb off) set before the first note suppresses the default reverb stamp.
  {
    TrackBuilder t;
    t.pc(0, 0, 0);
    t.cc(0, 0, 91, 0);
    t.noteOn(0, 0, 60, 100);
    t.noteOff(96, 0, 60);
    check(writeBytes(kTmp, assemble(0, 48, {finish(t)})), "audit: reverb-off file written");
    akseq::midi::MidiImportResult result;
    akseq::midi::MidiImportOptions options;
    options.targetDriverId = "ff7";
    check(akseq::midi::importMidiFile(kTmp, fix.model, options, result), "audit: reverb-off import");
    check(countOpcode(result.sequence, 0xC2) == 0, "audit: no ReverbOn is stamped for CC 91 = 0");
    check(countOpcode(result.sequence, 0xEA) == 0, "audit: no default reverb depth is stamped");
    fs::remove(kTmp);
  }

  // 5. The tempo map lands on the first track with music, not on a note-less Track 0.
  {
    TrackBuilder t;
    t.tempo(0, 500000);
    t.pc(0, 1, 0);
    t.noteOn(0, 1, 60, 100);
    t.noteOff(96, 1, 60);
    check(writeBytes(kTmp, assemble(0, 48, {finish(t)})), "audit: channel-1 tempo file written");
    akseq::midi::MidiImportResult result;
    akseq::midi::MidiImportOptions options;
    options.targetDriverId = "ff7";
    check(akseq::midi::importMidiFile(kTmp, fix.model, options, result), "audit: channel-1 import");
    check(result.sequence.tracks.size() == 1, "audit: no note-less Track 0 is created, got " +
                                                  std::to_string(result.sequence.tracks.size()));
    bool hasTempo = false;
    bool hasNote = false;
    if (!result.sequence.tracks.empty()) {
      for (const auto& e : result.sequence.tracks[0].events) {
        if (e.opcode == 0xE8) hasTempo = true;
        if (e.category == Category::Note) hasNote = true;
      }
    }
    check(hasTempo && hasNote, "audit: the tempo and the music share the surviving track");
    fs::remove(kTmp);
  }

  // 7. The meter is converted (0xFD TimeSignature), while the GM2 NRPN values are still analysis-only — both
  //    named in the report so neither is a silent loss.
  {
    TrackBuilder t;
    t.meter(0, 4, 2);  // 4/4
    t.cc(0, 0, 99, 1);  // NRPN 0109 selector (GM2 vibrato depth)
    t.cc(0, 0, 98, 9);
    t.pc(0, 0, 0);
    t.noteOn(0, 0, 60, 100);
    t.noteOff(96, 0, 60);
    check(writeBytes(kTmp, assemble(0, 48, {finish(t)})), "audit: meter/NRPN file written");
    akseq::midi::MidiImportResult result;
    akseq::midi::MidiImportOptions options;
    options.targetDriverId = "ff7";
    check(akseq::midi::importMidiFile(kTmp, fix.model, options, result), "audit: meter/NRPN import runs");
    bool meterLine = false;
    bool nrpnLine = false;
    for (const std::string& line : result.report) {
      if (line.find("meter: 1 time-signature change(s) written as 0xFD") != std::string::npos) {
        meterLine = true;
      }
      if (line.find("NRPN: 2 selector event") != std::string::npos) nrpnLine = true;
    }
    check(meterLine, "audit: the report says the meter change was written as 0xFD");
    check(nrpnLine, "audit: the report names the GM2 NRPN selectors as not converted");
    // The model event itself: 0xFD {48 ticks/beat, 4 beats/measure} at tick 0 (docs/156 §156.1).
    bool meterEvent = false;
    for (const auto& track : result.sequence.tracks) {
      for (const auto& e : track.events) {
        if (e.category == Category::Meter && e.opcode == 0xFD && e.raw[0] == 48 && e.raw[1] == 4) {
          meterEvent = true;
        }
      }
    }
    check(meterEvent, "audit: 4/4 became one 0xFD TimeSignature {48, 4}");
    fs::remove(kTmp);
  }

  // 8. A non-4/4 signature: 6/8 means 24 ticks/beat (48 PPQN * 4 / 8) and 6 beats/measure.
  {
    TrackBuilder t;
    t.meter(0, 6, 3);  // 6/8
    t.pc(0, 0, 0);
    t.noteOn(0, 0, 60, 100);
    t.noteOff(96, 0, 60);
    check(writeBytes(kTmp, assemble(0, 48, {finish(t)})), "audit: 6/8 file written");
    akseq::midi::MidiImportResult result;
    akseq::midi::MidiImportOptions options;
    options.targetDriverId = "ff7";
    check(akseq::midi::importMidiFile(kTmp, fix.model, options, result), "audit: 6/8 import runs");
    bool meterEvent = false;
    for (const auto& track : result.sequence.tracks) {
      for (const auto& e : track.events) {
        if (e.category == Category::Meter && e.opcode == 0xFD && e.raw[0] == 24 && e.raw[1] == 6) {
          meterEvent = true;
        }
      }
    }
    check(meterEvent, "audit: 6/8 became one 0xFD TimeSignature {24, 6}");
    fs::remove(kTmp);
  }

  // 6. An image-less imported sequence reports AKAO byte length 0 (laid out at export), not a tick count.
  {
    TrackBuilder t;
    t.pc(0, 0, 0);
    t.noteOn(0, 0, 60, 100);
    t.noteOff(192, 0, 60);
    check(writeBytes(kTmp, assemble(0, 48, {finish(t)})), "audit: length file written");
    akseq::midi::MidiImportResult result;
    akseq::midi::MidiImportOptions options;
    options.targetDriverId = "ff7";
    check(akseq::midi::importMidiFile(kTmp, fix.model, options, result), "audit: length import");
    check(result.sequence.length == 0, "audit: seq.length stays 0 for an image-less sequence");
    check(result.sequence.tracks[0].endTick == 192, "audit: the tick duration lives in endTick");
    fs::remove(kTmp);
  }
}

void testTuningMapping() {
  using namespace akseq::codec::akao;
  Fixture fix;
  TrackBuilder t;
  // RPN 2 coarse tuning = +1 semitone, RPN 1 fine tuning = +50 cents, both before the note.
  t.cc(0, 0, 101, 0);
  t.cc(0, 0, 100, 2);
  t.cc(0, 0, 6, 65);
  t.cc(0, 0, 38, 0);
  t.cc(0, 0, 101, 0);
  t.cc(0, 0, 100, 1);
  t.cc(0, 0, 6, 96);
  t.cc(0, 0, 38, 0);
  // THEN select GM2 NRPN 0109 (vibrato depth) and send data entry. Data entry belongs to the NRPN space
  // now, so it must NOT overwrite the RPN 1 fine tune (audit finding: the importer had no NRPN selection at
  // all, so this used to redefine the tuning to the NRPN's entry value).
  t.cc(0, 0, 99, 1);
  t.cc(0, 0, 98, 9);
  t.cc(0, 0, 6, 0);
  t.cc(0, 0, 38, 0);
  t.pc(0, 0, 0);
  t.noteOn(0, 0, 60, 100);
  t.noteOff(48, 0, 60);
  const std::vector<std::uint8_t> bytes = assemble(0, 48, {finish(t)});
  check(writeBytes(kTmp, bytes), "tuning: temp file written");

  akseq::midi::MidiImportResult result;
  akseq::midi::MidiImportOptions options;
  options.targetDriverId = "ff7";
  check(akseq::midi::importMidiFile(kTmp, fix.model, options, result), "tuning: import runs");

  bool transpose = false;
  bool residual = false;
  int tuningEvents = 0;
  for (const auto& track : result.sequence.tracks) {
    for (const auto& e : track.events) {
      if (e.opcode == 0xC0 && e.operand == 1) transpose = true;
      if (e.opcode == 0xD8 && e.operand == 5) residual = true;  // 50 cents / 9.375 = 5.33 -> 5
      if (e.opcode == 0xC0 || e.opcode == 0xD8) ++tuningEvents;
    }
  }
  check(transpose, "tuning: RPN 2 +1 semitone is written as 0xC0 transpose 1");
  check(residual, "tuning: RPN 1 +50 cents is written as the 0xD8 residual 5");
  check(tuningEvents >= 2, "tuning: both halves of the tuning reached the track");
  bool saysSo = false;
  for (const std::string& line : result.applied) {
    if (line.find("tuning: channel tuning") != std::string::npos) saysSo = true;
  }
  check(saysSo, "tuning: the applied line names the tuning conversion");
  fs::remove(kTmp);
}

void testChoicesWired() {
  using namespace akseq::codec::akao;
  Fixture fix;
  TrackBuilder t;
  t.marker(0, "loopStart");
  t.cc(0, 0, 91, 40);   // reverb send
  t.pc(0, 0, 0);
  t.noteOn(0, 0, 60, 100);
  for (int i = 0; i < 12; ++i) {
    t.cc(static_cast<std::uint32_t>(10 + i * 12), 0, 7, static_cast<std::uint8_t>(64 + i * 4));
  }
  t.noteOff(240, 0, 60);
  const std::vector<std::uint8_t> bytes = assemble(0, 48, {finish(t)});
  check(writeBytes(kTmp, bytes), "choices: temp file written");

  auto countAcrossTracks = [](const akseq::codec::akao::Sequence& seq, std::uint8_t opcode) {
    int n = 0;
    for (const auto& track : seq.tracks) {
      for (const auto& e : track.events) {
        if (e.opcode == opcode) ++n;
      }
    }
    return n;
  };

  // 1. The convenience defaults are still the old import: no markers, fades detected, CC 91 carried.
  {
    akseq::midi::MidiImportResult result;
    std::string err;
    akseq::midi::MidiImportOptions options;  // defaults
    check(akseq::midi::importMidiFile(kTmp, fix.model, options, result, &err),
          "choices: default import runs: " + err);
    check(result.sequence.markers.empty(),
          "choices: the default import still drops markers (old behaviour)");
    check(countAcrossTracks(result.sequence, 0xC2) > 0,
          "choices: the default import still carries the CC 91 reverb send");
    check(countAcrossTracks(result.sequence, 0xA3) > 0,
          "choices: the default import carries the CC 7 volume sets");
    check(countAcrossTracks(result.sequence, 0xA9) == 0,
          "choices: CC 7 never becomes an expression fade (no volume-fade law)");
  }

  // 2. Keep markers + reverb off + one-to-one levels, as the modal's choices would request them.
  {
    akseq::midi::MidiImportResult result;
    std::string err;
    akseq::midi::MidiImportOptions options;
    options.choices.importMarkers = true;
    options.choices.reverb = akseq::midi::MidiEffectChoice::Off;
    options.choices.levels.law = akseq::midi::MidiLevelChoice::Law::OneToOne;
    check(akseq::midi::importMidiFile(kTmp, fix.model, options, result, &err),
          "choices: configured import runs: " + err);
    check(result.sequence.markers.size() == 1,
          "choices: the marker is kept when the modal asks for it, got " +
              std::to_string(result.sequence.markers.size()));
    check(!result.sequence.markers.empty() && result.sequence.markers[0].name == "loopStart",
          "choices: the kept marker carries its text");
    check(countAcrossTracks(result.sequence, 0xC2) == 0,
          "choices: reverb Off writes no 0xC2 send");
    check(countAcrossTracks(result.sequence, 0xA9) == 0,
          "choices: the one-to-one level law writes no fades");
    check(countAcrossTracks(result.sequence, 0xA3) >= 6,
          "choices: and every level change is its own set command");
    bool reverbDropped = false;
    for (const std::string& line : result.report) {
      if (line.find("CC 91") != std::string::npos) reverbDropped = true;
    }
    check(reverbDropped, "choices: the dropped reverb controller is named in the report");
    bool appliedShown = false;
    for (const std::string& line : result.applied) {
      if (line.find("reverb: off") != std::string::npos) appliedShown = true;
    }
    check(appliedShown, "choices: the applied policy line says reverb is off");
  }

  fs::remove(kTmp);
}

}  // namespace

int main() {
  try {
    testFormat0MultiChannel();
    testFormat2AndSmpteRejected();
    testTruncationFails();
    testRmiAccepted();
    testVelocityByTarget();
    testRampDetector();
    testRpnSensitivity();
    testSustainPedal();
    testBankSelectAndTrimming();
    testPolyphonyAndStealing();
    testOverlappingNoteDurations();
    testControllerAssignmentPerChannel();
    testSourceTrackPatchesAndLaneImmutability();
    testGmAmbiguityReportNamesCandidates();
    testEmptyModelKeepsTheGmNumberAndReportsItUnresolved();
    testCatalogueResolvesTheGmPatchToItsProgram();
    testPatchHeaderNamesTheCatalogueInForce();
    testGeneralMidiCatalogueWritesTheGmNumberUnchanged();
    testAutoSlurInference();
    testOldApiShim();
    testChoicesWired();
    testVibratoMapping();
    testPitchSlideMapping();
    testTuningMapping();
  } catch (const std::exception& e) {
    std::printf("THREW std::exception: %s\n", e.what());
    return 2;
  } catch (...) {
    std::printf("THREW a non-standard exception\n");
    return 3;
  }
  std::printf("midi_import: %d checks, %d failures\n", g_checks, g_failures);
  return g_failures == 0 ? 0 : 1;
}
