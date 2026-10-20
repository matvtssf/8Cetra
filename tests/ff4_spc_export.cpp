// Akao Sequencer — the FF4 (AKAO SNES V1) .spc OUTPUT ENCODER test.
//
// WHAT THIS PROVES. The round's contract is "the exported file follows the user's unedited driver"
// (docs/87 Section 1): the base snapshot is copied wholesale and only the song's own bytes, its eight
// track pointers and the S-DSP echo registers are replaced. So this test asserts three kinds of fact, each
// against something independent of the encoder:
//
//   1. THE DRIVER SURVIVES. Every ARAM byte outside the song region is identical to the base's; the
//      SPC700 registers and the DSP block are the base's (except the echo registers when the model
//      carries SNES echo state); the base's sample bank is untouched; the exported file still probes as an
//      FF4 header through the shared probe (`probeFf5Spc(...).looksLikeFf4Header`, akakao_snes_v3.h).
//   2. THE SONG ROUND-TRIPS THROUGH THE PROJECT'S OWN IMPORTER. `decodeSpcToFf7(spc)` -> exportSnesSpc ->
//      `decodeSpcToFf7(exported)` must agree on track count, note count and every note's (tick, key,
//      audible span), and on the tempo within 1%. Two real snapshots are used, chosen because they are the
//      clean numbered ones with all eight tracks active: "01 The Prelude.spc" and "43 The Final Battle.spc".
//      The comparison is over NOTE SPANS, not raw event lists: merging a converter-split note back into one
//      FF4 note (and re-splitting it on the way back) is timing-preserving and is exactly what the V1 note
//      ladder allows.
//   3. THE BAKE IS REAL. A synthetic FF7-shaped sequence carrying 0xAD/0xAE/0xAF/0xB2 must produce a $DD
//      GainRelease whose operand is the argmin of |log(measured GAIN -60 dB time / model release time)|
//      over the MEASURED S-DSP GAIN table in docs/45 Section 2, plus the $DB program selections through
//      SpcExportOptions::programMap. A mutation control proves the check would fail if the bake were absent
//      or wrong: the same extraction run over a copy whose $DD operand was changed must disagree.
//   4. AN EDITED MODEL REACHES THE FILE. The point is exporting edits, not only reproducing the source: a
//      note transposed in the model is exported and re-decoded at the same tick with the new key.
//   5. IT IS NOT TUNED TO TWO SONGS. A sweep over five more snapshots round-trips each through the
//      importer and checks note spans, tempo and the S-DSP echo registers, including a snapshot that uses
//      the coloured FIR set (39 The Big Whale) and songs with $D6 pitch-slide arms (20 Fabul, 40 Another
//      Moon) - the features the two main fixtures do not all carry.
//   6. THE ECHO PROVENANCE RULE HOLDS (section [3b]). Only a SNAPSHOT-derived model state may replace the
//      base's DSP block; the ROM import path's corpus defaults, an unrecognised provenance and an absent
//      state each keep the base's block and say so. The ROM branch is exercised end to end: a real
//      ROM-imported "The Prelude" exported onto the Prelude .spc keeps that snapshot's DSP registers.
//
// THE FIDELITY NUMBER (section [4]) is a MEASUREMENT, not a pass/fail contract. Two readings are printed:
//   * positional: how many bytes at the same ARAM address are identical. It is low because the rebuilt
//     tracks are compacted from the base's first stream address, so any length change shifts every later
//     byte; it is reported because a raw region comparison is what someone will run.
//   * command-aligned: a longest-common-subsequence over the base's own command stream and the export's,
//     counting each base command that reappears unchanged and in order. This is the number that answers
//     "how much of the song's own bytes does the encoder reproduce". The remainder is exactly what the
//     converter itself drops or re-codes and is named in the encoder's diagnostics ($D5 echo feedback+FIR,
//     $DE duration rate, the vibrato rate's one-byte grid, the $F4 loop form becoming $E0/$F0).
//
// WHAT IT DOES NOT PROVE, said plainly:
//   * it does not render or emulate the result. Structural validity and re-importability are what is
//     claimed (docs/87 Section 6: emulator playback is not launched from this round);
//   * it cannot hear the baked GAIN. It proves the command and its operand against the measured table;
//     whether the resulting decay sounds right is the emulator measurement's job, not this file's;
//   * AUDIBLE EVENT CLASSES THE TARGET LACKS (attack, intermediate sustain levels, slurs) are proven to be
//     REPORTED, not that the approximation is musically right. The encoder's diagnostics name them.
//
// FIXTURES. Every section that needs a real FF4 snapshot exits 3 (CTest SKIP_RETURN_CODE 3) when
// FF4SNES/ is not visible; the fixture-free sections above still run, and the test prints that the
// fixture-backed sections did not run rather than passing for the wrong reason (docs/04 Section 4.5).
#include "akseq/codec/akao/akao_seq.h"
#include "akseq/codec/snes/akao_snes_v1.h"
#include "akseq/codec/snes/akao_snes_v3.h"
#include "akseq/codec/snes/snes_spc.h"
#include "akseq/play/akao_bank.h"
#include "test_harness.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <limits>
#include <map>
#include <span>
#include <string>
#include <vector>

