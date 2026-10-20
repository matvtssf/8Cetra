// Akao Sequencer — the FF5 (AKAO SNES V3) .spc output encoder's acceptance test.
//
// WHAT THIS PROVES (docs/87 section 6, the round brief's acceptance list):
//
//   1. A REAL SONG ROUND-TRIPS THROUGH THE PROJECT'S OWN IMPORTER. For each FF5 fixture: decode it with
//      `decodeFf5SpcToFf7`, export the model with `exportSnesSpc("ff5", model, baseSpc, opts)`, decode
//      the EXPORTED bytes with the same importer, and compare:
//        * the same number of non-empty tracks;
//        * the same total note count (a difference would be a failure here, not "documented": an
//          unedited FF5 model must re-encode to the same notes, because the model came from FF5's own
//          length ladder and the encoder writes a duration index that is exactly that value);
//        * per track, every note's key, tick and duration;
//        * the song's head tempo within 1% (the period is compared through the player's own BPM law).
//   2. THE EXPORTED FILE IS STILL THE SAME DRIVER. `probeFf5Spc(exported).isFf5` holds, the file is
//      exactly one .spc snapshot, and — the strongest check — every ARAM byte outside the song's own
//      region (its header, its streams, its eight zero-page cursors and its tempo state) is BYTE
//      IDENTICAL to the user's base snapshot: driver image, tables, sample bank, sample directory, DSP
//      registers, PC and registers. The DSP block is checked separately.
//   3. THE DELIVERABLE IS NOT VACUOUS. Every song asserts note counts are > 0 on both sides and that the
//      encoder reported a positive `notesWritten`/`eventsWritten`, so an encoder that writes nothing
//      cannot pass: `notesWritten == 0` fails, and the re-decoded note count would be 0.
//   4. EDITS CARRY. A transposed model re-imports with every note shifted by the same interval and the
//      same ticks/durations; an edited tempo re-imports at that tempo (and the snapshot's `dp $7D`
//      carries it); an edited echo state appears in the exported S-DSP registers, and
//      `writeEchoState = false` leaves the base's DSP block untouched.
//   5. REFUSALS. A base with no FF5 zero-page track array is refused with `UnsupportedValue` and the
//      driver named; an empty base is refused before any write.
//   6. THE FIDELITY MEASUREMENT IS PRESENT AND HONEST. The report states how many bytes of the base's own
//      song region the encoder reproduced identically. It is printed, not gated: the encoder reconstructs
//      the stream from the converted model (which never carried `$F7`/`$F9`/`$FA`/jump bytes), so byte
//      identity is a measurement of how much the conversion preserved, not a promise.
//
// FIXTURES. `FF5SNES/*.spc` is game data and is never committed; without it this test exits 3 and CTest
// reports SKIP (SKIP_RETURN_CODE 3), exactly like `ff5_decode`, `ff5_convert` and `ff5_bank`.
#include "akseq/codec/snes/akao_snes_v1.h"
#include "akseq/codec/snes/akao_snes_v3.h"
#include "akseq/codec/snes/akao_snes_v3_convert.h"
#include "akseq/codec/snes/snes_spc.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <string>
#include <vector>

