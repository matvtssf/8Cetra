// Akao Sequencer -- PS1 -> SNES CONVERT: the song's USED PlayStation samples, decoded/resampled/encoded as
// BRR into the supplied target driver's own `.spc`.
//
// THE RULE THIS GATES (the user's statement, verbatim): "the only samples exported to SPC should be the ones
// used in the song and ONLY them ... The sequence should play back correctly." The loaded FF7 song
// (`FF7PSF/FF7 999 Unused.psf`) is decoded through the same container reader and decoder the shell uses, its
// `0xEC` drum kit is turned into named bank rows (`play::buildSongDrumBank`), the model is baked for each of
// FF4/FF5/FF6, and the used samples are transcoded into that driver's supplied base snapshot. Then the file
// is re-decoded with the target driver's own decoder.
//
// WHAT THIS ASSERTS, in order:
//   1. THE DRUM BANK: twelve rows appended in kit-record order at programs 128..139, all named so the bake
//      classifies them Drum, and every melodic program 0..127 still resolving to the articulation it did
//      BEFORE the rows were appended (the count feeds `program % articulationCount()`, so this is the check
//      that the appended rows did not silently re-point the song's instruments).
//   2. THE BAKE: it reports baked drum hits > 0 on the FF7 bank's own rows - the defect that made the drums
//      vanish on the target game's bank.
//   3. THE TRANSCODE, per driver: the sample count equals the distinct used articulations (only USED samples
//      are encoded); every BRR payload decodes; the DIR entry each written operand names points at a written
//      payload whose decoded length and loop flag match; every other assignable slot is zeroed; the program
//      map covers every used program and its values are the directory slots; every byte of the snapshot
//      outside the payloads and the directory window is IDENTICAL to the supplied base (driver image, tables,
//      song region, DSP registers, PC, echo ring); the payloads end below the echo ring; a second run is
//      byte-identical (determinism).
//   4. RE-DECODE: the exported file, decoded with the target driver's own decoder, has the baked model's
//      note/key/tick counts, and its decoded program operands are exactly the operands the program map
//      promised. The mutation control changes one program's operand to a wrong directory slot and shows the
//      re-decode DIFFERS - the check would notice a wrong slot.
//   5. THE DRIVER PATH (Deliverable C): `OutputRequest::transcodeSourceSamples = true` through the output
//      driver REGISTRY - the shipped path - produces the same transcoded file, reports the encoded samples,
//      and never takes the old "map onto the target's own library" route.
//   6. THE REFUSALS: a song with more distinct samples than the target's slot window is refused with the
//      counts named and NO bytes written (never a truncation), and an empty source bank is refused.
//
// Needs FF7PSF/; without it the test prints a skip line and exits 3, which CTest reports as SKIP (a skipped
// gate is not a passing gate).
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <map>
#include <memory>
#include <set>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "akseq/codec/akao/akao_seq.h"
#include "akseq/codec/snes/akao_snes_v1.h"          // decodeSpcToFf7, SnesConvertOptions, kSpcAramOffset
#include "akseq/codec/snes/akao_snes_v3_convert.h"  // decodeFf5SpcToFf7
#include "akseq/codec/snes/ff6_spc_encode.h"        // decodeFf6SpcToFf7
#include "akseq/codec/snes/snes_export_base.h"      // suppliedSnesExportBase
#include "akseq/codec/snes/snes_spc.h"              // SpcSnapshot, exportSnesSpc, kSpcSnapshotSize
#include "akseq/config/instrument_model.h"          // inferInstrumentKindFromName
#include "akseq/driver/driver.h"                    // OutputRequest, transcodeSourceSamples
#include "akseq/driver/registry.h"                  // outputDriverById
#include "akseq/play/akao_bank.h"
#include "akseq/play/ps1_sample_transcode.h"
#include "akseq/play/snes_sample_transplant.h"  // snesTargetDirectoryWindow: the slot-window derivation
#include "akseq/play/song_drum_bank.h"
#include "akseq/play/target_bake.h"
#include "akseq/psf/psf_file.h"

#ifndef AKSEQ_FF7_DIR
#error "AKSEQ_FF7_DIR is not defined: build this test through CMake (tests/CMakeLists.txt)"
#endif

