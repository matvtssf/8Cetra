// Tests for the `.8CT` project file v1 (docs/155, project_file.h). Fixture-free: a model with every field
// group populated is encoded, decoded and compared; then the file form is saved/loaded and its failures
// (truncation, CRC corruption, version mismatch) are exercised.
//
// What is pinned here:
//   * every sequence/track/event field the editor and the writers read survives;
//   * the bank's articulations, collections, program map, names, layout and the measured animations survive;
//   * the instrument model's samples/regions/drum records and the NoteVelocities table survive (the latter
//     reconstructed through its public API, not a private dump);
//   * the native image and the FULL embedded SoundFont bytes survive (the user's decision);
//   * re-encoding is deterministic (save → load → save gives identical bytes);
//   * a corrupt CRC, a truncated file and an unsupported version fail with one sentence, no crash.

#include "akseq/project/project_file.h"

#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

namespace {

int g_checks = 0;
int g_failures = 0;

void check(bool condition, const std::string& what) {
  ++g_checks;
  if (!condition) {
    ++g_failures;
    std::printf("  FAIL: %s\n", what.c_str());
  }
}

namespace fs = std::filesystem;
const char* kTmp = "test_project_roundtrip.8ct";

using akseq::codec::akao::Category;
using akseq::codec::akao::Event;
using akseq::codec::akao::Sequence;
using akseq::codec::akao::Track;
using namespace akseq;  // test-only: play::/config::/edit:: are unambiguous here
using akseq::project::Project;

Event makeEvent(std::uint32_t offset, std::uint8_t opcode, Category category, std::int32_t tick) {
  Event event;
  event.offset = offset;
  event.opcode = opcode;
  event.operandBytes = 2;
  event.raw = {0x11, 0x22, 0x33};
  event.category = category;
  event.mnemonic = "?";
  event.tick = tick;
  event.deltaTime = 12;
  event.duration = 24;
  event.key = 60 + static_cast<std::int32_t>(offset % 7);
  event.operand = 0x1122;
  event.signedOperand = -7;
  event.target = 0xCAFE;
  event.hasVibrato = true;
  event.vibrato.delayTicks = 48;
  event.vibrato.amplitude = 12;
  event.vibrato.levels = 2;
  event.vibrato.rateHz = 6.25;
  event.vibrato.loops = true;
  return event;
}

Project makeProject() {
  Project project;
  project.sourceDriver = "ff7";
  project.targetDriver = "ff8";
  project.sourceName = "105 Tifa's Theme";
  project.sourceContainer = "ff7.psflib";
  project.nativeAnchor = true;
  project.soundFontName = "GeneralUser GS";
  project.soundFont.assign(1024, 0);
  for (std::size_t i = 0; i < project.soundFont.size(); ++i) {
    project.soundFont[i] = static_cast<std::uint8_t>(i * 7 + 3);
  }
  project.nativeImage.assign(256, 0);
  for (std::size_t i = 0; i < project.nativeImage.size(); ++i) {
    project.nativeImage[i] = static_cast<std::uint8_t>(255 - i);
  }
  // SPC0 (docs/189 E): the S-DSP session's source snapshot rides with the project so a reload can re-derive its material.
  project.sourceSnapshot.assign(64, 0);
  for (std::size_t i = 0; i < project.sourceSnapshot.size(); ++i) {
    project.sourceSnapshot[i] = static_cast<std::uint8_t>(i * 13 + 5);
  }

  Sequence& seq = project.sequence;
  seq.offset = 0x40;
  seq.vma = 0x80100000;
  seq.id = 7;
  seq.size = 0x1234;
  seq.reverbType = 3;
  seq.trackBits = 0x0000'0000'0000'00FFull;
  for (int i = 0; i < 6; ++i) seq.timestamp[i] = static_cast<std::uint8_t>(0x10 + i);
  seq.length = 0;
  seq.ppqn = 48;
  seq.driver = akseq::codec::akao::SourceDriver::Akao;
  seq.snesEcho.present = true;
  seq.snesEcho.delay = 5;
  seq.snesEcho.feedback = 0xA6;
  seq.snesEcho.volume = 0x50;
  seq.snesEcho.fir = {0x7F, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00};
  seq.snesEcho.routingMask = 0x81;
  seq.snesEcho.enabled = true;
  seq.snesEcho.source = "test echo";
  seq.driverPitchSlides.push_back(
      akseq::codec::akao::DriverPitchSlide{96, 2, 12, 1000, 1100, 1200});
  Sequence::DriverExpressionDecay decay;
  decay.tick = 24;
  decay.track = 1;
  decay.from = 127;
  decay.to = 40;
  decay.length = 48;
  seq.driverExpressionDecays.push_back(decay);
  seq.driverExpressionDecaysExponential = true;
  seq.snesSfxFirstSlideAtKeyOn = true;
  // v2: the Lufia header facts (docs/189 189.22) must survive save -> load.
  seq.headTempoPeriod = 0x0311;
  seq.percussionMapping.push_back({0x3C, 7, 0x30});
  seq.percussionMapping.push_back({0x40, -1, 0x40});
  seq.diagnostics = {"one", "two words"};

  Track track0;
  track0.offset = 0;
  track0.endTick = 480;
  track0.reachedEnd = true;
  track0.loops = true;
  track0.loopPoint = 12;
  track0.loopEnd = 34;
  track0.notesBeforeOctave = 2;
  track0.voiceKind = akseq::codec::akao::VoiceKind::Melodic;
  track0.events.push_back(makeEvent(0, 0x0C, Category::Note, 0));
  track0.events.push_back(makeEvent(1, 0xA3, Category::Control, 24));
  seq.tracks.push_back(track0);

  Track track1;
  track1.offset = 1;
  track1.endTick = 240;
  track1.reachedEnd = true;
  track1.voiceKind = akseq::codec::akao::VoiceKind::Percussion;
  track1.events.push_back(makeEvent(0, 0x24, Category::Note, 48));
  seq.tracks.push_back(track1);

  seq.noteCount = 2;
  seq.markers.push_back(akseq::codec::akao::SequenceMarker{48, "Loop Start", "marker"});
  seq.markers.push_back(akseq::codec::akao::SequenceMarker{240, "Loop End", "marker"});

  // notes 0 and 1 on track 0, note 0 on track 1 -> three velocity entries, two of them valid notes only.
  project.velocities.set(0, 0, 42);
  project.velocities.set(0, 1, 99);

  play::AkaoBank& bank = project.bank;
  bank.id = 9;
  bank.spuDest = 0x1000;
  bank.sampleOffsetInImage = 0x2000;
  bank.sampleSize = 32;
  bank.samples.assign(32, 0x5A);
  bank.articulationTableOffsetInImage = 0x3000;
  play::AkaoArticulation art;
  art.spuStart = 0x1000;
  art.spuLoop = 0x1010;
  art.adsr.attackShift = 12;
  art.adsr.attackStep = 2;
  art.adsr.attackExponential = true;
  art.adsr.decayShift = 3;
  art.adsr.sustainLevel = 7;
  art.adsr.sustainExponential = true;
  art.adsr.sustainDecreasing = true;
  art.adsr.sustainShift = 9;
  art.adsr.sustainStep = 1;
  art.adsr.releaseExponential = true;
  art.adsr.releaseShift = 11;
  art.adsrFields = {0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77, 0x88};
  art.unityKey = 61;
  art.fineTuneCents = -7;
  art.drumUnityKey = 62;
  art.percussionPan = 80;
  art.percussionIndex = 3;
  art.octaveCopyOf = 1;
  art.octaveShift = 2;
  art.sourceBrrBytes = 100;
  art.sourceBrrOffset = 5;
  art.sourceBrrLoop = 17;
  art.sourceDirSlot = 4;
  art.storedRateHz = 44100;
  bank.articulations.push_back(art);
  bank.articulationNames = {"pidgeon", ""};
  bank.programMap = {0, 1, -1};
  play::AkaoSampleCollection collection;
  collection.spuDest = 0x1000;
  collection.sampleOffsetInImage = 0x2000;
  collection.sampleSize = 32;
  collection.samples.assign(16, 0xA5);
  collection.tableOffsetInImage = 0x3000;
  collection.startingArtId = 0;
  collection.articulations.push_back(art);
  bank.collections.push_back(collection);
  config::BankInstrumentLayout layout;
  layout.name = "one piano";
  layout.drum = false;
  layout.regions.push_back(config::BankRegionLayout{0, 0, 127, 64, 64});
  bank.instrumentLayout.push_back(layout);
  play::AkaoBank::PwmPulse pulse;
  pulse.startAddress = 0x1000;
  pulse.loopAddress = 0x1010;
  pulse.attackBytes = 16;
  pulse.lfoHz = 3.048;
  pulse.updateHz = 60.0988;
  pulse.dutyMin = 0.5;
  pulse.dutyMax = 1.0;
  pulse.frames = {{1, 2, 3}, {4, 5, 6}};
  bank.pwmPulse = pulse;
  play::AkaoBank::StreamedSample streamed;
  streamed.startAddress = 0x2000;
  streamed.loopAddress = 0x2010;
  streamed.attackBytes = 16;
  streamed.updateHz = 60.0;
  streamed.staticFrame = 1;
  streamed.frames = {{9, 9, 9}, {8, 8, 8}, {7, 7, 7}};
  bank.streamedSamples.push_back(streamed);
  play::AkaoBank::StreamedSampleCaptureSummary capture;
  capture.title = "test";
  capture.game = "game";
  capture.framesCovered = 100;
  capture.samples = 2000;
  capture.playedSlots = 3;
  capture.staticPlayedSlots = 1;
  capture.animatedDirPayloads = 2;
  capture.residentPwmHz = 3.048;
  capture.residentPwmStates = 31;
  bank.streamedCapture = capture;
  bank.percussionRows = 12;
  bank.percussionFirstRow = 53;
  bank.programMapIsPerSong = true;

  config::Sample sample;
  sample.id = 0;
  sample.name = "Grand";
  sample.source = "ff7.psflib";
  sample.generalMidiPatch = 0;
  sample.generalMidiBank = 0;
  sample.drumNote = akseq::config::kDrumNoteUnassigned;
  sample.spuStart = 0x1000;
  sample.spuLoop = 0x1010;
  sample.unityKey = 60;
  sample.fineTuneCents = 5;
  project.instrumentModel.samples.push_back(sample);

  config::Instrument instrument;
  instrument.program = 0;
  instrument.name = "Piano";
  instrument.source = "manifest";
  instrument.generalMidiPatch = 0;
  instrument.generalMidiBank = 0;
  instrument.kind = config::InstrumentKind::Melodic;
  instrument.samples = {0};
  config::InstrumentRegion region;
  region.lowKey = 24;
  region.highKey = 96;
  region.sample = 0;
  region.volume = 100;
  region.envelope.attack = 1;
  region.envelope.sustainRate = 2;
  region.envelope.sustainMode = 3;
  region.envelope.releaseRate = 4;
  region.pan = 64;
  region.reverb = 1;
  instrument.regions.push_back(region);
  instrument.observedDrumUse = true;
  project.instrumentModel.instruments.push_back(instrument);

  config::Instrument drum;
  drum.program = 1;
  drum.name = "Kick";
  drum.kind = config::InstrumentKind::Drum;
  drum.drumNote = 36;
  drum.samples = {0};
  config::InstrumentDrumRecord record;
  record.key = 36;
  record.sample = 0;
  record.relUnityKey = 60;
  record.volume = 90;
  record.pan = 60;
  record.reverb = 1;
  record.envelope.attack = 5;
  record.envelope.sustainRate = 6;
  record.envelope.sustainMode = 7;
  record.envelope.releaseRate = 8;
  drum.drumRecords.push_back(record);
  project.instrumentModel.instruments.push_back(drum);

  return project;
}

bool sameEvent(const Event& a, const Event& b) {
  if (a.offset != b.offset || a.opcode != b.opcode || a.operandBytes != b.operandBytes ||
      a.category != b.category || a.tick != b.tick || a.deltaTime != b.deltaTime ||
      a.duration != b.duration || a.key != b.key || a.operand != b.operand ||
      a.signedOperand != b.signedOperand || a.target != b.target || a.hasVibrato != b.hasVibrato ||
      a.raw != b.raw) {
    return false;
  }
  if (a.hasVibrato) {
    return a.vibrato.delayTicks == b.vibrato.delayTicks &&
           a.vibrato.amplitude == b.vibrato.amplitude && a.vibrato.levels == b.vibrato.levels &&
           a.vibrato.rateHz == b.vibrato.rateHz && a.vibrato.loops == b.vibrato.loops;
  }
  return true;
}

bool sameProject(const Project& a, const Project& b) {
  if (a.sourceDriver != b.sourceDriver || a.targetDriver != b.targetDriver ||
      a.sourceName != b.sourceName || a.sourceContainer != b.sourceContainer ||
      a.soundFontName != b.soundFontName || a.nativeAnchor != b.nativeAnchor ||
      a.nativeImage != b.nativeImage || a.soundFont != b.soundFont ||
      a.sourceSnapshot != b.sourceSnapshot) {
    return false;
  }
  const Sequence& x = a.sequence;
  const Sequence& y = b.sequence;
  if (x.offset != y.offset || x.vma != y.vma || x.id != y.id || x.size != y.size ||
      x.reverbType != y.reverbType || x.trackBits != y.trackBits || x.length != y.length ||
      x.ppqn != y.ppqn || x.driver != y.driver || x.noteCount != y.noteCount) {
    return false;
  }
  if (x.snesEcho.present != y.snesEcho.present || x.snesEcho.delay != y.snesEcho.delay ||
      x.snesEcho.feedback != y.snesEcho.feedback || x.snesEcho.volume != y.snesEcho.volume ||
      x.snesEcho.fir != y.snesEcho.fir || x.snesEcho.routingMask != y.snesEcho.routingMask ||
      x.snesEcho.enabled != y.snesEcho.enabled || x.snesEcho.source != y.snesEcho.source) {
    return false;
  }
  if (x.driverPitchSlides.size() != y.driverPitchSlides.size() ||
      x.driverExpressionDecays.size() != y.driverExpressionDecays.size() ||
      x.driverExpressionDecaysExponential != y.driverExpressionDecaysExponential ||
      x.snesSfxFirstSlideAtKeyOn != y.snesSfxFirstSlideAtKeyOn ||
      // v2 Lufia header facts (docs/189 189.22)
      x.headTempoPeriod != y.headTempoPeriod ||
      x.percussionMapping.size() != y.percussionMapping.size() ||
      x.diagnostics != y.diagnostics || x.markers.size() != y.markers.size() ||
      x.tracks.size() != y.tracks.size()) {
    return false;
  }
  for (std::size_t i = 0; i < x.percussionMapping.size(); ++i) {
    if (x.percussionMapping[i].note != y.percussionMapping[i].note ||
        x.percussionMapping[i].articulation != y.percussionMapping[i].articulation ||
        x.percussionMapping[i].pan != y.percussionMapping[i].pan) {
      return false;
    }
  }
  for (std::size_t i = 0; i < x.markers.size(); ++i) {
    if (x.markers[i].tick != y.markers[i].tick || x.markers[i].name != y.markers[i].name ||
        x.markers[i].description != y.markers[i].description) {
      return false;
    }
  }
  for (std::size_t t = 0; t < x.tracks.size(); ++t) {
    if (x.tracks[t].offset != y.tracks[t].offset || x.tracks[t].endTick != y.tracks[t].endTick ||
        x.tracks[t].reachedEnd != y.tracks[t].reachedEnd || x.tracks[t].loops != y.tracks[t].loops ||
        x.tracks[t].loopPoint != y.tracks[t].loopPoint || x.tracks[t].loopEnd != y.tracks[t].loopEnd ||
        x.tracks[t].notesBeforeOctave != y.tracks[t].notesBeforeOctave ||
        x.tracks[t].voiceKind != y.tracks[t].voiceKind ||
        x.tracks[t].events.size() != y.tracks[t].events.size()) {
      return false;
    }
    for (std::size_t e = 0; e < x.tracks[t].events.size(); ++e) {
      if (!sameEvent(x.tracks[t].events[e], y.tracks[t].events[e])) return false;
    }
  }
  // Bank spot checks (the byte-identical re-encode check below covers the rest).
  if (a.bank.articulations.size() != b.bank.articulations.size() ||
      a.bank.collections.size() != b.bank.collections.size() ||
      a.bank.programMap != b.bank.programMap || a.bank.articulationNames != b.bank.articulationNames ||
      a.bank.percussionRows != b.bank.percussionRows ||
      a.bank.percussionFirstRow != b.bank.percussionFirstRow ||
      a.bank.programMapIsPerSong != b.bank.programMapIsPerSong || a.bank.samples != b.bank.samples) {
    return false;
  }
  if (a.bank.pwmPulse.has_value() != b.bank.pwmPulse.has_value()) return false;
  if (a.bank.pwmPulse.has_value()) {
    if (a.bank.pwmPulse->frames != b.bank.pwmPulse->frames) return false;
  }
  if (a.bank.streamedSamples.size() != b.bank.streamedSamples.size()) return false;
  for (std::size_t i = 0; i < a.bank.streamedSamples.size(); ++i) {
    if (a.bank.streamedSamples[i].frames != b.bank.streamedSamples[i].frames) return false;
  }
  // Instrument model spot checks.
  if (a.instrumentModel.samples.size() != b.instrumentModel.samples.size() ||
      a.instrumentModel.instruments.size() != b.instrumentModel.instruments.size()) {
    return false;
  }
  for (std::size_t i = 0; i < a.instrumentModel.samples.size(); ++i) {
    if (a.instrumentModel.samples[i].name != b.instrumentModel.samples[i].name ||
        a.instrumentModel.samples[i].unityKey != b.instrumentModel.samples[i].unityKey) {
      return false;
    }
  }
  for (std::size_t i = 0; i < a.instrumentModel.instruments.size(); ++i) {
    if (a.instrumentModel.instruments[i].name != b.instrumentModel.instruments[i].name ||
        a.instrumentModel.instruments[i].kind != b.instrumentModel.instruments[i].kind ||
        a.instrumentModel.instruments[i].regions.size() !=
            b.instrumentModel.instruments[i].regions.size() ||
        a.instrumentModel.instruments[i].drumRecords.size() !=
            b.instrumentModel.instruments[i].drumRecords.size()) {
      return false;
    }
  }
  if (a.velocities.get(0, 0) != b.velocities.get(0, 0) ||
      a.velocities.get(1, 0) != b.velocities.get(1, 0)) {
    return false;
  }
  return true;
}

void testRoundTrip() {
  const Project original = makeProject();
  std::string error;
  auto bytes = akseq::project::encodeProject(original, &error);
  check(bytes.has_value(), "encode: a full project encodes: " + error);
  if (!bytes.has_value()) return;

  auto decoded = akseq::project::decodeProject(*bytes, &error);
  check(decoded.has_value(), "decode: the encoded project decodes: " + error);
  if (!decoded.has_value()) return;
  check(sameProject(original, *decoded), "round-trip: every checked field survives");

  auto again = akseq::project::encodeProject(*decoded, &error);
  check(again.has_value() && *again == *bytes, "round-trip: re-encoding is byte-identical");

  // The file form.
  auto report = akseq::project::saveProject(kTmp, original, &error);
  check(report.has_value(), "save: a project saves to disk: " + error);
  auto loaded = akseq::project::loadProject(kTmp, &error);
  check(loaded.has_value(), "load: the saved project reopens: " + error);
  if (loaded.has_value()) check(sameProject(original, *loaded), "save/load: fields survive the file route");
  if (report.has_value()) {
    std::error_code sizeError;
    const auto fileSize = std::filesystem::file_size(kTmp, sizeError);
    check(!sizeError && fileSize == report->bytes, "save: the report's byte count matches the file");
    check(report->chunks == 9, "save: chunk count counts MANF, five data chunks, NIMG, SF2F and END");
  }

  // An image-less project without a bank or SF2 still round-trips (the image-less edit case).
  Project bare;
  bare.sourceDriver = "it";
  bare.targetDriver = "it";
  bare.sequence.ppqn = 48;
  Track track;
  track.endTick = 48;
  track.reachedEnd = true;
  track.events.push_back(makeEvent(0, 0x0C, Category::Note, 0));
  bare.sequence.tracks.push_back(track);
  auto bareBytes = akseq::project::encodeProject(bare, &error);
  check(bareBytes.has_value(), "bare: an image-less project encodes: " + error);
  if (bareBytes.has_value()) {
    auto bareDecoded = akseq::project::decodeProject(*bareBytes, &error);
    check(bareDecoded.has_value() && sameProject(bare, *bareDecoded),
          "bare: the image-less project round-trips");
  }
  fs::remove(kTmp);
}

void testFailures() {
  const Project original = makeProject();
  std::string error;
  auto bytes = akseq::project::encodeProject(original, &error);
  if (!bytes.has_value()) {
    check(false, "failures: fixture encoding failed");
    return;
  }
  // Version mismatch: MANF's payload starts at 12 + 8 = 20.
  {
    std::vector<std::uint8_t> bad = *bytes;
    bad[20] = 3;  // one above the current format (v1 files still load; v3 is unknown)
    bad[21] = 0;
    auto decoded = akseq::project::decodeProject(bad, &error);
    check(!decoded.has_value(), "corrupt: an unsupported version is refused");
    check(error.find("Unsupported project version") != std::string::npos,
          "corrupt: the version error names the version");
  }
  // CRC: flip a byte in the middle of the file (inside the last data chunk's payload).
  {
    std::vector<std::uint8_t> bad = *bytes;
    bad[bad.size() / 2] ^= 0x5A;
    auto decoded = akseq::project::decodeProject(bad, &error);
    check(!decoded.has_value(), "corrupt: a CRC mismatch is refused");
    check(error.find("CRC") != std::string::npos, "corrupt: the CRC error names the check");
  }
  // Truncation: cut the file in half (the END chunk is gone and a chunk runs past the end).
  {
    std::vector<std::uint8_t> bad(bytes->begin(), bytes->begin() + bytes->size() / 2);
    auto decoded = akseq::project::decodeProject(bad, &error);
    check(!decoded.has_value(), "corrupt: a truncated file is refused");
  }
  // Not a project at all.
  {
    std::vector<std::uint8_t> bad = {'R', 'I', 'F', 'F', 0, 0, 0, 0, 'S', 'F', '2', ' '};
    auto decoded = akseq::project::decodeProject(bad, &error);
    check(!decoded.has_value(), "corrupt: a non-8CT RIFF is refused");
  }
  fs::remove(kTmp);
}

}  // namespace

int main() {
  std::printf("== project: encode/decode + save/load round-trip ==\n");
  testRoundTrip();
  std::printf("== project: corrupt and truncated files fail ==\n");
  testFailures();
  std::printf("\nchecks: %d passed, %d failed\n", g_checks - g_failures, g_failures);
  return g_failures == 0 ? 0 : 1;
}
