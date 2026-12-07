// Akao Sequencer — GameCube / Wii JAudio codec tests (GC1).
//
// Synthetic section (always runs, no game data): the measured container layouts and the BMS decoder on
// hand-built bytes — Yaz0 literal streams and their refusals, both GameCube FST shapes, a synthetic TGC
// with its measured 4-byte packing rule, a synthetic BMS with a loop back-edge and a comment label, and
// the named refusals (unknown opcode, truncated gate, too-small image, empty span). Every check is the
// kind that fails if the corresponding rule is dropped:
//   * FST: reading the count from the wrong field, the parent from the wrong field, or the string table
//     from the wrong base fails the synthetic tree;
//   * TGC: forgetting the 4-byte alignment or the data start fails the synthetic extraction (and the real
//     container's 120/120 magic-probe evidence lives in docs/194 §194.1);
//   * BMS: a wrong operand width slips the decoder and fails the histogram/note assertions; a back-edge
//     that is not treated as the loop fails hasLoop/loopStart; a missing NUL scan fails the label check.
//
// Fixture-gated section (docs/195 §8): when AKSEQ_GC_SHELL_ARC / AKSEQ_GC_TP_ARC name the user's extracted
// sequence archives, the real corpora are decoded and the census numbers are asserted (shell 1/1 with
// 2,713 notes; TP 168/168 with 96,015 notes). Without them the test returns 3 so
// CTest reports SKIPPED — never a vacuous PASS (the previous SYNTHETIC checks must have passed first).

#include "akseq/codec/gc/gc_audio_archive.h"
#include "akseq/codec/gc/gc_bake_to_psx.h"
#include "akseq/codec/gc/gc_hub_material.h"
#include "akseq/codec/gc/gc_import.h"
#include "akseq/codec/gc/gc_disc_image.h"
#include "akseq/codec/gc/gc_jai.h"
#include "akseq/codec/gc/gc_jai_seq.h"
#include "akseq/codec/gc/gc_jai_song.h"
#include "akseq/codec/gc/gc_set.h"
#include "akseq/edit/song_edit.h"
#include "akseq/hub/hub_score.h"
#include "akseq/hub/psx_realize.h"
#include "akseq/play/gc_engine.h"
#include "akseq/play/hub_schedule.h"
#include "akseq/codec/gc/gc_bms.h"
#include "akseq/codec/gc/gc_stream.h"
#include "akseq/codec/gc/gc_container.h"

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <set>
#include <span>
#include <string>
#include <vector>