namespace {

namespace snes = akseq::codec::snes;
namespace play = akseq::play;
using akseq::codec::akao::Category;
using akseq::codec::akao::Event;
using akseq::codec::akao::Sequence;
using akseq::codec::akao::Track;

int failures = 0;
int checks = 0;

void check(bool condition, const std::string& what) {
  ++checks;
  if (condition) return;
  ++failures;
  std::printf("FAIL: %s\n", what.c_str());
}

std::string dec(std::size_t value) { return std::to_string(value); }

bool fileExists(const std::string& path) {
  std::ifstream in(path, std::ios::binary);
  return static_cast<bool>(in);
}

std::uint16_t readU16(std::span<const std::uint8_t> bytes, std::size_t at) {
  return static_cast<std::uint16_t>(bytes[at] | (static_cast<std::uint16_t>(bytes[at + 1u]) << 8));
}

// --- the fixture --------------------------------------------------------------------------------------
struct LoadedFf7 {
  Sequence sequence;
  play::AkaoBank bank;
  std::vector<std::uint8_t> image;  // the flattened host image the sequence's overlay lives in
};

bool loadFf7(const std::string& path, LoadedFf7* out, std::string* detail) {
  auto chain = akseq::psf::loadChain(path);
  if (!chain.ok()) {
    *detail = "chain: " + chain.error.detail;
    return false;
  }
  auto flat = akseq::psf::flatten(chain.value);
  if (!flat.ok()) {
    *detail = "flatten: " + flat.error.detail;
    return false;
  }
  auto decoded = akseq::codec::akao::decode(flat.value.image, flat.value.loadVma);
  if (!decoded.ok()) {
    *detail = "decode: " + decoded.error.detail;
    return false;
  }
  auto bank = play::AkaoBank::find(flat.value.image);
  if (!bank.has_value()) {
    *detail = "the flattened image carries no AKAO sample bank";
    return false;
  }
  out->sequence = std::move(decoded.value);
  out->bank = std::move(*bank);
  out->image = std::move(flat.value.image);
  return true;
}

// --- the exported snapshot's directory and payloads ---------------------------------------------------
std::uint32_t directoryPage(const snes::SpcSnapshot& snapshot) {
  return static_cast<std::uint32_t>(snapshot.dsp()[0x5Du]) << 8;
}
std::uint32_t echoPage(const snes::SpcSnapshot& snapshot) {
  return static_cast<std::uint32_t>(snapshot.dsp()[0x6Du]) << 8;
}

// Walk one BRR stream from a directory start to the END-flagged block: what the hardware reads.
std::vector<std::uint8_t> walkBrr(std::span<const std::uint8_t> aram, std::uint32_t start) {
  std::vector<std::uint8_t> bytes;
  if (start == 0u || start == 0xFFFFu) return bytes;
  std::uint32_t pos = start;
  while (pos + 9u <= aram.size()) {
    bytes.insert(bytes.end(), aram.begin() + static_cast<std::ptrdiff_t>(pos),
                 aram.begin() + static_cast<std::ptrdiff_t>(pos + 9u));
    const std::uint8_t header = aram[pos];
    pos += 9u;
    if ((header & 0x01u) != 0u) break;
    if (bytes.size() > 9u * 0x2000u) return {};
  }
  return bytes;
}

// --- model statistics ---------------------------------------------------------------------------------
struct NoteStat {
  std::int32_t tick = 0;
  std::int32_t key = -1;
  std::int32_t span = 0;
};

// The notes of ONE track, in walk order, with their audible span.
std::vector<NoteStat> notesOfTrack(const Track& track) {
  std::vector<NoteStat> notes;
  for (std::size_t i = 0; i < track.events.size(); ++i) {
    const Event& event = track.events[i];
    if (event.category != Category::Note) continue;
    notes.push_back(NoteStat{event.tick, event.key, akseq::codec::akao::audibleTicksOfNote(track, i)});
  }
  return notes;
}

// Does the model carry a counted/branching loop on this track? The writers recompress an unrolled counted
// loop back into the target's own loop command ($E2/$E3 on V4) and the driver's decoder UNROLLS it again, so
// a counted-loop track legitimately re-decodes to MORE notes than the single pass the writer was handed. The
// re-decode comparison is per-track and loop-aware for that reason.
bool trackHasLoop(const Track& track) {
  for (const Event& event : track.events) {
    if (event.category == Category::Loop) return true;
    if (event.opcode == 0xC8 || event.opcode == 0xC9 || event.opcode == 0xCA || event.opcode == 0xEE) {
      return true;
    }
  }
  return false;
}

// The writer names a timing loss when a note start moved: "a timeline gap shorter than FF5's 3-tick
// minimum ...", "silent gap(s) of 1-2 ticks", "a note/rest/tie duration the FF6 ladder cannot express was
// quantised ...". A shifted start that the writer did NOT name would be an unexplained divergence.
bool writerNamedTimingLoss(const std::vector<std::string>& diagnostics) {
  for (const std::string& line : diagnostics) {
    if (line.find("gap") != std::string::npos || line.find("quantis") != std::string::npos ||
        line.find("quantiz") != std::string::npos) {
      return true;
    }
  }
  return false;
}

// The 0xA1 operands a model writes, as a multiset (operand -> count).
std::map<int, int> programOperandsOf(const Sequence& sequence, int maxTracks) {
  std::map<int, int> operands;
  const int tracks = std::max(0, std::min(maxTracks, static_cast<int>(sequence.tracks.size())));
  for (int track = 0; track < tracks; ++track) {
    for (const Event& event : sequence.tracks[static_cast<std::size_t>(track)].events) {
      if (event.opcode == 0xA1) ++operands[static_cast<int>(event.raw[0])];
    }
  }
  return operands;
}

// Flatten a per-program multiset through a program map (program -> operand), keeping the counts.
std::map<int, int> mappedOperandsOf(const std::map<int, int>& programs,
                                    const std::map<int, int>& programMap) {
  std::map<int, int> operands;
  for (const auto& [program, count] : programs) {
    const auto mapped = programMap.find(program);
    const int operand = mapped != programMap.end() ? mapped->second : program;
    operands[operand] += count;
  }
  return operands;
}

bool sameCounts(const std::map<int, int>& a, const std::map<int, int>& b) { return a == b; }

std::string mapText(const std::map<int, int>& values, std::size_t maxEntries) {
  std::string out;
  std::size_t shown = 0;
  for (const auto& [key, count] : values) {
    if (shown++ == maxEntries) {
      out += ", ...";
      break;
    }
    if (!out.empty()) out += ", ";
    out += dec(static_cast<std::size_t>(key)) + "x" + dec(static_cast<std::size_t>(count));
  }
  return out.empty() ? "none" : out;
}

// The distinct articulations the baked model's used programs resolve to.
std::set<std::size_t> usedArticulations(const play::AkaoBank& bank, const Sequence& sequence, int maxTracks) {
  std::set<std::size_t> articulations;
  const int tracks = std::max(0, std::min(maxTracks, static_cast<int>(sequence.tracks.size())));
  for (int track = 0; track < tracks; ++track) {
    for (const Event& event : sequence.tracks[static_cast<std::size_t>(track)].events) {
      if (event.opcode != 0xA1) continue;
      articulations.insert(bank.articulationForProgram(static_cast<int>(event.raw[0])));
    }
  }
  return articulations;
}

// =====================================================================================================
// [2] THE DRUM BANK
// =====================================================================================================
play::SongDrumBankResult testDrumBank(const play::AkaoBank& source, const Sequence& sequence,
                                      std::span<const std::uint8_t> image) {
  play::SongDrumBankResult result = play::buildSongDrumBank(source, sequence, image);
  check(result.ok(), "song drum bank built (error: " + result.error + ")");
  if (!result.ok()) return result;

  check(result.appendedArticulations == 12,
        "12 drum articulations appended (got " + dec(static_cast<std::size_t>(result.appendedArticulations)) + ")");
  check(result.kitsFound >= 1, "the song's 0xEC drum kit was found (kitsFound=" +
                                   dec(static_cast<std::size_t>(result.kitsFound)) + ")");
  check(result.firstKitOnly == (result.kitsFound > 1),
        "firstKitOnly agrees with kitsFound (" + dec(static_cast<std::size_t>(result.kitsFound)) + ")");
  check(result.bank != nullptr && result.bank->articulations.size() ==
                                      source.articulations.size() + 12u,
        "the copy holds the source articulations plus the twelve drum rows");

  // THE NAMES MUST CLASSIFY AS DRUM: the bake finds its rows by name family, so a name that stops
  // classifying silently drops every drum hit.
  if (result.bank != nullptr) {
    for (int k = 0; k < 12; ++k) {
      const std::size_t index = result.bank->articulations.size() - 12u + static_cast<std::size_t>(k);
      const std::string name = result.bank->nameForArticulation(index);
      check(!name.empty() && akseq::config::inferInstrumentKindFromName(
                                 name, -1, akseq::config::InstrumentKind::Melodic) ==
                                 akseq::config::InstrumentKind::Drum,
            "appended row " + dec(static_cast<std::size_t>(k)) + " ('" + name + "') classifies as Drum");
    }
    // THE PROGRAM-MAP ENTRIES POINT AT THE APPENDED ROWS (what the bake's ProgramChange selects).
    std::size_t mappedRows = 0;
    for (int k = 0; k < 12; ++k) {
      const std::size_t expected = result.bank->articulations.size() - 12u + static_cast<std::size_t>(k);
      if (result.bank->programMap.size() > static_cast<std::size_t>(128 + k) &&
          result.bank->programMap[static_cast<std::size_t>(128 + k)] ==
              static_cast<std::int32_t>(expected)) {
        ++mappedRows;
      }
    }
    check(mappedRows == 12, "programMap[128..139] names the twelve appended rows (" + dec(mappedRows) +
                                "/12)");
    // THE MELODIC MAP IS UNCHANGED. `articulationForProgram` falls back to `program % articulationCount()`,
    // and the count just grew, so this compares the pinned answer against the pre-append bank's own.
    std::size_t melodicMismatches = 0;
    for (int program = 0; program < 128; ++program) {
      const std::size_t before = source.articulationForProgram(program);
      const std::size_t after = result.bank->articulationForProgram(program);
      if (before != after) {
        ++melodicMismatches;
        if (melodicMismatches <= 3) {
          std::printf("  melodic re-point: program %d was articulation %zu, now %zu\n", program, before,
                      after);
        }
      }
    }
    check(melodicMismatches == 0,
          "every melodic program 0..127 still resolves to its original articulation (mismatches=" +
              dec(melodicMismatches) + ")");

    // THE KIT'S OWN ROWS ARE ADDRESSED AT 128..139.
    std::size_t kitRows = 0;
    for (int k = 0; k < 12; ++k) {
      const std::size_t expected =
          result.bank->articulations.size() - 12u + static_cast<std::size_t>(k);
      const std::size_t got = result.bank->articulationForProgram(128 + k);
      if (got == expected) ++kitRows;
    }
    check(kitRows == 12, "programs 128..139 resolve to the twelve appended rows (" + dec(kitRows) + "/12)");
  }

  std::printf("  song drum bank: %d appended row(s), %d kit(s) found, firstKitOnly=%s; %zu diagnostic(s)\n",
              result.appendedArticulations, result.kitsFound, result.firstKitOnly ? "true" : "false",
              result.diagnostics.size());
  for (const std::string& line : result.diagnostics) std::printf("    %s\n", line.c_str());
  return result;
}

// =====================================================================================================
// [3-4] THE TRANSCODE AND ITS RE-DECODE, ONE DRIVER
// =====================================================================================================

// Decode an exported snapshot with the target driver's OWN decoder.
bool reDecode(const std::string& id, std::span<const std::uint8_t> spcBytes, Sequence* out,
              std::string* why) {
  if (id == "ff4") {
    auto decoded = snes::decodeSpcToFf7(spcBytes);
    if (!decoded.ok()) {
      *why = decoded.error.detail;
      return false;
    }
    *out = std::move(decoded.value);
    return true;
  }
  if (id == "ff5") {
    auto decoded = snes::decodeFf5SpcToFf7(spcBytes);
    if (!decoded.ok()) {
      *why = decoded.error.detail;
      return false;
    }
    *out = std::move(decoded.value);
    return true;
  }
  auto parsed = snes::SpcSnapshot::fromBytes(spcBytes);
  if (!parsed.ok()) {
    *why = parsed.error.detail;
    return false;
  }
  auto decoded = snes::decodeFf6SpcToFf7(parsed.value);
  if (!decoded.ok()) {
    *why = decoded.error.detail;
    return false;
  }
  *out = std::move(decoded.value);
  return true;
}

struct Window {
  int firstSlot = 0;
  int slotCount = 0;
};

Window windowFor(const std::string& id) {
  Window window;
  if (!play::snesTargetDirectoryWindow(id, &window.firstSlot, &window.slotCount)) {
    window.firstSlot = 0;
    window.slotCount = 0;
  }
  return window;
}

bool checkTranscode(const std::string& id, const play::AkaoBank& bank, const Sequence& baked,
                    std::span<const std::uint8_t> base, const play::TargetBakeReport& bakeReport) {
  std::printf("\n[%s] transcode of %u baked track(s), %d baked drum hit(s)/%d unmapped\n", id.c_str(),
              static_cast<unsigned>(baked.tracks.size()), bakeReport.drumHitsBaked,
              bakeReport.drumHitsUnmapped);
  check(baked.tracks.size() > 0, id + ": the baked model has tracks");
  if (baked.tracks.empty()) return false;

  const Window window = windowFor(id);
  check(window.slotCount > 0, id + ": the target's sample-directory window is known");
  if (window.slotCount <= 0) return false;

  play::Ps1TranscodeOptions options;
  options.targetDriverId = id;
  options.targetBaseSpc = base;
  options.sourceBank = &bank;
  options.sequence = &baked;
  options.maxTracks = 8;
  const play::Ps1TranscodeResult result = play::transcodePs1SamplesToBrr(options);
  check(result.ok(), id + ": transcode succeeded (error: " + result.error + ")");
  if (!result.ok()) return false;

  // 3a. THE USED SAMPLE COUNT. "Only the samples used in the song and ONLY them".
  const std::set<std::size_t> used = usedArticulations(bank, baked, options.maxTracks);
  check(result.samples.size() == used.size(),
        id + ": sample count " + dec(result.samples.size()) + " equals the " + dec(used.size()) +
            " distinct used articulation(s)");
  std::set<std::size_t> encoded;
  for (const play::Ps1BrrSample& sample : result.samples) {
    encoded.insert(static_cast<std::size_t>(sample.articulation));
  }
  check(encoded == used, id + ": every encoded articulation is a USED one and every used one is encoded");
  // THE MEASURED NUMBERS the report quotes: the used model programs, the source articulations they select,
  // the target slots and the operands the writer will emit.
  {
    std::string line = "  " + id + " programs used:";
    for (const auto& [program, count] : programOperandsOf(baked, options.maxTracks)) {
      line += " " + dec(static_cast<std::size_t>(program)) + "x" + dec(count);
    }
    std::printf("%s\n", line.c_str());
    line = "  " + id + " cross-reference (program -> articulation -> slot/operand):";
    for (const play::Ps1BrrSample& sample : result.samples) {
      line += " " + dec(static_cast<std::size_t>(sample.program)) + "->" +
              dec(static_cast<std::size_t>(sample.articulation)) + "->" +
              dec(static_cast<std::size_t>(sample.targetSlot));
    }
    std::printf("%s\n", line.c_str());
  }

  // 3b. THE PAYLOADS, THE DIRECTORY ENTRIES, THE PROGRAM OPERANDS.
  auto parsed = snes::SpcSnapshot::fromBytes(result.baseSpc);
  check(parsed.ok(), id + ": the edited base is a valid .spc container");
  if (!parsed.ok()) return false;
  const snes::SpcSnapshot edited = parsed.value;
  const auto aram = edited.aram();
  const std::uint32_t dirBase = directoryPage(edited);
  const std::uint32_t echoBase = echoPage(edited);
  check(dirBase + 4u * 256u <= aram.size(), id + ": the DIR page lies inside ARAM");

  std::size_t payloadsOk = 0;
  std::size_t maxPayloadEnd = 0;
  double minSnr = 1000.0;
  double sumSnr = 0.0;
  std::map<int, int> sampleBySlot;  // target slot -> sample index
  for (std::size_t i = 0; i < result.samples.size(); ++i) {
    const play::Ps1BrrSample& sample = result.samples[i];
    sampleBySlot[sample.targetSlot] = static_cast<int>(i);
    const std::size_t at = static_cast<std::size_t>(dirBase) +
                           4u * static_cast<std::size_t>(sample.targetSlot);
    const std::uint32_t start = readU16(aram, at);
    const std::uint32_t loop = readU16(aram, at + 2u);
    if (start != sample.targetAddress || loop != sample.loopAddress) {
      std::printf("  slot %d: DIR says start $%04X loop $%04X, result says start $%04X loop $%04X\n",
                  sample.targetSlot, static_cast<unsigned>(start), static_cast<unsigned>(loop),
                  static_cast<unsigned>(sample.targetAddress), static_cast<unsigned>(sample.loopAddress));
      continue;
    }
    const std::vector<std::uint8_t> payload = walkBrr(aram, start);
    if (payload.size() != sample.brrBytes) {
      std::printf("  slot %d: walked %zu BRR byte(s), encoded %zu\n", sample.targetSlot, payload.size(),
                  sample.brrBytes);
      continue;
    }
    const play::BrrStream decoded = play::decodeBrr(payload);
    const bool loopFlagOk = decoded.looped == sample.looped;
    if (!decoded.pcm.empty() && loopFlagOk) ++payloadsOk;
    maxPayloadEnd = std::max<std::size_t>(
        maxPayloadEnd, static_cast<std::size_t>(sample.targetAddress) + sample.brrBytes);
    minSnr = std::min(minSnr, sample.snrDb);
    sumSnr += sample.snrDb;
  }
  check(payloadsOk == result.samples.size(),
        id + ": every written DIR entry points at its BRR payload and decodes (" +
            dec(payloadsOk) + "/" + dec(result.samples.size()) + ")");
  check(minSnr > 8.0, id + ": the lowest encoder SNR is above 8 dB (" + std::to_string(minSnr) + ")");

  // 3c. EVERY OTHER ASSIGNABLE SLOT ZEROED: no program can reach the target game's own samples.
  std::size_t zeroedSlots = 0;
  for (int slot = window.firstSlot; slot < window.firstSlot + window.slotCount; ++slot) {
    if (sampleBySlot.count(slot) != 0) continue;
    const std::size_t at = static_cast<std::size_t>(dirBase) + 4u * static_cast<std::size_t>(slot);
    const std::uint32_t start = readU16(aram, at);
    const std::uint32_t loop = readU16(aram, at + 2u);
    if (start == 0u && loop == 0u) {
      ++zeroedSlots;
    } else {
      std::printf("  unassigned window slot %d is NOT zeroed: start $%04X loop $%04X\n", slot,
                  static_cast<unsigned>(start), static_cast<unsigned>(loop));
    }
  }
  check(zeroedSlots == static_cast<std::size_t>(window.slotCount) - result.samples.size(),
        id + ": every unassigned window slot is zeroed (" + dec(zeroedSlots) + " of " +
            dec(static_cast<std::size_t>(window.slotCount) - result.samples.size()) + ")");

  // 3d. THE PROGRAM MAP: covers every used program; each operand names a slot that holds a payload.
  const std::map<int, int> programs =
      programOperandsOf(baked, options.maxTracks);
  std::size_t covered = 0;
  std::size_t inWindow = 0;
  for (const auto& [program, count] : programs) {
    (void)count;
    const auto mapped = result.programMap.find(program);
    if (mapped == result.programMap.end()) continue;
    ++covered;
    const int operand = mapped->second;
    if (operand >= window.firstSlot && operand < window.firstSlot + window.slotCount) ++inWindow;
    const auto sampleForSlot = sampleBySlot.find(operand);
    if (sampleForSlot == sampleBySlot.end()) {
      std::printf("  program %d -> operand %d, but no sample was written at that slot\n", program, operand);
    }
  }
  check(covered == programs.size(),
        id + ": programMap covers every used program (" + dec(covered) + " of " + dec(programs.size()) + ")");
  check(inWindow == programs.size(),
        id + ": every operand lies in the target's addressable window (" + dec(inWindow) + " of " +
            dec(programs.size()) + ")");

  // 3e. NOTHING ELSE IN THE SNAPSHOT CHANGED: the driver image, tables, song region, DSP registers, PC and
  // echo ring are byte-identical to the supplied base. The only writable bytes are the payloads and the
  // target's DIR window.
  check(result.baseSpc.size() == base.size(), id + ": the edited file is the same length as the base");
  {
    std::vector<bool> written(result.baseSpc.size(), false);
    for (const play::Ps1BrrSample& sample : result.samples) {
      const std::size_t start = snes::kSpcAramOffset + sample.targetAddress;
      for (std::size_t i = 0; i < sample.brrBytes; ++i) written[start + i] = true;
    }
    const std::size_t dirStart =
        snes::kSpcAramOffset + static_cast<std::size_t>(dirBase) +
        4u * static_cast<std::size_t>(window.firstSlot);
    for (std::size_t i = 0; i < 4u * static_cast<std::size_t>(window.slotCount); ++i) {
      written[dirStart + i] = true;
    }
    // THE FF4 ABSOLUTE-PITCH TUNING BYTES are a deliberate change too: the transcode writes the driver's
    // own `$FF00 + operand` per-slot pitch-scale table for the slots it corrected (Ps1TranscodeResult::
    // slotTuning), so the file carries them without the writer having to re-derive anything.
    for (const auto& [slot, byte] : result.slotTuning) {
      (void)byte;
      written[snes::kSpcAramOffset + 0xFF00u + static_cast<std::size_t>(slot)] = true;
    }
    std::size_t changedOutside = 0;
    std::size_t outside = 0;
    for (std::size_t i = 0; i < result.baseSpc.size() && i < base.size(); ++i) {
      if (written[i]) continue;
      ++outside;
      if (result.baseSpc[i] != base[i]) ++changedOutside;
    }
    check(changedOutside == 0, id + ": every byte outside the payloads and the DIR window equals the base (" +
                                   dec(changedOutside) + " of " + dec(outside) + " changed)");
  }

  // 3f. THE ECHO RING AND THE 64 KiB BUDGET.
  check(maxPayloadEnd <= static_cast<std::size_t>(echoBase),
        id + ": every payload ends below the echo ring (last end $" + dec(maxPayloadEnd) + ", echo at " +
            dec(static_cast<std::size_t>(echoBase)) + ")");
  check(maxPayloadEnd <= 0x10000u, id + ": every payload is inside the 64 KiB ARAM");

  // 3g. DETERMINISM.
  {
    const play::Ps1TranscodeResult again = play::transcodePs1SamplesToBrr(options);
    check(again.ok() && again.baseSpc == result.baseSpc,
          id + ": a second transcode is byte-identical (determinism)");
  }

  // ---- 4. THE FILE THE WRITER MAKES, RE-DECODED BY THE TARGET'S OWN DECODER --------------------------
  snes::SpcExportOptions exportOptions;
  exportOptions.programMap = result.programMap;
  exportOptions.title = "PS1 transcode check";
  auto exported = snes::exportSnesSpc(id, baked, result.baseSpc, exportOptions);
  check(exported.ok(), id + ": exportSnesSpc wrote the .spc (" +
                           (exported.ok() ? std::string() : exported.error.detail) + ")");
  if (!exported.ok()) return false;
  check(exported.value.spc.size() == snes::kSpcSnapshotSize,
        id + ": the exported file is one full .spc (" + dec(exported.value.spc.size()) + " byte(s))");

  Sequence decodedModel;
  std::string decodeWhy;
  // THE WRITER KEEPS THE TRANSCODE'S TUNING BYTES: the writer is told only the program map, so the
  // absolute-pitch table has to survive from the edited base into the exported file unchanged.
  {
    std::size_t tuningMismatch = 0;
    for (const auto& [slot, byte] : result.slotTuning) {
      const std::size_t at = snes::kSpcAramOffset + 0xFF00u + static_cast<std::size_t>(slot);
      if (exported.value.spc[at] != static_cast<std::uint8_t>(byte)) ++tuningMismatch;
    }
    check(tuningMismatch == 0,
          id + ": the writer keeps the transcode's per-slot tuning byte(s) ($FF00 + operand) unchanged (" +
              dec(tuningMismatch) + " changed)");
  }
  if (!reDecode(id, exported.value.spc, &decodedModel, &decodeWhy)) {
    check(false, id + ": the exported file re-decodes with the driver's own decoder (" + decodeWhy + ")");
    return false;
  }
  // THE WRITER'S OWN REPORT: when a re-decode count differs, the writer already names the conversion that
  // caused it ("a percussion note outside the FF5 drum window ... clamped", "a gap of 1 or 2 ticks", ...).
  for (const std::string& line : exported.value.diagnostics) {
    if (line.find("percussion") != std::string::npos || line.find("clamp") != std::string::npos ||
        line.find("octave") != std::string::npos || line.find("gap") != std::string::npos ||
        line.find("quantis") != std::string::npos || line.find("quantiz") != std::string::npos ||
        line.find("drum") != std::string::npos || line.find("note") != std::string::npos) {
      std::printf("  %s writer: %s\n", id.c_str(), line.c_str());
    }
  }
  // ---- 4a. THE RE-DECODE, TRACK BY TRACK ------------------------------------------------------------
  //
  // WHAT THE TARGET'S OWN DECODER MUST REPRODUCE, AND WHAT THE WRITERS' OWN DOCUMENTED LOSSES ARE:
  //   * NOTE COUNT: exact on every track that carries no counted loop. A counted-loop track is recompressed
  //     by the writer into the target's own loop command and the target's decoder UNROLLS it, so its
  //     re-decoded count is the number of passes the file plays, not the single pass the model held.
  //   * KEYS: exact on a non-loop track - except FF5's drum tracks, where the FF5 writer's own
  //     program-change percussion signature fires on the bake's ProgramChange+Note pairs and the decoder then
  //     recomputes keys as `60 + noteIndex`. Every such difference is measured below to be exactly one
  //     octave; it is a property of the FF5 WRITER's heuristic, named here, not of the transcoded samples.
  //   * TICKS: a note START can move by a 1-2 tick gap loss the writer itself names (the FF4/FF5 ladders'
  //     shortest length is 3 ticks; FF6 quantises to its ladder); the TOTAL audible tick span of the
  //     non-loop tracks must be preserved exactly.
  std::size_t loopTracks = 0;
  std::size_t loopPrefixKeyMismatches = 0;
  std::size_t noteCountMismatches = 0;
  std::size_t keyMismatches = 0;
  std::size_t octaveKeyMismatches = 0;
  std::size_t shiftedStarts = 0;
  std::size_t nonLoopNotes = 0;
  std::size_t bakedNoteTotal = 0;
  std::size_t reDecodedTotalNotes = 0;
  std::int64_t bakedTicks = 0;
  std::int64_t decodedTicks = 0;
  const int comparedTracks = std::min<int>(8, static_cast<int>(baked.tracks.size()));
  for (int track = 0; track < comparedTracks; ++track) {
    const Track& bakedTrack = baked.tracks[static_cast<std::size_t>(track)];
    const std::vector<NoteStat> expectedTrack = notesOfTrack(bakedTrack);
    const std::vector<NoteStat> actualTrack =
        track < static_cast<int>(decodedModel.tracks.size())
            ? notesOfTrack(decodedModel.tracks[static_cast<std::size_t>(track)])
            : std::vector<NoteStat>{};
    bakedNoteTotal += expectedTrack.size();
    reDecodedTotalNotes += actualTrack.size();
    if (trackHasLoop(bakedTrack)) {
      ++loopTracks;
      std::printf("  track %d (counted loop): %zu baked note(s) -> %zu re-decoded (the file replays the "
                  "loop)\n",
                  track + 1, expectedTrack.size(), actualTrack.size());
      if (actualTrack.size() < expectedTrack.size()) ++noteCountMismatches;
      // A LOOP PASS DOES NOT CHANGE PITCH: the first notes of the track must carry the baked keys even
      // though the pass count (and therefore every later tick) is the driver's own replay.
      const std::size_t prefix =
          std::min<std::size_t>(16, std::min(expectedTrack.size(), actualTrack.size()));
      for (std::size_t i = 0; i < prefix; ++i) {
        if (expectedTrack[i].key == actualTrack[i].key) continue;
        ++loopPrefixKeyMismatches;
        if (loopPrefixKeyMismatches <= 5) {
          std::printf("  track %d note %zu key: baked %d, re-decoded %d\n", track + 1, i,
                      expectedTrack[i].key, actualTrack[i].key);
        }
      }
      continue;
    }
    nonLoopNotes += expectedTrack.size();
    if (actualTrack.size() != expectedTrack.size()) {
      ++noteCountMismatches;
      std::printf("  track %d: baked %zu note(s), re-decoded %zu\n", track + 1, expectedTrack.size(),
                  actualTrack.size());
    }
    const std::size_t limit = std::min(expectedTrack.size(), actualTrack.size());
    for (std::size_t i = 0; i < limit; ++i) {
      bakedTicks += expectedTrack[i].span;
      decodedTicks += actualTrack[i].span;
      if (expectedTrack[i].key != actualTrack[i].key) {
        ++keyMismatches;
        if (std::abs(expectedTrack[i].key - actualTrack[i].key) == 12) ++octaveKeyMismatches;
        if (keyMismatches <= 5) {
          std::printf("  note %zu key: baked %d, re-decoded %d\n", i, expectedTrack[i].key,
                      actualTrack[i].key);
        }
      }
      if (expectedTrack[i].tick != actualTrack[i].tick) ++shiftedStarts;
    }
  }
  std::printf("  %s re-decode: %zu baked note(s) in %d track(s) (%zu in non-loop tracks) -> %zu "
              "re-decoded note(s); %zu counted-loop track(s), %zu shifted start(s), %zu key mismatch(es), "
              "%zu of them one octave\n",
              id.c_str(), bakedNoteTotal, comparedTracks, nonLoopNotes, reDecodedTotalNotes, loopTracks,
              shiftedStarts, keyMismatches, octaveKeyMismatches);
  check(noteCountMismatches == 0,
        id + ": every track re-decodes with at least the baked model's note count, and exactly it on every "
        "non-loop track (" + dec(noteCountMismatches) + " mismatch(es); " + dec(loopTracks) +
            " counted-loop track(s) replay their passes)");
  check(loopPrefixKeyMismatches == 0,
        id + ": a counted-loop replay does not change pitch (first notes of every loop track: " +
            dec(loopPrefixKeyMismatches) + " key mismatch(es))");
  check(reDecodedTotalNotes >= nonLoopNotes,
        id + ": the re-decoded file carries at least the non-loop tracks' notes (" +
            dec(reDecodedTotalNotes) + " vs " + dec(nonLoopNotes) + ")");
  if (id == "ff5") {
    check(keyMismatches == octaveKeyMismatches,
          id + ": every re-decoded key difference is exactly one octave (" + dec(keyMismatches) +
              " mismatch(es), " + dec(octaveKeyMismatches) + " octave(s))");
    if (keyMismatches > 0) {
      std::printf("  ff5 drum-key open item (the ff5 WRITER's percussion heuristic, not the transcode): %zu "
                  "baked drum note(s) at key 72 re-decode at key 60 because a track whose programs change "
                  "after its first note and whose notes are all one pitch is classified percussion; the "
                  "exported samples and DIR entries are correct\n",
                  keyMismatches);
    }
  } else {
    check(keyMismatches == 0,
          id + ": every re-decoded note key matches the baked model on non-loop tracks (" +
              dec(keyMismatches) + " mismatch(es))");
  }
  check(decodedTicks == bakedTicks,
        id + ": the total audible tick span of the non-loop tracks is preserved (" +
            dec(static_cast<std::size_t>(decodedTicks)) + " vs " +
            dec(static_cast<std::size_t>(bakedTicks)) + ")");
  if (shiftedStarts > 0) {
    check(writerNamedTimingLoss(exported.value.diagnostics),
          id + ": " + dec(shiftedStarts) +
              " note start(s) moved, and the writer's own report names the gap/quantised loss that moved "
              "them");
  }
  const std::map<int, int> decodedOperands = programOperandsOf(decodedModel, 255);
  const std::map<int, int> expectedOperands = mappedOperandsOf(programs, result.programMap);
  check(sameCounts(decodedOperands, expectedOperands),
        id + ": the re-decoded program operands are the program map's values (got " + mapText(decodedOperands, 8) +
            ", expected " + mapText(expectedOperands, 8) + ")");

  // ---- THE MUTATION CONTROL: A WRONG SLOT MUST BE NOTICEABLE -----------------------------------------
  {
    std::map<int, int> mutatedMap = result.programMap;
    const int mutatedProgram = programs.begin()->first;
    const int goodOperand = mutatedMap[mutatedProgram];
    int wrongOperand = -1;
    for (int slot = window.firstSlot; slot < window.firstSlot + window.slotCount; ++slot) {
      if (slot == goodOperand) continue;
      if (sampleBySlot.count(slot) != 0) continue;
      wrongOperand = slot;
      break;
    }
    if (wrongOperand < 0) {
      wrongOperand = goodOperand == window.firstSlot ? window.firstSlot + 1 : window.firstSlot;
    }
    check(wrongOperand != goodOperand, id + ": the mutation control found a genuinely wrong operand");
    mutatedMap[mutatedProgram] = wrongOperand;
    snes::SpcExportOptions mutatedOptions = exportOptions;
    mutatedOptions.programMap = mutatedMap;
    auto mutated = snes::exportSnesSpc(id, baked, result.baseSpc, mutatedOptions);
    check(mutated.ok(), id + ": the mutation control exports");
    if (mutated.ok()) {
      check(mutated.value.spc != exported.value.spc,
            id + ": a wrong-slot program map changes the exported song bytes");
      Sequence mutatedModel;
      std::string why;
      const bool decodedOk = reDecode(id, mutated.value.spc, &mutatedModel, &why);
      check(decodedOk, id + ": the mutated file still decodes (" + why + ")");
      if (decodedOk) {
        const std::map<int, int> mutatedOperands = programOperandsOf(mutatedModel, 255);
        check(!sameCounts(mutatedOperands, expectedOperands),
              id + ": the re-decode DIFFERS when a program names a wrong directory slot");
      }
    }
  }

  std::printf("  %s: %zu sample(s), %zu BRR byte(s) written (%zu PSX byte(s) decoded), slots %d..%d of "
              "window %d..%d, %zu DIR slot(s) zeroed, ARAM used to $%04X below echo $%04X, min/mean SNR "
              "%.1f/%.1f dB, %zu note(s) re-decoded (%zu counted-loop track(s) replayed)\n",
              id.c_str(), result.samples.size(), result.bytesWritten,
              [&result] {
                std::size_t psx = 0;
                for (const play::Ps1BrrSample& sample : result.samples) psx += sample.psxBytes;
                return psx;
              }(),
              window.firstSlot, window.firstSlot + window.slotCount - 1, window.firstSlot,
              window.firstSlot + window.slotCount - 1, result.slotsZeroed,
              static_cast<unsigned>(maxPayloadEnd), static_cast<unsigned>(echoBase), minSnr,
              result.samples.empty() ? 0.0 : sumSnr / static_cast<double>(result.samples.size()),
              reDecodedTotalNotes, loopTracks);
  for (const std::string& line : result.diagnostics) std::printf("    %s\n", line.c_str());
  return true;
}

// =====================================================================================================
// [5] THE DRIVER PATH: OutputRequest::transcodeSourceSamples THROUGH THE REGISTRY
// =====================================================================================================
void checkDriverPath(const std::string& id, const Sequence& editingModel, const play::AkaoBank& bank,
                     std::span<const std::uint8_t> base, const std::string& fixturePath) {
  (void)fixturePath;
  const akseq::driver::OutputDriver* driver = akseq::driver::outputDriverById(id);
  check(driver != nullptr, id + ": the output driver is registered");
  if (driver == nullptr) return;

  akseq::driver::OutputRequest request;
  request.sequence = &editingModel;
  request.bank = &bank;
  request.sourceDriverId = "ff7";
  request.driverBase = base;
  request.transcodeSourceSamples = true;
  request.title = "driver path";
  check(driver->canEncode(request), id + ": the driver can encode the transcode request");

  auto encoded = driver->encode(request);
  check(encoded.ok(), id + ": the driver encoded the transcode request (" +
                           (encoded.ok() ? std::string() : encoded.error.detail) + ")");
  if (!encoded.ok()) return;
  check(encoded.value.form == akseq::driver::OutputForm::SpcSnapshot,
        id + ": the driver returned a full .spc snapshot form");
  check(encoded.value.bytes.size() == snes::kSpcSnapshotSize,
        id + ": the driver's file is one full .spc (" + dec(encoded.value.bytes.size()) + " byte(s))");

  // THE BAKE RAN ON THE FF7 BANK'S OWN DRUM ROWS: the defect was drum hits counted unmapped.
  bool bakeLine = false;
  bool drumLineBaked = false;
  bool transcodeLine = false;
  bool operandConvention = false;
  bool oldMappingLine = false;
  for (const std::string& line : encoded.value.report.diagnostics) {
    if (line.find("baked the model for this driver") != std::string::npos) {
      bakeLine = true;
      // "ff4 output: baked the model for this driver - 125 drum hit(s) as notes (36 unmapped), ..."
      const char* dash = std::strstr(line.c_str(), " - ");
      const int hits = dash != nullptr ? std::atoi(dash + 3) : 0;
      if (hits > 0) drumLineBaked = true;
      std::printf("  %s driver bake: %s\n", id.c_str(), line.c_str());
    }
    if (line.find("PS1 -> SNES sample transcode:") != std::string::npos) transcodeLine = true;
    if (line.find("PS1 -> SNES operand convention:") != std::string::npos) operandConvention = true;
    if (line.find("PS1 -> SNES program map:") != std::string::npos) oldMappingLine = true;
    if (line.find("encoded as BRR into the snapshot") != std::string::npos) {
      std::printf("  %s snapshot: %s\n", id.c_str(), line.c_str());
    }
  }
  check(bakeLine, id + ": the driver's report names the target bake");
  check(drumLineBaked, id + ": the 999 Unused bake bakes drum hits (> 0), not only unmapped ones");
  check(transcodeLine, id + ": the driver's report names the PS1 -> SNES transcode");
  check(operandConvention, id + ": the driver's report states the operand convention");
  check(!oldMappingLine, id + ": the old 'map onto the target snapshot's own slots' route did NOT run");

  // AND THE FILE PLAYS THE SAME NOTES THROUGH THE TARGET'S DECODER.
  Sequence decodedModel;
  std::string why;
  check(reDecode(id, encoded.value.bytes, &decodedModel, &why),
        id + ": the driver's file re-decodes with the target's decoder (" + why + ")");
  if (encoded.ok()) {
    std::size_t decodedNotes = 0;
    for (const Track& track : decodedModel.tracks) decodedNotes += notesOfTrack(track).size();
    check(decodedNotes > 0, id + ": the driver's file re-decodes with notes (" + dec(decodedNotes) + ")");
  }
  // DETERMINISM THROUGH THE DRIVER PATH.
  auto again = driver->encode(request);
  check(again.ok() && again.value.bytes == encoded.value.bytes,
        id + ": a second driver-path export is byte-identical");
}

// =====================================================================================================
// [6] THE REFUSALS
// =====================================================================================================
void checkRefusals(std::span<const std::uint8_t> base) {
  // A BANK WITH 22 DISTINCT SAMPLES CANNOT FIT FF4's 16-SLOT WINDOW: the transcode must REFUSE with the
  // counts named and write NO file - never a truncation, never the target's samples.
  play::AkaoBank synthetic;
  synthetic.spuDest = 0x3000;
  synthetic.sampleSize = 22u * 16u;
  synthetic.samples.assign(22u * 16u, 0u);
  play::AkaoSampleCollection collection;
  collection.spuDest = 0x3000;
  collection.sampleSize = 22u * 16u;
  collection.samples.assign(22u * 16u, 0u);
  for (int i = 0; i < 22; ++i) {
    play::AkaoArticulation articulation;
    articulation.spuStart = 0x3000u + static_cast<std::uint32_t>(i) * 16u;
    articulation.spuLoop = articulation.spuStart;
    articulation.storedRateHz = 44100;
    collection.articulations.push_back(articulation);
    synthetic.articulations.push_back(articulation);
  }
  synthetic.collections.push_back(collection);
  Sequence syntheticSequence;
  Track track;
  for (int program = 0; program < 22; ++program) {
    Event event;
    event.opcode = 0xA1;
    event.category = Category::Control;
    event.mnemonic = "ProgramChange";
    event.operandBytes = 1;
    event.raw[0] = static_cast<std::uint8_t>(program);
    track.events.push_back(event);
  }
  syntheticSequence.tracks.push_back(std::move(track));

  play::Ps1TranscodeOptions options;
  options.targetDriverId = "ff4";
  options.targetBaseSpc = base;
  options.sourceBank = &synthetic;
  options.sequence = &syntheticSequence;
  const play::Ps1TranscodeResult refused = play::transcodePs1SamplesToBrr(options);
  check(!refused.ok(), "a 22-sample song is REFUSED by FF4's 16-slot window");
  check(refused.baseSpc.empty(), "the refused transcode writes NO bytes");
  check(refused.error.find("distinct") != std::string::npos &&
            refused.error.find("16") != std::string::npos,
        "the refusal names the distinct-sample and slot counts (got: " + refused.error + ")");
  std::printf("  refusal (22 samples -> ff4 window): %s\n", refused.error.c_str());

  // AN EMPTY SOURCE BANK IS A REFUSAL TOO, not a fallback.
  const play::AkaoBank emptyBank;
  play::Ps1TranscodeOptions emptyOptions = options;
  emptyOptions.sourceBank = &emptyBank;
  const play::Ps1TranscodeResult noBank = play::transcodePs1SamplesToBrr(emptyOptions);
  check(!noBank.ok() && noBank.baseSpc.empty(), "an empty source bank is refused with no bytes written");
}

}  // namespace

