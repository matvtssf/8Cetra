// Tests for MIDI import/export and SF2 export.

#include "akseq/codec/akao/akao_seq.h"
#include "akseq/config/instrument_model.h"
#include "akseq/midi/midi_io.h"
#include "akseq/sf2/sf2_export.h"

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>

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

void testMidiRoundTrip() {
  using namespace akseq::codec::akao;
  using namespace akseq::config;
  using namespace akseq::midi;

  InstrumentNames names;
  InstrumentModel model = modelFromBank(10, names);

  // Configure instruments with distinct GM patches and banks
  // Program 0: Acoustic Grand Piano (GM 0, Bank 0)
  // Program 1: Bright Piano (GM 0, Bank 1) -> Duplicate GM patch, distinct bank!
  // Program 2: Synth Lead (GM 80, Bank 0)
  if (Instrument* i0 = const_cast<Instrument*>(model.instrumentForProgram(0))) {
    i0->name = "Grand Piano";
    i0->generalMidiPatch = 0;
    i0->generalMidiBank = 0;
  }
  if (Instrument* i1 = const_cast<Instrument*>(model.instrumentForProgram(1))) {
    i1->name = "Piano Var";
    i1->generalMidiPatch = 0;
    i1->generalMidiBank = 1;
  }
  if (Instrument* i2 = const_cast<Instrument*>(model.instrumentForProgram(2))) {
    i2->name = "Lead";
    i2->generalMidiPatch = 80;
    i2->generalMidiBank = 0;
  }

  // Create test sequence
  Sequence seq;
  seq.ppqn = kPpqn;  // 48
  seq.tracks.resize(2);

  // Track 0: Tempo event, ProgramChange 0 (Grand Piano), two notes
  {
    Event tempo;
    tempo.tick = 0;
    tempo.opcode = 0xE8;
    tempo.category = Category::Tempo;
    tempo.raw = {0x00, 0x60, 0};  // period
    seq.tracks[0].events.push_back(tempo);

    Event pc;
    pc.tick = 0;
    pc.opcode = 0xA1;
    pc.category = Category::Control;
    pc.operand = 0;
    pc.raw[0] = 0;
    seq.tracks[0].events.push_back(pc);

    Event n1;
    n1.tick = 0;
    n1.category = Category::Note;
    n1.key = 60;  // Middle C
    n1.duration = 48;
    n1.opcode = 0;
    seq.tracks[0].events.push_back(n1);

    Event n2;
    n2.tick = 48;
    n2.category = Category::Note;
    n2.key = 64;  // E4
    n2.duration = 48;
    n2.opcode = 44;
    seq.tracks[0].events.push_back(n2);
  }

  // Track 1: ProgramChange 1 (Bank 1 variation of Piano), note
  {
    Event pc;
    pc.tick = 0;
    pc.opcode = 0xA1;
    pc.category = Category::Control;
    pc.operand = 1;
    pc.raw[0] = 1;
    seq.tracks[1].events.push_back(pc);

    Event n;
    n.tick = 24;
    n.category = Category::Note;
    n.key = 67;  // G4
    n.duration = 48;
    n.opcode = 77;
    seq.tracks[1].events.push_back(n);
  }

  const std::string tmpMidi = "test_roundtrip.mid";
  std::string err;
  bool exported = exportMidi(tmpMidi, seq, model, nullptr, &err);
  check(exported, "exportMidi succeeded");

  // Verify file was written
  std::ifstream midIn(tmpMidi, std::ios::binary);
  check(midIn.good(), "exported midi file exists");
  midIn.close();

  // Import MIDI
  Sequence imported;
  bool importedOk = importMidi(tmpMidi, imported, model, &err);
  check(importedOk, "importMidi succeeded");

  // Verify tracks imported 1:1
  check(imported.tracks.size() >= 2, "at least 2 channels imported mapped 1:1");
  check(imported.reverbType == 1, "reverb preset defaulted to 1 (Studio Small)");

  // Track 0 should have ProgramChange 0 and ReverbOn
  bool foundPc0 = false;
  bool foundRev0 = false;
  for (const auto& ev : imported.tracks[0].events) {
    if (ev.category == Category::Control && ev.opcode == 0xA1 && ev.operand == 0) {
      foundPc0 = true;
    }
    if (ev.category == Category::Control && ev.opcode == 0xC2) {
      foundRev0 = true;
    }
  }
  check(foundPc0, "Track 0 ProgramChange 0 mapped correctly");
  check(foundRev0, "Track 0 ReverbOn enabled by default");

  // Track 1 should have ProgramChange 1 and ReverbOn
  bool foundPc1 = false;
  bool foundRev1 = false;
  for (const auto& ev : imported.tracks[1].events) {
    if (ev.category == Category::Control && ev.opcode == 0xA1 && ev.operand == 1) {
      foundPc1 = true;
    }
    if (ev.category == Category::Control && ev.opcode == 0xC2) {
      foundRev1 = true;
    }
  }
  check(foundPc1, "Track 1 Bank 1 ProgramChange 1 recognized from MIDI bank numbers");
  check(foundRev1, "Track 1 ReverbOn enabled by default");

  // Check notes on track 0
  int noteCountTrk0 = 0;
  for (const auto& ev : imported.tracks[0].events) {
    if (ev.category == Category::Note) {
      ++noteCountTrk0;
      if (noteCountTrk0 == 1) {
        check(ev.key == 60, "First note key is 60");
        check(ev.tick == 0, "First note tick is 0");
      } else if (noteCountTrk0 == 2) {
        check(ev.key == 64, "Second note key is 64");
        check(ev.tick == 48, "Second note tick is 48");
      }
    }
  }
  check(noteCountTrk0 == 2, "Track 0 has 2 notes");

  fs::remove(tmpMidi);
}

