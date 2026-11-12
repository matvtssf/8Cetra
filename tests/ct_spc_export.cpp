// Akao Sequencer -- the `ct` OUTPUT driver gate (Chrono Trigger's AKAO SNES V4-CT, docs/94 §9).
//
// =============================================================================================
// WHAT THIS TEST IS FOR
// =============================================================================================
//
// The user's decision (2026-10-20) was to write Chrono Trigger music for CT's OWN unmodified driver rather
// than through FF6's, because CT's driver has effects FF6's cannot express (its pan effect, the `$F120`
// twelve-entry percussion kit, the resident PWM instrument, the `$1F00`/`$1F80` per-program tables). That
// rule is only checkable if the exported BYTES can be read back and compared with the model they were
// encoded from, so this gate is a round trip through the production entry points:
//
//     CTSNES/<song>.spc           --decodeFf6SpcToFf7 (V4-CT probe)-->  model R
//     R + the same snapshot as base --exportSnesSpc("ct", ...)------>  exported .spc
//     exported .spc               --decodeFf6SpcToFf7-------------->  model X
//
// and asserts:
//
//   1. X reproduces R: same tracks, same note/tie/rest tick+delta+key sequence, same percussion mode
//      (drum notes and $FB sections), same melodic program set, same tempo and loop state. This is the
//      `docs/84`/`docs/94` round-trip clause;
//   2. the exported file is still the SAME DRIVER AND SNAPSHOT: the container PC is redirected to CT's
//      own `$0C08` song-reload routine, only the V4 header ($2000..$2023) and the song region
//      ($2024..$2024+span) differ in ARAM, and the DSP block, driver image, sample directory, sample
//      bank and the `$1F00`/`$1F80`/`$F120` tables are byte-identical to the base;
//   3. the memory budget is REAL: the report names used/available bytes, `regionBytesUsed`/`Available`
//      carry them, and a song that does not fit is refused BY NAME with both counts (never truncated);
//   4. the wrong-variant base is refused by name (a `ct` export onto an FF6 snapshot) while the
//      long-standing `ff6` id keeps accepting either V4 base (docs/94 §6E);
//   5. `suppliedSnesExportBase("ct")` returns CT's own reference snapshot, so Export never has to ask
//      the user for a base; the `ct` output driver is registered, resolves as the target for a `ct`
//      source, and its `canEncode` refuses a CT CARTRIDGE song by name (that sample transplant is not
//      measured yet).
//
// FIXTURE-FREE sections use `suppliedSnesExportBase("ct")` (a committed reference image) and synthetic
// models; the same-game section needs `CTSNES/*.spc` and exits 3 (CTest SKIP) without them, the same
// convention every fixture-backed test here uses.
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iterator>
#include <map>
#include <set>
#include <span>
#include <string>
#include <vector>

#include "akseq/codec/akao/akao_seq.h"
#include "akseq/codec/snes/akao_snes_v4.h"
#include "akseq/codec/snes/akao_snes_v4_convert.h"
#include "akseq/codec/snes/ff6_spc_encode.h"
#include "akseq/codec/snes/snes_export_base.h"
#include "akseq/codec/snes/snes_spc.h"
#include "akseq/driver/registry.h"

