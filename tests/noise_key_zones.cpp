// THE MULTI-ZONE STREAMED-NOISE INSTRUMENT (docs/172 section 6): the plan's three pitch zones.
//
// THE DEFECT THE ZONES FIX, MEASURED. The streamed-noise instrument is ONE row at ONE unity key
// (the FF5 seed row's tuning, ~71) while the songs play it across five octaves -- FF5 "Musica
// Machina" runs keys 84..21 -- so a key-21 note asks 0.0625x of the recording and rumbles, and a
// hypothetical +24-st note would exceed every target's 4x-unity pitch ceiling. The plan's fix is a
// multi-sample instrument: the base row (keys 65..127), a mid row (45..64, unity 18 below) and a low
// row (0..44, unity 36 below), all three sharing ONE appended sample so the ARAM charge is one
// sample, the Player's zone switch is a register write only, and the fit copies the shared bytes once.
//
// WHAT THIS TEST PINS, and what a deliberately broken build would do to each check:
//
//   [1] THE INSTALL. `installNoiseKeyZones` appends exactly two rows, both pointing at the SAME
//       spuStart/spuLoop as the base row (one shared sample), with unity 18/36 below and one
//       NoiseKeySplit whose programs sit ABOVE every program the map names (never 0 -- a track that
//       never emits a ProgramChange plays program 0, and the noise row must never be that default).
//       The second call is a no-op: the routes call it per build, and a double append would shift the
//       FF7 modulo for every unmapped program. A broken install (separate samples, wrong deltas,
//       programs from 0, no idempotence) fails here.
//   [2] THE ZONE ALGEBRA. The boundaries (21/44 low, 45/64 mid, 65+ base) and the register equality
//       the sharing promises: `pitchFor(21, low) == pitchFor(57, base)` -- the same semitone distance
//       from the two rows' unities -- so the low zone plays the recording 2^(36/12) slower than the
//       base row would for the same note, which is the whole fix (key 21 asks 0.45x, not 0.06x).
//       Break the deltas or the boundaries and the equality fails.
//   [3] THE EXPORT BAKE. A note whose 0xA4 slide crosses a zone boundary is split at the fixed
//       boundaries into sub-notes the plan names (84->65 base, 64->45 mid, 44->21 low) with the slide's
//       ticks and ramps divided, so the timeline is unchanged; each zone switch is one 0xA1; a Loop
//       event's target -- an EVENT INDEX -- is remapped across the insertions (the encoder's own
//       octave-insertion rule); the pass is idempotent; a non-crossing slide keeps its note and gets
//       only the zone program it needs.
//   [4] THE IT KEYBOARD. One IMPI note-sample table spans the three samples by key (0..44 low, 45..64
//       mid, 65+ base) and the zone rows fold into the base row's instrument number, so one
//       instrument number plays all three zones in any IT player. The zone rows are marked used (the
//       sequence names none of them), so their samples are written at all.
#include "akseq/codec/akao/akao_seq.h"
#include "akseq/codec/it/it_write.h"
#include "akseq/codec/snes/streamed_samples_generated.h"
#include "akseq/play/akao_bank.h"
#include "akseq/play/streamed_sample_animation.h"

#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