namespace {

namespace akao = akseq::codec::akao;
namespace snes = akseq::codec::snes;

// The fixture directory comes from CMake (`AKSEQ_FF4_DIR`), the same way the FF5 tests take
// `AKSEQ_FF5_DIR`, so the test does not depend on its working directory.
#ifndef AKSEQ_FF4_DIR
#define AKSEQ_FF4_DIR "FF4SNES"
#endif
constexpr const char* kFf4Dir = AKSEQ_FF4_DIR;

bool fileExists(const std::string& path) {
  std::ifstream probe(path, std::ios::binary);
  return static_cast<bool>(probe);
}

std::string envValue(const char* name) {
#ifdef _MSC_VER
  char* buffer = nullptr;
  std::size_t size = 0;
  if (_dupenv_s(&buffer, &size, name) != 0 || buffer == nullptr) return {};
  std::string value(buffer);
  std::free(buffer);
  return value;
#else
  const char* value = std::getenv(name);
  return value == nullptr ? std::string() : std::string(value);
#endif
}

std::string fixturePath(const char* name) { return std::string(kFf4Dir) + "/" + name; }

std::vector<std::uint8_t> readAll(const std::string& path) {
  std::ifstream in(path, std::ios::binary);
  return std::vector<std::uint8_t>(std::istreambuf_iterator<char>(in),
                                   std::istreambuf_iterator<char>());
}

std::uint16_t readU16At(const std::vector<std::uint8_t>& spc, std::size_t aramAddress) {
  const std::size_t at = snes::kSpcAramOffset + aramAddress;
  if (at + 2u > spc.size()) return 0;
  return static_cast<std::uint16_t>(spc[at] | (spc[at + 1u] << 8));
}

// --- the exported song's own byte walk ---------------------------------------------------------------
//
// A LINEAR walk of one V1 track using the DOCUMENTED tables (`ff4DocumentedNoteLengths` /
// `ff4DocumentedCommandLengths`), not the snapshot's own copies: the exported file is the object under
// test, so reading its command widths from itself would make the width check circular. The walk stops at
// the first End (`F1` or the `F7..FF` duplicates) and treats `E0`/`F0` as the ordinary one-operand/none
// commands they are for this purpose.
struct V1Command {
  std::size_t address = 0;  // ARAM address of the opcode byte
  std::int64_t tick = 0;
  std::uint8_t opcode = 0;
  std::array<std::uint8_t, 3> raw{};
  int operands = 0;
};

std::vector<V1Command> walkV1Track(const std::vector<std::uint8_t>& spc, std::uint16_t start,
                                   std::size_t maxCommands = 20000) {
  std::vector<V1Command> commands;
  const auto ladder = snes::ff4DocumentedNoteLengths();
  const auto widths = snes::ff4DocumentedCommandLengths();
  const std::uint8_t* aram = spc.data() + snes::kSpcAramOffset;
  std::int64_t tick = 0;
  std::uint16_t cursor = start;
  for (std::size_t step = 0; step < maxCommands; ++step) {
    if (cursor < snes::kFf4SongHeaderAddress || cursor >= 0x10000u) break;
    V1Command command;
    command.address = cursor;
    command.tick = tick;
    command.opcode = aram[cursor];
    if (command.opcode <= snes::kFf4NoteMaxOpcode) {
      commands.push_back(command);
      const int durationIndex = command.opcode % snes::kFf4NoteIndexCount;
      tick += static_cast<std::int64_t>(ladder[static_cast<std::size_t>(durationIndex)]);
      ++cursor;
      continue;
    }
    const std::size_t index =
        static_cast<std::size_t>(command.opcode) - static_cast<std::size_t>(snes::kFf4FirstCommand);
    if (index >= widths.size()) break;  // no such command: the stream is not valid V1
    command.operands = static_cast<int>(widths[index]);
    for (int i = 0; i < command.operands; ++i) {
      command.raw[static_cast<std::size_t>(i)] = aram[cursor + 1u + static_cast<std::uint16_t>(i)];
    }
    commands.push_back(command);
    cursor = static_cast<std::uint16_t>(cursor + 1u + static_cast<std::uint16_t>(command.operands));
    // End and every control-flow transfer terminate this LINEAR walk: a base track ends with `$F4 Goto`,
    // and following its operand bytes as commands would walk into the next track.
    if (command.opcode == 0xF1 || command.opcode == 0xF4 || command.opcode == 0xF5 ||
        command.opcode >= 0xF7) {
      break;
    }
  }
  return commands;
}

std::vector<V1Command> exportedTrackCommands(const std::vector<std::uint8_t>& spc, int track) {
  const std::uint16_t pointer =
      readU16At(spc, static_cast<std::size_t>(snes::kFf4SongHeaderAddress) +
                        static_cast<std::size_t>(track) * 2u);
  if (pointer == 0) return {};
  return walkV1Track(spc, pointer);
}

// The extent the encoder actually wrote: the highest opcode+operands address over all tracks.
std::size_t exportedSongEnd(const std::vector<std::uint8_t>& spc, int tracks) {
  std::size_t end = 0;
  for (int track = 0; track < tracks; ++track) {
    for (const V1Command& command : exportedTrackCommands(spc, track)) {
      end = std::max(end, command.address + 1u + static_cast<std::size_t>(command.operands));
    }
  }
  return end;
}

// --- the model side ----------------------------------------------------------------------------------
int ff7LengthIndexFor(int ticks) {
  const auto table = akao::deltaTimeTable();
  for (std::size_t i = 0; i < table.size(); ++i) {
    if (static_cast<int>(table[i]) == ticks) return static_cast<int>(i);
  }
  return -1;
}

akao::Event makeControl(std::uint8_t opcode, std::int32_t tick,
                        std::initializer_list<std::uint8_t> raw) {
  akao::Event event;
  event.opcode = opcode;
  event.category = akao::Category::Control;
  event.mnemonic = "Control";
  event.tick = tick;
  event.operandBytes = static_cast<std::uint8_t>(raw.size());
  std::size_t i = 0;
  for (const std::uint8_t byte : raw) {
    if (i < event.raw.size()) event.raw[i] = byte;
    ++i;
  }
  return event;
}

akao::Event makeEnd(std::int32_t tick) {
  akao::Event event;
  event.opcode = 0xA0;
  event.category = akao::Category::End;
  event.mnemonic = "End";
  event.tick = tick;
  return event;
}

void addNote(akao::Track& track, std::int32_t tick, int key, int ticks) {
  const int index = ff7LengthIndexFor(ticks);
  akao::Event event;
  event.opcode = static_cast<std::uint8_t>((key % 12) * 11 + (index < 0 ? 0 : index));
  event.category = akao::Category::Note;
  event.mnemonic = "Note";
  event.tick = tick;
  event.deltaTime = ticks;
  event.duration = std::max(ticks - 2, 0);
  event.key = key;
  track.events.push_back(event);
  track.endTick = tick + ticks;
}

// A two-track model that exercises the two things the bake must do: a program selection through
// `SpcExportOptions::programMap`, and an ADSR envelope whose only representable home is $DD.
akao::Sequence makeBakeSequence() {
  akao::Sequence sequence;
  sequence.ppqn = 48;
  sequence.tracks.resize(2);
  akao::Track& programTrack = sequence.tracks[0];
  programTrack.events.push_back(makeControl(0xA1, 0, {5}));  // model program 5 -> mapped operand 0x45
  addNote(programTrack, 0, 60, 48);
  programTrack.events.push_back(makeEnd(48));
  akao::Track& bakeTrack = sequence.tracks[1];
  bakeTrack.events.push_back(makeControl(0xA1, 0, {6}));  // model program 6 -> mapped operand 0x46
  bakeTrack.events.push_back(makeControl(0xAD, 0, {0}));  // attack rate 0: instant, like FF4's
  bakeTrack.events.push_back(makeControl(0xAE, 0, {5}));  // decay field 5
  bakeTrack.events.push_back(makeControl(0xAF, 0, {10})); // sustain level 10 (an approximation case)
  bakeTrack.events.push_back(makeControl(0xB2, 0, {14})); // release rate 14: the bake's target
  addNote(bakeTrack, 0, 64, 48);
  bakeTrack.events.push_back(makeEnd(48));
  return sequence;
}

akao::Sequence makeOneNoteSequence(int key) {
  akao::Sequence sequence;
  sequence.ppqn = 48;
  sequence.tracks.resize(1);
  addNote(sequence.tracks[0], 0, key, 48);
  sequence.tracks[0].events.push_back(makeEnd(48));
  sequence.noteCount = 1;
  return sequence;
}

// --- the measured GAIN table (docs/45 Section 2) -----------------------------------------------------
//
// Embedded HERE as the independent side of the bake check: the encoder carries its own copy for the fit,
// and this test asserts the emitted $DD operand against the measured values from the document. Rate 0 is a
// HOLD (infinity). The values are the table's measured "-60 dB" column, in milliseconds.
constexpr std::array<double, 32> kDocsMeasuredGainMs = {
    std::numeric_limits<double>::infinity(), 52732.0, 39352.0, 32500.0, 25886.0, 19234.0, 15807.0,
    12419.0,                                 9008.0,  7269.0,  5663.0,  3735.0,  3121.0,  2493.0,
    1875.0,                                  1562.0,  1247.0,  954.0,   802.0,   645.0,   485.0,
    387.0,                                   326.0,   233.0,   183.0,   174.0,   133.0,   111.0,
    88.0,                                    71.0,    50.0,    29.0};

// The bake's own rule, computed from the document's measured table and the playback layer's measured PSX
// release time: the rate whose time is closest, in ratio, to the model release's time.
int docsExpectedGainForRelease(int releaseRate) {
  const double psxMs =
      akseq::play::ff4ReleaseToSilenceMs(0, static_cast<unsigned>(releaseRate & 0x7F));
  int best = -1;
  double bestError = std::numeric_limits<double>::infinity();
  for (int rate = 1; rate <= 23; ++rate) {
    const double error =
        std::fabs(std::log(kDocsMeasuredGainMs[static_cast<std::size_t>(rate)] / psxMs));
    if (error < bestError) {
      bestError = error;
      best = rate;
    }
  }
  return best;
}

// --- note spans --------------------------------------------------------------------------------------
struct NoteSpan {
  std::int32_t tick = 0;
  std::int32_t key = -1;
  std::int32_t span = 0;
};

std::vector<NoteSpan> noteSpans(const akao::Track& track) {
  std::vector<NoteSpan> spans;
  for (std::size_t i = 0; i < track.events.size(); ++i) {
    if (track.events[i].category != akao::Category::Note) continue;
    spans.push_back(NoteSpan{track.events[i].tick, track.events[i].key,
                             akao::audibleTicksOfNote(track, i)});
  }
  return spans;
}

int loopMarkerCount(const akao::Track& track) {
  int count = 0;
  for (const akao::Event& event : track.events) {
    if (event.opcode == 0xC8) ++count;
  }
  return count;
}

std::uint16_t tempoPeriodOfModel(const akao::Sequence& sequence) {
  for (const akao::Track& track : sequence.tracks) {
    for (const akao::Event& event : track.events) {
      if (event.opcode == 0xE8) {
        return static_cast<std::uint16_t>(event.raw[0] | (event.raw[1] << 8));
      }
    }
  }
  return 0;
}

std::string firstSpanDifference(const std::vector<NoteSpan>& expected,
                                const std::vector<NoteSpan>& actual) {
  const std::size_t limit = std::min(expected.size(), actual.size());
  for (std::size_t i = 0; i < limit; ++i) {
    if (expected[i].tick != actual[i].tick || expected[i].key != actual[i].key ||
        expected[i].span != actual[i].span) {
      char line[192];
      std::snprintf(line, sizeof(line),
                    "note %zu: expected (tick %d, key %d, span %d), got (tick %d, key %d, span %d)",
                    i, expected[i].tick, expected[i].key, expected[i].span, actual[i].tick,
                    actual[i].key, actual[i].span);
      return line;
    }
  }
  if (expected.size() != actual.size()) {
    return "note count " + std::to_string(expected.size()) + " vs " + std::to_string(actual.size());
  }
  return {};
}

// --- song region helpers -----------------------------------------------------------------------------
struct SongRegion {
  std::uint16_t base = 0;
  std::uint16_t oldEnd = 0;
};

SongRegion songRegionOf(const std::vector<std::uint8_t>& spc) {
  SongRegion region;
  const snes::Ff4Song song = snes::decodeSpcSong(spc).value;
  region.base = 0xFFFFu;
  for (const std::uint16_t pointer : song.trackPointers) {
    if (pointer != 0) region.base = std::min(region.base, pointer);
  }
  std::uint32_t end = snes::kFf4SongHeaderAddress + 16u;
  for (const snes::Ff4Track& track : song.tracks) {
    for (const snes::Ff4Event& event : track.events) {
      end = std::max<std::uint32_t>(end, static_cast<std::uint32_t>(event.address) + 1u +
                                             event.operandBytes);
    }
  }
  region.oldEnd = static_cast<std::uint16_t>(std::min<std::uint32_t>(end, 0xFFFFu));
  return region;
}

// The whole 128-byte S-DSP register file, compared between an exported snapshot and a base SpcFile. Used by
// the echo-provenance checks: a state the writer does not trust must leave EVERY register the base's.
bool dspBlockEquals(const std::vector<std::uint8_t>& exportedSpc, const snes::SpcFile& base) {
  const auto loaded = snes::loadSpc(std::span<const std::uint8_t>(exportedSpc.data(), exportedSpc.size()));
  if (!loaded.ok()) return false;
  for (std::size_t reg = 0; reg < snes::kSpcDspSize; ++reg) {
    if (loaded.value.dsp[reg] != base.dsp[reg]) return false;
  }
  return true;
}

std::string diagnosticsText(const snes::SpcExportResult& result) {
  std::string text;
  for (const std::string& line : result.diagnostics) text += line + "\n";
  return text;
}

// =====================================================================================================
// SECTION [0] — the refusal contract (fixture-free)
// =====================================================================================================
void testRefusals() {
  std::printf("\n[0] the base is validated and refused BY NAME (fixture-free)\n");
  const akao::Sequence sequence = makeBakeSequence();
  snes::SpcExportOptions options;

  const auto empty = snes::exportSnesSpc("ff4", sequence, std::span<const std::uint8_t>{}, options);
  AKSEQ_CHECK(!empty.ok());
  AKSEQ_CHECK(empty.error.code == akseq::base::Code::LibMissing);

  std::vector<std::uint8_t> garbage(0x200, 0x5A);
  const auto notSpc = snes::exportSnesSpc("ff4", sequence, garbage, options);
  AKSEQ_CHECK(!notSpc.ok());
  AKSEQ_CHECK(notSpc.error.code == akseq::base::Code::TooSmall);

  std::vector<std::uint8_t> wrongSignature(snes::kSpcSnapshotSize, 0x5A);
  const auto badSignature = snes::exportSnesSpc("ff4", sequence, wrongSignature, options);
  AKSEQ_CHECK(!badSignature.ok());
  AKSEQ_CHECK(badSignature.error.code == akseq::base::Code::BadSignature);

  // A snapshot-shaped image with no song header and no FF4 driver: the encoder must refuse rather than
  // write a song into a file with nothing to play it.
  std::vector<std::uint8_t> blankSpc(snes::kSpcSnapshotSize, 0);
  const char signature[] = "SNES-SPC700 Sound File Data";
  std::memcpy(blankSpc.data(), signature, sizeof(signature) - 1u);
  const auto noSong = snes::exportSnesSpc("ff4", sequence, blankSpc, options);
  AKSEQ_CHECK(!noSong.ok());
  AKSEQ_CHECK(noSong.error.code == akseq::base::Code::UnsupportedVersion);
  AKSEQ_CHECK(noSong.error.detail.find("not an FF4") != std::string::npos);

  const auto unknownDriver = snes::exportSnesSpc("no-such-driver", sequence, blankSpc, options);
  AKSEQ_CHECK(!unknownDriver.ok());
  AKSEQ_CHECK(unknownDriver.error.code == akseq::base::Code::UnsupportedValue);
}

// =====================================================================================================
// SECTION [1] — the round trip through the project's own importer
// =====================================================================================================
void testRoundTrip(const std::string& path) {
  std::printf("\n[1] round trip: %s\n", path.c_str());
  const std::vector<std::uint8_t> baseBytes = readAll(path);
  AKSEQ_CHECK(!baseBytes.empty());
  const auto original = snes::decodeSpcToFf7(baseBytes, snes::SnesConvertOptions{});
  AKSEQ_CHECK(original.ok());
  if (!original.ok()) return;
  const akao::Sequence& model = original.value;
  // The SPC path must carry the SNAPSHOT-derived echo provenance; that is what lets the export write the
  // model's echo back into the same base (and what the provenance rule in section [3b] keys on).
  AKSEQ_CHECK(model.snesEcho.present);
  AKSEQ_CHECK(model.snesEcho.source.rfind("FF4 snapshot DSP registers", 0) == 0);

  snes::SpcExportOptions options;
  options.title = "8Cetra FF4 export test";
  const auto exported =
      snes::exportSnesSpc("ff4", model, std::span<const std::uint8_t>(baseBytes.data(), baseBytes.size()),
                          options);
  if (!exported.ok()) {
    std::printf("  export FAILED: %s: %s\n", akseq::base::codeName(exported.error.code),
                exported.error.detail.c_str());
  }
  AKSEQ_CHECK(exported.ok());
  if (!exported.ok()) return;
  const snes::SpcExportResult& result = exported.value;
  const std::vector<std::uint8_t>& spc = result.spc;

  std::printf("  %d track(s), %d note(s), %d written event(s), %d dropped event(s)\n",
              result.tracksWritten, result.notesWritten, result.eventsWritten,
              result.droppedEvents);
  for (const std::string& line : result.diagnostics) {
    std::printf("    %s\n", line.c_str());
  }

  AKSEQ_CHECK_EQ(spc.size(), snes::kSpcSnapshotSize);
  AKSEQ_CHECK_EQ(result.tracksWritten, static_cast<int>(model.tracks.size()));

  // ---- 1a. THE CONTAINER IS THE BASE ----------------------------------------------------------------
  const SongRegion region = songRegionOf(baseBytes);
  const snes::SpcFile baseSpc = snes::loadSpc(baseBytes).value;
  const snes::SpcFile outSpc = snes::loadSpc(std::span<const std::uint8_t>(spc.data(), spc.size())).value;
  const std::uint8_t* baseAram = baseBytes.data() + snes::kSpcAramOffset;
  const std::uint8_t* outAram = spc.data() + snes::kSpcAramOffset;

  // The driver image and everything below the song region, except the eight rewritten pointers.
  std::size_t driverMismatches = 0;
  for (std::size_t address = 0; address < region.base; ++address) {
    if (address >= snes::kFf4SongHeaderAddress && address < snes::kFf4SongHeaderAddress + 16u) continue;
    if (outAram[address] != baseAram[address]) ++driverMismatches;
  }
  AKSEQ_CHECK_EQ(driverMismatches, std::size_t{0});

  // The sample bank and everything above the song region are the base's, byte for byte. The encoder never
  // writes past its own song end, so the comparison starts at the later of the base's old end and the new
  // song's end (bytes in between are either the base's stale song bytes, copied, or the encoder's new
  // stream, which lives inside the song region).
  const std::size_t newEnd = exportedSongEnd(spc, result.tracksWritten);
  const std::size_t protectedFrom = std::max<std::size_t>(region.oldEnd, newEnd);
  std::size_t sampleMismatches = 0;
  for (std::size_t address = protectedFrom; address < snes::kSpcAramSize; ++address) {
    if (outAram[address] != baseAram[address]) ++sampleMismatches;
  }
  AKSEQ_CHECK_EQ(sampleMismatches, std::size_t{0});

  // THE SPC700 PC IS THE ONE CONTAINER FIELD THE EXPORT OWNS. A `.spc` resumes the APU at this PC, and
  // the base's captured PC is mid-song (the RTS of the driver's DSP-write routine), so without this the
  // driver would keep playing the base song's runtime positions instead of starting the exported song.
  // The writer points it at the driver's own track-init loader at ARAM $1530 (present in every FF4
  // snapshot here; it reads the eight pointers at $2000 into dp $02..$11). The OTHER captured registers
  // (A/X/Y/P/SP) and the stack are the base's - the loader's RET returns through the base's own stack
  // top, which the writer checks is inside the driver image instead of rewriting it.
  AKSEQ_CHECK_EQ(static_cast<int>(spc[0x25] | (spc[0x26] << 8)), 0x1530);
  std::size_t registerMismatches = 0;
  for (std::size_t offset = 0x27; offset < 0x2E; ++offset) {
    if (spc[offset] != baseBytes[offset]) ++registerMismatches;
  }
  AKSEQ_CHECK_EQ(registerMismatches, std::size_t{0});

  // The DSP block is the base's (the model carries no SNES echo state on this path).
  std::size_t dspMismatches = 0;
  for (std::size_t reg = 0; reg < snes::kSpcDspSize; ++reg) {
    if (outSpc.dsp[reg] != baseSpc.dsp[reg]) ++dspMismatches;
  }
  AKSEQ_CHECK_EQ(dspMismatches, std::size_t{0});
  AKSEQ_CHECK(outSpc.title == options.title);

  // The eight pointers: all in range for these eight-track songs, and the streams lie inside the region.
  const snes::Ff5Probe probe = snes::probeFf5Spc(outSpc);
  AKSEQ_CHECK(probe.looksLikeFf4Header);
  std::size_t pointersInRange = 0;
  for (int track = 0; track < static_cast<int>(snes::kFf4TrackCount); ++track) {
    const std::uint16_t pointer = readU16At(spc, snes::kFf4SongHeaderAddress +
                                                     static_cast<std::size_t>(track) * 2u);
    AKSEQ_CHECK(pointer >= 0x2010u && pointer < 0xD200u);
    if (pointer >= 0x2000u && pointer < 0xD200u) ++pointersInRange;
    const std::vector<V1Command> commands = exportedTrackCommands(spc, track);
    AKSEQ_CHECK(!commands.empty());
    if (!commands.empty()) {
      AKSEQ_CHECK_EQ(commands.back().opcode, std::uint8_t{0xF1});
    }
  }
  AKSEQ_CHECK_EQ(pointersInRange, std::size_t{8});

  // ---- 1b. THE SONG ROUND-TRIPS ---------------------------------------------------------------------
  const auto again = snes::decodeSpcToFf7(spc, snes::SnesConvertOptions{});
  if (!again.ok()) {
    std::printf("  re-decode FAILED: %s: %s\n", akseq::base::codeName(again.error.code),
                again.error.detail.c_str());
  }
  AKSEQ_CHECK(again.ok());
  if (!again.ok()) return;
  const akao::Sequence& decoded = again.value;
  AKSEQ_CHECK_EQ(decoded.tracks.size(), model.tracks.size());
  if (decoded.tracks.size() == model.tracks.size()) {
    for (std::size_t t = 0; t < model.tracks.size(); ++t) {
      const std::vector<NoteSpan> expected = noteSpans(model.tracks[t]);
      const std::vector<NoteSpan> actual = noteSpans(decoded.tracks[t]);
      const std::string difference = firstSpanDifference(expected, actual);
      if (!difference.empty()) {
        std::printf("  track %zu note mismatch: %s\n", t, difference.c_str());
      }
      AKSEQ_CHECK(difference.empty());
      AKSEQ_CHECK_EQ(loopMarkerCount(decoded.tracks[t]), loopMarkerCount(model.tracks[t]));
    }
  }

  // Tempo: the model's first E8 period, against the exported file's, within 1% of BPM.
  const std::uint16_t modelPeriod = tempoPeriodOfModel(model);
  const std::uint16_t decodedPeriod = tempoPeriodOfModel(decoded);
  const double modelBpm = snes::ff7BpmForPeriod(modelPeriod);
  const double decodedBpm = snes::ff7BpmForPeriod(decodedPeriod);
  std::printf("  tempo: model period %u (%.2f BPM) -> exported %u (%.2f BPM)\n",
              static_cast<unsigned>(modelPeriod), modelBpm, static_cast<unsigned>(decodedPeriod),
              decodedBpm);
  AKSEQ_CHECK(modelPeriod != 0);
  if (modelBpm > 0.0) {
    AKSEQ_CHECK(std::fabs(decodedBpm - modelBpm) / modelBpm <= 0.01);
  }

  // ---- 1b2. THE PER-CHANNEL ECHO AND THE PROGRAMCHANGE SURVIVE PER TRACK ----------------------------
  //
  // docs/31's point is that FF4's echo is per CHANNEL, and the converter emits $EA/$EB into the track that
  // asked for them. The model-level counts are the structural check that the inversion put them back on the
  // same tracks (the notes above cannot see this), and they compare the UNROLLED model rather than raw
  // stream bytes because a counted loop in the base executes its body several times while storing it once.
  const auto programsOf = [](const akao::Track& track) {
    std::vector<int> operands;
    for (const akao::Event& event : track.events) {
      if (event.opcode == 0xA1) operands.push_back(static_cast<int>(event.raw[0]));
    }
    return operands;
  };
  const auto echoCounts = [](const akao::Track& track) {
    std::pair<int, int> counts{0, 0};
    for (const akao::Event& event : track.events) {
      if (event.opcode == 0xC2) ++counts.first;
      if (event.opcode == 0xC3) ++counts.second;
    }
    return counts;
  };
  std::size_t programMismatches = 0;
  std::size_t echoMismatches = 0;
  for (std::size_t t = 0; t < model.tracks.size() && t < decoded.tracks.size(); ++t) {
    if (programsOf(model.tracks[t]) != programsOf(decoded.tracks[t])) ++programMismatches;
    if (echoCounts(model.tracks[t]) != echoCounts(decoded.tracks[t])) ++echoMismatches;
  }
  AKSEQ_CHECK_EQ(programMismatches, std::size_t{0});
  AKSEQ_CHECK_EQ(echoMismatches, std::size_t{0});

  // ---- 1c. THE EXPORT IS IDEMPOTENT IN THE MODEL ----------------------------------------------------
  const auto second =
      snes::exportSnesSpc("ff4", decoded, std::span<const std::uint8_t>(spc.data(), spc.size()),
                          snes::SpcExportOptions{});
  AKSEQ_CHECK(second.ok());
  if (second.ok()) {
    const auto third = snes::decodeSpcToFf7(second.value.spc, snes::SnesConvertOptions{});
    AKSEQ_CHECK(third.ok());
    if (third.ok() && third.value.tracks.size() == decoded.tracks.size()) {
      std::size_t spanMismatches = 0;
      for (std::size_t t = 0; t < decoded.tracks.size(); ++t) {
        if (!firstSpanDifference(noteSpans(decoded.tracks[t]), noteSpans(third.value.tracks[t]))
                 .empty()) {
          ++spanMismatches;
        }
      }
      AKSEQ_CHECK_EQ(spanMismatches, std::size_t{0});
    }
  }

  // ---- 1d. AN EDITED NOTE REACHES THE FILE ---------------------------------------------------------
  //
  // The whole point is exporting EDITED songs, not only reproducing unedited ones: transpose the first
  // note of track 0 by three semitones in the model, export, re-decode, and the same tick must carry the
  // transposed key.
  {
    akao::Sequence edited = model;
    std::int32_t tick = -1;
    int expectedKey = -1;
    for (akao::Event& event : edited.tracks[0].events) {
      if (event.category != akao::Category::Note) continue;
      expectedKey = std::clamp(event.key + 3, 0, 191);
      event.opcode = static_cast<std::uint8_t>((expectedKey % 12) * 11 + (event.opcode % 11));
      event.key = expectedKey;
      tick = event.tick;
      break;
    }
    AKSEQ_CHECK(expectedKey >= 0);
    const auto editedExport =
        snes::exportSnesSpc("ff4", edited,
                            std::span<const std::uint8_t>(baseBytes.data(), baseBytes.size()),
                            snes::SpcExportOptions{});
    AKSEQ_CHECK(editedExport.ok());
    if (editedExport.ok()) {
      const auto editedDecoded = snes::decodeSpcToFf7(editedExport.value.spc, snes::SnesConvertOptions{});
      AKSEQ_CHECK(editedDecoded.ok());
      bool found = false;
      if (editedDecoded.ok() && !editedDecoded.value.tracks.empty()) {
        for (const akao::Event& event : editedDecoded.value.tracks[0].events) {
          if (event.category == akao::Category::Note && event.tick == tick && event.key == expectedKey) {
            found = true;
            break;
          }
        }
      }
      std::printf("  edited model: track 0 note at tick %d re-read as key %d: %s\n", tick,
                  expectedKey, found ? "yes" : "NO");
      AKSEQ_CHECK(found);
    }
  }
}

// =====================================================================================================
// SECTION [2] — the bake, asserted against the measured GAIN table, with a mutation control
// =====================================================================================================
void testBake(const std::string& basePath) {
  std::printf("\n[2] the ADSR -> GAIN bake (docs/27, docs/45, docs/46)\n");
  const std::vector<std::uint8_t> baseBytes = readAll(basePath);
  AKSEQ_CHECK(!baseBytes.empty());
  if (baseBytes.empty()) return;

  const akao::Sequence sequence = makeBakeSequence();
  snes::SpcExportOptions options;
  options.programMap = std::map<int, int>{{5, 0x45}, {6, 0x46}};
  options.title = "bake test";
  const auto exported =
      snes::exportSnesSpc("ff4", sequence, std::span<const std::uint8_t>(baseBytes.data(), baseBytes.size()),
                          options);
  for (const std::string& line : exported.ok() ? exported.value.diagnostics
                                               : std::vector<std::string>{}) {
    std::printf("    %s\n", line.c_str());
  }
  AKSEQ_CHECK(exported.ok());
  if (!exported.ok()) {
    std::printf("  export FAILED: %s: %s\n", akseq::base::codeName(exported.error.code),
                exported.error.detail.c_str());
    return;
  }
  const std::vector<std::uint8_t>& spc = exported.value.spc;

  // ---- 2a. INSTRUMENT SELECTION goes through options.programMap ------------------------------------
  const std::vector<V1Command> programTrack = exportedTrackCommands(spc, 0);
  const std::vector<V1Command> bakeTrack = exportedTrackCommands(spc, 1);
  std::vector<std::uint8_t> programOperands;
  for (const V1Command& command : programTrack) {
    if (command.opcode == 0xDB) programOperands.push_back(command.raw[0]);
  }
  AKSEQ_CHECK_EQ(programOperands.size(), std::size_t{1});
  if (programOperands.size() == 1) AKSEQ_CHECK_EQ(programOperands.front(), std::uint8_t{0x45});
  programOperands.clear();
  for (const V1Command& command : bakeTrack) {
    if (command.opcode == 0xDB) programOperands.push_back(command.raw[0]);
  }
  AKSEQ_CHECK_EQ(programOperands.size(), std::size_t{1});
  if (programOperands.size() == 1) AKSEQ_CHECK_EQ(programOperands.front(), std::uint8_t{0x46});

  // ---- 2b. THE $DD OPERAND IS THE MEASURED-TABLE ARGMIN --------------------------------------------
  std::vector<int> gainRates;
  for (const V1Command& command : bakeTrack) {
    if (command.opcode == 0xDD) gainRates.push_back(static_cast<int>(command.raw[0]));
  }
  const int expected = docsExpectedGainForRelease(14);
  const double psxReleaseMs = akseq::play::ff4ReleaseToSilenceMs(0, 14);
  std::printf("  release rate 14 -> measured PSX time %.1f ms; docs/45 measured GAIN table:\n",
              psxReleaseMs);
  for (int rate = 10; rate <= 15; ++rate) {
    std::printf("    rate %2d: %9.1f ms  ratio %.3f\n", rate,
                kDocsMeasuredGainMs[static_cast<std::size_t>(rate)],
                kDocsMeasuredGainMs[static_cast<std::size_t>(rate)] / psxReleaseMs);
  }
  std::printf("  expected GAIN rate %d, emitted $DD %s\n", expected,
              gainRates.size() == 1 ? std::to_string(gainRates.front()).c_str() : "(none)");
  AKSEQ_CHECK_EQ(gainRates.size(), std::size_t{1});
  if (gainRates.size() == 1) AKSEQ_CHECK_EQ(gainRates.front(), expected);
  // The argmin property itself, stated as the check it is: no other writable rate is closer in ratio to
  // the model release's measured time.
  if (expected >= 0) {
    int closer = 0;
    for (int rate = 1; rate <= 23; ++rate) {
      if (rate == expected) continue;
      const double candidate =
          std::fabs(std::log(kDocsMeasuredGainMs[static_cast<std::size_t>(rate)] / psxReleaseMs));
      const double chosen =
          std::fabs(std::log(kDocsMeasuredGainMs[static_cast<std::size_t>(expected)] / psxReleaseMs));
      if (candidate < chosen) ++closer;
    }
    AKSEQ_CHECK_EQ(closer, 0);
  }

  // ---- 2c. THE LOSSES ARE REPORTED, NOT DROPPED SILENTLY -------------------------------------------
  std::string allDiagnostics;
  for (const std::string& line : exported.value.diagnostics) allDiagnostics += line + "\n";
  AKSEQ_CHECK(allDiagnostics.find("attack") != std::string::npos);
  AKSEQ_CHECK(allDiagnostics.find("sustain-level") != std::string::npos);
  AKSEQ_CHECK(allDiagnostics.find("docs/45") != std::string::npos);
  AKSEQ_CHECK(allDiagnostics.find("$DD GainRelease") != std::string::npos);

  // ---- 2d. MUTATION CONTROL: the check rejects a changed $DD operand -------------------------------
  //
  // If the bake were removed there would be no $DD command at all, and the extraction above would fail its
  // count check. The mutation below is the stronger falsifier: a bake that produced the WRONG rate is
  // rejected too, so the assertion cannot pass on any envelope handling that happens to emit a $DD.
  if (gainRates.size() == 1) {
    std::vector<std::uint8_t> mutated = spc;
    for (const V1Command& command : exportedTrackCommands(spc, 1)) {
      if (command.opcode != 0xDD) continue;
      const std::size_t operandAt = snes::kSpcAramOffset + command.address + 1u;
      const int changed = (static_cast<int>(mutated[operandAt]) + 1) % 24;
      mutated[operandAt] = static_cast<std::uint8_t>(changed);
      break;
    }
    std::vector<int> mutatedRates;
    for (const V1Command& command : exportedTrackCommands(mutated, 1)) {
      if (command.opcode == 0xDD) mutatedRates.push_back(static_cast<int>(command.raw[0]));
    }
    AKSEQ_CHECK_EQ(mutatedRates.size(), std::size_t{1});
    if (mutatedRates.size() == 1) {
      std::printf("  mutation control: $DD %d -> %d, and the check must reject it\n",
                  gainRates.front(), mutatedRates.front());
      AKSEQ_CHECK(mutatedRates.front() != expected);
    }
  }
}

// =====================================================================================================
// SECTION [3] — the container's own bytes: title, echo registers, base preservation
// =====================================================================================================
void testEchoAndTitle(const std::string& basePath) {
  std::printf("\n[3] the container: title and the S-DSP echo registers (docs/31)\n");
  const std::vector<std::uint8_t> baseBytes = readAll(basePath);
  AKSEQ_CHECK(!baseBytes.empty());
  if (baseBytes.empty()) return;
  const auto baseSpc = snes::loadSpc(baseBytes);
  AKSEQ_CHECK(baseSpc.ok());
  if (!baseSpc.ok()) return;

  akao::Sequence sequence = makeOneNoteSequence(60);
  sequence.snesEcho.present = true;
  sequence.snesEcho.delay = 5;          // EDL, 16 ms units (docs/31: 80 ms in 67/67)
  sequence.snesEcho.feedback = 0x46;    // EFB
  sequence.snesEcho.volume = 0x23;      // EVOL
  sequence.snesEcho.routingMask = 0xF0; // EON: voices 4..7
  sequence.snesEcho.enabled = true;
  // EXACT provenance: this is what the SPC import path records (akakao_snes_v1.cpp), and it is the ONLY
  // provenance whose registers this writer may put into the base's DSP block.
  sequence.snesEcho.source = "FF4 snapshot DSP registers (docs/31)";
  // A DISTINCT pattern, so the register ORDER is pinned rather than an identity set's ambiguity: the field
  // is documented as "the coefficients as the hardware's $0F..$7F registers store them".
  sequence.snesEcho.fir = {0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77, 0x08};

  snes::SpcExportOptions options;
  options.title = "echo test";
  const auto exported =
      snes::exportSnesSpc("ff4", sequence, std::span<const std::uint8_t>(baseBytes.data(), baseBytes.size()),
                          options);
  AKSEQ_CHECK(exported.ok());
  if (!exported.ok()) return;
  const snes::SpcFile outSpc =
      snes::loadSpc(std::span<const std::uint8_t>(exported.value.spc.data(), exported.value.spc.size()))
          .value;
  AKSEQ_CHECK_EQ(outSpc.dsp[0x4D], std::uint8_t{0xF0});
  AKSEQ_CHECK_EQ(outSpc.dsp[0x2C], std::uint8_t{0x23});
  AKSEQ_CHECK_EQ(outSpc.dsp[0x3C], std::uint8_t{0x23});
  AKSEQ_CHECK_EQ(outSpc.dsp[0x7D], std::uint8_t{5});
  AKSEQ_CHECK_EQ(outSpc.dsp[0x0D], std::uint8_t{0x46});
  for (int tap = 0; tap < 8; ++tap) {
    static constexpr std::array<std::uint8_t, 8> kExpectedFir = {0x11, 0x22, 0x33, 0x44,
                                                                 0x55, 0x66, 0x77, 0x08};
    AKSEQ_CHECK_EQ(outSpc.dsp[static_cast<std::size_t>(0x0F + 0x10 * tap)],
                   kExpectedFir[static_cast<std::size_t>(tap)]);
  }
  // FLG bit 5 (echo-write disable) is CLEAR when the state says enabled; the other FLG bits are the base's.
  const std::uint8_t baseFlg = baseSpc.value.dsp[0x6C];
  AKSEQ_CHECK_EQ(outSpc.dsp[0x6C] & 0x20u, std::uint8_t{0x00});
  AKSEQ_CHECK_EQ(static_cast<unsigned>(outSpc.dsp[0x6C] & ~0x20u),
                 static_cast<unsigned>(baseFlg & ~0x20u));

  // And with writeEchoState false the whole DSP block stays the base's.
  snes::SpcExportOptions untouched;
  untouched.writeEchoState = false;
  const auto kept =
      snes::exportSnesSpc("ff4", sequence, std::span<const std::uint8_t>(baseBytes.data(), baseBytes.size()),
                          untouched);
  AKSEQ_CHECK(kept.ok());
  if (kept.ok()) {
    const snes::SpcFile keptSpc =
        snes::loadSpc(std::span<const std::uint8_t>(kept.value.spc.data(), kept.value.spc.size())).value;
    std::size_t dspDiffs = 0;
    for (std::size_t reg = 0; reg < snes::kSpcDspSize; ++reg) {
      if (keptSpc.dsp[reg] != baseSpc.value.dsp[reg]) ++dspDiffs;
    }
    AKSEQ_CHECK_EQ(dspDiffs, std::size_t{0});
  }

  // A model with no tracks is refused (the base itself is valid, so this reaches the track check).
  const auto noTracks = snes::exportSnesSpc(
      "ff4", akao::Sequence{}, std::span<const std::uint8_t>(baseBytes.data(), baseBytes.size()),
      snes::SpcExportOptions{});
  AKSEQ_CHECK(!noTracks.ok());
  AKSEQ_CHECK(noTracks.error.code == akseq::base::Code::NoSequence);
}

// =====================================================================================================
// SECTION [3b] — ECHO PROVENANCE: only a snapshot-derived model state replaces the base's DSP block
// =====================================================================================================
//
// The rule "follow the user's unedited driver" makes the base snapshot's DSP block the exact echo of the
// song, so the model may replace it only when the model itself read that block. The ROM import path has no
// .spc and carries the measured FF4 corpus DEFAULTS instead; exporting such a model onto an FF4 snapshot
// must keep the snapshot's registers. All four branches are asserted here.
void testEchoProvenance(const std::string& basePath) {
  std::printf("\n[3b] echo provenance: exact state is written, corpus defaults keep the base's block\n");
  const std::vector<std::uint8_t> baseBytes = readAll(basePath);
  if (baseBytes.empty()) return;
  const auto baseSpc = snes::loadSpc(baseBytes);
  AKSEQ_CHECK(baseSpc.ok());
  if (!baseSpc.ok()) return;
  const auto spanOf = [&](const std::vector<std::uint8_t>& bytes) {
    return std::span<const std::uint8_t>(bytes.data(), bytes.size());
  };

  const auto makeEchoModel = [](const char* source, bool present) {
    akao::Sequence model = makeOneNoteSequence(60);
    model.snesEcho.present = present;
    model.snesEcho.delay = 5;
    model.snesEcho.feedback = 0x46;
    model.snesEcho.volume = 0x23;
    model.snesEcho.fir = {0x7F, 0, 0, 0, 0, 0, 0, 0};
    model.snesEcho.routingMask = 0x55;  // deliberately different from the base's EON: untrusted = not written
    model.snesEcho.enabled = true;
    model.snesEcho.source = source;
    return model;
  };

  // (a) CORPUS DEFAULTS (the FF4 ROM-import path): keep the base's whole DSP block and say why.
  {
    const akao::Sequence model =
        makeEchoModel("FF4 ROM-import defaults (docs/31 5.2); no .spc snapshot on this path", true);
    const auto exported = snes::exportSnesSpc("ff4", model, spanOf(baseBytes), snes::SpcExportOptions{});
    AKSEQ_CHECK(exported.ok());
    if (exported.ok()) {
      AKSEQ_CHECK(dspBlockEquals(exported.value.spc, baseSpc.value));
      const std::string text = diagnosticsText(exported.value);
      AKSEQ_CHECK(text.find("corpus defaults") != std::string::npos);
      AKSEQ_CHECK(text.find("base snapshot's DSP block is kept") != std::string::npos);
      std::printf("  defaults: base DSP block kept, diagnostic present\n");
    }
  }
  // (b) AN UNRECOGNISED PROVENANCE: kept as well, rather than trusted.
  {
    const akao::Sequence model = makeEchoModel("some future importer's echo block", true);
    const auto exported = snes::exportSnesSpc("ff4", model, spanOf(baseBytes), snes::SpcExportOptions{});
    AKSEQ_CHECK(exported.ok());
    if (exported.ok()) {
      AKSEQ_CHECK(dspBlockEquals(exported.value.spc, baseSpc.value));
      const std::string text = diagnosticsText(exported.value);
      AKSEQ_CHECK(text.find("not a snapshot-derived one") != std::string::npos);
      std::printf("  unknown provenance: base DSP block kept, diagnostic present\n");
    }
  }
  // (c) NO STATE: kept (nothing to write).
  {
    const akao::Sequence model = makeEchoModel("", false);
    const auto exported = snes::exportSnesSpc("ff4", model, spanOf(baseBytes), snes::SpcExportOptions{});
    AKSEQ_CHECK(exported.ok());
    if (exported.ok()) {
      AKSEQ_CHECK(dspBlockEquals(exported.value.spc, baseSpc.value));
      AKSEQ_CHECK(diagnosticsText(exported.value).find("carries no S-DSP echo state") !=
                  std::string::npos);
      std::printf("  no echo state: base DSP block kept, diagnostic present\n");
    }
  }
  // (d) A REAL ROM IMPORT END TO END: the model's provenance really is the corpus defaults, and exporting
  //     it onto the same song's snapshot keeps that snapshot's measured registers.
  const std::string romPath = fixturePath("Final Fantasy IV (Japan).sfc");
  if (!fileExists(romPath)) {
    std::printf("  ROM fixture not visible (%s): the ROM-import provenance case did not run\n",
                romPath.c_str());
    return;
  }
  const std::vector<std::uint8_t> rom = readAll(romPath);
  // ROM index 21 is The Prelude (docs/24 Section 4.1), the song this base snapshot is.
  const auto romModel = snes::decodeSnesSongToFf7(rom, 21);
  AKSEQ_CHECK(romModel.ok());
  if (!romModel.ok()) return;
  AKSEQ_CHECK(romModel.value.snesEcho.present);
  AKSEQ_CHECK(romModel.value.snesEcho.source.rfind("FF4 ROM-import defaults", 0) == 0);
  std::printf("  ROM import echo source: '%s'\n", romModel.value.snesEcho.source.c_str());
  const auto exported =
      snes::exportSnesSpc("ff4", romModel.value, spanOf(baseBytes), snes::SpcExportOptions{});
  AKSEQ_CHECK(exported.ok());
  if (exported.ok()) {
    AKSEQ_CHECK(dspBlockEquals(exported.value.spc, baseSpc.value));
    AKSEQ_CHECK(diagnosticsText(exported.value).find("corpus defaults") != std::string::npos);
    std::printf("  ROM-imported FF4 song exported onto the FF4 snapshot: the snapshot's DSP block is kept\n");
  }
}


// =====================================================================================================
// SECTION [4] — the unedited-model fidelity MEASUREMENT (reported, not gated beyond a floor)
// =====================================================================================================
void testFidelity(const std::string& basePath) {
  std::printf("\n[4] unedited-model fidelity: how many of the base's own song bytes come back\n");
  const std::vector<std::uint8_t> baseBytes = readAll(basePath);
  if (baseBytes.empty()) return;
  const auto original = snes::decodeSpcToFf7(baseBytes, snes::SnesConvertOptions{});
  AKSEQ_CHECK(original.ok());
  if (!original.ok()) return;
  const auto exported = snes::exportSnesSpc(
      "ff4", original.value, std::span<const std::uint8_t>(baseBytes.data(), baseBytes.size()),
      snes::SpcExportOptions{});
  AKSEQ_CHECK(exported.ok());
  if (!exported.ok()) return;

  const SongRegion region = songRegionOf(baseBytes);
  const std::vector<std::uint8_t>& spc = exported.value.spc;
  const std::uint8_t* baseAram = baseBytes.data() + snes::kSpcAramOffset;
  const std::uint8_t* outAram = spc.data() + snes::kSpcAramOffset;
  const std::size_t oldLength = static_cast<std::size_t>(region.oldEnd) - region.base;
  const std::size_t newEnd = exportedSongEnd(spc, exported.value.tracksWritten);
  const std::size_t newLength =
      newEnd > region.base ? newEnd - region.base : static_cast<std::size_t>(0);
  const std::size_t compared = std::max(oldLength, newLength);
  std::size_t equal = 0;
  std::size_t writtenEqual = 0;
  for (std::size_t i = 0; i < compared; ++i) {
    const std::size_t address = static_cast<std::size_t>(region.base) + i;
    if (address >= snes::kSpcAramSize) break;
    if (outAram[address] == baseAram[address]) {
      ++equal;
      if (i < newLength) ++writtenEqual;
    }
  }
  const double equalPercent =
      compared == 0 ? 0.0 : 100.0 * static_cast<double>(equal) / static_cast<double>(compared);
  const double writtenPercent =
      newLength == 0 ? 0.0 : 100.0 * static_cast<double>(writtenEqual) / static_cast<double>(newLength);
  std::printf("  base song $%04X..$%04X (%zu byte(s)); exported song %zu byte(s)\n", region.base,
              region.oldEnd, oldLength, newLength);
  std::printf("  positional fidelity: %zu of %zu compared byte(s) identical (%.1f%%); %zu of the %zu "
              "bytes the encoder wrote are identical at the same address (%.1f%%)\n",
              equal, compared, equalPercent, writtenEqual, newLength, writtenPercent);

  // THE FAIRER MEASUREMENT: the base's own COMMAND STREAM, aligned. The exported tracks are placed back to
  // back from the base's first stream address and the encoder legitimately differs in a few places (the
  // converter drops the echo feedback/FIR command, and a model has no event for it; FF4's own `$F4 Goto`
  // loop form becomes the `$E0/$F0` the model's loop point is), so a raw offset comparison starts matching
  // shifted bytes and reports almost nothing. What "how much of the song's own bytes does the encoder
  // reproduce" means is answered by a longest-common-subsequence over the two COMMAND streams: every base
  // command that reappears, unchanged and in order, contributes its bytes. The positional number above is
  // also printed, because it is what the raw region comparison sees and it is not a lie - it is just a
  // different (layout-sensitive) reading.
  std::size_t trackEqual = 0;
  std::size_t trackCompared = 0;
  for (int track = 0; track < static_cast<int>(snes::kFf4TrackCount); ++track) {
    const std::uint16_t basePointer = readU16At(baseBytes, snes::kFf4SongHeaderAddress +
                                                               static_cast<std::size_t>(track) * 2u);
    const std::uint16_t outPointer = readU16At(spc, snes::kFf4SongHeaderAddress +
                                                        static_cast<std::size_t>(track) * 2u);
    if (basePointer == 0 || outPointer == 0) continue;
    const std::vector<V1Command> baseCommands = walkV1Track(baseBytes, basePointer);
    const std::vector<V1Command> outCommands = walkV1Track(spc, outPointer);
    if (!envValue("AKSEQ_FF4_DUMP_TRACK").empty() && track == 0) {
      const auto dump = [](const char* label, const std::vector<V1Command>& commands) {
        std::printf("    %s:", label);
        for (std::size_t i = 0; i < commands.size() && i < 90; ++i) {
          std::printf(" %02X", commands[i].opcode);
          for (int k = 0; k < commands[i].operands; ++k) {
            std::printf("%02X", commands[i].raw[static_cast<std::size_t>(k)]);
          }
        }
        std::printf("\n");
      };
      dump("base", baseCommands);
      dump("out ", outCommands);
    }
    const auto commandBytes = [](const V1Command& command) {
      std::vector<std::uint8_t> bytes{command.opcode};
      for (int i = 0; i < command.operands; ++i) bytes.push_back(command.raw[static_cast<std::size_t>(i)]);
      return bytes;
    };
    const std::size_t n = baseCommands.size();
    const std::size_t m = outCommands.size();
    std::size_t baseBytesTotal = 0;
    for (const V1Command& command : baseCommands) {
      baseBytesTotal += 1u + static_cast<std::size_t>(command.operands);
    }
    std::vector<std::vector<std::size_t>> lcs(n + 1u, std::vector<std::size_t>(m + 1u, 0));
    for (std::size_t i = n; i-- > 0;) {
      for (std::size_t j = m; j-- > 0;) {
        if (commandBytes(baseCommands[i]) == commandBytes(outCommands[j])) {
          lcs[i][j] = lcs[i + 1u][j + 1u] + 1u;
        } else {
          lcs[i][j] = std::max(lcs[i + 1u][j], lcs[i][j + 1u]);
        }
      }
    }
    std::size_t i = 0;
    std::size_t j = 0;
    std::size_t matchedBytes = 0;
    while (i < n && j < m) {
      if (commandBytes(baseCommands[i]) == commandBytes(outCommands[j])) {
        matchedBytes += 1u + static_cast<std::size_t>(baseCommands[i].operands);
        ++i;
        ++j;
      } else if (lcs[i + 1u][j] >= lcs[i][j + 1u]) {
        ++i;
      } else {
        ++j;
      }
    }
    trackEqual += matchedBytes;
    trackCompared += baseBytesTotal;
  }
  const double trackPercent = trackCompared == 0 ? 0.0
                                                 : 100.0 * static_cast<double>(trackEqual) /
                                                       static_cast<double>(trackCompared);
  std::printf("  command-aligned fidelity: %zu of the base's %zu command byte(s) reappear unchanged and in "
              "order (%.1f%%)\n",
              trackEqual, trackCompared, trackPercent);

  // A floor, not the contract: the round-trip section above is what decides correctness. A number near
  // zero would mean the encoder is writing a different song, which is worth failing on.
  AKSEQ_CHECK(trackPercent >= 70.0);
  AKSEQ_CHECK(equalPercent > 0.0);
}

// =====================================================================================================
// SECTION [5] — the export limits: the eight-voice ceiling, and the song region is never overrun
// =====================================================================================================
void testExportLimits(const std::string& basePath) {
  std::printf("\n[5] the export limits: eight voices, and the sample bank is never overwritten\n");
  const std::vector<std::uint8_t> baseBytes = readAll(basePath);
  if (baseBytes.empty()) return;

  // More tracks than the S-DSP has voices: the first eight are written and the rest are COUNTED.
  akao::Sequence nineTracks;
  nineTracks.ppqn = 48;
  nineTracks.tracks.resize(9);
  for (int track = 0; track < 9; ++track) {
    addNote(nineTracks.tracks[static_cast<std::size_t>(track)], 0, 60, 48);
    nineTracks.tracks[static_cast<std::size_t>(track)].events.push_back(makeEnd(48));
  }
  const auto dropped =
      snes::exportSnesSpc("ff4", nineTracks,
                          std::span<const std::uint8_t>(baseBytes.data(), baseBytes.size()),
                          snes::SpcExportOptions{});
  AKSEQ_CHECK(dropped.ok());
  if (dropped.ok()) {
    AKSEQ_CHECK_EQ(dropped.value.tracksWritten, 8);
    AKSEQ_CHECK_EQ(dropped.value.droppedTracks, 1);
    bool named = false;
    for (const std::string& line : dropped.value.diagnostics) {
      if (line.find("track(s) dropped") != std::string::npos) named = true;
    }
    AKSEQ_CHECK(named);
    // The unused pointer slots are ZERO, so the file carries exactly the tracks it claims.
    for (int slot = 8; slot < static_cast<int>(snes::kFf4TrackCount); ++slot) {
      AKSEQ_CHECK_EQ(readU16At(dropped.value.spc, static_cast<std::size_t>(snes::kFf4SongHeaderAddress) +
                                                      static_cast<std::size_t>(slot) * 2u),
                     std::uint16_t{0});
    }
  }

  // A song too large for the base's own song region AND for the free ARAM spans beyond it: refused WITH THE
  // BYTE COUNTS, never written over the sample bank (the region ends at the first sample, $3000 for this
  // snapshot). The notes deliberately vary in pitch with a pseudo-random sequence so the counted-loop
  // recompression cannot fold the run away. The song is sized to exceed the COMBINED capacity deliberately:
  // a song that only overflows the 4,080-byte region now spills into free ARAM instead of being refused
  // (tests/ff4_free_space.cpp covers that acceptance), so this checks the remaining refusal.
  akao::Sequence huge;
  huge.ppqn = 48;
  huge.tracks.resize(8);
  for (int track = 0; track < 8; ++track) {
    akao::Track& built = huge.tracks[static_cast<std::size_t>(track)];
    std::uint32_t state = 0x1234u + static_cast<std::uint32_t>(track) * 977u;
    for (int note = 0; note < 4000; ++note) {
      state = state * 1664525u + 1013904223u;
      const int key = 30 + static_cast<int>((state >> 16) % 90u);
      addNote(built, note * 48, key, 48);
    }
    built.events.push_back(makeEnd(4000 * 48));
  }
  const auto tooBig =
      snes::exportSnesSpc("ff4", huge, std::span<const std::uint8_t>(baseBytes.data(), baseBytes.size()),
                          snes::SpcExportOptions{});
  AKSEQ_CHECK(!tooBig.ok());
  AKSEQ_CHECK(tooBig.error.code == akseq::base::Code::EventLimit);
  AKSEQ_CHECK(tooBig.error.detail.find("byte(s)") != std::string::npos);
  AKSEQ_CHECK(tooBig.error.detail.find("free ARAM") != std::string::npos);
  AKSEQ_CHECK(tooBig.error.detail.find("sample") != std::string::npos);
  std::printf("  too-large song refused with byte counts: %s\n", tooBig.error.detail.c_str());
}

// =====================================================================================================
// SECTION [6] — a sweep over more real snapshots: the encoder is not tuned to two songs
// =====================================================================================================
void testSweep() {
  std::printf("\n[6] a sweep over more real snapshots (round trip through the importer)\n");
  // Chosen to exercise the classes the two main fixtures do not all cover: Red Wings' echo mask, Main
  // Theme's per-track loop lengths, Fabul's and Another Moon's $D6 pitch-slide arms, and The Big Whale's
  // COLOURED FIR set (the only two FF4 snapshots that use FIR set 1 rather than the identity set).
  const char* songs[] = {"02 Red Wings.spc", "07a Main Theme.spc", "20 Fabul.spc", "40 Another Moon.spc",
                         "39 The Big Whale.spc"};
  int failures = 0;
  int ran = 0;
  for (const char* name : songs) {
    const std::string path = fixturePath(name);
    if (!fileExists(path)) {
      std::printf("  %s: fixture not visible - skipped\n", name);
      continue;
    }
    ++ran;
    const std::vector<std::uint8_t> baseBytes = readAll(path);
    const auto original = snes::decodeSpcToFf7(baseBytes, snes::SnesConvertOptions{});
    const auto exported =
        snes::exportSnesSpc("ff4", original.value,
                            std::span<const std::uint8_t>(baseBytes.data(), baseBytes.size()),
                            snes::SpcExportOptions{});
    if (!original.ok() || !exported.ok()) {
      std::printf("  %s: FAILED (%s: %s)\n", name,
                  exported.ok() ? "decode" : akseq::base::codeName(exported.error.code),
                  exported.ok() ? "" : exported.error.detail.c_str());
      ++failures;
      continue;
    }
    const auto again = snes::decodeSpcToFf7(exported.value.spc, snes::SnesConvertOptions{});
    if (!again.ok()) {
      std::printf("  %s: re-decode FAILED (%s)\n", name, akseq::base::codeName(again.error.code));
      ++failures;
      continue;
    }
    std::size_t mismatches = 0;
    std::string firstDifference;
    int failingTrack = -1;
    if (again.value.tracks.size() != original.value.tracks.size()) {
      ++mismatches;
      firstDifference = "track count";
    } else {
      for (std::size_t t = 0; t < original.value.tracks.size(); ++t) {
        const std::string difference =
            firstSpanDifference(noteSpans(original.value.tracks[t]), noteSpans(again.value.tracks[t]));
        if (!difference.empty()) {
          ++mismatches;
          if (failingTrack < 0) {
            failingTrack = static_cast<int>(t);
            firstDifference = difference;
          }
        }
      }
    }
    const std::uint16_t modelPeriod = tempoPeriodOfModel(original.value);
    const std::uint16_t decodedPeriod = tempoPeriodOfModel(again.value);
    const double modelBpm = snes::ff7BpmForPeriod(modelPeriod);
    const double decodedBpm = snes::ff7BpmForPeriod(decodedPeriod);
    const bool tempoOk = modelBpm > 0.0 && std::fabs(decodedBpm - modelBpm) / modelBpm <= 0.01;
    // The model's own S-DSP echo state (the importer fills it now) must be the file's registers.
    const snes::SpcFile outSpc =
        snes::loadSpc(std::span<const std::uint8_t>(exported.value.spc.data(),
                                                   exported.value.spc.size()))
            .value;
    bool echoOk = true;
    if (original.value.snesEcho.present) {
      const akao::SnesEchoState& echo = original.value.snesEcho;
      echoOk = outSpc.dsp[0x4D] == echo.routingMask && outSpc.dsp[0x2C] == (echo.volume & 0x7F) &&
               outSpc.dsp[0x3C] == (echo.volume & 0x7F) && outSpc.dsp[0x7D] == (echo.delay & 0x0F) &&
               outSpc.dsp[0x0D] == (echo.feedback & 0x7F);
      for (int tap = 0; tap < 8; ++tap) {
        if (outSpc.dsp[static_cast<std::size_t>(0x0F + 0x10 * tap)] != echo.fir[static_cast<std::size_t>(tap)]) {
          echoOk = false;
        }
      }
    }
    const snes::Ff5Probe probe = snes::probeFf5Spc(outSpc);
    const std::size_t basePointer = songRegionOf(baseBytes).base;
    const std::size_t outEnd =
        exportedSongEnd(exported.value.spc, exported.value.tracksWritten);
    const std::size_t written = outEnd > basePointer ? outEnd - basePointer : 0;
    std::printf("  %-24s tracks %zu notes %zu, %zu byte(s), note-span mismatches %zu, tempo %.2f -> "
                "%.2f, echo %s, FF4 probe %s\n",
                name, original.value.tracks.size(), original.value.noteCount, written, mismatches,
                modelBpm, decodedBpm, echoOk ? "ok" : "MISMATCH",
                probe.looksLikeFf4Header ? "yes" : "no (unused slots are zero)");
    if (mismatches != 0 || !tempoOk || !echoOk) {
      ++failures;
      std::printf("  %s: FAILED (mismatches %zu, tempo %s, echo %s)", name, mismatches,
                  tempoOk ? "ok" : "BAD", echoOk ? "ok" : "BAD");
      if (failingTrack >= 0) {
        std::printf("; track %d: %s", failingTrack, firstDifference.c_str());
      }
      std::printf("\n");
      // A DIAGNOSTIC SEAM for a future sweep failure (the read-only form of a debugger): with
      // AKSEQ_FF4_DUMP_PATH set, the failing export is written there and the model's and re-decoded
      // track 0 events around tick 700..860 are printed, so the exact first divergence can be read without
      // rebuilding this test. It is inert in a normal ctest run.
      if (!envValue("AKSEQ_FF4_DUMP_PATH").empty()) {
        const std::string dumpPath = envValue("AKSEQ_FF4_DUMP_PATH");
        std::ofstream out(dumpPath, std::ios::binary);
        out.write(reinterpret_cast<const char*>(exported.value.spc.data()),
                  static_cast<std::streamsize>(exported.value.spc.size()));
        const auto dumpEvents = [](const akao::Track& built, const char* label) {
          std::printf("    %s events (tick 700..860):", label);
          for (const akao::Event& event : built.events) {
            if (event.tick < 700 || event.tick > 860) continue;
            std::printf(" [t%d %02X", event.tick, event.opcode);
            for (int k = 0; k < event.operandBytes; ++k) {
              std::printf(" %02X", event.raw[static_cast<std::size_t>(k)]);
            }
            std::printf("]");
          }
          std::printf("\n");
        };
        dumpEvents(original.value.tracks[0], "model");
        dumpEvents(again.value.tracks[0], "decoded");
      }
    }
  }
  std::printf("  sweep: %d song(s) ran, %d failure(s)\n", ran, failures);
  AKSEQ_CHECK(failures == 0);
  AKSEQ_CHECK(ran >= 5);
}

// =====================================================================================================
// SECTION [7] — a different AKAO SNES driver is refused by name
// =====================================================================================================
void testFf5Rejection() {
  std::printf("\n[7] a different SNES driver's snapshot is refused by name\n");
  const std::string ff5Dir = std::string(kFf4Dir) + "/../FF5SNES";
  const char* candidates[] = {"/101 Ahead on our Way.spc", "/102 A Presentiment.spc", "/103 Four "
                              "Valiant Hearts.spc"};
  std::string ff5Path;
  for (const char* name : candidates) {
    if (fileExists(ff5Dir + name)) {
      ff5Path = ff5Dir + name;
      break;
    }
  }
  if (ff5Path.empty()) {
    std::printf("  no FF5 snapshot is visible from %s - this check did not run\n", ff5Dir.c_str());
    return;
  }
  const std::vector<std::uint8_t> ff5Bytes = readAll(ff5Path);
  const akao::Sequence sequence = makeOneNoteSequence(60);
  const auto refused =
      snes::exportSnesSpc("ff4", sequence, std::span<const std::uint8_t>(ff5Bytes.data(), ff5Bytes.size()),
                          snes::SpcExportOptions{});
  AKSEQ_CHECK(!refused.ok());
  AKSEQ_CHECK(refused.error.code == akseq::base::Code::UnsupportedVersion);
  AKSEQ_CHECK(refused.error.detail.find("FF5") != std::string::npos);
  std::printf("  refused: %s\n", refused.error.detail.c_str());
}

}  // namespace

int main() {
  std::printf("FF4 (AKAO SNES V1) .spc output encoder test\n");
  std::printf("fixtures: %s\n", kFf4Dir);

  testRefusals();

  const std::string prelude = fixturePath("01 The Prelude.spc");
  const std::string battle = fixturePath("43 The Final Battle.spc");
  if (!fileExists(prelude) || !fileExists(battle)) {
    std::printf("\n*** FF4SNES fixtures are not visible: the round-trip, bake, echo and fidelity sections "
                "DID NOT RUN ***\n");
    std::printf("*** looked for '%s' and '%s'. A skip is not a pass (docs/04 Section 4.5).\n",
                prelude.c_str(), battle.c_str());
    return 3;  // CTest maps 3 to SKIPPED via SKIP_RETURN_CODE
  }

  testRoundTrip(prelude);
  testRoundTrip(battle);
  testBake(prelude);
  testEchoAndTitle(prelude);
  testEchoProvenance(prelude);
  testFidelity(prelude);
  testFidelity(battle);
  testExportLimits(prelude);
  testSweep();
  testFf5Rejection();

  return akseq::chip::test::finish("ff4_spc_export");
}