namespace {

using akseq::codec::akao::Category;
using akseq::codec::akao::Event;
using akseq::codec::akao::Sequence;
using akseq::codec::akao::Track;
using akseq::codec::snes::Ff6Variant;
using akseq::codec::snes::SpcExportOptions;
using akseq::codec::snes::SpcExportResult;
using akseq::codec::snes::SpcSnapshot;

int g_checks = 0;
int g_failures = 0;
int g_skips = 0;

void Check(bool ok, const std::string& what) {
  ++g_checks;
  if (!ok) {
    ++g_failures;
    std::printf("  FAIL  %s\n", what.c_str());
  }
}

std::vector<std::uint8_t> readFile(const std::string& path) {
  std::ifstream in(path, std::ios::binary);
  if (!in) return {};
  return std::vector<std::uint8_t>((std::istreambuf_iterator<char>(in)),
                                   std::istreambuf_iterator<char>());
}

// THE CT ROUND-TRIP'S NOTE IDENTITY. `tick`/`deltaTime`/`key` are what the model's consumers read and what
// the encoder reconstructs; `opcode` is included because the whole track desynchronises if a note's length
// index or pitch class is even one byte out.
struct NoteKey {
  std::int32_t tick = 0;
  std::int32_t deltaTime = 0;
  std::int32_t key = -1;
  std::uint8_t opcode = 0;
  bool operator==(const NoteKey& other) const {
    return tick == other.tick && deltaTime == other.deltaTime && key == other.key &&
           opcode == other.opcode;
  }
};

std::vector<NoteKey> noteKeyList(const Track& track) {
  std::vector<NoteKey> out;
  for (const Event& e : track.events) {
    if (e.category != Category::Note && e.category != Category::Tie &&
        e.category != Category::Rest) {
      continue;
    }
    out.push_back(NoteKey{e.tick, e.deltaTime, e.key, e.opcode});
  }
  return out;
}

// THE PERCUSSION STATE the model carries: notes sounded while a kit program (64 + drum index, docs/94 §6B)
// is in force on their track, and the distinct kit indices those programs name. Playback hears these
// through the bank's kit rows; the exported file must make the DRIVER sound them through `$FB`/`$FC` +
// `$F120`, so this is the model-side invariant the round trip has to preserve.
struct PercussionScan {
  int drumNotes = 0;
  std::set<int> kitIndices;
  int sections = 0;
};

PercussionScan scanPercussion(const Sequence& sequence) {
  PercussionScan scan;
  for (const Track& track : sequence.tracks) {
    int program = -1;
    bool inPercussion = false;
    for (const Event& e : track.events) {
      if (e.opcode == 0xA1 && e.operandBytes >= 1) {
        program = e.raw[0];
        const bool nowPercussion =
            program >= akseq::codec::snes::kFf6CtPercussionProgramBase &&
            program < akseq::codec::snes::kFf6CtPercussionProgramBase + 12;
        if (nowPercussion && !inPercussion) ++scan.sections;
        inPercussion = nowPercussion;
      } else if (e.category == Category::Note && inPercussion) {
        ++scan.drumNotes;
        scan.kitIndices.insert(program - akseq::codec::snes::kFf6CtPercussionProgramBase);
      }
    }
  }
  return scan;
}

// The melodic programs the written stream names (kit rows excluded: they are not SRCN operands).
std::set<int> melodicPrograms(const Sequence& sequence) {
  std::set<int> programs;
  int current = -1;
  for (const Track& track : sequence.tracks) {
    current = -1;
    for (const Event& e : track.events) {
      if (e.opcode == 0xA1 && e.operandBytes >= 1) {
        current = e.raw[0];
        if (current < akseq::codec::snes::kFf6CtPercussionProgramBase) programs.insert(current);
      }
    }
  }
  return programs;
}

// The first `$E8` tempo period the model carries (the writer hoists it to the front of track 0).
std::uint16_t tempoPeriod(const Sequence& sequence) {
  for (const Track& track : sequence.tracks) {
    for (const Event& e : track.events) {
      if (e.opcode == 0xE8 && e.operandBytes >= 2) {
        return static_cast<std::uint16_t>(e.raw[0] | (e.raw[1] << 8));
      }
    }
  }
  return 0;
}

// SIMPLE SYNTHETIC EVENTS, so the fixture-free sections can build exactly the model they mean to encode.
Event noteEvent(std::int32_t tick, std::int32_t delta, std::int32_t key) {
  Event e;
  e.opcode = 0x00;
  e.category = Category::Note;
  e.tick = tick;
  e.deltaTime = delta;
  e.duration = delta - 2;
  e.key = key;
  return e;
}

Event programEvent(std::int32_t tick, std::uint8_t program) {
  Event e;
  e.opcode = 0xA1;
  e.category = Category::Control;
  e.tick = tick;
  e.operandBytes = 1;
  e.raw = {program};
  return e;
}

Event endEvent(std::int32_t tick) {
  Event e;
  e.opcode = 0xA0;
  e.category = Category::End;
  e.tick = tick;
  return e;
}

// A small two-track model: a melodic note run on track 0 (program 32, CT's first song slot) and a
// percussion run on track 1 (kit programs 64+index), which is exactly the shape the CT converter produces.
Sequence buildSyntheticModel(bool withPercussion) {
  Sequence sequence;
  sequence.tracks.resize(2);
  {
    Track& track = sequence.tracks[0];
    track.events.push_back(programEvent(0, 32));
    for (int i = 0; i < 8; ++i) {
      track.events.push_back(noteEvent(i * 48, 48, 60 + i));
    }
    track.events.push_back(endEvent(8 * 48));
  }
  {
    Track& track = sequence.tracks[1];
    if (withPercussion) {
      track.events.push_back(programEvent(0, 64));  // kit index 0
      track.events.push_back(noteEvent(0, 48, 60));
      track.events.push_back(programEvent(48, 66));  // kit index 2
      track.events.push_back(noteEvent(48, 48, 62));
      track.events.push_back(programEvent(96, 32));  // back to the melodic sample
      track.events.push_back(noteEvent(96, 48, 64));
    } else {
      track.events.push_back(programEvent(0, 33));
      track.events.push_back(noteEvent(0, 48, 55));
    }
    track.events.push_back(endEvent(192));
  }
  return sequence;
}

// A MODEL THAT CANNOT BE REPEAT-COMPRESSED. The writer folds a run of identical events into a `$E2`/`$E3`
// counted loop, so a PERIODIC synthetic song encodes to a few dozen bytes no matter how many notes it has and
// could never overrun the region. Gaps and keys come from a fixed xorshift sequence, so no two long blocks of
// events are equal: the encoded span grows with the note count while the test stays reproducible.
Sequence buildIncompressibleModel(int notes) {
  Sequence sequence;
  sequence.tracks.resize(1);
  Track& track = sequence.tracks[0];
  track.events.push_back(programEvent(0, 32));
  std::uint32_t state = 0x12345678u;
  const auto next = [&state]() {
    state ^= state << 13;
    state ^= state >> 17;
    state ^= state << 5;
    return state;
  };
  std::int32_t tick = 0;
  for (int i = 0; i < notes; ++i) {
    const std::int32_t delta = 1 + static_cast<std::int32_t>(next() % 192);
    const std::int32_t key = 48 + static_cast<std::int32_t>(next() % 24);
    track.events.push_back(noteEvent(tick, delta, key));
    tick += delta;
  }
  track.events.push_back(endEvent(tick));
  return sequence;
}

// Count the bytes in an exported track region. The region is `[0x2024, 0x2024 + span)`; a `$FB` inside it
// is the driver's PercussionOn only if it is not a note byte or another command's operand -- but note bytes
// live in `$00..$C3`, operand bytes can be anything, and the writer's own report is the precise account.
// This counts raw occurrences as a PRESENCE proof and the report supplies the exact section count.
int countByteInRange(std::span<const std::uint8_t> aram, std::uint32_t begin, std::uint32_t end,
                     std::uint8_t byte) {
  int count = 0;
  for (std::uint32_t at = begin; at < end && at < aram.size(); ++at) {
    if (aram[at] == byte) ++count;
  }
  return count;
}

// WHAT DIFFERS between the exported ARAM and the base, in the only places the writer may touch.
struct DiffReport {
  std::vector<std::uint32_t> outsideAllowed;
  std::uint32_t headerDiffs = 0;
  std::uint32_t regionDiffs = 0;
  std::uint32_t lowestOutside = 0;
};

DiffReport diffAgainstBase(std::span<const std::uint8_t> baseAram, std::span<const std::uint8_t> outAram,
                           std::uint32_t header, std::uint32_t region, std::uint32_t span) {
  DiffReport report;
  for (std::uint32_t at = 0; at < outAram.size(); ++at) {
    if (baseAram[at] == outAram[at]) continue;
    const bool inHeader = at >= header && at < header + 0x24;
    const bool inRegion = at >= region && at < region + span;
    if (inHeader) {
      ++report.headerDiffs;
    } else if (inRegion) {
      ++report.regionDiffs;
    } else {
      report.outsideAllowed.push_back(at);
      if (report.lowestOutside == 0) report.lowestOutside = at;
    }
  }
  return report;
}

// The full model comparison the round trip asserts. Returns the failures as named lines (empty = equal).
struct ModelMismatch {
  std::string line;
};

std::vector<std::string> compareModels(const Sequence& source, const Sequence& redecoded) {
  std::vector<std::string> failures;
  if (source.tracks.size() != redecoded.tracks.size()) {
    failures.push_back("track count " + std::to_string(source.tracks.size()) + " -> " +
                       std::to_string(redecoded.tracks.size()));
    return failures;
  }
  // A CT CONTINUATION TRACK CANNOT ROUND-TRIP ITS LOOP, BY CONSTRUCTION (docs/175 WP-H). A song decoded with
  // `Ff6DecodeOptions::ctContinuation` carries the game's ending after its in-stream `0xCA`, and a standalone
  // `.spc` has no game CPU to take the `$FA` exit, so the exporter writes the body once and the coda linearly
  // (no `$F6` back-edge, no loop). The loop state is therefore EXPECTED to differ for exactly those tracks;
  // every other difference still fails.
  const auto isContinuationTrack = [](const akseq::codec::akao::Track& track) {
    bool sawForeverClose = false;
    for (const auto& event : track.events) {
      if (sawForeverClose) return true;  // an event AFTER the loop close = the coda
      if (event.offset == track.loopEnd && event.opcode == 0xCA) sawForeverClose = true;
    }
    return false;
  };
  for (std::size_t t = 0; t < source.tracks.size(); ++t) {
    const std::vector<NoteKey> a = noteKeyList(source.tracks[t]);
    const std::vector<NoteKey> b = noteKeyList(redecoded.tracks[t]);
    if (a.size() != b.size()) {
      failures.push_back("track " + std::to_string(t) + " note/rest/tie count " +
                         std::to_string(a.size()) + " -> " + std::to_string(b.size()));
      continue;
    }
    for (std::size_t i = 0; i < a.size(); ++i) {
      if (!(a[i] == b[i])) {
        failures.push_back("track " + std::to_string(t) + " event " + std::to_string(i) + ": tick " +
                           std::to_string(a[i].tick) + "/" + std::to_string(b[i].tick) + " delta " +
                           std::to_string(a[i].deltaTime) + "/" + std::to_string(b[i].deltaTime) +
                           " key " + std::to_string(a[i].key) + "/" + std::to_string(b[i].key));
        break;
      }
    }
    if (source.tracks[t].endTick != redecoded.tracks[t].endTick) {
      failures.push_back("track " + std::to_string(t) + " endTick " +
                         std::to_string(source.tracks[t].endTick) + " -> " +
                         std::to_string(redecoded.tracks[t].endTick));
    }
    const bool loopStateExpected = source.tracks[t].loops == redecoded.tracks[t].loops ||
                                   (source.tracks[t].loops && !redecoded.tracks[t].loops &&
                                    isContinuationTrack(source.tracks[t]));
    if (!loopStateExpected) {
      failures.push_back("track " + std::to_string(t) + " loop state differs");
    }
  }
  const PercussionScan sourcePerc = scanPercussion(source);
  const PercussionScan outPerc = scanPercussion(redecoded);
  if (sourcePerc.drumNotes != outPerc.drumNotes) {
    failures.push_back("drum note count " + std::to_string(sourcePerc.drumNotes) + " -> " +
                       std::to_string(outPerc.drumNotes));
  }
  if (sourcePerc.kitIndices != outPerc.kitIndices) {
    failures.push_back("percussion kit indices differ");
  }
  if (melodicPrograms(source) != melodicPrograms(redecoded)) {
    failures.push_back("melodic program set differs");
  }
  if (tempoPeriod(source) != tempoPeriod(redecoded)) {
    failures.push_back("tempo period " + std::to_string(tempoPeriod(source)) + " -> " +
                       std::to_string(tempoPeriod(redecoded)));
  }
  return failures;
}

std::string joinFailures(const std::vector<std::string>& failures) {
  std::string out;
  for (const std::string& line : failures) {
    if (!out.empty()) out += "; ";
    out += line;
  }
  return out;
}

// Decode a snapshot's bytes through the V4-CT reader, for the round-trip compare.
akseq::base::Result<Sequence> decodeSnapshot(std::span<const std::uint8_t> bytes) {
  auto parsed = SpcSnapshot::fromBytes(bytes);
  if (!parsed.ok()) return {Sequence{}, parsed.error};
  return akseq::codec::snes::decodeFf6SpcToFf7(parsed.value);
}

// Export through the production driver entry point, so the registry/dispatch is exercised rather than a
// direct call: the export dialog calls exactly this.
struct ExportOutcome {
  akseq::base::Result<akseq::driver::OutputResult> result;
  std::string driverId;
};

ExportOutcome exportViaDriver(const Sequence& model, std::span<const std::uint8_t> baseBytes,
                              std::string_view driverId, std::string title) {
  ExportOutcome outcome;
  outcome.driverId = std::string(driverId);
  const akseq::driver::OutputDriver* driver = akseq::driver::outputDriverById(driverId);
  if (driver == nullptr) {
    outcome.result = {akseq::driver::OutputResult{},
                      akseq::base::Error{akseq::base::Code::UnsupportedValue,
                                         "the '" + std::string(driverId) + "' output driver is not registered"}};
    return outcome;
  }
  akseq::driver::OutputRequest request;
  request.sequence = &model;
  request.driverBase = baseBytes;
  request.title = std::move(title);
  request.sourceDriverId = std::string(driverId);
  outcome.result = driver->encode(request);
  return outcome;
}

bool containsLine(const std::vector<std::string>& lines, const std::string& needle) {
  for (const std::string& line : lines) {
    if (line.find(needle) != std::string::npos) return true;
  }
  return false;
}

bool hasLine(const SpcExportResult& value, const std::string& needle) {
  return containsLine(value.diagnostics, needle);
}

}  // namespace