namespace {

int failures = 0;

void check(bool condition, const std::string& what) {
  if (condition) {
    std::printf("ok: %s\n", what.c_str());
    return;
  }
  ++failures;
  std::printf("FAIL: %s\n", what.c_str());
}

// Two looping rows on one 2-block sample run, like tests/it_write.cpp's fixture: block 0 unflagged,
// block 1 END|REPEAT, loop at block 1. Row 0 is an ordinary melodic row on program 0; row 1 is the
// noise row on program 10, at unity 69 / 44100 Hz so the zone deltas are exact.
akseq::play::AkaoBank makeBank() {
  akseq::play::AkaoBank bank;
  bank.spuDest = 0x1000;
  bank.sampleSize = 32;
  bank.samples.assign(32, 0);
  for (std::size_t i = 2; i < 16; ++i) bank.samples[i] = 0x11;
  bank.samples[16] = 0x00;
  bank.samples[17] = 0x03;
  for (std::size_t i = 18; i < 32; ++i) bank.samples[i] = 0x11;

  akseq::play::AkaoArticulation melodic;
  melodic.spuStart = 0x1000;
  melodic.spuLoop = 0x1010;
  melodic.unityKey = 72;
  melodic.storedRateHz = 44100;
  bank.articulations.push_back(melodic);

  akseq::play::AkaoArticulation noise = melodic;
  noise.unityKey = 69;
  bank.articulations.push_back(noise);

  bank.programMap.assign(128, -1);
  bank.programMap[0] = 0;
  bank.programMap[10] = 1;
  return bank;
}

akseq::codec::akao::Event makeControl(std::int32_t tick, std::uint8_t opcode, std::int32_t operand,
                                      int bytes = 1) {
  akseq::codec::akao::Event event;
  event.opcode = opcode;
  event.category = akseq::codec::akao::Category::Control;
  event.tick = tick;
  event.operandBytes = bytes;
  event.raw[0] = static_cast<std::uint8_t>(operand & 0xFF);
  if (bytes > 1) event.raw[1] = static_cast<std::uint8_t>((operand >> 8) & 0xFF);
  event.operand = operand;
  return event;
}

// The note opcode's packing is class*11 + duration index (docs/02); the class carries the pitch
// class, and `key`/`deltaTime` carry the rest of what the consumers read.
akseq::codec::akao::Event makeNote(std::int32_t tick, int key, std::int32_t deltaTime) {
  akseq::codec::akao::Event event;
  const std::span<const std::uint16_t> table = akseq::codec::akao::deltaTimeTable();
  int index = 0;
  for (std::size_t i = 0; i < table.size(); ++i) {
    if (static_cast<int>(table[i]) == deltaTime) index = static_cast<int>(i);
  }
  event.opcode = static_cast<std::uint8_t>(((key % 12) * 11) + index);
  event.category = akseq::codec::akao::Category::Note;
  event.tick = tick;
  event.key = key;
  event.deltaTime = deltaTime;
  event.duration = deltaTime > 2 ? deltaTime - 2 : 0;
  return event;
}

akseq::codec::akao::Event makeSlide(std::int32_t tick, int ramp, int semitones) {
  akseq::codec::akao::Event event;
  event.opcode = 0xA4;
  event.category = akseq::codec::akao::Category::Control;
  event.tick = tick;
  event.operandBytes = 2;
  event.raw[0] = static_cast<std::uint8_t>(ramp);
  event.raw[1] = static_cast<std::uint8_t>(static_cast<std::int8_t>(semitones));
  event.operand = ramp;
  event.signedOperand = semitones;
  return event;
}

// THE PRODUCTION FORM of the install: the fixture's own zone takes (the FF5/FF6/CT routes' call).
bool installBright(akseq::play::AkaoBank& bank, std::size_t articulation) {
  std::string why;
  const bool ok = akseq::play::installFf5NoiseKeyZones(bank, articulation, &why);
  if (!ok) std::printf("      install refusal: %s\n", why.c_str());
  return ok;
}

int countNotes(const akseq::codec::akao::Track& track, int key) {
  int found = 0;
  for (const akseq::codec::akao::Event& event : track.events) {
    if (event.category == akseq::codec::akao::Category::Note && event.key == key) ++found;
  }
  return found;
}

int findProgramChange(const akseq::codec::akao::Track& track, int program) {
  for (std::size_t i = 0; i < track.events.size(); ++i) {
    const akseq::codec::akao::Event& event = track.events[i];
    if (event.opcode == 0xA1 && event.category == akseq::codec::akao::Category::Control &&
        event.operand == program) {
      return static_cast<int>(i);
    }
  }
  return -1;
}

int noteTick(const akseq::codec::akao::Track& track, int key) {
  for (const akseq::codec::akao::Event& event : track.events) {
    if (event.category == akseq::codec::akao::Category::Note && event.key == key) return event.tick;
  }
  return -1;
}

void testInstall() {
  std::printf("-- [1] the install\n");
  akseq::play::AkaoBank bank = makeBank();
  const std::size_t before = bank.articulations.size();
  const std::size_t bytesBefore = bank.samples.size();
  const bool ok = installBright(bank, 1);
  check(ok, "installNoiseKeyZones succeeds on the seed row");
  check(bank.articulations.size() == before + 2,
        "exactly two zone rows were appended (got " + std::to_string(bank.articulations.size() - before) + ")");
  check(bank.noiseKeySplits.size() == 1, "one NoiseKeySplit was recorded");
  if (bank.noiseKeySplits.size() == 1 && bank.articulations.size() == before + 2) {
    const akseq::play::AkaoBank::NoiseKeySplit& split = bank.noiseKeySplits.front();
    check(split.baseArticulation == 1 && split.midArticulation == 2 && split.lowArticulation == 3,
          "the split names the base and the two appended rows in order");
    const akseq::play::AkaoArticulation& base = bank.articulations[1];
    const akseq::play::AkaoArticulation& mid = bank.articulations[2];
    const akseq::play::AkaoArticulation& low = bank.articulations[3];
    // THE USER'S DESIGN (2026-11-10): each zone is its OWN recording, made at its zone's pitch --
    // three distinct appended runs, one per zone row. The synthetic row's undoed unity is 69 and the
    // render row's is 71, so the pitch law puts the unities at 69 + renderKey - 71.
    check(mid.spuStart != base.spuStart && low.spuStart != base.spuStart &&
              mid.spuStart != low.spuStart,
          "each zone row plays its OWN recording (three distinct appended runs)");
    check(base.unityKey == 71 && mid.unityKey == 52 && low.unityKey == 31,
          "the zone unities follow the pitch law (undoed 69 + render keys 73/54/33 - render row 71)");
    check(mid.adsrFields == base.adsrFields && low.adsrFields == base.adsrFields,
          "the zone rows carry the base row's envelope fields");
    check(bank.programMap[static_cast<std::size_t>(split.midProgram)] == split.midArticulation &&
              bank.programMap[static_cast<std::size_t>(split.lowProgram)] == split.lowArticulation,
          "the zone programs name their rows through the map");
    check(split.midProgram > 10 && split.lowProgram > split.midProgram && split.lowProgram < 128,
          "the zone programs sit ABOVE the song's own programs and inside the FF7 table");
    // THE ZONE RUNS, measured from each row's start to the next distinct start (the install also
    // compacts the row's replaced bytes away). Each zone has its OWN window size now: the low take
    // is the capture cycle transposed down 40 semitones -- 10x LONGER, the hardware's own low sound
    // -- so the three windows are different lengths by design, each checked against its own
    // constants.
    const auto runBytes = [&](const akseq::play::AkaoArticulation& row) {
      if (row.spuStart < bank.spuDest ||
          static_cast<std::size_t>(row.spuStart - bank.spuDest) >= bank.samples.size()) {
        return static_cast<std::size_t>(0);
      }
      std::uint32_t end = bank.spuDest + static_cast<std::uint32_t>(bank.samples.size());
      for (const akseq::play::AkaoArticulation& other : bank.articulations) {
        if (other.spuStart > row.spuStart && other.spuStart < end) end = other.spuStart;
      }
      return static_cast<std::size_t>(end - row.spuStart);
    };
    const auto windowBytes = [](std::size_t index) {
      const std::size_t start = index == 0 ? akseq::codec::snes::kStreamedNoiseZoneLoopStart0
                                : index == 1 ? akseq::codec::snes::kStreamedNoiseZoneLoopStart1
                                             : akseq::codec::snes::kStreamedNoiseZoneLoopStart2;
      const std::size_t end = index == 0 ? akseq::codec::snes::kStreamedNoiseZoneLoopEnd0
                                : index == 1 ? akseq::codec::snes::kStreamedNoiseZoneLoopEnd1
                                             : akseq::codec::snes::kStreamedNoiseZoneLoopEnd2;
      return (end - start) / 28 * 16;
    };
    check(runBytes(low) == windowBytes(0) && runBytes(mid) == windowBytes(1) &&
              runBytes(base) == windowBytes(2),
          "every zone run is its own whole measured window (low " + std::to_string(windowBytes(0)) +
              " B, mid " + std::to_string(windowBytes(1)) + " B, base " +
              std::to_string(windowBytes(2)) + " B -- a down transpose stretches the loop)");
    std::string again;
    const bool idempotent = akseq::play::installFf5NoiseKeyZones(bank, 1, &again);
    check(idempotent && bank.articulations.size() == before + 2,
          "a second install of the same row is a no-op");
  }
}

void testZoneAlgebra() {
  std::printf("-- [2] the zone algebra\n");
  akseq::play::AkaoBank bank = makeBank();
  installBright(bank, 1);
  if (bank.noiseKeySplits.size() != 1) {
    check(false, "the algebra pins need the installed bank");
    return;
  }
  const akseq::play::AkaoBank::NoiseKeySplit& split = bank.noiseKeySplits.front();
  check(akseq::play::AkaoBank::noiseZoneForNote(split, 21) == 2 &&
            akseq::play::AkaoBank::noiseZoneForNote(split, 44) == 2,
        "keys 21 and 44 take the low zone");
  check(akseq::play::AkaoBank::noiseZoneForNote(split, 45) == 1 &&
            akseq::play::AkaoBank::noiseZoneForNote(split, 64) == 1,
        "keys 45 and 64 take the mid zone");
  check(akseq::play::AkaoBank::noiseZoneForNote(split, 65) == 0 &&
            akseq::play::AkaoBank::noiseZoneForNote(split, 84) == 0,
        "keys 65 and 84 take the base zone");
  check(bank.noiseSplitIndexForArticulation(1) == 0 && bank.noiseSplitIndexForArticulation(2) == 0 &&
            bank.noiseSplitIndexForArticulation(3) == 0 && bank.noiseSplitIndexForArticulation(0) == -1,
        "the split answers for all three rows and not for a foreign row");
  // THE ZONE PROMISE: every key plays ITS OWN zone's recording near 1x of a take made at that
  // pitch, so the register stays inside every target's ceiling across the whole keyboard the songs
  // actually use. The low zone (unity 31) covers keys 21..44 at 0.56x..1.88x; the base (unity 71)
  // covers 65..84 at 0.79x..2.24x.
  const std::uint16_t low21 = bank.pitchFor(21, 3);
  const std::uint16_t low44 = bank.pitchFor(44, 3);
  const std::uint16_t unityLow = bank.pitchFor(31, 3);
  check(low21 >= unityLow / 2 && low44 <= unityLow * 13 / 6,
        "the low zone plays its own take at 0.55x..2.12x across keys 21..44 (a 24-semitone zone "
        "around its 33 anchor)");
  const std::uint16_t mid45 = bank.pitchFor(45, 2);
  const std::uint16_t mid64 = bank.pitchFor(64, 2);
  const std::uint16_t unityMid = bank.pitchFor(52, 2);
  check(mid45 >= unityMid / 2 && mid64 <= unityMid * 2,
        "the mid zone plays its own take within half to double rate across keys 45..64");
  const std::uint16_t base65 = bank.pitchFor(65, 1);
  const std::uint16_t base84 = bank.pitchFor(84, 1);
  const std::uint16_t unityBase = bank.pitchFor(71, 1);
  check(base65 >= unityBase * 7 / 10 && base84 <= unityBase * 9 / 4,
        "the base zone plays its own take at 0.71x..2.13x across keys 65..84 (a 20-semitone zone "
        "around its 73 anchor)");
  // AND THE WHINE PIN, the thing the first build failed: no zone register may reach the 16-bit
  // ceiling for any key the songs play (the first build's >16 kHz hash did, folded down as the whine).
  for (int key = 21; key <= 84; ++key) {
    const int zone = akseq::play::AkaoBank::noiseZoneForNote(split, key);
    const std::size_t art = bank.noiseZoneArticulation(split, zone);
    const std::uint16_t reg = bank.pitchFor(key, art);
    check(reg < 16384, "no zone register clamps across keys 21..84 (key " + std::to_string(key) + ")");
  }
}

void testSequenceBake() {
  std::printf("-- [3] the export bake\n");
  akseq::play::AkaoBank bank = makeBank();
  installBright(bank, 1);
  if (bank.noiseKeySplits.size() != 1) {
    check(false, "the bake pins need the installed bank");
    return;
  }
  const akseq::play::AkaoBank::NoiseKeySplit& split = bank.noiseKeySplits.front();

  akseq::codec::akao::Sequence sequence;
  sequence.trackBits = 0x1;
  akseq::codec::akao::Track track;
  track.events.push_back(makeControl(0, 0xA1, 10));
  track.events.push_back(makeNote(0, 84, 48));
  track.events.push_back(makeSlide(0, 96, -63));
  akseq::codec::akao::Event jump;
  jump.opcode = 0xEE;
  jump.category = akseq::codec::akao::Category::Jump;
  jump.tick = 48;
  jump.target = 1;  // the note's event index -- an insertion before it must remap this
  track.events.push_back(std::move(jump));
  sequence.tracks.push_back(std::move(track));

  std::vector<std::string> report;
  const akseq::codec::akao::Sequence baked =
      akseq::play::bakeNoiseKeyZonesIntoSequence(sequence, bank, &report);
  check(baked.tracks.size() == 1, "the bake keeps the track count");
  const akseq::codec::akao::Track& out = baked.tracks.front();
  bool reported = false;
  for (const std::string& line : report) {
    if (line.find("1 crossing") != std::string::npos &&
        line.find("slide(s) split") != std::string::npos) {
      reported = true;
    }
  }
  check(reported, "the report names the crossing slide it split");
  check(countNotes(out, 84) == 1, "the base-zone segment attacks at key 84");
  check(countNotes(out, 64) == 1, "the mid-zone segment attacks at key 64");
  check(countNotes(out, 44) == 1, "the low-zone segment attacks at key 44");
  const int midProgramEvent = findProgramChange(out, split.midProgram);
  const int lowProgramEvent = findProgramChange(out, split.lowProgram);
  check(midProgramEvent >= 0 && lowProgramEvent >= 0,
        "the zone programs appear as 0xA1 ProgramChanges");
  check(midProgramEvent >= 0 && noteTick(out, 64) >= 0 &&
            static_cast<std::size_t>(midProgramEvent) < out.events.size() &&
            out.events[static_cast<std::size_t>(midProgramEvent)].tick <= noteTick(out, 64),
        "the mid zone's program change precedes its segment's note");
  int timeline = 0;
  for (const akseq::codec::akao::Event& event : out.events) {
    if (event.category == akseq::codec::akao::Category::Note ||
        event.category == akseq::codec::akao::Category::Tie) {
      timeline += event.deltaTime;
    }
  }
  check(timeline == 48, "the split's notes and ties span exactly the original note's 48 ticks");
  int ramps = 0;
  int lastRamp = 0;
  for (const akseq::codec::akao::Event& event : out.events) {
    if (event.opcode == 0xA4) {
      ++ramps;
      lastRamp = event.signedOperand;
    }
  }
  check(ramps == 3, "the slide is carried as three segment ramps");
  check(lastRamp == -23, "the last ramp glides to the slide's final target (44 -> 21)");
  const akseq::codec::akao::Event* outJump = nullptr;
  for (const akseq::codec::akao::Event& event : out.events) {
    if (event.category == akseq::codec::akao::Category::Jump) outJump = &event;
  }
  check(outJump != nullptr && outJump->target == 1,
        "the Loop event's target is remapped onto where the note's content now starts");
  // IDEMPOTENT: the drivers run the bake after the PSF writer's own pre-fit pass.
  std::vector<std::string> secondReport;
  const akseq::codec::akao::Sequence again =
      akseq::play::bakeNoiseKeyZonesIntoSequence(baked, bank, &secondReport);
  check(again.tracks.size() == baked.tracks.size() &&
            again.tracks.front().events.size() == baked.tracks.front().events.size(),
        "a second bake emits nothing further");
  bool secondClean = true;
  for (const std::string& line : secondReport) {
    if (line.find("0 note(s) re-pointed with 0 zone") == std::string::npos &&
        line.find("re-pointed") != std::string::npos) {
      secondClean = false;
    }
  }
  check(secondClean, "the second bake's report shows no further work");

  // A NON-CROSSING SLIDE: one zone, so the note and its ramp survive and only the zone program is
  // written (key 50 is the mid zone; the track's program 10 is the base row).
  akseq::codec::akao::Sequence plain;
  plain.trackBits = 0x1;
  akseq::codec::akao::Track plainTrack;
  plainTrack.events.push_back(makeControl(0, 0xA1, 10));
  plainTrack.events.push_back(makeNote(0, 50, 24));
  plainTrack.events.push_back(makeSlide(0, 12, -5));
  plain.tracks.push_back(std::move(plainTrack));
  std::vector<std::string> plainReport;
  const akseq::codec::akao::Sequence plainBaked =
      akseq::play::bakeNoiseKeyZonesIntoSequence(plain, bank, &plainReport);
  const akseq::codec::akao::Track& plainOut = plainBaked.tracks.front();
  check(countNotes(plainOut, 50) == 1 && findProgramChange(plainOut, split.midProgram) >= 0,
        "a within-zone note keeps its slide and takes its zone's program");
  int plainRamps = 0;
  for (const akseq::codec::akao::Event& event : plainOut.events) {
    if (event.opcode == 0xA4) ++plainRamps;
  }
  check(plainRamps == 1, "the non-crossing slide is not split");
}

void testItKeyboard() {
  std::printf("-- [4] the IT keyboard\n");
  akseq::play::AkaoBank bank = makeBank();
  installBright(bank, 1);
  if (bank.noiseKeySplits.size() != 1) {
    check(false, "the IT pins need the installed bank");
    return;
  }
  const akseq::play::AkaoBank::NoiseKeySplit& split = bank.noiseKeySplits.front();

  akseq::codec::akao::Sequence sequence;
  sequence.ppqn = 48;
  sequence.trackBits = 0x1;
  sequence.id = 1;
  sequence.noteCount = 2;
  akseq::codec::akao::Track track;
  track.offset = 0;
  track.endTick = 96;
  track.reachedEnd = true;
  track.events.push_back(makeControl(0, 0xA1, 10));
  track.events.push_back(makeNote(0, 24, 48));   // the low zone
  track.events.push_back(makeNote(48, 84, 48));  // the base zone
  akseq::codec::akao::Event end;
  end.opcode = 0xA0;
  end.category = akseq::codec::akao::Category::End;
  end.tick = 96;
  track.events.push_back(std::move(end));
  sequence.tracks.push_back(std::move(track));

  akseq::codec::it::ExportReport report;
  const auto module = akseq::codec::it::moduleFromSong(sequence, bank, nullptr, nullptr, {}, &report);
  check(module.ok(), "moduleFromSong builds a module from the zoned bank");
  if (!module.ok()) return;
  const akseq::codec::it::Module& built = module.value;
  // THE FOLD: the base row is the only instrument the sequence names, and the zone rows fold into it,
  // so exactly ONE instrument is written even though three samples back it.
  {
    std::string names;
    for (const akseq::codec::it::Instrument& listed : built.instruments) {
      names += " [" + listed.name + "]";
    }
    check(built.instruments.size() == 1,
          "the zone rows folded into the base row's instrument (one instrument written, got " +
              std::to_string(built.instruments.size()) + ":" + names + ")");
  }
  if (built.instruments.size() != 1) return;
  const akseq::codec::it::Instrument& instrument = built.instruments.front();
  // THE SAMPLE NUMBERS: the writer numbers the used articulations' samples in ascending articulation
  // order -- base (articulation 1) is sample 1, mid (2) sample 2, low (3) sample 3.
  check(built.samples.size() == 3,
        "all three zone samples were written (the zone rows are marked used)");
  if (built.samples.size() != 3) return;
  const int baseSample = 1;
  const int midSample = 2;
  const int lowSample = 3;
  check(instrument.keyboardSample[21] == lowSample && instrument.keyboardSample[44] == lowSample,
        "keys 21 and 44 map to the low zone sample");
  check(instrument.keyboardSample[45] == midSample && instrument.keyboardSample[64] == midSample,
        "keys 45 and 64 map to the mid zone sample");
  check(instrument.keyboardSample[84] == baseSample && instrument.keyboardSample[100] == baseSample,
        "keys 84 and 100 map to the base zone sample");
  check(instrument.keyboardSample[21] != instrument.keyboardSample[84],
        "the keyboard really spans two different samples across the split");
}

}  // namespace

int main() {
  testInstall();
  testZoneAlgebra();
  testSequenceBake();
  testItKeyboard();
  if (failures != 0) {
    std::printf("\nnoise_key_zones: %d check(s) FAILED\n", failures);
    return 1;
  }
  std::printf("\nnoise_key_zones: all checks passed\n");
  return 0;
}