void testSf2Export() {
  using namespace akseq::play;
  using namespace akseq::config;
  using namespace akseq::sf2;

  AkaoBank bank;
  bank.spuDest = 0x1000;
  // Create 1 block of dummy ADPCM samples (16 bytes)
  bank.samples.resize(16, 0);
  // Loop end bit on block
  bank.samples[1] = 0x01;  // loopEnd = true

  AkaoArticulation art;
  art.spuStart = 0x1000;
  art.spuLoop = 0x1000;
  art.unityKey = 72;
  art.fineTuneCents = 0;
  bank.articulations.push_back(art);

  InstrumentNames names;
  names.set(0, "Test Instrument");
  InstrumentModel model = modelFromBank(1, names);

  const std::string tmpSf2 = "test_bank.sf2";
  std::string err;
  bool ok = exportSf2(tmpSf2, bank, model, &err);
  check(ok, "exportSf2 succeeded");

  // Check file header
  std::ifstream in(tmpSf2, std::ios::binary);
  check(in.good(), "SF2 file was created");
  char header[12];
  in.read(header, 12);
  check(std::memcmp(header, "RIFF", 4) == 0, "RIFF magic matches");
  check(std::memcmp(header + 8, "sfbk", 4) == 0, "sfbk magic matches");
  in.close();

  fs::remove(tmpSf2);
}

void testPolyphonySplitting() {
  using namespace akseq::codec::akao;
  using namespace akseq::config;
  using namespace akseq::midi;

  InstrumentNames names;
  InstrumentModel model = modelFromBank(10, names);

  // Program 0: Grand Piano
  if (Instrument* i0 = const_cast<Instrument*>(model.instrumentForProgram(0))) {
    i0->name = "Grand Piano";
    i0->generalMidiPatch = 0;
    i0->generalMidiBank = 0;
  }

  // Create sequence with Channel 0 playing 3 simultaneous notes (a chord: C4, E4, G4)
  // in 3 separate tracks (which is how polyphonic MIDI will export/import)
  Sequence seq;
  seq.ppqn = kPpqn;
  seq.tracks.resize(1);

  Event pc;
  pc.tick = 0;
  pc.opcode = 0xA1;
  pc.category = Category::Control;
  pc.operand = 0;
  seq.tracks[0].events.push_back(pc);

  Event n1;
  n1.tick = 0;
  n1.category = Category::Note;
  n1.key = 60;  // C4
  n1.duration = 48;
  seq.tracks[0].events.push_back(n1);

  Event n2;
  n2.tick = 0;
  n2.category = Category::Note;
  n2.key = 64;  // E4
  n2.duration = 48;
  seq.tracks[0].events.push_back(n2);

  Event n3;
  n3.tick = 0;
  n3.category = Category::Note;
  n3.key = 67;  // G4
  n3.duration = 48;
  seq.tracks[0].events.push_back(n3);

  const std::string tmpMidi = "test_chord.mid";
  std::string err;
  bool ok = exportMidi(tmpMidi, seq, model, nullptr, &err);
  check(ok, "exportMidi with chord succeeded");

  Sequence imported;
  bool importOk = importMidi(tmpMidi, imported, model, &err);
  check(importOk, "importMidi with chord succeeded");

  // Verify that the chord was split across multiple tracks (up to 24)
  // Track 0 should have 1 note, and additional tracks should have the remaining notes
  check(imported.tracks.size() >= 18, "additional tracks allocated for chord voices (up to 24)");

  int totalNotesImported = 0;
  bool foundC = false, foundE = false, foundG = false;
  for (const auto& trk : imported.tracks) {
    for (const auto& ev : trk.events) {
      if (ev.category == Category::Note) {
        ++totalNotesImported;
        if (ev.key == 60) foundC = true;
        if (ev.key == 64) foundE = true;
        if (ev.key == 67) foundG = true;
      }
    }
  }
  check(totalNotesImported == 3, "All 3 notes of chord preserved");
  check(foundC && foundE && foundG, "C4, E4, and G4 all preserved on separate voice tracks");

  fs::remove(tmpMidi);
}

