// Tests for the hub sample-library budget projection (docs/156 increment 9).
//
// Pinned: the transcode estimate follows the formats' own block laws (PSX ADPCM 16 B / 28 frames, BRR 9 B /
// 16 frames), a same-encoding sample is not re-encoded, an unknown size/encoding never becomes a fabricated
// footprint or an unearned "fits", and the planner names an overflow in both the report and the ledger.

#include "akseq/hub/bank_budget.h"
#include "akseq/hub/planner.h"

#include <cstdint>
#include <cstdio>
#include <string>
#include <utility>

namespace {

int g_checks = 0;
int g_failures = 0;

void check(bool condition, const std::string& what) {
  ++g_checks;
  if (!condition) {
    ++g_failures;
    std::printf("  FAIL: %s\n", what.c_str());
  }
}

akseq::hub::HubSample sampleOf(const std::string& id, const std::string& encoding,
                               std::uint32_t encodedBytes) {
  akseq::hub::HubSample sample;
  sample.id = id;
  sample.name = id;
  sample.encoding = encoding;
  sample.encodedBytes = encodedBytes;
  return sample;
}

akseq::hub::HubScore scoreWith(akseq::hub::HubSample sample) {
  akseq::hub::HubScore score;
  score.provenance.sourceDriver = "ff7";
  score.samples = {std::move(sample)};
  return score;
}

}  // namespace

int main() {
  std::setvbuf(stdout, nullptr, _IONBF, 0);
  using namespace akseq::hub;

  std::printf("== bank budget: target rows ==\n");
  {
    const TargetBankBudget psx = targetBankBudget("ff8");
    check(psx.known && psx.budgetBytes == 512 * 1024 && psx.targetEncoding == "psx_adpcm",
          "target: a PlayStation driver has the 512 KiB SPU row");
    const TargetBankBudget snes = targetBankBudget("ff6");
    check(snes.known && snes.budgetBytes == 64 * 1024 && snes.targetEncoding == "brr",
          "target: an S-DSP driver has the 64 KiB ARAM row");
    const TargetBankBudget other = targetBankBudget("ffx");
    check(!other.known && !other.note.empty(), "target: an unknown target has no row and a reason");
  }

  std::printf("== bank budget: transcode law and fit ==\n");
  {
    // 5600 bytes of PCM s16 = 2800 frames = 100 PSX ADPCM blocks = 1600 bytes; fits 512 KiB.
    const auto pcm = estimateBankBudget(scoreWith(sampleOf("pcm", "pcm_s16", 5600)), "ff8");
    check(pcm.known && pcm.complete, "pcm: the estimate is known and complete");
    check(pcm.estimatedTargetBytes == 1600,
          "pcm: 2800 frames become 1600 bytes of PSX ADPCM (got " +
              std::to_string(pcm.estimatedTargetBytes) + ")");
    check(pcm.fits, "pcm: the small library fits the SPU budget");

    const auto brr = estimateBankBudget(scoreWith(sampleOf("brr", "brr", 900)), "ff6");
    check(brr.estimatedTargetBytes == 900, "brr: a same-encoding sample is not re-encoded");

    const auto psxToSnes =
        estimateBankBudget(scoreWith(sampleOf("psx", "psx_adpcm", 1600)), "ff6");
    check(psxToSnes.estimatedTargetBytes == 1575,
          "transcode: 2800 frames become 175 BRR blocks = 1575 bytes (got " +
              std::to_string(psxToSnes.estimatedTargetBytes) + ")");

    const auto snesToPsx =
        estimateBankBudget(scoreWith(sampleOf("brr", "brr", 900)), "ff8");
    check(snesToPsx.estimatedTargetBytes == 928,
          "transcode: 1600 BRR frames become 58 PSX ADPCM blocks = 928 bytes (got " +
              std::to_string(snesToPsx.estimatedTargetBytes) + ")");
  }

  std::printf("== bank budget: unknown sizes are named, not invented ==\n");
  {
    const auto unknownSize = estimateBankBudget(scoreWith(sampleOf("x", "psx_adpcm", 0)), "ff8");
    check(!unknownSize.complete && unknownSize.unknownSamples == 1,
          "unknown size: the estimate is incomplete");
    check(!unknownSize.fits, "unknown size: a fit is not claimed");
    std::string text;
    for (const std::string& note : unknownSize.notes) text += note + "\n";
    check(text.find("no source size") != std::string::npos,
          "unknown size: the missing size is named");

    const auto unknownLaw = estimateBankBudget(scoreWith(sampleOf("it", "it_sample", 4096)), "ff8");
    check(!unknownLaw.complete, "unknown encoding: the estimate is incomplete");
    std::string lawText;
    for (const std::string& note : unknownLaw.notes) lawText += note + "\n";
    check(lawText.find("no frame law") != std::string::npos,
          "unknown encoding: the missing frame law is named");
  }

  std::printf("== bank budget: overflow ==\n");
  {
    const auto overflow = estimateBankBudget(scoreWith(sampleOf("big", "brr", 70000)), "ff6");
    check(overflow.complete && !overflow.fits, "overflow: 70000 BRR bytes do not fit 64 KiB");
    std::string text;
    for (const std::string& note : overflow.notes) text += note + "\n";
    check(text.find("exceeds") != std::string::npos, "overflow: the note says it exceeds the budget");
  }

  std::printf("== bank budget: the planner names an overflow ==\n");
  {
    HubScore source;
    source.provenance.sourceDriver = "ff7";
    source.samples = {sampleOf("huge", "pcm_s16", 2 * 28 * 40000)};  // 40000 PSX blocks = 640000 bytes
    const PlannedScore planned = planHubScore(source, "ff8");
    std::string reportText;
    for (const std::string& line : planned.report) reportText += line + "\n";
    check(reportText.find("bank budget") != std::string::npos,
          "planner: the report states the bank budget");
    check(reportText.find("does not fit") != std::string::npos,
          "planner: the report says the library does not fit");
    bool budgetEntry = false;
    for (const PlannerEntry& entry : planned.ledger) {
      if (entry.family == akseq::config::MidiEffectFamily::BankSelect && entry.field == "budget" &&
          entry.support == "dropped") {
        budgetEntry = true;
      }
    }
    check(budgetEntry, "planner: the overflow is a ledger entry the audit can see");
  }

  std::printf("== bank budget: a fitting library is reported as fitting ==\n");
  {
    HubScore source;
    source.provenance.sourceDriver = "ff7";
    source.samples = {sampleOf("small", "pcm_s16", 5600)};
    const PlannedScore planned = planHubScore(source, "ff8");
    std::string reportText;
    for (const std::string& line : planned.report) reportText += line + "\n";
    check(reportText.find("fits") != std::string::npos,
          "planner: a fitting library is stated as fitting");
  }

  std::printf("\nchecks: %d passed, %d failed\n", g_checks - g_failures, g_failures);
  return g_failures == 0 ? 0 : 1;
}
