// Akao Sequencer — hub sample-library budget projection (docs/156 increment 9).

#include "akseq/hub/bank_budget.h"

#include <algorithm>
#include <cstdint>
#include <string>

namespace akseq::hub {
namespace {

constexpr std::uint64_t kPsxSpuRamBytes = 512 * 1024;
constexpr std::uint64_t kSnesAramBytes = 64 * 1024;

// Frame count for a source-encoded sample, or -1 when the encoding has no law here (named by the caller).
std::int64_t sourceFrames(const std::string& encoding, std::uint64_t bytes) {
  if (encoding == "pcm_s16") return static_cast<std::int64_t>(bytes / 2);
  if (encoding == "psx_adpcm") return static_cast<std::int64_t>((bytes / 16) * 28);
  if (encoding == "brr") return static_cast<std::int64_t>((bytes / 9) * 16);
  return -1;
}

std::uint64_t targetBytesForFrames(std::int64_t frames, const std::string& targetEncoding) {
  if (frames <= 0) return 0;
  if (targetEncoding == "psx_adpcm") {
    const std::uint64_t blocks = (static_cast<std::uint64_t>(frames) + 27) / 28;
    return blocks * 16;
  }
  if (targetEncoding == "brr") {
    const std::uint64_t blocks = (static_cast<std::uint64_t>(frames) + 15) / 16;
    return blocks * 9;
  }
  return 0;
}

std::string bytesText(std::uint64_t bytes) {
  if (bytes >= 1024) {
    return std::to_string(bytes / 1024) + " KiB (" + std::to_string(bytes) + " bytes)";
  }
  return std::to_string(bytes) + " bytes";
}

}  // namespace

TargetBankBudget targetBankBudget(std::string_view targetDriverId) {
  TargetBankBudget budget;
  budget.targetId = std::string(targetDriverId);
  if (targetDriverId == "ff7" || targetDriverId == "ff8" || targetDriverId == "ff9") {
    budget.known = true;
    budget.budgetBytes = kPsxSpuRamBytes;
    budget.unit = "SPU RAM";
    budget.targetEncoding = "psx_adpcm";
    return budget;
  }
  if (targetDriverId == "ff4" || targetDriverId == "ff5" || targetDriverId == "ff6" ||
      targetDriverId == "ct" || targetDriverId == "rd" || targetDriverId == "lufia1" ||
      targetDriverId == "lufia2" || targetDriverId == "smw" || targetDriverId == "smas" ||
      targetDriverId == "alttp" ||
      targetDriverId == "actraiser" || targetDriverId == "actraiser2" || targetDriverId == "sd2" ||
      targetDriverId == "sd3" || targetDriverId == "smrpg") {
    budget.known = true;
    budget.budgetBytes = kSnesAramBytes;
    budget.unit = "S-DSP ARAM";
    budget.targetEncoding = "brr";
    return budget;
  }
  budget.note = "target '" + std::string(targetDriverId) + "' has no memory-budget row in this build";
  return budget;
}

BankBudgetEstimate estimateBankBudget(const HubScore& score, std::string_view targetDriverId) {
  BankBudgetEstimate estimate;
  estimate.targetId = std::string(targetDriverId);
  const TargetBankBudget budget = targetBankBudget(targetDriverId);
  estimate.known = budget.known;
  estimate.budgetBytes = budget.budgetBytes;
  estimate.targetEncoding = budget.targetEncoding;
  if (!budget.known) {
    estimate.notes.push_back(budget.note);
    return estimate;
  }

  bool complete = true;
  for (const HubSample& sample : score.samples) {
    if (sample.encodedBytes == 0) {
      complete = false;
      ++estimate.unknownSamples;
      estimate.notes.push_back("sample '" + sample.id +
                               "' states no source size; its target footprint is not estimated");
      continue;
    }
    estimate.sourceBytes += sample.encodedBytes;
    std::uint64_t targetBytes = 0;
    if (sample.encoding == estimate.targetEncoding) {
      targetBytes = sample.encodedBytes;  // already the target's own encoding: no transcode
    } else {
      const std::int64_t frames = sourceFrames(sample.encoding, sample.encodedBytes);
      if (frames < 0) {
        complete = false;
        ++estimate.unknownSamples;
        estimate.notes.push_back("sample '" + sample.id + "' uses encoding '" + sample.encoding +
                                 "', which has no frame law in this estimate");
        continue;
      }
      targetBytes = targetBytesForFrames(frames, estimate.targetEncoding);
    }
    estimate.estimatedTargetBytes += targetBytes;
  }
  estimate.complete = complete;
  estimate.fits = complete && estimate.estimatedTargetBytes <= estimate.budgetBytes;
  if (complete) {
    if (estimate.fits) {
      estimate.notes.push_back("estimated " + bytesText(estimate.estimatedTargetBytes) + " of " +
                               bytesText(estimate.budgetBytes) + " " + budget.unit + " — fits");
    } else {
      estimate.notes.push_back("estimated " + bytesText(estimate.estimatedTargetBytes) + " exceeds " +
                               bytesText(estimate.budgetBytes) + " " + budget.unit + " — does not fit");
    }
  } else {
    estimate.notes.push_back("the target footprint is INCOMPLETE: " +
                             std::to_string(estimate.unknownSamples) +
                             " sample(s) could not be estimated, so a fit is not claimed");
  }
  return estimate;
}

}  // namespace akseq::hub
