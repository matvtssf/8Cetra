// Tests for the MIDI import -> hub projection (docs/156 increment 7).
//
// Pinned: the converted model's notes/timing/loop reach the hub, the analysis facts are reported (format,
// source division vs the model's 48 PPQN, channels, peak voices), dropped features are named, and the SF2
// sound library becomes sample/instrument identities with preset->instrument->zone key ranges. The adapter
// adds no MIDI conversion behaviour, so the byte-identical-defaults import suite remains the conversion check.

#include "akseq/hub/midi_projection.h"

#include "akseq/codec/akao/akao_seq.h"
#include "akseq/midi/midi_import.h"
#include "akseq/sf2/sf2_import.h"

#include <cmath>
#include <cstdint>
#include <cstdio>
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

std::uint16_t periodForBpm(double bpm, std::int32_t ppqn) {
  constexpr double kFreqV1 = 0x43D1;
  constexpr double kClockPer8 = 33868800.0 / 8.0;
  const double period = (bpm * ppqn * 65536.0 * (kFreqV1 / kClockPer8)) / 60.0;
  return static_cast<std::uint16_t>(std::lround(period));
}

akseq::codec::akao::Sequence makeSequence() {
  using akseq::codec::akao::Category;
  using akseq::codec::akao::Event;
  using akseq::codec::akao::Sequence;
  using akseq::codec::akao::Track;

  Sequence sequence;
  sequence.ppqn = 48;
  Track lead;
  lead.endTick = 96;
  Event tempo;
  tempo.opcode = 0xE8;
  tempo.category = Category::Tempo;
  tempo.operandBytes = 2;
  const std::uint16_t period = periodForBpm(100.0, 48);
  tempo.raw = {static_cast<std::uint8_t>(period & 0xFF),
               static_cast<std::uint8_t>((period >> 8) & 0xFF), 0};
  tempo.operand = period;
  lead.events.push_back(tempo);

  Event meter;
  meter.opcode = 0xFD;
  meter.category = Category::Meter;
  meter.raw = {48, 4, 0};
  lead.events.push_back(meter);

  Event loopStart;
  loopStart.opcode = 0xC8;
  loopStart.category = Category::Loop;
  lead.events.push_back(loopStart);

  Event note1;
  note1.category = Category::Note;
  note1.key = 60;
  note1.tick = 0;
  note1.duration = 10;
  note1.deltaTime = 12;
  lead.events.push_back(note1);

  Event tie;
  tie.opcode = 0x86;
  tie.category = Category::Tie;
  tie.tick = 10;
  tie.duration = 4;
  tie.deltaTime = 4;
  lead.events.push_back(tie);

  Event note2;
  note2.category = Category::Note;
  note2.key = 64;
  note2.tick = 24;
  note2.duration = 8;
  note2.deltaTime = 10;
  lead.events.push_back(note2);

  Event loopUntil;
  loopUntil.opcode = 0xC9;
  loopUntil.category = Category::Loop;
  loopUntil.tick = 96;
  loopUntil.operand = 2;
  loopUntil.raw = {2, 0, 0};
  lead.events.push_back(loopUntil);
  // PROGRAM TIMELINE (schema v1, docs/189 P2): the MIDI import writes its Program Changes as 0xA1 events.
  // Appended at the end so the note-index expectations above keep their event positions.
  Event programChange;
  programChange.opcode = 0xA1;
  programChange.category = Category::Control;
  programChange.tick = 0;
  programChange.operandBytes = 1;
  programChange.raw = {0, 0, 0};
  programChange.operand = 0;
  lead.events.push_back(programChange);
  sequence.tracks = {lead};
  sequence.noteCount = 2;
  return sequence;
}

akseq::midi::MidiAnalysis makeAnalysis() {
  akseq::midi::MidiAnalysis analysis;
  analysis.songName = "fixture midi";
  analysis.format = 1;
  analysis.division = 480;
  analysis.noteCount = 2;
  analysis.peakNotes = 2;
  analysis.estimatedSeconds = 12.5;
  analysis.dropped.push_back({"tremolo", 3, "MIDI has no reliable encoding"});
  return analysis;
}