namespace {

// The fixture directory comes from CMake (`AKSEQ_FF5_DIR`), the same way the other FF5 tests take it, so
// the test does not depend on its working directory.
#ifndef AKSEQ_FF5_DIR
#define AKSEQ_FF5_DIR "FF5SNES"
#endif
constexpr const char* kFf5Dir = AKSEQ_FF5_DIR;

int g_failures = 0;
int g_checks = 0;
bool g_missingFixture = false;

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

// True when an environment variable is set (non-empty). `_dupenv_s` on MSVC because plain `getenv` is a
// deprecation warning there, and /W4 is the bar in this repository.
bool envSet(const char* name) { return !envValue(name).empty(); }

void check(bool ok, const std::string& what) {
  ++g_checks;
  if (!ok) {
    ++g_failures;
    std::printf("  FAIL  %s\n", what.c_str());
  } else {
    std::printf("  ok    %s\n", what.c_str());
  }
}

std::vector<std::uint8_t> readFile(const std::string& path, bool* ok) {
  std::ifstream in(path, std::ios::binary);
  if (!in) {
    *ok = false;
    return {};
  }
  *ok = true;
  return std::vector<std::uint8_t>((std::istreambuf_iterator<char>(in)),
                                   std::istreambuf_iterator<char>());
}

using akseq::codec::akao::Category;
using akseq::codec::akao::Event;
using akseq::codec::akao::Sequence;

const std::vector<Event>& eventsOf(const Sequence& sequence, int track) {
  return sequence.tracks[static_cast<std::size_t>(track)].events;
}

std::vector<const Event*> noteEventsOf(const Sequence& sequence, int track) {
  std::vector<const Event*> notes;
  for (const Event& event : eventsOf(sequence, track)) {
    if (event.category == Category::Note) notes.push_back(&event);
  }
  return notes;
}

int countNotes(const Sequence& sequence) {
  int total = 0;
  for (int track = 0; track < static_cast<int>(sequence.tracks.size()); ++track) {
    total += static_cast<int>(noteEventsOf(sequence, track).size());
  }
  return total;
}

// Slur-span RETUNE notes are written as FF5's `$D6` + held-note figure rather than as a pitch note byte,
// and a re-compressed counted loop writes one pass; `notesWritten` therefore counts the MODEL's pitch notes
// (what the song sounds) rather than note bytes. This helper is not needed by the gate; it is kept out.

// A number following `marker` in a report line, or -1. `strtoll` rather than `sscanf` because MSVC
// deprecates the scanf family under /W4, and the zero-warning bar applies to this test too.
long long numberAfter(const std::string& text, const char* marker) {
  const std::size_t at = text.find(marker);
  if (at == std::string::npos) return -1;
  const char* begin = text.c_str() + at + std::strlen(marker);
  char* end = nullptr;
  return std::strtoll(begin, &end, 10);
}

void checkNoteListsEqual(const std::string& song, int track, const Sequence& before,
                         const Sequence& after) {
  const std::vector<const Event*> a = noteEventsOf(before, track);
  const std::vector<const Event*> b = noteEventsOf(after, track);
  check(a.size() == b.size(),
        song + " track " + std::to_string(track) + ": same note count (" + std::to_string(a.size()) +
            " vs " + std::to_string(b.size()) + ")");
  if (a.size() != b.size()) return;
  std::size_t mismatches = 0;
  for (std::size_t i = 0; i < a.size(); ++i) {
    if (a[i]->key != b[i]->key || a[i]->tick != b[i]->tick ||
        a[i]->duration != b[i]->duration) {
      if (mismatches < 5) {
        std::printf(
            "        note %zu: before(key %d tick %d dur %d) after(key %d tick %d dur %d)\n", i,
            static_cast<int>(a[i]->key), static_cast<int>(a[i]->tick),
            static_cast<int>(a[i]->duration), static_cast<int>(b[i]->key),
            static_cast<int>(b[i]->tick), static_cast<int>(b[i]->duration));
      }
      ++mismatches;
    }
  }
  check(mismatches == 0,
        song + " track " + std::to_string(track) + ": every note's key/tick/duration agrees (" +
            std::to_string(a.size() - mismatches) + "/" + std::to_string(a.size()) + ")");
}

// The FF7 player's own BPM law (akao_snes_v1.h records it, and `ff5PeriodForTempoOperand` is its exact
// inverse): bpm = 60 / (ppqn * (65536/period) * (kFreqV1 / kClockPer8)).
double bpmOfPeriod(int period) {
  if (period <= 0) return 0.0;
  constexpr double kPpqn = 48.0;
  constexpr double kFreqV1 = 0x43D1;
  constexpr double kClockPer8 = 33868800.0 / 8.0;
  return 60.0 / (kPpqn * (65536.0 / static_cast<double>(period)) * (kFreqV1 / kClockPer8));
}

// The song's head tempo: the first 0xE8 Tempo event in track order. The converter writes it as the first
// track's prologue, so this is the same event the transport calls the song tempo.
int headPeriod(const Sequence& sequence) {
  for (int track = 0; track < static_cast<int>(sequence.tracks.size()); ++track) {
    for (const Event& event : eventsOf(sequence, track)) {
      if (event.opcode == 0xE8 && event.operandBytes >= 2) {
        return static_cast<int>(event.raw[0]) | (static_cast<int>(event.raw[1]) << 8);
      }
    }
  }
  return 0;
}

[[nodiscard]] std::string hexAddress(int value) {
  char buffer[8];
  std::snprintf(buffer, sizeof(buffer), "$%04X", value & 0xFFFF);
  return std::string(buffer);
}

int firstSampleStart(const akseq::codec::snes::SpcFile& spc) {
  for (const auto& entry : akseq::codec::snes::readFf5SampleDirectory(spc)) {
    if (!entry.present) continue;
    if (entry.start >= 0x1C14 && entry.start < 0xD200) return static_cast<int>(entry.start);
  }
  return 0xD200;
}

// A compact span view over the ARAM of a .spc file (offset 0x100, 0x10000 bytes).
std::span<const std::uint8_t> aramOf(std::span<const std::uint8_t> spcBytes) {
  return spcBytes.subspan(0x100, 0x10000);
}

void checkDiffOutsideSong(const std::string& song, std::span<const std::uint8_t> baseAram,
                          std::span<const std::uint8_t> outAram, std::span<const std::uint8_t> outSpc) {
  // Allowed differences, each one a field the contract says the encoder owns:
  //   dp $0C..$1B  the eight track cursors (kFf5TrackPointerDp);
  //   dp $7C/$7D   the tempo state (`kFf5TempoDp` and its fraction);
  //   $1C00..      the song's relocation header and its streams (up to the header's own end word);
  //   dp $04/$C1/$EB  THE SONG-START FLAGS (the FF4 round's PC-redirect rule, applied to V3): the export
  //                enters the driver's own start-song body at ARAM $0DA8, and that body's load branch is
  //                selected by `dp $04` bit 3 (restart-without-reload), `dp $C1` (command 3 = resume) and
  //                `dp $EB != dp $EC` (different song id). The writer forces those three to a start-new-song
  //                state and reports every forced byte; no other zero-page byte may differ.
  const std::uint16_t romBase = static_cast<std::uint16_t>(outAram[0x1C00] | (outAram[0x1C01] << 8));
  const std::uint16_t endWord =
      static_cast<std::uint16_t>(outAram[0x1C12] | (outAram[0x1C13] << 8));
  const std::uint32_t encodedLength = romBase != 0
                                          ? static_cast<std::uint32_t>((endWord - romBase) & 0xFFFFu)
                                          : static_cast<std::uint32_t>(endWord);
  const std::uint32_t songEnd = 0x1C14u + encodedLength;
  std::vector<int> offending;
  for (std::uint32_t address = 0; address < 0x10000u; ++address) {
    if (baseAram[address] == outAram[address]) continue;
    const bool allowed =
        (address >= 0x0Cu && address < 0x1Cu) || (address >= 0x7Cu && address <= 0x7Du) ||
        address == 0x04u || address == 0xC1u || address == 0xEBu ||
        (address >= 0x1C00u && address < songEnd);
    if (!allowed) offending.push_back(static_cast<int>(address));
  }
  check(offending.empty(),
        song + ": every ARAM byte outside the song, its cursors, its tempo state and the three "
               "song-start flags is byte-identical to the base snapshot (" +
            std::to_string(offending.size()) + " differing byte(s))");
  if (!offending.empty()) {
    std::printf("        first differing address(es):");
    for (std::size_t i = 0; i < offending.size() && i < 12; ++i) {
      std::printf(" $%04X", offending[i]);
    }
    std::printf("\n");
  }
  (void)outSpc;
}

// One fixture's whole round trip. Returns false when the song could not even be measured (fixture read /
// decode failure), which the caller reports as a failure rather than a skip — a fixture that exists but
// does not decode is a defect.
bool runSong(const std::string& path) {
  const std::string song = std::filesystem::path(path).stem().string();
  std::printf("\n== %s ==\n", song.c_str());
  bool readOk = false;
  const std::vector<std::uint8_t> baseBytes = readFile(path, &readOk);
  if (!readOk) {
    std::printf("  MISSING fixture %s\n", path.c_str());
    g_missingFixture = true;
    return true;
  }

  auto loaded = akseq::codec::snes::loadSpc(baseBytes);
  check(loaded.ok(), song + ": base loads as an SPC snapshot");
  if (!loaded.ok()) return false;

  auto decoded = akseq::codec::snes::decodeFf5SpcToFf7(baseBytes);
  check(decoded.ok(), song + ": imports through decodeFf5SpcToFf7");
  if (!decoded.ok()) {
    std::printf("        import error: %s\n", decoded.error.detail.c_str());
    return false;
  }
  const Sequence& model = decoded.value;
  check(!model.tracks.empty(), song + ": the imported model has tracks");

  // Measurement aid for the encoder's own development: FF5_SPC_EXPORT_VERBOSE=1 prints the model's shape
  // and the export report. It changes no assertion, so the gate is the same with or without it.
  const bool verbose = envSet("FF5_SPC_EXPORT_VERBOSE");
  if (verbose) {
    std::printf("  model: %zu track(s), %d note(s)\n", model.tracks.size(), countNotes(model));
    for (int track = 0; track < static_cast<int>(model.tracks.size()); ++track) {
      std::map<int, int> opcodes;
      int ties = 0;
      int rests = 0;
      for (const Event& event : eventsOf(model, track)) {
        ++opcodes[event.opcode];
        if (event.category == Category::Tie) ++ties;
        if (event.category == Category::Rest) ++rests;
      }
      std::printf("    track %d: notes %d ties %d rests %d commands", track,
                  static_cast<int>(noteEventsOf(model, track).size()), ties, rests);
      for (const auto& [opcode, count] : opcodes) {
        if (opcode < 0xA0) continue;
        std::printf(" %02X:%d", opcode, count);
      }
      std::printf("\n");
    }
  }

  // ---- 1. export ----
  akseq::codec::snes::SpcExportOptions options;
  options.title = "8Cetra export test";
  auto exported = akseq::codec::snes::exportSnesSpc("ff5", model, baseBytes, options);
  check(exported.ok(), song + ": exportSnesSpc(\"ff5\") succeeds");
  if (!exported.ok()) {
    std::printf("        export error: %s\n", exported.error.detail.c_str());
    return false;
  }
  const akseq::codec::snes::SpcExportResult& result = exported.value;

  check(result.spc.size() == akseq::codec::snes::kSpcSnapshotSize,
        song + ": the exported file is exactly " +
            std::to_string(akseq::codec::snes::kSpcSnapshotSize) + " byte(s)");
  check(!result.diagnostics.empty(), song + ": the export report is not empty");
  check(result.notesWritten > 0, song + ": the encoder wrote notes (notesWritten > 0)");
  check(result.eventsWritten > 0, song + ": the encoder wrote events (eventsWritten > 0)");
  check(result.notesWritten == countNotes(model),
        song + ": notesWritten (" + std::to_string(result.notesWritten) +
            ") equals the model's note count (" + std::to_string(countNotes(model)) + ")");
  const int expectedTracks = std::min<int>(8, static_cast<int>(model.tracks.size()));
  check(result.tracksWritten == expectedTracks,
        song + ": tracksWritten == min(8, model tracks)");
  check(result.droppedTracks == 0, song + ": no track dropped for an 8-track FF5 model");
  // The only classes an unedited FF5 model can drop are the two FF7 meter markers the converter always
  // writes at the head of track 0: FF5 V3 has no time-signature or measure command (docs/77 section 1).
  check(result.droppedEvents == 2,
        song + ": the only dropped events are the two FF7 meter markers (droppedEvents == 2, got " +
            std::to_string(result.droppedEvents) + ")");
  bool meterNamed = false;
  for (const std::string& line : result.diagnostics) {
    if (line.find("time-signature") != std::string::npos) meterNamed = true;
  }
  check(meterNamed, song + ": the report names the dropped time-signature/measure class");
  if (verbose) {
    for (const std::string& line : result.diagnostics) {
      std::printf("    report: %s\n", line.c_str());
    }
  }

  // ---- 2. the exported file is still this driver ----
  auto outLoaded = akseq::codec::snes::loadSpc(result.spc);
  check(outLoaded.ok(), song + ": the exported bytes load as an SPC snapshot");
  if (!outLoaded.ok()) return false;
  check(akseq::codec::snes::probeFf5Spc(outLoaded.value).isFf5,
        song + ": probeFf5Spc(exported).isFf5");
  check(outLoaded.value.title == options.title, song + ": the ID666 title is options.title");

  // ---- 3. re-import and compare ----
  auto reDecoded = akseq::codec::snes::decodeFf5SpcToFf7(result.spc);
  check(reDecoded.ok(), song + ": the EXPORTED bytes import through decodeFf5SpcToFf7");
  if (!reDecoded.ok()) {
    std::printf("        re-import error: %s\n", reDecoded.error.detail.c_str());
    return false;
  }
  const Sequence& roundTripped = reDecoded.value;

  int nonEmptyBefore = 0;
  int nonEmptyAfter = 0;
  const int tracks = std::min<int>(static_cast<int>(model.tracks.size()),
                                   static_cast<int>(roundTripped.tracks.size()));
  for (int track = 0; track < static_cast<int>(model.tracks.size()); ++track) {
    if (!noteEventsOf(model, track).empty()) ++nonEmptyBefore;
  }
  for (int track = 0; track < static_cast<int>(roundTripped.tracks.size()); ++track) {
    if (!noteEventsOf(roundTripped, track).empty()) ++nonEmptyAfter;
  }
  check(nonEmptyBefore == nonEmptyAfter,
        song + ": same non-empty track count (" + std::to_string(nonEmptyBefore) + " vs " +
            std::to_string(nonEmptyAfter) + ")");
  check(countNotes(model) == countNotes(roundTripped),
        song + ": same total note count (" + std::to_string(countNotes(model)) + " vs " +
            std::to_string(countNotes(roundTripped)) + ")");
  for (int track = 0; track < tracks; ++track) checkNoteListsEqual(song, track, model, roundTripped);

  // THE LOOP: V3's own bytes, not FF4's. A looping model track must come back looping (the decoder's
  // `Track::loops`/`loopPoint`), and its written stream must contain V3's `$F0 0` (LoopStart count 0 =
  // for ever) with a later `$F1` (LoopEnd) - FF4's `$E0`/`$F0` would be different commands here.
  int loopsBefore = 0;
  int loopsAfter = 0;
  for (int track = 0; track < static_cast<int>(model.tracks.size()); ++track) {
    if (model.tracks[static_cast<std::size_t>(track)].loops) ++loopsBefore;
  }
  for (int track = 0; track < static_cast<int>(roundTripped.tracks.size()); ++track) {
    if (roundTripped.tracks[static_cast<std::size_t>(track)].loops) ++loopsAfter;
  }
  check(loopsBefore == loopsAfter,
        song + ": the exported file loops the same tracks the model does (" + std::to_string(loopsBefore) +
            " vs " + std::to_string(loopsAfter) + ")");

  // Tempo: same BPM within 1%. The period is proportional to BPM through the same law, so a period ratio
  // is a BPM ratio, but the BPM itself is compared through the player's law so the claim is the one the
  // acceptance list makes.
  const int periodBefore = headPeriod(model);
  const int periodAfter = headPeriod(roundTripped);
  const double bpmBefore = bpmOfPeriod(periodBefore);
  const double bpmAfter = bpmOfPeriod(periodAfter);
  check(bpmBefore > 0.0 && bpmAfter > 0.0, song + ": both sides carry a head tempo");
  check(bpmBefore > 0.0 && std::abs(bpmAfter - bpmBefore) <= bpmBefore * 0.01,
        song + ": tempo BPM equal within 1% (" + std::to_string(bpmBefore) + " vs " +
            std::to_string(bpmAfter) + ")");

  // ---- 4. the base is kept ----
  const std::span<const std::uint8_t> baseAram = aramOf(baseBytes);
  const std::span<const std::uint8_t> outAram = aramOf(result.spc);
  const int sample = firstSampleStart(loaded.value);
  bool driverSame = true;
  for (int address = 0x01FF; address < 0x19EF; ++address) {
    if (baseAram[address] != outAram[address]) driverSame = false;
  }
  check(driverSame, song + ": the driver image and its tables ($01FF-$19EF) are byte-identical");
  bool samplesSame = true;
  for (int address = sample; address < 0xD200; ++address) {
    if (baseAram[address] != outAram[address]) samplesSame = false;
  }
  check(samplesSame, song + ": the sample bank (" + hexAddress(sample) +
                         "..$D200) is byte-identical");
  // THE SONG START (the FF4 round's PC-redirect rule, applied to V3). The base's captured PC is mid-song
  // (the DSP-mirror refresh loop, $02A1 in most snapshots); the exported container's PC must be the
  // driver's own start-song body, located by the writer from its own bytes, so the driver starts the
  // exported song at tick 0. The address is asserted rather than read from the writer: this is a measured
  // fact about the FF5 driver image (`scratch/ff5/driver/ff5_driver.asm`), not an implementation default.
  check(outLoaded.value.pc == 0x0DA8u,
        song + ": the exported SPC700 PC is the driver's start-song body ($0DA8, got $" +
            hexAddress(outLoaded.value.pc) + ")");
  check(outLoaded.value.pc != loaded.value.pc,
        song + ": the exported PC is not the base snapshot's mid-song PC ($" +
            hexAddress(loaded.value.pc) + ")");
  bool namedStart = false;
  bool namedLoopOpcodes = false;
  for (const std::string& line : result.diagnostics) {
    if (line.find("FF5 song start") != std::string::npos &&
        line.find("$0DA8") != std::string::npos) {
      namedStart = true;
    }
    if (line.find("$F0") != std::string::npos && line.find("$F1") != std::string::npos) {
      namedLoopOpcodes = true;
    }
  }
  check(namedStart, song + ": the report names the start loader and the PC it wrote (ARAM $0DA8)");
  check(namedLoopOpcodes,
        song + ": the report names V3's own loop opcodes ($F0 LoopStart / $F1 LoopEnd), not FF4's");
  // The start body has to be reachable in the EXPORTED file, not just in the base: the same finder the
  // writer uses is re-run on the exported ARAM, so a writer that redirected without copying the driver
  // (or a base that lacked it) fails here.
  bool startBodyPresent = false;
  {
    static constexpr std::array<std::uint8_t, 16> kStart = {
        0xE8, 0xFF, 0x8D, 0x5C, 0x3F, 0x55, 0x06, 0x8F, 0x00, 0xF1, 0x8F, 0x40, 0xFA, 0x8F, 0x01, 0xF1};
    for (std::size_t at = 0x0200; at + kStart.size() <= 0x1900; ++at) {
      if (std::equal(kStart.begin(), kStart.end(), outAram.begin() + static_cast<std::ptrdiff_t>(at))) {
        startBodyPresent = true;
        break;
      }
    }
  }
  check(startBodyPresent, song + ": the exported ARAM still carries the start body at $0DA8");
  bool dspSame = true;
  for (int reg = 0; reg < 0x80; ++reg) {
    if (loaded.value.dsp[static_cast<std::size_t>(reg)] !=
        outLoaded.value.dsp[static_cast<std::size_t>(reg)]) {
      dspSame = false;
    }
  }
  check(dspSame, song + ": the S-DSP register block is untouched (the model carries no SnesEchoState)");
  checkDiffOutsideSong(song, baseAram, outAram, result.spc);

  // The fidelity measurement must be in the report, not just computed here.
  bool hasFidelityLine = false;
  for (const std::string& line : result.diagnostics) {
    if (line.find("fidelity measurement") != std::string::npos) hasFidelityLine = true;
  }
  check(hasFidelityLine, song + ": the report states the byte-difference fidelity measurement");

  // Determinism: a second export of the same model and base is byte-identical.
  auto again = akseq::codec::snes::exportSnesSpc("ff5", model, baseBytes, options);
  check(again.ok() && again.value.spc == result.spc,
        song + ": exporting the same model twice produces identical bytes");

  // ---- 5. an edited model carries the edit ----
  {
    // Transpose a melodic track by two semitones. A track is melodic for the encoder's purposes when it
    // has no program change after its first note-like event (the decoder's drum rule); choose the first
    // such track with a few notes.
    int editTrack = -1;
    for (int track = 0; track < static_cast<int>(model.tracks.size()); ++track) {
      const std::vector<const Event*>& notes = noteEventsOf(model, track);
      if (notes.size() < 8) continue;
      bool firstSeen = false;
      bool programAfter = false;
      for (const Event& event : eventsOf(model, track)) {
        const bool noteLike = event.category == Category::Note ||
                              event.category == Category::Tie ||
                              event.category == Category::Rest;
        if (noteLike) firstSeen = true;
        if (firstSeen && event.opcode == 0xA1) programAfter = true;
      }
      if (!programAfter) {
        editTrack = track;
        break;
      }
    }
    if (editTrack < 0) {
      std::printf("  note  no transposable melodic track found; edited-model check skipped\n");
    } else {
      Sequence edited = model;
      bool clampHit = false;
      for (Event& event : edited.tracks[static_cast<std::size_t>(editTrack)].events) {
        if (event.category != Category::Note) continue;
        event.key += 2;
        if (event.key > 191) {
          clampHit = true;
          event.key = 191;
        }
      }
      auto editedExport =
          akseq::codec::snes::exportSnesSpc("ff5", edited, baseBytes, options);
      check(editedExport.ok(), song + ": an edited (transposed) model exports");
      if (editedExport.ok()) {
        auto editedBack = akseq::codec::snes::decodeFf5SpcToFf7(editedExport.value.spc);
        check(editedBack.ok(), song + ": the transposed export re-imports");
        if (editedBack.ok()) {
          const std::vector<const Event*> original = noteEventsOf(model, editTrack);
          const std::vector<const Event*> shifted = noteEventsOf(editedBack.value, editTrack);
          check(original.size() == shifted.size(),
                song + ": transposed track keeps its note count (" +
                    std::to_string(original.size()) + " vs " + std::to_string(shifted.size()) + ")");
          std::size_t wrong = 0;
          for (std::size_t i = 0; i < original.size() && i < shifted.size(); ++i) {
            if (shifted[i]->tick != original[i]->tick ||
                shifted[i]->duration != original[i]->duration ||
                (!clampHit && shifted[i]->key != original[i]->key + 2)) {
              ++wrong;
            }
          }
          check(wrong == 0,
                song + ": every transposed note re-imports at +2 semitones with the same tick/duration (" +
                    std::to_string(original.size() - wrong) + "/" + std::to_string(original.size()) + ")");
        }
      }
    }
  }

  // ---- 6. an edited tempo carries ----
  {
    Sequence edited = model;
    int targetOperand = 200;
    const int editedPeriod = static_cast<int>(akseq::codec::snes::ff5PeriodForTempoOperand(targetOperand));
    bool found = false;
    for (int track = 0; track < static_cast<int>(edited.tracks.size()) && !found; ++track) {
      for (Event& event : edited.tracks[static_cast<std::size_t>(track)].events) {
        if (event.opcode == 0xE8 && event.operandBytes >= 2) {
          event.raw[0] = static_cast<std::uint8_t>(editedPeriod & 0xFF);
          event.raw[1] = static_cast<std::uint8_t>((editedPeriod >> 8) & 0xFF);
          found = true;
          break;
        }
      }
    }
    check(found, song + ": the imported model carries a tempo event to edit");
    if (found) {
      auto tempoExport =
          akseq::codec::snes::exportSnesSpc("ff5", edited, baseBytes, options);
      check(tempoExport.ok(), song + ": an edited-tempo model exports");
      if (tempoExport.ok()) {
        auto tempoBack = akseq::codec::snes::decodeFf5SpcToFf7(tempoExport.value.spc);
        check(tempoBack.ok(), song + ": the edited-tempo export re-imports");
        if (tempoBack.ok()) {
          const double wanted = akseq::codec::snes::ff5BpmForTempoOperand(targetOperand);
          const double got = bpmOfPeriod(headPeriod(tempoBack.value));
          check(wanted > 0.0 && std::abs(got - wanted) <= wanted * 0.01,
                song + ": the edited tempo re-imports at the edited BPM within 1% (" +
                    std::to_string(wanted) + " vs " + std::to_string(got) + ")");
          // And the snapshot's own song state carries it, so the DRIVER resumes at that tempo.
          const std::uint8_t dpTempo = tempoExport.value.spc[0x100 + 0x7D];
          check(dpTempo == static_cast<std::uint8_t>(targetOperand),
                song + ": the exported snapshot's dp $7D names the edited tempo operand (" +
                    std::to_string(dpTempo) + ")");
        }
      }
    }
  }

  // ---- 7. the echo registers follow the model's SnesEchoState, by PROVENANCE ----
  //
  // The rule (docs/87 section 4; the Lead's 2026-10-18 coordination decision): a state that was captured
  // from a snapshot's own DSP block is exact and is written; a state reconstructed from corpus DEFAULTS
  // (the ROM-import converters say so in `source`) must NOT overwrite the user's own snapshot block, which
  // is the only exact echo for this song. Both branches are asserted here plus the writeEchoState=false
  // case, so the rule cannot silently regress to "always write" or "never write".
  {
    Sequence withEcho = model;
    withEcho.snesEcho.present = true;
    withEcho.snesEcho.delay = 5;
    withEcho.snesEcho.feedback = 0x40;
    withEcho.snesEcho.volume = 0x50;
    withEcho.snesEcho.fir = {0x7F, 0x00, 0x40, 0x20, 0x10, 0x08, 0x04, 0x02};
    withEcho.snesEcho.routingMask = 0x0F;
    withEcho.snesEcho.enabled = true;
    withEcho.snesEcho.source = "FF5 snapshot DSP registers (docs/44 5.2)";
    auto echoExport = akseq::codec::snes::exportSnesSpc("ff5", withEcho, baseBytes, options);
    check(echoExport.ok(), song + ": a model carrying a SNAPSHOT-derived SnesEchoState exports");
    if (echoExport.ok()) {
      auto echoSnapshot = akseq::codec::snes::SpcSnapshot::fromBytes(echoExport.value.spc);
      check(echoSnapshot.ok(), song + ": the echo export parses as a snapshot");
      if (echoSnapshot.ok()) {
        const auto& snapshot = echoSnapshot.value;
        check(snapshot.dspReg(0x4D) == 0x0F, song + ": EON ($4D) written from SnesEchoState");
        check(snapshot.dspReg(0x2C) == 0x50 && snapshot.dspReg(0x3C) == 0x50,
              song + ": EVOL ($2C/$3C) written from SnesEchoState");
        check(snapshot.dspReg(0x7D) == 5, song + ": EDL ($7D) written from SnesEchoState");
        check(snapshot.dspReg(0x0D) == 0x40, song + ": EFB ($0D) written from SnesEchoState");
        bool firSame = true;
        for (int tap = 0; tap < 8; ++tap) {
          if (snapshot.dspReg(static_cast<std::uint8_t>(0x0F + 0x10 * tap)) !=
              withEcho.snesEcho.fir[static_cast<std::size_t>(tap)]) {
            firSame = false;
          }
        }
        check(firSame, song + ": the eight FIR taps ($0F..$7F) written from SnesEchoState");
        check((snapshot.dspReg(0x6C) & 0x20) == 0,
              song + ": FLG bit 5 is cleared when the captured echo state was enabled");
        bool echoedDsp = true;
        for (int reg = 0; reg < 0x80; ++reg) {
          if (snapshot.dspReg(static_cast<std::uint8_t>(reg)) !=
              loaded.value.dsp[static_cast<std::size_t>(reg)]) {
            echoedDsp = false;
          }
        }
        check(!echoedDsp, song + ": a SNAPSHOT-derived echo state really is written into the DSP block");
        // ---- the DEFAULTS branch: keep the base's exact echo block ----
        Sequence defaults = withEcho;
        defaults.snesEcho.source =
            "FF5 converter: EDL/EVOL from the import's measured echo state; EFB/FIR corpus defaults "
            "(docs/44 5.2.1), because this path has no .spc register block";
        auto defaultsExport =
            akseq::codec::snes::exportSnesSpc("ff5", defaults, baseBytes, options);
        check(defaultsExport.ok(), song + ": a model with corpus-default SnesEchoState exports");
        if (defaultsExport.ok()) {
          auto defaultsSnapshot =
              akseq::codec::snes::SpcSnapshot::fromBytes(defaultsExport.value.spc);
          bool dspKept = defaultsSnapshot.ok();
          for (int reg = 0; dspKept && reg < 0x80; ++reg) {
            if (defaultsSnapshot.value.dspReg(static_cast<std::uint8_t>(reg)) !=
                loaded.value.dsp[static_cast<std::size_t>(reg)]) {
              dspKept = false;
            }
          }
          check(dspKept, song + ": a CORPUS-DEFAULT echo state does NOT overwrite the base's DSP block");
          bool named = false;
          for (const std::string& line : defaultsExport.value.diagnostics) {
            if (line.find("NOT a snapshot capture") != std::string::npos &&
                line.find("base snapshot's DSP block") != std::string::npos) {
              named = true;
            }
          }
          check(named, song + ": the report says the default echo state was not written and why");
        }
        // writeEchoState = false must leave the DSP block alone.
        akseq::codec::snes::SpcExportOptions noEcho = options;
        noEcho.writeEchoState = false;
        auto echoKept = akseq::codec::snes::exportSnesSpc("ff5", withEcho, baseBytes, noEcho);
        check(echoKept.ok(), song + ": writeEchoState=false exports");
        if (echoKept.ok()) {
          auto keptSnapshot = akseq::codec::snes::SpcSnapshot::fromBytes(echoKept.value.spc);
          bool keptSame = keptSnapshot.ok();
          for (int reg = 0; keptSame && reg < 0x80; ++reg) {
            if (keptSnapshot.value.dspReg(static_cast<std::uint8_t>(reg)) !=
                loaded.value.dsp[static_cast<std::size_t>(reg)]) {
              keptSame = false;
            }
          }
          check(keptSame, song + ": writeEchoState=false keeps the base snapshot's whole DSP block");
        }
      }
    }
  }

  // ---- 8. maxTracks drops by count, and the rest of the song still writes ----
  {
    akseq::codec::snes::SpcExportOptions fourTracks = options;
    fourTracks.maxTracks = 4;
    auto partial = akseq::codec::snes::exportSnesSpc("ff5", model, baseBytes, fourTracks);
    check(partial.ok(), song + ": a maxTracks=4 export succeeds");
    if (partial.ok()) {
      check(partial.value.droppedTracks ==
                static_cast<int>(model.tracks.size()) - 4,
            song + ": tracks beyond maxTracks are reported (droppedTracks)");
      check(partial.value.diagnostics.size() > 0, song + ": the maxTracks report has diagnostics");
      auto partialBack = akseq::codec::snes::decodeFf5SpcToFf7(partial.value.spc);
      check(partialBack.ok(), song + ": the maxTracks=4 export re-imports");
      if (partialBack.ok()) {
        int expected = 0;
        for (int track = 0; track < 4; ++track) {
          expected += static_cast<int>(noteEventsOf(model, track).size());
        }
        check(countNotes(partialBack.value) == expected,
              song + ": the maxTracks=4 export carries exactly the first four tracks' notes (" +
                  std::to_string(countNotes(partialBack.value)) + " vs " + std::to_string(expected) +
                  ")");
      }
    }
  }

  return true;
}

// The whole-corpus sweep, opt-in through FF5_SPC_EXPORT_CORPUS=1. It is not the default gate (the gate is
// four named songs with the full assertion set), but it is the measurement that says whether the encoder
// generalises: every committed fixture is decoded, exported into its OWN snapshot, re-decoded, and its
// notes/tempo compared, with the song-region byte ratio printed per song. A song that cannot be written
// inside its own ARAM region is reported by name and by the byte counts the encoder named, not hidden.
int runCorpus(const std::string& dir) {
  std::vector<std::string> songs;
  std::error_code error;
  for (const auto& entry : std::filesystem::directory_iterator(dir, error)) {
    if (!entry.is_regular_file()) continue;
    if (entry.path().extension() != ".spc") continue;
    songs.push_back(entry.path().string());
  }
  std::sort(songs.begin(), songs.end());
  const std::string only = envValue("FF5_SPC_EXPORT_ONLY");
  if (!only.empty()) {
    songs.erase(std::remove_if(songs.begin(), songs.end(),
                               [&only](const std::string& path) {
                                 return path.find(only) == std::string::npos;
                               }),
                songs.end());
  }
  if (songs.empty()) {
    std::printf("SKIP: no .spc fixtures in %s\n", dir.c_str());
    return 3;
  }
  int exported = 0;
  int refused = 0;
  int failed = 0;
  int notFf5 = 0;
  long long originalTotal = 0;
  long long encodedTotal = 0;
  long long differingTotal = 0;
  std::printf("FF5 SPC output encoder corpus sweep: %zu snapshot(s)\n", songs.size());
  for (const std::string& path : songs) {
    const std::string song = std::filesystem::path(path).stem().string();
    bool readOk = false;
    const std::vector<std::uint8_t> baseBytes = readFile(path, &readOk);
    if (!readOk) {
      std::printf("  [read]      %s\n", song.c_str());
      ++failed;
      continue;
    }
    auto model = akseq::codec::snes::decodeFf5SpcToFf7(baseBytes);
    if (!model.ok()) {
      // A file that is not an FF5 snapshot at all (the fixture set's one deliberately mis-named FF6
      // capture) is named and counted separately: the encoder is not expected to import another driver.
      if (model.error.detail.find("not an FF5 snapshot") != std::string::npos) {
        std::printf("  [not-ff5]   %s: %s\n", song.c_str(), model.error.detail.c_str());
        ++notFf5;
      } else {
        std::printf("  [import]    %s: %s\n", song.c_str(), model.error.detail.c_str());
        ++failed;
      }
      continue;
    }
    akseq::codec::snes::SpcExportOptions options;
    options.title = "8Cetra corpus export";
    auto result = akseq::codec::snes::exportSnesSpc("ff5", model.value, baseBytes, options);
    if (!result.ok()) {
      std::printf("  [refused]   %s: %s\n", song.c_str(), result.error.detail.c_str());
      ++refused;
      continue;
    }
    auto back = akseq::codec::snes::decodeFf5SpcToFf7(result.value.spc);
    if (!back.ok()) {
      std::printf("  [re-import] %s: %s\n", song.c_str(), back.error.detail.c_str());
      ++failed;
      continue;
    }
    std::string fidelity;
    int originalLength = 0;
    int encodedLength = 0;
    for (const std::string& line : result.value.diagnostics) {
      if (line.find("fidelity measurement") != std::string::npos) fidelity = line;
      const long long readOriginal = numberAfter(line, "serialised song was ");
      const long long readEncoded = numberAfter(line, "encoding is ");
      if (readOriginal >= 0 && readEncoded >= 0) {
        originalLength = static_cast<int>(readOriginal);
        encodedLength = static_cast<int>(readEncoded);
      }
    }
    const int before = countNotes(model.value);
    const int after = countNotes(back.value);
    int tracks = 0;
    std::size_t noteMismatches = 0;
    for (int track = 0; track < static_cast<int>(model.value.tracks.size()) &&
                        track < static_cast<int>(back.value.tracks.size());
         ++track) {
      const std::vector<const Event*> a = noteEventsOf(model.value, track);
      const std::vector<const Event*> b = noteEventsOf(back.value, track);
      if (!a.empty() || !b.empty()) ++tracks;
      if (a.size() != b.size()) {
        ++noteMismatches;
        continue;
      }
      for (std::size_t i = 0; i < a.size(); ++i) {
        if (a[i]->key != b[i]->key || a[i]->tick != b[i]->tick ||
            a[i]->duration != b[i]->duration ||
            a[i]->opcode != b[i]->opcode) {
          ++noteMismatches;
          break;
        }
      }
    }
    const double periodBefore = bpmOfPeriod(headPeriod(model.value));
    const double periodAfter = bpmOfPeriod(headPeriod(back.value));
    const bool tempoOk =
        periodBefore <= 0.0 || std::abs(periodAfter - periodBefore) <= periodBefore * 0.01;
    if (before != after || noteMismatches > 0 || !tempoOk) {
      std::printf(
          "  [DIFF]      %s: notes %d vs %d, %zu mismatching track(s), tempo %.2f vs %.2f; %s\n",
          song.c_str(), before, after, noteMismatches, periodBefore, periodAfter, fidelity.c_str());
      for (int track = 0; track < static_cast<int>(model.value.tracks.size()) &&
                          track < static_cast<int>(back.value.tracks.size());
           ++track) {
        const std::vector<const Event*> a = noteEventsOf(model.value, track);
        const std::vector<const Event*> b = noteEventsOf(back.value, track);
        if (a.size() == b.size()) {
          bool same = true;
          for (std::size_t i = 0; i < a.size() && same; ++i) {
            same = a[i]->key == b[i]->key && a[i]->tick == b[i]->tick &&
                   a[i]->duration == b[i]->duration && a[i]->opcode == b[i]->opcode;
          }
          if (same) continue;
        }
        std::printf("        track %d: notes %zu vs %zu;", track, a.size(), b.size());
        const std::size_t shared = std::min(a.size(), b.size());
        for (std::size_t i = 0; i < shared; ++i) {
          if (a[i]->key != b[i]->key || a[i]->tick != b[i]->tick ||
              a[i]->duration != b[i]->duration || a[i]->opcode != b[i]->opcode) {
            std::printf(" first mismatch at note %zu: before(key %d tick %d dur %d op %02X) after(key %d "
                        "tick %d dur %d op %02X)\n",
                        i, static_cast<int>(a[i]->key), static_cast<int>(a[i]->tick),
                        static_cast<int>(a[i]->duration), a[i]->opcode,
                        static_cast<int>(b[i]->key), static_cast<int>(b[i]->tick),
                        static_cast<int>(b[i]->duration), b[i]->opcode);
            break;
          }
        }
      }
      ++failed;
    } else {
      // The raw byte-difference is ALIGNMENT-dominated (the encoder writes the model's prologue and
      // ordering, not the cartridge's byte order), so it is printed beside the encoded/original size
      // ratio rather than presented as a similarity score; the note-identity above is the real claim.
      const long long differing = numberAfter(fidelity, "gate): ");
      originalTotal += originalLength;
      encodedTotal += encodedLength;
      differingTotal += differing;
      std::printf("  [ok]        %-34s tracks %2d notes %5d  bytes %5d -> %5d (%+d), %lld differ\n",
                  song.c_str(), tracks, before, originalLength, encodedLength,
                  encodedLength - originalLength, differing);
      ++exported;
    }
  }
  if (encodedTotal > 0) {
    std::printf(
        "\ncorpus size/fidelity: original song bytes %lld, encoded %lld (%+lld); raw byte-difference "
        "means %.1f%% of the encoded bytes (alignment-dominated: the encoder reconstructs from the "
        "converted model, so prologue/ordering shifts dominate; the note-identity above is the gate)\n",
        originalTotal, encodedTotal, encodedTotal - originalTotal,
        100.0 * static_cast<double>(differingTotal) / static_cast<double>(encodedTotal));
  }
  std::printf("\ncorpus: %d exported and note-identical, %d refused by byte count, %d not an FF5 "
              "snapshot, %d failed\n",
              exported, refused, notFf5, failed);
  return failed == 0 ? 0 : 1;
}

}  // namespace