// A KEY MIDI CANNOT HOLD IS NAMED IN THE FILE. FF7's key space runs to 191 and a per-instrument
// transpose changes where the notation is PLACED, so a large positive transpose can put a part above
// MIDI's 127. The export used to clamp silently - `data1 = clamp(key, 0, 127)` with nothing counted -
// so a transpose looked as though it had taken effect while a cluster of notes all landed on 127. The
// export has no warning channel of its own (`error` means failure), so the count goes into the file as
// a text meta event; this is the check that it is there, and that the note really is at the limit.
void testClampedKeyIsReported() {
  using namespace akseq::codec::akao;
  using namespace akseq::config;
  using namespace akseq::midi;
  Sequence seq;
  seq.ppqn = 48;
  seq.length = 4096;
  seq.size = 4096 - 0x10;
  seq.reverbType = 1;
  Track track;
  track.offset = 0x20;
  std::uint32_t offset = 0x20;
  for (const int key : {60, 140}) {
    Event e;
    e.offset = offset++;
    e.opcode = 0x0B;
    e.operandBytes = 0;
    e.category = Category::Note;
    e.mnemonic = "Note";
    e.tick = 0;
    e.duration = 48;
    e.deltaTime = 48;
    e.key = key;
    track.events.push_back(e);
  }
  track.reachedEnd = true;
  seq.tracks.push_back(std::move(track));

  const std::string tmpMidi = "test_clamped_key.mid";
  std::string err;
  check(exportMidi(tmpMidi, seq, InstrumentModel{}, nullptr, &err),
        "exportMidi with an out-of-range key succeeded");

  std::ifstream in(tmpMidi, std::ios::binary);
  const std::string bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
  in.close();
  const std::string wanted = "clamped into MIDI's 0..127 key range";
  const bool named = bytes.find(wanted) != std::string::npos;
  std::printf("  key 140 export: warning text %s (%zu bytes in the file)\n",
              named ? "present" : "MISSING", bytes.size());
  check(named, "the export names the clamped key count in the file, not only in silence");
  // And the note itself is at the limit rather than dropped: two note-ons, one of them 127.
  std::size_t noteOns = 0;
  bool saw127 = false;
  for (std::size_t i = 0; i + 2 < bytes.size(); ++i) {
    if (static_cast<std::uint8_t>(bytes[i]) == 0x90 && static_cast<std::uint8_t>(bytes[i + 2]) != 0) {
      ++noteOns;
      if (static_cast<std::uint8_t>(bytes[i + 1]) == 127) saw127 = true;
    }
  }
  check(noteOns == 2, "both notes are still exported (a clamp is not a drop)");
  check(saw127, "the out-of-range note is at MIDI's ceiling, which is what the warning says");
  fs::remove(tmpMidi);
}

}  // namespace

int main() {
  std::printf("running MIDI and SF2 tests...\n");
  testMidiRoundTrip();
  testPolyphonySplitting();
  testSf2Export();
  testClampedKeyIsReported();

  std::printf("test_midi_sf2: %d checks, %d failures\n", g_checks, g_failures);
  return g_failures == 0 ? 0 : 1;
}