akseq::sf2::Sf2ImportResult makeLibrary() {
  akseq::sf2::Sf2ImportResult library;
  library.file.name = "fixture.sf2";
  akseq::sf2::Sf2Sample piano;
  piano.name = "piano";
  piano.sampleRate = 44100;
  piano.unityKey = 60;
  piano.fineTuneCents = -5;
  piano.loop = true;
  piano.loopStart = 0;
  piano.loopEnd = 1024;
  piano.pcm = std::vector<std::int16_t>(64, 0);
  akseq::sf2::Sf2Sample bell;
  bell.name = "bell";
  bell.sampleRate = 32000;
  bell.unityKey = 72;
  bell.pcm = std::vector<std::int16_t>(32, 0);
  library.file.samples = {piano, bell};

  akseq::sf2::Sf2Instrument pianoInstrument;
  pianoInstrument.name = "piano inst";
  pianoInstrument.zones = {akseq::sf2::Sf2Zone{0, 63, 60, 0}, akseq::sf2::Sf2Zone{64, 127, 72, 1}};
  library.file.instruments = {pianoInstrument};

  akseq::sf2::Sf2Preset melodic;
  melodic.name = "piano preset";
  melodic.program = 0;
  melodic.bank = 0;
  melodic.zones = {akseq::sf2::Sf2PresetZone{0, 127, 0}};
  akseq::sf2::Sf2Preset drums;
  drums.name = "drum preset";
  drums.program = 0;
  drums.bank = 128;
  drums.zones = {akseq::sf2::Sf2PresetZone{36, 36, 0}};
  library.file.presets = {melodic, drums};
  return library;
}

}  // namespace