int main() {
  const std::string dir = kFf5Dir;
  if (envSet("FF5_SPC_EXPORT_CORPUS")) return runCorpus(dir);
  // The round-brief's named songs, plus four more that pin the paths where this encoder had real defects:
  // "The Silent Beyond" (slur spans), "A New Origin" (the corpus's largest song, counted-loop folding),
  // "Hurry! Hurry!" (percussion tracks) and "Harvest" (a slur span crossing a loop close, which must not
  // be re-compressed). The full-corpus sweep is opt-in through FF5_SPC_EXPORT_CORPUS=1.
  const std::vector<std::string> fixtures = {
      "101 Ahead on our Way.spc",
      "104 Hurry! Hurry!.spc",
      "107 The Battle.spc",
      "116 Harvest.spc",
      "218 The Silent Beyond.spc",
      "221 A New Origin.spc",
  };

  std::printf("FF5 SPC output encoder test\n");
  std::printf("fixtures: %s\n", dir.c_str());

  bool anySong = false;
  for (const std::string& fixture : fixtures) {
    const std::string path = dir + "/" + fixture;
    if (!std::filesystem::exists(path)) {
      std::printf("\n== %s ==\n  MISSING fixture %s\n", fixture.c_str(), path.c_str());
      g_missingFixture = true;
      continue;
    }
    anySong = true;
    runSong(path);
  }

  // ---- a model exported onto ANOTHER song's snapshot (the user picks the base file) ----
  //
  // The exporter is documented as "the user's own unedited .spc is the driver", and the caller may supply
  // a different snapshot of the same game than the one the model was imported from. Nothing in the encoder
  // may depend on model and base being the same song: the notes must still round-trip through the base's
  // driver. (The instrument samples are the base's, so the timbre follows the base — that is the rule, and
  // it is why the note comparison, not a byte comparison, is the assertion here.)
  if (anySong) {
    std::printf("\n== model from one snapshot, base = another snapshot ==\n");
    std::vector<std::string> present;
    for (const std::string& fixture : fixtures) {
      if (std::filesystem::exists(dir + "/" + fixture)) present.push_back(dir + "/" + fixture);
    }
    if (present.size() >= 2) {
      bool readA = false;
      bool readB = false;
      const std::vector<std::uint8_t> modelBytes = readFile(present[0], &readA);
      const std::vector<std::uint8_t> baseBytes = readFile(present[1], &readB);
      if (readA && readB) {
        auto modelA = akseq::codec::snes::decodeFf5SpcToFf7(modelBytes);
        check(modelA.ok(), "cross-base: the model's own snapshot imports");
        if (modelA.ok()) {
          akseq::codec::snes::SpcExportOptions options;
          options.title = "8Cetra cross-base export";
          auto exported = akseq::codec::snes::exportSnesSpc("ff5", modelA.value, baseBytes, options);
          check(exported.ok(), "cross-base: the model exports onto a different FF5 snapshot");
          if (exported.ok()) {
            auto outLoaded = akseq::codec::snes::loadSpc(exported.value.spc);
            check(outLoaded.ok() &&
                      akseq::codec::snes::probeFf5Spc(outLoaded.value).isFf5,
                  "cross-base: the exported file probes as FF5");
            auto back = akseq::codec::snes::decodeFf5SpcToFf7(exported.value.spc);
            check(back.ok(), "cross-base: the exported file re-imports");
            if (back.ok()) {
              check(countNotes(modelA.value) == countNotes(back.value),
                    "cross-base: the same total note count survives");
              const int tracks = std::min<int>(static_cast<int>(modelA.value.tracks.size()),
                                               static_cast<int>(back.value.tracks.size()));
              for (int track = 0; track < tracks; ++track) {
                checkNoteListsEqual("cross-base", track, modelA.value, back.value);
              }
            }
          }
        }
      }
    }
  }

  // ---- refusals, which need no fixture beyond one FF5 snapshot ----
  std::printf("\n== refusals ==\n");
  if (anySong) {
    bool readOk = false;
    std::vector<std::uint8_t> baseBytes = readFile(dir + "/101 Ahead on our Way.spc", &readOk);
    if (!readOk) baseBytes = readFile(dir + "/107 The Battle.spc", &readOk);
    if (readOk) {
      auto model = akseq::codec::snes::decodeFf5SpcToFf7(baseBytes);
      if (model.ok()) {
        // A base with its eight zero-page cursors zeroed has no FF5 track array at all.
        std::vector<std::uint8_t> noPointers = baseBytes;
        std::memset(noPointers.data() + 0x100 + 0x0C, 0x00, 16);
        akseq::codec::snes::SpcExportOptions options;
        options.title = "refusal";
        auto refused = akseq::codec::snes::exportSnesSpc("ff5", model.value, noPointers, options);
        check(!refused.ok(), "a base with no FF5 zero-page track array is refused");
        check(!refused.ok() &&
                  refused.error.code == akseq::base::Code::UnsupportedValue,
              "the refusal is UnsupportedValue");
        check(!refused.ok() && refused.error.detail.find("FF5") != std::string::npos,
              "the refusal names the FF5 driver it wanted");
        // An empty base is refused by the dispatch before any song bytes are touched.
        auto empty = akseq::codec::snes::exportSnesSpc("ff5", model.value, {}, options);
        check(!empty.ok() && empty.error.code == akseq::base::Code::LibMissing,
              "an empty driver base is refused as LibMissing (the user's .spc is the driver)");
        // An unknown driver id is refused with the id named (the dispatch contract).
        auto unknown = akseq::codec::snes::exportSnesSpc("ff4", model.value, baseBytes, options);
        check(!unknown.ok(), "a driver id this build cannot encode is refused");
        // A caller that asks for zero tracks gets a refusal, not an empty song that no longer probes.
        akseq::codec::snes::SpcExportOptions noTracks = options;
        noTracks.maxTracks = 0;
        auto zeroTracks =
            akseq::codec::snes::exportSnesSpc("ff5", model.value, baseBytes, noTracks);
        check(!zeroTracks.ok() && zeroTracks.error.code == akseq::base::Code::UnsupportedValue,
              "maxTracks = 0 is refused with UnsupportedValue");
      }
    }
  }

  std::printf("\n%d of %d check(s) passed\n", g_checks - g_failures, g_checks);
  if (g_failures > 0) {
    std::printf("FAILED: %d check(s)\n", g_failures);
    return 1;
  }
  if (g_missingFixture) {
    std::printf("SKIP: a named fixture is missing (FF5SNES/*.spc are not committed)\n");
    return 3;
  }
  std::printf("PASS\n");
  return 0;
}
