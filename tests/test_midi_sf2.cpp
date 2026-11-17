// Tests for MIDI import/export and SF2 export.

#include "akseq/codec/akao/akao_seq.h"
#include "akseq/config/instrument_model.h"
#include "akseq/midi/midi_io.h"
#include "akseq/play/akao_bank.h"
#include "akseq/play/timeline_expand.h"
#include "akseq/psf/psf_file.h"
#include "akseq/sf2/sf2_export.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <set>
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

void testTheSf2CarriesARealDrumBank() {
  // A DRUM KIT IS NOT A MELODIC PRESET. SoundFont 2 keeps percussion in its own bank -- bank 128,
  // program 0, with one ZONE PER KEY -- because on channel 10 the KEY selects the kit piece. A
  // melodic preset has a single zone that answers every key with the same instrument transposed, so
  // before this the drum rows exported as one drum played at twelve pitches and the kit never
  // appeared. This reads the file back and asserts the bank, the program, and the key ranges.
  using namespace akseq::play;
  using namespace akseq::config;
  using namespace akseq::sf2;

  AkaoBank bank;
  bank.spuDest = 0x1000;
  bank.samples.resize(16, 0);
  bank.samples[1] = 0x01;
  AkaoArticulation art;
  art.spuStart = 0x1000;
  art.spuLoop = 0x1000;
  art.unityKey = 60;
  art.fineTuneCents = 0;
  bank.articulations.push_back(art);

  InstrumentNames names;
  names.set(0, "kick");
  InstrumentModel model = modelFromBank(2, names);
  if (Instrument* kick = const_cast<Instrument*>(model.instrumentForProgram(0))) {
    kick->name = "kick";
    kick->kind = InstrumentKind::Drum;
    kick->drumNote = 35;
  }
  if (Instrument* lead = const_cast<Instrument*>(model.instrumentForProgram(1))) {
    lead->name = "Lead";
    lead->generalMidiPatch = 81;
  }

  const std::string tmpSf2 = "test_drum_bank.sf2";
  std::string err;
  check(exportSf2(tmpSf2, bank, model, &err), "SF2 with a drum row exports");

  std::ifstream in(tmpSf2, std::ios::binary);
  check(in.good(), "the SF2 opens");
  std::vector<char> raw;
  if (in) {
    in.seekg(0, std::ios::end);
    const std::streamoff size = in.tellg();
    in.seekg(0, std::ios::beg);
    if (size > 0) raw.resize(static_cast<std::size_t>(size));
    in.read(raw.data(), static_cast<std::streamsize>(raw.size()));
  }
  in.close();
  const std::string bytes(raw.begin(), raw.end());

  // Walk the RIFF chunks to `pdta`, then its sub-chunks. Reading the file rather than the writer's
  // intentions is the point: an index one word out produces a file that still parses and plays the
  // wrong sample.
  auto u16 = [&bytes](std::size_t at) -> std::uint16_t {
    return static_cast<std::uint16_t>(static_cast<std::uint8_t>(bytes[at]) |
                                      (static_cast<std::uint8_t>(bytes[at + 1]) << 8));
  };
  auto u32 = [&bytes](std::size_t at) -> std::uint32_t {
    return static_cast<std::uint32_t>(static_cast<std::uint8_t>(bytes[at])) |
           (static_cast<std::uint32_t>(static_cast<std::uint8_t>(bytes[at + 1])) << 8) |
           (static_cast<std::uint32_t>(static_cast<std::uint8_t>(bytes[at + 2])) << 16) |
           (static_cast<std::uint32_t>(static_cast<std::uint8_t>(bytes[at + 3])) << 24);
  };

  std::size_t phdr = std::string::npos;
  std::size_t pgen = std::string::npos;
  for (std::size_t i = 0; i + 8 < bytes.size(); ++i) {
    const std::string tag = bytes.substr(i, 4);
    if (tag == "phdr" && phdr == std::string::npos) phdr = i + 8;
    if (tag == "pgen" && pgen == std::string::npos) pgen = i + 8;
  }
  check(phdr != std::string::npos && pgen != std::string::npos,
        "the SF2 carries phdr and pgen chunks");

  // A preset header is 38 bytes: 20 name, wPreset, wBank, wPresetBagNdx, 3 x u32.
  bool sawDrumBank = false;
  bool sawDrumProgram0 = false;
  std::size_t drumBagNdx = 0;
  for (std::size_t at = phdr; at + 38 <= bytes.size(); at += 38) {
    const std::string name = bytes.substr(at, 20);
    if (name.rfind("EOP", 0) == 0) break;
    const std::uint16_t preset = u16(at + 20);
    const std::uint16_t bankWord = u16(at + 22);
    if (bankWord == 128) {
      sawDrumBank = true;
      if (preset == 0) {
        sawDrumProgram0 = true;
        drumBagNdx = u16(at + 24);
      }
    }
  }
  check(sawDrumBank, "the SF2 has a preset on bank 128, which is where a MIDI player looks for drums");
  check(sawDrumProgram0, "and it is program 0, the drum kit");

  // THE KEY RANGE IS THE WHOLE POINT: the drum preset's zone must name ONE note -- 35, the kick --
  // rather than the default full range. Generators are (oper, amount) pairs, 4 bytes each.
  bool sawKeyRangeForKick = false;
  bool sawDrumInstrumentGen = false;
  for (std::size_t g = pgen + drumBagNdx * 4; g + 4 <= bytes.size(); g += 4) {
    const std::uint16_t oper = u16(g);
    if (oper != 43 && oper != 41) break;  // the zone ended or a later zone began
    if (oper == 43) {
      const std::uint16_t range = u16(g + 2);
      if (range == ((35 << 8) | 35)) sawKeyRangeForKick = true;
    }
    if (oper == 41) sawDrumInstrumentGen = true;
  }
  check(sawKeyRangeForKick,
        "the drum zone is pinned to key 35, so note 35 IS the kick and other keys do not transpose it");
  check(sawDrumInstrumentGen, "and that zone names the instrument to play for it");
  const std::string bytesStr(bytes.begin(), bytes.end());
  check(bytesStr.find("sm24") != std::string::npos,
        "the SF2 includes the sm24 sub-chunk required by Sonar / VSTSynthFont");

  std::printf("  sf2 drum bank: bank128=%d program0=%d keyRange35=%d instrumentGen=%d (%zu bytes)\n",
              sawDrumBank ? 1 : 0, sawDrumProgram0 ? 1 : 0, sawKeyRangeForKick ? 1 : 0,
              sawDrumInstrumentGen ? 1 : 0, bytes.size());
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

  // The chord is split across one track per sounding voice. The import used to keep a floor of
  // sixteen tracks (one per MIDI channel) whether or not they carried anything; docs/143 trims
  // empty tracks away entirely, so three voices are exactly three tracks.
  check(imported.tracks.size() >= 3, "additional tracks allocated for chord voices");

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

// A DRUM PART MUST LEAVE AS A DRUM PART.
//
// The user's report: "instead of choosing 128: Standard Drum Kit / Percussion you chose the note
// numbers that the drums are assigned to, which is not a bad thing.. it's just not supported right
// now ... we really do need to support bank numbers and drum note numbers if they are to play in an
// assigned drum kit".
//
// What was wrong is that General MIDI says a kit lives on channel 10 and is keyed by NOTE. A drum
// track exported on channel 3 with the track's own pitch exports as a melodic instrument playing
// those pitches -- the kit never appears, and the assigned note (35 kick, 49 crash) was written
// nowhere at all, because the note byte came from `e.key`. This asserts the three bytes that decide
// it, read out of the FILE rather than out of the model:
//
//   * the NOTE is the assigned kit piece (35 for `kick`), not the AKAO key the track carried;
//   * the CHANNEL is 10 (status nibble 9), so a GM player routes it to a kit;
//   * the program change on that channel is a KIT (0), not the note number 35 -- writing 35 there
//     would select Fretless Bass on the one channel that expects percussion.
void testDrumInstrumentExportsToChannelTen() {
  using namespace akseq::codec::akao;
  using namespace akseq::config;
  using namespace akseq::midi;

  InstrumentNames names;
  InstrumentModel model = modelFromBank(10, names);
  // Program 3 is the kick; program 4 is a melodic instrument, so the export has to split them.
  if (Instrument* kick = const_cast<Instrument*>(model.instrumentForProgram(3))) {
    kick->name = "kick";
    kick->kind = InstrumentKind::Drum;
    kick->drumNote = 35;          // Acoustic Bass Drum
    kick->generalMidiPatch = 128; // the project's "percussion" marker, NOT a program
    kick->generalMidiBank = 0;
  }
  if (Instrument* lead = const_cast<Instrument*>(model.instrumentForProgram(4))) {
    lead->name = "Lead";
    lead->generalMidiPatch = 81;
  }

  Sequence seq;
  seq.ppqn = kPpqn;
  seq.tracks.resize(2);

  // A DRUM TRACK: program change to the kit, then two notes whose keys are the AKAO drum keys, which
  // mean nothing as pitches -- the point is that they do NOT come out as those pitches.
  for (int t = 0; t < 2; ++t) {
    Event pc;
    pc.tick = 0;
    pc.category = Category::Control;
    pc.opcode = 0xA1;
    pc.operand = t == 0 ? 3 : 4;
    pc.raw[0] = static_cast<std::uint8_t>(t == 0 ? 3 : 4);
    seq.tracks[static_cast<std::size_t>(t)].events.push_back(pc);

    Event n;
    n.tick = 12 + t * 24;
    n.category = Category::Note;
    n.key = t == 0 ? 24 : 67;  // the drum key 24, and a real pitch G4 for the melodic track
    n.duration = 12;
    n.opcode = static_cast<std::uint8_t>((n.key % 12) * 11);
    seq.tracks[static_cast<std::size_t>(t)].events.push_back(n);
  }

  const std::string tmpMidi = "test_drums.mid";
  std::string err;
  check(exportMidi(tmpMidi, seq, model, nullptr, &err), "drum export succeeded");

  // THE STREAM IS CLOSED BEFORE THE FILE IS REMOVED, and that is a real defect this test found in
  // itself rather than a style point: `std::filesystem::remove` on a file this process still holds
  // open THROWS on Windows ("The process cannot access the file because it is being used by another
  // process"), and `main` had no handler, so the whole binary died with 0xC0000409 after every check
  // had passed -- which reads exactly like a crash in the code under test. The ordinary fixes are
  // both wrong here: closing it explicitly and then forgetting means the next read reopens it, and
  // leaving it open makes the cleanup throw. Scoping it is the one that cannot be got wrong.
  std::vector<char> raw;
  bool opened = false;
  {
    std::ifstream in(tmpMidi, std::ios::binary);
    opened = in.good();
    if (in) {
      in.seekg(0, std::ios::end);
      const std::streamoff size = in.tellg();
      in.seekg(0, std::ios::beg);
      if (size > 0) raw.resize(static_cast<std::size_t>(size));
      in.read(raw.data(), static_cast<std::streamsize>(raw.size()));
    }
  }
  check(opened, "drum export wrote a file that opens");
  const std::string bytes(raw.begin(), raw.end());
  check(!bytes.empty(), "drum export wrote a non-empty file");

  // A minimal scan for the events that matter. Running status is not used by this writer, so a note
  // on is the two bytes `9c nn` with a nonzero velocity.
  bool sawDrumNote35 = false;
  bool sawDrumKey24 = false;
  bool sawKitProgramChange = false;
  bool sawNoteAsFretlessProgram = false;
  bool sawMelodicNote67 = false;
  std::size_t channelTenNoteOns = 0;
  for (std::size_t i = 0; i + 2 < bytes.size(); ++i) {
    const auto status = static_cast<std::uint8_t>(bytes[i]);
    const auto d1 = static_cast<std::uint8_t>(bytes[i + 1]);
    const auto d2 = static_cast<std::uint8_t>(bytes[i + 2]);
    if (status == 0x99 && d2 != 0) {  // note on, channel 10
      ++channelTenNoteOns;
      if (d1 == 35) sawDrumNote35 = true;
      if (d1 == 24) sawDrumKey24 = true;
    }
    if (status == 0xC9) {  // program change, channel 10
      if (d1 == 0) sawKitProgramChange = true;
      if (d1 == 35) sawNoteAsFretlessProgram = true;
    }
    if (status == 0x90 && d2 != 0 && d1 == 67) sawMelodicNote67 = true;
  }
  std::printf("  drum export: ch10 noteOns=%zu kitPc=%d note35=%d key24Leaked=%d\n",
              channelTenNoteOns, sawKitProgramChange ? 1 : 0, sawDrumNote35 ? 1 : 0,
              sawDrumKey24 ? 1 : 0);

  check(channelTenNoteOns == 1, "exactly one note leaves on channel 10 (the drum track)");
  check(sawDrumNote35, "the drum note is the ASSIGNED kit piece (35 Acoustic Bass Drum)");
  check(!sawDrumKey24, "the AKAO drum key 24 is NOT exported as the pitch C1");
  check(sawKitProgramChange, "channel 10 gets a KIT program change, so a GM player picks a drum kit");
  check(!sawNoteAsFretlessProgram,
        "the kit piece number is NOT written as a program (35 would be Fretless Bass)");
  check(sawMelodicNote67, "the melodic track still exports its own pitch, on its own channel");
  fs::remove(tmpMidi);
}

void testSf2OutOfRangeModelSampleResolvesToPlayerTruth() {
  // THE WRAP THAT ALIASED EVERY PRESET. A model whose instrument rows reference sample ids the bank does
  // not hold (in the app this happens when a catalogue overlay describes another game's bank, or a
  // document's model outlives its bank) used to be "handled" by `% samples.size()` — every such preset
  // silently landed on row (id mod count), which is how one export came to cycle the same handful of
  // waveforms ("everything's playing the same sounds"). The law now: the BANK's own resolution
  // (`articulationForProgram` — what the Player sounds for that program) wins, and the model row's id is
  // taken only in range. This pins it with a bank where the two answers DIFFER: program 40 resolves
  // through the bank's programMap to articulation 2, while the old wrap would hand back 40 % 7 = 5.
  using namespace akseq::play;
  using namespace akseq::config;
  using namespace akseq::sf2;

  AkaoBank bank;
  bank.spuDest = 0x1000;
  bank.samples.resize(7 * 16, 0);
  for (std::size_t i = 0; i < 7; ++i) {
    bank.samples[i * 16 + 1] = 0x01;  // each one-block row ends with the END flag
    AkaoArticulation art;
    art.spuStart = 0x1000 + static_cast<std::uint32_t>(i * 16);
    art.spuLoop = art.spuStart;
    art.unityKey = 60;
    art.fineTuneCents = 0;
    bank.articulations.push_back(art);
  }
  bank.programMap.assign(64, -1);
  bank.programMap[40] = 2;

  InstrumentNames names;
  for (int i = 0; i < 7; ++i) names.set(i, "s" + std::to_string(i));
  InstrumentModel model = modelFromBank(7, names, 128);
  if (Instrument* rogue = const_cast<Instrument*>(model.instrumentForProgram(40))) {
    rogue->name = "Rogue";
    rogue->generalMidiPatch = 40;  // the preset lands at (bank 0, program 40)
    rogue->samples = {40};         // OUT OF RANGE: the bank holds 0..6
  }

  const std::string tmpSf2 = "test_rogue.sf2";
  std::string err;
  check(exportSf2(tmpSf2, bank, model, &err), "SF2 with an out-of-range model id exports");

  std::ifstream in(tmpSf2, std::ios::binary);
  std::vector<char> raw((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
  in.close();
  check(raw.size() > 12, "the SF2 has content");

  auto u16 = [&raw](std::size_t at) -> int {
    return static_cast<std::uint8_t>(raw[at]) | (static_cast<std::uint8_t>(raw[at + 1]) << 8);
  };
  auto u32 = [&raw](std::size_t at) -> std::uint32_t {
    return static_cast<std::uint32_t>(static_cast<std::uint8_t>(raw[at])) |
           (static_cast<std::uint32_t>(static_cast<std::uint8_t>(raw[at + 1])) << 8) |
           (static_cast<std::uint32_t>(static_cast<std::uint8_t>(raw[at + 2])) << 16) |
           (static_cast<std::uint32_t>(static_cast<std::uint8_t>(raw[at + 3])) << 24);
  };

  // RIFF walk to pdta, then each sub-chunk by (offset, size). Reading the file rather than trusting the
  // writer's intentions is what lets this check fail when the wiring is wrong.
  std::map<std::string, std::size_t> off;
  std::map<std::string, std::uint32_t> siz;
  {
    const std::size_t end = std::min(raw.size(), 8u + static_cast<std::size_t>(u32(4)));
    std::size_t pos = 12;
    while (pos + 8 <= end) {
      const std::string tag(&raw[pos], 4);
      const std::uint32_t size = u32(pos + 4);
      if (tag == "LIST") {
        const std::string ltype(&raw[pos + 8], 4);
        if (ltype == "pdta") {
          std::size_t p = pos + 12;
          const std::size_t lend = std::min(raw.size(), pos + 8 + static_cast<std::size_t>(size));
          while (p + 8 <= lend) {
            const std::string ctag(&raw[p], 4);
            const std::uint32_t csize = u32(p + 4);
            off[ctag] = p + 8;
            siz[ctag] = csize;
            p += 8 + csize + (csize & 1);
          }
        }
      }
      pos += 8 + size + (size & 1);
    }
  }
  check(off.count("phdr") && off.count("pbag") && off.count("pgen") && off.count("inst") &&
              off.count("ibag") && off.count("igen"),
        "the SF2 carries the pdta chunks");

  int sampleOfPreset40 = -1;
  const std::size_t phdr = off["phdr"], pbag = off["pbag"], pgen = off["pgen"];
  const std::size_t inst = off["inst"], ibag = off["ibag"], igen = off["igen"];
  const std::size_t presetCount = siz["phdr"] / 38;
  for (std::size_t i = 0; i + 1 < presetCount; ++i) {
    const std::size_t base = phdr + i * 38;
    if (u16(base + 20) != 40 || u16(base + 22) != 0) continue;  // program 40, bank 0
    const int bagNdx = u16(base + 24);
    const int genNdx = u16(pbag + static_cast<std::size_t>(bagNdx) * 4);
    const int instNdx = u16(pgen + static_cast<std::size_t>(genNdx) * 4 + 2);
    const int instBag = u16(inst + static_cast<std::size_t>(instNdx) * 22 + 20);
    const int zoneFirstGen = u16(ibag + static_cast<std::size_t>(instBag) * 4);
    const int zoneEndGen = u16(ibag + (static_cast<std::size_t>(instBag) + 1) * 4);
    for (int g = zoneFirstGen; g < zoneEndGen; ++g) {
      if (u16(igen + static_cast<std::size_t>(g) * 4) == 53) {  // sampleID, the zone's last generator
        sampleOfPreset40 = u16(igen + static_cast<std::size_t>(g) * 4 + 2);
      }
    }
    break;
  }
  check(sampleOfPreset40 == 2, "preset (0,40) resolves to the bank's articulation 2 (the Player's "
                               "truth), got " + std::to_string(sampleOfPreset40) + " — the old wrap "
                               "returned 5");
  fs::remove(tmpSf2);
}

void testFf7BattleThemeMidiAndSf2() {
#if defined(AKSEQ_FF7PSF_DIR) && defined(AKSEQ_SOURCE_DIR)
  const fs::path minipsfPath = fs::path(AKSEQ_FF7PSF_DIR) / "110 Fighting.minipsf";
  const fs::path jsonPath = fs::path(AKSEQ_SOURCE_DIR) / "library" / "banks" / "ff7.instruments.json";
  if (!fs::exists(minipsfPath) || !fs::exists(jsonPath)) {
    std::printf("  ff7 battle theme test skipped (fixture missing)\n");
    return;
  }

  auto chain = akseq::psf::loadChain(minipsfPath);
  check(chain.ok(), "loadChain(110 Fighting.minipsf)");
  if (!chain.ok()) return;
  auto flat = akseq::psf::flatten(chain.value);
  check(flat.ok(), "flatten(110 Fighting.minipsf)");
  if (!flat.ok()) return;
  auto decoded = akseq::codec::akao::decode(flat.value.image, flat.value.loadVma);
  check(decoded.ok(), "decode(110 Fighting)");
  if (!decoded.ok()) return;
  auto bankOpt = akseq::play::AkaoBank::find(flat.value.image);
  check(bankOpt.has_value(), "AkaoBank::find(110 Fighting)");
  if (!bankOpt.has_value()) return;

  const auto& seq = decoded.value;
  const auto& bank = *bankOpt;

  akseq::config::InstrumentNames emptyNames;
  auto model = akseq::config::modelFromBank(bank.articulations.size(), emptyNames);
  {
    std::ifstream in(jsonPath, std::ios::binary);
    const std::string jsonText((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    std::string jsonErr;
    check(akseq::config::loadInstrumentJson(jsonText, model, &jsonErr), "load ff7.instruments.json");
  }

  // 1. Export SF2 and verify real-world SoundFont invariants.
  const fs::path tmpSf2 = "akseq_test_ff7_fighting.sf2";
  std::string sf2Err;
  const bool sf2Ok = akseq::sf2::exportSf2(tmpSf2.string(), bank, model, &sf2Err);
  if (!sf2Ok) std::printf("  sf2Err=%s path=%s\n", sf2Err.c_str(), tmpSf2.string().c_str());
  check(sf2Ok, "exportSf2(FF7 110 Fighting)");

  {
    std::ifstream in(tmpSf2, std::ios::binary);
    std::vector<std::uint8_t> bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    check(bytes.size() > 100000, "FF7 sf2 is non-trivial");

    auto findChunk = [&](const char tag[4], std::size_t& outOffset, std::uint32_t& outSize) -> bool {
      for (std::size_t i = 0; i + 8 <= bytes.size(); ++i) {
        if (bytes[i] == static_cast<std::uint8_t>(tag[0]) &&
            bytes[i + 1] == static_cast<std::uint8_t>(tag[1]) &&
            bytes[i + 2] == static_cast<std::uint8_t>(tag[2]) &&
            bytes[i + 3] == static_cast<std::uint8_t>(tag[3])) {
          outSize = static_cast<std::uint32_t>(bytes[i + 4]) |
                    (static_cast<std::uint32_t>(bytes[i + 5]) << 8) |
                    (static_cast<std::uint32_t>(bytes[i + 6]) << 16) |
                    (static_cast<std::uint32_t>(bytes[i + 7]) << 24);
          outOffset = i + 8;
          return outOffset + outSize <= bytes.size();
        }
      }
      return false;
    };

    auto u16At = [&](std::size_t p) -> std::uint16_t {
      return static_cast<std::uint16_t>(bytes[p]) | (static_cast<std::uint16_t>(bytes[p + 1]) << 8);
    };

    std::size_t smplOff = 0, sm24Off = 0, shdrOff = 0, phdrOff = 0, pbagOff = 0, pgenOff = 0;
    std::size_t instOff = 0, ibagOff = 0, igenOff = 0;
    std::uint32_t smplSz = 0, sm24Sz = 0, shdrSz = 0, phdrSz = 0, pbagSz = 0, pgenSz = 0;
    std::uint32_t instSz = 0, ibagSz = 0, igenSz = 0;

    check(findChunk("smpl", smplOff, smplSz), "FF7 sf2 has smpl");
    check(findChunk("sm24", sm24Off, sm24Sz), "FF7 sf2 has sm24 (VSTSynthFont/Sonar requirement)");
    check(sm24Sz == smplSz / 2, "FF7 sf2 sm24 size == smpl size / 2");

    check(findChunk("shdr", shdrOff, shdrSz), "FF7 sf2 has shdr");
    const std::size_t shdrCount = shdrSz / 46;
    bool allPitchCorrZero = true;
    for (std::size_t s = 0; s + 1 < shdrCount; ++s) {
      if (bytes[shdrOff + s * 46 + 41] != 0) allPitchCorrZero = false;
    }
    check(allPitchCorrZero, "FF7 sf2 chPitchCorrection == 0 (no 2x detune)");

    check(findChunk("phdr", phdrOff, phdrSz) && findChunk("pbag", pbagOff, pbagSz) &&
              findChunk("pgen", pgenOff, pgenSz) && findChunk("inst", instOff, instSz) &&
              findChunk("ibag", ibagOff, ibagSz) && findChunk("igen", igenOff, igenSz),
          "FF7 sf2 has all pdta subchunks");

    bool sawReleaseGen = false;
    bool sawAttackOrDecayGen = false;
    std::vector<int> instFirstBag;
    for (std::size_t ii = 0; ii + 22 <= instSz; ii += 22) {
      instFirstBag.push_back(u16At(instOff + ii + 20));
    }
    std::vector<int> instBagFirstGen;
    for (std::size_t bi = 0; bi + 4 <= ibagSz; bi += 4) {
      instBagFirstGen.push_back(u16At(ibagOff + bi));
    }
    for (std::size_t gi = 0; gi + 4 <= igenSz; gi += 4) {
      const std::uint16_t op = u16At(igenOff + gi);
      if (op == 38) sawReleaseGen = true;
      if (op == 34 || op == 36) sawAttackOrDecayGen = true;
    }
    check(sawReleaseGen, "FF7 sf2 emits releaseVolEnv (gen 38)");
    check(sawAttackOrDecayGen, "FF7 sf2 emits attack/decay envelope generators (gen 34/36)");

    std::set<int> drumPresets;
    std::map<std::pair<int, int>, int> drumKeyCountPerPreset;
    bool allDrumRootsMatchKey = true;
    const std::size_t phdrCount = phdrSz / 38;
    for (std::size_t pi = 0; pi + 1 < phdrCount; ++pi) {
      const std::uint16_t preset = u16At(phdrOff + pi * 38 + 20);
      const std::uint16_t bankNum = u16At(phdrOff + pi * 38 + 22);
      if (bankNum != 128) continue;
      drumPresets.insert(preset);
      const std::uint16_t bagStart = u16At(phdrOff + pi * 38 + 24);
      const std::uint16_t bagEnd = u16At(phdrOff + (pi + 1) * 38 + 24);
      for (std::uint16_t b = bagStart; b < bagEnd; ++b) {
        const std::uint16_t gStart = u16At(pbagOff + b * 4);
        const std::uint16_t gEnd = u16At(pbagOff + (b + 1) * 4);
        int keyNote = -1;
        int instIndex = -1;
        for (std::uint16_t g = gStart; g < gEnd; ++g) {
          const std::uint16_t op = u16At(pgenOff + g * 4);
          const std::uint16_t amt = u16At(pgenOff + g * 4 + 2);
          if (op == 43) keyNote = amt & 0xFF;
          if (op == 41) instIndex = amt;
        }
        if (keyNote >= 0) {
          drumKeyCountPerPreset[{preset, keyNote}]++;
        }
        if (keyNote >= 0 && instIndex >= 0 && static_cast<std::size_t>(instIndex + 1) < instFirstBag.size()) {
          const int ib = instFirstBag[instIndex];
          const int igStart = instBagFirstGen[ib];
          const int igEnd = instBagFirstGen[ib + 1];
          int rootKey = -1;
          for (int ig = igStart; ig < igEnd; ++ig) {
            if (u16At(igenOff + ig * 4) == 58) {
              rootKey = u16At(igenOff + ig * 4 + 2);
            }
          }
          if (rootKey != keyNote) allDrumRootsMatchKey = false;
        }
      }
    }
    check(drumPresets.count(0) == 1 && drumPresets.count(1) == 1,
          "FF7 sf2 splits colliding drum keys across bank 128 presets 0 and 1+");
    bool noDrumKeyCollisionInAnyPreset = true;
    for (const auto& [pk, cnt] : drumKeyCountPerPreset) {
      if (cnt != 1) noDrumKeyCollisionInAnyPreset = false;
    }
    check(noDrumKeyCollisionInAnyPreset, "FF7 sf2 has zero keyRange collisions inside any bank 128 kit preset");
    check(allDrumRootsMatchKey, "FF7 sf2 drum zone overridingRootKey == keyRange note (never pitched at 72)");
  }
  fs::remove(tmpSf2);

  // 2. Export MIDI and verify loop unrolling, mixed track splitting, and CCs.
  const fs::path tmpMidi = "akseq_test_ff7_fighting.mid";
  std::string midiErr;
  const bool midiOk = akseq::midi::exportMidi(tmpMidi.string(), seq, model, nullptr, &midiErr);
  if (!midiOk) std::printf("  midiErr=%s path=%s\n", midiErr.c_str(), tmpMidi.string().c_str());
  check(midiOk, "exportMidi(FF7 110 Fighting)");

  const auto expanded = akseq::play::buildExpandedTimeline(seq);
  std::uint32_t expectedMaxTick = 0;
  for (const auto& et : expanded.tracks) {
    if (!et.events.empty() && et.events.back().tick > 0) {
      expectedMaxTick = std::max(expectedMaxTick, static_cast<std::uint32_t>(et.events.back().tick));
    }
  }

  {
    std::ifstream in(tmpMidi, std::ios::binary);
    std::vector<std::uint8_t> bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    check(bytes.size() > 1000, "FF7 MIDI is non-trivial");

    auto be32 = [&](std::size_t p) -> std::uint32_t {
      return (static_cast<std::uint32_t>(bytes[p]) << 24) |
             (static_cast<std::uint32_t>(bytes[p + 1]) << 16) |
             (static_cast<std::uint32_t>(bytes[p + 2]) << 8) |
             static_cast<std::uint32_t>(bytes[p + 3]);
    };
    auto readVarLen = [&](std::size_t& p, std::size_t end) -> std::uint32_t {
      std::uint32_t val = 0;
      while (p < end) {
        const std::uint8_t b = bytes[p++];
        val = (val << 7) | (b & 0x7F);
        if ((b & 0x80) == 0) break;
      }
      return val;
    };

    std::uint32_t maxMidiTick = 0;
    int ch10Notes = 0;
    int melodicNotes = 0;
    bool sawCc11Expr = false;
    bool sawCc1Mod = false;
    bool sawCc68Legato = false;
    std::set<int> non10Programs;

    std::size_t pos = 14;  // past MThd
    while (pos + 8 <= bytes.size()) {
      const std::uint32_t trkLen = be32(pos + 4);
      const std::size_t trkEnd = std::min(bytes.size(), pos + 8 + trkLen);
      std::size_t p = pos + 8;
      std::uint32_t tick = 0;
      std::uint8_t runningStatus = 0;
      while (p < trkEnd) {
        tick += readVarLen(p, trkEnd);
        if (tick > maxMidiTick) maxMidiTick = tick;
        if (p >= trkEnd) break;
        std::uint8_t status = bytes[p];
        if (status < 0x80) {
          status = runningStatus;
        } else {
          ++p;
          if (status < 0xF0) runningStatus = status;
        }
        if (status == 0xFF) {
          if (p < trkEnd) ++p;  // meta type
          const std::uint32_t len = readVarLen(p, trkEnd);
          p += len;
        } else if (status == 0xF0 || status == 0xF7) {
          const std::uint32_t len = readVarLen(p, trkEnd);
          p += len;
        } else {
          const std::uint8_t hi = status & 0xF0;
          const std::uint8_t ch = status & 0x0F;
          if (hi == 0xC0 || hi == 0xD0) {
            const std::uint8_t d1 = p < trkEnd ? bytes[p++] : 0;
            if (hi == 0xC0 && ch != 9) non10Programs.insert(d1);
          } else {
            const std::uint8_t d1 = p < trkEnd ? bytes[p++] : 0;
            const std::uint8_t d2 = p < trkEnd ? bytes[p++] : 0;
            if (hi == 0x90 && d2 > 0) {
              if (ch == 9) ++ch10Notes;
              else ++melodicNotes;
            } else if (hi == 0xB0) {
              if (d1 == 11) sawCc11Expr = true;
              if (d1 == 1) sawCc1Mod = true;
              if (d1 == 68) sawCc68Legato = true;
            }
          }
        }
      }
      pos = trkEnd;
    }

    std::printf("  FF7 110 Fighting: maxMidiTick=%u (expanded=%u) ch10=%d melodic=%d\n",
                maxMidiTick, expectedMaxTick, ch10Notes, melodicNotes);
    check(maxMidiTick > 1000 && maxMidiTick + 48 >= expectedMaxTick,
          "FF7 MIDI unrolls 0xC8/0xC9 loops to full expanded timeline length");
    check(ch10Notes > 50, "FF7 MIDI sends drum hits to ch 10");
    check(melodicNotes > 500, "FF7 MIDI preserves melodic notes");
    check(non10Programs.count(73) == 1 && non10Programs.count(48) == 1,
          "FF7 MIDI splits mixed drum+melodic tracks so flute (73) and strings (48) reach melodic channels");
    check(sawCc11Expr, "FF7 MIDI emits CC 11 Expression (0xA8/0xA9)");
    check(sawCc1Mod, "FF7 MIDI emits CC 1 Modulation (0xB5/0xB6)");
    check(sawCc68Legato, "FF7 MIDI emits CC 68 Legato (0xCC/0xCD)");
  }
  fs::remove(tmpMidi);
#endif
}

void testMidiPitchBendAndPitchAudit() {
  using namespace akseq::codec::akao;
  using namespace akseq::config;
  using namespace akseq::midi;
  using namespace akseq::play;

  // Helper to read LE 16/32 from a byte buffer.
  auto le16 = [](const std::vector<std::uint8_t>& b, std::size_t p) -> std::uint16_t {
    return static_cast<std::uint16_t>(b[p] | (b[p + 1] << 8));
  };
  auto le32 = [](const std::vector<std::uint8_t>& b, std::size_t p) -> std::uint32_t {
    return static_cast<std::uint32_t>(b[p]) |
           (static_cast<std::uint32_t>(b[p + 1]) << 8) |
           (static_cast<std::uint32_t>(b[p + 2]) << 16) |
           (static_cast<std::uint32_t>(b[p + 3]) << 24);
  };
  auto be32 = [](const std::vector<std::uint8_t>& b, std::size_t p) -> std::uint32_t {
    return (static_cast<std::uint32_t>(b[p]) << 24) |
           (static_cast<std::uint32_t>(b[p + 1]) << 16) |
           (static_cast<std::uint32_t>(b[p + 2]) << 8) |
           static_cast<std::uint32_t>(b[p + 3]);
  };

  // Parse SF2 bank128 drum preset root-tuning shift (in cents at gmNote) per (kitPreset, gmNote).
  auto readDrumZoneCents = [&](const std::vector<std::uint8_t>& sf2) {
    struct ZoneCents {
      int overridingRoot = -1;
      int coarseTune = 0;
      int fineTune = 0;
    };
    std::map<std::pair<int, int>, int> result;  // (kitPreset, gmNote) -> effective cents at gmNote
    std::size_t pdtaStart = 0, pdtaEnd = 0;
    for (std::size_t p = 12; p + 8 <= sf2.size();) {
      const std::uint32_t sz = le32(sf2, p + 4);
      if (std::memcmp(&sf2[p], "LIST", 4) == 0 && p + 12 <= sf2.size() &&
          std::memcmp(&sf2[p + 8], "pdta", 4) == 0) {
        pdtaStart = p + 12;
        pdtaEnd = std::min(sf2.size(), p + 8 + sz);
        break;
      }
      p += 8 + sz + (sz & 1);
    }
    auto findSub = [&](const char tag[4]) -> std::pair<std::size_t, std::size_t> {
      for (std::size_t p = pdtaStart; p + 8 <= pdtaEnd;) {
        const std::uint32_t sz = le32(sf2, p + 4);
        if (std::memcmp(&sf2[p], tag, 4) == 0) return {p + 8, p + 8 + sz};
        p += 8 + sz + (sz & 1);
      }
      return {0, 0};
    };
    const auto [phS, phE] = findSub("phdr");
    const auto [pbS, pbE] = findSub("pbag");
    const auto [pgS, pgE] = findSub("pgen");
    const auto [inS, inE] = findSub("inst");
    const auto [ibS, ibE] = findSub("ibag");
    const auto [igS, igE] = findSub("igen");
    if (phS == 0 || pbS == 0 || pgS == 0 || inS == 0 || ibS == 0 || igS == 0) return result;

    const std::size_t nPhdr = (phE - phS) / 38;
    const std::size_t nPbag = (pbE - pbS) / 4;
    const std::size_t nInst = (inE - inS) / 22;
    const std::size_t nIbag = (ibE - ibS) / 4;
    for (std::size_t pi = 0; pi + 1 < nPhdr; ++pi) {
      const std::uint16_t preset = le16(sf2, phS + pi * 38 + 20);
      const std::uint16_t bankNum = le16(sf2, phS + pi * 38 + 22);
      if (bankNum != 128) continue;
      const std::uint16_t bagLo = le16(sf2, phS + pi * 38 + 24);
      const std::uint16_t bagHi = le16(sf2, phS + (pi + 1) * 38 + 24);
      for (std::size_t bi = bagLo; bi < bagHi && bi + 1 < nPbag; ++bi) {
        const std::uint16_t gLo = le16(sf2, pbS + bi * 4);
        const std::uint16_t gHi = le16(sf2, pbS + (bi + 1) * 4);
        int keyLo = 0, keyHi = 127, instId = -1;
        for (std::size_t gi = gLo; gi < gHi; ++gi) {
          const std::uint16_t op = le16(sf2, pgS + gi * 4);
          const std::uint16_t amt = le16(sf2, pgS + gi * 4 + 2);
          if (op == 43) { keyLo = amt & 0xFF; keyHi = (amt >> 8) & 0xFF; }
          if (op == 41) { instId = amt; }
        }
        if (instId < 0 || static_cast<std::size_t>(instId + 1) >= nInst || keyLo != keyHi) continue;
        const std::uint16_t ibLo = le16(sf2, inS + static_cast<std::size_t>(instId) * 22 + 20);
        const std::uint16_t ibHi = le16(sf2, inS + static_cast<std::size_t>(instId + 1) * 22 + 20);
        for (std::size_t ibi = ibLo; ibi < ibHi && ibi + 1 < nIbag; ++ibi) {
          const std::uint16_t igLo = le16(sf2, ibS + ibi * 4);
          const std::uint16_t igHi = le16(sf2, ibS + (ibi + 1) * 4);
          ZoneCents zc;
          for (std::size_t igi = igLo; igi < igHi; ++igi) {
            const std::uint16_t op = le16(sf2, igS + igi * 4);
            const std::int16_t amt = static_cast<std::int16_t>(le16(sf2, igS + igi * 4 + 2));
            if (op == 58) zc.overridingRoot = amt;
            else if (op == 51) zc.coarseTune = amt;
            else if (op == 52) zc.fineTune = amt;
          }
          if (zc.overridingRoot >= 0) {
            const int effCents = (keyLo - zc.overridingRoot) * 100 + zc.coarseTune * 100 + zc.fineTune;
            result[{static_cast<int>(preset), keyLo}] = effCents;
          }
        }
      }
    }
    return result;
  };

  // 1. Synthetic unit checks for 0xA4 reset across notes/drums/end + drum key inference & clamping.
  {
    InstrumentNames names;
    InstrumentModel model = modelFromBank(3, names);
    if (auto* mel = const_cast<Instrument*>(model.instrumentForProgram(0))) {
      mel->name = "Lead";
      mel->kind = InstrumentKind::Melodic;
    }
    if (auto* drm = const_cast<Instrument*>(model.instrumentForProgram(1))) {
      drm->name = "Ocym2";
      drm->kind = InstrumentKind::Drum;
      drm->drumNote = 46;
      drm->generalMidiPatch = 128;
    }
    if (auto* drmHi = const_cast<Instrument*>(model.instrumentForProgram(2))) {
      drmHi->name = "HighClamp";
      drmHi->kind = InstrumentKind::Drum;
      drmHi->drumNote = 80;
      drmHi->generalMidiPatch = 128;
    }

    AkaoBank bank;
    bank.spuDest = 0x1000;
    bank.samples.resize(48, 0);
    bank.samples[1] = 0x01;
    bank.samples[17] = 0x01;
    bank.samples[33] = 0x01;
    bank.articulations.resize(3);
    for (int i = 0; i < 3; ++i) {
      auto& art = bank.articulations[i];
      art.spuStart = static_cast<std::uint32_t>(0x1000 + i * 16);
      art.spuLoop = art.spuStart;
      art.unityKey = i == 0 ? 60 : (i == 1 ? 51 : 90);
      art.fineTuneCents = i == 1 ? 99 : 0;
      art.drumUnityKey = -1;
    }

    Sequence seq;
    seq.ppqn = kPpqn;
    seq.tracks.resize(1);
    auto pushEv = [&](std::int32_t tick, Category cat, std::uint8_t op, int operand,
                      std::uint8_t r0, std::uint8_t r1, int key = -1, std::int32_t dur = 0) {
      Event e;
      e.tick = tick;
      e.category = cat;
      e.opcode = op;
      e.operand = operand;
      e.raw[0] = r0;
      e.raw[1] = r1;
      e.key = key;
      e.duration = dur;
      seq.tracks[0].events.push_back(e);
    };
    pushEv(0, Category::Control, 0xA1, 0, 0, 0);
    pushEv(0, Category::Note, 0, 0, 0, 0, 60, 24);
    pushEv(12, Category::Control, 0xA4, 0, 12, 4);      // +4 semitones slide during note 1
    pushEv(48, Category::Note, 0, 0, 0, 0, 62, 24);     // MUST reset PB back to 0 before note 2
    pushEv(72, Category::Control, 0xA1, 1, 1, 0);       // switch to drum
    pushEv(72, Category::Note, 0, 0, 0, 0, 35, 12);     // drum at AKAO key 35 -> GM 46
    pushEv(76, Category::Control, 0xA4, 0, 8, 7);       // ignored on drum
    pushEv(96, Category::Note, 0, 0, 0, 0, 35, 12);     // drum note 2
    pushEv(120, Category::Control, 0xA1, 0, 0, 0);      // back to melodic
    pushEv(120, Category::Note, 0, 0, 0, 0, 64, 24);    // MUST have PB=0
    pushEv(126, Category::Control, 0xA4, 0, 12, 5);     // ends bent -> must reset at end of track
    pushEv(144, Category::Control, 0xA1, 2, 2, 0);      // HighClamp drum (unity=90, seqKey=30, gm=80 -> root=140 clamped 127, coarse=-13)
    pushEv(144, Category::Note, 0, 0, 0, 0, 30, 12);
    seq.tracks[0].reachedEnd = true;

    const fs::path tmpMid = "test_pb_reset_synth.mid";
    const fs::path tmpSf2 = "test_drum_key_synth.sf2";
    std::string err;
    check(exportMidi(tmpMid.string(), seq, model, nullptr, &err), "synthetic PB reset MIDI export");
    check(akseq::sf2::exportSf2(tmpSf2.string(), bank, model, &seq, &err),
          "synthetic drum key inference SF2 export");

    {
      std::ifstream in(tmpMid, std::ios::binary);
      const std::vector<std::uint8_t> b((std::istreambuf_iterator<char>(in)),
                                        std::istreambuf_iterator<char>());
      std::size_t pos = 14;
      int curPb = 0;
      int noteOnNonZeroPb = 0;
      int drumTrackPbEvents = 0;
      while (pos + 8 <= b.size()) {
        const std::uint32_t tlen = be32(b, pos + 4);
        const std::size_t end = std::min(b.size(), pos + 8 + tlen);
        std::size_t p = pos + 8;
        std::uint8_t rs = 0;
        std::uint32_t tick = 0;
        while (p < end) {
          std::uint32_t d = 0;
          while (p < end) { std::uint8_t x = b[p++]; d = (d << 7) | (x & 0x7F); if (!(x & 0x80)) break; }
          tick += d;
          if (p >= end) break;
          std::uint8_t st = b[p];
          if (st < 0x80) st = rs;
          else { ++p; if (st < 0xF0) rs = st; }
          if (st == 0xFF) { ++p; std::uint32_t ln=0; while(p<end){std::uint8_t x=b[p++];ln=(ln<<7)|(x&0x7F);if(!(x&0x80))break;} p+=ln; }
          else if (st == 0xF0 || st == 0xF7) { std::uint32_t ln=0; while(p<end){std::uint8_t x=b[p++];ln=(ln<<7)|(x&0x7F);if(!(x&0x80))break;} p+=ln; }
          else if ((st & 0xF0) == 0xC0 || (st & 0xF0) == 0xD0) { ++p; }
          else {
            const std::uint8_t d1 = p < end ? b[p++] : 0;
            const std::uint8_t d2 = p < end ? b[p++] : 0;
            if ((st & 0xF0) == 0xE0) {
              curPb = (static_cast<int>(d1) | (static_cast<int>(d2) << 7)) - 8192;
              if (tick >= 72 && tick < 120) ++drumTrackPbEvents;
            } else if ((st & 0xF0) == 0x90 && d2 > 0 && (st & 0x0F) != 9) {
              if (curPb != 0) ++noteOnNonZeroPb;
            }
          }
        }
        pos = end;
      }
      check(noteOnNonZeroPb == 0, "0xA4 pitch slide resets to 0 on every melodic NoteOn");
      check(drumTrackPbEvents == 0, "0xA4 does not emit pitch bends while drum program is active");
      check(curPb == 0, "channel returns to pitch bend 0 at end of track after trailing 0xA4");
    }

    {
      std::ifstream in(tmpSf2, std::ios::binary);
      const std::vector<std::uint8_t> sf2((std::istreambuf_iterator<char>(in)),
                                          std::istreambuf_iterator<char>());
      const auto drumCents = readDrumZoneCents(sf2);
      const auto it = drumCents.find({0, 46});
      check(it != drumCents.end(), "synthetic SF2 drum zone {kit=0, note=46} exists");
      if (it != drumCents.end()) {
        // Expected: 100 * (seqKey=35 - unityKey=51) + fineTune=99 = -1501 cents.
        check(it->second == -1501,
              "synthetic SF2 infers seqKey=35 for Ocym2 so note 46 sounds at -1501 cents (not +99)");
      }
      const auto itClamp = drumCents.find({0, 80});
      check(itClamp != drumCents.end(), "synthetic SF2 drum zone {kit=0, note=80} exists");
      if (itClamp != drumCents.end()) {
        // Expected: 100 * (seqKey=30 - unityKey=90) = -6000 cents (overridingRootKey 140 clamped 127 + coarseTune -13).
        check(itClamp->second == -6000,
              "synthetic SF2 folds clamped overridingRootKey delta into coarseTune (-6000 cents)");
      }
    }
    fs::remove(tmpMid);
    fs::remove(tmpSf2);
  }

  // 2. Real FF7 PSF regressions: Bombing Mission 102a/102b + Fighting 110.
#if defined(AKSEQ_FF7PSF_DIR) && defined(AKSEQ_SOURCE_DIR)
  const fs::path jsonPath = fs::path(AKSEQ_SOURCE_DIR) / "library" / "banks" / "ff7.instruments.json";
  for (const char* name : {"110 Fighting.minipsf", "102a Opening ~ Bombing Mission.minipsf", "102b Bombing Mission.minipsf"}) {
    const fs::path minipsfPath = fs::path(AKSEQ_FF7PSF_DIR) / name;
    if (!fs::exists(minipsfPath)) continue;
    auto chain = akseq::psf::loadChain(minipsfPath);
    if (!chain.ok()) continue;
    auto flat = akseq::psf::flatten(chain.value);
    if (!flat.ok()) continue;
    auto decoded = akseq::codec::akao::decode(flat.value.image, flat.value.loadVma);
    auto bankOpt = akseq::play::AkaoBank::find(flat.value.image);
    if (!decoded.ok() || !bankOpt.has_value()) continue;
    const auto& seq = decoded.value;
    const auto& bank = *bankOpt;
    InstrumentNames emptyNames;
    auto model = modelFromBank(bank.articulations.size(), emptyNames);
    {
      std::ifstream in(jsonPath, std::ios::binary);
      const std::string jsonText((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
      std::string jsonErr;
      loadInstrumentJson(jsonText, model, &jsonErr);
    }

    const fs::path diagMid = std::string("akseq_audit_") + name + ".mid";
    const fs::path diagSf2 = std::string("akseq_audit_") + name + ".sf2";
    check(exportMidi(diagMid.string(), seq, model, nullptr, nullptr),
          std::string("exportMidi audit ") + name);
    check(akseq::sf2::exportSf2(diagSf2.string(), bank, model, &seq, nullptr),
          std::string("exportSf2 audit ") + name);

    // Check per-track AND merged channel MIDI pitch bend hygiene.
    {
      std::ifstream in(diagMid, std::ios::binary);
      const std::vector<std::uint8_t> b((std::istreambuf_iterator<char>(in)),
                                        std::istreambuf_iterator<char>());
      struct MergedEv {
        std::uint32_t tick;
        int rank;
        std::size_t order;
        std::uint8_t status, d1, d2;
      };
      std::vector<MergedEv> merged;
      int stuckEndTracks = 0;
      std::size_t pos = 14;
      std::size_t seqOrder = 0;
      while (pos + 8 <= b.size()) {
        const std::uint32_t tlen = be32(b, pos + 4);
        const std::size_t end = std::min(b.size(), pos + 8 + tlen);
        std::size_t p = pos + 8;
        std::uint8_t rs = 0;
        std::uint32_t tick = 0;
        int trkLastPb = 0;
        while (p < end) {
          std::uint32_t d = 0;
          while (p < end) { std::uint8_t x = b[p++]; d = (d << 7) | (x & 0x7F); if (!(x & 0x80)) break; }
          tick += d;
          if (p >= end) break;
          std::uint8_t st = b[p];
          if (st < 0x80) st = rs;
          else { ++p; if (st < 0xF0) rs = st; }
          if (st == 0xFF) { ++p; std::uint32_t ln=0; while(p<end){std::uint8_t x=b[p++];ln=(ln<<7)|(x&0x7F);if(!(x&0x80))break;} p+=ln; }
          else if (st == 0xF0 || st == 0xF7) { std::uint32_t ln=0; while(p<end){std::uint8_t x=b[p++];ln=(ln<<7)|(x&0x7F);if(!(x&0x80))break;} p+=ln; }
          else if ((st & 0xF0) == 0xC0 || (st & 0xF0) == 0xD0) { ++p; }
          else {
            const std::uint8_t d1 = p < end ? b[p++] : 0;
            const std::uint8_t d2 = p < end ? b[p++] : 0;
            const std::uint8_t hi = st & 0xF0;
            if (hi == 0xE0) {
              trkLastPb = (static_cast<int>(d1) | (static_cast<int>(d2) << 7)) - 8192;
              merged.push_back({tick, 2, seqOrder++, st, d1, d2});
            } else if (hi == 0x90 && d2 > 0) {
              merged.push_back({tick, 3, seqOrder++, st, d1, d2});
            }
          }
        }
        if (std::abs(trkLastPb) > 4096) ++stuckEndTracks;
        pos = end;
      }
      std::sort(merged.begin(), merged.end(), [](const MergedEv& x, const MergedEv& y) {
        if (x.tick != y.tick) return x.tick < y.tick;
        if (x.rank != y.rank) return x.rank < y.rank;
        return x.order < y.order;
      });
      int chPb[16] = {};
      int extremePbAtNote = 0;
      for (const auto& ev : merged) {
        const std::uint8_t ch = ev.status & 0x0F;
        if ((ev.status & 0xF0) == 0xE0) {
          chPb[ch] = (static_cast<int>(ev.d1) | (static_cast<int>(ev.d2) << 7)) - 8192;
        } else if ((ev.status & 0xF0) == 0x90 && ch != 9) {
          // Static AKAO 0xD8 fine tuning is <= +/- 1 semitone (<= ~342 PB units at +/-24 semi range);
          // anything larger than +/-3 semitones (~1024 PB units) at NoteOn indicates an un-reset 0xA4 slide!
          if (std::abs(chPb[ch]) > 1024) ++extremePbAtNote;
        }
      }
      std::printf("  MIDI AUDIT %s: stuckEndTracks=%d extremePbAtNote=%d\n",
                  name, stuckEndTracks, extremePbAtNote);
      check(stuckEndTracks == 0, std::string("No stuck pitch bend at end of track in ") + name);
      check(extremePbAtNote == 0, std::string("No leaked 0xA4 pitch bend on NoteOn in ") + name);
    }

    // Check SF2 drum pitches match the sequence's played drum keys (not unityKey-naive 0 cents).
    {
      std::ifstream in(diagSf2, std::ios::binary);
      const std::vector<std::uint8_t> sf2((std::istreambuf_iterator<char>(in)),
                                          std::istreambuf_iterator<char>());
      const auto drumCents = readDrumZoneCents(sf2);
      const ExpandedTimeline expanded = buildExpandedTimeline(seq);
      std::map<int, std::map<int, int>> countsByProg;
      for (const auto& track : expanded.tracks) {
        int activeProg = -1;
        bool activeDrum = false;
        int transposeSemis = 0;
        for (const auto& e : track.events) {
          if (e.opcode == 0xA1 || e.opcode == 0xF2 || e.opcode == 0xF4) {
            activeProg = e.opcode == 0xF4 ? static_cast<int>(e.raw[0]) : e.operand;
            const auto* inst = model.instrumentForProgram(activeProg);
            activeDrum = (inst != nullptr && inst->kind == InstrumentKind::Drum);
          } else if (e.opcode == 0xED) {
            activeDrum = false;
          } else if (e.opcode == 0xC0) {
            transposeSemis = static_cast<int>(static_cast<std::int8_t>(e.raw[0]));
          } else if (e.category == Category::Note && e.key >= 0 && activeDrum && activeProg >= 0) {
            ++countsByProg[activeProg][e.key + transposeSemis];
          }
        }
      }
      std::map<int, int> noteCounts;
      for (const auto& inst : model.instruments) {
        if (inst.kind != InstrumentKind::Drum) continue;
        const int note = model.drumNoteForProgram(inst.program);
        if (note < 35 || note > 81) continue;
        const int kitPreset = noteCounts[note]++;
        const auto usedIt = countsByProg.find(inst.program);
        if (usedIt == countsByProg.end()) continue;
        int bestKey = 0, bestCount = -1;
        for (const auto& [k, c] : usedIt->second) {
          if (c > bestCount) { bestCount = c; bestKey = k; }
        }
        const std::size_t artIdx = !inst.samples.empty()
            ? (static_cast<std::size_t>(inst.samples.front()) % bank.articulations.size())
            : (bank.articulationForProgram(inst.program) % bank.articulations.size());
        const auto& art = bank.articulations[artIdx];
        const int drumUnity = art.drumUnityKey >= 0 ? art.drumUnityKey : bestKey;
        const int expectedCents = (drumUnity - art.unityKey) * 100 + art.fineTuneCents;
        const auto zIt = drumCents.find({kitPreset, note});
        check(zIt != drumCents.end() && zIt->second == expectedCents,
              std::string("SF2 drum pitch match for ") + name + " " + inst.name);
      }
    }

    fs::remove(diagMid);
    fs::remove(diagSf2);
  }
#endif
}

}  // namespace

int main() {
  // UNBUFFERED, so a crash's last line is visible rather than lost with the buffer. This file has
  // already cost one debugging round to exactly that: the test looked as though it printed nothing.
  std::setvbuf(stdout, nullptr, _IONBF, 0);
  std::printf("running MIDI and SF2 tests...\n");
  // AN UNCAUGHT EXCEPTION IS A DIAGNOSIS, NOT A MYSTERY. Without this handler the binary died with
  // 0xC0000409 and printed nothing, which is indistinguishable from a segfault in the code under
  // test -- and it cost a round of bisecting a drum export that was working the whole time. The
  // actual fault was `fs::remove` on a file the test still had open. One handler is cheaper than
  // that round was.
  try {
    testMidiRoundTrip();
    testPolyphonySplitting();
    testSf2Export();
    testTheSf2CarriesARealDrumBank();
    testSf2OutOfRangeModelSampleResolvesToPlayerTruth();
    testClampedKeyIsReported();
    testDrumInstrumentExportsToChannelTen();
    testFf7BattleThemeMidiAndSf2();
    testMidiPitchBendAndPitchAudit();
  } catch (const std::exception& e) {
    std::printf("THREW std::exception: %s\n", e.what());
    return 2;
  } catch (...) {
    std::printf("THREW a non-standard exception\n");
    return 3;
  }

  std::printf("test_midi_sf2: %d checks, %d failures\n", g_checks, g_failures);
  return g_failures == 0 ? 0 : 1;
}