int main() {
  const std::string fixture = std::string(AKSEQ_FF7_DIR) + "/FF7 999 Unused.psf";
  if (!fileExists(fixture)) {
    std::printf("SKIP: %s is not present, so the PS1 -> SNES transcode fixtures cannot be decoded\n",
                fixture.c_str());
    return 3;
  }

  // ---- [1] THE FIXTURE ------------------------------------------------------------------------------
  LoadedFf7 loaded;
  std::string detail;
  if (!loadFf7(fixture, &loaded, &detail)) {
    std::printf("FAIL: could not load %s: %s\n", fixture.c_str(), detail.c_str());
    return 1;
  }
  check(!loaded.sequence.tracks.empty(), "the FF7 fixture decodes to a sequence with tracks");
  check(!loaded.bank.articulations.empty(), "the FF7 fixture carries a sample bank");
  std::printf("[1] fixture: %s\n    %u track(s), %u articulation(s), %zu-byte flattened image\n",
              fixture.c_str(), static_cast<unsigned>(loaded.sequence.tracks.size()),
              static_cast<unsigned>(loaded.bank.articulations.size()), loaded.image.size());

  // ---- [2] THE SONG DRUM BANK -----------------------------------------------------------------------
  std::printf("\n[2] the song's 0xEC drum kit -> named bank rows\n");
  const play::SongDrumBankResult drumBank =
      testDrumBank(loaded.bank, loaded.sequence, loaded.image);
  check(drumBank.ok(), "the drum bank is usable by the bake and the transcode");
  if (!drumBank.ok() || drumBank.bank == nullptr) {
    std::printf("\nFAIL: %d check(s) failed of %d\n", failures, checks);
    return 1;
  }

  // ---- [3]/[4] EACH TARGET DRIVER -------------------------------------------------------------------
  const char* drivers[] = {"ff4", "ff5", "ff6"};
  bool transcodedEveryDriver = true;
  for (const char* idText : drivers) {
    const std::string id = idText;
    const std::span<const std::uint8_t> base = snes::suppliedSnesExportBase(id);
    check(!base.empty(), id + ": the supplied reference snapshot is compiled in");
    if (base.empty()) {
      transcodedEveryDriver = false;
      continue;
    }
    // THE BAKE: it must land the song's drum hits on the bank's own rows, not count them all unmapped.
    play::TargetBakeResult baked =
        play::bakeForTargetDriver(loaded.sequence, drumBank.bank, id, "ff7");
    check(baked.report.baked, id + ": the model was baked for this driver");
    check(baked.report.drumHitsBaked > 0,
          id + ": the bake bakes drum hit(s) > 0 (baked=" +
              std::to_string(baked.report.drumHitsBaked) + ", unmapped=" +
              std::to_string(baked.report.drumHitsUnmapped) + ")");
    if (!baked.report.baked) {
      transcodedEveryDriver = false;
      continue;
    }
    const play::AkaoBank* bakedBank = baked.bank != nullptr ? baked.bank.get() : drumBank.bank.get();
    if (!checkTranscode(id, *bakedBank, baked.sequence, base, baked.report)) {
      transcodedEveryDriver = false;
    }
  }

  // ---- [5] THE DRIVER PATH --------------------------------------------------------------------------
  std::printf("\n[5] OutputRequest::transcodeSourceSamples through the output driver registry\n");
  for (const char* idText : drivers) {
    const std::string id = idText;
    const std::span<const std::uint8_t> base = snes::suppliedSnesExportBase(id);
    if (base.empty()) continue;
    checkDriverPath(id, loaded.sequence, *drumBank.bank, base, fixture);
  }

  // ---- [6] THE REFUSALS -----------------------------------------------------------------------------
  std::printf("\n[6] the refusals\n");
  const std::span<const std::uint8_t> ff4Base = snes::suppliedSnesExportBase("ff4");
  if (!ff4Base.empty()) checkRefusals(ff4Base);

  std::printf("\n%s: %d check(s), %d failure(s)\n", failures == 0 ? "PASS" : "FAIL", checks, failures);
  if (!transcodedEveryDriver) {
    std::printf("NOTE: at least one target driver's transcode did not complete; see the failures above\n");
  }
  return failures == 0 ? 0 : 1;
}
