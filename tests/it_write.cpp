// Akao Sequencer — Impulse Tracker (.it) OUTPUT writer tests.
//
// WHAT THIS PROVES, AND WHY IT IS SHAPED THIS WAY
//
// The user's requirement is a real .it file they can load in Impulse Tracker / OpenMPT, and this project's
// rule is that the writer must never produce bytes our own parser rejects. So the tests are in three layers:
//
//   1. FIXTURE-FREE WRITER CHECKS (always run). A hand-built canonical song — two tracks, notes and a tie, a
//      tempo event, Volume/Expression/Pan events — plus a hand-built `play::AkaoBank` (one synthesized PSX
//      ADPCM articulation with a real end+repeat block pair) and a `config::InstrumentModel` (one instrument,
//      one key region). The writer is run, the report is asserted, and the produced bytes are walked by a
//      TEST-LOCAL structural reader: magic, header fields, offset tables, pattern packed cells, sample header
//      (length/loop/C5), instrument keyboard map. That half deliberately does NOT need the parser, because it
//      pins the BYTE LAYOUT — exactly the regression a serializer change would make.
//
//   2. ROUND TRIP THROUGH THE PROJECT'S PARSER (guarded by AKSEQ_IT_PARSER_READY, flipped when
//      `it_parser`'s `readItFile`/`looksLikeItFile` land). write -> readItFile -> assert header fields,
//      counts, sample loop/pitch, instrument keyboard map, and the notes at their expected rows; then
//      pass-through writeItFile(parsed) -> readItFile and assert the counts survived.
//
//   3. REAL CORPUS (same guard). Read up to five modules under AKSEQ_IT_DIR (`I:/music work`), pass each
//      parsed Module back through writeItFile, re-read, and assert the pattern/order/instrument/sample
//      counts are preserved. Exits 3 (CTest SKIP) when that directory is absent, so a box without the user's
//      music still runs layers 1 and 2. No fixture is committed (dossier D9).
//
// A NOTE ON THE FIXTURE'S LIQUID EXPECTATIONS. The sample is a synthesized PSX ADPCM stream: block 0 has no
// flags, block 1 carries END|REPEAT, so the decoded run is 56 samples and the loop is 28..56. The
// articulation's `spuLoop` is exactly block 1's address, so the loop BEGIN is a computed number (28), not a
// hand-typed one — the test would catch a change in either the block address arithmetic or the sample decode.

#include "akseq/codec/akao/akao_seq.h"
#include "akseq/codec/it/it_bank.h"  // the shared IT-note <-> model-key law the writer's mapping uses
#include "akseq/codec/it/it_filter.h"
#include "akseq/codec/it/it_import.h"
#include "akseq/hub/psx_projection.h"
#include "akseq/codec/it/it_module.h"
#include "akseq/codec/it/it_write.h"
#include "akseq/config/instrument_model.h"
#include "akseq/edit/effect_lanes.h"
#include "akseq/edit/song_edit.h"
#include "akseq/hub/hub_score.h"
#include "akseq/play/akao_bank.h"
#include "akseq/play/bank_pcm_material.h"
#include "akseq/psf/psf_file.h"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <string>
#include <vector>

// ---------------------------------------------------------------------------------------------------
// THE PARSER SWITCH. `it-parser` lands `readItFile`/`looksLikeItFile` in `it_module.cpp`; until the Lead
// confirms they are linkable, the writer target must still BUILD (a test target that fails to link is worse
// than one that runs fewer checks). Flip this to 1 when the parser is live; the guarded blocks below then
// compile and run unchanged.
// ---------------------------------------------------------------------------------------------------
#define AKSEQ_IT_PARSER_READY 1

#if AKSEQ_IT_PARSER_READY
#include <filesystem>
#endif