int main() {
  namespace snes = akseq::codec::snes;
  std::printf("ct_spc_export: the `ct` (Chrono Trigger V4-CT) output driver gate\n");

  // ---------------------------------------------------------------------------------------------
  // 1. THE SUPPLIED BASE AND THE REGISTRY RULE (fixture-free)
  // ---------------------------------------------------------------------------------------------
  std::printf("== 1. supplied CT base + registry resolution ==\n");
  const std::span<const std::uint8_t> ctBase = snes::suppliedSnesExportBase("ct");
  Check(ctBase.size() == snes::kSpcSnapshotSize,
        "suppliedSnesExportBase(\"ct\") returns one complete .spc image (" +
            std::to_string(ctBase.size()) + " byte(s))");
  Check(snes::suppliedSnesExportBase("ff7").empty() && snes::suppliedSnesExportBase("ff8").empty() &&
            snes::suppliedSnesExportBase("ff9").empty() &&
            snes::suppliedSnesExportBase("no-such-driver").empty(),
        "only the SPC-writing drivers supply a base ('ct' is one of them)");
  const auto ctBaseParsed = SpcSnapshot::fromBytes(ctBase);
  Check(ctBaseParsed.ok(), "the supplied CT base parses as a snapshot");
  snes::Ff6AramProbe ctBaseProbe;
  if (ctBaseParsed.ok()) {
    ctBaseProbe = snes::probeFf6SpcAram(ctBaseParsed.value.aram());
    Check(ctBaseProbe.isFf6 && ctBaseProbe.variant == Ff6Variant::ChronoTrigger,
          "the supplied base probes as Chrono Trigger's V4-CT driver: " + ctBaseProbe.reason);
    Check(ctBaseProbe.trackRegionAram == 0x2024,
          "the supplied base's song region is the V4-CT $2024 (got $" +
              std::to_string(ctBaseProbe.trackRegionAram) + ")");
    const std::uint16_t capacity = snes::ff6SpcSongRegionCapacity(ctBaseParsed.value, ctBaseProbe);
    Check(capacity > 0, "the supplied CT base reports a usable song-region capacity (" +
                            std::to_string(capacity) + " byte(s))");
    Check(ctBaseProbe.adsrTableAram == 0x1F80 && ctBaseProbe.tuningTableAram == 0x1F00,
          "the base's instrument loader names CT's $1F00 tuning page and $1F80 envelope page");
  }
  // THE REGISTRY RULE (docs/86 §2 + docs/94 §9): a source id resolves to its own writer; a CT source
  // resolves to `ct`, an FF6 source keeps `ff6`, and the fallback/lower targets are untouched.
  Check(snes::suppliedSnesExportBase("ct").data() == ctBase.data(),
        "the supplied base is a stable committed image (same bytes every call)");
  {
    const akseq::driver::OutputDriver* ct = akseq::driver::outputDriverById("ct");
    Check(ct != nullptr && ct->wantsDriverBase() && ct->allocation() ==
              akseq::config::ChannelAllocation::OneToOne,
          "the ct output driver is registered, needs a driver base and uses the S-DSP's 1:1 allocation");
    const akseq::driver::OutputDriver* resolved = akseq::driver::outputTargetForSource("ct");
    Check(resolved != nullptr && std::string_view(resolved->id()) == "ct",
          "a 'ct' source targets the ct writer");
    const akseq::driver::OutputDriver* ff6Target = akseq::driver::outputTargetForSource("ff6");
    Check(ff6Target != nullptr && std::string_view(ff6Target->id()) == "ff6",
          "an FF6 source keeps targeting FF6's own writer (unchanged)");
    const akseq::driver::OutputDriver* ff7Target = akseq::driver::outputTargetForSource("ff7");
    Check(ff7Target != nullptr && std::string_view(ff7Target->id()) == "ff7",
          "FF7 keeps targeting ff7 (unchanged)");
    // CT CARTRIDGE SONGS ARE REFUSED BY NAME: their samples are the cartridge's and the supplied CT base
    // is another song's capture; the V4-CT sample window for that transplant is not measured. Writing it
    // anyway would silently play the base song's samples, which is the §9 rule against substitution.
    Sequence cartridgeModel = buildSyntheticModel(false);
    akseq::driver::OutputRequest cartridgeRequest;
    cartridgeRequest.sequence = &cartridgeModel;
    cartridgeRequest.driverBase = ctBase;
    cartridgeRequest.sourceDriverId = "ct";
    cartridgeRequest.sourceSampleKind = "rom";
    static const std::vector<std::uint8_t> kFakeRom(0x100000, 0);
    cartridgeRequest.sourceSampleImage = kFakeRom;
    Check(!ct->canEncode(cartridgeRequest),
          "canEncode refuses a CT song whose samples come from the CARTRIDGE (transplant not measured)");
    auto refused = ct->encode(cartridgeRequest);
    Check(!refused.ok() && refused.error.detail.find("CARTRIDGE") != std::string::npos &&
              refused.error.detail.find("snapshot") != std::string::npos,
          "the refusal NAMES the reason (cartridge sample transplant) and the route that works: " +
              refused.error.detail);
  }

  // ---------------------------------------------------------------------------------------------
  // 2. A SYNTHETIC MODEL EXPORTS INTO THE SUPPLIED CT BASE (fixture-free, same-game shape)
  // ---------------------------------------------------------------------------------------------
  std::printf("== 2. synthetic model -> supplied CT base -> re-decode ==\n");
  {
    const Sequence model = buildSyntheticModel(/*withPercussion=*/true);
    ExportOutcome outcome = exportViaDriver(model, ctBase, "ct", "ct gate synthetic");
    Check(outcome.result.ok(), "a model exports through the registered ct driver into the supplied base: " +
                                   (outcome.result.ok() ? std::string("ok")
                                                        : outcome.result.error.detail));
    if (outcome.result.ok()) {
      const akseq::driver::OutputResult& result = outcome.result.value;
      Check(result.form == akseq::driver::OutputForm::SpcSnapshot,
            "the output form is a complete .spc snapshot");
      Check(containsLine(result.report.diagnostics, "drum note(s) written inside") &&
                containsLine(result.report.diagnostics, "$FB/$FC percussion"),
            "the driver report names the $FB/$FC percussion sections it wrote");
      Check(containsLine(result.report.diagnostics, "CT per-program tables kept from the base"),
            "the driver report names the $1F00/$1F80 tables the file runs on");
      Check(containsLine(result.report.diagnostics, "SUPPLIED CT reference snapshot"),
            "a base that is the supplied reference (another song) is named as such");
      const auto parsed = SpcSnapshot::fromBytes(result.bytes);
      Check(parsed.ok(), "the exported bytes parse as a snapshot");
      if (parsed.ok()) {
        const snes::Ff6AramProbe outProbe = snes::probeFf6SpcAram(parsed.value.aram());
        Check(outProbe.isFf6 && outProbe.variant == Ff6Variant::ChronoTrigger,
              "the exported file is still a V4-CT snapshot");
        Check(parsed.value.pc() == 0x0C08,
              "the container PC is redirected to CT's own $0C08 song-reload routine (got $" +
                  std::to_string(parsed.value.pc()) + ")");
        Check(outProbe.driverAramBase == ctBaseProbe.driverAramBase,
              "the driver image is the base's (same ARAM base)");
        const auto decode = decodeSnapshot(result.bytes);
        Check(decode.ok(), "the exported file re-decodes: " +
                               (decode.ok() ? std::string("ok") : decode.error.detail));
        if (decode.ok()) {
          const PercussionScan perc = scanPercussion(decode.value);
          Check(perc.drumNotes == 2 && perc.kitIndices.count(0) != 0 && perc.kitIndices.count(2) != 0,
                "the two kit notes re-decode as percussion on kit indices 0 and 2 (got " +
                    std::to_string(perc.drumNotes) + " drum note(s))");
          Check(perc.sections == 1, "the exported stream opened exactly one $FB section (got " +
                                        std::to_string(perc.sections) + ")");
          Check(melodicPrograms(decode.value) == std::set<int>({32}),
                "the melodic program re-decodes unchanged");
        }
      }
    }
    // THE DETAILED ENCODER RESULT, for the budget and the byte-diff bound. Same model, same base, through
    // the one dispatch the driver calls, so the two views cannot disagree.
    auto detailed = snes::exportSnesSpc("ct", model, ctBase, SpcExportOptions{});
    Check(detailed.ok(), "the encoder entry point agrees: " +
                             (detailed.ok() ? std::string("ok") : detailed.error.detail));
    if (detailed.ok()) {
      const SpcExportResult& value = detailed.value;
      Check(value.regionBytesUsed > 0 && value.regionBytesAvailable > 0 &&
                value.regionBytesUsed <= value.regionBytesAvailable,
            "the result carries a real budget: used " + std::to_string(value.regionBytesUsed) + " of " +
                std::to_string(value.regionBytesAvailable) + " byte(s)");
      Check(hasLine(value, "used ") && hasLine(value, " available byte(s)"),
            "the report prints the used/available byte counts");
      // THE TABLES AND THE DRIVER IMAGE ARE THE BASE'S, BYTE FOR BYTE. The song region is the only ARAM
      // the writer replaced (plus the V4 header); the supplied-base note above is the honest limit for
      // per-song table VALUES, not a licence to rewrite them.
      const auto parsed = SpcSnapshot::fromBytes(value.spc);
      if (parsed.ok() && ctBaseParsed.ok()) {
        const auto baseSpan = ctBaseParsed.value.aram();
        const auto outSpan = parsed.value.aram();
        std::uint32_t outside = 0;
        for (std::uint32_t at = 0; at < 0x10000; ++at) {
          const bool header = at >= 0x2000 && at < 0x2024;
          const bool region =
              at >= 0x2024 && at < 0x2024 + static_cast<std::uint32_t>(value.regionBytesUsed);
          if (!header && !region && baseSpan[at] != outSpan[at]) ++outside;
        }
        Check(outside == 0, "only the V4 header and the song region differ in ARAM (" +
                                std::to_string(outside) + " byte(s) outside)");
        Check(std::equal(ctBaseParsed.value.dsp().begin(), ctBaseParsed.value.dsp().end(),
                         parsed.value.dsp().begin()),
              "the S-DSP block is byte-identical to the base (no echo state in this model)");
      }
    }
  }

  // ---------------------------------------------------------------------------------------------
  // 3. THE WRONG-VARIANT REFUSAL AND THE FF6 COMPATIBILITY RULE (fixture-free)
  // ---------------------------------------------------------------------------------------------
  std::printf("== 3. wrong-variant base refused; ff6 keeps accepting either V4 base ==\n");
  {
    const std::span<const std::uint8_t> ff6Base = snes::suppliedSnesExportBase("ff6");
    Check(ff6Base.size() == snes::kSpcSnapshotSize, "the FF6 supplied base is available for the control");
    const auto ff6Parsed = SpcSnapshot::fromBytes(ff6Base);
    Check(ff6Parsed.ok() && snes::probeFf6SpcAram(ff6Parsed.value.aram()).variant ==
                                Ff6Variant::FinalFantasy6,
          "the control base really is FF6's V4 driver");
    const Sequence model = buildSyntheticModel(false);
    // THROUGH THE PRODUCTION DISPATCH: `exportSnesSpc("ct", ...)` sets the variant requirement itself.
    auto misplaced = snes::exportSnesSpc("ct", model, ff6Base, SpcExportOptions{});
    Check(!misplaced.ok(), "a ct export onto an FF6 base is REFUSED");
    Check(!misplaced.ok() && misplaced.error.detail.find("Chrono Trigger") != std::string::npos &&
              misplaced.error.detail.find("no bytes were written") != std::string::npos,
          "the refusal names the CT requirement and says nothing was written: " +
              (misplaced.ok() ? std::string("(exported)") : misplaced.error.detail));
    // THE LONG-STANDING ff6 ROUTE IS UNCHANGED: writing a CT snapshot through the ff6 id was the
    // documented way to reach CT's driver before `ct` existed (docs/94 §6E), and the variant guard must
    // not break it. (The model is synthetic, but the point is the BASE is accepted.)
    auto compatibility = snes::exportSnesSpc("ff6", model, ctBase, SpcExportOptions{});
    Check(compatibility.ok(),
          "the ff6 id still accepts a CT base (docs/94 §6E compatibility): " +
              (compatibility.ok() ? std::string("ok") : compatibility.error.detail));
  }

  // ---------------------------------------------------------------------------------------------
  // 4. THE MEMORY BUDGET REFUSES BY NAME (fixture-free)
  // ---------------------------------------------------------------------------------------------
  std::printf("== 4. memory budget: used/available, refusal by name ==\n");
  {
    const std::uint16_t capacity =
        ctBaseParsed.ok() ? snes::ff6SpcSongRegionCapacity(ctBaseParsed.value, ctBaseProbe) : 0;
    // A song whose region cannot fit. The model must be INCOMPRESSIBLE as well as long, or the writer's
    // counted-loop re-compression would fold it into a handful of bytes and the export would rightly fit.
    const Sequence oversized = buildIncompressibleModel(static_cast<int>(capacity) + 2000);
    ExportOutcome driverRefusal = exportViaDriver(oversized, ctBase, "ct", "too big");
    Check(!driverRefusal.result.ok(),
          "the registered driver REFUSES a song larger than the base's song region");
    auto refused = snes::exportSnesSpc("ct", oversized, ctBase, SpcExportOptions{});
    Check(!refused.ok(), "a song larger than the base's song region is REFUSED");
    if (!refused.ok()) {
      Check(refused.error.code == akseq::base::Code::EventLimit,
            "the refusal is EventLimit (a capacity problem, not a corrupt model)");
      Check(refused.error.detail.find("Nothing was written") != std::string::npos &&
                refused.error.detail.find(std::to_string(capacity)) != std::string::npos,
            "the refusal names BOTH byte counts and states nothing was written: " +
                refused.error.detail);
    }
    // CONTROL: a song inside the budget exports, so the refusal above is about size and not a broken path.
    Sequence fits;
    fits.tracks.resize(1);
    Track& fitTrack = fits.tracks[0];
    fitTrack.events.push_back(programEvent(0, 32));
    for (int i = 0; i < 16; ++i) fitTrack.events.push_back(noteEvent(i * 48, 48, 60));
    fitTrack.events.push_back(endEvent(16 * 48));
    auto accepted = snes::exportSnesSpc("ct", fits, ctBase, SpcExportOptions{});
    Check(accepted.ok() && accepted.value.regionBytesUsed < capacity,
          "the control song inside the budget exports (" +
              std::to_string(accepted.ok() ? accepted.value.regionBytesUsed : 0) + " byte(s) used of " +
              std::to_string(capacity) + ")");
  }

  // ---------------------------------------------------------------------------------------------
  // 5. THE SAME-GAME ROUND TRIP ON REAL CT SNAPSHOTS (fixture-gated)
  // ---------------------------------------------------------------------------------------------
  std::printf("== 5. same-game CT .spc -> ct -> re-decode ==\n");
  {
    struct Case {
      const char* file;
      const char* label;
      bool hasPercussion;
      // A SONG WHOSE OWN REGION IS ONE COMMAND-CLASS TOO SMALL. MEASURED: writing `201 Ruined World`'s six
      // `$CD` pan commands (instead of dropping them) needs 299 of the base's 282 bytes, so the writer
      // refuses it BY NAME -- the user's memory rule, never a truncation. The pan round trip is proved on
      // the supplied CT base in tests/ct_snes.cpp section T; here the named refusal is the expected,
      // checked outcome.
      bool mayRefuseForRegion = false;
    };
    // One with drums and PWM (102), one with four $E1 sites and a mid-song tempo (104), one whose slot
    // table carries real per-program envelopes (201), and one of the corpus's longest captures. Every
    // fixture is measured: a song whose re-encoded stream does not fit its own snapshot region is REFUSED
    // by name (the next section proves that on 304) and cannot be a round-trip case.
    const Case cases[] = {
        {"102 Chrono Trigger.spc", "102 Chrono Trigger", true},
        {"104 Peaceful Days.spc", "104 Peaceful Days", false},
        {"201 Ruined World.spc", "201 Ruined World", false, true},
        {"120 Fanfare 1.spc", "120 Fanfare 1", false},
    };
    bool anyFixture = false;
    for (const Case& testCase : cases) {
      const std::string path = std::string(AKSEQ_CTSNES_DIR) + "/" + testCase.file;
      std::vector<std::uint8_t> bytes = readFile(path);
      if (bytes.empty()) {
        ++g_skips;
        std::printf("  SKIP  %s not present\n", path.c_str());
        continue;
      }
      anyFixture = true;
      const auto parsedBase = SpcSnapshot::fromBytes(bytes);
      Check(parsedBase.ok() && snes::probeFf6SpcAram(parsedBase.value.aram()).isFf6 &&
                snes::probeFf6SpcAram(parsedBase.value.aram()).variant == Ff6Variant::ChronoTrigger,
            std::string(testCase.label) + ": the fixture is a V4-CT snapshot");
      if (!parsedBase.ok()) continue;
      const auto sourceModel = snes::decodeFf6SpcToFf7(parsedBase.value);
      Check(sourceModel.ok(), std::string(testCase.label) + ": the snapshot decodes: " +
                                 (sourceModel.ok() ? std::string("ok") : sourceModel.error.detail));
      if (!sourceModel.ok()) continue;
      const PercussionScan sourcePerc = scanPercussion(sourceModel.value);
      if (testCase.hasPercussion) {
        Check(sourcePerc.drumNotes > 0,
              std::string(testCase.label) + ": the fixture really sounds the percussion kit (" +
                  std::to_string(sourcePerc.drumNotes) + " drum note(s))");
      }
      // SAME-GAME EXPORT: the loaded snapshot IS the driver base, exactly what the shell passes.
      auto outcome = snes::exportSnesSpc("ct", sourceModel.value, bytes, SpcExportOptions{});
      if (!outcome.ok() && testCase.mayRefuseForRegion) {
        // THE NAMED MEMORY REFUSAL IS THE EXPECTED OUTCOME for a song whose own region cannot hold the now
        // written pan commands; it must name both counts and write nothing.
        const std::string detail = outcome.error.detail;
        Check(detail.find("byte(s) of track region") != std::string::npos &&
                  detail.find("Nothing was written") != std::string::npos,
              std::string(testCase.label) +
                  ": refused BY NAME because its own region cannot hold the written pan commands, with "
                  "both byte counts and no truncation: " +
                  detail);
        continue;
      }
      Check(outcome.ok(), std::string(testCase.label) + ": exports through the ct driver: " +
                              (outcome.ok() ? std::string("ok") : outcome.error.detail));
      if (!outcome.ok()) continue;
      const SpcExportResult& result = outcome.value;
      const auto outParsed = SpcSnapshot::fromBytes(result.spc);
      Check(outParsed.ok(), std::string(testCase.label) + ": the exported bytes parse");
      if (!outParsed.ok()) continue;
      const auto outProbe = snes::probeFf6SpcAram(outParsed.value.aram());
      Check(outProbe.isFf6 && outProbe.variant == Ff6Variant::ChronoTrigger,
            std::string(testCase.label) + ": the file still probes as V4-CT");
      Check(outParsed.value.pc() == 0x0C08,
            std::string(testCase.label) + ": PC enters the CT song-reload routine at $0C08 (got $" +
                std::to_string(outParsed.value.pc()) + ")");
      Check(result.regionBytesUsed > 0 && result.regionBytesUsed <= result.regionBytesAvailable,
            std::string(testCase.label) + ": used " + std::to_string(result.regionBytesUsed) + " of " +
                std::to_string(result.regionBytesAvailable) + " available byte(s)");
      Check(hasLine(result, "used ") && hasLine(result, " available byte(s)"),
            std::string(testCase.label) + ": the report prints used/available");
      Check(hasLine(result, "CT per-program tables kept from the base"),
            std::string(testCase.label) + ": the report names the CT tables kept from the base");
      Check(!hasLine(result, "SUPPLIED CT reference snapshot"),
            std::string(testCase.label) +
                ": the loaded snapshot is the base (not the supplied reference), and the report says so");
      // THE BYTE-DIFF BOUND: only the V4 header ($2000..$2023) and the song region may differ in ARAM.
      const std::uint32_t span = static_cast<std::uint32_t>(result.regionBytesUsed);
      const DiffReport diff =
          diffAgainstBase(parsedBase.value.aram(), outParsed.value.aram(), 0x2000, 0x2024, span);
      Check(diff.outsideAllowed.empty(),
            std::string(testCase.label) + ": only the header + song region differ in ARAM (" +
                std::to_string(diff.outsideAllowed.size()) + " byte(s) outside, first $" +
                std::to_string(diff.lowestOutside ? diff.lowestOutside : 0) + ")");
      Check(diff.headerDiffs > 0, std::string(testCase.label) + ": the V4 header was rewritten");
      // DRIVER IMAGE / SAMPLE BANK / TABLES: byte-identical. The same-song base is the oracle for all of
      // them, including $1F00/$1F80/$F120 -- this is the "carried through when the source is CT" clause.
      const auto baseAram = parsedBase.value.aram();
      const auto outAram = outParsed.value.aram();
      bool driverImageEqual = true;
      for (std::uint32_t at = 0x0200; at < 0x1E00; ++at) {
        if (baseAram[at] != outAram[at]) driverImageEqual = false;
      }
      Check(driverImageEqual, std::string(testCase.label) + ": the driver image is byte-identical");
      bool tablesEqual = true;
      for (std::uint32_t at = 0x1F00; at < 0x1FC0; ++at) {  // $1F00 tuning page + $1F80 envelope page
        if (baseAram[at] != outAram[at]) tablesEqual = false;
      }
      Check(tablesEqual, std::string(testCase.label) + ": $1F00/$1F80 tables are byte-identical");
      bool kitEqual = true;
      for (std::uint32_t at = 0xF120; at < 0xF120 + 36; ++at) {
        if (baseAram[at] != outAram[at]) kitEqual = false;
      }
      Check(kitEqual, std::string(testCase.label) + ": the $F120 percussion kit is byte-identical");
      // THE DSP BLOCK: a snapshot-derived echo state is written back to the same values the base holds,
      // so the registers are identical (and a CT song's echo is therefore preserved, not re-invented).
      Check(std::equal(parsedBase.value.dsp().begin(), parsedBase.value.dsp().end(),
                       outParsed.value.dsp().begin()),
            std::string(testCase.label) + ": the S-DSP registers are byte-identical to the base");
      // THE ROUND TRIP: the re-decoded model equals the source.
      const auto redecoded = snes::decodeFf6SpcToFf7(outParsed.value);
      Check(redecoded.ok(), std::string(testCase.label) + ": the exported file re-decodes: " +
                                    (redecoded.ok() ? std::string("ok") : redecoded.error.detail));
      if (redecoded.ok()) {
        const std::vector<std::string> failures = compareModels(sourceModel.value, redecoded.value);
        Check(failures.empty(), std::string(testCase.label) +
                                    ": the re-decoded model equals the source model (" +
                                    (failures.empty() ? std::string("equal")
                                                      : joinFailures(failures)) +
                                    ")");
        if (testCase.hasPercussion) {
          const PercussionScan outPerc = scanPercussion(redecoded.value);
          Check(outPerc.drumNotes == sourcePerc.drumNotes && outPerc.sections == sourcePerc.sections,
                std::string(testCase.label) + ": the " + std::to_string(sourcePerc.drumNotes) +
                    " kit note(s) in " + std::to_string(sourcePerc.sections) +
                    " section(s) survive as percussion (" + std::to_string(outPerc.drumNotes) + "/" +
                    std::to_string(outPerc.sections) + ")");
          // THE WRITER'S OWN REPORT AGREES with the model, and the region really contains $FB bytes.
          Check(hasLine(result, "drum note(s) written inside"),
                std::string(testCase.label) + ": the report names the percussion sections written");
          const int fbCount =
              countByteInRange(outParsed.value.aram(), 0x2024, 0x2024 + span, 0xFB);
          Check(fbCount >= 1, std::string(testCase.label) +
                                  ": the written region contains $FB PercussionOn (" +
                                  std::to_string(fbCount) + " occurrence(s))");
        }
      }
    }
    if (!anyFixture) {
      std::printf("ct_spc_export: SKIP - no CTSNES/*.spc fixture (exit 3)\n");
      return 3;
    }
    // THE MEMORY REFUSAL ON A REAL SONG. `304 Corridors of Time`'s re-encoded stream is larger than its own
    // snapshot's region (the model's pass structure expands the stream; measured here rather than assumed),
    // so this is the user's memory constraint met by a named refusal instead of a silently truncated file.
    {
      const std::string path = std::string(AKSEQ_CTSNES_DIR) + "/304 Corridors of Time.spc";
      std::vector<std::uint8_t> bytes = readFile(path);
      if (bytes.empty()) {
        ++g_skips;
        std::printf("  SKIP  %s not present\n", path.c_str());
      } else {
        const auto parsed = SpcSnapshot::fromBytes(bytes);
        const auto model = parsed.ok() ? snes::decodeFf6SpcToFf7(parsed.value) : akseq::base::Result<Sequence>{};
        if (parsed.ok() && model.ok()) {
          auto refused = snes::exportSnesSpc("ct", model.value, bytes, SpcExportOptions{});
          Check(!refused.ok() && refused.error.code == akseq::base::Code::EventLimit,
                "304 Corridors of Time is REFUSED by the memory budget, not truncated: " +
                    (refused.ok() ? std::string("(exported)") : refused.error.detail));
          Check(!refused.ok() && refused.error.detail.find("byte(s) available") != std::string::npos &&
                    refused.error.detail.find("Nothing was written") != std::string::npos,
                "the real-song refusal names used/available and states nothing was written");
        } else {
          ++g_skips;
          std::printf("  SKIP  %s could not be decoded for the refusal case\n", path.c_str());
        }
      }
    }
  }

  std::printf("ct_spc_export: %d check(s), %d failure(s), %d skipped fixture(s)\n", g_checks,
              g_failures, g_skips);
  return g_failures == 0 ? 0 : 1;
}
