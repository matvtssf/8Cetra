// Akao Sequencer — hub sample-library budget projection (docs/156 increment 9, the H3d seed).
//
// A hub score's samples carry their SOURCE encoding and — when the source states it — their source size.
// A target has a hard memory budget (the PlayStation's 512 KiB SPU RAM, the S-DSP's 64 KiB ARAM) and a target
// encoding (PSX ADPCM or BRR). This module estimates the target footprint by transcoding FRAME COUNTS through
// the formats' own block laws (PSX ADPCM: 16 bytes per 28 frames; BRR: 9 bytes per 16 frames), compares with
// the budget, and names every case it cannot know instead of guessing:
//
//   * a sample with no stated source size does not get a fabricated footprint (`complete=false`);
//   * an unknown target has no budget row (`known=false`);
//   * a missing/unknown encoding has no frame law and is named.
//
// It is an ESTIMATE for planning and reporting, not a sampler transcode: the real export encodes the samples,
// and its own report remains authoritative for the bytes it writes.

#ifndef AKSEQ_HUB_BANK_BUDGET_H
#define AKSEQ_HUB_BANK_BUDGET_H

#include "akseq/hub/hub_score.h"

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace akseq::hub {

struct TargetBankBudget {
  std::string targetId;
  bool known = false;
  std::uint64_t budgetBytes = 0;
  std::string unit;           // "SPU RAM", "S-DSP ARAM", ...
  std::string targetEncoding; // "psx_adpcm", "brr"
  std::string note;           // why `known` is false when it is
};

// The memory budget for a target driver id. FF7/FF8/FF9 are the PlayStation family (512 KiB SPU RAM); the
// AKAO SNES drivers are the S-DSP (64 KiB ARAM). Anything else has no row here, by name.
[[nodiscard]] TargetBankBudget targetBankBudget(std::string_view targetDriverId);

struct BankBudgetEstimate {
  std::string targetId;
  std::string targetEncoding;
  std::uint64_t budgetBytes = 0;
  std::uint64_t sourceBytes = 0;
  std::uint64_t estimatedTargetBytes = 0;
  std::size_t unknownSamples = 0;
  bool known = false;    // the target has a budget row
  bool complete = false; // every sample's footprint could be estimated
  bool fits = false;     // known && complete && estimated <= budget
  std::vector<std::string> notes;
};

[[nodiscard]] BankBudgetEstimate estimateBankBudget(const HubScore& score,
                                                    std::string_view targetDriverId);

}  // namespace akseq::hub

#endif  // AKSEQ_HUB_BANK_BUDGET_H