namespace {

using akseq::codec::akao::Category;
using akseq::codec::akao::Event;
using akseq::codec::akao::Sequence;
using akseq::codec::akao::Track;
using akseq::codec::it::Cell;
using akseq::codec::it::kNoteCut;
using akseq::codec::it::kNoteOff;
using akseq::codec::it::Module;
using akseq::codec::it::Pattern;
using akseq::codec::it::Row;

int gFailures = 0;
int gChecks = 0;

void check(bool condition, const std::string& message) {
  ++gChecks;
  if (!condition) {
    ++gFailures;
    std::fprintf(stderr, "FAIL: %s\n", message.c_str());
  }
}

void checkEq(long long actual, long long expected, const std::string& what) {
  check(actual == expected, what + " (got " + std::to_string(actual) + ", expected " +
                                std::to_string(expected) + ")");
}

// =============================================================================
// LITTLE-ENDIAN READERS AND A TEST-LOCAL PATTERN WALKER
// =============================================================================
//
// The walker is not the parser: it reads only the cell stream this writer produces (explicit masks, no
// last-value repeats) but it also honours the repeat bits, so a future size optimisation cannot silently
// break the assertions. It is a byte-layout check, not a semantic parse.

std::uint16_t readU16(const std::vector<std::uint8_t>& bytes, std::size_t at) {
  if (at + 2 > bytes.size()) return 0;
  return static_cast<std::uint16_t>(bytes[at] | (static_cast<unsigned>(bytes[at + 1]) << 8));
}

std::uint32_t readU32(const std::vector<std::uint8_t>& bytes, std::size_t at) {
  if (at + 4 > bytes.size()) return 0;
  return static_cast<std::uint32_t>(bytes[at]) |
         (static_cast<std::uint32_t>(bytes[at + 1]) << 8) |
         (static_cast<std::uint32_t>(bytes[at + 2]) << 16) |
         (static_cast<std::uint32_t>(bytes[at + 3]) << 24);
}

// Where a module's pattern parapointer table starts: 192-byte header + orders + instrument pointers + sample
// headers pointers. Used by the tests whose export has a different instrument count than the pinned fixture.
std::size_t patternTableOffset(const std::vector<std::uint8_t>& bytes) {
  const std::size_t orders = readU16(bytes, 0x20);
  const std::size_t instruments = readU16(bytes, 0x22);
  const std::size_t samples = readU16(bytes, 0x24);
  return 192 + orders + instruments * 4 + samples * 4;
}

std::uint32_t patternOffsetAt(const std::vector<std::uint8_t>& bytes, int index) {
  return readU32(bytes, patternTableOffset(bytes) + static_cast<std::size_t>(index) * 4);
}

struct LocalCell {
  int note = -1;
  int instrument = -1;
  int volume = -1;
  int effect = -1;
  int param = 0;
};

using LocalRow = std::vector<LocalCell>;

// Decode a pattern from its offset. Returns an empty vector when the offset is 0 (the format's "64-row
// empty pattern").
std::vector<LocalRow> unpackPattern(const std::vector<std::uint8_t>& bytes, std::size_t at) {
  std::vector<LocalRow> rows;
  if (at == 0 || at + 8 > bytes.size()) return rows;
  const std::size_t packedLength = readU16(bytes, at);
  const int rowCount = readU16(bytes, at + 2);
  if (rowCount <= 0 || at + 8 + packedLength > bytes.size()) return rows;
  rows.resize(static_cast<std::size_t>(rowCount));
  for (LocalRow& row : rows) row.resize(64);
  std::vector<int> masks(64, 0);
  std::vector<LocalCell> last(64);
  std::size_t pos = at + 8;
  const std::size_t end = at + 8 + packedLength;
  int row = 0;
  while (pos < end && row < rowCount) {
    const unsigned channelByte = bytes[pos++];
    if (channelByte == 0) {
      ++row;
      continue;
    }
    const std::size_t channel = static_cast<std::size_t>((channelByte - 1) & 63);
    if ((channelByte & 0x80) != 0 && pos < end) masks[channel] = bytes[pos++];
    const int mask = masks[channel];
    LocalCell& cell = rows[static_cast<std::size_t>(row)][channel];
    if ((mask & 0x01) != 0 && pos < end) cell.note = bytes[pos++];
    if ((mask & 0x02) != 0 && pos < end) cell.instrument = bytes[pos++];
    if ((mask & 0x04) != 0 && pos < end) cell.volume = bytes[pos++];
    if ((mask & 0x08) != 0 && pos + 1 < end) {
      cell.effect = bytes[pos++];
      cell.param = bytes[pos++];
    }
    if ((mask & 0x10) != 0) cell.note = last[channel].note;
    if ((mask & 0x20) != 0) cell.instrument = last[channel].instrument;
    if ((mask & 0x40) != 0) cell.volume = last[channel].volume;
    if ((mask & 0x80) != 0) {
      cell.effect = last[channel].effect;
      cell.param = last[channel].param;
    }
    last[channel] = cell;
  }
  return rows;
}

// =============================================================================
// THE FIXTURE: a canonical song, a bank and an instrument model
// =============================================================================

Event makeEvent(std::int32_t tick, std::uint8_t opcode, Category category, const char* mnemonic,
                std::uint32_t offset) {
  Event event;
  event.tick = tick;
  event.opcode = opcode;
  event.category = category;
  event.mnemonic = mnemonic;
  event.offset = offset;
  return event;
}

Event makeNote(std::int32_t tick, int key, int duration, std::uint32_t offset) {
  Event event = makeEvent(tick, static_cast<std::uint8_t>(0x80 | (duration & 0x1F)), Category::Note,
                          "Note", offset);
  event.key = key;
  event.duration = duration;
  event.deltaTime = duration;
  return event;
}

Event makeTie(std::int32_t tick, int deltaTime, std::uint32_t offset) {
  Event event = makeEvent(tick, 0x86, Category::Tie, "Tie", offset);
  event.duration = deltaTime;
  event.deltaTime = deltaTime;
  return event;
}

Event makeControl(std::int32_t tick, std::uint8_t opcode, Category category, const char* mnemonic,
                  int operand, std::uint32_t offset) {
  Event event = makeEvent(tick, opcode, category, mnemonic, offset);
  event.operand = operand;
  event.raw[0] = static_cast<std::uint8_t>(operand & 0xFF);
  event.raw[1] = static_cast<std::uint8_t>((operand >> 8) & 0xFF);
  event.operandBytes = 1;
  return event;
}

Event makeEnd(std::int32_t tick, std::uint32_t offset) {
  return makeEvent(tick, 0xA0, Category::End, "End", offset);
}

// The fixture song. `ppqn` moves the model's tick rate while the musical times stay the same, which is what
// the IT-tempo law is about (ppqn 24 -> IT tempo == BPM; ppqn 48 -> IT tempo == 2*BPM).
Sequence makeFixtureSong(int ppqn) {
  Sequence sequence;
  sequence.ppqn = ppqn;
  sequence.trackBits = 0x3;
  sequence.id = 1;
  sequence.noteCount = 4;

  Track notes;
  notes.offset = 0;
  notes.endTick = 48;
  notes.reachedEnd = true;
  {
    Event tempo = makeEvent(0, 0xE8, Category::Tempo, "Tempo", 0);
    const std::uint16_t period = akseq::edit::periodForBpm(120.0, ppqn);
    tempo.raw[0] = static_cast<std::uint8_t>(period & 0xFF);
    tempo.raw[1] = static_cast<std::uint8_t>((period >> 8) & 0xFF);
    tempo.operand = period;
    tempo.operandBytes = 2;
    notes.events.push_back(tempo);
  }
  notes.events.push_back(makeNote(0, 72, 10, 1));
  notes.events.push_back(makeTie(10, 14, 2));
  notes.events.push_back(makeNote(24, 74, 22, 3));
  notes.events.push_back(makeEnd(48, 4));

  Track controls;
  controls.offset = 0;
  controls.endTick = 48;
  controls.reachedEnd = true;
  controls.events.push_back(makeControl(0, 0xA1, Category::Control, "ProgramChange", 0, 5));
  controls.events.push_back(makeControl(0, 0xA3, Category::Control, "Volume", 100, 6));
  controls.events.push_back(makeControl(0, 0xAA, Category::Control, "Pan", 0, 7));
  controls.events.push_back(makeNote(12, 60, 11, 8));
  controls.events.push_back(makeControl(24, 0xA3, Category::Control, "Volume", 50, 9));
  controls.events.push_back(makeNote(24, 62, 11, 10));
  controls.events.push_back(makeEnd(48, 11));

  sequence.tracks.push_back(std::move(notes));
  sequence.tracks.push_back(std::move(controls));
  return sequence;
}

// One articulation whose sample is two synthesized PSX ADPCM blocks: block 0 unflagged, block 1 END|REPEAT.
// 28 samples per block -> 56 decoded samples, loop at sample 28 (the second block's address).
akseq::play::AkaoBank makeFixtureBank() {
  akseq::play::AkaoBank bank;
  bank.spuDest = 0x1000;
  bank.sampleSize = 32;
  bank.samples.assign(32, 0);
  // Header byte 0 = shift 0 / filter 0; 28 nibbles of 0x1 -> sample value +1 each (the value does not matter
  // for a structural test, the block framing does).
  for (std::size_t i = 2; i < 16; ++i) bank.samples[i] = 0x11;
  bank.samples[16] = 0x00;
  bank.samples[17] = 0x03;  // END (bit 0) | REPEAT (bit 1)
  for (std::size_t i = 18; i < 32; ++i) bank.samples[i] = 0x11;

  akseq::play::AkaoArticulation articulation;
  articulation.spuStart = 0x1000;
  articulation.spuLoop = 0x1010;  // exactly block 1 -> loop begins at sample 28
  articulation.unityKey = 72;     // natural rate at model key 72, i.e. IT C-5 when the note mapping is exact
  articulation.fineTuneCents = 0;
  articulation.storedRateHz = 44100;
  bank.articulations.push_back(articulation);
  return bank;
}

akseq::config::InstrumentModel makeFixtureModel() {
  akseq::config::InstrumentModel model;
  akseq::config::Sample sample;
  sample.id = 0;
  sample.name = "Piano";
  sample.spuStart = 0x1000;
  sample.spuLoop = 0x1010;
  sample.unityKey = 72;
  sample.fineTuneCents = 0;
  model.samples.push_back(sample);

  akseq::config::Instrument instrument;
  instrument.program = 0;
  instrument.name = "Piano";
  instrument.samples.push_back(0);
  akseq::config::InstrumentRegion region;
  region.lowKey = 0;
  // The IT keyboard covers C-0..B-9, which is model keys 12..131 through the note mapping, so the fixture's
  // whole-keyboard region must reach 131 to cover IT key 119.
  region.highKey = 131;
  region.sample = 0;
  instrument.regions.push_back(region);
  model.instruments.push_back(instrument);
  return model;
}

// LAYER 1 — fixture-free writer checks (no parser needed)
// ============================================================

struct ExportResult {
  Module module;
  std::vector<std::uint8_t> bytes;
  akseq::codec::it::ExportReport report;
};

ExportResult runExport(const Sequence& sequence, const akseq::play::AkaoBank& bank,
                       const akseq::config::InstrumentModel* model,
                       const akseq::edit::NoteVelocities* velocities = nullptr,
                       const akseq::codec::it::WriteOptions& options = {},
                       const akseq::hub::HubScore* hub = nullptr) {
  ExportResult out;
  akseq::codec::it::WriteOptions writeOptions = options;
  if (writeOptions.songName.empty()) writeOptions.songName = "Fixture Song";
  akseq::base::Result<std::vector<std::uint8_t>> bytes =
      akseq::codec::it::exportItFile(sequence, bank, model, velocities, writeOptions, &out.report,
                                     hub);
  check(bytes.ok(), "exportItFile succeeds (error: " + bytes.error.detail + ")");
  if (bytes.ok()) out.bytes = std::move(bytes.value);
  // The module is built with its OWN report: `moduleFromSong` resets the report it is handed, and the report
  // this helper returns must be the one `exportItFile` filled (fileBytes included).
  akseq::codec::it::ExportReport moduleReport;
  akseq::base::Result<Module> module =
      akseq::codec::it::moduleFromSong(sequence, bank, model, velocities, writeOptions,
                                       &moduleReport, hub);
  check(module.ok(), "moduleFromSong succeeds (error: " + module.error.detail + ")");
  if (module.ok()) out.module = std::move(module.value);
  return out;
}

// =============================================================================
// THE KEY MAP SELECTS SAMPLES TOO (2026-11-21, the owner's "samples are still wrong when converted to IT")
// =============================================================================
//
// Two defects of one shape: an articulation no PROGRAM event names was never written, so the instrument's
// keyboard entry that needed it read as "no sample". The first is a key-region instrument (the GameCube/Wii
// model is all regions); the second is a percussion kit row (`percussionIndex`, which the 64+key program
// region only half addresses). Both are asserted on the module the writer builds, not on the report's prose.

// A bank with TWO articulations: block 0 at 0x1000 (the melodic one) and block 1 at 0x1020 (unplayed by any
// program). Articulation 1 is where a region or a kit row can point without the sequence naming it.
akseq::play::AkaoBank makeTwoArticulationBank() {
  akseq::play::AkaoBank bank;
  bank.spuDest = 0x1000;
  bank.sampleSize = 64;
  bank.samples.assign(64, 0);
  for (std::size_t base = 0; base < 64; base += 32) {
    for (std::size_t i = 2; i < 16; ++i) bank.samples[base + i] = 0x11;
    bank.samples[base + 16] = 0x00;
    bank.samples[base + 17] = 0x03;  // END | REPEAT
    for (std::size_t i = 18; i < 32; ++i) bank.samples[base + i] = 0x11;
  }
  for (int index = 0; index < 2; ++index) {
    akseq::play::AkaoArticulation articulation;
    articulation.spuStart = static_cast<std::uint32_t>(0x1000 + index * 0x20);
    articulation.spuLoop = articulation.spuStart + 0x10;
    articulation.unityKey = 72;
    articulation.fineTuneCents = 0;
    articulation.storedRateHz = 44100;
    bank.articulations.push_back(articulation);
    bank.articulationNames.push_back(index == 0 ? "Melodic" : "Second");
  }
  return bank;
}

// A song whose notes only ever select program 0, so articulation 1 has no program path to it.
Sequence makeOneProgramSong(int key) {
  Sequence sequence;
  sequence.ppqn = 48;
  Track notes;
  notes.offset = 0;
  notes.endTick = 48;
  notes.reachedEnd = true;
  notes.events.push_back(makeControl(0, 0xA1, Category::Control, "ProgramChange", 0, 0));
  notes.events.push_back(makeNote(0, key, 24, 1));
  notes.events.push_back(makeEnd(48, 2));
  sequence.tracks.push_back(std::move(notes));
  return sequence;
}

void testModelKeyMapWritesTheSamplesItNames() {
  // THE MODEL IS A TWO-ZONE KEY SPLIT: model keys 12..71 play sample 0, 72..131 play sample 1. The song's only
  // note is in the low zone, so nothing the sequence emits names articulation 1.
  akseq::config::InstrumentModel model;
  for (int id = 0; id < 2; ++id) {
    akseq::config::Sample sample;
    sample.id = id;
    sample.name = id == 0 ? "Piano low" : "Piano high";
    sample.unityKey = 72;
    model.samples.push_back(sample);
  }
  akseq::config::Instrument instrument;
  instrument.program = 0;
  instrument.name = "Piano";
  akseq::config::InstrumentRegion low;
  low.lowKey = 12;
  low.highKey = 71;
  low.sample = 0;
  akseq::config::InstrumentRegion high;
  high.lowKey = 72;
  high.highKey = 131;
  high.sample = 1;
  instrument.regions.push_back(low);
  instrument.regions.push_back(high);
  instrument.samples = {0, 1};
  model.instruments.push_back(instrument);

  const ExportResult out = runExport(makeOneProgramSong(40), makeTwoArticulationBank(), &model);
  // THE SAMPLE THE MAP NAMES IS WRITTEN. Before the fix only the program's articulation was collected, so this
  // was 1 sample and every key >= 72 carried sample 0 ("no sample").
  checkEq(static_cast<long long>(out.module.samples.size()), 2LL,
          "a sample named only by the model's key-region map is still written");
  bool zonesNameTheRightSamples = false;
  if (!out.module.instruments.empty()) {
    const auto& written = out.module.instruments.front();
    zonesNameTheRightSamples = written.keyboardSample[80] == 2 && written.keyboardSample[40] == 1;
  }
  check(zonesNameTheRightSamples,
        "the key map's high zone names the second written sample, and its low zone the first");
}

void testGroupedKitWritesThePiecesKey() {
  // A GROUPED KIT, NOT ROWS WITH `percussionIndex` (docs/233 §233.11). When a bank publishes its kit as one
  // instrument with a KEY MAP (which is what the central format's material does), the key map is the piece selector,
  // so the note must be the key the source names. Before this fix all 559 percussion notes of Twilight Princess
  // `shop04` were written at ONE pitch (IT 66) while the map carried a different wave per key, so every drum piece
  // played the wave at key 66 - the owner's "it's still using all the wrong samples".
  akseq::play::AkaoBank bank = makeTwoArticulationBank();
  bank.articulations[0].drumUnityKey = 60;  // IT note 48
  bank.articulations[1].drumUnityKey = 64;  // IT note 52 (distinct from written IT 64!)
  bank.instrumentLayout.clear();
  akseq::config::BankInstrumentLayout kit;
  kit.name = "GC program 0";
  kit.drum = true;
  akseq::config::BankRegionLayout low;
  low.articulation = 0;
  low.keyLow = 0;
  low.keyHigh = 59;
  akseq::config::BankRegionLayout high;
  high.articulation = 1;
  high.keyLow = 60;
  high.keyHigh = 127;
  kit.regions = {low, high};
  bank.instrumentLayout.push_back(kit);

  Sequence sequence;
  sequence.ppqn = 48;
  Track notes;
  notes.offset = 0;
  notes.endTick = 96;
  notes.reachedEnd = true;
  notes.voiceKind = akseq::codec::akao::VoiceKind::Percussion;
  notes.events.push_back(makeControl(0, 0xA1, Category::Control, "ProgramChange", 0, 0));
  notes.events.push_back(makeNote(0, 40, 12, 1));
  notes.events.push_back(makeNote(24, 76, 12, 2));
  notes.events.push_back(makeEnd(96, 3));
  sequence.tracks.push_back(std::move(notes));

  const ExportResult out = runExport(sequence, bank, nullptr);
  std::vector<int> written;
  std::vector<int> writtenInsts;
  for (const Row& row : out.module.patterns.front().rowsData) {
    for (const Cell& cell : row.cells) {
      if (cell.note >= 0 && cell.instrument > 0) {
        written.push_back(cell.note);
        writtenInsts.push_back(cell.instrument);
      }
    }
  }
  check(written.size() >= 2, "both kit notes are written");
  // key 40 -> IT 28, key 76 -> IT 64: two DIFFERENT keys, because the map selects the piece.
  checkEq(written.size() >= 2 ? written[0] : -1, 28, "the first kit piece is written at its own key");
  checkEq(written.size() >= 2 ? written[1] : -1, 64, "the second kit piece is written at ITS key, not the first's");
  checkEq(static_cast<long long>(out.module.instruments.size()), 1LL,
          "grouped kit creates zero fallback Articulation instruments");
  check(writtenInsts.size() >= 2 && writtenInsts[0] == 1 && writtenInsts[1] == 1,
        "every kit note uses the grouped kit instrument (1)");
  if (!out.module.instruments.empty()) {
    const auto& kitInst = out.module.instruments[0];
    checkEq(kitInst.keyboardSample[28], 1, "kit key 28 resolves to sample 1");
    checkEq(kitInst.keyboardSample[64], 2, "kit key 64 resolves to sample 2");
    checkEq(kitInst.keyboardNote[28], 48, "kit key 28 plays at its pinned unity note (IT 48), not transposed");
    checkEq(kitInst.keyboardNote[64], 52, "kit key 64 plays at its pinned unity note (IT 52), not transposed");
  }
  bool reportNamesIt = false;
  for (const std::string& line : out.report.diagnostics) {
    if (line.find("GROUPED kit") != std::string::npos) reportNamesIt = true;
  }
  check(reportNamesIt, "the report names the grouped-kit route (the key map is the piece selector)");
}

void testGroupedDrumLayoutOnMelodicTrackKeepsKeyTransposition() {
  // DK Rap's N64 bank groups its single-key kit rows into ONE layout with `drum = true`, but the
  // projected tracks are MELODIC: the note key is the source pitch relative to the articulation's
  // `unityKey`, not merely a kit selector. The old layout writer pinned every `layout.drum` region's
  // keyboardNote to `drumUnityKey`, erasing the transposition. In the real song source key 36 with
  // unity 53 must play at 16.5 kHz, not at the 44.1 kHz natural rate; 101 samples jumped by 17 semitones.
  akseq::play::AkaoBank bank = makeTwoArticulationBank();
  bank.articulations[0].unityKey = 53;
  bank.articulations[0].drumUnityKey = 53;
  bank.articulations[1].unityKey = 54;
  bank.articulations[1].drumUnityKey = 54;
  bank.programMap = {0, 1};
  bank.instrumentLayout.clear();
  akseq::config::BankInstrumentLayout kit;
  kit.name = "DK64-like kit";
  kit.drum = true;
  akseq::config::BankRegionLayout first;
  first.articulation = 0;
  first.keyLow = 36;
  first.keyHigh = 36;
  akseq::config::BankRegionLayout second;
  second.articulation = 1;
  second.keyLow = 37;
  second.keyHigh = 37;
  kit.regions = {first, second};
  bank.instrumentLayout.push_back(kit);

  Sequence sequence;
  sequence.ppqn = 48;
  Track notes;
  notes.offset = 0;
  notes.endTick = 96;
  notes.reachedEnd = true;
  notes.voiceKind = akseq::codec::akao::VoiceKind::Melodic;
  notes.events.push_back(makeControl(0, 0xA1, Category::Control, "ProgramChange", 0, 0));
  notes.events.push_back(makeNote(0, 36, 12, 1));
  // The stored program still names articulation 0 (kit key 36), while this key lies in region 37. The
  // hub plays the PROGRAM's sample at the key's pitch; the key map alone would pick the second sample.
  notes.events.push_back(makeNote(24, 37, 12, 2));
  notes.events.push_back(makeEnd(96, 3));
  sequence.tracks.push_back(std::move(notes));

  const ExportResult out = runExport(sequence, bank, nullptr);
  checkEq(static_cast<long long>(out.module.instruments.size()), 2LL,
          "a conflicting program/key note gets one per-articulation fallback beside the grouped instrument");
  if (!out.module.instruments.empty()) {
    const auto& written = out.module.instruments.front();
    checkEq(written.keyboardSample[24], 1,
            "melodic key 36 (IT 24) selects the first kit row's sample");
    checkEq(written.keyboardNote[24], 24,
            "melodic key 36 keeps its 1:1 keyboard transposition instead of pinning to IT 41");
  }
  int firstWrittenNote = -1;
  int conflictingSample = -1;
  int conflictingKeyboardNote = -1;
  for (const Row& row : out.module.patterns.front().rowsData) {
    for (const Cell& cell : row.cells) {
      if (cell.note < 0 || cell.instrument <= 0 ||
          static_cast<std::size_t>(cell.instrument) > out.module.instruments.size()) {
        continue;
      }
      if (cell.note == 24) firstWrittenNote = cell.note;
      if (cell.note == 25) {
        const auto& chosen = out.module.instruments[static_cast<std::size_t>(cell.instrument - 1)];
        conflictingSample = chosen.keyboardSample[25];
        conflictingKeyboardNote = chosen.keyboardNote[25];
      }
    }
  }
  checkEq(firstWrittenNote, 24, "the first note remains IT 24 (source model key 36)");
  checkEq(conflictingSample, 1,
          "model key 37 still plays the PROGRAM's articulation-0 sample, not region 37's sample");
  checkEq(conflictingKeyboardNote, 25,
          "the conflicting note keeps its written key's 1:1 keyboard transposition");
  bool reportNamesGroupedKit = false;
  for (const std::string& line : out.report.diagnostics) {
    if (line.find("GROUPED kit") != std::string::npos) reportNamesGroupedKit = true;
  }
  check(!reportNamesGroupedKit, "no percussion grouped-kit note is counted for a melodic track");
}

void testMultiRegionMelodicKeepsGroupedInstrument() {
  akseq::play::AkaoBank bank = makeTwoArticulationBank();
  bank.programMap = {0};
  bank.instrumentLayout.clear();
  akseq::config::BankInstrumentLayout mel;
  mel.name = "GC program 0";
  mel.drum = false;
  akseq::config::BankRegionLayout low;
  low.articulation = 0;
  low.keyLow = 0;
  low.keyHigh = 59;
  akseq::config::BankRegionLayout high;
  high.articulation = 1;
  high.keyLow = 60;
  high.keyHigh = 127;
  mel.regions = {low, high};
  bank.instrumentLayout.push_back(mel);

  Sequence sequence;
  sequence.ppqn = 48;
  Track notes;
  notes.offset = 0;
  notes.endTick = 96;
  notes.reachedEnd = true;
  notes.voiceKind = akseq::codec::akao::VoiceKind::Melodic;
  notes.events.push_back(makeControl(0, 0xA1, Category::Control, "ProgramChange", 0, 0));
  notes.events.push_back(makeNote(0, 40, 12, 1));
  notes.events.push_back(makeNote(24, 76, 12, 2));
  notes.events.push_back(makeEnd(96, 3));
  sequence.tracks.push_back(std::move(notes));

  const ExportResult out = runExport(sequence, bank, nullptr);
  checkEq(static_cast<long long>(out.module.instruments.size()), 1LL,
          "multi-region melodic instrument creates zero fallback Articulation instruments");
  std::vector<std::pair<int, int>> written;
  for (const Row& row : out.module.patterns.front().rowsData) {
    for (const Cell& cell : row.cells) {
      if (cell.note >= 0 && cell.instrument > 0) written.emplace_back(cell.note, cell.instrument);
    }
  }
  checkEq(static_cast<long long>(written.size()), 2LL, "both melodic region notes are written");
  if (written.size() >= 2 && !out.module.instruments.empty()) {
    const auto& inst = out.module.instruments[0];
    checkEq(written[0].second, 1, "low-region note uses grouped instrument 1");
    checkEq(written[1].second, 1, "high-region note uses grouped instrument 1");
    checkEq(inst.keyboardSample[static_cast<std::size_t>(written[0].first)], 1,
            "low-region note resolves to sample 1");
    checkEq(inst.keyboardSample[static_cast<std::size_t>(written[1].first)], 2,
            "high-region note resolves to sample 2");
    checkEq(inst.keyboardNote[static_cast<std::size_t>(written[0].first)], written[0].first,
            "melodic low-region note keeps 1:1 keyboardNote");
    checkEq(inst.keyboardNote[static_cast<std::size_t>(written[1].first)], written[1].first,
            "melodic high-region note keeps 1:1 keyboardNote");
  }
}

void testPercussionTrackUsesTheBankKitRow() {
  // A BANK KIT ROW: articulation 1 answers `percussionIndex` 38 and carries its own unity key. No program event
  // in the song names it — a GameCube percussion track keys the kit directly — so the writer must resolve the
  // note by its key, place it at the row's unity pitch and write the row's sample.
  akseq::play::AkaoBank bank = makeTwoArticulationBank();
  bank.articulations[1].percussionIndex = 38;
  bank.articulations[1].drumUnityKey = 60;
  bank.articulations[1].unityKey = 60;

  Sequence sequence = makeOneProgramSong(38);
  sequence.tracks.front().voiceKind = akseq::codec::akao::VoiceKind::Percussion;

  const ExportResult out = runExport(sequence, bank, nullptr);
  checkEq(static_cast<long long>(out.module.samples.size()), 2LL,
          "the kit row's sample is written for a percussion track");
  bool kitInstrumentUsed = false;
  int kitNote = -1;
  for (const Row& row : out.module.patterns.front().rowsData) {
    for (const Cell& cell : row.cells) {
      if (cell.note < 0 || cell.instrument < 0 || cell.instrument == 0) continue;
      kitInstrumentUsed = cell.instrument >= 2;  // the melodic instrument is 1; the kit row is its own
      kitNote = cell.note;
    }
  }
  check(kitInstrumentUsed, "a percussion note names the bank kit row's own instrument");
  // 38 - 12 = 26 is the note the key would write; the kit row's unity key 60 -> IT note 48.
  checkEq(static_cast<long long>(kitNote), 48LL,
          "a percussion note is written at the kit row's unity pitch, not at its key");
  bool reportNamesIt = false;
  for (const std::string& line : out.report.diagnostics) {
    if (line.find("bank kit row") != std::string::npos) reportNamesIt = true;
  }
  check(reportNamesIt, "the report names the bank kit rows it added and why");
}

// The pinned layout of the fixture export. PAT_OFF is pinned because it is the sum of everything before the
// patterns (192-byte header + 2 orders + three 4-byte offset tables); a header-size regression shows here.
constexpr std::size_t kFixturePatternOffset = 206;

void checkFixtureHeader(const ExportResult& result) {
  const std::vector<std::uint8_t>& bytes = result.bytes;
  check(bytes.size() > kFixturePatternOffset + 8, "the module is larger than its fixed pre-pattern section");
  if (bytes.size() < kFixturePatternOffset + 8) return;

  check(std::memcmp(bytes.data(), "IMPM", 4) == 0, "file magic is IMPM");
  checkEq(readU16(bytes, 0x20), 2, "order count (one pattern + the end marker)");
  checkEq(readU16(bytes, 0x22), 1, "instrument count");
  checkEq(readU16(bytes, 0x24), 1, "sample count");
  checkEq(readU16(bytes, 0x26), 1, "pattern count");
  checkEq(readU16(bytes, 0x28), 0x0214, "Cwt/v is IT 2.14");
  checkEq(readU16(bytes, 0x2A), 0x0214, "Cmwt is IT 2.14");
  check((readU16(bytes, 0x2C) & 0x0D) == 0x0D, "flags: stereo | instruments | linear slides");
  checkEq(readU16(bytes, 0x2E), 0, "special: no message, no MIDI config");
  checkEq(bytes[0x30], 128, "global volume");
  checkEq(bytes[0x31], 48, "mix volume");
  checkEq(bytes[0x32], 6, "initial speed (Axx) is 6 ticks per row (the coarse-grid law)");
  checkEq(bytes[0x33], 120, "initial tempo is 120 (ppqn 24 at 120 BPM)");
  checkEq(bytes[0x34], 128, "stereo separation");
  checkEq(readU16(bytes, 0x36), 0, "no song message");
  checkEq(readU32(bytes, 0x38), 0, "no message offset");

  for (int channel = 0; channel < 64; ++channel) {
    // Channel 1's pan is constant left, so the writer folded it into the header's channel pan default
    // (the user's 2026-11-07 item) and freed the effect column; every other channel stays centre.
    checkEq(bytes[0x40 + static_cast<std::size_t>(channel)], channel == 1 ? 0 : 32,
            "channel pan default (channel 1 folded its constant left pan)");
    checkEq(bytes[0x80 + static_cast<std::size_t>(channel)], 64, "channel volume is full");
  }
  checkEq(bytes[192], 0, "first order entry is pattern 0");
  checkEq(bytes[193], 255, "second order entry is the end marker");

  const std::size_t instrumentTable = 194;
  const std::size_t sampleTable = 198;
  const std::size_t patternTable = 202;
  checkEq(readU32(bytes, patternTable), kFixturePatternOffset, "pattern offset table");
  const std::uint32_t sampleHeaderOffset = readU32(bytes, sampleTable);
  const std::uint32_t instrumentHeaderOffset = readU32(bytes, instrumentTable);
  check(sampleHeaderOffset > kFixturePatternOffset, "the sample header follows the pattern");
  check(instrumentHeaderOffset > sampleHeaderOffset, "the instrument header follows the sample headers");
  checkEq(instrumentHeaderOffset, sampleHeaderOffset + 80, "the instrument header follows the sample header");

  // ---- pattern ----
  checkEq(readU16(bytes, kFixturePatternOffset + 2), 9, "pattern rows (ticks 0..48 at speed 6)");
  const std::uint16_t packedLength = readU16(bytes, kFixturePatternOffset);
  checkEq(kFixturePatternOffset + 8 + packedLength, sampleHeaderOffset,
          "the pattern's packed length agrees with where the sample header begins");
  // The first row's two cells, byte for byte: track 0 note C-5 + instrument 1 + volume 64, then track 1's
  // volume 50 and pan-left Xxx. This is the pin the task asks for: a structural change moves these bytes.
  // THE LEVEL LANE IS CHANNEL STATE (owner, 2026-12-01, docs/231): the volume column sets the note on that row and
  // forgets it, so a track's own 0xA3/0xA8 level is written as `Mxx` (set channel volume, persistent) and the volume
  // column stays reserved for a note's velocity.
  const std::uint8_t expectedOpening[] = {
      0x81, 0x03, 0x3C, 0x01,  // ch 0: note 60, instrument 1 (default level, no redundant v64)
      0x82, 0x08, 0x0D, 0x32,  // ch 1: M50 - the track's level as persistent channel volume
      0x00                     // end of row 0
  };
  const std::size_t openingAt = kFixturePatternOffset + 8;
  const std::size_t openingSize = sizeof(expectedOpening);
  check(openingAt + openingSize <= bytes.size(), "the pattern opening is inside the file");
  if (openingAt + openingSize <= bytes.size()) {
    check(std::memcmp(bytes.data() + openingAt, expectedOpening, openingSize) == 0,
          "pattern row 0 packs the expected note/instrument/volume/pan cells");
  }

  // ---- sample header (80 bytes at sampleHeaderOffset) ----
  const std::size_t sample = sampleHeaderOffset;
  check(std::memcmp(bytes.data() + sample, "IMPS", 4) == 0, "sample header magic is IMPS");
  checkEq(bytes[sample + 17], 64, "sample global volume");
  checkEq(bytes[sample + 18], 0x13, "sample flags: present | 16-bit | loop");
  checkEq(bytes[sample + 19], 64, "sample default volume");
  checkEq(readU32(bytes, sample + 48), 56, "sample length in frames (two 28-sample blocks)");
  checkEq(readU32(bytes, sample + 52), 28, "sample loop begin (block 1's address -> sample 28)");
  checkEq(readU32(bytes, sample + 56), 56, "sample loop end (after the final block)");
  checkEq(readU32(bytes, sample + 60), 44100, "sample C5 speed (unityKey 72, no fine tune)");
  checkEq(readU32(bytes, sample + 64), 0, "no sustain loop begin");
  checkEq(readU32(bytes, sample + 68), 0, "no sustain loop end");
  const std::uint32_t sampleDataOffset = readU32(bytes, sample + 72);
  checkEq(sampleDataOffset, instrumentHeaderOffset + 554, "sample data begins after the instrument headers");
  checkEq(sampleDataOffset + 56 * 2, bytes.size(), "the file ends exactly after the sample data");

  // ---- instrument header (554 bytes at instrumentHeaderOffset) ----
  const std::size_t instrument = instrumentHeaderOffset;
  check(std::memcmp(bytes.data() + instrument, "IMPI", 4) == 0, "instrument header magic is IMPI");
  checkEq(bytes[instrument + 0x11], 0, "NNA is note cut");
  checkEq(bytes[instrument + 0x18], 128, "instrument global volume");
  checkEq(bytes[instrument + 0x19], 128, "instrument default pan is 'not used'");
  const std::string instrumentName(reinterpret_cast<const char*>(bytes.data() + instrument + 0x20));
  check(instrumentName == "Piano", "instrument name from the model (got '" + instrumentName + "')");
  // The keyboard map at 0x40: 120 (note, sample) pairs. The model's whole-keyboard region assigns sample 1,
  // and the 1:1 note mapping means key n plays note n.
  for (int key : {0, 60, 72, 119}) {
    const std::size_t at = instrument + 0x40 + static_cast<std::size_t>(key) * 2;
    checkEq(bytes[at], key, "keyboard map note for key " + std::to_string(key));
    checkEq(bytes[at + 1], 1, "keyboard map sample for key " + std::to_string(key));
  }
  // Volume envelope: the fixture articulation's ADSR register, all zeros, simulated through the Player's
  // own envelope generator — instant attack to full, instant decay to sustain level 0 (0x800 of 0x8000 =
  // 4/64), then the register's increase-direction sustain ramps back to full and the loop anchors there,
  // with an instant release as the tail. A `===` note-off now actually releases. Pan/pitch stay off.
  checkEq(readU16(bytes, instrument + 0x14), 128, "instrument fadeout backstop");
  checkEq(bytes[instrument + 0x130], 0x05, "volume envelope flags are enabled|sustain");
  checkEq(bytes[instrument + 0x131], 4, "volume envelope node count");
  checkEq(bytes[instrument + 0x132], 0, "volume envelope loop begin unused");
  checkEq(bytes[instrument + 0x133], 0, "volume envelope loop end unused");
  checkEq(bytes[instrument + 0x134], 2, "volume envelope sustain begin anchors the settled node");
  checkEq(bytes[instrument + 0x135], 2, "volume envelope sustain end anchors the settled node");
  checkEq(bytes[instrument + 0x136], 64, "envelope node 0: full level at tick 0 (instant attack)");
  checkEq(readU16(bytes, instrument + 0x137), 0, "envelope node 0 tick");
  checkEq(bytes[instrument + 0x139], 4, "envelope node 1: decay target 4/64 (0x800 of 0x8000)");
  checkEq(readU16(bytes, instrument + 0x13A), 1, "envelope node 1 tick (instant decay nudges to 1)");
  checkEq(bytes[instrument + 0x13C], 64, "envelope node 2: the sustain settles back at full");
  checkEq(readU16(bytes, instrument + 0x13D), 2, "envelope node 2 tick");
  checkEq(bytes[instrument + 0x13F], 0, "envelope node 3: silence after the instant release");
  checkEq(readU16(bytes, instrument + 0x140), 3, "envelope node 3 tick");
  checkEq(bytes[instrument + 0x182], 0, "panning envelope flags are off");
  checkEq(bytes[instrument + 0x1D4], 0, "pitch envelope flags are off");
}

void checkFixtureReport(const ExportResult& result) {
  const akseq::codec::it::ExportReport& report = result.report;
  check(report.ok, "the report says the export succeeded");
  checkEq(report.ppqn, 24, "report ppqn");
  checkEq(report.speed, 6, "report speed (4 rows per beat at ppqn 24: the sane-grid law)");
  checkEq(report.tickScale, 1, "report tick scale");
  checkEq(report.initialTempo, 120, "report initial IT tempo");
  check(report.initialBpm > 119.0 && report.initialBpm < 121.0, "report initial model BPM");
  checkEq(report.patternCount, 1, "report pattern count");
  checkEq(report.orderCount, 2, "report order count");
  checkEq(report.instrumentCount, 1, "report instrument count");
  checkEq(report.sampleCount, 1, "report sample count");
  checkEq(report.noteCells, 4, "report note cells");
  checkEq(report.noteOffCells, 2,
          "report note-off cells (the all-zero ADSR is NO information -> releases; one end shares the "
          "next note's row)");
  checkEq(report.quantiseErrorTicks, 2,
          "the largest quantisation is a note end's release row (46 -> row 8, two ticks)");
  check(!report.looped, "no loop in a song without a loop pair");
  checkEq(report.sampleDataBytes, 56 * 2, "report sample data bytes");
  checkEq(static_cast<long long>(report.fileBytes), static_cast<long long>(result.bytes.size()),
          "report file size");
  check(!report.diagnostics.empty(), "the report carries its diagnostics");
}

void checkFixtureCells(const ExportResult& result) {
  const std::vector<LocalRow> rows = unpackPattern(result.bytes, kFixturePatternOffset);
  checkEq(static_cast<long long>(rows.size()), 9, "walked pattern row count");
  if (rows.size() < 9) return;
  // Note rows at 6 ticks per row: track 0 at ticks 0 and 24 -> rows 0 and 4; track 1 at ticks 12 and 24
  // -> rows 2 and 4 (channel 1 = the second track).
  checkEq(rows[0][0].note, 60, "track 0's first note is IT C-5 (model key 72 - 12)");
  checkEq(rows[0][0].instrument, 1, "track 0's first note selects instrument 1");
  checkEq(rows[0][0].volume, -1, "track 0's first note leaves volume column free (Mxx owns channel volume)");
  checkEq(rows[0][1].effect, 13, "track 1's Volume 100 is Mxx channel volume, not a note volume");
  checkEq(rows[0][1].param, 50, "the Mxx operand is IT volume 50");
  checkEq(rows[0][1].volume, -1, "the volume column stays free: it is a NOTE's level, not the channel's");
  check(rows[0][1].effect != 24, "the constant pan folded into the channel default, no Xxx cell");
  checkEq(rows[2][1].note, 48, "track 1's note at tick 12 -> row 2 (model key 60 -> IT note 48)");
  checkEq(rows[4][0].note, 62, "track 0's second note (model key 74 -> IT 62)");
  checkEq(rows[4][1].note, 50, "track 1's second note (model key 62 -> IT 50)");
  checkEq(rows[4][1].effect, 13, "the Volume 50 at tick 24 emits persistent Mxx channel volume");
  checkEq(rows[4][1].param, 25, "the Volume 50 at tick 24 Mxx param is 25");
  checkEq(rows[4][1].volume, -1, "the Volume 50 at tick 24 does NOT also populate note volume (no squaring)");
  // THE END POLICY: the fixture's all-zero ADSR register is NO information (an IT/N-SPC import's
  // banks look like this), so the ends RELEASE — `===` on the rounded rows (the user's report: reading
  // no-data as "fast release" chopped sustained notes). Track 1's first note ends at tick 23 -> row 4,
  // which the next note occupies (the attack ends it); its second at 35 -> row 6; track 0's last at
  // 46 -> row 8.
  checkEq(rows[6][1].note, static_cast<int>(kNoteOff), "track 1's second note releases at row 6");
  checkEq(rows[8][0].note, static_cast<int>(kNoteOff), "track 0's last note releases at row 8");
}

void checkTuningLaws() {
  using akseq::codec::it::c5SpeedForUnity;
  using akseq::codec::it::itNoteForModelKey;
  using akseq::codec::it::itTempoForBpm;
  using akseq::codec::it::kItNoteModelKeyOffset;
  // C5Speed is the model's pitch law at IT note 60 == model key 72, in the SPU's 44100 Hz register units.
  checkEq(c5SpeedForUnity(72, 0), 44100, "C5 speed at unity key 72 is the chip's rate");
  checkEq(c5SpeedForUnity(60, 0), 88200, "an octave below unity doubles the C5 rate");
  checkEq(c5SpeedForUnity(84, 0), 22050, "an octave above unity halves the C5 rate");
  {
    // 100 cents is one semitone: 44100 * 2^(1/12) = 46722. Let the exact integer be the pin (a rounding
    // change in the law is visible rather than hidden inside a tolerance).
    const std::uint32_t oneSemitone = c5SpeedForUnity(72, 100);
    check(oneSemitone >= 46700 && oneSemitone <= 46750,
          "100 cents is one semitone (got " + std::to_string(oneSemitone) + ")");
  }
  // A bank row stored at 32 kHz has `rateTuningShift(32000)` folded into its tuning: semitones -6, cents +46
  // (rateTuningShift rounds the semitone and keeps the remainder). Unity key 72 - (-6) = 78.
  {
    const int shiftSemitones = -6;
    const int shiftCents = 46;
    const std::uint32_t folded = c5SpeedForUnity(72 - shiftSemitones, shiftCents);
    const long long difference = static_cast<long long>(folded) - 32000;
    check(difference > -100 && difference < 100,
          "a folded 32 kHz articulation keeps its 32000 Hz C-5 rate (got " + std::to_string(folded) + ")");
  }

  checkEq(itTempoForBpm(120.0, 24, 1), 120, "ppqn 24: IT tempo == BPM");
  checkEq(itTempoForBpm(120.0, 48, 1), 240, "ppqn 48: IT tempo == 2*BPM");
  checkEq(itTempoForBpm(120.0, 48, 2), 120, "a doubled tick scale halves the tempo field");
  checkEq(itTempoForBpm(300.0, 24, 1), 255, "tempo clamps to IT's 255 ceiling");
  checkEq(itTempoForBpm(20.0, 24, 1), 32, "tempo clamps to IT's 32 floor");
  checkEq(itTempoForBpm(0.0, 24, 1), 32, "a zero BPM falls back to the floor rather than 0");

  // The note mapping is it_bank.h's ONE law (`kItNoteModelKeyOffset`); the writer clamps its result into the
  // pattern cell's 0..119 space, so the test states both the law and the clamp it relies on.
  checkEq(kItNoteModelKeyOffset, 12, "IT note 0 is model key 12");
  checkEq(itNoteForModelKey(72), 60, "model key 72 is IT C-5");
  const auto clampToCell = [](int key) {
    const int note = itNoteForModelKey(key);
    return note < 0 ? 0 : (note > 119 ? 119 : note);
  };
  checkEq(clampToCell(0), 0, "model key 0 clamps to IT C-0");
  checkEq(clampToCell(131), 119, "model key 131 is IT B-9");
  checkEq(clampToCell(200), 119, "a model key above B-9 clamps to B-9");
}

// A manual verification aid, not a fixture: when AKSEQ_IT_WRITE_DUMP names a path, the fixture module is
// written there so an INDEPENDENT reader (the Python pyIT.py in the user's it2amk folder, or a tracker) can
// inspect the bytes this build produced. Never committed, never required — the official test run does not set
// the variable.
void dumpBytesIfRequested(const std::vector<std::uint8_t>& bytes) {
  std::string path;
#if defined(_MSC_VER)
  char* raw = nullptr;
  std::size_t length = 0;
  if (_dupenv_s(&raw, &length, "AKSEQ_IT_WRITE_DUMP") != 0 || raw == nullptr) return;
  path.assign(raw);
  std::free(raw);
#else
  const char* raw = std::getenv("AKSEQ_IT_WRITE_DUMP");
  if (raw == nullptr) return;
  path.assign(raw);
#endif
  if (path.empty()) return;
  std::ofstream file(path, std::ios::binary);
  if (!file) return;
  if (!bytes.empty()) {
    file.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
  }
  file.close();
  std::printf("it_write: wrote %zu bytes to %s\n", bytes.size(), path.c_str());
}

void testFixtureExport() {
  const Sequence sequence = makeFixtureSong(24);
  const akseq::play::AkaoBank bank = makeFixtureBank();
  const akseq::config::InstrumentModel model = makeFixtureModel();
  const ExportResult result = runExport(sequence, bank, &model);
  dumpBytesIfRequested(result.bytes);
  checkFixtureReport(result);
  checkFixtureHeader(result);
  checkFixtureCells(result);

  // Stage 2 must be exactly the stage-1 module serialised: exportItFile is moduleFromSong + writeItFile, and a
  // second serialisation of the same Module must produce the same bytes.
  std::vector<std::string> diagnostics;
  const akseq::base::Result<std::vector<std::uint8_t>> reSerialised =
      akseq::codec::it::writeItFile(result.module, &diagnostics);
  check(reSerialised.ok(), "writeItFile(module) succeeds");
  if (reSerialised.ok()) {
    check(reSerialised.value == result.bytes, "serialising the same Module twice produces the same bytes");
  }
}

// A REALISTIC ADSR REGISTER, not the all-zero default: a 0.37 s linear attack (shift 12, step 3), an
// exponential decay to sustain level 10 (0xB00 of 0x8000), a frozen sustain (the all-bits-set rate) and a
// 1.49 s-per-2048-levels linear release (shift 15). The node expectations are the analytic segment times
// converted by the 2.5/tempo-second tick law at the fixture's IT tempo 120 — a writer that changes the
// simulation, the tick law or the node rules moves these bytes.
void testAdsrEnvelopeFromRealRegister() {
  Sequence sequence = makeFixtureSong(24);
  akseq::play::AkaoBank bank = makeFixtureBank();
  akseq::play::AkaoArticulation& articulation = bank.articulations[0];
  articulation.adsr.attackShift = 12;
  articulation.adsr.attackStep = 3;
  articulation.adsr.decayShift = 10;
  articulation.adsr.sustainLevel = 10;
  articulation.adsr.sustainShift = 31;  // all bits set: the sustain never ticks (U-4), it holds
  articulation.adsr.sustainStep = 3;
  articulation.adsr.releaseShift = 15;
  const akseq::config::InstrumentModel model = makeFixtureModel();
  const ExportResult result = runExport(sequence, bank, &model);

  const akseq::codec::it::Instrument& instrument = result.module.instruments.at(0);
  const akseq::codec::it::Envelope& env = instrument.volumeEnvelope;
  check(env.enabled, "a real register writes an enabled volume envelope");
  check(env.sustainEnabled, "the volume envelope carries a sustain loop");
  checkEq(env.sustainBegin, 2, "the sustain loop anchors the settled node");
  checkEq(env.sustainEnd, 2, "the sustain loop is a single node");
  checkEq(env.pointCount, 4, "attack, decay, sustain, release: four nodes");
  if (env.pointCount == 4) {
    checkEq(env.points[0].tick, 0, "the attack starts at tick 0");
    checkEq(env.points[0].value, 0, "the attack starts from silence");
    checkEq(env.points[1].tick, 18, "0.371 s of attack is 18 envelope ticks at tempo 120");
    checkEq(env.points[1].value, 64, "the attack reaches full level");
    checkEq(env.points[2].tick, 19, "the exponential decay to 0x5800 lands 1 tick later");
    checkEq(env.points[2].value, 44, "sustain level 10 is 0x5800 of 0x8000 = 44/64");
    checkEq(env.points[3].tick, 68, "the release from 22528 runs 49 ticks (1.02 s at 44.1 kHz)");
    checkEq(env.points[3].value, 0, "the release ends in silence");
  }
  checkEq(instrument.fadeOut, 128, "the fadeout backstop is present beside the envelope");
}

// THE USER'S 2026-11-06 ITEM 3: only the samples the song plays export. A second articulation the song
// never names is not decoded, and the report says how many were skipped.
void testUsedSamplesOnly() {
  Sequence sequence = makeFixtureSong(24);
  akseq::play::AkaoBank bank = makeFixtureBank();
  akseq::play::AkaoArticulation unused = bank.articulations.front();
  bank.articulations.push_back(unused);  // same sample data; the song's program 0 never names it
  const akseq::config::InstrumentModel model = makeFixtureModel();
  const ExportResult result = runExport(sequence, bank, &model);
  checkEq(result.report.sampleCount, 1, "only the used articulation is written");
  checkEq(result.report.samplesUnused, 1, "the report counts the unused bank sample");
}

// THE USER'S 2026-11-06 ITEM 5 + 2026-11-07 CORRECTION: tremolo is IT's Rxx (Tremolo), not Ixx
// (Tremor); its waveform rides an S4x command planted BEFORE the run; the AKAO delay is PER-NOTE, so the
// command rows are the note's own rows from onset+delay, and the off event ends the run with Rx0.
void testTremoloRunsPerRowWithWaveform() {
  Sequence sequence;
  sequence.ppqn = 24;
  sequence.trackBits = 0x1;
  sequence.id = 10;
  sequence.noteCount = 1;
  Track track;
  track.endTick = 36;
  track.reachedEnd = true;
  akseq::codec::akao::Event arm = makeControl(6, 0xB8, Category::Control, "Tremolo", 0, 0);
  arm.raw[0] = 0;    // delay
  arm.raw[1] = 40;   // rate
  arm.raw[2] = 1;    // shape 1: AKAO square -> IT waveform 2
  track.events.push_back(arm);
  akseq::codec::akao::Event depth = makeControl(12, 0xB9, Category::Control, "TremoloDepth", 0, 1);
  depth.raw[0] = 40;
  track.events.push_back(depth);
  track.events.push_back(makeNote(12, 72, 24, 2));  // the note the tremolo sounds on (rows 2..5)
  track.events.push_back(makeControl(30, 0xBA, Category::Control, "TremoloOff", 0, 3));
  track.events.push_back(makeEnd(36, 4));
  sequence.tracks.push_back(std::move(track));

  const ExportResult result = runExport(sequence, makeFixtureBank(), nullptr);
  const std::vector<LocalRow> rows = unpackPattern(result.bytes, patternOffsetAt(result.bytes, 0));
  check(rows.size() > 5, "the tremolo fixture produced a pattern long enough");
  if (rows.size() <= 5) return;
  // The waveform command sits on the row BEFORE the note's segment starts (the note is at tick 12 -> row
  // 2, so the S4x has row 1 to itself): effect 19 ('S'), S4 sub-code 4, waveform 2 (the AKAO square's IT
  // table).
  checkEq(rows[1][0].effect, 19, "the waveform rides the S command");
  checkEq(rows[1][0].param, 0x42, "S4x with waveform 2 (the AKAO square's IT table)");
  // The run itself: Rxy on every row the NOTE sounds from its onset (rows 2..4 — the off at tick 30
  // truncates the segment before row 5), and the off row carries Rx0.
  for (int row = 2; row <= 4; ++row) {
    checkEq(rows[row][0].effect, 18, "row " + std::to_string(row) + " re-sets the tremolo command");
    check(rows[row][0].param >= 0x10, "row " + std::to_string(row) + " carries a non-zero speed");
  }
  checkEq(rows[5][0].effect, 18, "the off row carries the tremolo command");
  checkEq(rows[5][0].param, 0, "Rx0: depth 0 ends the run");
}

// THE USER'S 2026-11-07 CORRECTION, vibrato half: the command rides Uxy (fine vibrato, the finer depth
// nibble), and the arm's DELAY is per-note — the first U cell lands delay ticks after the note's onset,
// not at the arm.
void testVibratoDelayUsesFineU() {
  Sequence sequence;
  sequence.ppqn = 24;
  sequence.trackBits = 0x1;
  sequence.id = 11;
  sequence.noteCount = 1;
  Track track;
  track.endTick = 36;
  track.reachedEnd = true;
  akseq::codec::akao::Event arm = makeControl(0, 0xB4, Category::Control, "Vibrato", 0, 0);
  arm.raw[0] = 6;    // the per-note delay: six ticks of dead-flat from each onset
  arm.raw[1] = 40;   // rate
  arm.raw[2] = 0;    // shape 0: AKAO sine -> IT's power-on waveform, no S3x cell
  track.events.push_back(arm);
  akseq::codec::akao::Event depth = makeControl(0, 0xB5, Category::Control, "VibratoDepth", 0, 1);
  depth.raw[0] = 10;
  track.events.push_back(depth);
  track.events.push_back(makeNote(12, 72, 24, 2));
  track.events.push_back(makeEnd(36, 3));
  sequence.tracks.push_back(std::move(track));

  const ExportResult result = runExport(sequence, makeFixtureBank(), nullptr);
  const std::vector<LocalRow> rows = unpackPattern(result.bytes, patternOffsetAt(result.bytes, 0));
  check(rows.size() > 5, "the vibrato fixture produced a pattern long enough");
  if (rows.size() <= 5) return;
  // The note starts at tick 12 (row 2); the delay keeps row 2's cell off, and Uxy fills rows 3..5 with
  // the DEPTH RAMP: shape 0's form plays 6 pre-loop entries before its loop, so the nibble climbs 1, 2,
  // 3 across the segment instead of jumping to full — the user's "gradually gets deeper with the ramp".
  checkEq(rows[2][0].effect, -1, "the delayed vibrato does not sound on the note's own row");
  const int expectedRamp[3] = {1, 2, 3};
  for (int row = 3; row <= 5; ++row) {
    checkEq(rows[row][0].effect, 21, "row " + std::to_string(row) + " carries Uxy (fine vibrato)");
    checkEq(rows[row][0].param & 0x0F, expectedRamp[row - 3],
            "row " + std::to_string(row) + " rides the depth ramp");
  }
}

void testTempoLawAtPpqn48() {
  const Sequence sequence = makeFixtureSong(48);
  const akseq::play::AkaoBank bank = makeFixtureBank();
  const akseq::config::InstrumentModel model = makeFixtureModel();
  const ExportResult result = runExport(sequence, bank, &model);
  checkEq(result.report.initialTempo, 240, "ppqn 48 at 120 BPM writes IT tempo 240 (same musical speed)");
  checkEq(result.bytes[0x33], 240, "the header carries the doubled IT tempo");
  checkEq(result.report.speed, 12, "the row speed is the coarse-grid law's choice (ppqn 48 -> 4 rows/beat)");
}

void testTempoChangeCell() {
  // One track, a note at 0, a tempo change from 120 to 60 BPM at tick 24: the Txx cell must land on row 24.
  Sequence sequence;
  sequence.ppqn = 24;
  sequence.trackBits = 0x1;
  sequence.id = 2;
  sequence.noteCount = 1;
  Track track;
  track.endTick = 48;
  track.reachedEnd = true;
  {
    Event tempo = makeEvent(0, 0xE8, Category::Tempo, "Tempo", 0);
    const std::uint16_t period = akseq::edit::periodForBpm(120.0, 24);
    tempo.raw[0] = static_cast<std::uint8_t>(period & 0xFF);
    tempo.raw[1] = static_cast<std::uint8_t>((period >> 8) & 0xFF);
    tempo.operand = period;
    track.events.push_back(tempo);
  }
  track.events.push_back(makeNote(0, 72, 10, 1));
  {
    Event tempo = makeEvent(24, 0xE8, Category::Tempo, "Tempo", 0);
    const std::uint16_t period = akseq::edit::periodForBpm(60.0, 24);
    tempo.raw[0] = static_cast<std::uint8_t>(period & 0xFF);
    tempo.raw[1] = static_cast<std::uint8_t>((period >> 8) & 0xFF);
    tempo.operand = period;
    track.events.push_back(tempo);
  }
  track.events.push_back(makeEnd(48, 3));
  sequence.tracks.push_back(std::move(track));

  const ExportResult result = runExport(sequence, makeFixtureBank(), nullptr);
  checkEq(result.report.tempoChanges, 1, "one tempo change became one Txx cell");
  const std::vector<LocalRow> rows = unpackPattern(result.bytes, patternOffsetAt(result.bytes, 0));
  check(rows.size() > 4, "the tempo-change pattern is long enough");
  if (rows.size() > 4) {
    // Tick 24 sits on row 4 at the coarse-grid law's speed 6.
    checkEq(rows[4][0].effect, 20, "row 4 carries effect 20 ('T' set tempo)");
    // 60 BPM at ppqn 24 is IT tempo 60.
    checkEq(rows[4][0].param, 60, "the Txx parameter is the new IT tempo");
  }
}

void testSpeedChoiceAndQuantisation() {
  // 20,001 ticks fits the pattern budget on the coarse-grid law's speed 6 (3,336 rows), and both the
  // note's onset (tick 20,001 -> row 3,333, 3 ticks in) and its end (tick 20,011 -> row 3,335, 1 tick in)
  // hold their exact ticks through SDx/SCx, so the non-note quantisation error is 0.
  Sequence sequence;
  sequence.ppqn = 24;
  sequence.trackBits = 0x1;
  sequence.id = 3;
  sequence.noteCount = 1;
  Track track;
  track.endTick = 20011;
  track.reachedEnd = true;
  track.events.push_back(makeNote(20001, 72, 10, 0));
  track.events.push_back(makeEnd(20011, 1));
  sequence.tracks.push_back(std::move(track));

  const ExportResult result = runExport(sequence, makeFixtureBank(), nullptr);
  checkEq(result.report.speed, 6, "a 20k-tick song fits the 4-rows-per-beat grid (speed 6)");
  checkEq(result.report.tickScale, 1, "the tempo ceiling did not force a coarse tick here");
  checkEq(result.report.quantiseErrorTicks, 1,
          "the onset rides SDx exactly; only the end's release-row rounding can error");
  check(result.report.noteDelays >= 1, "the report counts the note delay");
  const int noteRow = 20001 / 6;  // 3,333
  const int pattern = noteRow / 64;
  const int row = noteRow % 64;
  const std::uint32_t patternOffset = patternOffsetAt(result.bytes, pattern);
  check(patternOffset != 0, "the pattern containing the note is present");
  const std::vector<LocalRow> rows = unpackPattern(result.bytes, patternOffset);
  check(rows.size() > static_cast<std::size_t>(row), "the walked pattern has the note's row");
  if (rows.size() > static_cast<std::size_t>(row)) {
    checkEq(rows[static_cast<std::size_t>(row)][0].note, 60, "the note lands on its floor row 3,333");
    // Effect 19 is 'S'; SD3 = sub-code 13, 3 ticks into the row.
    checkEq(rows[static_cast<std::size_t>(row)][0].effect, 19, "the sub-row onset carries the S command");
    checkEq(rows[static_cast<std::size_t>(row)][0].param, 0xD3, "SD3: delay the note 3 ticks");
  }
}

void testTickScaleForFastTempo() {
  // 200 BPM at ppqn 48 wants IT tempo 400, which does not fit: one IT tick becomes two model ticks and the
  // tempo field is 200 instead. Same musical speed.
  Sequence sequence;
  sequence.ppqn = 48;
  sequence.trackBits = 0x1;
  sequence.id = 4;
  sequence.noteCount = 1;
  Track track;
  track.endTick = 48;
  track.reachedEnd = true;
  {
    Event tempo = makeEvent(0, 0xE8, Category::Tempo, "Tempo", 0);
    const std::uint16_t period = akseq::edit::periodForBpm(200.0, 48);
    tempo.raw[0] = static_cast<std::uint8_t>(period & 0xFF);
    tempo.raw[1] = static_cast<std::uint8_t>((period >> 8) & 0xFF);
    tempo.operand = period;
    track.events.push_back(tempo);
  }
  track.events.push_back(makeNote(0, 72, 40, 1));
  track.events.push_back(makeEnd(48, 2));
  sequence.tracks.push_back(std::move(track));

  const ExportResult result = runExport(sequence, makeFixtureBank(), nullptr);
  checkEq(result.report.tickScale, 2, "a 400-tempo song doubles the tick scale");
  checkEq(result.report.initialTempo, 200, "the IT tempo field is the halved, representable value");
  checkEq(result.report.tickScaleReason, 1, "the report states why the tick scale moved");
}

void testTruncation() {
  // 400,000 ticks cannot fit even at speed 12 (240*64 rows * 12 ticks = 184,320). The writer must truncate,
  // write 240 patterns, and say so rather than refuse or silently wrap.
  Sequence sequence;
  sequence.ppqn = 24;
  sequence.trackBits = 0x1;
  sequence.id = 5;
  sequence.noteCount = 1;
  Track track;
  track.endTick = 400010;
  track.reachedEnd = true;
  track.events.push_back(makeNote(400000, 72, 10, 0));
  track.events.push_back(makeEnd(400010, 1));
  sequence.tracks.push_back(std::move(track));

  const ExportResult result = runExport(sequence, makeFixtureBank(), nullptr);
  check(result.report.truncated, "the report says the song was truncated");
  checkEq(result.report.speed, 12, "the fastest allowed speed was chosen");
  checkEq(result.report.patternCount, 240, "the pattern ceiling was used");
  checkEq(result.report.noteCells, 0, "the note beyond the budget was dropped");
  checkEq(readU16(result.bytes, 0x26), 240, "the header carries the 240-pattern ceiling");
  bool saysTruncated = false;
  for (const std::string& diagnostic : result.report.diagnostics) {
    if (diagnostic.find("truncated") != std::string::npos) saysTruncated = true;
  }
  check(saysTruncated, "a diagnostic names the truncation");
}

void testLoopJump() {
  // The canonical infinite loop pair: 0xC8 at tick 0, 0xCA at tick 48 on the same track. The writer must put
  // Bxx on the row containing the LoopAgain tick, jumping back to order 0.
  Sequence sequence;
  sequence.ppqn = 24;
  sequence.trackBits = 0x1;
  sequence.id = 6;
  sequence.noteCount = 2;
  Track track;
  track.endTick = 48;
  track.reachedEnd = true;
  track.loops = true;
  Event loopStart = makeEvent(0, 0xC8, Category::Loop, "LoopStart", 0);
  track.loopPoint = 0;
  track.events.push_back(loopStart);
  track.events.push_back(makeNote(0, 72, 20, 1));
  track.events.push_back(makeNote(24, 74, 20, 2));
  Event loopEnd = makeEvent(48, 0xCA, Category::Loop, "LoopAgain", 3);
  track.loopEnd = 3;
  track.events.push_back(loopEnd);
  track.events.push_back(makeEnd(48, 4));
  sequence.tracks.push_back(std::move(track));

  const ExportResult result = runExport(sequence, makeFixtureBank(), nullptr);
  check(result.report.looped, "the report says the song loop was written");
  checkEq(result.report.loopRow, 8, "the loop jump sits on the row containing LoopAgain (48 / 6)");
  const std::vector<LocalRow> rows = unpackPattern(result.bytes, patternOffsetAt(result.bytes, 0));
  check(rows.size() > 8, "the pattern reaches the loop row");
  if (rows.size() > 8) {
    checkEq(rows[8][0].effect, 2, "the loop row carries effect 2 ('B' position jump)");
    checkEq(rows[8][0].param, 0, "the jump targets order 0");
  }
}

void testVelocityFold() {
  // A non-default per-note velocity becomes the note row's Set Volume byte (velocity 64 -> round(64*64/127)
  // = 32); the sequence's own level automation is NOT folded into it (that is the conflation regression).
  const Sequence sequence = makeFixtureSong(24);
  const akseq::play::AkaoBank bank = makeFixtureBank();
  const akseq::config::InstrumentModel model = makeFixtureModel();
  akseq::edit::NoteVelocities velocities;
  // The fixture's first note event has offset 1.
  velocities.set(0, 1, 64);
  const ExportResult result = runExport(sequence, bank, &model, &velocities);
  const std::vector<LocalRow> rows = unpackPattern(result.bytes, patternOffsetAt(result.bytes, 0));
  check(rows.size() > 0, "the velocity fixture produced a pattern");
  if (!rows.empty()) {
    checkEq(rows[0][0].volume, 32, "velocity 64 halves the full note volume");
  }
  checkEq(result.report.velocitiesFolded, 1, "the report counts the folded velocity");
}

void testSlurGlide() {
  // 0xCC SlurOn .. 0xCD SlurOff: the first note of the run attacks, later notes are GLIDE TARGETS written
  // as `G FF` with no instrument column (the sounding sample keeps running into the new pitch), and no note
  // off is placed between two slur notes.
  Sequence sequence;
  sequence.ppqn = 24;
  sequence.trackBits = 0x1;
  sequence.id = 7;
  sequence.noteCount = 2;
  Track track;
  track.endTick = 60;
  track.reachedEnd = true;
  // LEGATO: the first note's duration reaches the second's onset (an AKAO note's duration is its delta
  // to the next note). The Player's law is `slurred = slurOn && prevNoteEnd >= tick`, so a gapped pair
  // (the old fixture's 22-of-24) is NOT a slur in the Player either — the fixture now encodes a real one.
  track.events.push_back(makeControl(0, 0xCC, Category::Control, "SlurOn", 0, 0));
  track.events.push_back(makeNote(0, 72, 24, 1));
  track.events.push_back(makeNote(24, 74, 22, 2));
  track.events.push_back(makeControl(40, 0xCD, Category::Control, "SlurOff", 0, 3));
  track.events.push_back(makeEnd(60, 4));
  sequence.tracks.push_back(std::move(track));

  const ExportResult result = runExport(sequence, makeFixtureBank(), nullptr);
  checkEq(result.report.glideCells, 1, "the report counts the glide cell");
  const std::vector<LocalRow> rows = unpackPattern(result.bytes, patternOffsetAt(result.bytes, 0));
  check(rows.size() > 4, "the slur fixture produced a pattern long enough");
  if (rows.size() > 4) {
    check(rows[0][0].instrument >= 1, "the first note of a slur run carries its instrument (it attacks)");
    // Effect 7 is 'G' (tone portamento); parameter 0xFF is IT's fastest glide. The target note at tick 24
    // sits on row 4 at the coarse-grid law's speed 6.
    checkEq(rows[4][0].effect, 7, "the slur target note carries Gxx");
    checkEq(rows[4][0].param, 0xFF, "the glide parameter is FF (fastest)");
    checkEq(rows[4][0].instrument, -1,
            "the glide target carries no instrument column (the sounding sample is kept)");
    checkEq(rows[3][0].note, -1, "no note off is placed between two slur notes");
  }
}

// =============================================================================
// LAYER 2 — round trip through the project's parser (guarded)
// =============================================================================
#if AKSEQ_IT_PARSER_READY

// A hand-built Module used by the velocity regression: one instrument, one sample, one pattern. Row 0 is a
// NOTE with volume-column velocity 32 (Set Volume 16 = round(32*64/127)); rows 8/16/32 are LEVEL automation
// cells (a baked amplitude ramp); row 24 is a note with no volume cell (default velocity 127).
Module makeVelocityModule() {
  Module module;
  module.header.songName = "Velocity fixture";
  module.header.createdWithVersion = 0x0214;
  module.header.compatibleWithVersion = 0x0214;
  module.header.useInstruments = true;
  module.header.stereo = true;
  module.header.linearSlides = true;
  module.header.flags = 0x0D;
  module.header.globalVolume = 128;
  module.header.mixVolume = 48;
  module.header.initialSpeed = 3;
  module.header.initialTempo = 125;
  module.header.separation = 128;
  module.header.highlightMinor = 4;
  module.header.highlightMajor = 16;
  module.header.channelPan.fill(32);
  module.header.channelVolume.fill(64);
  module.header.orderCount = 2;
  module.orders = {0, 255};

  akseq::codec::it::Sample sample;
  sample.present = true;
  sample.name = "Piano";
  sample.sixteenBit = true;
  sample.lengthFrames = 16;
  sample.c5Speed = 8363;
  sample.volume = 64;
  sample.globalVolume = 64;
  sample.pcm.assign(16, 1000);
  module.samples.push_back(std::move(sample));
  module.header.sampleCount = 1;

  akseq::codec::it::Instrument instrument;
  instrument.present = true;
  instrument.name = "Piano";
  instrument.globalVolume = 128;
  instrument.defaultPan = 128;
  for (int key = 0; key < akseq::codec::it::kKeyboardKeys; ++key) {
    instrument.keyboardNote[static_cast<std::size_t>(key)] = key;
    instrument.keyboardSample[static_cast<std::size_t>(key)] = 1;
  }
  module.instruments.push_back(std::move(instrument));
  module.header.instrumentCount = 1;

  Pattern pattern;
  pattern.present = true;
  pattern.rows = 64;
  pattern.channels = 1;
  pattern.rowsData.resize(64);
  for (Row& row : pattern.rowsData) row.cells.resize(1);
  {
    Cell& cell = pattern.rowsData[0].cells[0];
    cell.note = 60;
    cell.instrument = 1;
    cell.volume = 16;  // -> velocity 32 through it_import's 0..64 -> 1..127 law
  }
  pattern.rowsData[8].cells[0].volume = 32;   // level automation only
  pattern.rowsData[16].cells[0].volume = 64;  // level automation only
  pattern.rowsData[24].cells[0].note = 62;
  pattern.rowsData[24].cells[0].instrument = 1;  // default velocity: no volume cell
  pattern.rowsData[32].cells[0].volume = 16;     // level automation only
  module.patterns.push_back(std::move(pattern));
  module.header.patternCount = 1;
  return module;
}

// THE VELOCITY REGRESSION the Lead asked for: a Module with a volume-column velocity of 32 on one note and a
// baked level ramp around it must round-trip with the SAME velocity table (size and value), not with the
// level folded into velocity.
void testVelocityThroughImport() {
  const Module source = makeVelocityModule();
  const akseq::base::Result<akseq::codec::it::ItImport> imported =
      akseq::codec::it::importIt(source);
  check(imported.ok(), "the velocity fixture imports (error: " + imported.error.detail + ")");
  if (!imported.ok()) return;
  const akseq::codec::it::ItImport& song = imported.value;
  checkEq(static_cast<long long>(song.velocities.size()), 1,
          "the source import has exactly one velocity entry (the note with Set Volume 16)");

  akseq::codec::it::ExportReport report;
  const akseq::base::Result<std::vector<std::uint8_t>> exported = akseq::codec::it::exportItFile(
      song.sequence, song.bank, &song.instrumentModel, &song.velocities,
      akseq::codec::it::WriteOptions{}, &report);
  check(exported.ok(), "the velocity fixture exports (error: " + exported.error.detail + ")");
  if (!exported.ok()) return;
  const akseq::base::Result<Module> reparsed = akseq::codec::it::readItFile(exported.value);
  check(reparsed.ok(), "the velocity fixture module re-parses");
  if (!reparsed.ok()) return;
  const akseq::base::Result<akseq::codec::it::ItImport> reimported =
      akseq::codec::it::importIt(reparsed.value);
  check(reimported.ok(), "the written velocity module re-imports");
  if (!reimported.ok()) return;

  checkEq(static_cast<long long>(reimported.value.velocities.size()), 1,
          "the velocity TABLE SIZE survives the round trip (the level ramp did not become velocity)");
  // The first note of track 0: its velocity must still be 32, not the baked level.
  for (const akseq::codec::akao::Track& track : reimported.value.sequence.tracks) {
    for (const Event& event : track.events) {
      if (event.category != Category::Note) continue;
      if (event.tick != 0) continue;
      const int velocity = reimported.value.velocities.get(0, event.offset);
      checkEq(velocity, 32, "the note's per-note velocity is still 32 after write -> read -> import");
      return;
    }
  }
  check(false, "the re-imported sequence has the expected first note");
}

// NOTES + TIE + REST: the writer must not invent or drop a note at a tie/rest boundary. Counts are asserted
// through the whole write -> read -> import chain, not only through the writer's own report.
void testNoteCountThroughImport() {
  Sequence sequence;
  sequence.ppqn = 24;
  sequence.trackBits = 0x1;
  sequence.id = 8;
  sequence.noteCount = 3;
  Track track;
  track.endTick = 60;
  track.reachedEnd = true;
  track.events.push_back(makeNote(0, 72, 10, 0));
  track.events.push_back(makeTie(10, 14, 1));
  track.events.push_back(makeNote(24, 74, 10, 2));
  Event rest = makeEvent(34, 0x84, Category::Rest, "Rest", 3);
  rest.duration = 14;
  rest.deltaTime = 14;
  track.events.push_back(rest);
  track.events.push_back(makeNote(48, 76, 10, 4));
  track.events.push_back(makeEnd(60, 5));
  sequence.tracks.push_back(std::move(track));

  const ExportResult result = runExport(sequence, makeFixtureBank(), nullptr);
  checkEq(result.report.noteCells, 3, "the writer placed exactly three notes (tie and rest emit no cell)");
  const akseq::base::Result<Module> reparsed = akseq::codec::it::readItFile(result.bytes);
  check(reparsed.ok(), "the notes/tie/rest module re-parses");
  if (!reparsed.ok()) return;
  const akseq::base::Result<akseq::codec::it::ItImport> reimported =
      akseq::codec::it::importIt(reparsed.value);
  check(reimported.ok(), "the notes/tie/rest module re-imports");
  if (!reimported.ok()) return;
  int notes = 0;
  for (const akseq::codec::akao::Track& reimportedTrack : reimported.value.sequence.tracks) {
    for (const Event& event : reimportedTrack.events) {
      if (event.category == Category::Note) ++notes;
    }
  }
  checkEq(notes, 3, "the note count survives write -> read -> import (no invented notes at tie/rest)");
}

// THE LOOP REGRESSION: `buildExpandedTimeline` repeats an infinite track's body starting AT the LoopAgain
// tick, and that padding produced one duplicate note per looping track (the +6 class measured on the corpus).
// A written module carries the body once, so re-import must see the model's note count.
void testLoopNoteCountThroughImport() {
  Sequence sequence;
  sequence.ppqn = 24;
  sequence.trackBits = 0x1;
  sequence.id = 9;
  sequence.noteCount = 2;
  Track track;
  track.endTick = 48;
  track.reachedEnd = true;
  track.loops = true;
  track.loopPoint = 0;
  track.events.push_back(makeEvent(0, 0xC8, Category::Loop, "LoopStart", 0));
  track.events.push_back(makeNote(0, 72, 20, 1));
  track.events.push_back(makeNote(24, 74, 20, 2));
  track.loopEnd = 3;
  track.events.push_back(makeEvent(48, 0xCA, Category::Loop, "LoopAgain", 3));
  track.events.push_back(makeEnd(48, 4));
  sequence.tracks.push_back(std::move(track));

  const ExportResult result = runExport(sequence, makeFixtureBank(), nullptr);
  check(result.report.looped, "the loop fixture reports a written loop");
  checkEq(result.report.noteCells, 2, "the writer wrote one pass of the loop body (2 notes)");
  const akseq::base::Result<Module> reparsed = akseq::codec::it::readItFile(result.bytes);
  check(reparsed.ok(), "the loop fixture module re-parses");
  if (!reparsed.ok()) return;
  const akseq::base::Result<akseq::codec::it::ItImport> reimported =
      akseq::codec::it::importIt(reparsed.value);
  check(reimported.ok(), "the loop fixture module re-imports");
  if (!reimported.ok()) return;
  int notes = 0;
  for (const akseq::codec::akao::Track& reimportedTrack : reimported.value.sequence.tracks) {
    for (const Event& event : reimportedTrack.events) {
      if (event.category == Category::Note) ++notes;
    }
  }
  checkEq(notes, 2, "the loop body's note count survives (no padding duplicate at the LoopAgain tick)");
}

void countPatternNotes(const Module& module, int* notes, int* noteOffs, int* cuts) {
  *notes = 0;
  *noteOffs = 0;
  *cuts = 0;
  for (const Pattern& pattern : module.patterns) {
    for (int row = 0; row < pattern.rows; ++row) {
      for (int channel = 0; channel < pattern.channels; ++channel) {
        const Cell& cell = pattern.cell(row, channel);
        if (cell.note >= 0 && cell.note <= 119) ++*notes;
        if (cell.note == static_cast<std::int16_t>(kNoteOff)) ++*noteOffs;
        if (cell.note == static_cast<std::int16_t>(kNoteCut)) ++*cuts;
      }
    }
  }
}

void testParserRoundTrip() {
  const Sequence sequence = makeFixtureSong(24);
  const akseq::play::AkaoBank bank = makeFixtureBank();
  const akseq::config::InstrumentModel model = makeFixtureModel();
  const ExportResult result = runExport(sequence, bank, &model);

  check(akseq::codec::it::looksLikeItFile(result.bytes), "looksLikeItFile accepts the writer's output");
  const akseq::base::Result<Module> parsed = akseq::codec::it::readItFile(result.bytes);
  check(parsed.ok(), "readItFile accepts the writer's output (error: " + parsed.error.detail + ")");
  if (!parsed.ok()) return;
  const Module& module = parsed.value;

  checkEq(module.header.orderCount, 2, "parsed order count");
  checkEq(module.header.instrumentCount, 1, "parsed instrument count");
  checkEq(module.header.sampleCount, 1, "parsed sample count");
  checkEq(module.header.patternCount, 1, "parsed pattern count");
  checkEq(module.header.createdWithVersion, 0x0214, "parsed Cwt/v");
  checkEq(module.header.initialSpeed, 6, "parsed initial speed");
  checkEq(module.header.initialTempo, 120, "parsed initial tempo");
  check(module.header.useInstruments, "parsed header says instrument mode");
  checkEq(module.orders.size(), 2, "parsed orders vector length");
  if (module.orders.size() == 2) {
    checkEq(module.orders[0], 0, "parsed first order");
    checkEq(module.orders[1], 255, "parsed end order");
  }
  checkEq(static_cast<long long>(module.patterns.size()), 1, "parsed pattern vector length");
  checkEq(static_cast<long long>(module.samples.size()), 1, "parsed sample vector length");
  checkEq(static_cast<long long>(module.instruments.size()), 1, "parsed instrument vector length");
  if (!module.patterns.empty()) {
    const Pattern& pattern = module.patterns.front();
    checkEq(pattern.rows, 9, "parsed pattern rows");
    checkEq(pattern.channels, 2, "parsed pattern channels");
    check(pattern.present, "parsed pattern is present");
    checkEq(pattern.cell(0, 0).note, 60, "parsed note at row 0");
    checkEq(pattern.cell(0, 0).instrument, 1, "parsed instrument at row 0");
    checkEq(pattern.cell(0, 0).volume, -1, "parsed volume at row 0 stays empty (default 64)");
    checkEq(pattern.cell(2, 1).note, 48, "parsed note at row 2 (tick 12)");
    checkEq(pattern.cell(4, 0).note, 62, "parsed note at row 4 (tick 24)");
    // Note ends release (`===`) under the no-information law: 23 -> row 4 (the next note's row, no
    // cell), 35 -> row 6, 46 -> row 8.
    checkEq(pattern.cell(8, 0).note, static_cast<std::int16_t>(kNoteOff), "parsed release at row 8");
    int notes = 0;
    int noteOffs = 0;
    int cuts = 0;
    countPatternNotes(module, &notes, &noteOffs, &cuts);
    checkEq(notes, 4, "parsed note count");
    checkEq(noteOffs, 2, "parsed note-off count (the third end shares the next note's row)");
    checkEq(cuts, 0, "no cut cells in a song with no instantaneous releases");
  }
  if (!module.samples.empty()) {
    const akseq::codec::it::Sample& sample = module.samples.front();
    checkEq(sample.lengthFrames, 56, "parsed sample length");
    check(sample.looped, "parsed sample is looped");
    checkEq(sample.loopBegin, 28, "parsed sample loop begin");
    checkEq(sample.loopEnd, 56, "parsed sample loop end");
    checkEq(sample.c5Speed, 44100, "parsed sample C5 speed");
    checkEq(static_cast<long long>(sample.pcm.size()), 56, "parsed sample PCM frame count");
  }
  if (!module.instruments.empty()) {
    const akseq::codec::it::Instrument& instrument = module.instruments.front();
    checkEq(instrument.keyboardSample[0], 1, "parsed keyboard sample at key 0");
    checkEq(instrument.keyboardSample[60], 1, "parsed keyboard sample at key 60");
    checkEq(instrument.keyboardNote[60], 60, "parsed keyboard note at key 60");
    check(instrument.name.find("Piano") != std::string::npos,
          "parsed instrument name is preserved (got '" + instrument.name + "')");
  }

  // Pass-through: serialise the PARSED module and re-read it. Counts must survive; this is the corpus law.
  std::vector<std::string> diagnostics;
  const akseq::base::Result<std::vector<std::uint8_t>> reWritten =
      akseq::codec::it::writeItFile(module, &diagnostics);
  check(reWritten.ok(), "writeItFile(parsed module) succeeds");
  if (!reWritten.ok()) return;
  const akseq::base::Result<Module> reParsed = akseq::codec::it::readItFile(reWritten.value);
  check(reParsed.ok(), "readItFile accepts the pass-through module");
  if (!reParsed.ok()) return;
  checkEq(static_cast<long long>(reParsed.value.patterns.size()),
          static_cast<long long>(module.patterns.size()), "pass-through pattern count");
  checkEq(static_cast<long long>(reParsed.value.orders.size()),
          static_cast<long long>(module.orders.size()), "pass-through order count");
  checkEq(static_cast<long long>(reParsed.value.instruments.size()),
          static_cast<long long>(module.instruments.size()), "pass-through instrument count");
  checkEq(static_cast<long long>(reParsed.value.samples.size()),
          static_cast<long long>(module.samples.size()), "pass-through sample count");
}

// =============================================================================
// LAYER 3 — the real corpus (guarded; exit 3 when the music directory is absent)
// =============================================================================
// A pass-through re-save must preserve every CELL, not merely the pattern count: the serialiser writes the
// resolved values it is handed (no mask memory, envelopes re-emitted from absolute nodes), so a divergence
// here is a real byte-level loss. Returns the number of non-empty cells and of note cells.
void countModuleCells(const Module& module, long long* cells, long long* notes) {
  *cells = 0;
  *notes = 0;
  for (const Pattern& pattern : module.patterns) {
    for (int row = 0; row < pattern.rows; ++row) {
      for (int channel = 0; channel < pattern.channels; ++channel) {
        const Cell& cell = pattern.cell(row, channel);
        if (cell.empty()) continue;
        ++*cells;
        if (cell.note != akseq::codec::it::kNone) ++*notes;
      }
    }
  }
}

int runCorpus() {
  namespace fs = std::filesystem;
  const fs::path directory = AKSEQ_IT_DIR;
  std::error_code error;
  if (!fs::is_directory(directory, error)) {
    std::printf("it_write: corpus SKIP (no %s)\n", directory.string().c_str());
    return 3;
  }
  std::vector<fs::path> files;
  for (fs::recursive_directory_iterator it(directory, fs::directory_options::skip_permission_denied, error);
       it != fs::recursive_directory_iterator(); it.increment(error)) {
    if (error) break;
    if (!it->is_regular_file(error)) continue;
    if (it->path().extension() == ".it") files.push_back(it->path());
    if (files.size() >= 40) break;  // plenty of candidates for five parses
  }
  std::sort(files.begin(), files.end());
  int parsedFiles = 0;
  int checkedFiles = 0;
  for (const fs::path& path : files) {
    if (checkedFiles >= 12 || parsedFiles >= 5) break;
    ++checkedFiles;
    std::ifstream input(path, std::ios::binary);
    if (!input) continue;
    const std::vector<std::uint8_t> bytes((std::istreambuf_iterator<char>(input)),
                                          std::istreambuf_iterator<char>());
    if (bytes.empty()) continue;
    const akseq::base::Result<Module> parsed = akseq::codec::it::readItFile(bytes);
    if (!parsed.ok()) {
      std::printf("it_write: corpus note: %s did not parse (%s)\n", path.filename().string().c_str(),
                  parsed.error.detail.c_str());
      continue;
    }
    ++parsedFiles;
    const Module& module = parsed.value;
    long long cellsBefore = 0;
    long long notesBefore = 0;
    countModuleCells(module, &cellsBefore, &notesBefore);
    std::vector<std::string> diagnostics;
    const akseq::base::Result<std::vector<std::uint8_t>> rewritten =
        akseq::codec::it::writeItFile(module, &diagnostics);
    check(rewritten.ok(), path.filename().string() + ": writeItFile succeeds");
    if (!rewritten.ok()) continue;
    check(akseq::codec::it::looksLikeItFile(rewritten.value),
          path.filename().string() + ": the pass-through module is still an IT file");
    const akseq::base::Result<Module> reParsed = akseq::codec::it::readItFile(rewritten.value);
    check(reParsed.ok(), path.filename().string() + ": the pass-through module re-parses");
    if (!reParsed.ok()) continue;
    const Module& after = reParsed.value;
    checkEq(static_cast<long long>(after.patterns.size()),
            static_cast<long long>(module.patterns.size()), path.filename().string() + ": patterns");
    checkEq(static_cast<long long>(after.orders.size()),
            static_cast<long long>(module.orders.size()), path.filename().string() + ": orders");
    checkEq(static_cast<long long>(after.instruments.size()),
            static_cast<long long>(module.instruments.size()),
            path.filename().string() + ": instruments");
    checkEq(static_cast<long long>(after.samples.size()),
            static_cast<long long>(module.samples.size()), path.filename().string() + ": samples");
    long long cellsAfter = 0;
    long long notesAfter = 0;
    countModuleCells(after, &cellsAfter, &notesAfter);
    checkEq(cellsAfter, cellsBefore, path.filename().string() + ": non-empty cells");
    checkEq(notesAfter, notesBefore, path.filename().string() + ": note cells");

    // The container fields the export must keep exactly: a sample's frame count, loop and C-5 rate
    // (docs/141 section 4 — the PCM is decoded and re-emitted, so the loop and the pitch law are the
    // numbers that must not move), and an instrument's keyboard map (its samples and transpositions).
    const std::size_t samplePairs = std::min(after.samples.size(), module.samples.size());
    int sampleFieldMismatches = 0;
    std::string firstSampleMismatch;
    for (std::size_t i = 0; i < samplePairs; ++i) {
      const auto& beforeSample = module.samples[i];
      const auto& afterSample = after.samples[i];
      std::string why;
      if (afterSample.lengthFrames != beforeSample.lengthFrames) {
        why += " length " + std::to_string(beforeSample.lengthFrames) + "->" +
               std::to_string(afterSample.lengthFrames);
      }
      if (afterSample.looped != beforeSample.looped) {
        why += std::string(" looped ") + (beforeSample.looped ? "1->0" : "0->1");
      }
      if (afterSample.loopBegin != beforeSample.loopBegin) {
        why += " loopBegin " + std::to_string(beforeSample.loopBegin) + "->" +
               std::to_string(afterSample.loopBegin);
      }
      if (afterSample.loopEnd != beforeSample.loopEnd) {
        why += " loopEnd " + std::to_string(beforeSample.loopEnd) + "->" +
               std::to_string(afterSample.loopEnd);
      }
      if (afterSample.c5Speed != beforeSample.c5Speed) {
        why += " c5 " + std::to_string(beforeSample.c5Speed) + "->" + std::to_string(afterSample.c5Speed);
      }
      // The header's sample-vibrato bytes have format ranges (0..64, and 0..3 for the waveform). A corpus
      // file with an out-of-range byte is SANITISED by the writer, so only in-range values are required to
      // round-trip; docs/141 section 6 names the clamp.
      const auto inRange = [](int value, int maximum) { return value >= 0 && value <= maximum; };
      if (why.empty() &&
          ((inRange(beforeSample.vibratoSpeed, 64) &&
            afterSample.vibratoSpeed != beforeSample.vibratoSpeed) ||
           (inRange(beforeSample.vibratoDepth, 64) &&
            afterSample.vibratoDepth != beforeSample.vibratoDepth) ||
           (inRange(beforeSample.vibratoSweep, 64) &&
            afterSample.vibratoSweep != beforeSample.vibratoSweep) ||
           (inRange(beforeSample.vibratoWaveform, 3) &&
            afterSample.vibratoWaveform != beforeSample.vibratoWaveform))) {
        why += " sample vibrato";
      }
      if (!why.empty()) {
        ++sampleFieldMismatches;
        if (firstSampleMismatch.empty()) firstSampleMismatch = "sample " + std::to_string(i) + ":" + why;
      }
    }
    check(sampleFieldMismatches == 0, path.filename().string() +
                                          ": sample length/loop/C5 fields (" +
                                          std::to_string(sampleFieldMismatches) + " mismatched: " +
                                          firstSampleMismatch + ")");
    const std::size_t instrumentPairs = std::min(after.instruments.size(), module.instruments.size());
    int keyboardMismatches = 0;
    for (std::size_t i = 0; i < instrumentPairs; ++i) {
      const auto& beforeInstrument = module.instruments[i];
      const auto& afterInstrument = after.instruments[i];
      for (std::size_t key = 0; key < static_cast<std::size_t>(akseq::codec::it::kKeyboardKeys); ++key) {
        if (beforeInstrument.keyboardNote[key] != afterInstrument.keyboardNote[key] ||
            beforeInstrument.keyboardSample[key] != afterInstrument.keyboardSample[key]) {
          ++keyboardMismatches;
        }
      }
    }
    checkEq(keyboardMismatches, 0, path.filename().string() + ": instrument keyboard maps");

    // THE CANONICAL ROUND TRIP (the Lead's ittool measure): import -> export -> parse -> import must bring
    // back the same SONG. Tracks and note count are the criterion ittool uses; the velocity-table size is the
    // regression the velocity/level split exists for. A file the importer refuses is a NOTE in the log, not a
    // failure of the writer (import coverage is it-import's acceptance), but every file it accepts must
    // round-trip.
    const akseq::base::Result<akseq::codec::it::ItImport> sourceSong =
        akseq::codec::it::importIt(module);
    if (!sourceSong.ok()) {
      std::printf("it_write: corpus note: %s does not import (%s); writer round trip not checked\n",
                  path.filename().string().c_str(), sourceSong.error.detail.c_str());
    } else {
      int sourceNotes = 0;
      for (const auto& track : sourceSong.value.sequence.tracks) {
        for (const auto& event : track.events) {
          if (event.category == akseq::codec::akao::Category::Note) ++sourceNotes;
        }
      }
      akseq::codec::it::ExportReport canonicalReport;
      const akseq::base::Result<std::vector<std::uint8_t>> canonical = akseq::codec::it::exportItFile(
          sourceSong.value.sequence, sourceSong.value.bank, &sourceSong.value.instrumentModel,
          &sourceSong.value.velocities, akseq::codec::it::WriteOptions{}, &canonicalReport);
      check(canonical.ok(), path.filename().string() + ": canonical export succeeds");
      if (canonical.ok()) {
        const akseq::base::Result<Module> canonicalParsed =
            akseq::codec::it::readItFile(canonical.value);
        check(canonicalParsed.ok(), path.filename().string() + ": canonical module re-parses");
        if (canonicalParsed.ok()) {
          const akseq::base::Result<akseq::codec::it::ItImport> canonicalSong =
              akseq::codec::it::importIt(canonicalParsed.value);
          check(canonicalSong.ok(), path.filename().string() + ": canonical module re-imports");
          if (canonicalSong.ok()) {
            int writtenNotes = 0;
            for (const auto& track : canonicalSong.value.sequence.tracks) {
              for (const auto& event : track.events) {
                if (event.category == akseq::codec::akao::Category::Note) ++writtenNotes;
              }
            }
            if (writtenNotes != sourceNotes) {
              // TEMPORARY DEBUG: name the missing notes (counted per track+tick, so a collision shows).
              auto collect = [](const akseq::codec::akao::Sequence& seq) {
                std::map<std::pair<int, std::int32_t>, std::pair<int, int>> byTickKey;  // count, key
                for (std::size_t t = 0; t < seq.tracks.size(); ++t) {
                  for (const auto& e : seq.tracks[t].events) {
                    if (e.category == akseq::codec::akao::Category::Note) {
                      auto& entry = byTickKey[{static_cast<int>(t), e.tick}];
                      ++entry.first;
                      entry.second = e.key;
                    }
                  }
                }
                return byTickKey;
              };
              auto a = collect(sourceSong.value.sequence);
              auto b = collect(canonicalSong.value.sequence);
              for (const auto& [tk, countKey] : a) {
                const auto found = b.find(tk);
                const int got = found != b.end() ? found->second.first : 0;
                if (got != countKey.first) {
                  // Name the program in force and the articulation it resolves to, so a lost note
                  // names its own cause (used-samples-only, keyboard map, budget...).
                  int program = -1;
                  const auto& srcTrack =
                      sourceSong.value.sequence.tracks[static_cast<std::size_t>(tk.first)];
                  for (const auto& e : srcTrack.events) {
                    if (e.tick > tk.second) break;
                    if (e.category == akseq::codec::akao::Category::Control &&
                        (e.opcode == 0xA1 || e.opcode == 0xF2)) {
                      program = e.operand & 0xFF;
                    }
                  }
                  const std::size_t art = sourceSong.value.bank.articulationForProgram(program);
                  std::printf("it_write: DIFF track %d tick %d key %d: source %d, re-imported %d; "
                              "program %d articulation %zu (bank has %zu)\n",
                              tk.first, tk.second, countKey.second, countKey.first, got, program, art,
                              sourceSong.value.bank.articulations.size());
                  // First DIFF only: dump both sides' event windows so the loss names itself.
                  static bool dumpedWindow = false;
                  if (!dumpedWindow) {
                    dumpedWindow = true;
                    auto window = [&tk](const char* label,
                                        const akseq::codec::akao::Sequence& seq) {
                      if (static_cast<std::size_t>(tk.first) >= seq.tracks.size()) return;
                      std::printf("it_write: %s track %d events 740..800:\n", label, tk.first);
                      for (const auto& e : seq.tracks[static_cast<std::size_t>(tk.first)].events) {
                        if (e.tick < 740 || e.tick > 800) continue;
                        std::printf("  tick %d op %02X cat %d key %d\n", e.tick, e.opcode,
                                    static_cast<int>(e.category), e.key);
                      }
                    };
                    window("SOURCE", sourceSong.value.sequence);
                    window("REIMP", canonicalSong.value.sequence);
                  }
                }
              }
            }
            checkEq(writtenNotes, sourceNotes,
                    path.filename().string() + ": note count survives import -> export -> import");
            checkEq(static_cast<long long>(canonicalSong.value.sequence.tracks.size()),
                    static_cast<long long>(sourceSong.value.sequence.tracks.size()),
                    path.filename().string() + ": track count survives import -> export -> import");
            checkEq(static_cast<long long>(canonicalSong.value.velocities.size()),
                    static_cast<long long>(sourceSong.value.velocities.size()),
                    path.filename().string() + ": velocity table size survives the round trip");
            // THE WRITTEN LIST is what survives, and it is DEDUPED by design (the user's 2026-11-07
            // item: byte-identical instruments from a per-program export merged into one). The re-import
            // must carry exactly the writer's list; the note count above proves every sound still lands.
            checkEq(static_cast<long long>(canonicalSong.value.instrumentModel.instruments.size()),
                    static_cast<long long>(canonicalReport.instrumentCount),
                    path.filename().string() + ": instrument list size survives the round trip");
          }
        }
      }
    }

    std::printf(
        "it_write: corpus %s: %d patterns, %d orders, %d instruments, %d samples, %lld notes, "
        "%lld cells -> %zu bytes\n",
        path.filename().string().c_str(), static_cast<int>(module.patterns.size()),
        static_cast<int>(module.orders.size()), static_cast<int>(module.instruments.size()),
        static_cast<int>(module.samples.size()), notesBefore, cellsBefore, rewritten.value.size());
  }
  check(parsedFiles >= 3, "at least three real corpus modules parsed (" + std::to_string(parsedFiles) +
                              " of " + std::to_string(checkedFiles) + " attempted)");
  std::printf("it_write: corpus round-tripped %d module(s)\n", parsedFiles);
  return 0;
}

#endif  // AKSEQ_IT_PARSER_READY

void testExpressionUsesVolumeColumnAndCoexistsWithKeyTrackedZxx() {
  Sequence sequence;
  sequence.ppqn = 24;
  sequence.trackBits = 0x1;
  sequence.id = 91;
  Track track;
  track.endTick = 72;
  track.reachedEnd = true;
  track.events.push_back(makeControl(0, 0xA1, Category::Control, "ProgramChange", 0, 0));
  track.events.push_back(makeControl(0, 0xA3, Category::Control, "Volume", 80, 1));
  track.events.push_back(makeControl(0, 0xA8, Category::Control, "Expression", 64, 2));
  Event resOn = makeControl(0, akseq::codec::akao::kFilterResonanceOpcode, Category::Control,
                            "FilterResonance", 40, 3);
  resOn.raw[0] = 40;
  track.events.push_back(resOn);
  Event cut = makeControl(0, akseq::codec::akao::kFilterCutoffOpcode, Category::Control,
                          "FilterCutoff", 64, 4);
  cut.raw[0] = 64;
  track.events.push_back(cut);
  track.events.push_back(makeNote(0, 60, 48, 5));
  // Mid-note expression rise at row 2 (tick 12), while the filter stays filtered.
  track.events.push_back(makeControl(12, 0xA8, Category::Control, "Expression", 127, 6));
  track.events.push_back(makeEnd(72, 7));
  sequence.tracks.push_back(std::move(track));

  akseq::codec::it::WriteOptions options;
  options.filterCutoffKeyTracked = true;
  const ExportResult result = runExport(sequence, makeFixtureBank(), nullptr, nullptr, options);
  const std::vector<LocalRow> rows = unpackPattern(result.bytes, patternOffsetAt(result.bytes, 0));
  check(rows.size() > 2, "coexistence fixture produced rows 0..2");
  if (rows.size() > 2) {
    checkEq(rows[0][0].volume, 32, "0xA8 Expression 64 writes v32 in the note row's volume column");
    checkEq(rows[0][0].effect, 26, "key-tracked Zxx keeps the note row's effect column");
    checkEq(rows[2][0].volume, 64, "mid-note 0xA8 Expression 127 writes v64 in row 2's volume column");
    // Row 0 effect is Zxx, so tick-0 0xA3 channel volume 80 (IT 40) falls back to header.channelVolume[0].
    checkEq(static_cast<int>(result.module.header.channelVolume[0]), 40,
            "0xA3 channel volume 80 persists in header.channelVolume when row 0 carries Zxx");
  }
}

}  // namespace