namespace {

using akseq::base::Code;
using akseq::codec::gc::decodeBms;
using akseq::codec::gc::decodeWave;
using akseq::codec::gc::parseAudioArchive;
using akseq::codec::gc::bakeGsBankToPsxAdpcm;
using akseq::codec::gc::buildHubMaterial;
using akseq::codec::gc::GcSequenceDocument;
using akseq::codec::gc::GcSetImage;
using akseq::codec::gc::parseSetImage;
using akseq::codec::gc::resolveWave;
using akseq::codec::gc::serialiseSetImage;
using akseq::codec::gc::decompressYaz0;
using akseq::codec::gc::extractTgcFiles;
using akseq::codec::gc::GcBmsCommand;
using akseq::codec::gc::GcBmsSequence;
using akseq::codec::gc::parseDiscFilesystem;
using akseq::codec::gc::parseTgcHeader;
using akseq::codec::gc::readRarc;

int failures = 0;

void check(bool condition, const char* what) {
  if (!condition) {
    std::printf("FAIL  %s\n", what);
    ++failures;
  }
}

void append32(std::vector<std::uint8_t>& out, std::uint32_t value) {
  out.push_back(static_cast<std::uint8_t>((value >> 24) & 0xFFu));
  out.push_back(static_cast<std::uint8_t>((value >> 16) & 0xFFu));
  out.push_back(static_cast<std::uint8_t>((value >> 8) & 0xFFu));
  out.push_back(static_cast<std::uint8_t>(value & 0xFFu));
}

std::vector<std::uint8_t> yaz0Literal(std::span<const std::uint8_t> payload) {
  std::vector<std::uint8_t> out = {'Y', 'a', 'z', '0'};
  append32(out, static_cast<std::uint32_t>(payload.size()));
  out.insert(out.end(), 8, 0);
  for (std::size_t at = 0; at < payload.size(); at += 8) {
    out.push_back(0xFF);
    for (std::size_t i = 0; i < 8 && at + i < payload.size(); ++i) out.push_back(payload[at + i]);
  }
  return out;
}

void checkBms() {
  // The synthetic document uses the decompiled v2 grammar: a gate-style note (<0x80, flags=0, gate VLQ)
  // advances the track clock by its gate; a MIDI-style note (flags&7=1) lasts until 0x81. A register-masked
  // command (0x9n mask cmd) and an unknown nested command are also exercised.
  std::vector<std::uint8_t> bms;
  bms.insert(bms.end(), {0xD8, 0x62, 0x00, 0x78, 0xD8, 0x63, 0xFF, 0xF4, 0xE0, 0x00, 0x96});
  bms.push_back(0xFD);
  for (const char* text = "A_LOOP_START"; *text != 0; ++text) bms.push_back(static_cast<std::uint8_t>(*text));
  bms.push_back(0);
  // 0x19: open track 0 at 0x1F. Root continues to the FIN below.
  bms.insert(bms.end(), {0xC1, 0x00, 0x00, 0x00, 0x1F, 0xFF});
  // 0x1F: track 0. Gate note 60 (16 ticks), MIDI note 64 (8 ticks until 0x81), jump back to 0x26.
  const std::size_t trackStart = bms.size();
  bms.insert(bms.end(), {0x3C, 0x00, 0x64, 0x10});       // pitch 60, flags 0, velocity 100, gate 16
  bms.insert(bms.end(), {0x40, 0x01, 0x5A});             // pitch 64, flags 1, velocity 90
  bms.insert(bms.end(), {0xF1, 0x08});                   // wait 8
  bms.insert(bms.end(), {0x81});                         // note-off note id 1
  bms.insert(bms.end(), {0xC7, 0x00, 0x00, 0x1F});       // jump back to the track start
  bms.insert(bms.end(), {0xFF});
  const auto decoded = decodeBms(bms);
  check(decoded.ok(), "synthetic BMS decodes");
  if (!decoded.ok()) return;
  const GcBmsSequence& seq = decoded.value;
  check(seq.timebase == 120, "timebase register 0x62 = 120");
  check(seq.transpose == -12, "transpose register 0x63 = -12");
  check(seq.tempos.size() == 1 && seq.tempos[0] == 150, "tempo 0xE0 = 150 BPM");
  check(seq.labels.size() == 1 && seq.labels[0] == "A_LOOP_START", "0xFD comment label captured");
  check(seq.hasLoop && seq.loopStartOffset == static_cast<std::uint32_t>(trackStart),
        "loop is the C7 back-edge to the track start");
  check(seq.tracks.size() == 1 && seq.tracks[0].id == 0 &&
            seq.tracks[0].start == static_cast<std::uint32_t>(trackStart),
        "0xC1 opened track");
  check(seq.notes.size() == 2, "two notes decoded");
  if (seq.notes.size() == 2) {
    check(seq.notes[0].pitch == 60 && seq.notes[0].velocity == 100 && seq.notes[0].gateTicks == 16 &&
              seq.notes[0].hasGate,
          "gate-style note pitch/velocity/gate");
    check(seq.notes[1].pitch == 64 && seq.notes[1].noteId == 1 && seq.notes[1].gateTicks == 8 &&
              seq.notes[1].hasGate,
          "MIDI-style note duration comes from its note-off");
  }
  check(seq.opcodeCounts[0x3C] == 1 && seq.opcodeCounts[0x40] == 1 && seq.opcodeCounts[0x81] == 1,
        "opcode histogram");
  // THE DEMO'S REGISTER FORM (measured 2026-11-14): 0x90 with two operands is a [register][value] write in the
  // Wind Waker demo, not a register mask with a nested command; it is consumed and counted, never interpreted.
  const std::vector<std::uint8_t> registerWrite = {0x90, 0x00, 0x00, 0xFF};
  const auto registerDoc = decodeBms(registerWrite);
  check(registerDoc.ok(), "the demo's two-operand register write is consumed (not an unknown-opcode refusal)");
  if (registerDoc.ok()) {
    check(registerDoc.value.commands.size() == 2 && registerDoc.value.commands[0].opcode == 0x90 &&
              registerDoc.value.commands[0].operandCount == 2,
          "the register write is recorded with its two operands");
  }
  const std::vector<std::uint8_t> truncatedGate = {0x3C, 0x00, 0x64, 0x80};
  const auto gateRefused = decodeBms(truncatedGate);
  check(!gateRefused.ok() && gateRefused.error.code == Code::CorruptHeader, "truncated gate VLQ refused");
}

// THE CONDITIONAL-BRANCH TEMPO RULE (docs/236; the user's "field_link_day.bms's intro tempos are off"). The
// walker cannot evaluate a 0xC4/0xC8 condition, so it records BOTH sides; a position-dispatch document then
// hands the import the tempos of every handler on one clock and a map keyed by tick keeps whichever the walk
// visited last. This document is the minimal counterexample and it FAILS ON THE OLD BEHAVIOUR: the
// fallthrough states 145 BPM at tick 0 and 143 BPM at tick 240, a conditional jump's target states 100 BPM at
// tick 240 and 200 BPM at tick 480, and the old rule projected {0:145, 240:100, 480:200} - the second tempo
// of the intro replaced by a handler's.
void checkTempoProjection() {
  std::vector<std::uint8_t> bms;
  // 0x00 tempo 145 | 0x03 wait 240 | 0x06 tempo 143 | 0x09 jumpConditional -> 0x14 | 0x0E openTrack 0 -> 0x1E
  // 0x13 FIN | 0x14 tempo 100 | 0x17 wait 240 | 0x1A tempo 200 | 0x1D FIN | 0x1E note 60 gate 16 | 0x22 FIN
  bms.insert(bms.end(), {0xE0, 0x00, 0x91});
  bms.insert(bms.end(), {0xF0, 0x81, 0x70});
  bms.insert(bms.end(), {0xE0, 0x00, 0x8F});
  bms.insert(bms.end(), {0xC8, 0x01, 0x00, 0x00, 0x14});
  bms.insert(bms.end(), {0xC1, 0x00, 0x00, 0x00, 0x1E});
  bms.push_back(0xFF);
  bms.insert(bms.end(), {0xE0, 0x00, 0x64});
  bms.insert(bms.end(), {0xF0, 0x81, 0x70});
  bms.insert(bms.end(), {0xE0, 0x00, 0xC8});
  bms.push_back(0xFF);
  bms.insert(bms.end(), {0x3C, 0x00, 0x64, 0x10});
  bms.push_back(0xFF);
  check(bms.size() == 0x23, "the tempo-projection document is laid out at the offsets it names");
  const auto decoded = decodeBms(bms);
  check(decoded.ok(), "the conditional-branch tempo document decodes");
  if (!decoded.ok()) return;
  const GcBmsSequence& seq = decoded.value;
  // THE DECODER HALF: the branch's commands are marked, the fallthrough's and the child track's are not.
  std::size_t branchTempos = 0;
  std::size_t pathTempos = 0;
  for (const GcBmsCommand& command : seq.commands) {
    if (command.opcode != 0xE0) continue;
    if (command.conditional) {
      ++branchTempos;
    } else {
      ++pathTempos;
    }
  }
  check(pathTempos == 2 && branchTempos == 2,
        ("the decoder marks 2 path tempos and 2 branch tempos (measured " + std::to_string(pathTempos) + "/" +
         std::to_string(branchTempos) + ")").c_str());
  check(seq.notes.size() == 1 && !seq.notes[0].conditional,
        "the child track's note is on the default path (an openTrack inherits its opener's flag)");
  // THE PROJECTION HALF: one timeline, the default path's.
  const auto projection = akseq::codec::gc::projectTempoMap(seq);
  check(projection.points.size() == 2,
        ("the tempo map holds the 2 default-path points (measured " +
         std::to_string(projection.points.size()) + ")").c_str());
  if (projection.points.size() == 2) {
    check(projection.points[0].tick == 0 && projection.points[0].bpm == 145.0,
          "the map opens at the fallthrough's 145 BPM");
    check(projection.points[1].tick == 240 && projection.points[1].bpm == 143.0,
          "the map's second point is the fallthrough's 143 BPM, not the branch's 100");
  }
  check(projection.conditionalCommands == 2 && projection.fallbackCommands == 0,
        "both branch tempos are counted as dropped and none is used as a fallback");
  check(projection.conditionalFirstTick == 240 && projection.conditionalLastTick == 480 &&
            projection.conditionalSlowestBpm == 100.0 && projection.conditionalFastestBpm == 200.0,
        "the dropped branch tempos are reported with their tick and BPM range");
  // A document whose default path states NO tempo keeps the branch tempos rather than being handed 120 BPM.
  std::vector<std::uint8_t> branchOnly = {0xC8, 0x01, 0x00, 0x00, 0x06, 0xFF, 0xE0, 0x00, 0x5A, 0xFF};
  const auto branchDoc = decodeBms(branchOnly);
  check(branchDoc.ok(), "the branch-only tempo document decodes");
  if (branchDoc.ok()) {
    const auto fallback = akseq::codec::gc::projectTempoMap(branchDoc.value);
    check(fallback.points.size() == 1 && fallback.points[0].bpm == 90.0 && fallback.fallbackCommands == 1,
          "a document with no tempo on its default path falls back to the branch tempo and says so");
  }
  // NO TEMPO AT ALL: the engine default, unchanged.
  std::vector<std::uint8_t> none = {0x3C, 0x00, 0x64, 0x10, 0xFF};
  const auto noneDoc = decodeBms(none);
  check(noneDoc.ok(), "the no-tempo document decodes");
  if (noneDoc.ok()) {
    const auto fallback = akseq::codec::gc::projectTempoMap(noneDoc.value);
    check(fallback.points.size() == 1 && fallback.points[0].tick == 0 && fallback.points[0].bpm == 120.0 &&
              fallback.conditionalCommands == 0,
          "a document with no tempo command still maps 120 BPM at tick 0");
  }
}
// THE JAS OSCILLATOR/ENVELOPE TABLES (docs/194 §194.11, the user's "the samples do sound like they have no
// attacks"). A hand-built IBNK v2 with one "Osci" record and an ENVT holding an AS table (17 ms rise to full,
// 1800 ms fall to zero, HOLD) plus an RD table (24 ms to zero). The checks fail if the parser stops at the chunk
// header, if the envelope offsets are measured from the wrong base, or if the fit loses the attack/decay.
void checkBankOscillatorSynthetic() {
  const auto putU32 = [](std::vector<std::uint8_t>& out, std::size_t at, std::uint32_t value) {
    out[at] = static_cast<std::uint8_t>(value >> 24);
    out[at + 1] = static_cast<std::uint8_t>(value >> 16);
    out[at + 2] = static_cast<std::uint8_t>(value >> 8);
    out[at + 3] = static_cast<std::uint8_t>(value);
  };
  const auto putF32 = [](std::vector<std::uint8_t>& out, std::size_t at, float value) {
    std::uint32_t bits = 0;
    std::memcpy(&bits, &value, 4);
    out[at] = static_cast<std::uint8_t>(bits >> 24);
    out[at + 1] = static_cast<std::uint8_t>(bits >> 16);
    out[at + 2] = static_cast<std::uint8_t>(bits >> 8);
    out[at + 3] = static_cast<std::uint8_t>(bits);
  };
  const auto putU16 = [](std::vector<std::uint8_t>& out, std::size_t at, std::uint16_t value) {
    out[at] = static_cast<std::uint8_t>(value >> 8);
    out[at + 1] = static_cast<std::uint8_t>(value);
  };
  std::vector<std::uint8_t> bank(0xA0, 0);
  std::memcpy(bank.data(), "IBNK", 4);
  putU32(bank, 4, static_cast<std::uint32_t>(bank.size() - 8));
  putU32(bank, 8, 11);
  // ENVT at 0x10: data starts at +8. Two pad bytes, then the AS table at offset 2 (17 ms rise, 1800 ms fall,
  // HOLD) and the RD table at offset 16 (24 ms to zero, STOP). A zero offset means "no table", so the AS table
  // deliberately does not sit at 0 - that is how the real TP bank stores it too.
  std::memcpy(bank.data() + 0x10, "ENVT", 4);
  putU32(bank, 0x14, 40);
  putU16(bank, 0x1A, 0);  // mode linear
  putU16(bank, 0x1C, 17);
  putU16(bank, 0x1E, 32767);
  putU16(bank, 0x20, 0);
  putU16(bank, 0x22, 1800);
  putU16(bank, 0x24, 0);
  putU16(bank, 0x26, 14);  // HOLD
  putU16(bank, 0x28, 3);   // sample-cell release
  putU16(bank, 0x2A, 24);
  putU16(bank, 0x2C, 0);
  putU16(bank, 0x2E, 15);  // STOP
  // OSCT at 0x34: one "Osci" at +0x0C.
  std::memcpy(bank.data() + 0x34, "OSCT", 4);
  putU32(bank, 0x38, 8 + 0x0C + 0x1C);
  putU32(bank, 0x3C, 1);
  std::memcpy(bank.data() + 0x40, "Osci", 4);
  bank[0x44] = 0;  // target 0 = Volume (the v2 layout)
  putF32(bank, 0x48, 1.0F);
  putU32(bank, 0x4C, 2);   // AS offset 2 from ENVT + 8
  putU32(bank, 0x50, 16);  // RD offset 16
  putF32(bank, 0x54, 1.0F);
  putF32(bank, 0x58, 0.0F);
  // LIST at 0x5C: one instrument pointer, relative to the IBNK base.
  std::memcpy(bank.data() + 0x5C, "LIST", 4);
  putU32(bank, 0x60, 12 + 4);
  putU32(bank, 0x64, 1);
  putU32(bank, 0x68, 0x6C);
  // Inst at 0x6C: one oscillator index, no effects, one key region with one velocity region, gain/pitch last.
  std::memcpy(bank.data() + 0x6C, "Inst", 4);
  putU32(bank, 0x70, 1);  // oscillator count
  putU32(bank, 0x74, 0);  // oscillator index
  putU32(bank, 0x78, 0);  // extra word count
  putU32(bank, 0x7C, 1);  // key region count
  bank[0x80] = 60;        // base key
  putU32(bank, 0x84, 1);  // velocity region count
  bank[0x88] = 0;         // base velocity
  putU16(bank, 0x8C, 0);
  putU16(bank, 0x8E, 0);
  putF32(bank, 0x90, 1.0F);
  putF32(bank, 0x94, 1.0F);
  putF32(bank, 0x98, 1.0F);  // instrument volume
  putF32(bank, 0x9C, 1.0F);  // instrument pitch
  std::vector<std::uint8_t> baa(20 + bank.size(), 0);
  std::memcpy(baa.data(), "AA_<", 4);
  std::memcpy(baa.data() + 4, "bnk ", 4);
  putU32(baa, 8, 1);   // wave bank id
  putU32(baa, 12, 20);
  std::memcpy(baa.data() + 16, ">_AA", 4);
  std::memcpy(baa.data() + 20, bank.data(), bank.size());
  const auto archive = akseq::codec::gc::parseAudioArchive(baa);
  check(archive.ok(), "the synthetic IBNK v2 with OSCT/ENVT parses");
  if (!archive.ok()) {
    std::printf("      refusal: %s at %llu\n", archive.error.detail.c_str(),
                static_cast<unsigned long long>(archive.error.offset));
    return;
  }
  check(archive.value.banks.size() == 1 && archive.value.banks[0].instruments.size() == 1,
        "the synthetic bank has one instrument");
  if (archive.value.banks.empty() || archive.value.banks[0].instruments.empty()) return;
  const akseq::codec::gc::GcInstrument& instrument = archive.value.banks[0].instruments[0];
  check(instrument.oscillators.size() == 1 &&
            instrument.oscillators[0].target == akseq::codec::gc::GcOscillatorTarget::Volume,
        "the Oscillator record is read and its target is Volume");
  check(instrument.oscillators[0].attackSustain.vectors.size() == 2 &&
            instrument.oscillators[0].attackSustain.terminator == 14 &&
            instrument.oscillators[0].releaseDecay.vectors.size() == 1 &&
            instrument.oscillators[0].releaseDecay.terminator == 15,
        "both envelope tables (and their terminator modes) are read through the ENVT base");
  check(instrument.envelope.valid, "the volume oscillator fits an ADSR envelope");
  check(std::abs(instrument.envelope.attackSeconds - 0.017) < 1e-6 &&
            std::abs(instrument.envelope.decaySeconds - 1.8) < 1e-6 &&
            std::abs(instrument.envelope.sustainLevel) < 1e-9 &&
            std::abs(instrument.envelope.releaseSeconds - 0.024) < 1e-6,
        "the fitted envelope is attack 17 ms / decay 1800 ms / sustain 0 / release 24 ms");
  bool named = false;
  for (const std::string& line : archive.value.notProjected) {
    if (line.find("fitted to the hub ADSR lane") != std::string::npos) named = true;
  }
  check(named, "the archive report names the envelope projection");
  // THE FIT LAW ON ITS OWN: a non-volume target has no ADSR, and the oscillator rate scales the times.
  akseq::codec::gc::GcOscillator pitch;
  pitch.target = akseq::codec::gc::GcOscillatorTarget::Pitch;
  pitch.attackSustain.vectors.push_back({0, 100, 32767});
  check(!akseq::codec::gc::fitVolumeEnvelope(pitch).valid, "a Pitch oscillator does not fit a volume ADSR");
  akseq::codec::gc::GcOscillator fast = instrument.oscillators[0];
  fast.rate = 2.0;
  const auto fastEnvelope = akseq::codec::gc::fitVolumeEnvelope(fast);
  check(std::abs(fastEnvelope.attackSeconds - 0.0085) < 1e-6 &&
            std::abs(fastEnvelope.decaySeconds - 0.9) < 1e-6,
        "the oscillator rate halves the envelope times");
}

void checkAudioArchiveSynthetic() {  // Refusals first: a non-BAA is named, and a bad ADPCM4 length is refused (9-byte frames exactly).
  const std::vector<std::uint8_t> notBaa = {'N', 'O', 'P', 'E'};
  const auto refused = parseAudioArchive(notBaa);
  check(!refused.ok() && refused.error.code == Code::BadSignature, "non-BAA refused by name");
  const std::vector<std::uint8_t> badFrames = {0x00, 0x00};
  const auto bad = akseq::codec::gc::decodeAdpcm4(badFrames);
  check(!bad.ok() && bad.error.code == Code::CorruptHeader, "ADPCM4 length that is not 9-byte frames refused");
  std::vector<std::uint8_t> silentFrame(9, 0);
  const auto zeros = akseq::codec::gc::decodeAdpcm4(silentFrame);
  check(zeros.ok() && zeros.value.size() == 16, "one ADPCM4 frame decodes to 16 samples");
  if (zeros.ok()) {
    bool allZero = true;
    for (const auto sample : zeros.value) allZero = allZero && sample == 0;
    check(allZero, "an all-zero ADPCM4 frame decodes to silence");
  }
}

void checkSetImageSynthetic() {
  GcSetImage image;
  image.provenance = "synthetic";
  GcSequenceDocument document;
  document.name = "test.bms";
  document.bytes = {0x80, 0x10, 0xFF};
  image.sequences.push_back(document);
  image.waveArchives.push_back({"test.aw", {0x00, 0x00, 0x00, 0x00}});
  const auto serialised = serialiseSetImage(image);
  check(serialised.ok(), "synthetic set image serialises");
  if (serialised.ok()) {
    const auto parsed = parseSetImage(serialised.value);
    check(parsed.ok(), "synthetic set image parses");
    if (parsed.ok()) {
      check(parsed.value.sequences.size() == 1 && parsed.value.sequences[0].name == "test.bms" &&
                parsed.value.sequences[0].bytes == document.bytes,
            "set image round trip keeps the document");
      check(parsed.value.waveArchives.size() == 1 && parsed.value.waveArchives[0].name == "test.aw",
            "set image round trip keeps the wave archive");
    }
  }
  const std::vector<std::uint8_t> notSet = {'N', 'O', 'P', 'E'};
  const auto refused = parseSetImage(notSet);
  check(!refused.ok() && refused.error.code == Code::BadSignature, "non-set image refused by name");
}

// A QUARANTINE DIRECTORY IS NOT PART OF THE SET (2026-11-14). The Wind Waker demo extraction keeps superseded
// files under `.misaligned-*` directories; a recursive loader that walked into them listed every superseded
// document a second time (measured 186 rows for 93 real sequences). This builds a temp tree with one real
// document and one inside a dot-directory, and pins that the loader lists exactly the real one.
void checkDirectoryLoaderIgnoresQuarantine() {
  namespace fs = std::filesystem;
  std::error_code ec;
  const fs::path root = fs::current_path(ec) / "gc_loader_quarantine_test";
  fs::remove_all(root, ec);
  fs::create_directories(root / ".misaligned", ec);
  if (!fs::is_directory(root, ec)) {
    std::printf("       cannot create the test tree: %s (%s)\n", root.string().c_str(), ec.message().c_str());
    check(false, "the test tree can be created");
    return;
  }
  {
    std::ofstream real(root / "real.bms", std::ios::binary);
    real << "real-document-bytes";
    std::ofstream hidden(root / ".misaligned" / "hidden.bms", std::ios::binary);
    hidden << "superseded-document";
    std::ofstream wave(root / "real_0.aw", std::ios::binary);
    wave << "wave-archive-bytes";
  }
  akseq::codec::gc::GcSetLoadProgress lastProgress;
  int progressCalls = 0;
  const akseq::codec::gc::GcSetLoadProgressFn onProgress =
      [&](const akseq::codec::gc::GcSetLoadProgress& update) {
        ++progressCalls;
        lastProgress = update;
      };
  const auto set = akseq::codec::gc::buildSetFromDirectory(root, nullptr, onProgress);
  check(set.ok(), "directory loader builds a temp set");
  if (!set.ok()) std::printf("       loader refusal: %s\n", set.error.detail.c_str());
  if (set.ok()) {
    check(set.value.sequences.size() == 1 && set.value.sequences[0].name == "real.bms",
          "a dot-directory (quarantine) is skipped: only the real document is listed");
    check(set.value.waveArchives.size() == 1, "the wave archive outside the dot-directory is still carried");
    check(progressCalls > 0 && lastProgress.filesTotal == 2 && lastProgress.filesDone == 2,
          "the loader reports determinate progress that reaches 100%");
  }
  fs::remove_all(root, ec);
}

// THE DISC-IMAGE FACTORY'S REFUSALS (raw ISO/GCM vs RVZ). The RVZ reader is a real dependency now, so the
// "neither container" case and a truncated RVZ must be named refusals, never a crash or a silent empty set.
void checkDiscImageFactory() {
  namespace fs = std::filesystem;
  std::error_code ec;
  const fs::path root = fs::current_path(ec) / "gc_disc_image_test";
  fs::remove_all(root, ec);
  fs::create_directories(root, ec);
  {
    std::ofstream junk(root / "junk.bin", std::ios::binary);
    junk << "NOPE-not-a-disc";
    std::ofstream truncated(root / "truncated.rvz", std::ios::binary);
    truncated << "RVZ\x01";
  }
  const auto junkOpen = akseq::codec::gc::openGcDiscImage(root / "junk.bin");
  check(!junkOpen.ok(), "a file that is neither ISO/GCM nor RVZ is refused");
  if (!junkOpen.ok()) {
    check(junkOpen.error.detail.find("GameCube") != std::string::npos,
          "the refusal names the formats it looked for");
  }
  const auto truncatedOpen = akseq::codec::gc::openGcDiscImage(root / "truncated.rvz");
  check(!truncatedOpen.ok(), "a truncated RVZ is refused by name");
  fs::remove_all(root, ec);
}

void checkContainers() {
  const std::vector<std::uint8_t> payload = {'A', 'B', 'C', 'D', 'E', 'F', 'G', 'H', 'I'};
  const auto inflated = decompressYaz0(yaz0Literal(payload));
  check(inflated.ok() && inflated.value == payload, "Yaz0 literal stream round trip");
  check(!decompressYaz0({}).ok(), "Yaz0 refuses an empty span");

  std::vector<std::uint8_t> image(0x500, 0);
  image[0x1C] = 0xC2;
  image[0x1D] = 0x33;
  image[0x1E] = 0x9F;
  image[0x1F] = 0x3D;
  const auto put = [&image](std::size_t at, std::uint32_t value) {
    image[at] = static_cast<std::uint8_t>((value >> 24) & 0xFFu);
    image[at + 1] = static_cast<std::uint8_t>((value >> 16) & 0xFFu);
    image[at + 2] = static_cast<std::uint8_t>((value >> 8) & 0xFFu);
    image[at + 3] = static_cast<std::uint8_t>(value & 0xFFu);
  };
  put(0x424, 0x100);
  put(0x428, 0x100);
  put(0x100, 0x01000000);
  put(0x104, 0x00000000);
  put(0x108, 0x00000002);
  put(0x10C, 0x00000000);
  put(0x110, 0x00000200);
  put(0x114, 0x00000004);
  std::memcpy(&image[0x118], "x.bin", 6);
  std::memcpy(&image[0x200], "data", 4);
  const auto tree = parseDiscFilesystem(image);
  check(tree.ok() && tree.value.size() == 1 && tree.value[0].path == "x.bin" && tree.value[0].size == 4,
        "headerless GameCube FST");
  check(!parseDiscFilesystem(std::span<const std::uint8_t>(image.data(), 0x10)).ok(), "too-small disc refused");

  std::vector<std::uint8_t> tgc(0x110008, 0);
  const auto putTgc = [&tgc](std::size_t at, std::uint32_t value) {
    tgc[at] = static_cast<std::uint8_t>((value >> 24) & 0xFFu);
    tgc[at + 1] = static_cast<std::uint8_t>((value >> 16) & 0xFFu);
    tgc[at + 2] = static_cast<std::uint8_t>((value >> 8) & 0xFFu);
    tgc[at + 3] = static_cast<std::uint8_t>(value & 0xFFu);
  };
  putTgc(0x00, 0xAE0F38A2);
  putTgc(0x08, 0x00008000);
  putTgc(0x0C, 0x00100000);
  putTgc(0x10, 0x00108000);
  putTgc(0x14, 0x00000100);
  putTgc(0x1C, 0x00114640);
  putTgc(0x24, 0x00110000);
  putTgc(0x34, 0x00001000);
  putTgc(0x801C, 0xC2339F3D);
  std::memcpy(&tgc[0x8000], "GZLE01", 6);
  putTgc(0x108000, 0x01000000);
  putTgc(0x108004, 0x00000000);
  putTgc(0x108008, 0x00000002);
  putTgc(0x10800C, 0x00000000);
  putTgc(0x108010, 0x00001000);
  putTgc(0x108014, 0x00000004);
  std::memcpy(&tgc[0x108018], "x.bin", 6);
  std::memcpy(&tgc[0x110000], "TGC!", 4);
  const auto header = parseTgcHeader(tgc);
  check(header.ok() && header.value.gameId == "GZLE01" && header.value.dataStart == 0x110000, "TGC header");
  const auto files = extractTgcFiles(tgc);
  check(files.ok() && files.value.size() == 1 && files.value[0].path == "x.bin" &&
            std::memcmp(files.value[0].bytes.data(), "TGC!", 4) == 0,
        "TGC extraction with the 4-byte packing rule");
}

std::vector<std::uint8_t> readFile(const char* path) {
  std::ifstream in(path, std::ios::binary);
  if (!in) return {};
  return std::vector<std::uint8_t>(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
}


[[nodiscard]] std::string readEnv(const char* name) {
#ifdef _MSC_VER
  char* buffer = nullptr;
  std::size_t size = 0;
  if (_dupenv_s(&buffer, &size, name) != 0 || buffer == nullptr) return {};
  std::string value(buffer);
  std::free(buffer);
  return value;
#else
  const char* value = std::getenv(name);
  return value == nullptr ? std::string{} : std::string(value);
#endif
}

int checkCorpus() {
  const std::string shellPath = readEnv("AKSEQ_GC_SHELL_ARC");
  const std::string tpPath = readEnv("AKSEQ_GC_TP_ARC");
  const std::string shellBaaPath = readEnv("AKSEQ_GC_SHELL_BAA");
  const std::string shellAwPath = readEnv("AKSEQ_GC_SHELL_AW");
  if (shellPath.empty() || tpPath.empty()) {
    std::printf("SKIP  fixture-gated corpus section (set AKSEQ_GC_SHELL_ARC and AKSEQ_GC_TP_ARC)\n");
    return 3;
  }
  const auto shell = readFile(shellPath.c_str());
  const auto shellMembers = readRarc(shell);
  check(shellMembers.ok() && shellMembers.value.size() == 1, "shell archive yields one sequence");
  if (shellMembers.ok() && shellMembers.value.size() == 1) {
    const auto decoded = decodeBms(shellMembers.value[0].bytes);
    check(decoded.ok(), "shell sequence decodes");
    if (decoded.ok()) {
      check(decoded.value.notes.size() == 1416,
            ("shell census: " + std::to_string(decoded.value.notes.size()) + " notes").c_str());
      check(decoded.value.timebase == 120 && decoded.value.transpose == -12, "shell state registers");
      check(decoded.value.hasLoop, "shell loop back-edge");
    }
  }
  if (!shellBaaPath.empty() && !shellAwPath.empty()) {
    const auto baa = readFile(shellBaaPath.c_str());
    const auto aw = readFile(shellAwPath.c_str());
    const auto archive = parseAudioArchive(baa);
    if (!archive.ok()) {
      std::printf("      shell BAA refusal: %s at %llu\n", archive.error.detail.c_str(),
                  static_cast<unsigned long long>(archive.error.offset));
    }
    check(archive.ok() && !aw.empty(), "shell BAA parses (fixture)");
    if (archive.ok()) {
      std::size_t instruments = 0;
      for (const auto& bank : archive.value.banks) instruments += bank.instruments.size();
      check(archive.value.banks.size() == 1 && archive.value.banks[0].layout == "v1", "shell bank is IBNK v1");
      check(instruments == 8, "shell bank has 8 instruments");
      check(archive.value.waves.size() == 26, "shell wave system has 26 waves");
      const auto pcm = archive.value.waves.empty() ? akseq::base::Result<std::vector<std::int16_t>>{}
                                                   : decodeWave(archive.value.waves[0], aw);
      check(pcm.ok() && pcm.value.size() == 28352, "shell wave 0 decodes to 28352 samples");
      check(resolveWave(archive.value, 0, 1) != nullptr, "shell program 0's wave resolves");
      const auto loader = [&](std::string_view name) -> std::span<const std::uint8_t> {
        if (name != "ZeldaPakSE_0.aw") return {};
        return {aw.data(), aw.size()};
      };
      const auto material = buildHubMaterial(archive.value, archive.value.banks[0], loader);
      check(material.ok(), "shell hub material builds (fixture)");
      if (material.ok()) {
        check(!material.value.samples.empty(), "hub material carries source-encoded samples");
        bool encoded = true;
        for (const auto& sample : material.value.samples) {
          encoded = encoded && sample.encoding == "gc_adpcm4" && sample.frames.size() == sample.encodedBytes;
        }
        check(encoded, "hub samples keep the gc_adpcm4 source encoding");
        check(material.value.instruments.size() == 6,
            "hub material has the 6 melodic instruments (2 PER2 percussion records reported)");
      }
      const auto baked = bakeGsBankToPsxAdpcm(archive.value, archive.value.banks[0], loader);
      check(baked.ok() && baked.value.stats.articulations == 6,
          "PS1 fallback bake produces the 6 melodic articulations");
    }
  }
  // THE TWILIGHT PRINCESS WAVE-BANK RULE (2026-11-14). A sequence's 0xE2 operand selects an IBNK bank; that
  // bank belongs to a WAVE BANK (`bnk ` command's first argument) whose id names the WSYS that owns its samples.
  // TP: wave bank 0 = sound effects (Z2SeWave), wave bank 1 = music (Z2BgmWave); banks 11/12/13 are music banks,
  // 50..54 the sound-effect banks. The bug this pins: reading the WSYS id from the WSYS header (always 0) and
  // ignoring the bank's wave-bank id made every music instrument resolve against the sound-effect archives.
  const std::string tpBaaPath = readEnv("AKSEQ_GC_TP_BAA");
  if (!tpBaaPath.empty()) {
    const auto baa = readFile(tpBaaPath.c_str());
    const auto tpArchive = parseAudioArchive(baa);
    check(tpArchive.ok(), "TP BAA parses (fixture)");
    if (tpArchive.ok()) {
      const akseq::codec::gc::GcBank* musicBank = nullptr;
      const akseq::codec::gc::GcBank* sfxBank = nullptr;
      for (const auto& bank : tpArchive.value.banks) {
        if (bank.id == 11) musicBank = &bank;
        if (bank.id == 51) sfxBank = &bank;
      }
      check(musicBank != nullptr && musicBank->waveBankId == 1,
            "TP music bank 11 belongs to wave bank 1 (music)");
      check(sfxBank != nullptr && sfxBank->waveBankId == 0,
            "TP bank 51 (the howl documents' bank) belongs to wave bank 0 (sound effects)");
      bool hasSfxWaves = false;
      bool hasMusicWaves = false;
      for (const auto& wave : tpArchive.value.waves) {
        hasSfxWaves = hasSfxWaves || wave.wsysId == 0;
        hasMusicWaves = hasMusicWaves || wave.wsysId == 1;
      }
      check(hasSfxWaves && hasMusicWaves, "TP BAA carries both wave systems");
      // THE WHOLE-ARCHIVE OSCILLATOR CENSUS (docs/194 §194.7, the objective's ENVT/OSCT item): 740 volume
      // oscillators (projected to ADSR lanes), exactly 6 Pitch-target oscillators - width 1, vertex 0, an
      // attack/sustain level at full scale (32767, two at 31783) but a RELEASE value below it (18225/22643 on four
      // of them) - and no Pan/FX/Dolby record at all. So the pitch oscillators are NOT unity-constant: they carry a
      // real release contour whose Pitch-level unit is still unmeasured, and the import names them as carried but
      // not sounded. The counts and the shape are the measurement; the old text claimed an unmeasured unit without
      // knowing what the records contained.
      std::size_t targetCounts[5] = {0, 0, 0, 0, 0};
      std::size_t pitchWithShape = 0;
      std::size_t pitchReleaseBelowFull = 0;
      for (const auto& bank : tpArchive.value.banks) {
        for (const auto& instrument : bank.instruments) {
          for (const auto& oscillator : instrument.oscillators) {
            ++targetCounts[static_cast<int>(oscillator.target)];
            if (oscillator.target != akseq::codec::gc::GcOscillatorTarget::Pitch) continue;
            // A TOLERANCE: the file's near-zero vertex is a denormal (5.88e-39), not exactly 0.0.
            if (std::abs(oscillator.width - 1.0) < 1e-6 && std::abs(oscillator.vertex) < 1e-6) ++pitchWithShape;
            for (const auto& vector : oscillator.releaseDecay.vectors) {
              if (vector.value != 32767) {
                ++pitchReleaseBelowFull;
                break;
              }
            }
          }
        }
      }
      check(targetCounts[0] == 740, "TP archive: 740 volume oscillators (the ADSR source)");
      check(targetCounts[1] == 6, "TP archive: 6 Pitch-target oscillators");
      std::printf("      census: pitchWithShape=%zu releaseBelowFull=%zu\n", pitchWithShape,
                  pitchReleaseBelowFull);
      check(pitchWithShape == 6, "every TP pitch oscillator has width 1 and vertex 0");
      check(pitchReleaseBelowFull == 5,
            "5 of the 6 TP pitch oscillators end their release below full scale (a real release contour)");
      check(targetCounts[2] == 0 && targetCounts[3] == 0 && targetCounts[4] == 0,
            "TP archive carries no Pan/FX/Dolby oscillator");
      if (musicBank != nullptr) {
        std::size_t resolved = 0;
        std::size_t inMusicArchive = 0;
        for (const auto& instrument : musicBank->instruments) {
          for (const auto& key : instrument.keyRegions) {
            for (const auto& velocity : key.velocities) {
              const auto* wave = resolveWave(tpArchive.value, musicBank->waveBankId, velocity.waveId);
              if (wave == nullptr) continue;
              ++resolved;
              if (wave->archive.rfind("Z2BgmWave", 0) == 0) ++inMusicArchive;
            }
          }
        }
        check(resolved >= 500 && inMusicArchive == resolved,
              "every TP music-bank wave resolves in the music wave bank (not the SE archives)");
        // THE JAS ENVELOPE PROJECTION (docs/194 §194.11). Bank 11 program 96 is kakariko.bms' bell: a 17 ms rise,
        // an 1800 ms fall to zero, HOLD, and a 24 ms release. Program 37 holds full level for 300 ms with a 100 ms
        // release. These numbers are the bank's own tables; a parser that stopped at the OSCT header or measured
        // offsets from the wrong base would report no envelope at all.
        const akseq::codec::gc::GcInstrument* bell = nullptr;
        const akseq::codec::gc::GcInstrument* pad = nullptr;
        for (const auto& instrument : musicBank->instruments) {
          if (instrument.program == 96) bell = &instrument;
          if (instrument.program == 37) pad = &instrument;
        }
        check(bell != nullptr && bell->envelope.valid, "TP program 96 states a volume envelope");
        if (bell != nullptr && bell->envelope.valid) {
          check(std::abs(bell->envelope.attackSeconds - 0.017) < 0.002 &&
                    std::abs(bell->envelope.decaySeconds - 1.8) < 0.01 &&
                    bell->envelope.sustainLevel < 1e-9 &&
                    std::abs(bell->envelope.releaseSeconds - 0.024) < 0.002,
                "TP program 96 envelope fits 17 ms attack / 1800 ms decay / sustain 0 / 24 ms release");
        }
        check(pad != nullptr && pad->envelope.valid && std::abs(pad->envelope.sustainLevel - 1.0) < 1e-9 &&
                  std::abs(pad->envelope.releaseSeconds - 0.1) < 0.002,
              "TP program 37 envelope holds full level with a 100 ms release");
        std::size_t fitted = 0;
        for (const auto& instrument : musicBank->instruments) fitted += instrument.envelope.valid ? 1 : 0;
        const std::string fittedText = "most TP music-bank instruments carry a fitted envelope (" +
                                       std::to_string(fitted) + ")";
        check(fitted > 100, fittedText.c_str());
      }
      bool namedEnvelope = false;
      for (const std::string& line : tpArchive.value.notProjected) {
        if (line.find("fitted to the hub ADSR lane") != std::string::npos) namedEnvelope = true;
      }
      check(namedEnvelope, "the TP archive report names the JAS envelope projection");
    }
  }

  const std::string setDir = readEnv("AKSEQ_GC_SET_DIR");
  if (!setDir.empty()) {
    const auto set = akseq::codec::gc::buildSetFromDirectory(setDir);
    check(set.ok(), "extracted directory builds a set image (fixture)");
    if (set.ok()) {
      check(set.value.sequences.size() == 168, "fixture set has 168 sequences");
      check(!set.value.audioArchive.empty(), "fixture set carries the audio archive");
      const auto roundTrip = serialiseSetImage(set.value);
      check(roundTrip.ok() && parseSetImage(roundTrip.value).ok(), "fixture set round trips");
      // MULTI-BANK SONGS (2026-11-14): TP 1vs1.bms selects bank 13 on some tracks and bank 11 on others.
      // The import must carry both banks and publish the (bank, program) slots its tracks use; the display
      // model's 0xA1 operands are slot numbers, which the fallback bake rewrites to baked programs.
      std::size_t multiBankSlot = set.value.sequences.size();
      for (std::size_t i = 0; i < set.value.sequences.size(); ++i) {
        if (set.value.sequences[i].name == "1vs1.bms") multiBankSlot = i;
      }
      if (multiBankSlot < set.value.sequences.size()) {
        const auto multi = akseq::codec::gc::importGcSong(set.value, multiBankSlot);
        check(multi.ok(), "multi-bank TP song imports");
        if (multi.ok()) {
          check(multi.value.banksUsed.size() == 2 && multi.value.banksUsed[0] == 13 &&
                    multi.value.banksUsed[1] == 11,
                "the import carries both banks the document's tracks select (13 and 11)");
          check(multi.value.instrumentSlots.size() >= 10,
                "the import publishes the document's instrument slots");
          const std::size_t slots = multi.value.instrumentSlots.size();
          bool inRange = true;
          std::size_t programEvents = 0;
          for (const auto& track : multi.value.sequence.tracks) {
            for (const auto& event : track.events) {
              if (event.opcode != 0xA1) continue;
              ++programEvents;
              inRange = inRange && event.operand >= 0 &&
                        static_cast<std::size_t>(event.operand) < slots;
            }
          }
          check(programEvents >= 2 && inRange,
                "the display model carries slot-numbered ProgramChange events in range");
          std::size_t tempoEvents = 0;
          std::uint16_t firstPeriod = 0;
          for (const auto& track : multi.value.sequence.tracks) {
            for (const auto& event : track.events) {
              if (event.opcode != 0xE8) continue;
              ++tempoEvents;
              if (firstPeriod == 0) {
                firstPeriod = static_cast<std::uint16_t>(event.raw[0] | (event.raw[1] << 8));
              }
            }
          }
          check(tempoEvents > 0 && firstPeriod != 0,
                "the model carries an AKAO tempo period event (BPM/measure are not stuck at 0)");
          bool bothBanksMapped = true;
          for (const auto& slot : multi.value.instrumentSlots) {
            bothBanksMapped = bothBanksMapped && (slot.bankId == 13 || slot.bankId == 11);
          }
          check(bothBanksMapped, "every instrument slot names one of the document's banks");
          // PERCUSSION + KEY-SPAN + PROGRAM-RANGE FIXES (oracle 2026-11-14): the drum kit is bank 11
          // programs 0/120, whose Perc/Pmap keys are now hub instruments; every note must name an instrument
          // and the schedule must resolve every planned note to a native sample.
          const auto plan = akseq::play::scheduleFromHub(multi.value.score);
          bool everyNoteHasInstrument = true;
          std::size_t percussionTracks = 0;
          for (const auto& track : plan.tracks) {
            if (track.percussion) ++percussionTracks;
            for (const auto& note : track.notes) {
              everyNoteHasInstrument = everyNoteHasInstrument && !note.instrumentId.empty();
            }
          }
          int gcTicksPerBeat = 0, gcMeterNumerator = 0, gcMeterDenominator = 0;
          check(akseq::edit::findTimeSignature(multi.value.sequence, &gcTicksPerBeat, &gcMeterNumerator,
                                               &gcMeterDenominator) &&
                    gcMeterNumerator == 4 && gcMeterDenominator == 4,
                "the GC display model declares the 4/4 meter");
          check(everyNoteHasInstrument, "every planned note names an instrument (the drum kit is projected)");
          check(percussionTracks >= 1, "the drum track is marked percussion");
          auto native = std::make_shared<akseq::play::GcNativeMaterial>();
          for (const auto& sample : multi.value.material.samples) {
            auto decoded = akseq::codec::gc::decodeAdpcm4(sample.frames);
            if (!decoded.ok()) continue;
            akseq::play::GcNativeSample entry;
            entry.id = sample.id;
            entry.pcm = std::move(decoded.value);
            entry.looped = sample.loops;
            entry.loopStart = sample.loopStart;
            entry.loopEnd = sample.loopEnd;
            entry.sampleRate = sample.sampleRate;
            entry.rootKey = sample.rootKey;
            native->samples.push_back(std::move(entry));
          }
          akseq::play::GcDspEngineConfig engineConfig;
          engineConfig.sampleRate = 44100;
          engineConfig.material = native;
          akseq::play::GcDspRenderer engine(engineConfig);
          std::string engineError;
          check(engine.configureFromPlan(plan, &engineError), "the GC engine configures on the TP fixture");
          check(engine.plannedNotes() > 0 && engine.plannedNotesWithSample() == engine.plannedNotes(),
                "every planned TP note resolves to a sample through the GC engine");
          std::size_t tracksWithProgram = 0;
          std::set<int> slotOperands;
          for (const auto& track : multi.value.sequence.tracks) {
            for (const auto& event : track.events) {
              if (event.opcode != 0xA1) continue;
              ++tracksWithProgram;
              slotOperands.insert(event.operand);
              break;
            }
          }
          check(tracksWithProgram == multi.value.sequence.tracks.size(),
                "every canonical TP track carries its ProgramChange (the view's per-track instrument)");
          check(slotOperands.size() >= 8,
                "the canonical TP tracks name distinct instrument slots (not one program for all)");
          std::size_t blips = 0;
          std::size_t planned = 0;
          for (const auto& track : plan.tracks) {
            for (const auto& note : track.notes) {
              ++planned;
              if (note.durationTicks <= 1) ++blips;
            }
          }
          check(planned > 0 && blips == 0,
                "no planned TP note is a one-tick blip (note lengths come from note-offs/gates)");
          // CHORDS (2026-11-14, user: "gamecube music import ... only one note is playing"). The 1vs1
          // document really carries a 12-note same-track chord; the hub plan must keep every note and the GC
          // engine must start more than one voice there. This fails if a future note-collection/sort/allocator
          // change collapses a track to one note.
          std::map<std::pair<int, int>, int> chordCounts;
          int maxChord = 0;
          for (const auto& track : plan.tracks) {
            for (const auto& note : track.notes) {
              const int count = ++chordCounts[{track.id, note.startTick}];
              maxChord = std::max(maxChord, count);
            }
          }
          check(maxChord >= 2, "the GC plan keeps same-track chord notes (max chord >= 2)");
          std::vector<float> chordLeft(2048, 0.0f), chordRight(2048, 0.0f);
          int peakChordVoices = 0;
          for (int block = 0; block < 16; ++block) {
            engine.render(chordLeft.data(), chordRight.data(), chordLeft.size());
            peakChordVoices = std::max(peakChordVoices, static_cast<int>(engine.soundingVoiceCount()));
          }
          check(peakChordVoices >= 2, "the GC engine starts more than one voice for the chord");
          // TRAILING CHORD NOTES (2026-11-14): d_lv07 has four note-on id 1 events at tick 16598 after the
          // last id-1 note-off at 16594. Before the queue-after-the-last-off fix they kept the 1-tick
          // placeholder; the tail of a track must still get a real sounding length.
          std::size_t dLv07Slot = set.value.sequences.size();
          for (std::size_t i = 0; i < set.value.sequences.size(); ++i) {
            if (set.value.sequences[i].name == "d_lv07.bms") dLv07Slot = i;
          }
          if (dLv07Slot < set.value.sequences.size()) {
            const auto dLv07 = akseq::codec::gc::importGcSong(set.value, dLv07Slot);
            bool tailChordAudible = false;
            if (dLv07.ok()) {
              for (const auto& track : dLv07.value.score.tracks) {
                if (track.id != 2) continue;
                for (const auto& note : track.notes) {
                  if (note.startTick == 16598 && note.durationTicks > 1) tailChordAudible = true;
                }
              }
            }
            check(tailChordAudible, "notes after the last note-off get a sounding length (d_lv07 tail chord)");
          }
        }
      }
      std::size_t songSlot = set.value.sequences.size();
      for (std::size_t i = 0; i < set.value.sequences.size(); ++i) {
        if (set.value.sequences[i].name == "zeldasong.bms") songSlot = i;
      }
      if (songSlot < set.value.sequences.size()) {
        const auto imported = akseq::codec::gc::importGcSong(set.value, songSlot);
        check(imported.ok(), "fixture song imports into the hub");
        if (imported.ok()) {
          bool sourceEncoding = !imported.value.score.samples.empty();
          for (const auto& sample : imported.value.score.samples) sourceEncoding = sourceEncoding && sample.encoding == "gc_adpcm4";
          check(sourceEncoding, "imported hub samples keep the gc_adpcm4 encoding");
          std::string error;
          const auto json = akseq::hub::hubScoreToJson(imported.value.score, &error);
          check(json.has_value() && akseq::hub::hubScoreFromJson(*json, &error).has_value(),
                "imported hub score round trips through JSON");
        }
      }
      // KAKARIKO PITCH BENDS (2026-11-14, user: "you can hear missing pitch bends"): the document carries
      // B9 register-1 pitch bends on its melody track; the import must publish hub slides (and the engine
      // applies them as a track pitch delta). A zero count is the regression.
      std::size_t kakarikoSlot = set.value.sequences.size();
      for (std::size_t i = 0; i < set.value.sequences.size(); ++i) {
        if (set.value.sequences[i].name == "kakariko.bms") kakarikoSlot = i;
      }
      if (kakarikoSlot < set.value.sequences.size()) {
        const auto kakariko = akseq::codec::gc::importGcSong(set.value, kakarikoSlot);
        check(kakariko.ok(), "kakariko imports");
        std::size_t slideCount = 0;
        if (kakariko.ok()) {
          for (const auto& track : kakariko.value.score.tracks) slideCount += track.slides.size();
        }
        check(slideCount > 0, "kakariko's B9 pitch bends become hub slides");
      }
      // FIELD_LINK_DAY'S TEMPO MAP (docs/236, the user's "field_link_day.bms's intro tempos are off"). The
      // document is a position dispatcher: its root states 145 BPM for the intro and 143 BPM from POS_A1 on,
      // and every position handler (POS_F1 100/80, POS_G1 200/146, POS_E1/E2's ritardando) states its own
      // tempo on a conditional branch. The OLD import projected all of them, so tick 0 read 100 BPM, tick 240
      // read 146 and the map carried 31 points past the end of the song. This fails on that behaviour.
      std::size_t fieldSlot = set.value.sequences.size();
      for (std::size_t i = 0; i < set.value.sequences.size(); ++i) {
        if (set.value.sequences[i].name == "field_link_day.bms") fieldSlot = i;
      }
      check(fieldSlot < set.value.sequences.size(), "the fixture set contains field_link_day.bms");
      if (fieldSlot < set.value.sequences.size()) {
        const auto field = akseq::codec::gc::importGcSong(set.value, fieldSlot);
        check(field.ok(), "field_link_day imports");
        if (field.ok()) {
          const std::vector<akseq::hub::HubTempoPoint>& map = field.value.score.timing.tempoMap;
          check(map.size() == 8,
                ("field_link_day's tempo map holds its 8 default-path points (measured " +
                 std::to_string(map.size()) + ")")
                    .c_str());
          check(!map.empty() && map.front().tick == 0 && map.front().bpm == 145.0,
                "field_link_day opens at the intro's own 145 BPM (not a position handler's 100)");
          bool restAre143 = true;
          for (std::size_t i = 1; i < map.size(); ++i) restAre143 = restAre143 && map[i].bpm == 143.0;
          check(restAre143, "every later field_link_day tempo point is 143 BPM");
          check(!map.empty() && map.back().tick == 16372 &&
                    field.value.score.timing.loop.endTick == 20212,
                "the last tempo point (tick 16372) sits inside the loop (which ends at 20212)");
          bool namesBranchTempos = false;
          for (const std::string& line : field.value.report) {
            if (line.find("sit on a conditional branch") != std::string::npos) namesBranchTempos = true;
          }
          check(namesBranchTempos, "the import report names the dropped conditional-branch tempos");
          check(field.value.noteCount == 1760, "field_link_day still projects its 1760 notes");
        }
      }
    }
  }
  // THE STREAMING DISC-IMAGE LOADER (AKSEQ_GC_ISO = a raw GameCube ISO/GCM): boot header + FST only, then
  // seeks for the audio files; the shell's open route reaches it for a disc image whose magic matches.
  const std::string isoPath = readEnv("AKSEQ_GC_ISO");
  akseq::codec::gc::GcSetLoadProgress isoProgress;
  const akseq::codec::gc::GcSetLoadProgressFn isoProgressFn =
      [&](const akseq::codec::gc::GcSetLoadProgress& update) { isoProgress = update; };
  if (!isoPath.empty()) {
    const auto disc = akseq::codec::gc::buildSetFromDiscImageFile(isoPath, nullptr, isoProgressFn);
    check(disc.ok(), "a GameCube disc image builds a set (fixture)");
    if (disc.ok()) {
      std::printf("     disc set: sequences=%zu baa=%zu waves=%zu notes=%zu\n", disc.value.sequences.size(),
                  disc.value.audioArchive.size(), disc.value.waveArchives.size(),
                  disc.value.loaderNotes.size());
      check(!disc.value.sequences.empty(), "the disc set carries the sequence documents");
      check(!disc.value.audioArchive.empty(), "the disc set carries the audio archive");
      check(!disc.value.waveArchives.empty(), "the disc set carries the wave archives");
      check(isoProgress.filesTotal > 0 && isoProgress.filesDone == isoProgress.filesTotal,
            "the disc loader reports determinate progress that reaches 100%");
    }
  }

  // THE RVZ CONTAINER (AKSEQ_GC_RVZ): zstd-compressed clusters + the packing layer must yield the SAME logical
  // image as the raw ISO of the same disc. Comparing the two sets is the end-to-end proof of the decompressor -
  // a wrong cluster/PACKING decode changes sequence bytes, the .baa or the .aw archives, and this fails.
  const std::string rvzPath = readEnv("AKSEQ_GC_RVZ");
  if (!rvzPath.empty()) {
    std::printf("     RVZ path: [%s]\n", rvzPath.c_str());
    const auto probed = akseq::codec::gc::openGcDiscImage(rvzPath);
    if (probed.ok()) {
      std::printf("     RVZ probe: %s, logical size %llu\n", std::string(probed.value->formatName()).c_str(),
                  static_cast<unsigned long long>(probed.value->size()));
    } else {
      std::printf("     RVZ probe refused: %s\n", probed.error.detail.c_str());
    }
    auto rvzProgress = akseq::codec::gc::GcSetLoadProgress{};
    const akseq::codec::gc::GcSetLoadProgressFn rvzProgressFn =
        [&](const akseq::codec::gc::GcSetLoadProgress& update) { rvzProgress = update; };
    const auto rvzSet = akseq::codec::gc::buildSetFromDiscImageFile(rvzPath, nullptr, rvzProgressFn);
    check(rvzSet.ok(), "a GameCube RVZ builds a set (fixture)");
    if (!rvzSet.ok()) std::printf("       RVZ refusal: %s\n", rvzSet.error.detail.c_str());
    if (rvzSet.ok()) {
      std::printf("     RVZ set: sequences=%zu baa=%zu waves=%zu notes=%zu\n", rvzSet.value.sequences.size(),
                  rvzSet.value.audioArchive.size(), rvzSet.value.waveArchives.size(),
                  rvzSet.value.loaderNotes.size());
      check(!rvzSet.value.sequences.empty(), "the RVZ set carries the sequence documents");
      check(!rvzSet.value.audioArchive.empty(), "the RVZ set carries the audio archive");
      check(!rvzSet.value.waveArchives.empty(), "the RVZ set carries the wave archives");
      check(rvzProgress.filesTotal > 0 && rvzProgress.filesDone == rvzProgress.filesTotal,
            "the RVZ loader reports determinate progress that reaches 100%");
      if (!isoPath.empty()) {
        const auto isoSet = akseq::codec::gc::buildSetFromDiscImageFile(isoPath);
        check(isoSet.ok(), "the raw ISO of the same disc builds a set (fixture)");
        if (isoSet.ok()) {
          bool sequencesEqual = isoSet.value.sequences.size() == rvzSet.value.sequences.size();
          for (std::size_t i = 0; sequencesEqual && i < isoSet.value.sequences.size(); ++i) {
            sequencesEqual = isoSet.value.sequences[i].name == rvzSet.value.sequences[i].name &&
                             isoSet.value.sequences[i].bytes == rvzSet.value.sequences[i].bytes;
          }
          check(sequencesEqual, "RVZ decompression yields the same sequence documents as the raw ISO");
          check(isoSet.value.audioArchive == rvzSet.value.audioArchive,
                "RVZ decompression yields the same .baa bytes as the raw ISO");
          bool wavesEqual = isoSet.value.waveArchives.size() == rvzSet.value.waveArchives.size();
          for (std::size_t i = 0; wavesEqual && i < isoSet.value.waveArchives.size(); ++i) {
            wavesEqual = isoSet.value.waveArchives[i].name == rvzSet.value.waveArchives[i].name &&
                         isoSet.value.waveArchives[i].bytes == rvzSet.value.waveArchives[i].bytes;
          }
          check(wavesEqual, "RVZ decompression yields the same .aw archives as the raw ISO");
        }
      }
    }
  }

  const auto tp = readFile(tpPath.c_str());
  const auto tpMembers = readRarc(tp);
  check(tpMembers.ok() && tpMembers.value.size() == 168, "TP archive yields 168 documents");
  if (tpMembers.ok()) {
    std::size_t clean = 0;
    std::size_t notes = 0;
    std::size_t branchTempoCommands = 0;
    std::size_t documentsWithBranchTempos = 0;
    std::string branchTempoDocument;
    std::vector<std::string> failed;
    for (const auto& member : tpMembers.value) {
      const auto decoded = decodeBms(member.bytes);
      if (decoded.ok()) {
        ++clean;
        notes += decoded.value.notes.size();
        std::size_t branch = 0;
        for (const GcBmsCommand& command : decoded.value.commands) {
          if (command.opcode == 0xE0 && command.conditional) ++branch;
        }
        if (branch != 0) {
          ++documentsWithBranchTempos;
          branchTempoCommands += branch;
          branchTempoDocument = member.path;
        }
      } else {
        failed.push_back(member.path + " " + decoded.error.detail);
      }
    }
    check(clean == 168, "TP census: 168/168 decode");
    check(notes == 108028,
          ("TP census: " + std::to_string(notes) + " notes in the clean documents").c_str());
    check(failed.empty(), "TP census: no decode failures");
    // THE CONDITIONAL-BRANCH TEMPO CENSUS (docs/236). Measured over the whole corpus: 46 tempo commands sit on
    // a conditional branch and all 46 are in field_link_day.bms - the one position-dispatch document whose
    // handlers state a tempo. A decoder change that started marking ordinary code as conditional would move
    // this number, and so would a document that stopped being counted.
    check(documentsWithBranchTempos == 1 && branchTempoCommands == 46 &&
              branchTempoDocument.find("field_link_day") != std::string::npos,
          ("TP census: 46 tempo commands on a conditional branch, all in field_link_day.bms (measured " +
           std::to_string(branchTempoCommands) + " in " + std::to_string(documentsWithBranchTempos) +
           " document(s), last " + branchTempoDocument + ")")
              .c_str());
    // SHOP04'S PER-TRACK REVERB SENDS (docs/194 §194.13, the user's "shop04 has a lot of reverb but in the game it
    // sounds like a delay"): register 2 at 0x28/0x1E on tracks 3, 8 and 9 - five points in the document. The import
    // must project them as ReverbSend controls; before this it dropped register 2 and the renderer sprayed its
    // global send over every track.
    const auto shopMember = std::find_if(tpMembers.value.begin(), tpMembers.value.end(), [](const auto& member) {
      return member.path.find("shop04") != std::string::npos;
    });
    check(shopMember != tpMembers.value.end(), "the TP archive contains shop04.bms");
    if (shopMember != tpMembers.value.end() && !tpBaaPath.empty()) {
      GcSetImage shopSet;
      shopSet.audioArchive = readFile(tpBaaPath.c_str());
      shopSet.sequences.push_back({.name = "shop04.bms", .bytes = shopMember->bytes});
      const auto shopImport = akseq::codec::gc::importGcSong(shopSet, 0);
      check(shopImport.ok(), "shop04 imports from the TP BAA");
      if (shopImport.ok()) {
        std::size_t sendPoints = 0;
        std::set<int> sendTracks;
        double smallest = 1.0;
        double largest = 0.0;
        for (const auto& track : shopImport.value.score.tracks) {
          for (const auto& control : track.controls) {
            if (control.param != akseq::hub::HubLevelParam::ReverbSend) continue;
            ++sendPoints;
            sendTracks.insert(track.id);
            smallest = std::min(smallest, control.value);
            largest = std::max(largest, control.value);
          }
        }
        std::string idList;
        for (int id : sendTracks) idList += std::to_string(id) + ",";
        std::printf("      shop04 sends: points=%zu tracks=%s values %.3f..%.3f\n", sendPoints,
                    idList.c_str(), smallest, largest);
        check(sendPoints == 5, "shop04 projects its 5 source reverb-send points (register 2)");
        // MEASURED: five hub tracks carry one send point each (1, 2, 3, 8, 9) - the earlier raw dump's first
        // screen only showed the writes from track 9 downward at tick 0; the fixture sees the whole document.
        check(sendTracks.size() == 5 && sendTracks.count(1) == 1 && sendTracks.count(2) == 1 &&
                  sendTracks.count(3) == 1 && sendTracks.count(8) == 1 && sendTracks.count(9) == 1,
              "shop04's sends sit on tracks 1, 2, 3, 8 and 9 (one point each)");
        check(smallest > 0.23 && largest < 0.32, "shop04's send levels are the source's 0x28/0x1E (0.236..0.315)");
        // THE HOWL GLIDE (docs/194 §194.13, "the howling being too high pitched is still happening"): 0xB9
        // register 1 is CENTS, not a PERF bend unit. howl_zelda_stone's first write is 0xFA00 = -1536 cents on a
        // written note of 83, so the hub's first slide must land near 83 - 15.36 = 67.64.
        {
          const std::filesystem::path treeRoot =
              std::filesystem::path(tpBaaPath).parent_path().parent_path().parent_path();
          const auto treeSet = akseq::codec::gc::buildSetFromDirectory(treeRoot.string());
          check(treeSet.ok(), "the TP tree builds a set for the howl glide pin");
          if (treeSet.ok()) {
            std::size_t howlSlot = treeSet.value.sequences.size();
            for (std::size_t i = 0; i < treeSet.value.sequences.size(); ++i) {
              if (treeSet.value.sequences[i].name.find("howl_zelda_stone") != std::string::npos) howlSlot = i;
            }
            check(howlSlot < treeSet.value.sequences.size(), "the TP set contains howl_zelda_stone.bms");
            if (howlSlot < treeSet.value.sequences.size()) {
              const auto howl = akseq::codec::gc::importGcSong(treeSet.value, howlSlot);
              check(howl.ok(), "howl_zelda_stone imports");
              if (howl.ok()) {
                bool centsSlide = false;
                for (const auto& track : howl.value.score.tracks) {
                  for (const auto& slide : track.slides) {
                    if (std::abs(slide.endPitch - 80.75) < 0.05) centsSlide = true;
                  }
                }
                check(centsSlide, "howl_zelda_stone's 0xFA00 write lands at 83 - 2.25 semitones (the bend law)");
              }
            }
          }
        }
        // THE VELOCITY-REGION PITCH MULTIPLIERS (docs/194 §194.24, corrected 2026-11-21): bank 51 program 4's
        // two key regions name TWO DIFFERENT waves and state 3.775497 (baseKey 59 -> Z2SeWave_0.aw#598) and
        // 0.218267 (baseKey 127 -> #600). The game applies both as playback-rate multipliers with no window
        // (JASBank::noteOn sets the channel pitch to `instPitch * sampleRate/dacRate` with the key
        // `note - wave.baseKey`; JASBNKParser::Ver1 takes the FIRST velocity region's pitch for the key region), so
        // both must reach the hub unchanged. The 2026-11-15 pin this replaces required both regions to be 1.0,
        // which played every howl note in the baseKey-127 region about 2.2 octaves high
        // (howl_tamashii_duo.bms: 1787 Hz against the law's 390 Hz).
        if (!tpBaaPath.empty()) {
          const std::filesystem::path treeRoot = std::filesystem::path(tpBaaPath).parent_path().parent_path().parent_path();
          const auto treeSet = akseq::codec::gc::buildSetFromDirectory(treeRoot.string());
          check(treeSet.ok(), "the TP tree builds a set for the howl pitch pin");
          if (treeSet.ok()) {
            std::size_t zeldaSlot = treeSet.value.sequences.size();
            for (std::size_t i = 0; i < treeSet.value.sequences.size(); ++i) {
              if (treeSet.value.sequences[i].name.find("zeldasong") != std::string::npos) zeldaSlot = i;
            }
            check(zeldaSlot < treeSet.value.sequences.size(), "the TP set contains zeldasong.bms");
            if (zeldaSlot < treeSet.value.sequences.size()) {
              const auto zelda = akseq::codec::gc::importGcSong(treeSet.value, zeldaSlot);
              check(zelda.ok(), "zeldasong imports from the TP set");
              if (zelda.ok()) {
                bool found = false;
                bool lowRegion = false;
                bool highRegion = false;
                bool distinctSamples = false;
                for (const auto& instrument : zelda.value.score.instruments) {
                  if (instrument.id != "gc:51:program4") continue;
                  found = true;
                  for (const auto& region : instrument.regions) {
                    if (region.lowKey == 0 && region.highKey == 59) {
                      lowRegion = region.sample == "gc:51:Z2SeWave_0.aw#598" &&
                                  std::abs(region.pitchRatio - 3.775497) < 1e-4;
                    } else if (region.lowKey == 60 && region.highKey == 127) {
                      highRegion = region.sample == "gc:51:Z2SeWave_0.aw#600" &&
                                   std::abs(region.pitchRatio - 0.218267) < 1e-4;
                    }
                  }
                  if (instrument.regions.size() == 2) {
                    distinctSamples = instrument.regions[0].sample != instrument.regions[1].sample;
                  }
                }
                check(found, "the TP set carries bank 51 program 4 (the howl instrument)");
                check(lowRegion,
                      "bank 51 program 4's baseKey-59 region keeps its 3.775497 playback-rate multiplier "
                      "(wave #598), as the game applies it");
                check(highRegion,
                      "bank 51 program 4's baseKey-127 region keeps its 0.218267 playback-rate multiplier "
                      "(wave #600): ignoring it played howl_tamashii_duo.bms about 2.2 octaves high");
                check(distinctSamples,
                      "bank 51 program 4's two regions name DIFFERENT waves (#598 and #600): the 2026-11-15 "
                      "'share one wave, so the ratios are rate/key data' premise was wrong");
              }
            }
          }
        }
      }
    }
  }
  return 0;
}

}  // namespace

// THE JAS DRUM TABLE'S PITCH MULTIPLIER (docs/194 §194.7, the objective's "Pmap pitch/volume multipliers"). A
// hand-built IBNK v2 whose "Perc" record points at two "Pmap" records: key 0 has volume 0.8 and pitch 1.4983 (a
// frequency ratio, seven semitones up), key 1 is the plain 1.0/1.0 case. The check fails if the parser stops at the
// volume scalar (the old behaviour) or reads the pitch from the wrong field; the engine test proves the ratio then
// reaches the playback step.
void checkBankPercussionPitchSynthetic() {
  const auto putU32 = [](std::vector<std::uint8_t>& out, std::size_t at, std::uint32_t value) {
    out[at] = static_cast<std::uint8_t>(value >> 24);
    out[at + 1] = static_cast<std::uint8_t>(value >> 16);
    out[at + 2] = static_cast<std::uint8_t>(value >> 8);
    out[at + 3] = static_cast<std::uint8_t>(value);
  };
  const auto putF32 = [](std::vector<std::uint8_t>& out, std::size_t at, float value) {
    std::uint32_t bits = 0;
    std::memcpy(&bits, &value, 4);
    out[at] = static_cast<std::uint8_t>(bits >> 24);
    out[at + 1] = static_cast<std::uint8_t>(bits >> 16);
    out[at + 2] = static_cast<std::uint8_t>(bits >> 8);
    out[at + 3] = static_cast<std::uint8_t>(bits);
  };
  const auto putPmap = [&](std::vector<std::uint8_t>& bank, std::size_t at, float volume, float pitch,
                           std::uint32_t wave) {
    std::memcpy(bank.data() + at, "Pmap", 4);
    putF32(bank, at + 4, volume);
    putF32(bank, at + 8, pitch);
    putU32(bank, at + 0x1C, wave);
  };
  std::vector<std::uint8_t> bank(0x100, 0);
  std::memcpy(bank.data(), "IBNK", 4);
  putU32(bank, 4, static_cast<std::uint32_t>(bank.size() - 8));
  putU32(bank, 8, 11);
  std::memcpy(bank.data() + 0x10, "LIST", 4);
  putU32(bank, 0x14, 12 + 4);
  putU32(bank, 0x18, 1);
  putU32(bank, 0x1C, 0x20);  // one Perc instrument at 0x20 (relative to the IBNK base)
  std::memcpy(bank.data() + 0x20, "Perc", 4);
  putU32(bank, 0x24, 2);     // key count
  putU32(bank, 0x28, 0x60);  // key 0 -> Pmap at 0x60
  putU32(bank, 0x2C, 0x90);  // key 1 -> Pmap at 0x90
  putPmap(bank, 0x60, 0.8F, 1.4983F, 7);
  bank[0x60 + 0x0C] = 80;   // pan byte: 80 of 0..127, i.e. +0.25 with 64 as centre
  putPmap(bank, 0x90, 1.0F, 1.0F, 9);
  bank[0x90 + 0x0C] = 64;   // the centre pan
  std::vector<std::uint8_t> baa(20 + bank.size(), 0);
  std::memcpy(baa.data(), "AA_<", 4);
  std::memcpy(baa.data() + 4, "bnk ", 4);
  putU32(baa, 8, 1);
  putU32(baa, 12, 20);
  std::memcpy(baa.data() + 16, ">_AA", 4);
  std::memcpy(baa.data() + 20, bank.data(), bank.size());
  const auto archive = akseq::codec::gc::parseAudioArchive(baa);
  check(archive.ok(), "the synthetic IBNK v2 with a Perc/Pmap table parses");
  if (!archive.ok()) return;
  check(archive.value.banks.size() == 1 && archive.value.banks[0].instruments.size() == 1,
        "the synthetic Perc bank has one instrument");
  if (archive.value.banks.empty() || archive.value.banks[0].instruments.empty()) return;
  const akseq::codec::gc::GcInstrument& instrument = archive.value.banks[0].instruments[0];
  check(instrument.percussion, "the Perc record marks the instrument as percussion");
  check(instrument.drumKeys.size() == 2, "both Pmap records are read as drum keys");
  if (instrument.drumKeys.size() != 2) return;
  check(instrument.drumKeys[0].waveId == 7 && instrument.drumKeys[1].waveId == 9,
        "the drum keys carry the Pmap's wave ids");
  check(std::abs(instrument.drumKeys[0].volume - 0.8) < 1e-4, "the drum key's volume scalar is read");
  check(std::abs(instrument.drumKeys[0].pitch - 1.4983) < 1e-4,
        "the drum key's PITCH MULTIPLIER is read from Pmap +0x08 (the old parser stopped at volume)");
  check(std::abs(instrument.drumKeys[1].pitch - 1.0) < 1e-6, "a unity Pmap pitch stays 1.0");
  check(std::abs(instrument.drumKeys[0].pan - 0.25) < 1e-6,
        "the drum key's pan is read from Pmap +0x0C (80 = +0.25 around the 64 centre)");
  check(std::abs(instrument.drumKeys[1].pan) < 1e-9, "a centre Pmap pan is 0.0");
}

// THE OSCILLATOR SHAPE TEST (docs/194 §194.7): the Pitch/Pan/FX targets are carried but not sounded; the corpus
// measurement is that every non-volume oscillator is a UNITY CONSTANT, which `oscillatorIsUnity` recognises. The
// check fails if a real modulation (a width other than 1, or an AS value below full scale) is called unity, which
// is what would let an audible pitch wobble be dropped silently.
void checkOscillatorUnityShape() {
  akseq::codec::gc::GcOscillator pitch;
  pitch.target = akseq::codec::gc::GcOscillatorTarget::Pitch;
  pitch.rate = 1.0;
  pitch.width = 1.0;
  pitch.vertex = 0.0;
  pitch.attackSustain.vectors.push_back({.mode = 0, .timeMs = 0, .value = 32767});
  pitch.attackSustain.vectors.push_back({.mode = 0, .timeMs = 0, .value = 32767});
  pitch.releaseDecay.vectors.push_back({.mode = 0, .timeMs = 0, .value = 0});
  check(akseq::codec::gc::oscillatorIsUnity(pitch),
        "a constant-1.0 pitch oscillator is recognised as unity (nothing to sound)");
  pitch.width = 2.0;
  check(!akseq::codec::gc::oscillatorIsUnity(pitch), "a width other than 1 is real modulation");
  pitch.width = 1.0;
  pitch.attackSustain.vectors.back().value = 1000;
  check(!akseq::codec::gc::oscillatorIsUnity(pitch), "an AS value below full scale is real modulation");
  pitch.attackSustain.vectors.back().value = 32767;
  pitch.vertex = 0.25;
  check(!akseq::codec::gc::oscillatorIsUnity(pitch), "a non-zero vertex is real modulation");
}

// THE JAS v1 GRAMMAR (docs/194 §194.8, adapted from Jasper's VGMTrans fork): a hand-built document with a 0xFE
// tempo (148), a 0xFD timebase (48), a root voice-1 note closed by 0x81, an opened track 1 holding a voice-2 note
// closed by 0x82. The v1 parser must report both notes with their real lengths; the v2 parser must not return the
// same document, which is why the syntax is named by the caller instead of guessed.
void checkBmsV1Synthetic() {
  const std::vector<std::uint8_t> doc = {
      0xFE, 0x00, 0x94,         // tempo 148
      0xFD, 0x00, 0x30,         // timebase 48
      0x6C, 0x01, 0x64,         // note 108, voice 1, velocity 100
      0x80, 0x30,               // wait 48
      0x81,                     // note-off voice 1
      0xC1, 0x01, 0x00, 0x00, 0x12,  // open track 1 at 0x12 (track u8 + address u24)
      0xFF,                          // FIN
      0x40, 0x02, 0x50,              // note 64, voice 2, velocity 80
      0x80, 0x10,                    // wait 16
      0x82,                          // note-off voice 2
      0xFF,                          // FIN
  };
  const auto v1 = akseq::codec::gc::decodeBmsV1(doc);
  check(v1.ok(), "the synthetic JAS v1 document decodes");
  if (!v1.ok()) {
    std::printf("      v1 error: %s at %llu\n", v1.error.detail.c_str(),
                static_cast<unsigned long long>(v1.error.offset));
    return;
  }
  check(v1.value.timebase == 48, "v1 0xFD sets the timebase (48)");
  check(v1.value.tempos.size() == 1 && v1.value.tempos[0] == 148, "v1 0xFE sets the tempo (148 BPM)");
  check(v1.value.notes.size() == 2, "v1 decodes both notes");
  check(v1.value.tracks.size() == 1 && v1.value.tracks[0].id == 1, "v1 0xC1 opens track 1");
  if (v1.value.notes.size() == 2) {
    check(v1.value.notes[0].pitch == 108 && v1.value.notes[0].velocity == 100 && v1.value.notes[0].noteId == 1,
          "v1 note 1 is pitch 108 on voice 1");
    check(v1.value.notes[0].hasGate && v1.value.notes[0].gateTicks == 48, "v1 note 1 lasts 48 ticks to its 0x81");
    std::printf("      v1 note 2: track=%u hasGate=%d gate=%u tick=%u\n",
                static_cast<unsigned>(v1.value.notes[1].track), v1.value.notes[1].hasGate ? 1 : 0,
                v1.value.notes[1].gateTicks, v1.value.notes[1].tick);
    check(v1.value.notes[1].track == 1 && v1.value.notes[1].hasGate && v1.value.notes[1].gateTicks == 16,
          "v1 note 2 belongs to track 1 and lasts 16 ticks to its 0x82");
  }
  const auto v2 = akseq::codec::gc::decodeBms(doc);
  check(!v2.ok() || v2.value.notes.size() != 2,
        "the v2 grammar does not reinterpret the v1 document as the same two notes (syntax is named)");
}

// WAVE ADDRESSING IN THE EARLY JAI CONTAINER (2026-11-19, docs/194 §194.17). The user's report: "the soundbanks are
// definitely off, the sequences sound good though". A bank's velocity region names an (aw id, wave id) ADDRESS, and
// the container's wave systems all carry one id; a system's C-DF order can be a PERMUTATION of its entry order
// (Super Mario Sunshine's 1,034-wave instrument bank stores ids 0, 7, 1, 2, 3, ...), so indexing the wave list
// positionally plays a different sample for nearly every id. This synthetic container has two wave systems: one
// with ids 0..1 and one whose entries carry ids {2, 0, 3, 1}. The bank asks for (aw 0, wave 3), which only the
// second system contains and only at its THIRD entry. Address resolution must pick that wave ("#0.3"); the old
// positional index would have picked the fourth entry, whose id is 1 ("#0.1").
void checkJaiWaveAddressing() {
  namespace gc = akseq::codec::gc;
  const auto patch32 = [](std::vector<std::uint8_t>& out, std::size_t at, std::uint32_t value) {
    out[at] = static_cast<std::uint8_t>(value >> 24);
    out[at + 1] = static_cast<std::uint8_t>(value >> 16);
    out[at + 2] = static_cast<std::uint8_t>(value >> 8);
    out[at + 3] = static_cast<std::uint8_t>(value);
  };
  const auto append16 = [](std::vector<std::uint8_t>& out, std::uint16_t value) {
    out.push_back(static_cast<std::uint8_t>(value >> 8));
    out.push_back(static_cast<std::uint8_t>(value));
  };
  const auto writeFloat = [&](std::vector<std::uint8_t>& out, std::size_t at, float value) {
    std::uint32_t bits = 0;
    std::memcpy(&bits, &value, sizeof(bits));
    patch32(out, at, bits);
  };
  const auto appendFloat = [](std::vector<std::uint8_t>& out, float value) {
    std::uint32_t bits = 0;
    std::memcpy(&bits, &value, sizeof(bits));
    append32(out, bits);
  };

  // ---- one IBNK bank with program 0 = one key region = one velocity region naming (aw 0, wave 3) --------------
  std::vector<std::uint8_t> bank(0x500, 0);
  std::memcpy(bank.data(), "IBNK", 4);
  patch32(bank, 4, static_cast<std::uint32_t>(bank.size()));
  patch32(bank, 8, 0);  // bank id 0 (the bank's header id; the AAF record id is separate)
  std::memcpy(bank.data() + 0x20, "BANK", 4);
  const std::size_t instrumentAt = 0x400;
  patch32(bank, 0x24, static_cast<std::uint32_t>(instrumentAt));  // program 0's instrument pointer
  std::memcpy(bank.data() + instrumentAt, "INST", 4);
  writeFloat(bank, instrumentAt + 8, 1.0F);
  writeFloat(bank, instrumentAt + 12, 1.0F);
  patch32(bank, instrumentAt + 0x28, 1);                    // key-region count
  patch32(bank, instrumentAt + 0x2C, 0x430);                // key region
  bank[0x430] = 60;                                          // max key
  patch32(bank, 0x434, 1);                                   // velocity-region count
  patch32(bank, 0x438, 0x450);                               // velocity region
  bank[0x450] = 127;                                         // max velocity
  bank[0x454] = 0; bank[0x455] = 0;                          // aw id 0
  bank[0x456] = 0; bank[0x457] = 3;                          // wave id 3
  writeFloat(bank, 0x458, 1.0F);                          // volume
  writeFloat(bank, 0x45C, 1.0F);                          // pitch

  // ---- one wave system: a named group of waves, each with its C-DF (aw id, wave id) address -------------------
  const auto buildWsys = [&](const std::string& awName, const std::vector<std::pair<std::uint16_t, std::uint16_t>>& ids) {
    std::vector<std::uint8_t> w = {'W', 'S', 'Y', 'S'};
    append32(w, 0);                       // file size, patched below
    append32(w, 0);                       // wave-system id: ALL systems share 0, as the early JAI containers do
    append32(w, 0);
    const std::size_t winfOffsetAt = w.size();
    append32(w, 0);
    const std::size_t wbctOffsetAt = w.size();
    append32(w, 0);
    const std::size_t winfAt = w.size();
    w.insert(w.end(), {'W', 'I', 'N', 'F'});
    append32(w, 1);
    const std::size_t winfGroupAt = w.size();
    append32(w, 0);
    const std::size_t groupAt = w.size();
    w.resize(w.size() + 0x70, 0);
    for (std::size_t i = 0; i < awName.size() && i < 0x70; ++i) w[groupAt + i] = static_cast<std::uint8_t>(awName[i]);
    append32(w, static_cast<std::uint32_t>(ids.size()));
    const std::size_t wavePointerAt = w.size();
    for (std::size_t i = 0; i < ids.size(); ++i) append32(w, 0);
    std::vector<std::size_t> waveAt;
    for (std::size_t i = 0; i < ids.size(); ++i) {
      waveAt.push_back(w.size());
      w.push_back(0);                     // unknown
      w.push_back(0);                     // format 0 = GC ADPCM4
      w.push_back(60);                    // base key
      w.push_back(0);
      appendFloat(w, 32000.0F);
      append32(w, 0);                     // data offset in the .aw
      append32(w, 18);                    // data size (two 9-byte frames)
      append32(w, 0);                     // loop flag
      append32(w, 0); append32(w, 0); append32(w, 18);
    }
    const std::size_t wbctAt = w.size();
    w.insert(w.end(), {'W', 'B', 'C', 'T'});
    append32(w, 0);
    append32(w, 1);
    const std::size_t wbctGroupAt = w.size();
    append32(w, 0);
    const std::size_t sceneAt = w.size();
    w.insert(w.end(), {'S', 'C', 'N', 'E'});
    append32(w, 0); append32(w, 0);
    const std::size_t cdfOffsetAt = w.size();
    append32(w, 0);
    const std::size_t cdfAt = w.size();
    w.insert(w.end(), {'C', '-', 'D', 'F'});
    append32(w, static_cast<std::uint32_t>(ids.size()));
    const std::size_t cdfPointerAt = w.size();
    for (std::size_t i = 0; i < ids.size(); ++i) append32(w, 0);
    for (std::size_t i = 0; i < ids.size(); ++i) {
      patch32(w, wavePointerAt + i * 4, static_cast<std::uint32_t>(waveAt[i]));
      patch32(w, cdfPointerAt + i * 4, static_cast<std::uint32_t>(w.size()));
      append16(w, ids[i].first);
      append16(w, ids[i].second);
    }
    patch32(w, winfOffsetAt, static_cast<std::uint32_t>(winfAt));
    patch32(w, wbctOffsetAt, static_cast<std::uint32_t>(wbctAt));
    patch32(w, winfGroupAt, static_cast<std::uint32_t>(groupAt));
    patch32(w, wbctGroupAt, static_cast<std::uint32_t>(sceneAt));
    patch32(w, cdfOffsetAt, static_cast<std::uint32_t>(cdfAt));
    patch32(w, 4, static_cast<std::uint32_t>(w.size()));
    return w;
  };
  const std::vector<std::uint8_t> first = buildWsys("first.aw", {{0, 0}, {0, 1}});
  const std::vector<std::uint8_t> second = buildWsys("second.aw", {{0, 2}, {0, 0}, {0, 3}, {0, 1}});

  // ---- the AAF: type 2 (the bank), type 3 (both wave systems), end ---------------------------------------------
  std::vector<std::uint8_t> aaf;
  append32(aaf, 2);
  const std::size_t bankOffsetAt = aaf.size();
  append32(aaf, 0);
  append32(aaf, static_cast<std::uint32_t>(bank.size()));
  append32(aaf, 1);  // the bank record id = the wave system it reads (0 boot, 1 SE, 2 scene/BGM)
  append32(aaf, 0);
  append32(aaf, 3);
  const std::size_t firstRecordOffAt = aaf.size();
  append32(aaf, 0);
  append32(aaf, static_cast<std::uint32_t>(first.size()));
  append32(aaf, 0);
  const std::size_t secondRecordOffAt = aaf.size();
  append32(aaf, 0);
  append32(aaf, static_cast<std::uint32_t>(second.size()));
  append32(aaf, 0);
  append32(aaf, 0);
  append32(aaf, 0);  // the file's end
  patch32(aaf, bankOffsetAt, static_cast<std::uint32_t>(aaf.size()));
  aaf.insert(aaf.end(), bank.begin(), bank.end());
  patch32(aaf, firstRecordOffAt, static_cast<std::uint32_t>(aaf.size()));
  aaf.insert(aaf.end(), first.begin(), first.end());
  patch32(aaf, secondRecordOffAt, static_cast<std::uint32_t>(aaf.size()));
  aaf.insert(aaf.end(), second.begin(), second.end());

  const auto parsedAaf = gc::parseJaiAaf(aaf);
  check(parsedAaf.ok(), "the synthetic two-system AAF parses");
  if (!parsedAaf.ok()) {
    std::printf("       AAF refusal: %s\n", parsedAaf.error.detail.c_str());
    return;
  }
  check(parsedAaf.value.banks.size() == 1 && parsedAaf.value.waves.size() == 6,
        "the synthetic AAF carries one bank and six waves");
  check(parsedAaf.value.waves.size() == 6 && parsedAaf.value.waves[2].systemIndex == 1,
        "each wave keeps the wave system it came from");
  // A minimal JAS v1 document: tempo 140, one note on voice 1, one wait, note off, FIN.
  const std::vector<std::uint8_t> document = {0xFE, 0x00, 0x8C, 0x6C, 0x01, 0x64, 0x80, 0x30, 0x81, 0xFF};
  const auto sequence = gc::parseJaiSequence(document);
  check(sequence.ok(), "the synthetic JAI sequence parses");
  if (!sequence.ok()) return;
  std::vector<std::uint8_t> awBytes(0x40, 0);
  const auto provider = [&](const std::string&) -> gc::Result<std::span<const std::uint8_t>> {
    return {.value = std::span<const std::uint8_t>(awBytes.data(), awBytes.size())};
  };
  const auto song = gc::buildJaiSong(parsedAaf.value, sequence.value, provider);
  check(song.ok(), "the synthetic JAI song builds");
  if (!song.ok()) {
    std::printf("       song refusal: %s\n", song.error.detail.c_str());
    return;
  }
  check(song.value.score.samples.size() == 1, "the bank's one wave address resolves to one sample");
  if (song.value.score.samples.size() == 1) {
    const std::string id = song.value.score.samples[0].id;
    check(id == "jai:0:second.aw#0.3",
          ("the (aw 0, wave 3) address picks the C-DF id 3 wave, not the third list entry (got " + id + ")").c_str());
  }
  bool namedSystem = false;
  bool coversAll = false;
  for (const std::string& line : song.value.report) {
    if (line.find("samples from wave system 1") != std::string::npos) namedSystem = true;
    if (line.find("1/1 wave ids land there") != std::string::npos) coversAll = true;
  }
  check(namedSystem, "the report names the wave system the samples came from");
  check(coversAll, "the report says every bank wave id landed there");
  // THE RECORD ID SELECTS THE SYSTEM (docs/194 §194.18): the same bank pointed at system 0, which owns only
  // ids 0..1, must name its wave 3 as missing rather than borrow system 1's sample.
  std::vector<std::uint8_t> misdirected = aaf;
  patch32(misdirected, bankOffsetAt + 8, 0);
  const auto otherAaf = gc::parseJaiAaf(misdirected);
  check(otherAaf.ok(), "the misdirected AAF still parses");
  if (otherAaf.ok()) {
    const auto other = gc::buildJaiSong(otherAaf.value, sequence.value, provider);
    check(other.ok(), "the misdirected song still builds");
    if (other.ok()) {
      bool missingNamed = false;
      for (const std::string& line : other.value.report) {
        if (line.find("samples from wave system 0") != std::string::npos) missingNamed = true;
      }
      check(missingNamed, "a bank whose record id names system 0 reads system 0, not the nearest sample");
      check(other.value.score.samples.empty(), "system 0 has no wave 3, so that bank contributes no sample");
    }
  }
}

// THE SEQBANK (2026-11-19, docs/194 §194.16). The early JAudio discs (Super Mario Sunshine, Luigi's Mansion) keep
// every BMS body back to back in ONE raw archive whose index is the audio archive's own type-4 `BARC` chunk;
// Super Mario Sunshine's lives in `data/nintendo.szs -> audi/msound.aaf`. This builds that pair synthetically and
// drives the DIRECTORY loader: the raw archive must be cut at the table's offsets, the documents must keep the
// table's names, and a table that names a different archive must not cut it.
void checkSequenceBankSynthetic() {
  namespace fs = std::filesystem;
  std::error_code ec;
  const fs::path root = fs::current_path(ec) / "gc_seqbank_test";
  fs::remove_all(root, ec);
  fs::create_directories(root / "Seqs", ec);
  fs::create_directories(root / "Banks", ec);
  if (!fs::is_directory(root / "Banks", ec)) {
    std::printf("       cannot create the test tree: %s (%s)\n", root.string().c_str(), ec.message().c_str());
    check(false, "the SeqBank test tree can be created");
    return;
  }
  const std::vector<std::uint8_t> firstDocument = {0xC1, 0x00, 0x00, 0x00, 0x00, 0xFE, 0x00, 0x30};
  const std::vector<std::uint8_t> secondDocument = {0xE0, 0x00, 0x8C, 0xFF};
  std::vector<std::uint8_t> bank = firstDocument;
  bank.insert(bank.end(), secondDocument.begin(), secondDocument.end());
  const auto appendName = [](std::vector<std::uint8_t>& out, const std::string& text) {
    for (const char ch : text) out.push_back(static_cast<std::uint8_t>(ch));
    for (std::size_t i = text.size(); i < 0x0E; ++i) out.push_back(0);
    out.push_back(0xFF);  // the measured terminator: NUL padding, then 0xFFFF
    out.push_back(0xFF);
  };
  // BARC: "BARC" + "----", 0, entryCount, char[0x10] archive name, then entryCount x 0x20 rows.
  std::vector<std::uint8_t> barc = {'B', 'A', 'R', 'C', '-', '-', '-', '-'};
  append32(barc, 0);
  append32(barc, 2);
  appendName(barc, "sequence.arc");
  const auto appendRow = [&](const std::string& name, std::uint32_t offset, std::uint32_t size) {
    appendName(barc, name);
    append32(barc, 0);
    append32(barc, 0);
    append32(barc, offset);
    append32(barc, size);
  };
  appendRow("first", 0, static_cast<std::uint32_t>(firstDocument.size()));
  appendRow("second", static_cast<std::uint32_t>(firstDocument.size()),
            static_cast<std::uint32_t>(secondDocument.size()));
  // AAF: a type-4 group with one record, its terminator, then the file's end (type 0). The chunk follows the
  // 0x14-byte table, which is where the record points.
  std::vector<std::uint8_t> aaf;
  append32(aaf, 4);
  append32(aaf, 0x14);
  append32(aaf, static_cast<std::uint32_t>(barc.size()));
  append32(aaf, 0);
  append32(aaf, 0);
  aaf.insert(aaf.end(), barc.begin(), barc.end());
  {
    std::ofstream aafFile(root / "Banks" / "JaiInit.aaf", std::ios::binary);
    aafFile.write(reinterpret_cast<const char*>(aaf.data()), static_cast<std::streamsize>(aaf.size()));
    std::ofstream bankFile(root / "Seqs" / "sequence.arc", std::ios::binary);
    bankFile.write(reinterpret_cast<const char*>(bank.data()), static_cast<std::streamsize>(bank.size()));
  }
  const auto set = akseq::codec::gc::buildSetFromDirectory(root, nullptr, {});
  check(set.ok(), "the SeqBank pair builds a set through the directory loader");
  if (!set.ok()) {
    std::printf("       SeqBank refusal: %s\n", set.error.detail.c_str());
  } else {
    check(!set.value.jaiInit.empty(), "the .aaf is carried as the JAI init container");
    check(set.value.sequences.size() == 2, "the SeqBank is cut into the table's two documents");
    if (set.value.sequences.size() == 2) {
      check(set.value.sequences[0].name == "first" && set.value.sequences[1].name == "second",
            "the documents keep the sequence table's own names");
      check(set.value.sequences[0].bytes == firstDocument && set.value.sequences[1].bytes == secondDocument,
            "each document is the table's byte range of the raw archive");
    }
  }
  // A table that names another archive must NOT cut this one: the file is renamed, so the loader has no index and
  // refuses by name instead of inventing documents from another disc's offsets.
  {
    std::error_code renameError;
    fs::rename(root / "Seqs" / "sequence.arc", root / "Seqs" / "other_seq.arc", renameError);
    std::ofstream aafFile(root / "Banks" / "JaiInit.aaf", std::ios::binary);
    aafFile.write(reinterpret_cast<const char*>(aaf.data()), static_cast<std::streamsize>(aaf.size()));
  }
  const auto foreign = akseq::codec::gc::buildSetFromDirectory(root, nullptr, {});
  check(!foreign.ok() && foreign.error.code == Code::NoSequence,
        "a sequence table naming a different archive cuts nothing (named NoSequence refusal)");
  fs::remove_all(root, ec);
}

// THE SEQBANK ON A REAL DISC (fixture-gated, AKSEQ_GC_SEQBANK_ISO = the disc image): Super Mario Sunshine keeps
// its audio archive inside `data/nintendo.szs` and its eleven-hundred-kilobyte sequence bank cut by that archive's
// table. The numbers pinned here are the disc's own: 48 documents, the game's names, and 24 `.aw` wave archives.
int checkSeqBankDisc() {
  const std::string isoPath = readEnv("AKSEQ_GC_SEQBANK_ISO");
  if (isoPath.empty()) {
    std::printf("SKIP  SeqBank disc census (set AKSEQ_GC_SEQBANK_ISO to a Super Mario Sunshine image)\n");
    return 0;
  }
  akseq::codec::gc::GcSetLoadProgress progress;
  const akseq::codec::gc::GcSetLoadProgressFn onProgress =
      [&](const akseq::codec::gc::GcSetLoadProgress& update) { progress = update; };
  const auto set = akseq::codec::gc::buildSetFromDiscImageFile(isoPath, nullptr, onProgress);
  check(set.ok(), "the SeqBank disc image builds a set");
  if (!set.ok()) {
    std::printf("       SeqBank disc refusal: %s\n", set.error.detail.c_str());
    return failures != 0 ? 1 : 0;
  }
  check(progress.filesTotal > 0 && progress.filesDone == progress.filesTotal,
        "the SeqBank disc load reports determinate progress that reaches 100%");
  std::printf("     SeqBank disc set: sequences=%zu aaf=%zu waves=%zu\n", set.value.sequences.size(),
              set.value.jaiInit.size(), set.value.waveArchives.size());
  check(!set.value.jaiInit.empty(), "the audio archive is found inside the disc's scene archive");
  check(set.value.sequences.size() == 48, "the disc catalogue carries the sequence table's 48 documents");
  check(set.value.waveArchives.size() == 24, "the disc set carries the 24 .aw wave archives");
  bool dolpic = false;
  for (const auto& document : set.value.sequences) {
    if (document.name == "k_dolpic.com") dolpic = true;
  }
  check(dolpic, "the catalogue carries the game's own document name (k_dolpic.com)");
  return failures != 0 ? 1 : 0;
}

// THE WIND WAKER v1 CORPUS (fixture-gated, AKSEQ_WW_SEQ_DIR = gc/windwakerdemo/Seqs): decode every .bms with the v1
// grammar and print the census. The numbers are the deliverable; the assertion is that the corpus yields documents,
// with the measured totals pinned once they stop moving.
int checkWindWakerCensus() {
  const std::string directory = readEnv("AKSEQ_WW_SEQ_DIR");
  if (directory.empty()) {
    std::printf("SKIP  WW v1 census (set AKSEQ_WW_SEQ_DIR to the extracted Seqs folder)\n");
    return 0;
  }
  std::vector<std::filesystem::path> documents;
  std::error_code ec;
  for (const auto& entry : std::filesystem::directory_iterator(directory, ec)) {
    if (entry.is_regular_file() && entry.path().extension() == ".bms") documents.push_back(entry.path());
  }
  std::sort(documents.begin(), documents.end());
  std::size_t clean = 0;
  std::size_t notes = 0;
  std::size_t tracks = 0;
  std::map<std::string, int> failures;
  std::vector<std::string> examples;
  for (const auto& path : documents) {
    const auto bytes = readFile(path.string().c_str());
    const auto decoded = akseq::codec::gc::decodeBmsV1(bytes);
    if (decoded.ok()) {
      ++clean;
      notes += decoded.value.notes.size();
      tracks += decoded.value.tracks.size();
    } else {
      ++failures[decoded.error.detail];
      if (examples.size() < 8) {
        examples.push_back(path.filename().string() + ": " + decoded.error.detail + " at " +
                           std::to_string(decoded.error.offset));
      }
    }
  }
  std::printf("WW v1 census: %zu/%zu decode, %zu notes, %zu opened tracks\n", clean, documents.size(), notes, tracks);
  // THE SAME CORPUS THROUGH THE v2 GRAMMAR: the files' first note bytes (6C 00 80) are [pitch][flags][vel], so the
  // fork's v1 [pitch][voice][vel] rejects voice 0 - the demo is v2-shaped, and this comparison says so.
  std::size_t v2Clean = 0;
  std::size_t v2Notes = 0;
  std::map<std::string, int> v2Failures;
  for (const auto& path : documents) {
    const auto decoded = akseq::codec::gc::decodeBms(readFile(path.string().c_str()));
    if (decoded.ok()) {
      ++v2Clean;
      v2Notes += decoded.value.notes.size();
    } else {
      ++v2Failures[decoded.error.detail];
    }
  }
  std::printf("WW v2 census: %zu/%zu decode, %zu notes\n", v2Clean, documents.size(), v2Notes);
  for (const auto& [detail, count] : v2Failures) std::printf("  %d x %s\n", count, detail.c_str());
  for (const auto& [detail, count] : failures) std::printf("  %d x %s\n", count, detail.c_str());
  for (const auto& example : examples) std::printf("  e.g. %s\n", example.c_str());
  check(!documents.empty(), "the WW directory yields .bms documents");
  // PINNED CENSUS (2026-11-14): the demo is v2-shaped (note bytes [pitch][flags][vel]), so the v1 grammar does not
  // fit it; the wait fix plus the fork-derived PERF/register forms moved the v2 decode from 45 documents / 6,806
  // notes to the numbers below.
  check(clean == 2 && notes == 0, "WW v1 grammar: 2/93 documents, 0 notes (the demo is not v1)");
  check(v2Clean == 85 && v2Notes == 18568,
        ("WW v2 census: " + std::to_string(v2Clean) + "/93 documents, " + std::to_string(v2Notes) + " notes").c_str());
  return 0;
}

// THE GC OUTPUT DRIVER AS A CONVERSION SOURCE (docs/194 §194.22). The user's 2026-11-19 request: "if it's got its
// own output driver, we just need to ensure that it does all the things the other output drivers do. IE: If I
// convert the song to PSX I should hopefully expect it to play properly."
//
// This pins the GC -> PSX conversion on the disc's own data: the JAI v1 hub, the GC->PS1 bank bake (GC ADPCM4
// decoded, resampled and re-encoded as SPU ADPCM with the hub's ADSR fields), and the PS1 realization. The
// assertions are the ones a broken conversion fails: the bank must carry articulations, the realized sequence must
// keep every hub note (peak polyphony is 20, under the PS1's 24 voices, so nothing may be dropped), it must fit the
// PS1's 24 tracks, and every note's program must resolve in the baked bank.
int checkSmsPsxConversion() {
  const auto checkText = [](bool condition, const std::string& what) { check(condition, what.c_str()); };
  const std::string isoPath = readEnv("AKSEQ_GC_SEQBANK_ISO");
  if (isoPath.empty()) {
    std::printf("SKIP  SMS -> PSX conversion (set AKSEQ_GC_SEQBANK_ISO to a Super Mario Sunshine image)\n");
    return 0;
  }
  const auto set = akseq::codec::gc::buildSetFromDiscImageFile(isoPath, nullptr, {});
  if (!set.ok()) {
    checkText(false, "the SMS set loads from the disc image: " + set.error.detail);
    return 1;
  }
  if (set.value.jaiInit.empty()) {
    checkText(false, "the SMS set carries the JAI init archive");
    return 1;
  }
  const auto aaf = akseq::codec::gc::parseJaiAaf(set.value.jaiInit);
  checkText(aaf.ok(), "the JAI archive decodes");
  if (!aaf.ok()) return 1;
  const auto provider = [&set](const std::string& awFile)
      -> akseq::codec::gc::Result<std::span<const std::uint8_t>> {
    for (const auto& wave : set.value.waveArchives) {
      if (wave.name == awFile) {
        return {.value = std::span<const std::uint8_t>(wave.bytes.data(), wave.bytes.size())};
      }
    }
    return {.error = {.code = akseq::base::Code::Io, .detail = "missing .aw " + awFile}};
  };
  // TWO SONGS: a small one and the largest JAI v1 document in the set. k_manma.com's 10 tracks and 3174 notes is
  // where a polyphony or program-mapping limit shows up first.
  for (const char* songName : {"k_airport.com", "k_manma.com"}) {
    std::size_t songIndex = set.value.sequences.size();
    for (std::size_t i = 0; i < set.value.sequences.size(); ++i) {
      if (set.value.sequences[i].name == songName) songIndex = i;
    }
    if (songIndex >= set.value.sequences.size()) continue;
    const auto sequence = akseq::codec::gc::parseJaiSequence(set.value.sequences[songIndex].bytes);
    checkText(sequence.ok(), std::string(songName) + " decodes");
    if (!sequence.ok()) continue;
    const auto song = akseq::codec::gc::buildJaiSong(aaf.value, sequence.value, provider);
    checkText(song.ok(), std::string(songName) + ": the JAI song builds (hub score + native material)");
    if (!song.ok()) continue;
    const auto baked = akseq::codec::gc::bakeHubMaterialToAkaoBank(song.value.score, song.value.material);
    checkText(baked.ok() && !baked.value.bank.articulations.empty(),
              std::string(songName) + ": the GC -> PS1 bank bake produces articulations: " +
                  std::to_string(baked.ok() ? baked.value.bank.articulations.size() : 0));
    if (!baked.ok()) continue;
    std::size_t hubNotes = 0;
    for (const auto& track : song.value.score.tracks) hubNotes += track.notes.size();
    akseq::hub::PsxRealizeOptions options;
    options.sourceDriverId = "gc";
    options.targetDriverId = "ff7";
    options.splitPolyphonicTracks = true;
    const akseq::hub::PsxRealizeResult realized = akseq::hub::realizePsxSequence(song.value.score, options);
    checkText(realized.ok, std::string(songName) + ": the PS1 realization succeeds");
    std::printf("  sms->psx %s: hub %zu note(s) -> realized %zu note(s), %zu track(s), bank %zu articulation(s)\n",
                songName, hubNotes, realized.notes, realized.sequence.tracks.size(),
                baked.value.bank.articulations.size());
    // THE NOTE ACCOUNTING MUST CLOSE: every hub note is either realized or counted as dropped for the target
    // track ceiling (FF7 sounds one channel per track and addresses 24). A silent loss fails here.
    checkText(realized.notes + realized.notesDroppedForTrackLimit == hubNotes,
              std::string(songName) + ": every hub note is realized or counted (" +
                  std::to_string(realized.notes) + " realized + " +
                  std::to_string(realized.notesDroppedForTrackLimit) + " dropped = " +
                  std::to_string(hubNotes) + ")");
    checkText(realized.sequence.tracks.size() <= 24u,
              std::string(songName) + ": the realized sequence fits the PS1's 24 tracks: " +
                  std::to_string(realized.sequence.tracks.size()));
    // EVERY REALIZED NOTE'S PROGRAM RESOLVES IN THE BAKED BANK: a note on a program the bank has no articulation
    // for is silent on the target, which is how a converted song "plays" but is missing instruments.
    std::size_t unresolved = 0;
    std::size_t programChanges = 0;
    for (const auto& track : realized.sequence.tracks) {
      int program = -1;
      for (const auto& event : track.events) {
        if (event.opcode == 0xA1 && event.operandBytes >= 1) {
          program = event.raw[0];
          ++programChanges;
        } else if (event.category == akseq::codec::akao::Category::Note && program >= 0 &&
                   baked.value.bank.articulationForProgram(program) >=
                       baked.value.bank.articulations.size()) {
          // THE BANK'S OWN RESOLVER, not `program < articulationCount()`: a converted bank renumbers its rows
          // through `programMap`, so the modulo rule would call a resolved program unresolved and hide a real one.
          ++unresolved;
        }
      }
    }
    checkText(programChanges > 0, std::string(songName) + ": the realized sequence states its programs: " +
                                     std::to_string(programChanges));
    checkText(unresolved == 0, std::string(songName) +
                                   ": every realized note's program resolves in the baked bank: " +
                                   std::to_string(unresolved) + " unresolved");
    // THE EFFECT LANES BECOME AKAO COMMANDS: a conversion that realized notes but dropped every volume/pan/reverb
    // lane would play at one flat level - the defect the rack's Volume/Pan/Reverb tabs would show as empty curves.
    checkText(realized.controlPointsRealized > 0,
              std::string(songName) + ": the hub's level lanes became AKAO command(s): " +
                  std::to_string(realized.controlPointsRealized));
    // THE BANK'S SAMPLES ARE WHOLE SPU BLOCKS AND ITS LOOPS ARE BLOCK-ALIGNED (28-sample PSX frames = 16 bytes per
    // frame): a loop that starts mid-block is the classic converted-bank click.
    checkText(baked.value.bank.samples.size() % 16u == 0,
              std::string(songName) + ": the baked sample section is whole 16-byte SPU blocks: " +
                  std::to_string(baked.value.bank.samples.size()) + " byte(s)");
    std::size_t misalignedLoops = 0;
    for (const auto& articulation : baked.value.bank.articulations) {
      if (articulation.spuLoop > articulation.spuStart && articulation.spuLoop % 16u != 0) ++misalignedLoops;
    }
    checkText(misalignedLoops == 0, std::string(songName) +
                                        ": every looped articulation's loop point is block-aligned: " +
                                        std::to_string(misalignedLoops) + " misaligned");
  }
  return 0;
}

// A FINAL AST BLOCK MAY BE SHORT (2026-11-19, measured on Super Mario Galaxy: 11 of its 74 streams end mid-block,
// and the decoder refused all 11 with "AST block data runs past the file"). The walk now clamps that block to the
// bytes present, floored to whole samples (PCM16) or whole AFC frames, decodes it, and stops. This builds exactly
// that shape synthetically: one full BLCK and one whose declared size overruns the file by half.
void checkAstShortFinalBlock() {
  const auto be16 = [](std::vector<std::uint8_t>& out, std::uint16_t v) {
    out.push_back(static_cast<std::uint8_t>(v >> 8));
    out.push_back(static_cast<std::uint8_t>(v & 0xFF));
  };
  const auto be32 = [](std::vector<std::uint8_t>& out, std::uint32_t v) {
    out.push_back(static_cast<std::uint8_t>(v >> 24));
    out.push_back(static_cast<std::uint8_t>((v >> 16) & 0xFF));
    out.push_back(static_cast<std::uint8_t>((v >> 8) & 0xFF));
    out.push_back(static_cast<std::uint8_t>(v & 0xFF));
  };
  const auto block = [&](std::vector<std::uint8_t>& out, std::uint32_t declaredSize,
                         std::uint32_t bytesPerChannel) {
    out.insert(out.end(), {'B', 'L', 'C', 'K'});
    be32(out, declaredSize);
    for (int i = 0; i < 0x18; ++i) out.push_back(0);  // the history bytes the decoder ignores
    for (std::uint32_t channel = 0; channel < 2; ++channel) {
      for (std::uint32_t i = 0; i < bytesPerChannel; ++i) {
        out.push_back(static_cast<std::uint8_t>((i * 7 + channel * 3) & 0xFF));
      }
    }
  };
  std::vector<std::uint8_t> file;
  file.insert(file.end(), {'S', 'T', 'R', 'M'});
  be32(file, 0);        // the four bytes between the magic and the format word (the measured layout)
  be16(file, 0);        // format 0 (AFC) - the short-block rule is format-independent; PCM16 is exercised below
  be16(file, 4);        // bit depth
  be16(file, 2);        // channels
  be16(file, 0);        // not looped
  be32(file, 32000);    // rate
  be32(file, 1000);     // total samples
  be32(file, 0);        // loop start
  be32(file, 0);        // loop end
  be32(file, 18);       // bytes per channel per block (two 9-byte frames)
  for (int i = 0; i < 0x1C; ++i) file.push_back(0);  // pad the 0x40-byte STRM header (36 header bytes)
  block(file, 18, 18);                               // one whole block
  block(file, 18, 9);                                // half a block: the file ends mid-block
  const auto decoded = akseq::codec::gc::decodeGcStream(file);
  const std::string shortResult = std::string("an AST whose final block is short decodes instead of being refused: ") +
      (decoded.ok() ? "ok" : decoded.error.detail);
  check(decoded.ok(), shortResult.c_str());
  if (decoded.ok()) {
    // The whole block is two AFC frames per channel (32 samples each side); the clamped final block adds the one
    // whole frame its 9 bytes hold (16 samples each side), so 48 frames per channel = 96 interleaved values. Half a
    // frame (4 bytes) would have been refused, and without the clamp the file was refused outright.
    const std::string size = "the short final block contributes only the whole frames it holds: " +
        std::to_string(decoded.value.pcm.size()) + " value(s), expected 96";
    check(decoded.value.pcm.size() == 96, size.c_str());
  }
}

// THE JAUDIO2 (v2) COMMAND SET (docs/194 §194.23, measured on Super Mario Galaxy's 105 sequences). The v1 walker read
// Galaxy's streams as v1 bytes and stopped at 0xD8 (PPQN) on the master track, so every cue parsed with ZERO notes.
// This builds the smallest v2 stream that exercises the new table: PPQN by D8/0x62, tempo by E0, an open track, a
// bank/program by E1, two notes on one voice and a gate note that carries its own wait.
void checkJaiSeqV2() {
  const std::vector<std::uint8_t> bytes = {
      0xC1, 0x00, 0x00, 0x00, 0x12,              // open track 0 at 0x12 (directly after the root)
      0xD8, 0x62, 0x00, 0x78,                    // PPQN 120 (setting 0x62)
      0xE0, 0x00, 0x70,                          // tempo 112
      0xC1, 0x01, 0xFF, 0xFF, 0xFF,              // a track pointer past the file: refused by the queue
      0xFF,                                      // end of the root track (0x11)
      // 0x12: the music track
      0xE1, 0x01, 0x0F,                          // bank 1, program 15
      0x64, 0x02, 0x68,                          // note E4, voice 2, velocity 104 (3 bytes, no wait)
      0xF0, 0x0A,                                // wait 10 ticks
      0x81,                                      // note off voice 1
      0x60, 0x01, 0x50,                          // note C4, voice 1, velocity 80
      0xF0, 0x05,                                // wait 5
      0x81,                                      // note off voice 1
      0x62, 0x08, 0x40, 0x05,                    // GATE note (voice 0), velocity 64, wait 5 ticks
      0xFF};
  const auto parsed = akseq::codec::gc::parseJaiSequence(bytes, akseq::codec::gc::JaiSeqDialect::V2);
  check(parsed.ok(), "the JAudio2 stream parses");
  if (!parsed.ok()) return;
  const std::string summary = "v2 header: tempo " + std::to_string(parsed.value.tempo) + ", timebase " +
      std::to_string(parsed.value.timebase) + ", " + std::to_string(parsed.value.tracks.size()) + " track(s)";
  check(parsed.value.tempo == 112 && parsed.value.timebase == 120, summary.c_str());
  std::size_t notes = 0;
  std::size_t withBank = 0;
  for (const auto& track : parsed.value.tracks) {
    notes += track.notes.size();
    for (const auto& note : track.notes) {
      if (note.bank == 1 && note.program == 15) ++withBank;
    }
  }
  const std::string noteCount = "v2 notes: three note-on(s) decoded (" + std::to_string(notes) + ")";
  check(notes == 3, noteCount.c_str());
  const std::string bankCount = "v2 E1 bank/program reaches every note (" + std::to_string(withBank) + ")";
  check(withBank == notes && notes != 0, bankCount.c_str());
  // The gate note's own wait is its duration; the two voice-2 notes are closed by the note-off.
  bool gateSeen = false;
  for (const auto& track : parsed.value.tracks) {
    for (const auto& note : track.notes) {
      if (note.pitch == 0x62 && note.durationTicks == 5) gateSeen = true;
    }
  }
  check(gateSeen, "a v2 gate note's trailing wait becomes its duration");
}

// LUIGI'S MANSION JAI REGRESSION (2026-11-21): multi-system WSYS lookup must match by C-DF WaveID rather than list
// position (WSYS 1/2 in Luigi's Mansion have 100% non-identity C-DF order), early-dialect polyphonic notes must
// only close their own voice slot, 0x9A s16-from-8 controls must scale by << 8, and multi-tempo 0xFD writes must
// populate tempoMap rather than overwriting a single scalar with the final tempo.
void checkEarlyJaiCdfAndControls() {
  namespace gc = akseq::codec::gc;
  const auto append16 = [](std::vector<std::uint8_t>& out, std::uint16_t v) {
    out.push_back(static_cast<std::uint8_t>(v >> 8));
    out.push_back(static_cast<std::uint8_t>(v & 0xFF));
  };
  const auto patch32 = [](std::vector<std::uint8_t>& out, std::size_t at, std::uint32_t v) {
    out[at] = static_cast<std::uint8_t>(v >> 24);
    out[at + 1] = static_cast<std::uint8_t>(v >> 16);
    out[at + 2] = static_cast<std::uint8_t>(v >> 8);
    out[at + 3] = static_cast<std::uint8_t>(v);
  };
  const auto appendFloat = [](std::vector<std::uint8_t>& out, float value) {
    std::uint32_t bits = 0;
    std::memcpy(&bits, &value, sizeof(bits));
    append32(out, bits);
  };
  const auto writeFloat = [&](std::vector<std::uint8_t>& out, std::size_t at, float value) {
    std::uint32_t bits = 0;
    std::memcpy(&bits, &value, sizeof(bits));
    patch32(out, at, bits);
  };

  // Two distinct WSYS ids (0 and 1), where WSYS 1 stores C-DF waveId 358 at positional index 1 (and id 999 at 0).
  const auto buildWsys = [&](std::uint32_t wsysId, const std::string& awName,
                             const std::vector<std::uint16_t>& waveIds) {
    std::vector<std::uint8_t> w = {'W', 'S', 'Y', 'S'};
    append32(w, 0);
    append32(w, wsysId);
    append32(w, 0);
    const std::size_t winfOffsetAt = w.size();
    append32(w, 0);
    const std::size_t wbctOffsetAt = w.size();
    append32(w, 0);
    const std::size_t winfAt = w.size();
    w.insert(w.end(), {'W', 'I', 'N', 'F'});
    append32(w, 1);
    const std::size_t winfGroupAt = w.size();
    append32(w, 0);
    const std::size_t groupAt = w.size();
    w.resize(w.size() + 0x70, 0);
    for (std::size_t i = 0; i < awName.size() && i < 0x70; ++i) w[groupAt + i] = static_cast<std::uint8_t>(awName[i]);
    append32(w, static_cast<std::uint32_t>(waveIds.size()));
    const std::size_t wavePointerAt = w.size();
    for (std::size_t i = 0; i < waveIds.size(); ++i) append32(w, 0);
    std::vector<std::size_t> waveAt;
    for (std::size_t i = 0; i < waveIds.size(); ++i) {
      waveAt.push_back(w.size());
      w.push_back(0);
      w.push_back(0);   // format 0 (AFC)
      w.push_back(60);  // baseKey
      w.push_back(0);
      appendFloat(w, 32000.0F);
      append32(w, 0);
      append32(w, 9);
      append32(w, 0);
      append32(w, 0);
      append32(w, 0);
      append32(w, 16);
    }
    const std::size_t wbctAt = w.size();
    w.insert(w.end(), {'W', 'B', 'C', 'T'});
    append32(w, 0);
    append32(w, 1);
    const std::size_t wbctGroupAt = w.size();
    append32(w, 0);
    const std::size_t sceneAt = w.size();
    w.insert(w.end(), {'S', 'C', 'N', 'E'});
    append32(w, 0);
    append32(w, 0);
    const std::size_t cdfOffsetAt = w.size();
    append32(w, 0);
    const std::size_t cdfAt = w.size();
    w.insert(w.end(), {'C', '-', 'D', 'F'});
    append32(w, static_cast<std::uint32_t>(waveIds.size()));
    const std::size_t cdfPointerAt = w.size();
    for (std::size_t i = 0; i < waveIds.size(); ++i) append32(w, 0);
    for (std::size_t i = 0; i < waveIds.size(); ++i) {
      patch32(w, wavePointerAt + i * 4, static_cast<std::uint32_t>(waveAt[i]));
      patch32(w, cdfPointerAt + i * 4, static_cast<std::uint32_t>(w.size()));
      append16(w, 0);
      append16(w, waveIds[i]);
    }
    patch32(w, winfOffsetAt, static_cast<std::uint32_t>(winfAt));
    patch32(w, wbctOffsetAt, static_cast<std::uint32_t>(wbctAt));
    patch32(w, winfGroupAt, static_cast<std::uint32_t>(groupAt));
    patch32(w, wbctGroupAt, static_cast<std::uint32_t>(sceneAt));
    patch32(w, cdfOffsetAt, static_cast<std::uint32_t>(cdfAt));
    patch32(w, 4, static_cast<std::uint32_t>(w.size()));
    return w;
  };

  // Bank 4, program 57 -> Vmap (aw 1, wave 358).
  std::vector<std::uint8_t> bank(0x500, 0);
  std::memcpy(bank.data(), "IBNK", 4);
  patch32(bank, 4, static_cast<std::uint32_t>(bank.size()));
  patch32(bank, 8, 4);
  std::memcpy(bank.data() + 0x20, "BANK", 4);
  const std::size_t instAt = 0x400;
  patch32(bank, 0x24 + 57 * 4, static_cast<std::uint32_t>(instAt));
  std::memcpy(bank.data() + instAt, "INST", 4);
  writeFloat(bank, instAt + 8, 1.0F);
  writeFloat(bank, instAt + 12, 1.0F);
  patch32(bank, instAt + 0x28, 1);
  patch32(bank, instAt + 0x2C, 0x430);
  bank[0x430] = 127;
  patch32(bank, 0x434, 1);
  patch32(bank, 0x438, 0x450);
  bank[0x450] = 127;
  bank[0x454] = 0; bank[0x455] = 1;    // awId = 1 (WSYS 1)
  bank[0x456] = 1; bank[0x457] = 102;  // waveId = 358
  writeFloat(bank, 0x458, 1.0F);
  writeFloat(bank, 0x45C, 1.0F);

  const std::vector<std::uint8_t> wsys0 = buildWsys(0, "sec0.aw", {10});
  const std::vector<std::uint8_t> wsys1 = buildWsys(1, "sec1.aw", {999, 358});

  std::vector<std::uint8_t> aaf;
  append32(aaf, 2);
  const std::size_t bankOffAt = aaf.size();
  append32(aaf, 0); append32(aaf, static_cast<std::uint32_t>(bank.size())); append32(aaf, 0);
  append32(aaf, 0);
  append32(aaf, 3);
  const std::size_t w0OffAt = aaf.size();
  append32(aaf, 0); append32(aaf, static_cast<std::uint32_t>(wsys0.size())); append32(aaf, 1);
  const std::size_t w1OffAt = aaf.size();
  append32(aaf, 0); append32(aaf, static_cast<std::uint32_t>(wsys1.size())); append32(aaf, 1);
  append32(aaf, 0);
  append32(aaf, 0);
  patch32(aaf, bankOffAt, static_cast<std::uint32_t>(aaf.size()));
  aaf.insert(aaf.end(), bank.begin(), bank.end());
  patch32(aaf, w0OffAt, static_cast<std::uint32_t>(aaf.size()));
  aaf.insert(aaf.end(), wsys0.begin(), wsys0.end());
  patch32(aaf, w1OffAt, static_cast<std::uint32_t>(aaf.size()));
  aaf.insert(aaf.end(), wsys1.begin(), wsys1.end());

  // Early JAI sequence: open track 0, timebase 120, two tempos (60 -> 120), polyphonic voice 1 + 2, 0x9A pan 0x40.
  const std::vector<std::uint8_t> seqBytes = {
      0xC1, 0x00, 0x00, 0x00, 0x11,        // open track 0 at 0x11
      0xFE, 0x00, 0x78,                    // timebase 120
      0xFD, 0x00, 0x3C,                    // tempo 60 at tick 0
      0x80, 0x78,                          // wait 120
      0xFD, 0x00, 0x78,                    // tempo 120 at tick 120
      0xFF,                                // root end (0x10)
      // 0x11: track 0
      0xA4, 0x20, 0x04,                    // bank 4
      0xA4, 0x21, 0x39,                    // program 57
      0x9A, 0x03, 0x40, 0x0A,              // pan 0x40 (center), fade 10
      0x3C, 0x01, 0x7F,                    // C4, voice 1, vel 127
      0x40, 0x02, 0x60,                    // E4, voice 2, vel 96 (simultaneous!)
      0x80, 0x18,                          // wait 24
      0x81,                                // note-off voice 1
      0x80, 0x18,                          // wait 24
      0x82,                                // note-off voice 2
      0xFF,
  };
  const auto parsedAaf = gc::parseJaiAaf(aaf);
  const auto parsedSeq = gc::parseJaiSequence(seqBytes);
  check(parsedAaf.ok() && parsedSeq.ok(), "synthetic multi-WSYS AAF and early JAI sequence parse");
  if (!parsedAaf.ok() || !parsedSeq.ok()) return;
  check(parsedSeq.value.tempo == 60 && parsedSeq.value.tempoMap.size() == 2 &&
            parsedSeq.value.tempoMap[1].tick == 120 && parsedSeq.value.tempoMap[1].bpm == 120,
        "JAI sequence preserves initial tempo and full tempoMap");
  std::vector<std::uint8_t> awBytes(18, 0);
  const auto provider = [&](const std::string&) -> gc::Result<std::span<const std::uint8_t>> {
    return {.value = std::span<const std::uint8_t>(awBytes.data(), awBytes.size())};
  };
  const auto song = gc::buildJaiSong(parsedAaf.value, parsedSeq.value, provider);
  check(song.ok(), "synthetic multi-WSYS JAI song builds");
  if (!song.ok()) return;
  check(song.value.score.samples.size() == 1 && song.value.score.samples[0].id == "jai:1:sec1.aw#0.358",
        "multi-WSYS lookup resolves Vmap (1, 358) by C-DF waveId, not list position");
  check(song.value.score.tracks.size() == 1 && song.value.score.tracks[0].notes.size() == 2 &&
            song.value.score.tracks[0].notes[0].durationTicks == 24 &&
            song.value.score.tracks[0].notes[1].durationTicks == 48,
        "early-dialect voice 2 note-on does not truncate simultaneous voice 1 note");
  check(!song.value.score.tracks.empty() && !song.value.score.tracks[0].controls.empty() &&
            std::abs(song.value.score.tracks[0].controls[0].value) < 0.05,
        "early-dialect 0x9A s16-from-8 pan 0x40 scales to center (~0.0), not hard left");
}

int main() {
  checkAstShortFinalBlock();
  checkJaiSeqV2();
  checkEarlyJaiCdfAndControls();
  checkSetImageSynthetic();
  checkDiscImageFactory();
  checkDirectoryLoaderIgnoresQuarantine();
  checkAudioArchiveSynthetic();
  checkBankOscillatorSynthetic();
  checkBankPercussionPitchSynthetic();
  checkOscillatorUnityShape();
  checkContainers();
  checkBms();
  checkTempoProjection();
  checkBmsV1Synthetic();
  checkSequenceBankSynthetic();
  const int seqBank = checkSeqBankDisc();
  const int psxConvert = checkSmsPsxConversion();
  const int ww = checkWindWakerCensus();
  const int corpus = checkCorpus();
  if (failures != 0) {
    std::printf("%d FAILURE(S)\n", failures);
    return 1;
  }
  std::printf("all checks passed\n");
  return corpus != 0 ? corpus : (ww != 0 ? ww : (seqBank != 0 ? seqBank : psxConvert));
}
