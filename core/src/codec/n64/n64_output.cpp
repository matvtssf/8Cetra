// Akao Sequencer — N64 output driver (implementation). See n64_output.h for the two-path contract and the
// list of constants the Lead flips when the catalogue row / new OutputForm land.

#include "akseq/codec/n64/n64_output.h"

#include "akseq/codec/n64/mml_seq.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <map>
#include <string>
#include <utility>
#include <vector>

namespace akseq::codec::n64 {
namespace {

// A sequence is at least a prologue command plus an End; anything shorter is refused before paying for a
// verification pass. A malformed anchor is not copied.
constexpr std::size_t kMinAnchorBytes = 2;
// The same sanity cap `N64AnchorOptions` documents: an anchor is one sequence blob, never a whole ROM.
constexpr std::uint32_t kAnchorMaxBytes = 1u << 20;

std::string_view abiName(MmlAbiId id) noexcept {
  switch (id) {
    case MmlAbiId::Sm64: return "sm64";
    case MmlAbiId::Oot: return "oot";
    case MmlAbiId::Mm: return "mm";
    case MmlAbiId::Conker: return "conker";
    case MmlAbiId::GoldenEye: return "goldeneye";
    case MmlAbiId::BanjoKazooie: return "banjo-kazooie";
    case MmlAbiId::Dk64: return "dk64";
    case MmlAbiId::BanjoTooie: return "banjo-tooie";
    case MmlAbiId::Unknown: break;
  }
  return "unknown";
}

base::Result<driver::OutputResult> refuse(base::Code code, std::string detail) {
  base::Result<driver::OutputResult> result;
  result.error.code = code;
  result.error.detail = std::move(detail);
  return result;
}

// A copy of the model with `0xA1 ProgramChange` operands translated through the request's map. Unmapped
// programs keep the model's own number: `OutputRequest::programMap`'s documented rule ("empty means the
// model's numbers already are the target's"), applied per program.
[[nodiscard]] codec::akao::Sequence applyProgramMap(const codec::akao::Sequence& sequence,
                                                    const std::map<int, int>& programMap) {
  codec::akao::Sequence mapped = sequence;
  for (codec::akao::Track& track : mapped.tracks) {
    for (codec::akao::Event& event : track.events) {
      if (event.category != codec::akao::Category::Control) continue;
      if (event.opcode != 0xA1) continue;  // ProgramChange: the model's own vocabulary (docs/02 §2.16)
      const auto found = programMap.find(static_cast<int>(event.operand));
      if (found == programMap.end()) continue;
      const int target = found->second;
      if (target < 0 || target > 255) continue;  // an unrepresentable target keeps the model's number
      event.operand = target;
      event.raw[0] = static_cast<std::uint8_t>(target & 0xFF);
    }
  }
  return mapped;
}

// The writer's deterministic diagnostics, prefixed by the target sentence so the export dialog always states
// what was written and what it will need to play.
void prependTargetLine(driver::OutputReport* report, MmlAbiId abi, bool programMapApplied,
                       bool abiDefaulted) {
  std::vector<std::string> lines;
  lines.emplace_back("target: N64 MML (" + std::string(abiName(abi)) +
                     " ABI): a standalone sequence file for the game's own sound bank/set (the bytes are "
                     "written verbatim; the bank is not part of the export, docs/167 §167.10)");
  if (abiDefaulted) {
    lines.emplace_back("the document carried no N64 source id, so the writer used the sm64 ABI; set the "
                       "source id to choose oot/mm");
  }
  if (programMapApplied) {
    lines.emplace_back("program changes were translated through the caller's program map before writing");
  }
  lines.insert(lines.end(), report->diagnostics.begin(), report->diagnostics.end());
  report->diagnostics = std::move(lines);
}

}  // namespace

// =============================================================================================================
// Identity helpers
// =============================================================================================================
std::optional<MmlAbiId> resolveN64OutputAbi(std::string_view sourceDriverId) noexcept {
  if (sourceDriverId.empty()) return MmlAbiId::Sm64;  // documented default: the first ABI row
  if (sourceDriverId == "n64" || sourceDriverId == "n64sm64" || sourceDriverId == "sm64" ||
      sourceDriverId == "n64musyx") {
    // Factor 5 MusyX is source-only and shares the existing N64 output driver: its imported
    // canonical model is written to the SM64/MML N64 target, not to a second output row.
    return MmlAbiId::Sm64;
  }
  if (sourceDriverId == "n64oot" || sourceDriverId == "oot") return MmlAbiId::Oot;
  if (sourceDriverId == "n64mm" || sourceDriverId == "mm") return MmlAbiId::Mm;
  return std::nullopt;
}

driver::OutputReport n64OutputReport(const N64WriteStats& stats, std::string_view abiName) {
  driver::OutputReport report;
  // identity: musical content written with the model's own semantics.
  report.identity = stats.notes + stats.rests;
  // relocated: the same effect carried through one of the target's own commands.
  report.relocated = stats.tempoEvents + stats.programChanges + stats.volumeEvents +
                     stats.expressionEvents + stats.panEvents + stats.reverbEvents +
                     stats.vibratoEvents + stats.legatoEvents + stats.loopPairs;
  // converted: rescale/re-form (the bend's ramp time is a separate, named loss below).
  report.converted = stats.tiesFolded + stats.velocityFromExpression + stats.bendEvents +
                     stats.clampedGates + stats.clampedTempo + stats.clampedLoopCounts;
  // approximated: representable only with a loss the writer accepted.
  report.approximated = stats.droppedOverlappingNotes;
  // dropped: every class the target cannot express at all; each class also has its own diagnostic line.
  report.dropped = stats.droppedAdsrEvents + stats.droppedTremoloEvents + stats.droppedFadeEvents +
                   stats.droppedJumpEvents + stats.droppedDrumKitEvents + stats.droppedMeterEvents +
                   stats.droppedOverlayEvents + stats.droppedSlurEvents + stats.droppedOtherControlEvents +
                   stats.droppedUnknownEvents + stats.droppedChords + stats.droppedOutOfRangeNotes +
                   stats.droppedOrphanTies + stats.droppedUnmatchedLoopMarkers +
                   stats.droppedLoopChannelEvents;
  report.diagnostics = stats.diagnostics;
  if (stats.bendEvents > 0) {
    report.diagnostics.push_back(
        "pitch bend: " + std::to_string(stats.bendEvents) +
        " model pitch-slide event(s) were written as static bends; the slide's ramp time is not carried "
        "(the ABI's bend command has no duration)");
  }
  report.diagnostics.push_back("abi: " + std::string(abiName));
  return report;
}

// =============================================================================================================
// O1 — native-anchor passthrough
// =============================================================================================================
base::Result<driver::OutputResult> encodeN64NativeAnchor(const driver::OutputRequest& request) {
  if (request.driverBase.empty()) {
    return refuse(base::Code::UnsupportedValue,
                  "the native anchor is empty: an unedited N64 document exports its own source sequence "
                  "bytes, and this request carried none (offer the native anchor only while the document "
                  "is unedited, docs/167 §167.10)");
  }
  if (request.sourceDriverId.empty()) {
    return refuse(base::Code::UnsupportedValue,
                  "the native-anchor export needs the document's N64 source id to choose the ABI; refusing "
                  "to verify the bytes against a guessed one");
  }
  const std::optional<MmlAbiId> abi = resolveN64OutputAbi(request.sourceDriverId);
  if (!abi.has_value()) {
    return refuse(base::Code::UnsupportedValue,
                  "source driver id '" + request.sourceDriverId +
                      "' is not an N64 source id (n64/n64sm64/sm64/n64oot/oot/n64mm/mm); the native anchor "
                      "cannot be verified as this family's sequence");
  }
  if (mmlAbi(*abi) == nullptr) {
    return refuse(base::Code::UnsupportedValue,
                  "this build has no " + std::string(abiName(*abi)) + " ABI table");
  }
  if (request.driverBase.size() > kAnchorMaxBytes) {
    return refuse(base::Code::UnsupportedValue,
                  "the native anchor is " + std::to_string(request.driverBase.size()) +
                      " bytes, above the " + std::to_string(kAnchorMaxBytes) +
                      "-byte sanity limit for one sequence");
  }

  // Structural verification (empty/size/first-command legality) comes from the writer module's own helper,
  // so the export and the writer tests agree on what "a plausible anchor" means.
  N64AnchorOptions anchorOptions;
  anchorOptions.abi = *abi;
  anchorOptions.maxBytes = kAnchorMaxBytes;
  std::string verification;
  auto anchor = passthroughAnchor(request.driverBase, anchorOptions, &verification);
  if (!anchor.ok()) return refuse(anchor.error.code, anchor.error.detail);

  // COMPLETENESS. A "short" anchor is not a file to export: this decoder walks the whole stream and refuses
  // a script with no End or a read past the span, which is exactly the truncated/corrupt case.
  MmlDecodeOptions decodeOptions;
  decodeOptions.length = static_cast<std::uint32_t>(anchor.value.size());
  MmlDecodeStats decodeStats;
  const auto decoded =
      decodeMmlSequence(anchor.value, *abi, decodeOptions, &decodeStats);
  if (!decoded.ok()) {
    return refuse(base::Code::CorruptHeader,
                  "the native anchor does not decode as a complete " + std::string(abiName(*abi)) +
                      " sequence, so it is truncated or corrupt: " + decoded.error.detail);
  }
  // A partially-decoded stream is a refusal too: the decoder's totality rule reports a truncated read or an
  // undefined byte as a counted diagnostic and keeps going, which is right for research and wrong for an
  // export. An anchor must be a COMPLETE, fully-understood sequence.
  if (decodeStats.truncatedReads > 0 || decodeStats.unknownCommands > 0) {
    return refuse(base::Code::CorruptHeader,
                  "the native anchor does not decode as a complete " + std::string(abiName(*abi)) +
                      " sequence: " + std::to_string(decodeStats.truncatedReads) +
                      " truncated read(s), " + std::to_string(decodeStats.unknownCommands) +
                      " undefined command(s); it is truncated or corrupt, so it is not exported");
  }

  driver::OutputResult result;
  result.form = kN64SequenceOutputForm;
  result.bytes = std::move(anchor.value);
  result.report.identity = 1;  // one object (the sequence) written byte-identically
  result.report.diagnostics.push_back(
      "native anchor: " + std::to_string(result.bytes.size()) + " bytes written byte-identically for the " +
      std::string(abiName(*abi)) + " sequence (no re-encode); the bytes must be written verbatim");
  result.report.diagnostics.push_back("native anchor verification: " + verification);
  result.report.diagnostics.push_back("native anchor source: " + std::to_string(decodeStats.commands) +
                                      " decoded command(s), end tick " +
                                      std::to_string(decoded.value.endTick));
  result.report.diagnostics.push_back(
      "note: a byte edit that still decodes cannot be detected without the recorded anchor digest; the "
      "caller's staleness check (or a future digest field) closes that gap");
  return {.value = std::move(result), .error = {}};
}

// =============================================================================================================
// O2 — model -> new MML stream
// =============================================================================================================
base::Result<driver::OutputResult> encodeN64FromModel(const driver::OutputRequest& request) {
  if (request.sequence == nullptr) {
    return refuse(base::Code::UnsupportedValue,
                  "the n64 writer needs the song's canonical sequence; this request carried none");
  }
  const std::optional<MmlAbiId> abi = resolveN64OutputAbi(request.sourceDriverId);
  if (!abi.has_value()) {
    return refuse(base::Code::UnsupportedValue,
                  "source driver id '" + request.sourceDriverId +
                      "' is not an N64 source id (n64/n64sm64/sm64/n64oot/oot/n64mm/mm); the export was "
                      "not re-encoded for a guessed ABI");
  }
  const MmlAbi* table = mmlAbi(*abi);
  if (table == nullptr) {
    return refuse(base::Code::UnsupportedValue,
                  "this build has no " + std::string(abiName(*abi)) + " ABI table");
  }

  const bool abiDefaulted = request.sourceDriverId.empty();
  const bool programMapApplied = !request.programMap.empty();
  codec::akao::Sequence mapped;
  const codec::akao::Sequence* model = request.sequence;
  if (programMapApplied) {
    mapped = applyProgramMap(*request.sequence, request.programMap);
    model = &mapped;
  }

  N64WriteStats stats;
  const auto written = writeMmlSequence(*model, *abi, N64WriteOptions{}, &stats);
  if (!written.ok()) return refuse(written.error.code, written.error.detail);

  driver::OutputResult result;
  result.form = kN64SequenceOutputForm;
  result.bytes = written.value;
  result.report = n64OutputReport(stats, abiName(*abi));
  prependTargetLine(&result.report, *abi, programMapApplied, abiDefaulted);
  return {.value = std::move(result), .error = {}};
}

// =============================================================================================================
// The registered driver
// =============================================================================================================
bool N64OutputDriver::canEncode(const driver::OutputRequest& request) const noexcept {
  const std::optional<MmlAbiId> abi = resolveN64OutputAbi(request.sourceDriverId);
  if (!abi.has_value() || mmlAbi(*abi) == nullptr) return false;
  if (!request.driverBase.empty()) {
    // Native-anchor path: the document must name its N64 source (the ABI is verified, never guessed), and
    // the span must be a plausible single-sequence size. Both are cheap; the decode happens in encode().
    if (request.sourceDriverId.empty()) return false;
    return request.driverBase.size() >= kMinAnchorBytes && request.driverBase.size() <= kAnchorMaxBytes;
  }
  return request.sequence != nullptr;
}

base::Result<driver::OutputResult> N64OutputDriver::encode(
    const driver::OutputRequest& request) const {
  // The caller's choice of path is the presence of the native anchor: offering it asserts "this document is
  // unedited"; omitting it asks for a re-encode. There is deliberately no silent fallback from a bad anchor
  // to the writer (that would export different bytes than the caller asked for).
  if (!request.driverBase.empty()) return encodeN64NativeAnchor(request);
  return encodeN64FromModel(request);
}

namespace {
const N64OutputDriver kN64OutputDriverInstance;
}  // namespace

const driver::OutputDriver* builtinN64OutputDriver() noexcept { return &kN64OutputDriverInstance; }

}  // namespace akseq::codec::n64