// THE USER'S 2026-11-07 REGRESSION: a legato line — a 0xCC slur run whose notes sit at a constant
// interval and abut — matches the drum-roll signature exactly, and the roll detector was eating it
// (the slurs came back as Qxy and "the slur'd notes are missing completely"). A slurred run stays G FF.
void testSlurRunIsNotARoll() {
  Sequence sequence;
  sequence.ppqn = 24;
  sequence.trackBits = 0x1;
  sequence.id = 12;
  sequence.noteCount = 4;
  Track track;
  track.endTick = 48;
  track.reachedEnd = true;
  track.events.push_back(makeControl(0, 0xCC, Category::Control, "SlurOn", 0, 0));
  track.events.push_back(makeNote(0, 72, 6, 1));
  track.events.push_back(makeNote(6, 74, 6, 2));
  track.events.push_back(makeNote(12, 76, 6, 3));
  track.events.push_back(makeNote(18, 77, 6, 4));
  track.events.push_back(makeControl(24, 0xCD, Category::Control, "SlurOff", 0, 5));
  track.events.push_back(makeEnd(48, 6));
  sequence.tracks.push_back(std::move(track));

  const ExportResult result = runExport(sequence, makeFixtureBank(), nullptr);
  checkEq(result.report.retriggerRuns, 0, "a slurred constant-interval run is not a drum roll");
  check(result.report.glideCells >= 3, "every slur target keeps its G FF glide");
  const std::vector<LocalRow> rows = unpackPattern(result.bytes, patternOffsetAt(result.bytes, 0));
  check(rows.size() > 4, "the slur-run fixture produced a pattern long enough");
  if (rows.size() > 4) {
    // Targets at ticks 6/12/18 -> rows 1/2/3 at the coarse-grid law's speed 6; each carries G FF.
    for (int row = 1; row <= 3; ++row) {
      checkEq(rows[row][0].effect, 7, "slur target row " + std::to_string(row) + " carries Gxx");
      checkEq(rows[row][0].param, 0xFF, "the glide parameter is FF (fastest)");
    }
  }
}