int main() {
  std::setvbuf(stdout, nullptr, _IONBF, 0);
  using namespace akseq::hub;

  const akseq::midi::MidiAnalysis analysis = makeAnalysis();
  akseq::midi::MidiImportResult imported;
  imported.sequence = makeSequence();
  imported.report = {"import report line"};
  imported.applied = {"levels: CC7 carried"};
  const akseq::sf2::Sf2ImportResult library = makeLibrary();

  MidiProjectionOptions options;
  options.sourceContainer = "fixture.mid";
  options.library = &library;
  const MidiProjectionResult projection = projectMidiImport(analysis, imported, options);
  const HubScore& score = projection.score;

  std::printf("== midi projection: provenance, timing and notes ==\n");
  check(score.provenance.sourceDriver == "midi", "provenance: the source driver is midi");
  check(score.provenance.sourceName == "fixture midi", "provenance: the analysis song name is carried");
  check(score.provenance.sourceContainer == "fixture.mid", "provenance: the container is carried");
  check(!score.provenance.nativeAnchor, "provenance: an imported MIDI document has no native anchor");
  check(score.timing.ticksPerQuarter == 48, "timing: the hub uses the converted model's 48 PPQN");
  check(score.timing.meterMap.size() == 1 && score.timing.meterMap[0].numerator == 4,
        "timing: the converted meter point is carried");
  check(score.tracks.size() == 1 && score.tracks[0].notes.size() == 2,
        "notes: the converted notes reach the hub (ties folded)");
  const std::int32_t expectedFirst = akseq::codec::akao::audibleTicksOfNote(imported.sequence.tracks[0], 3);
  check(score.tracks[0].notes[0].durationTicks == expectedFirst && expectedFirst > 10,
        "notes: the tie-extended audible length is carried");

  std::printf("== midi projection: analysis facts and named losses ==\n");
  std::string reportText;
  for (const std::string& line : projection.report) reportText += line + "\n";
  check(reportText.find("format 1") != std::string::npos && reportText.find("division 480") != std::string::npos,
        "report: the source format and division are stated");
  check(reportText.find("rebased") != std::string::npos,
        "report: the tick rebase onto 48 PPQN is stated, not implied");
  check(reportText.find("peak 2") != std::string::npos, "report: the peak voice count is stated");
  check(reportText.find("tremolo x3") != std::string::npos,
        "report: a dropped source feature is named with its count");
  check(reportText.find("import report line") != std::string::npos,
        "report: the converted import's own report lines travel with the projection");
  check(reportText.find("fixture.sf2") != std::string::npos,
        "report: the sound library identity is stated");

  std::printf("== midi projection: SF2 library identities ==\n");
  check(score.samples.size() == 2 && score.samples[0].encoding == "pcm_s16" &&
            score.samples[0].sampleRate == 44100 && score.samples[1].sampleRate == 32000,
        "library: samples keep PCM s16 encoding and their own rates");
  check(score.samples[0].loop.repeat && score.samples[0].loop.end == 1024,
        "library: the sample loop is carried");
  check(score.instruments.size() == 2 && score.instruments[0].name == "piano preset" &&
            score.instruments[0].gmPatch == 0,
        "library: presets become instruments with their name and GM patch");
  check(score.instruments[0].regions.size() == 2 && score.instruments[0].regions[0].lowKey == 0 &&
            score.instruments[0].regions[0].highKey == 63,
        "library: preset->instrument->zone key ranges become regions");
  check(score.instruments[0].regions[0].sample == score.samples[0].id,
        "library: the region points at the namespaced SF2 sample id");
  check(score.instruments[1].kind == HubInstrument::Kind::Drum &&
            score.instruments[1].drumRecords.size() == 1 &&
            score.instruments[1].drumRecords[0].key == 36,
        "library: a bank-128 preset becomes a drum instrument with its keyed record");
  // PROGRAM TIMELINE (schema v1, docs/189 P2): the base walk's PS1-namespaced id is remapped to the SoundFont
  // preset the GM program names; the test's preset 0 is the melodic piano preset (bank 0), not the drum preset.
  check(score.tracks[0].programs.size() == 1 && score.tracks[0].programs[0].program == 0 &&
            score.tracks[0].programs[0].instrumentId == "sf2:preset:0",
        "programs: the MIDI program change resolves to the SoundFont preset identity");
  check(reportText.find("program change(s) resolved to a SoundFont preset") != std::string::npos,
        "report: the program-identity resolution count is stated");

  std::printf("== midi projection: schema round-trip and no-library case ==\n");
  {
    const auto json = hubScoreToJson(score);
    check(json.has_value(), "schema: the projection serialises");
    if (json.has_value()) {
      const auto decoded = hubScoreFromJson(*json);
      check(decoded.has_value(), "schema: it parses back");
      if (decoded.has_value()) check(hubScoreToJson(*decoded).value_or("") == *json,
                                     "schema: re-encoding is byte-identical");
    }
  }
  {
    MidiProjectionOptions noLibrary = options;
    noLibrary.library = nullptr;
    const MidiProjectionResult bare = projectMidiImport(analysis, imported, noLibrary);
    check(bare.score.samples.empty() && bare.score.instruments.empty(),
          "no library: no sample/instrument identities are invented");
    // WITHOUT A LIBRARY the program change keeps its GM number and carries NO instrument id — the base
    // projection's bank namespace would point at a bank this document does not have.
    check(bare.score.tracks[0].programs.size() == 1 &&
              bare.score.tracks[0].programs[0].program == 0 &&
              bare.score.tracks[0].programs[0].instrumentId.empty(),
          "no library: the program change keeps its GM number without an invented instrument identity");
    std::string bareText;
    for (const std::string& line : bare.report) bareText += line + "\n";
    check(bareText.find("no SoundFont library loaded") != std::string::npos,
          "no library: the absence is stated in the report");
  }

  std::printf("\nchecks: %d passed, %d failed\n", g_checks - g_failures, g_failures);
  return g_failures == 0 ? 0 : 1;
}