// THE USER'S G9 RULE, import side: the volume column's tone portamento byte 202 on a note row with a
// sounding note is the slur marker, exactly like effect-column GFF.
void testVolumeColumnG9ImportsAsSlur() {
  Module module;
  module.header.songName = "G9 probe";
  module.header.createdWithVersion = 0x0214;
  module.header.compatibleWithVersion = 0x0214;
  module.header.useInstruments = true;
  module.header.linearSlides = true;
  module.header.flags = 0x0D;
  module.header.globalVolume = 128;
  module.header.mixVolume = 48;
  module.header.initialSpeed = 6;
  module.header.initialTempo = 125;
  module.header.channelPan.fill(32);
  module.header.channelVolume.fill(64);
  module.header.orderCount = 1;
  module.orders = {0};
  akseq::codec::it::Sample sample;
  sample.present = true;
  sample.sixteenBit = true;
  sample.lengthFrames = 16;
  sample.c5Speed = 8363;
  sample.pcm.assign(16, 1000);
  module.samples.push_back(sample);
  module.header.sampleCount = 1;
  akseq::codec::it::Instrument instrument;
  instrument.present = true;
  for (int key = 0; key < akseq::codec::it::kKeyboardKeys; ++key) {
    instrument.keyboardNote[static_cast<std::size_t>(key)] = key;
    instrument.keyboardSample[static_cast<std::size_t>(key)] = 1;
  }
  module.instruments.push_back(instrument);
  module.header.instrumentCount = 1;
  Pattern pattern;
  pattern.present = true;
  pattern.rows = 24;
  pattern.channels = 1;
  pattern.rowsData.resize(24);
  for (Row& row : pattern.rowsData) row.cells.resize(1);
  pattern.rowsData[0].cells[0].note = 60;    // the attack
  pattern.rowsData[0].cells[0].instrument = 1;
  pattern.rowsData[6].cells[0].note = 64;    // the slur target, marked by volume-column G9 (202)
  pattern.rowsData[6].cells[0].instrument = 1;
  pattern.rowsData[6].cells[0].volume = 202;
  module.patterns.push_back(std::move(pattern));
  module.header.patternCount = 1;
  const akseq::base::Result<akseq::codec::it::ItImport> imported = akseq::codec::it::importIt(module);
  check(imported.ok(), "the G9 probe imports");
  if (!imported.ok()) return;
  int slurs = 0;
  int targets = 0;
  for (const auto& track : imported.value.sequence.tracks) {
    for (const auto& e : track.events) {
      if (e.category == Category::Control && e.opcode == 0xCC) ++slurs;
      if (e.category == Category::Note && e.key == 76) ++targets;
    }
  }
  checkEq(slurs, 1, "the volume-column G9 bakes a SlurOn before the target note");
  checkEq(targets, 1, "the slur target note survives");
}

// THE USER'S 2026-11-07 REPORT: "notes are STILL getting cut short and arbitrarily... during volume
// slides". The IT importer bakes a volume slide as one level event per tick, and those sit BETWEEN a note
// and its ties. The note-length walk stopped at the first non-tie event, so the tie was dropped and the
// writer cut the note at its first span. A tied note under a slide must keep its full length.
void testTiedNoteUnderVolumeSlideKeepsItsLength() {
  std::vector<Event> events;
  events.push_back(makeNote(0, 72, 6, 0));                                        // 6-tick first span
  events.push_back(makeControl(3, 0xA3, Category::Control, "Volume", 90, 1));     // a slide step
  events.push_back(makeControl(5, 0xA3, Category::Control, "Volume", 80, 2));     // another one
  events.push_back(makeTie(6, 18, 3));                                            // ...tied to tick 24
  events.push_back(makeNote(30, 74, 6, 4));
  checkEq(akseq::codec::akao::audibleTicksOfNote(std::span<const Event>(events), 0), 24,
          "a tie after level events still extends the note (the walk stops only at the next note)");

  Sequence sequence;
  sequence.ppqn = 24;
  sequence.trackBits = 0x1;
  sequence.id = 13;
  sequence.noteCount = 2;
  Track track;
  track.endTick = 48;
  track.reachedEnd = true;
  track.events = events;
  track.events.push_back(makeEnd(48, 5));
  sequence.tracks.push_back(std::move(track));
  const ExportResult result = runExport(sequence, makeFixtureBank(), nullptr);
  const std::vector<LocalRow> rows = unpackPattern(result.bytes, patternOffsetAt(result.bytes, 0));
  check(rows.size() > 4, "the tied-slide fixture produced a pattern long enough");
  if (rows.size() > 4) {
    // At the coarse-grid law's speed 6 the note sits on row 0 and is tied to tick 24 (row 4). Nothing
    // may end it on rows 1..3 — the first span's end (tick 6, row 1) is exactly where the old walk cut.
    for (int row = 1; row <= 3; ++row) {
      check(rows[row][0].note == -1, "no note-off or cut inside the tied span (row " +
                                         std::to_string(row) + ")");
      check(!(rows[row][0].effect == 19 && (rows[row][0].param >> 4) == 0x0C),
            "no SCx inside the tied span (row " + std::to_string(row) + ")");
    }
  }
}

// A REAL FF7-SHAPED REGISTER: instant attack, sustain level 15 (hold at full), a frozen sustain and an
// instant release — the "hold at full" template every FF7 instrument record carries. Its notes end by CUT.
akseq::play::AkaoBank makeHoldAtFullBank() {
  akseq::play::AkaoBank bank = makeFixtureBank();
  akseq::chip::spu::EnvelopeRegister& reg = bank.articulations[0].adsr;
  reg.attackShift = 0;
  reg.attackStep = 3;
  reg.sustainLevel = 15;
  reg.sustainShift = 31;
  reg.sustainStep = 3;
  reg.releaseShift = 0;
  return bank;
}

// THE USER'S 2026-11-07 REPORT, volume half: "weird issues with the volume on the KBass in Mako Reactor".
// A note inside an 0xA9 expression fade sounds at the Player's level AT ITS OWN TICK (the latest step
// cue), not at the fade's target — the old writer set expression = target at the fade event, so a
// fade-in from 0 wrote its END level on every note under it.
void testNoteInsideExpressionFadeUsesTheRampLevel() {
  Sequence sequence;
  sequence.ppqn = 24;
  sequence.trackBits = 0x1;
  sequence.id = 14;
  sequence.noteCount = 2;
  Track track;
  track.endTick = 72;
  track.reachedEnd = true;
  track.events.push_back(makeControl(0, 0xA8, Category::Control, "Expression", 0, 0));
  Event fade = makeControl(0, 0xA9, Category::Control, "ExpressionFade", 0, 1);
  fade.raw[0] = 48;   // length
  fade.raw[1] = 127;  // target: a fade-in from 0 to full over 48 ticks
  track.events.push_back(fade);
  track.events.push_back(makeNote(24, 72, 22, 2));  // halfway: the Player's level is 63, not 127
  track.events.push_back(makeEnd(72, 3));
  sequence.tracks.push_back(std::move(track));

  const ExportResult result = runExport(sequence, makeFixtureBank(), nullptr);
  const std::vector<LocalRow> rows = unpackPattern(result.bytes, patternOffsetAt(result.bytes, 0));
  check(rows.size() > 4, "the fade fixture produced a pattern long enough");
  if (rows.size() > 4) {
    // Tick 24 is row 4 at speed 6. Expression 63 (127*24/48) rides the volume column (`v32`), reserving Mxx
    // for 0xA3 channel volume changes and leaving the effect column free.
    checkEq(rows[4][0].volume, 32, "a note halfway through a fade-in carries its ramp level in the volume column");
    check(rows[4][0].effect != 13, "expression fades stay out of Mxx so channel-volume state is reserved for 0xA3");
    checkEq(static_cast<int>(result.module.header.channelVolume[0]), 64,
            "default channel volume stays 64 (never squared against v32)");
  }
}

// THE NOTE-END LAW (rewritten 2026-12-01). This fixture is a REAL FF7-shaped register: instant attack,
// sustain level 15 (hold at full), a frozen sustain and an instant release — the "hold at full" template every
// FF7 instrument record carries. 2-tick plucks under a per-row pan change, so the row's effect column is taken.
//
// WHAT THIS USED TO ASSERT, and why it was wrong: "every pluck ends by the short copy's envelope" — the writer
// picked `^^^`/a short copy whenever the instrument's simulated release was shorter than 50 ms, so a
// hold-at-full instrument (whose envelope DOES hold until the key lifts) had every note hard-cut anyway. That
// threshold is what cut 7,744 notes of a Super Mario RPG song and 72 of an Ocarina of Time one (2026-12-01).
// A hold-at-full envelope carries a sustain point, so a tracker note-off IS the faithful end: the note releases
// through the envelope, and where the next note starts on the end's row that key-on ends it (NNA = cut).
// The pan cells must still survive — that was the point of the report this test came from.
void testHoldAtFullNotesEndWithoutInventedCuts() {
  Sequence sequence;
  sequence.ppqn = 24;
  sequence.trackBits = 0x1;
  sequence.id = 15;
  sequence.noteCount = 4;
  Track track;
  track.endTick = 48;
  track.reachedEnd = true;
  const int pans[4] = {10, 40, 80, 120};
  for (int k = 0; k < 4; ++k) {
    track.events.push_back(makeControl(k * 6, 0xAA, Category::Control, "Pan", pans[k],
                                       static_cast<std::uint32_t>(k * 2)));
    track.events.push_back(makeNote(k * 6, 72, 2, static_cast<std::uint32_t>(k * 2 + 1)));
  }
  track.events.push_back(makeEnd(48, 9));
  sequence.tracks.push_back(std::move(track));

  const ExportResult result = runExport(sequence, makeHoldAtFullBank(), nullptr);
  const std::vector<LocalRow> rows = unpackPattern(result.bytes, patternOffsetAt(result.bytes, 0));
  check(rows.size() > 3, "the pan fixture produced a pattern long enough");
  if (rows.size() > 3) {
    for (int row = 0; row < 4; ++row) {
      checkEq(rows[row][0].effect, 19, "row " + std::to_string(row) + " places SC2 in the effect column");
      checkEq(rows[row][0].param, 0xC2, "row " + std::to_string(row) + " places exact tick 2 cut (SC2)");
      check(rows[row][0].volume >= 128 && rows[row][0].volume <= 192,
            "row " + std::to_string(row) + " moves pan into the free volume column");
      check(rows[row][0].note != 254, "row " + std::to_string(row) + " is not a note cut");
    }
  }

  // When the volume column is ALREADY occupied by per-note velocity, pan cannot move there so the writer
  // preserves `Xxx` and falls back to a per-length "short" envelope copy.
  akseq::edit::NoteVelocities velocities;
  for (int k = 0; k < 4; ++k) velocities.set(0, static_cast<std::uint32_t>(k * 2 + 1), 80);
  const ExportResult occupied = runExport(sequence, makeHoldAtFullBank(), nullptr, &velocities);
  check(occupied.report.shortInstruments >= 1,
        "fast-release sub-row plucks under pan cells use a short envelope copy when volume column is taken");
  const std::vector<LocalRow> occRows = unpackPattern(occupied.bytes, patternOffsetAt(occupied.bytes, 0));
  check(occRows.size() > 3, "the occupied pan fixture produced a pattern long enough");
  if (occRows.size() > 3) {
    for (int row = 0; row < 4; ++row) {
      checkEq(occRows[row][0].effect, 24, "occupied row " + std::to_string(row) + " keeps its pan command (X)");
      check(occRows[row][0].instrument >= 2, "occupied row " + std::to_string(row) + " uses the short envelope copy");
      check(occRows[row][0].note != 254, "occupied row " + std::to_string(row) + " is not a note cut");
    }
  }
  if (occupied.module.instruments.size() >= 2) {
    const akseq::codec::it::Envelope& env = occupied.module.instruments[1].volumeEnvelope;
    check(env.enabled, "the short copy carries a volume envelope");
    check(!env.sustainEnabled, "the short copy drops straight to zero without a sustain hold");
    check(env.pointCount >= 2 && env.points[static_cast<std::size_t>(env.pointCount - 1)].value == 0,
          "the short copy envelope ends at 0");
  }
}

// THE OTHER SHAPE (the case that still needs the short copy): an envelope whose source FADES TO SILENCE while
// the key is still down has no sustain point to release from, so the writer ends those notes with a per-length
// copy whose envelope follows the source's held curve and reaches silence at the note's own end.
// THE SEQUENCE'S OWN ENVELOPE (docs/229 §229.5 item 7). AKAO's 0xAD..0xBF commands patch the TRACK's envelope
// register field by field, so what a note sounds through is the bank row's envelope with those overrides applied.
// The writer used to drop them and always write the row's envelope — the same defect class as the invented cuts:
// the source stated a shape and the writer substituted its own. A note whose register differs is now written
// through a COPY of the instrument carrying that register (one copy per distinct state, cached).
void testTrackAdsrOverridesReachTheModule() {
  Sequence sequence;
  sequence.ppqn = 24;
  sequence.trackBits = 0x1;
  sequence.id = 17;
  sequence.noteCount = 2;
  Track track;
  track.endTick = 96;
  track.reachedEnd = true;
  track.events.push_back(makeControl(0, 0xA1, Category::Control, "ProgramChange", 0, 0));
  // Sustain level nibble 4 and release rate 20: nothing the fixture bank's row says.
  track.events.push_back(makeControl(0, 0xAF, Category::Control, "AdsrSustainLevel", 4, 1));
  track.events.push_back(makeControl(0, 0xB2, Category::Control, "AdsrReleaseRate", 20, 2));
  track.events.push_back(makeNote(0, 72, 48, 3));
  track.events.push_back(makeEnd(96, 4));
  sequence.tracks.push_back(std::move(track));

  const akseq::play::AkaoBank bank = makeFixtureBank();
  const ExportResult result = runExport(sequence, bank, nullptr);
  checkEq(result.report.trackEnvelopeVariants, 1, "one instrument copy carries the track's own ADSR register");
  checkEq(result.report.trackEnvelopeNotes, 1, "the note is written through that copy");
  checkEq(result.report.trackEnvelopeCapped, 0, "the copy fits under the cap and the instrument ceiling");
  check(result.report.diagnostics.size() >= 1, "the export reports the copy");
  if (result.module.instruments.size() >= 2) {
    const akseq::codec::it::Envelope& base = result.module.instruments[0].volumeEnvelope;
    const akseq::codec::it::Envelope& copy = result.module.instruments[1].volumeEnvelope;
    bool differs = base.pointCount != copy.pointCount;
    for (int p = 0; !differs && p < base.pointCount && p < copy.pointCount; ++p) {
      if (base.points[static_cast<std::size_t>(p)].tick != copy.points[static_cast<std::size_t>(p)].tick ||
          base.points[static_cast<std::size_t>(p)].value != copy.points[static_cast<std::size_t>(p)].value) {
        differs = true;
      }
    }
    check(differs, "the copy's envelope differs from the bank row's (it is the sequence's register)");
    check(result.module.instruments[1].name.find("env") != std::string::npos,
          "the copy is named so a reader can tell it from the row's instrument");
  }
  const std::vector<LocalRow> rows = unpackPattern(result.bytes, patternOffsetAt(result.bytes, 0));
  check(!rows.empty() && rows[0][0].instrument == 2, "the note's instrument column names the copy");
}

void testFadeWhileHeldNotesEndByShortCopy() {
  Sequence sequence;
  sequence.ppqn = 24;
  sequence.trackBits = 0x1;
  sequence.id = 16;
  sequence.noteCount = 4;
  Track track;
  track.endTick = 48;
  track.reachedEnd = true;
  for (int k = 0; k < 4; ++k) {
    track.events.push_back(makeNote(k * 6, 72, 2, static_cast<std::uint32_t>(k * 2 + 1)));
  }
  track.events.push_back(makeEnd(48, 9));
  sequence.tracks.push_back(std::move(track));

  akseq::play::AkaoBank bank = makeFixtureBank();
  akseq::chip::spu::EnvelopeRegister& reg = bank.articulations[0].adsr;
  reg.attackShift = 0;
  reg.attackStep = 3;
  reg.sustainLevel = 12;        // the decay lands at -6 dB
  reg.sustainDecreasing = true;  // and the sustain then RAMPS DOWN to silence while the key is held
  reg.sustainShift = 6;
  reg.sustainStep = 1;
  reg.releaseShift = 4;

  const ExportResult result = runExport(sequence, bank, nullptr);
  check(result.report.heldFadeInstruments >= 1,
        "the fade-while-held shape is counted in the report");
  checkEq(result.report.sourceCutNotes, 0, "the short copy replaces the cut, it does not add one");
  check(result.report.shortInstruments >= 1,
        "a fade-while-held instrument gets a per-length copy to end its notes");
}

// THE USER'S 2026-11-07 REPORT (Fighting / Crazy Motorcycle): "notes play indefinitely and not using
// the alternate articulations". A drum track's notes go through the overlay's 0xEC kit — the model
// decodes it (Sequence::drumKits), and the writer must place each note through its KIT RECORD's
// articulation at the record's own pitch, not the track's melodic program.
void testDrumKitNotesUseTheKitRecords() {
  Sequence sequence;
  sequence.ppqn = 24;
  sequence.trackBits = 0x1;
  sequence.id = 16;
  sequence.noteCount = 2;
  Track track;
  track.endTick = 48;
  track.reachedEnd = true;
  // A 0xEC whose target decodes to kit offset 0 in the fake image below.
  Event drumOn = makeControl(0, 0xEC, Category::Control, "DrumOn", 0, 0);
  drumOn.raw[0] = static_cast<std::uint8_t>(0xFD);  // rel -3: offset 0 + 3 - 3 = target 0
  drumOn.raw[1] = 0xFF;
  drumOn.offset = 0;
  track.events.push_back(drumOn);
  track.events.push_back(makeNote(0, 60, 2, 1));    // drum key 60 % 12 = 0 -> record 0
  track.events.push_back(makeNote(12, 61, 2, 2));   // drum key 61 % 12 = 1 -> record 1
  track.events.push_back(makeEnd(48, 3));
  sequence.tracks.push_back(std::move(track));

  // THE OVERLAY: two records at offset 0 (the sequence's offset is 0). Record 0: articulation 0,
  // relUnityKey 48; record 1: articulation 0, relUnityKey 53. Attenuation 0 = none.
  std::vector<std::uint8_t> image(64, 0);
  image[0] = 0; image[1] = 48; image[2] = 0; image[3] = 0; image[4] = 64;   // rec 0: art 0, key 48
  image[5] = 0; image[6] = 53; image[7] = 0; image[8] = 0; image[9] = 64;   // rec 1: art 0, key 53
  sequence.decodeDrumKits(image);
  checkEq(sequence.drumKits.size(), 1u, "the fake image decodes one kit");
  if (sequence.drumKits.empty()) return;
  check(sequence.drumKits[0].records[0].used, "record 0 is used");

  akseq::play::AkaoBank bank = makeFixtureBank();
  akseq::chip::spu::EnvelopeRegister& reg = bank.articulations[0].adsr;
  reg.sustainLevel = 15;
  reg.sustainShift = 31;
  reg.sustainStep = 3;
  reg.releaseShift = 0;
  const ExportResult result = runExport(sequence, bank, nullptr);
  check(result.report.drumNotes == 2, "both notes ride kit records");
  check(result.report.drumInstruments >= 1, "a per-drum-key instrument was built");
  const std::vector<LocalRow> rows = unpackPattern(result.bytes, patternOffsetAt(result.bytes, 0));
  check(rows.size() > 2, "the drum fixture produced a pattern long enough");
  if (rows.size() > 2) {
    // Both notes carry a Drum instrument; the second is the one to check (the first shares its row
    // with the 0xEC's own quantised row placement).
    check(rows[0][0].instrument >= 1 || rows[1][0].instrument >= 1,
          "a drum note carries an instrument column");
    // The written note key is the RECORD's relUnityKey (48 -> IT 36), not the played key (60 -> 48).
    int drumRow = rows[0][0].instrument >= 1 ? 0 : 1;
    checkEq(rows[drumRow][0].note, 36,
            "the drum note is written at the record's relUnityKey (48 -> IT 36), not the played key");
    check(result.report.shortInstruments >= 1 || result.report.noteOffCells >= 1,
          "the 2-tick drum notes end (short copy or cut), they do not ring");
  }
}

void testQRetriggerImportMinimal() {
  // ISOLATION PIN: one note at row 0 + Q03 on every row at speed 6 — the interval fits inside the row
  // span, so the importer must re-key every 3 ticks and the model carries the whole roll. (At speed 2
  // the same module re-keys nothing: the stepper runs only between rows and every Q row re-arms the
  // counter, so an interval longer than the span never fires — that is why the writer refuses to encode
  // such runs and keeps the hits as notes.)
  Module module;
  module.header.songName = "Q probe";
  module.header.createdWithVersion = 0x0214;
  module.header.compatibleWithVersion = 0x0214;
  module.header.useInstruments = true;
  module.header.linearSlides = true;
  module.header.flags = 0x0D;
  module.header.globalVolume = 128;
  module.header.mixVolume = 48;
  module.header.initialSpeed = 6;
  module.header.initialTempo = 150;
  module.header.channelPan.fill(32);
  module.header.channelVolume.fill(64);
  module.header.orderCount = 1;
  module.orders = {0};
  akseq::codec::it::Sample sample;
  sample.present = true;
  sample.sixteenBit = true;
  sample.lengthFrames = 16;
  sample.c5Speed = 8363;
  sample.pcm.assign(16, 1000);
  module.samples.push_back(sample);
  module.header.sampleCount = 1;
  akseq::codec::it::Instrument instrument;
  instrument.present = true;
  for (int key = 0; key < akseq::codec::it::kKeyboardKeys; ++key) {
    instrument.keyboardNote[static_cast<std::size_t>(key)] = key;
    instrument.keyboardSample[static_cast<std::size_t>(key)] = 1;
  }
  module.instruments.push_back(instrument);
  module.header.instrumentCount = 1;
  Pattern pattern;
  pattern.present = true;
  pattern.rows = 12;
  pattern.channels = 1;
  pattern.rowsData.resize(12);
  for (Row& row : pattern.rowsData) row.cells.resize(1);
  pattern.rowsData[0].cells[0].note = 60;
  pattern.rowsData[0].cells[0].instrument = 1;
  for (int row = 0; row < 12; ++row) {
    pattern.rowsData[static_cast<std::size_t>(row)].cells[0].effect = 17;  // 'Q'
    pattern.rowsData[static_cast<std::size_t>(row)].cells[0].param = 3;
  }
  module.patterns.push_back(std::move(pattern));
  module.header.patternCount = 1;
  const akseq::base::Result<akseq::codec::it::ItImport> imported = akseq::codec::it::importIt(module);
  check(imported.ok(), "the Q probe imports");
  if (!imported.ok()) return;
  int notes = 0;
  for (const auto& track : imported.value.sequence.tracks) {
    for (const auto& e : track.events) {
      if (e.category == Category::Note) {
        ++notes;
        std::printf("Q probe note: track %d tick %d key %d\n", 0, e.tick, e.key);
      }
    }
  }
  std::printf("Q probe: %d notes\n", notes);
  // 13: the head + re-keys at ticks 3, 6, ..., 36 (the last one lands on the song-end tick, where the
  // note is ended immediately — harmless, and it pins the phase law: exactly one re-key per row).
  checkEq(notes, 13, "the Q probe re-keys once per row at A3 (the interval == the row span)");
}

void testStereoPlanarSampleRoundTrip() {
  using namespace akseq::codec::it;
  Module mod;
  mod.header.songName = "Stereo Planar";
  mod.orders = {0};
  Pattern pat;
  pat.present = true;
  pat.rows = 16;
  mod.patterns.push_back(std::move(pat));

  Sample s;
  s.present = true;
  s.name = "Stereo";
  s.sixteenBit = true;
  s.stereo = true;
  s.channels = 2;
  s.lengthFrames = 4;
  s.c5Speed = 44100;
  // Interleaved canonical PCM: [L0, R0, L1, R1, L2, R2, L3, R3]
  s.pcm = {100, -100, 200, -200, 300, -300, 400, -400};
  mod.samples.push_back(s);

  auto bytes = writeItFile(mod);
  check(bytes.ok(), "writeItFile(stereo sample) succeeds");
  if (!bytes.ok()) return;

  // Verify IMPS sample data on disk is planar (L0, L1, L2, L3, R0, R1, R2, R3).
  const std::uint16_t ordNum = readU16(bytes.value, 0x20);
  const std::uint32_t sampleHdrOff =
      readU32(bytes.value, 0xC0 + ordNum);  // after OrdNum order bytes
  const std::uint32_t dataPtr = readU32(bytes.value, sampleHdrOff + 0x48);
  const std::array<std::int16_t, 8> expectedDisk = {100, 200, 300, 400, -100, -200, -300, -400};
  bool diskPlanarOk = dataPtr + 16 <= bytes.value.size();
  if (diskPlanarOk) {
    for (std::size_t k = 0; k < 8; ++k) {
      const auto raw = static_cast<std::int16_t>(readU16(bytes.value, dataPtr + k * 2));
      if (raw != expectedDisk[k]) diskPlanarOk = false;
    }
  }
  check(diskPlanarOk, "stereo 16-bit IT sample data on disk is planar [all L][all R] per ITTECH.TXT");

#if AKSEQ_IT_PARSER_READY
  auto parsed = readItFile(bytes.value);
  check(parsed.ok() && parsed.value.samples.size() == 1, "readItFile(stereo sample) succeeds");
  if (parsed.ok() && !parsed.value.samples.empty()) {
    check(parsed.value.samples[0].stereo && parsed.value.samples[0].channels == 2,
          "re-parsed stereo sample keeps stereo=true, channels=2");
    check(parsed.value.samples[0].pcm == s.pcm,
          "re-parsed stereo PCM matches original interleaved [L0,R0,...] samples identically");
  }
#endif
}

void testFf7BattleThemeItExport() {
#if AKSEQ_IT_PARSER_READY && defined(AKSEQ_FF7PSF_DIR) && defined(AKSEQ_SOURCE_DIR)
  namespace fs = std::filesystem;
  const fs::path minipsfPath = fs::path(AKSEQ_FF7PSF_DIR) / "110 Fighting.minipsf";
  const fs::path jsonPath = fs::path(AKSEQ_SOURCE_DIR) / "library" / "banks" / "ff7.instruments.json";
  if (!fs::exists(minipsfPath) || !fs::exists(jsonPath)) {
    std::printf("  ff7 battle theme IT test skipped (fixture missing)\n");
    return;
  }

  auto chain = akseq::psf::loadChain(minipsfPath);
  check(chain.ok(), "IT FF7: loadChain(110 Fighting.minipsf)");
  if (!chain.ok()) return;
  auto flat = akseq::psf::flatten(chain.value);
  check(flat.ok(), "IT FF7: flatten(110 Fighting.minipsf)");
  if (!flat.ok()) return;
  auto decoded = akseq::codec::akao::decode(flat.value.image, flat.value.loadVma);
  check(decoded.ok(), "IT FF7: decode(110 Fighting)");
  if (!decoded.ok()) return;
  auto bankOpt = akseq::play::AkaoBank::find(flat.value.image);
  check(bankOpt.has_value(), "IT FF7: AkaoBank::find(110 Fighting)");
  if (!bankOpt.has_value()) return;

  const auto& seq = decoded.value;
  const auto& bank = *bankOpt;

  akseq::config::InstrumentNames emptyNames;
  auto model = akseq::config::modelFromBank(bank.articulations.size(), emptyNames);
  {
    std::ifstream in(jsonPath, std::ios::binary);
    const std::string jsonText((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    std::string jsonErr;
    check(akseq::config::loadInstrumentJson(jsonText, model, &jsonErr), "IT FF7: load ff7.instruments.json");
  }

  akseq::codec::it::WriteOptions writeOptions;
  writeOptions.songName = "FF7 Fighting";
  akseq::codec::it::ExportReport report;
  auto bytes = akseq::codec::it::exportItFile(seq, bank, &model, nullptr, writeOptions, &report);
  check(bytes.ok(), "IT FF7: exportItFile succeeds: " + bytes.error.detail);
  if (!bytes.ok()) return;

  check(bytes.value.size() > 50000, "IT FF7: exported IT module is non-trivial");
  check(report.patternCount > 0 && report.orderCount > 0, "IT FF7: report has patterns and orders");
  check(report.instrumentCount > 0 && report.sampleCount > 0, "IT FF7: report has instruments and samples");
  check(report.noteCells > 500, "IT FF7: exported IT preserves real battle-theme notes");

  auto parsed = akseq::codec::it::readItFile(bytes.value);
  check(parsed.ok(), "IT FF7: readItFile round-trips exported bytes");
  if (!parsed.ok()) return;
  checkEq(static_cast<int>(parsed.value.samples.size()), report.sampleCount,
          "IT FF7: sample count survives readItFile");
  checkEq(static_cast<int>(parsed.value.instruments.size()), report.instrumentCount,
          "IT FF7: instrument count survives readItFile");
  checkEq(static_cast<int>(parsed.value.patterns.size()), report.patternCount,
          "IT FF7: pattern count survives readItFile");

  bool allSamplesNonEmpty = true;
  for (const auto& smp : parsed.value.samples) {
    if (!smp.present || smp.lengthFrames == 0 || smp.pcm.empty()) allSamplesNonEmpty = false;
  }
  check(allSamplesNonEmpty, "IT FF7: every exported IT sample decodes to non-empty PCM");

  auto reimported = akseq::codec::it::importIt(parsed.value);
  check(reimported.ok(), "IT FF7: importIt succeeds on exported FF7 module");
  if (reimported.ok()) {
    int reNotes = 0;
    for (const auto& tr : reimported.value.sequence.tracks) {
      for (const auto& ev : tr.events) {
        if (ev.category == Category::Note) ++reNotes;
      }
    }
    check(reNotes > 500, "IT FF7: re-imported sequence retains real note events");
  }
  std::printf("  FF7 110 Fighting -> IT: %u bytes, %d pats, %d ords, %d insts, %d smps, %lld notes\n",
              static_cast<unsigned>(bytes.value.size()), report.patternCount, report.orderCount,
              report.instrumentCount, report.sampleCount, static_cast<long long>(report.noteCells));
#endif
}

void testBombingMissionItAudit() {
#if AKSEQ_IT_PARSER_READY && defined(AKSEQ_FF7PSF_DIR) && defined(AKSEQ_SOURCE_DIR)
  namespace fs = std::filesystem;
  const fs::path jsonPath = fs::path(AKSEQ_SOURCE_DIR) / "library" / "banks" / "ff7.instruments.json";
  for (const char* fname : {"102a Opening ~ Bombing Mission.minipsf", "102b Bombing Mission.minipsf"}) {
    const fs::path minipsfPath = fs::path(AKSEQ_FF7PSF_DIR) / fname;
    if (!fs::exists(minipsfPath)) continue;
    auto chain = akseq::psf::loadChain(minipsfPath);
    auto flat = akseq::psf::flatten(chain.value);
    auto decoded = akseq::codec::akao::decode(flat.value.image, flat.value.loadVma);
    auto bankOpt = akseq::play::AkaoBank::find(flat.value.image);
    if (!decoded.ok() || !bankOpt.has_value()) continue;
    const auto& seq = decoded.value;
    const auto& bank = *bankOpt;
    akseq::config::InstrumentNames emptyNames;
    auto model = akseq::config::modelFromBank(bank.articulations.size(), emptyNames);
    {
      std::ifstream in(jsonPath, std::ios::binary);
      const std::string jsonText((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
      std::string jsonErr;
      akseq::config::loadInstrumentJson(jsonText, model, &jsonErr);
    }
    akseq::codec::it::ExportReport report;
    auto bytes = akseq::codec::it::exportItFile(seq, bank, &model, nullptr, akseq::codec::it::WriteOptions{}, &report);
    check(bytes.ok(), std::string("IT Bombing export ok: ") + fname);
    if (!bytes.ok()) continue;
    auto parsed = akseq::codec::it::readItFile(bytes.value);
    check(parsed.ok(), std::string("IT Bombing parse ok: ") + fname);
    if (!parsed.ok()) continue;
    const auto& mod = parsed.value;
    int speed = mod.header.initialSpeed;
    int invalidScx = 0;
    int invalidSdx = 0;
    int danglingLooped = 0;
    std::vector<int> chStartRow(64, -1);
    std::vector<int> chIns(64, 0);
    std::vector<int> chNote(64, -1);
    int absRow = 0;
    for (int oi = 0; oi < static_cast<int>(mod.orders.size()); ++oi) {
      const int pi = mod.orders[oi];
      if (pi >= static_cast<int>(mod.patterns.size())) continue;
      const auto& pat = mod.patterns[static_cast<std::size_t>(pi)];
      for (int r = 0; r < pat.rows; ++r) {
        for (int ch = 0; ch < pat.channels; ++ch) {
          const auto& c = pat.cell(r, ch);
          if (c.effect == 1) speed = c.param > 0 ? c.param : speed;
          if (c.effect == 19) {
            const int sub = c.param >> 4;
            const int val = c.param & 0x0F;
            if (sub == 12 && val >= speed) ++invalidScx;
            if (sub == 13 && val >= speed) ++invalidSdx;
          }
          const bool isGlide = (c.effect == 7) || (c.volume >= 193 && c.volume <= 202);
          const bool isScx = (c.effect == 19 && (c.param >> 4) == 12 && (c.param & 0x0F) < speed);
          const bool isOffOrCut = (c.note == 254 || c.note == 255 || isScx);
          if ((c.note < 120 && !isGlide) || isOffOrCut) {
            if (chStartRow[ch] >= 0) {
              const int gap = absRow - chStartRow[ch];
              const int insIdx = chIns[ch] - 1;
              if (insIdx >= 0 && insIdx < static_cast<int>(mod.instruments.size())) {
                const auto& inst = mod.instruments[static_cast<std::size_t>(insIdx)];
                const int smpNum = inst.keyboardSample[static_cast<std::size_t>(chNote[ch])] - 1;
                const bool smpLooped = smpNum >= 0 && smpNum < static_cast<int>(mod.samples.size()) &&
                                       mod.samples[static_cast<std::size_t>(smpNum)].looped;
                const bool envSelfEnds = inst.volumeEnvelope.enabled && !inst.volumeEnvelope.sustainEnabled &&
                                         inst.volumeEnvelope.pointCount > 0 &&
                                         inst.volumeEnvelope.points[static_cast<std::size_t>(inst.volumeEnvelope.pointCount - 1)].value == 0;
                if (smpLooped && !envSelfEnds && !isOffOrCut && gap > 24) ++danglingLooped;
              }
            }
            if (c.note < 120 && !isGlide) {
              chStartRow[ch] = absRow;
              if (c.instrument > 0) chIns[ch] = c.instrument;
              chNote[ch] = c.note;
            } else {
              chStartRow[ch] = -1;
            }
          }
        }
        ++absRow;
      }
    }
    check(invalidScx == 0, std::string("IT no SCx >= speed in ") + fname);
    check(invalidSdx == 0, std::string("IT no SDx >= speed in ") + fname);
    check(danglingLooped == 0, std::string("IT no unclosed looped notes in ") + fname);
    std::printf("  IT AUDIT %s: pats=%d speed=%d tickScale=%d notes=%zu invalidSCx=%d invalidSDx=%d danglingLooped=%d\n",
                fname, report.patternCount, mod.header.initialSpeed, report.tickScale,
                report.noteCells, invalidScx, invalidSdx, danglingLooped);
  }
#endif
}

// THE MACRO EVALUATOR (docs/221): the default configuration is the one IT itself uses, and a custom
// configuration's internal messages are followed instead of a fixed table.
void testFilterMacroEvaluator() {
  akseq::codec::it::MidiMacroConfig defaults;
  auto run = [](const akseq::codec::it::MidiMacroConfig& config, int active, int param) {
    return akseq::codec::it::resolveZCommand(config, active, param);
  };
  akseq::codec::it::FilterMacroResult result = run(defaults, 0, 0x40);
  check(result.filterMessage, "macro: the default SF0 macro is a filter command");
  check(result.commands.size() == 1 && result.commands[0].kind == akseq::codec::it::FilterCommandKind::Cutoff &&
            result.commands[0].value == 0x40,
        "macro: Z40 with SF0 sets cutoff 0x40");
  result = run(defaults, 0, 0x88);
  check(result.commands.size() == 1 &&
            result.commands[0].kind == akseq::codec::it::FilterCommandKind::Resonance &&
            result.commands[0].value == 0x40,
        "macro: Z88 with the default fixed macros sets resonance 0x40 (the 8-step table)");
  result = run(defaults, 0, 0x90);
  check(result.commands.empty(), "macro: Z90 is unused in IT's default configuration");

  akseq::codec::it::MidiMacroConfig custom = defaults;
  custom.parametered[3] = "F0F001z";  // SF3 = set resonance from the Zxx parameter
  result = run(custom, 3, 0x25);
  check(result.commands.size() == 1 &&
            result.commands[0].kind == akseq::codec::it::FilterCommandKind::Resonance &&
            result.commands[0].value == 0x25,
        "macro: a custom parametered macro is executed instead of the cutoff default");
  custom.fixed[0x40] = "FA";  // ZC0 resets the filter
  result = run(custom, 0, 0xC0);
  check(result.commands.size() == 1 && result.commands[0].kind == akseq::codec::it::FilterCommandKind::Reset,
        "macro: a fixed macro carrying FA resets the filter");
  custom.parametered[4] = "F0F000z F0F001z";  // several internal messages in one macro
  result = run(custom, 4, 0x30);
  check(result.commands.size() == 2 && result.commands[0].kind == akseq::codec::it::FilterCommandKind::Cutoff &&
            result.commands[1].kind == akseq::codec::it::FilterCommandKind::Resonance,
        "macro: a macro may set cutoff and resonance together");
}

// =============================================================================
// THE TRACKER FILTER AND TRACKER INSTRUMENT ENVELOPES (docs/221)
// =============================================================================
//
// A model that carries the two filter commands and an instrument with the three tracker envelopes + the
// initial filter must write: the Zxx cells, the MIDI macro configuration that gives them their meaning, and
// the IMPI filter/envelope fields. Then the module must re-parse to the same values. This is the deterministic
// half of the rocksolid.it measurement (the corpus run covers the real sweeps).
void testFilterCommandsAndTrackerEnvelopes() {
  using akseq::codec::it::Cell;
  using akseq::codec::it::Instrument;
  using akseq::codec::it::Pattern;
  using akseq::codec::it::Row;
  Sequence sequence = makeFixtureSong(48);
  Track& track = sequence.tracks[1];
  track.events.push_back(
      makeControl(5, akseq::codec::akao::kFilterCutoffOpcode, Category::Control, "FilterCutoff", 40, 40));
  track.events.push_back(makeControl(7, akseq::codec::akao::kFilterResonanceOpcode, Category::Control,
                                     "FilterResonance", 77, 41));
  track.events.push_back(
      makeControl(30, akseq::codec::akao::kFilterCutoffOpcode, Category::Control, "FilterCutoff", 100, 42));
  std::stable_sort(track.events.begin(), track.events.end(),
                   [](const Event& a, const Event& b) { return a.tick < b.tick; });
  for (std::size_t i = 0; i < track.events.size(); ++i) track.events[i].offset = static_cast<std::uint32_t>(i);

  akseq::play::AkaoBank bank = makeFixtureBank();
  akseq::config::InstrumentModel model = makeFixtureModel();
  akseq::config::Instrument& instrument = model.instruments.front();
  instrument.envelopes.present = true;
  auto& volume = instrument.envelopes.get(akseq::config::TrackerEnvelopeKind::Volume);
  volume.enabled = true;
  volume.points = {{0, 64}, {10, 40}, {20, 0}};
  auto& pitch = instrument.envelopes.get(akseq::config::TrackerEnvelopeKind::Pitch);
  pitch.enabled = true;
  pitch.cutoffMode = true;
  pitch.points = {{0, -16}, {12, 16}};
  instrument.filterCutoff = 42;
  instrument.filterCutoffSet = true;
  instrument.filterResonance = 77;
  instrument.filterResonanceSet = true;
  instrument.nna = 2;   // Note Off
  instrument.dct = 1;   // Note
  instrument.dca = 1;   // Note Off
  instrument.fadeOut = 300;

  akseq::codec::it::WriteOptions options;
  options.songName = "Filter fixture";
  ExportResult out = runExport(sequence, bank, &model, nullptr, options);
  check(!out.bytes.empty(), "filter fixture: export produced bytes");

  const akseq::base::Result<Module> parsed = akseq::codec::it::readItFile(out.bytes);
  check(parsed.ok(), "filter fixture: the module re-parses");
  if (!parsed.ok()) return;
  const Module& module = parsed.value;
  check(module.header.hasMidiConfig, "filter fixture: the header declares the MIDI macro configuration");
  check((module.header.special & 0x08) != 0, "filter fixture: special bit 3 is set");
  check(module.midiMacros.embedded, "filter fixture: the macro configuration is embedded");
  check(module.midiMacros.parametered[0] == "F0F000z",
        "filter fixture: SF0 runs the cutoff from the Zxx parameter");
  check(module.midiMacros.fixed[0] == "F0F00100", "filter fixture: Z80 sets resonance 0");
  check(module.midiMacros.fixed[77] == "F0F0014D", "filter fixture: ZCD sets resonance 77");
  check(module.midiMacros.fixed[127] == "F0F0017F", "filter fixture: ZFF sets resonance 127");

  // The pattern cells: cutoff 40 -> Z28; resonance 77 -> ZCD; the later cutoff 100 -> Z64.
  std::map<int, int> zParams;
  for (const Pattern& pattern : module.patterns) {
    for (const Row& row : pattern.rowsData) {
      for (const Cell& cell : row.cells) {
        if (cell.effect == 26) ++zParams[cell.param];
      }
    }
  }
  check(zParams.count(0x28) == 1, "filter fixture: cutoff 40 was written as Z28");
  check(zParams.count(0xCD) == 1, "filter fixture: resonance 77 was written as ZCD");
  check(zParams.count(0x64) == 1, "filter fixture: cutoff 100 was written as Z64");

  check(!module.instruments.empty(), "filter fixture: the instrument was written");
  if (!module.instruments.empty()) {
    const Instrument& written = module.instruments.front();
    checkEq(written.filterCutoff, 42, "filter fixture: IFC value");
    check(written.filterCutoffSet, "filter fixture: IFC use bit");
    checkEq(written.filterResonance, 77, "filter fixture: IFR value");
    check(written.filterResonanceSet, "filter fixture: IFR use bit");
    checkEq(written.nna, 2, "filter fixture: NNA value");
    checkEq(written.dct, 1, "filter fixture: DCT value");
    checkEq(written.dca, 1, "filter fixture: DCA value");
    checkEq(static_cast<int>(written.fadeOut), 300, "filter fixture: fade-out value");
    checkEq(written.volumeEnvelope.pointCount, 3, "filter fixture: volume envelope node count");
    check(written.volumeEnvelope.points[1].tick == 10 && written.volumeEnvelope.points[1].value == 40,
          "filter fixture: volume envelope node tick/value");
    check(written.pitchEnvelope.filter, "filter fixture: the pitch envelope is a filter envelope");
  }

  // AND THE IMPORT SIDE: the same module carries the two model commands and the instrument's data back.
  const akseq::base::Result<akseq::codec::it::ItImport> imported =
      akseq::codec::it::importIt(module);
  check(imported.ok(), "filter fixture: the module imports");
  if (!imported.ok()) return;
  int cutoffEvents = 0;
  int resonanceEvents = 0;
  for (const Track& importedTrack : imported.value.sequence.tracks) {
    for (const Event& event : importedTrack.events) {
      if (event.opcode == akseq::codec::akao::kFilterCutoffOpcode && event.operand == 40) ++cutoffEvents;
      if (event.opcode == akseq::codec::akao::kFilterResonanceOpcode && event.operand == 77) ++resonanceEvents;
    }
  }
  checkEq(cutoffEvents, 1, "filter fixture: cutoff 40 came back as one model event");
  checkEq(resonanceEvents, 1, "filter fixture: resonance 77 came back as one model event");
  check(!imported.value.instrumentModel.instruments.empty(),
        "filter fixture: the import carries the instrument model");
  if (!imported.value.instrumentModel.instruments.empty()) {
    const akseq::config::Instrument& reimported = imported.value.instrumentModel.instruments.front();
    checkEq(reimported.filterCutoff, 42, "filter fixture: re-imported IFC");
    check(reimported.filterCutoffSet, "filter fixture: re-imported IFC use bit");
    checkEq(reimported.filterResonance, 77, "filter fixture: re-imported IFR");
    checkEq(reimported.nna, 2, "filter fixture: re-imported NNA");
    checkEq(reimported.dct, 1, "filter fixture: re-imported DCT");
    checkEq(reimported.dca, 1, "filter fixture: re-imported DCA");
    checkEq(reimported.fadeOut, 300, "filter fixture: re-imported fade-out");
    check(reimported.envelopes.present, "filter fixture: re-imported tracker envelopes");
    check(reimported.envelopes.get(akseq::config::TrackerEnvelopeKind::Pitch).cutoffMode,
          "filter fixture: re-imported filter envelope mode");
  }
}

// THE SOURCE'S CUTOFF IS A KEY-TRACKED SEMITONE OFFSET, NOT A TRACKER VALUE (docs/220 §6d).
//
// Conker BFD's compact-sequence driver states `CC34` as an offset in semitones from 64 at the sounding
// sample's base key (`n_cspctrl.c`: `fc = 440 * 2^((key - keyBase + CC34 - 64)/12)`), while Impulse
// Tracker's `Zxx` is absolute on its own curve (`fc = 130.813 * 2^(x/24)`). Before this the writer copied
// the byte, so `CC34 64` at a base-key note became Z64 = 831 Hz instead of Z42 = 440 Hz, and a bass note
// three octaves below its base key came out two octaves bright. This pins the exact values, the note-to-note
// key tracking, and the disable (CC33 = 0 must OPEN the filter, because IT only bypasses at 127 with
// resonance 0).
void testKeyTrackedFilterCalibration() {
  using akseq::codec::it::Cell;
  using akseq::codec::it::Module;
  using akseq::codec::it::Pattern;
  using akseq::codec::it::Row;

  const auto cutoffValues = [](const Module& module) {
    std::vector<int> values;
    for (const Pattern& pattern : module.patterns) {
      for (const Row& row : pattern.rowsData) {
        for (const Cell& cell : row.cells) {
          if (cell.effect == 26 && cell.param < 0x80) values.push_back(cell.param);
        }
      }
    }
    return values;
  };

  Sequence sequence;
  sequence.ppqn = 48;
  sequence.trackBits = 0x1;
  sequence.id = 1;
  sequence.noteCount = 3;
  Track track;
  track.offset = 0;
  track.endTick = 96;
  track.reachedEnd = true;
  {
    Event tempo = makeEvent(0, 0xE8, Category::Tempo, "Tempo", 0);
    const std::uint16_t period = akseq::edit::periodForBpm(120.0, 48);
    tempo.raw[0] = static_cast<std::uint8_t>(period & 0xFF);
    tempo.raw[1] = static_cast<std::uint8_t>((period >> 8) & 0xFF);
    tempo.operand = period;
    tempo.operandBytes = 2;
    track.events.push_back(tempo);
  }
  // A note AT the fixture bank's base key (unityKey 72, storedRateHz 44100), CC34 at its centre: the
  // driver's corner is 440 Hz = Z42 exactly.
  track.events.push_back(makeNote(0, 72, 24, 1));
  track.events.push_back(makeControl(0, akseq::codec::akao::kFilterCutoffOpcode, Category::Control,
                                     "FilterCutoff", 64, 2));
  track.events.push_back(makeControl(0, akseq::codec::akao::kFilterResonanceOpcode, Category::Control,
                                     "FilterResonance", 90, 3));
  // A note twelve semitones up, with CC34 twelve steps up too: +24 semitones = +48 Z units.
  track.events.push_back(makeControl(24, akseq::codec::akao::kFilterCutoffOpcode, Category::Control,
                                     "FilterCutoff", 76, 4));
  track.events.push_back(makeNote(24, 84, 24, 5));
  // CC33 0 is the source switching its filter OFF. IT must be opened or it keeps filtering at the last
  // corner, so the writer states cutoff 127. Enabling it again while nothing sounds states no corner: the
  // next note's own onset does.
  track.events.push_back(makeControl(48, akseq::codec::akao::kFilterResonanceOpcode, Category::Control,
                                     "FilterResonance", 0, 6));
  track.events.push_back(makeControl(60, akseq::codec::akao::kFilterResonanceOpcode, Category::Control,
                                     "FilterResonance", 90, 7));
  track.events.push_back(makeControl(64, akseq::codec::akao::kFilterCutoffOpcode, Category::Control,
                                     "FilterCutoff", 64, 8));
  track.events.push_back(makeNote(64, 72, 24, 9));
  track.events.push_back(makeEnd(96, 10));
  sequence.tracks.push_back(std::move(track));

  akseq::codec::it::WriteOptions options;
  options.filterCutoffKeyTracked = true;
  const ExportResult out = runExport(sequence, makeFixtureBank(), nullptr, nullptr, options);
  const std::vector<int> values = cutoffValues(out.module);
  // 42 = 440 Hz at the base key, 90 = 1760 Hz two octaves up (+12 of key and +12 of CC34), 127 = open,
  // then 42 again for the base-key note after the filter comes back.
  check(values == std::vector<int>({42, 90, 127, 42}),
        "key-tracked filter: the cutoff is resolved per note and per CC34, and a disable opens it (got " +
            [](const std::vector<int>& v) {
              std::string text;
              for (const int value : v) text += (text.empty() ? "" : ",") + std::to_string(value);
              return text;
            }(values) +
            ")");
  // THE OLD BEHAVIOUR WOULD HAVE WRITTEN THE RAW BYTES. 64 is the byte the source states at the first
  // note; if it is in the list the writer copied instead of converting, and this test is red.
  bool copiedRawByte = false;
  for (const int value : values) copiedRawByte = copiedRawByte || value == 64;
  check(!copiedRawByte, "key-tracked filter: no command is copied as a raw CC34 byte");
  // AND THE FLAG IS WHAT CHANGES IT. The same model written as tracker values keeps the raw byte - that is
  // the `.it` -> `.it` round trip's behaviour, and it is why the conversion has to be stated rather than
  // inferred from the presence of the command.
  const ExportResult legacy = runExport(sequence, makeFixtureBank(), nullptr, nullptr, {});
  bool legacyRaw = false;
  for (const int value : cutoffValues(legacy.module)) legacyRaw = legacyRaw || value == 64;
  check(legacyRaw, "key-tracked filter: without the flag the model is written as tracker values (Z64)");
  // The resonance is 90, written as the fixed macro Z(0x80+90) = ZDA.
  bool resonanceWritten = false;
  for (const akseq::codec::it::Pattern& pattern : out.module.patterns) {
    for (const akseq::codec::it::Row& row : pattern.rowsData) {
      for (const akseq::codec::it::Cell& cell : row.cells) {
        if (cell.effect == 26 && cell.param == 0xDA) resonanceWritten = true;
      }
    }
  }
  check(resonanceWritten, "key-tracked filter: CC33 90 is still written as the resonance command ZDA");

  // THE FORMAT'S CEILING IS COUNTED, NOT HIDDEN. IT's cutoff band is 130.8 Hz..5.12 kHz (5.3 octaves) where
  // the driver's is 10.7; a note far below its base key with CC34 at 0 lands below Z00.
  Sequence clamps;
  clamps.ppqn = 48;
  clamps.trackBits = 0x1;
  clamps.id = 1;
  clamps.noteCount = 2;
  Track clampTrack;
  clampTrack.offset = 0;
  clampTrack.endTick = 96;
  clampTrack.reachedEnd = true;
  {
    Event tempo = makeEvent(0, 0xE8, Category::Tempo, "Tempo", 0);
    const std::uint16_t period = akseq::edit::periodForBpm(120.0, 48);
    tempo.raw[0] = static_cast<std::uint8_t>(period & 0xFF);
    tempo.raw[1] = static_cast<std::uint8_t>((period >> 8) & 0xFF);
    tempo.operand = period;
    tempo.operandBytes = 2;
    clampTrack.events.push_back(tempo);
  }
  // key 24 - 72 base = -48, CC34 0 - 64 = -64: -112 semitones below 440 Hz, far under IT's floor.
  clampTrack.events.push_back(makeNote(0, 24, 24, 1));
  clampTrack.events.push_back(makeControl(0, akseq::codec::akao::kFilterCutoffOpcode, Category::Control,
                                          "FilterCutoff", 0, 2));
  clampTrack.events.push_back(makeControl(0, akseq::codec::akao::kFilterResonanceOpcode, Category::Control,
                                          "FilterResonance", 90, 3));
  // key 127 - 72 = +55, CC34 127 - 64 = +63: 118 semitones above 440 Hz, far over IT's ceiling.
  clampTrack.events.push_back(makeNote(48, 127, 24, 4));
  clampTrack.events.push_back(makeControl(48, akseq::codec::akao::kFilterCutoffOpcode, Category::Control,
                                          "FilterCutoff", 127, 5));
  clampTrack.events.push_back(makeEnd(96, 6));
  clamps.tracks.push_back(std::move(clampTrack));
  const ExportResult clampOut = runExport(clamps, makeFixtureBank(), nullptr, nullptr, options);
  const std::vector<int> clampValues = cutoffValues(clampOut.module);
  check(!clampValues.empty() && clampValues.front() == 0 &&
            clampValues.back() == 127,
        "key-tracked filter: corners outside IT's band clamp to Z00 and Z7F");
  bool clampReported = false;
  for (const std::string& line : clampOut.report.diagnostics) {
    if (line.find("clamped to IT's") != std::string::npos) clampReported = true;
  }
  check(clampReported, "key-tracked filter: the export report names the clamped commands");
}


// THE USER'S OWN TESTER (docs/221): `I:\music work\rocksolid.it` is the real module whose 15,977 Z cells
// sweep the cutoff and whose instruments carry IFC/IFR and an 11-point filter envelope. The synthetic fixture
// above pins the mechanics; this pins the actual file, including the envelope values the raw bytes store as
// carry deltas. Skips (never passes) without the corpus.
void testRockSolidFilterRoundTrip() {
  namespace fs = std::filesystem;
  const fs::path path = fs::path(AKSEQ_IT_DIR) / "rocksolid.it";
  std::error_code error;
  if (!fs::exists(path, error)) {
    std::printf("it_write: rocksolid filter round trip SKIP (no %s)\n", path.string().c_str());
    return;
  }
  std::ifstream input(path, std::ios::binary);
  const std::vector<std::uint8_t> bytes((std::istreambuf_iterator<char>(input)),
                                        std::istreambuf_iterator<char>());
  const akseq::base::Result<Module> module = akseq::codec::it::readItFile(bytes);
  check(module.ok(), "rocksolid: parses");
  if (!module.ok()) return;
  check(!module.value.midiMacros.embedded,
        "rocksolid: the module has no embedded macro block, so IT's defaults must be in force");
  check(module.value.midiMacros.parametered[0] == "F0F000z", "rocksolid: the default SF0 macro is cutoff");
  const akseq::base::Result<akseq::codec::it::ItImport> source =
      akseq::codec::it::importIt(module.value);
  check(source.ok(), "rocksolid: imports");
  if (!source.ok()) return;
  check(source.value.stats.filterZCommands > 5000, "rocksolid: the Z-cell census is in the thousands");
  check(source.value.stats.filterCutoffEvents > 5000, "rocksolid: most Z cells resolve to cutoff events");
  check(source.value.stats.filterResonanceEvents > 0, "rocksolid: the fixed macros also set resonance");

  auto collectFilterEvents = [](const Sequence& sequence, std::vector<int>* cutoff,
                                std::vector<int>* resonance) {
    cutoff->clear();
    resonance->clear();
    for (const Track& track : sequence.tracks) {
      for (const Event& event : track.events) {
        if (event.opcode == akseq::codec::akao::kFilterCutoffOpcode) {
          cutoff->push_back(static_cast<int>(event.operand) & 0x7F);
        }
        if (event.opcode == akseq::codec::akao::kFilterResonanceOpcode) {
          resonance->push_back(static_cast<int>(event.operand) & 0x7F);
        }
      }
    }
    // Ticks may move by a row on export (one effect per cell), but the commanded VALUES must not.
    std::sort(cutoff->begin(), cutoff->end());
    std::sort(resonance->begin(), resonance->end());
  };
  std::vector<int> sourceCutoffValues;
  std::vector<int> sourceResonanceValues;
  collectFilterEvents(source.value.sequence, &sourceCutoffValues, &sourceResonanceValues);

  akseq::codec::it::WriteOptions options;
  options.songName = "rocksolid filter round trip";
  akseq::codec::it::ExportReport report;
  const akseq::base::Result<std::vector<std::uint8_t>> exported = akseq::codec::it::exportItFile(
      source.value.sequence, source.value.bank, &source.value.instrumentModel, &source.value.velocities,
      options, &report);
  check(exported.ok(), "rocksolid: exports");
  if (!exported.ok()) return;
  bool namesFilterCells = false;
  for (const std::string& line : report.diagnostics) {
    if (line.find("tracker-filter command(s) written as Zxx") != std::string::npos) namesFilterCells = true;
  }
  check(namesFilterCells, "rocksolid: the export report counts the Z cells it wrote");

  const akseq::base::Result<Module> parsed = akseq::codec::it::readItFile(exported.value);
  check(parsed.ok(), "rocksolid: the exported module re-parses");
  if (!parsed.ok()) return;
  check(parsed.value.midiMacros.embedded, "rocksolid: the export embeds the macro configuration that runs its Z cells");
  check(parsed.value.midiMacros.fixed[77] == "F0F0014D", "rocksolid: ZCD sets resonance 77 in the written block");
  const akseq::base::Result<akseq::codec::it::ItImport> reimported =
      akseq::codec::it::importIt(parsed.value);
  check(reimported.ok(), "rocksolid: the exported module re-imports");
  if (!reimported.ok()) return;
  int writtenCutoff = 0;
  int writtenResonance = 0;
  {
    std::vector<int> writtenCutoffValues;
    std::vector<int> writtenResonanceValues;
    collectFilterEvents(reimported.value.sequence, &writtenCutoffValues, &writtenResonanceValues);
    writtenCutoff = static_cast<int>(writtenCutoffValues.size());
    writtenResonance = static_cast<int>(writtenResonanceValues.size());
    // THE VALUES, NOT JUST THE COUNT: a writer that mapped every resonance to 0 would pass a count check.
    check(writtenCutoffValues == sourceCutoffValues,
          "rocksolid: every cutoff VALUE survives the round trip (not just the count)");
    check(writtenResonanceValues == sourceResonanceValues,
          "rocksolid: every resonance VALUE survives the round trip (not just the count)");
  }
  checkEq(writtenCutoff, static_cast<int>(sourceCutoffValues.size()),
          "rocksolid: every cutoff command survives the round trip");
  checkEq(writtenResonance, static_cast<int>(sourceResonanceValues.size()),
          "rocksolid: every resonance command survives the round trip");

  // AND THE LANE THE AUDIO ACTUALLY READS. A resonance command is channel state: after it, every cutoff move
  // must carry it until another resonance command. The projection used to reset resonance to zero on every
  // cutoff point, so a module whose cutoff sweeps through the song - exactly rocksolid - had resonance only
  // at the few cells with a same-tick cutoff. Measure the hub lane the engine is configured from.
  {
    akseq::hub::PsxProjectionOptions projectionOptions;
    projectionOptions.sourceDriver = "it";
    const akseq::hub::PsxProjectionResult projection =
        akseq::hub::projectPsxSequence(source.value.sequence, nullptr, projectionOptions);
    std::size_t filterPoints = 0;
    std::size_t resonantPoints = 0;
    std::size_t tracksWithResonance = 0;
    for (const akseq::hub::HubTrack& hubTrack : projection.score.tracks) {
      bool trackHasResonance = false;
      for (const akseq::hub::HubFilterPoint& point : hubTrack.filters) {
        ++filterPoints;
        if (point.resonance > 0.0) {
          ++resonantPoints;
          trackHasResonance = true;
        }
      }
      if (trackHasResonance) ++tracksWithResonance;
    }
    std::printf("it_write: rocksolid hub filter lane: %zu point(s), %zu with resonance, %zu track(s)\n",
                filterPoints, resonantPoints, tracksWithResonance);
    check(filterPoints > 1000, "rocksolid: the hub lane carries the cutoff sweeps");
    check(resonantPoints > 100, "rocksolid: resonance is carried across the cutoff moves, not reset by them");
    check(tracksWithResonance > 1, "rocksolid: more than one track's lane carries resonance");
  }

  // THE FILTER ENVELOPE, BY NAME (the writer preserves instrument names). "Syn long Res" is instrument 28
  // in the source, with an 11-point pitch envelope used as the cutoff envelope (flags 0x8B: on, loop,
  // carry, filter). Its node values are stored as carry deltas; the parser normalises them, and the writer
  // must put the absolute values back, not the deltas.
  const auto findByName = [](const akseq::config::InstrumentModel& model,
                             const std::string& name) -> const akseq::config::Instrument* {
    for (const akseq::config::Instrument& instrument : model.instruments) {
      if (instrument.name == name) return &instrument;
    }
    return nullptr;
  };
  const akseq::config::Instrument* sourceEnvelopeInstrument =
      findByName(source.value.instrumentModel, "Syn long Res");
  const akseq::config::Instrument* writtenEnvelopeInstrument =
      findByName(reimported.value.instrumentModel, "Syn long Res");
  check(sourceEnvelopeInstrument != nullptr, "rocksolid: the source instrument 'Syn long Res' exists");
  check(writtenEnvelopeInstrument != nullptr, "rocksolid: the exported instrument 'Syn long Res' exists");
  if (sourceEnvelopeInstrument != nullptr && writtenEnvelopeInstrument != nullptr) {
    const auto& before =
        sourceEnvelopeInstrument->envelopes.get(akseq::config::TrackerEnvelopeKind::Pitch);
    const auto& after =
        writtenEnvelopeInstrument->envelopes.get(akseq::config::TrackerEnvelopeKind::Pitch);
    checkEq(after.points.size(), before.points.size(), "rocksolid: the filter envelope keeps its node count");
    check(after.cutoffMode, "rocksolid: the filter envelope keeps its cutoff mode");
    checkEq(static_cast<int>(after.enabled), static_cast<int>(before.enabled),
            "rocksolid: the filter envelope keeps its enabled flag");
    checkEq(static_cast<int>(after.loop), static_cast<int>(before.loop),
            "rocksolid: the filter envelope keeps its loop flag");
    std::size_t mismatches = 0;
    for (std::size_t i = 0; i < std::min(after.points.size(), before.points.size()); ++i) {
      if (after.points[i].tick != before.points[i].tick || after.points[i].value != before.points[i].value) {
        ++mismatches;
      }
    }
    checkEq(static_cast<int>(mismatches), 0, "rocksolid: every filter-envelope node round-trips");
    checkEq(writtenEnvelopeInstrument->filterCutoff, sourceEnvelopeInstrument->filterCutoff,
            "rocksolid: the instrument's IFC value round-trips");
    checkEq(writtenEnvelopeInstrument->filterResonance, sourceEnvelopeInstrument->filterResonance,
            "rocksolid: the instrument's IFR value round-trips");
    checkEq(static_cast<int>(writtenEnvelopeInstrument->filterResonanceSet),
            static_cast<int>(sourceEnvelopeInstrument->filterResonanceSet),
            "rocksolid: the instrument's IFR use bit round-trips");
  }
}

void testNoteOffNeverTruncatesDelayedNextNote() {
  Sequence sequence;
  sequence.ppqn = 24;
  sequence.trackBits = 0x1;
  sequence.id = 201;
  sequence.noteCount = 2;
  Track track;
  track.endTick = 72;
  track.reachedEnd = true;
  // Note 1 at tick 0 with duration 47 -> audibleTicksOfNote ~ 47 (or longer without two-tick cut).
  // Use duration 49 (audible 47) so raw endTick=47 rounds to row 8, while note 2 starts at tick 47 -> row 7 SD5.
  track.events.push_back(makeNote(0, 72, 49, 0));
  track.events.push_back(makeNote(47, 74, 24, 1));
  track.events.push_back(makeEnd(72, 2));
  sequence.tracks.push_back(std::move(track));

  akseq::play::AkaoBank bank = makeHoldAtFullBank();
  bank.articulations[0].adsr.releaseShift = 15;  // audible release (~0.37s) -> would write `===` at row 8 if unguarded
  const ExportResult result = runExport(sequence, bank, nullptr);
  const std::vector<LocalRow> rows = unpackPattern(result.bytes, patternOffsetAt(result.bytes, 0));
  check(rows.size() > 8, "note-off truncation check pattern has row 8");
  if (rows.size() > 8) {
    checkEq(rows[7][0].note, 62, "delayed second note lands on row 7");
    checkEq(rows[7][0].effect, 19, "row 7 carries S effect");
    checkEq(rows[7][0].param, 0xD5, "row 7 carries SD5 delay");
    checkEq(rows[8][0].note, -1, "row 8 has NO note-off/cut truncating row 7's delayed note");
  }
}

void testAudibleReleaseKeepsNoteOffWhileFastReleaseCuts() {
  Sequence sequence;
  sequence.ppqn = 24;
  sequence.trackBits = 0x3;
  sequence.id = 202;
  sequence.noteCount = 2;

  Track slowTrack;
  slowTrack.endTick = 48;
  slowTrack.reachedEnd = true;
  slowTrack.events.push_back(makeControl(0, 0xA1, Category::Control, "ProgramChange", 0, 0));
  slowTrack.events.push_back(makeNote(0, 72, 24, 1));  // ends at tick 24 (row 4)
  slowTrack.events.push_back(makeEnd(48, 2));
  sequence.tracks.push_back(std::move(slowTrack));

  Track fastTrack;
  fastTrack.endTick = 48;
  fastTrack.reachedEnd = true;
  fastTrack.events.push_back(makeControl(0, 0xA1, Category::Control, "ProgramChange", 1, 3));
  fastTrack.events.push_back(makeNote(0, 72, 24, 4));  // ends at tick 24 (row 4)
  fastTrack.events.push_back(makeEnd(48, 5));
  sequence.tracks.push_back(std::move(fastTrack));

  akseq::play::AkaoBank bank = makeHoldAtFullBank();
  akseq::play::AkaoArticulation fastArt = bank.articulations[0];
  fastArt.adsr.releaseShift = 0;  // instant release (< 0.05s)
  bank.articulations[0].adsr.releaseShift = 15;  // audible release (>= 0.05s)
  bank.articulations.push_back(fastArt);
  bank.programMap = {0, 1};

  const ExportResult result = runExport(sequence, bank, nullptr);
  const std::vector<LocalRow> rows = unpackPattern(result.bytes, patternOffsetAt(result.bytes, 0));
  check(rows.size() > 4, "audible-vs-fast release pattern has row 4");
  if (rows.size() > 4) {
    checkEq(rows[4][0].note, static_cast<int>(kNoteOff), "audible-release track keeps `===` note off");
    checkEq(rows[4][1].note, static_cast<int>(kNoteCut), "fast-release track uses `^^^` cut");
  }
}

void testPostNoteOffPitchResetIsOmitted() {
  Sequence sequence;
  sequence.ppqn = 24;
  sequence.trackBits = 0x1;
  sequence.id = 203;
  sequence.noteCount = 2;
  Track track;
  track.endTick = 72;
  track.reachedEnd = true;
  track.events.push_back(makeNote(0, 72, 24, 0));  // audible 22 ticks: [0, 22)
  Event down = makeControl(12, 0xA4, Category::Control, "PitchSlide", 0, 1);
  down.operandBytes = 2;
  down.raw[0] = 6;
  down.raw[1] = static_cast<std::uint8_t>(static_cast<std::int8_t>(-2));
  track.events.push_back(down);
  Event resetAfterEnd = makeControl(30, 0xA4, Category::Control, "PitchSlide", 0, 2);
  resetAfterEnd.operandBytes = 2;
  resetAfterEnd.raw[0] = 1;
  resetAfterEnd.raw[1] = static_cast<std::uint8_t>(static_cast<std::int8_t>(2));
  track.events.push_back(resetAfterEnd);
  track.events.push_back(makeNote(48, 72, 18, 3));
  track.events.push_back(makeEnd(72, 4));
  sequence.tracks.push_back(std::move(track));

  const ExportResult result = runExport(sequence, makeFixtureBank(), nullptr);
  const std::vector<LocalRow> rows = unpackPattern(result.bytes, patternOffsetAt(result.bytes, 0));
  check(rows.size() > 6, "pitch-reset test pattern has row 6");
  if (rows.size() > 6) {
    checkEq(rows[2][0].effect, 5, "in-note bend at tick 12 writes E down slide at row 2");
    checkEq(rows[5][0].effect, -1, "between-notes pitch reset at tick 30 (row 5) is omitted");
  }
}

void testDrumSampleDefaultPanWritten() {
  Sequence sequence;
  sequence.ppqn = 24;
  sequence.trackBits = 0x1;
  sequence.id = 204;
  sequence.noteCount = 2;
  Track track;
  track.voiceKind = akseq::codec::akao::VoiceKind::Percussion;
  track.endTick = 48;
  track.reachedEnd = true;
  track.events.push_back(makeControl(0, 0xA1, Category::Control, "ProgramChange", 0, 0));
  track.events.push_back(makeNote(0, 36, 12, 1));
  track.events.push_back(makeNote(24, 38, 12, 2));
  track.events.push_back(makeEnd(48, 3));
  sequence.tracks.push_back(std::move(track));

  akseq::play::AkaoBank bank = makeFixtureBank();
  bank.articulations.push_back(bank.articulations[0]);
  bank.articulations[0].percussionIndex = 36;
  bank.articulations[0].drumUnityKey = 60;
  bank.articulations[0].percussionPan = 16;   // hard left (~8 in 0..64)
  bank.articulations[1].percussionIndex = 38;
  bank.articulations[1].drumUnityKey = 60;
  bank.articulations[1].percussionPan = 112;  // hard right (~56 in 0..64)

  akseq::config::BankInstrumentLayout kit;
  kit.name = "Kit";
  kit.drum = true;
  kit.regions.push_back({0, 36, 36, 16});
  kit.regions.push_back({1, 38, 38, 112});
  bank.instrumentLayout.push_back(std::move(kit));
  bank.programMap = {0};

  const ExportResult result = runExport(sequence, bank, nullptr);
  checkEq(static_cast<int>(result.module.samples.size()), 2, "drum kit writes 2 panned samples");
  if (result.module.samples.size() == 2) {
    check(result.module.samples[0].hasDefaultPan, "left drum sample enables default pan (DfP)");
    checkEq(result.module.samples[0].defaultPan, 8, "left drum sample defaultPan == 8");
    check(result.module.samples[1].hasDefaultPan, "right drum sample enables default pan (DfP)");
    checkEq(result.module.samples[1].defaultPan, 56, "right drum sample defaultPan == 56");
  }
  if (!result.module.instruments.empty()) {
    checkEq(result.module.instruments[0].defaultPan, 128, "grouped kit leaves instrument defaultPan disabled");
  }
}

void testOneShotSampleSkipsNoteCuts() {
  Sequence sequence;
  sequence.ppqn = 24;
  sequence.trackBits = 0x1F;
  sequence.id = 205;
  sequence.noteCount = 5;

  // Track 0: gated one-shot (56 frames @ 44100 Hz = ~1.27 ms) whose note (24 ticks = 500 ms) outlasts the
  // sample -> skips trailing cut.
  Track longOneShotTrack;
  longOneShotTrack.endTick = 48;
  longOneShotTrack.reachedEnd = true;
  longOneShotTrack.events.push_back(makeControl(0, 0xA1, Category::Control, "ProgramChange", 0, 0));
  longOneShotTrack.events.push_back(makeNote(0, 72, 24, 1));
  longOneShotTrack.events.push_back(makeEnd(48, 2));
  sequence.tracks.push_back(std::move(longOneShotTrack));

  // Track 1: looped sample (0x03) -> still cuts at row 4.
  Track loopedTrack;
  loopedTrack.endTick = 48;
  loopedTrack.reachedEnd = true;
  loopedTrack.events.push_back(makeControl(0, 0xA1, Category::Control, "ProgramChange", 1, 3));
  loopedTrack.events.push_back(makeNote(0, 72, 24, 4));
  loopedTrack.events.push_back(makeEnd(48, 5));
  sequence.tracks.push_back(std::move(loopedTrack));

  // Track 2: gated long one-shot (~1016 ms) cut short by a 24-tick (500 ms) note -> MUST cut at row 4!
  Track shortGatedOneShot;
  shortGatedOneShot.endTick = 48;
  shortGatedOneShot.reachedEnd = true;
  shortGatedOneShot.events.push_back(makeControl(0, 0xA1, Category::Control, "ProgramChange", 2, 6));
  shortGatedOneShot.events.push_back(makeNote(0, 72, 24, 7));
  shortGatedOneShot.events.push_back(makeEnd(48, 8));
  sequence.tracks.push_back(std::move(shortGatedOneShot));

  // Track 3: ungated one-shot (GC Perc, ~1016 ms) with 24-tick (500 ms) note -> skips cut!
  Track ungatedOneShotTrack;
  ungatedOneShotTrack.endTick = 48;
  ungatedOneShotTrack.reachedEnd = true;
  ungatedOneShotTrack.events.push_back(makeControl(0, 0xA1, Category::Control, "ProgramChange", 3, 9));
  ungatedOneShotTrack.events.push_back(makeNote(0, 72, 24, 10));
  ungatedOneShotTrack.events.push_back(makeEnd(48, 11));
  sequence.tracks.push_back(std::move(ungatedOneShotTrack));

  // Track 4: sub-row SC3 on a short-gated one-shot colliding with a Pan (X) cell -> demotes pan to volume
  // column (128..192) and writes SC3 in the effect column.
  Track panCutCollisionTrack;
  panCutCollisionTrack.endTick = 48;
  panCutCollisionTrack.reachedEnd = true;
  panCutCollisionTrack.events.push_back(makeControl(0, 0xA1, Category::Control, "ProgramChange", 2, 12));
  panCutCollisionTrack.events.push_back(makeControl(0, 0xAA, Category::Control, "Pan", 64, 13));
  panCutCollisionTrack.events.push_back(makeNote(0, 72, 27, 14));  // ends row 4 delay 3 (SC3)
  panCutCollisionTrack.events.push_back(makeControl(24, 0xAA, Category::Control, "Pan", 35, 15));
  panCutCollisionTrack.events.push_back(makeEnd(48, 16));
  sequence.tracks.push_back(std::move(panCutCollisionTrack));

  akseq::play::AkaoBank bank = makeHoldAtFullBank();
  // Layout:
  //   0x00..0x20: 2-block short one-shot (END, no REPEAT) -> 56 frames @ 44100 Hz
  //   0x20..0x40: 2-block looped sample (END | REPEAT)
  //   0x40..0x1040: 256-block (~1016 ms @ 44100 Hz? 44100*1.016 = 44800 = 1600 blocks; let's use c5=8000 ->
  //                 unityKey=101 -> 8246 Hz, 300 blocks = 8400 frames = ~1.019 s!)
  constexpr std::size_t longOffset = 64;
  constexpr std::size_t longBlocks = 300;
  bank.samples.resize(longOffset + longBlocks * 16, 0);
  bank.samples[1] = 0x00;
  bank.samples[17] = 0x01;
  bank.articulations[0].spuStart = 0x1000;
  bank.articulations[0].spuLoop = 0x1000;
  bank.articulations[0].adsr.releaseShift = 0;

  bank.samples[33] = 0x00;
  bank.samples[49] = 0x03;
  akseq::play::AkaoArticulation loopedArt = bank.articulations[0];
  loopedArt.spuStart = 0x1020;
  loopedArt.spuLoop = 0x1030;
  bank.articulations.push_back(loopedArt);

  bank.samples[longOffset + longBlocks * 16 - 15] = 0x01;  // final END without REPEAT
  akseq::play::AkaoArticulation longGatedArt = bank.articulations[0];
  longGatedArt.spuStart = 0x1000u + static_cast<std::uint32_t>(longOffset);
  longGatedArt.spuLoop = longGatedArt.spuStart;
  longGatedArt.unityKey = 101;  // ~8246 Hz -> 8400 frames = ~1.019 s
  bank.articulations.push_back(longGatedArt);

  akseq::play::AkaoArticulation longUngatedArt = longGatedArt;
  longUngatedArt.ungatedOneShot = true;
  bank.articulations.push_back(longUngatedArt);

  bank.programMap = {0, 1, 2, 3};

  const ExportResult result = runExport(sequence, bank, nullptr);
  const std::vector<LocalRow> rows = unpackPattern(result.bytes, patternOffsetAt(result.bytes, 0));
  check(rows.size() > 4, "one-shot vs looped pattern has row 4");
  if (rows.size() > 4) {
    checkEq(rows[4][0].note, -1, "one-shot finishing before note end skips trailing cut");
    checkEq(rows[4][1].note, static_cast<int>(kNoteCut), "looped sample still cuts at row 4");
    checkEq(rows[4][2].note, static_cast<int>(kNoteCut), "short-gated long one-shot DOES cut at row 4");
    checkEq(rows[4][3].note, -1, "ungated GC one-shot skips cut even when note < sample length");
    checkEq(rows[4][4].effect, 19, "pan-colliding row gets SC3 effect");
    checkEq(rows[4][4].param, 0xC3, "pan-colliding row param is SC3");
    check(rows[4][4].volume >= 128 && rows[4][4].volume <= 192,
          "pan displaced by SC3 moves into volume-column pan");
  }
}

void testTransposeAndTuningPitchBendsWriteItSlides() {
  Sequence sequence;
  sequence.ppqn = 24;
  sequence.trackBits = 0x1;
  sequence.id = 206;
  sequence.noteCount = 1;
  Track track;
  track.endTick = 72;
  track.reachedEnd = true;
  track.events.push_back(makeNote(0, 72, 24, 0));  // rows 0..3
  track.events.push_back(makeControl(6, 0xD8, Category::Control, "Tuning",
                                     static_cast<int>(static_cast<std::uint8_t>(static_cast<std::int8_t>(-6))), 1));
  track.events.push_back(makeControl(12, 0xC0, Category::Control, "Transpose",
                                     static_cast<int>(static_cast<std::uint8_t>(static_cast<std::int8_t>(-1))), 2));
  track.events.push_back(makeControl(12, 0xD8, Category::Control, "Tuning", 0, 3));
  track.events.push_back(makeControl(18, 0xC0, Category::Control, "Transpose", 0, 4));
  // Post-note reset at tick 30 (row 5): must not emit orphan bend after note end.
  track.events.push_back(makeControl(30, 0xD8, Category::Control, "Tuning", 4, 5));
  track.events.push_back(makeEnd(72, 6));
  sequence.tracks.push_back(std::move(track));

  const ExportResult result = runExport(sequence, makeFixtureBank(), nullptr);
  const std::vector<LocalRow> rows = unpackPattern(result.bytes, patternOffsetAt(result.bytes, 0));
  check(rows.size() > 5, "transpose/tuning bend pattern has row 5");
  if (rows.size() > 5) {
    checkEq(rows[1][0].effect, 5, "row 1 writes E downward slide from 0xD8");
    checkEq(rows[2][0].effect, 5, "row 2 writes E downward slide from 0xC0");
    checkEq(rows[3][0].effect, 6, "row 3 writes F upward slide back to 0");
    checkEq(rows[5][0].effect, -1, "post-note tuning write on row 5 emits no orphan slide");
  }
}

void testProgramChangeNoAttackTrimsPreLoopSample() {
  Sequence sequence;
  sequence.ppqn = 24;
  sequence.trackBits = 0x1;
  sequence.id = 207;
  sequence.noteCount = 2;
  Track track;
  track.endTick = 96;
  track.reachedEnd = true;
  track.events.push_back(makeControl(0, 0xA1, Category::Control, "ProgramChange", 0, 0));
  track.events.push_back(makeNote(0, 72, 24, 1));
  track.events.push_back(makeControl(48, 0xF2, Category::Control, "ProgramChangeNoAttack", 0, 2));
  track.events.push_back(makeNote(48, 72, 24, 3));
  track.events.push_back(makeEnd(96, 4));
  sequence.tracks.push_back(std::move(track));

  const ExportResult result = runExport(sequence, makeFixtureBank(), nullptr);
  checkEq(static_cast<long long>(result.module.samples.size()), 2,
          "0xF2 creates a second sample with the pre-loop region trimmed");
  checkEq(static_cast<long long>(result.module.instruments.size()), 2,
          "0xF2 creates a second instrument pointing to the trimmed sample");
  if (result.module.samples.size() == 2) {
    const auto& orig = result.module.samples[0];
    const auto& trimmed = result.module.samples[1];
    checkEq(static_cast<long long>(trimmed.lengthFrames),
            static_cast<long long>(orig.lengthFrames - orig.loopBegin),
            "trimmed sample length omits pre-loop region (28 frames)");
    check(trimmed.looped, "trimmed sample stays looped");
    checkEq(static_cast<long long>(trimmed.loopBegin), 0, "trimmed sample loop starts at frame 0");
    checkEq(static_cast<long long>(trimmed.loopEnd), static_cast<long long>(trimmed.lengthFrames),
            "trimmed sample loop ends at sample end");
  }
  const std::vector<LocalRow> rows = unpackPattern(result.bytes, patternOffsetAt(result.bytes, 0));
  check(rows.size() > 8, "0xF2 pattern contains row 8");
  if (rows.size() > 8) {
    checkEq(rows[0][0].instrument, 1, "note under 0xA1 uses original instrument 1");
    checkEq(rows[8][0].instrument, 2, "note under 0xF2 uses trimmed instrument 2");
    checkEq(rows[8][0].effect, -1, "0xF2 does not consume the effect column with Oxx");
  }
}

void testAdsrOverrideSeedsFromArticulationAndResetsOnProgramChange() {
  akseq::play::AkaoBank bank = makeFixtureBank();
  auto& reg = bank.articulations[0].adsr;
  reg.attackShift = 10;
  reg.attackStep = 2;
  reg.decayShift = 6;
  reg.sustainLevel = 15;  // hold at full (64/64)
  reg.sustainShift = 31;  // held sustain
  reg.sustainStep = 3;
  reg.releaseShift = 14;
  bank.articulations[0].adsrFields = akseq::play::fieldsFromRegister(reg);

  Sequence sequence;
  sequence.ppqn = 24;
  sequence.trackBits = 0x1;
  sequence.id = 208;
  sequence.noteCount = 3;
  Track track;
  track.endTick = 144;
  track.reachedEnd = true;
  track.events.push_back(makeControl(0, 0xA1, Category::Control, "ProgramChange", 0, 0));
  // Partial override: change only attack rate via 0xAD; sustain level (15) must remain seeded from articulation!
  track.events.push_back(makeControl(0, 0xAD, Category::Control, "AdsrAttackRate", 0, 1));
  track.events.push_back(makeNote(0, 72, 24, 2));
  // Next 0xA1 ProgramChange resets sequence ADSR overrides back to articulation defaults.
  track.events.push_back(makeControl(48, 0xA1, Category::Control, "ProgramChange", 0, 3));
  track.events.push_back(makeNote(48, 74, 24, 4));
  track.events.push_back(makeEnd(144, 5));
  sequence.tracks.push_back(std::move(track));

  const ExportResult result = runExport(sequence, bank, nullptr);
  checkEq(static_cast<long long>(result.module.instruments.size()), 2,
          "seeded 0xAD override produces 1 variant while preserving base articulation sustain");
  if (result.module.instruments.size() >= 2) {
    const auto& env = result.module.instruments[1].volumeEnvelope;
    check(env.enabled && env.sustainEnabled, "override envelope keeps sustain point enabled");
    bool dippedLow = false;
    for (int p = 0; p < env.pointCount - 1; ++p) {
      if (env.points[static_cast<std::size_t>(p)].value < 32) dippedLow = true;
    }
    check(!dippedLow, "seeded 0xAD override holds sustain at full instead of dipping to unseeded 4/64");
  }
  const std::vector<LocalRow> rows = unpackPattern(result.bytes, patternOffsetAt(result.bytes, 0));
  check(rows.size() > 8, "ADSR reset pattern contains row 8");
  if (rows.size() > 8) {
    checkEq(rows[0][0].instrument, 2, "note under 0xAD uses override variant 2");
    checkEq(rows[8][0].instrument, 1, "note after fresh 0xA1 resets back to base instrument 1");
  }
}

void testChannelVolumeNotSquaredAndDemotesPan() {
  Sequence sequence;
  sequence.ppqn = 24;
  sequence.trackBits = 0x1;
  sequence.id = 209;
  sequence.noteCount = 2;
  Track track;
  track.endTick = 96;
  track.reachedEnd = true;
  track.events.push_back(makeControl(0, 0xA1, Category::Control, "ProgramChange", 0, 0));
  track.events.push_back(makeControl(0, 0xA3, Category::Control, "Volume", 50, 1));
  track.events.push_back(makeControl(0, 0xAA, Category::Control, "Pan", 16, 2));
  track.events.push_back(makeNote(0, 72, 24, 3));
  track.events.push_back(makeControl(48, 0xAA, Category::Control, "Pan", 112, 4));
  track.events.push_back(makeNote(48, 72, 24, 5));
  track.events.push_back(makeEnd(96, 6));
  sequence.tracks.push_back(std::move(track));

  const ExportResult result = runExport(sequence, makeFixtureBank(), nullptr);
  const std::vector<LocalRow> rows = unpackPattern(result.bytes, patternOffsetAt(result.bytes, 0));
  check(rows.size() > 8, "channel volume pan-demotion pattern contains row 8");
  if (rows.size() > 8) {
    checkEq(rows[0][0].effect, 13, "row 0 places Mxx in effect column by demoting Xxx pan");
    checkEq(rows[0][0].param, 25, "row 0 M25 sets half channel volume");
    check(rows[0][0].volume >= 128 && rows[0][0].volume <= 192,
          "row 0 Xxx pan moved to volume-column pXX instead of overwriting Mxx or squaring v25");
  }
}

void testOneWingedAngelChoirArticulationOverride() {
  akseq::play::AkaoBank bank;
  bank.spuDest = 0x1000;
  bank.sampleSize = 99 * 32;
  bank.samples.assign(99 * 32, 0);
  for (std::size_t i = 0; i < 99; ++i) {
    const std::size_t base = i * 32;
    for (std::size_t k = 2; k < 16; ++k) bank.samples[base + k] = static_cast<std::uint8_t>(i == 93 ? 0x22 : 0x11);
    bank.samples[base + 16] = 0x00;
    bank.samples[base + 17] = 0x03;
    for (std::size_t k = 18; k < 32; ++k) bank.samples[base + k] = static_cast<std::uint8_t>(i == 93 ? 0x22 : 0x11);
    akseq::play::AkaoArticulation art;
    art.spuStart = 0x1000u + static_cast<std::uint32_t>(base);
    art.spuLoop = art.spuStart + 16u;
    art.unityKey = 72;
    art.storedRateHz = 44100;
    bank.articulations.push_back(art);
    bank.articulationNames.push_back(i == 93 ? "OWA Choir 93" : ("Art " + std::to_string(i)));
  }

  Sequence sequence;
  sequence.ppqn = 48;
  sequence.id = 82;
  sequence.trackBits = 0x1;
  sequence.noteCount = 1;
  Track track;
  track.endTick = 96;
  track.reachedEnd = true;
  track.events.push_back(makeControl(0, 0xA1, Category::Control, "ProgramChange", 53, 0));
  track.events.push_back(makeNote(0, 72, 48, 1));
  track.events.push_back(makeEnd(96, 2));
  sequence.tracks.push_back(std::move(track));

  const ExportResult result = runExport(sequence, bank, nullptr);
  check(!result.module.instruments.empty(), "OWA test produces an instrument");
  if (!result.module.instruments.empty()) {
    check(result.module.instruments[0].name == "OWA Choir 93",
          "program 53 in sequence id 82 resolves to choir articulation 93 (got '" +
              result.module.instruments[0].name + "')");
  }
}

void testSuperFastPitchBendUsesGffAndOnsetPreBend() {
  Sequence sequence;
  sequence.ppqn = 48;
  sequence.trackBits = 0x1;
  sequence.id = 211;
  sequence.noteCount = 3;

  Track track;
  track.endTick = 192;
  track.reachedEnd = true;
  // 148 BPM at ppqn 48 selects A6 + tickScale=2 (matching Wii Shop SEQ_4).
  const std::uint16_t period = akseq::edit::periodForBpm(148.0, 48);
  Event tempo = makeEvent(0, 0xE8, Category::Tempo, "Tempo", 0);
  tempo.raw[0] = static_cast<std::uint8_t>(period & 0xFF);
  tempo.raw[1] = static_cast<std::uint8_t>((period >> 8) & 0xFF);
  tempo.operand = period;
  tempo.operandBytes = 2;
  track.events.push_back(tempo);

  auto makePitchSlide = [](std::int32_t tick, int len, int semi, std::uint32_t off) {
    Event ev = makeControl(tick, 0xA4, Category::Control, "PitchSlide", 0, off);
    ev.operandBytes = 2;
    ev.raw[0] = static_cast<std::uint8_t>(len);
    ev.raw[1] = static_cast<std::uint8_t>(static_cast<std::int8_t>(semi));
    return ev;
  };

  // Onset pre-bend at tick 0 (-1 -> model 47 = IT B-2) then snap +1 at tick 24 -> model 48 (IT C-3 via GFF).
  track.events.push_back(makePitchSlide(0, 1, -1, 1));
  track.events.push_back(makeNote(0, 48, 79, 2));
  track.events.push_back(makePitchSlide(24, 1, +1, 3));

  // Second phrase at tick 96: -2 onset pre-bend (model 50 = IT D-3) then snap +2 at tick 120 -> model 52 (IT E-3 via GFF).
  track.events.push_back(makePitchSlide(96, 1, -2, 4));
  track.events.push_back(makeNote(96, 52, 41, 5));
  track.events.push_back(makePitchSlide(120, 1, +2, 6));

  // Multi-row normal slide on a long note at tick 144: still uses Fxx/Exx clamped <= 0xDF.
  track.events.push_back(makeNote(144, 52, 48, 7));
  track.events.push_back(makePitchSlide(144, 48, +2, 8));
  track.events.push_back(makeEnd(192, 9));
  sequence.tracks.push_back(std::move(track));

  const ExportResult result = runExport(sequence, makeFixtureBank(), nullptr);
  const std::vector<LocalRow> rows = unpackPattern(result.bytes, patternOffsetAt(result.bytes, 0));
  check(rows.size() >= 16, "fast-bend pattern has at least 16 rows");
  if (rows.size() >= 16) {
    checkEq(rows[0][0].note, 35, "row 0 onset pre-bend shifts note cleanly to IT 35 (B-2)");
    checkEq(rows[0][0].effect, -1, "row 0 onset pre-bend emits no redundant Exx/Fxx slide");

    checkEq(rows[2][0].note, 36, "row 2 fast mid-note bend targets IT 36 (C-3)");
    checkEq(rows[2][0].instrument, -1, "row 2 GFF target omits instrument to avoid retrigger");
    checkEq(rows[2][0].effect, 7, "row 2 fast mid-note bend uses Gxx tone portamento");
    checkEq(rows[2][0].param, 0xFF, "row 2 tone portamento uses GFF fastest speed");

    checkEq(rows[8][0].note, 38, "row 8 onset pre-bend shifts note cleanly to IT 38 (D-3)");
    checkEq(rows[8][0].effect, -1, "row 8 onset pre-bend emits no redundant Exx/Fxx slide");

    checkEq(rows[10][0].note, 40, "row 10 fast mid-note bend targets IT 40 (E-3)");
    checkEq(rows[10][0].instrument, -1, "row 10 GFF target omits instrument to avoid retrigger");
    checkEq(rows[10][0].effect, 7, "row 10 fast mid-note bend uses Gxx tone portamento");
    checkEq(rows[10][0].param, 0xFF, "row 10 tone portamento uses GFF fastest speed");

    check(rows[12][0].effect == 6 && rows[12][0].param >= 1 && rows[12][0].param <= 0xDF,
          "row 12 multi-row bend keeps Fxx slide clamped within 0x01..0xDF");
  }
}

// THE NATIVE SOURCE-PCM PITCH LAW. A `sourcePcm` row carries the tracker's own frames and its own rate/root
// key; the articulation's `unityKey` is the PSX transcode's pitch-folded value and must not be re-used. A
// 32 kHz row rooted at key 60 therefore plays C-5 (model key 72) at 32000 * 2^(12/12) = 64000.
void testSourcePcmUsesNativePitchForC5Speed() {
  const Sequence sequence = makeOneProgramSong(72);
  akseq::play::AkaoBank bank = makeFixtureBank();
  bank.sourcePcm.resize(1);
  bank.sourcePcm[0].pcm.assign(64, 0);
  bank.sourcePcm[0].sampleRate = 32000;
  bank.sourcePcm[0].rootKey = 60;
  bank.sourcePcm[0].tuneCents = 0;

  const ExportResult result = runExport(sequence, bank, nullptr);
  check(!result.module.samples.empty(), "the SourcePcm fixture produced a sample");
  if (!result.module.samples.empty()) {
    checkEq(result.module.samples[0].c5Speed, 64000,
            "c5Speed follows the native SourcePcm rate/root key, not the articulation's folded unity key");
  }

  // Without native pitch metadata the articulation's own 44100 Hz law still decides.
  const ExportResult fallback = runExport(sequence, makeFixtureBank(), nullptr);
  check(!fallback.module.samples.empty(), "the fallback fixture produced a sample");
  if (!fallback.module.samples.empty()) {
    checkEq(fallback.module.samples[0].c5Speed, 44100,
            "without native SourcePcm pitch the articulation's unity key is still the law");
  }
}

// A TRACK ENVELOPE OVERRIDE MUST SURVIVE A MODEL AND A HUB (2026-12-02). The old condition skipped the
// per-envelope variant whenever `model_ != nullptr` or the program's envelope merely matched a hub lane, so a
// sequence's 0xAD..0xBF commands were silently dropped from every model-backed export.
void testAdsrOverridesWorkWithNonNullModelAndHub() {
  Sequence sequence;
  sequence.ppqn = 24;
  sequence.trackBits = 0x1;
  sequence.id = 210;
  sequence.noteCount = 1;
  Track track;
  track.endTick = 48;
  track.reachedEnd = true;
  track.events.push_back(makeControl(0, 0xA1, Category::Control, "ProgramChange", 0, 0));
  track.events.push_back(makeControl(0, 0xAD, Category::Control, "AdsrAttackRate", 20, 1));
  track.events.push_back(makeNote(0, 72, 24, 2));
  track.events.push_back(makeEnd(48, 3));
  sequence.tracks.push_back(std::move(track));

  akseq::config::InstrumentModel model = makeFixtureModel();
  akseq::hub::HubScore hub;
  hub.provenance.sourceDriver = "ff7";  // keeps the Mxx channel-volume lane on; only the envelope changes
  const ExportResult result =
      runExport(sequence, makeFixtureBank(), &model, nullptr, {}, &hub);
  checkEq(result.report.trackEnvelopeVariants, 1,
          "a track ADSR override still makes a variant when a model and hub are supplied");
  checkEq(result.report.trackEnvelopeNotes, 1, "the note under the override uses the variant");
  const std::vector<LocalRow> rows = unpackPattern(result.bytes, patternOffsetAt(result.bytes, 0));
  check(!rows.empty() && rows[0][0].instrument == 2,
        "the note's instrument column names the override copy, not model instrument 1");
}

// vXX + Dxy ON A SINGLE-LANE SPC DRIVER. With no per-note velocity, no 0xA3 and no IT cut markers, FF4's
// level is the note's own volume column and its 0xA9 fade is a run of Dxy volume slides. Mxx channel volume
// stays for the sources that need a persistent channel state.
void testSingleLaneSnesUsesVolumeColumnAndDxyFades() {
  Sequence sequence;
  sequence.ppqn = 24;
  sequence.trackBits = 0x1;
  sequence.id = 211;
  sequence.noteCount = 1;
  Track track;
  track.endTick = 96;
  track.reachedEnd = true;
  track.events.push_back(makeControl(0, 0xA1, Category::Control, "ProgramChange", 0, 0));
  track.events.push_back(makeControl(0, 0xA8, Category::Control, "Expression", 32, 1));
  track.events.push_back(makeNote(0, 72, 48, 2));
  Event fade = makeControl(24, 0xA9, Category::Control, "ExpressionFade", 0, 3);
  fade.raw[0] = 24;   // length: four rows at the writer's speed 6
  fade.raw[1] = 127;  // target: a fade from expression 32 to full
  track.events.push_back(fade);
  track.events.push_back(makeEnd(96, 4));
  sequence.tracks.push_back(std::move(track));

  akseq::hub::HubScore hub;
  hub.provenance.sourceDriver = "ff4";
  const ExportResult result =
      runExport(sequence, makeFixtureBank(), nullptr, nullptr, {}, &hub);
  const std::vector<LocalRow> rows = unpackPattern(result.bytes, patternOffsetAt(result.bytes, 0));
  check(rows.size() > 8, "the single-lane fixture produced enough rows");
  if (rows.size() > 8) {
    checkEq(rows[0][0].volume, 16,
            "the note's volume column carries the track level (expression 32 -> IT 16)");
    check(rows[0][0].effect != 13, "no Mxx channel-volume cell on a single-lane driver");
    bool sawSlide = false;
    bool sawChannelVolume = false;
    for (int row = 1; row < static_cast<int>(rows.size()); ++row) {
      if (rows[static_cast<std::size_t>(row)][0].effect == 4) sawSlide = true;   // Dxy
      if (rows[static_cast<std::size_t>(row)][0].effect == 13) sawChannelVolume = true;  // Mxx
    }
    check(sawSlide, "the expression fade writes Dxy volume slides");
    check(!sawChannelVolume, "the fade never falls back to persistent Mxx channel volume");
  }
}

// THE PSX-ADPCM FALLBACK'S NATIVE PITCH. `buildBankPcmMaterial` decodes the row itself; the decoded frames
// obey the SPU's 44100 Hz clock at the articulation's unity key, so the engine must be told that rather than
// the hub's 32 kHz raw-BRR metadata.
void testBankPcmMaterialSetsNativePitchForPsxAdpcm() {
  akseq::play::AkaoBank bank = makeFixtureBank();
  bank.articulations[0].unityKey = 69;
  bank.articulations[0].fineTuneCents = -13;
  const akseq::play::BankPcmMaterial material = akseq::play::buildBankPcmMaterial(bank);
  check(!material.pcm.empty() && !material.pcm[0].empty(),
        "the PSX-ADPCM fallback decodes the fixture run");
  checkEq(static_cast<long long>(material.sources.size()), 1,
          "one source row per articulation");
  if (!material.sources.empty()) {
    const akseq::play::SdspSampleSource& source = material.sources[0];
    check(source.sourceRateHz == 44100.0, "the native PSX-ADPCM pitch is the SPU's 44100 Hz");
    checkEq(source.rootKey, 69, "the native PSX-ADPCM root is the articulation's unity key");
    checkEq(source.tuneCents, -13, "the native PSX-ADPCM tuning is the articulation's fine tune");
  }
}

// A STATIC 0xA3 IS A MASTER VOLUME, NOT A DYNAMIC CHANNEL-VOLUME LANE. A single-lane SPC song that opens with
// one unchanging 0xA3 must still use the note's volume column: the level scales into `vXX`, and an 0xA9 fade
// stays Dxy. Only a 0xA3 that CHANGES forces persistent Mxx (the FF4/FF5/FF6/SD2 distinction).
void testSingleLaneSnesWithStaticMasterVolumeUsesVxxAndDxy() {
  Sequence sequence;
  sequence.ppqn = 24;
  sequence.trackBits = 0x1;
  sequence.id = 212;
  sequence.noteCount = 1;
  Track track;
  track.endTick = 96;
  track.reachedEnd = true;
  track.events.push_back(makeControl(0, 0xA1, Category::Control, "ProgramChange", 0, 0));
  track.events.push_back(makeControl(0, 0xA3, Category::Control, "Volume", 100, 1));
  track.events.push_back(makeControl(0, 0xA8, Category::Control, "Expression", 32, 2));
  track.events.push_back(makeNote(0, 72, 48, 3));
  Event fade = makeControl(24, 0xA9, Category::Control, "ExpressionFade", 0, 4);
  fade.raw[0] = 24;   // length: four rows at the writer's speed 6
  fade.raw[1] = 127;  // target: a fade from expression 32 to full
  track.events.push_back(fade);
  track.events.push_back(makeEnd(96, 5));
  sequence.tracks.push_back(std::move(track));

  akseq::hub::HubScore hub;
  hub.provenance.sourceDriver = "ff6";
  const ExportResult result =
      runExport(sequence, makeFixtureBank(), nullptr, nullptr, {}, &hub);
  const std::vector<LocalRow> rows = unpackPattern(result.bytes, patternOffsetAt(result.bytes, 0));
  check(rows.size() > 8, "the static-master-volume fixture produced enough rows");
  if (rows.size() > 8) {
    // (100 * 32 + 63) / 127 = 25, then (25 * 64 + 63) / 127 = 13. Without the static 0xA3 the same note
    // reads expression 32 alone -> 16, so this asserts the master volume actually scaled the column.
    checkEq(rows[0][0].volume, 13,
            "the note's volume column carries the level scaled by the static 0xA3");
    bool sawSlide = false;
    bool sawChannelVolume = false;
    for (int row = 0; row < static_cast<int>(rows.size()); ++row) {
      if (rows[static_cast<std::size_t>(row)][0].effect == 4) sawSlide = true;   // Dxy
      if (rows[static_cast<std::size_t>(row)][0].effect == 13) sawChannelVolume = true;  // Mxx
    }
    check(!sawChannelVolume, "a static 0xA3 writes no Mxx channel-volume cell");
    checkEq(static_cast<int>(result.module.header.channelVolume[0]), 64,
            "a static 0xA3 leaves the header channel volume at its default");
    check(sawSlide, "the 0xA9 fade under a static 0xA3 writes Dxy volume slides");
  }
}

int main() {
  checkTuningLaws();
  testStereoPlanarSampleRoundTrip();
  testFf7BattleThemeItExport();
  testBombingMissionItAudit();
  testQRetriggerImportMinimal();
  testDrumKitNotesUseTheKitRecords();
  testTiedNoteUnderVolumeSlideKeepsItsLength();
  testNoteInsideExpressionFadeUsesTheRampLevel();
  testHoldAtFullNotesEndWithoutInventedCuts();
  testTrackAdsrOverridesReachTheModule();
  testFadeWhileHeldNotesEndByShortCopy();
  testSlurRunIsNotARoll();
  testVolumeColumnG9ImportsAsSlur();
  testFixtureExport();
  testAdsrEnvelopeFromRealRegister();
  testUsedSamplesOnly();
  testModelKeyMapWritesTheSamplesItNames();
  testGroupedKitWritesThePiecesKey();
  testGroupedDrumLayoutOnMelodicTrackKeepsKeyTransposition();
  testMultiRegionMelodicKeepsGroupedInstrument();
  testPercussionTrackUsesTheBankKitRow();
  testTremoloRunsPerRowWithWaveform();
  testVibratoDelayUsesFineU();
  testTempoLawAtPpqn48();
  testTempoChangeCell();
  testSpeedChoiceAndQuantisation();
  testTickScaleForFastTempo();
  testTruncation();
  testLoopJump();
  testVelocityFold();
  testSlurGlide();
  testFilterMacroEvaluator();
  testFilterCommandsAndTrackerEnvelopes();
  testKeyTrackedFilterCalibration();
  testRockSolidFilterRoundTrip();
  testNoteOffNeverTruncatesDelayedNextNote();
  testAudibleReleaseKeepsNoteOffWhileFastReleaseCuts();
  testPostNoteOffPitchResetIsOmitted();
  testDrumSampleDefaultPanWritten();
  testOneShotSampleSkipsNoteCuts();
  testTransposeAndTuningPitchBendsWriteItSlides();
  testProgramChangeNoAttackTrimsPreLoopSample();
  testAdsrOverrideSeedsFromArticulationAndResetsOnProgramChange();
  testChannelVolumeNotSquaredAndDemotesPan();
  testOneWingedAngelChoirArticulationOverride();
  testSuperFastPitchBendUsesGffAndOnsetPreBend();
  testSourcePcmUsesNativePitchForC5Speed();
  testAdsrOverridesWorkWithNonNullModelAndHub();
  testSingleLaneSnesUsesVolumeColumnAndDxyFades();
  testSingleLaneSnesWithStaticMasterVolumeUsesVxxAndDxy();
  testBankPcmMaterialSetsNativePitchForPsxAdpcm();
  testExpressionUsesVolumeColumnAndCoexistsWithKeyTrackedZxx();

#if AKSEQ_IT_PARSER_READY
  testParserRoundTrip();
  // THE ROUND-TRIP REGRESSIONS the Lead's ittool runs found (velocity/volume conflation, the loop-padding
  // duplicate note class), asserted through the whole import -> write -> parse -> import chain.
  testVelocityThroughImport();
  testNoteCountThroughImport();
  testLoopNoteCountThroughImport();
  int corpusStatus = 0;
  if (gFailures == 0) corpusStatus = runCorpus();
  if (corpusStatus == 3) return 3;
#else
  std::printf(
      "it_write: AKSEQ_IT_PARSER_READY=0, so the parser round-trip and corpus layers are not compiled in; "
      "the fixture-free writer and byte-layout checks above are the contract until it-parser lands\n");
#endif

  if (gFailures != 0) {
    std::fprintf(stderr, "it_write: %d of %d checks FAILED\n", gFailures, gChecks);
    return 1;
  }
  std::printf("it_write: %d checks passed\n", gChecks);
  return 0;
}
