// Akao Sequencer — THE SNES <-> PLAYSTATION ENVELOPE CONVERSION TABLE MATRIX, pinned.
//
// WHAT THIS PROVES. The user's 2026-10-19 requirement: "all sounds should have ADPCM converted to GAIN using
// our table as a reference (in fact all drivers should be using the conversion table matrix instead of
// hardcoding any values because we might be adjusting the table in the future and don't want to have to keep
// updating the hardcode)." A single header only helps if it IS the single source, so this test pins:
//
//   [1] the four measured sustain-rate anchors the FF4 bank builder documents (3 -> 73, 10 -> 60, 13 -> 56,
//       17 -> 54), the hold operand, and the clamping;
//   [2] the documented SHAPE of the sustain fit: NOT sorted (the PSX sustain operand is 7-bit and each GAIN
//       rate was calibrated to the nearest reachable one), with the 24/25 collision stated; and the exact
//       inverse round trip for every rate the driver can reach (0..23);
//   [3] the decay-field fit: monotone non-increasing, its three pinned anchors (3 -> 15, 17 -> 13, 23 -> 11),
//       and agreement between the public codec spelling (`psxDecayFieldForGainRate`) and the matrix;
//   [4] `gainRateForPsxDecayField` re-derived IN THIS TEST from the same measured laws, so a change to the
//       SPU envelope model fails here rather than silently moving every derived FF4 GAIN rate;
//   [5] the docs/46 tables are RE-EXPORTED, not copied: the matrix's neutral names are the SAME OBJECTS as
//       `akao_snes_v3_convert.h`'s (`&alias == &table`), and the modes/widths agree;
//   [6] `gainRateForPsxAdsr`'s reduction, its attack/sustain-floor flags, and a MUTATION CONTROL: changing
//       exactly one ADSR field (the sustain rate operand) moves the derived GAIN rate in the documented
//       direction (a slower PSX sustain decay -> a lower, i.e. slower, FF4 GAIN rate);
//   [7] CROSS-MODULE AGREEMENT, the drift-catcher: the FF4 bank builder (`ff4InstrumentAdsrFields`, in
//       core/src/play/akao_bank.cpp, written by a different workstream) stores the matrix's sustain-rate
//       field and mode for every one of FF4's 22 documented instruments. If that copy OR the matrix moves
//       alone, this check fails -- a hardcoded copy passes, two copies that disagree do not.
//
// FIXTURE-FREE: only compile-time tables and functions that drive the SPU envelope model in memory, so this
// runs on a machine with no FF4SNES/FF7PSF and cannot silently skip.
#include "akseq/codec/snes/akao_snes_v1.h"  // the codec's public psxDecayFieldForGainRate facade
#include "akseq/codec/snes/akao_snes_v3_convert.h"  // the docs/46 originals the matrix re-exports
#include "akseq/codec/snes/snes_conversion_table.h"
#include "akseq/play/akao_bank.h"  // ff4InstrumentAdsrFields, ff4AdsrFields, the measured laws
#include "test_harness.h"

#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <limits>

namespace {

namespace snes = akseq::codec::snes;
namespace play = akseq::play;

// The four measured anchors the FF4 bank builder documents (docs/45 Section 3, comment in
// `ff4InstrumentAdsrFields`). Kept as a local literal ON PURPOSE: if the matrix and this list disagree, the
// anchor moved and the test below says which one.
struct SustainAnchor {
  int gainRate;
  int psxSustainRate;
  const char* source;
};

constexpr std::array<SustainAnchor, 4> kSustainAnchors = {{
    {3, 73, "strings / harp GAIN 3, 32.5 s measured against SR 73's 32.22 s"},
    {10, 60, "bpianostr GAIN 10, 5.66 s measured against SR 60's 4.39 s"},
    {13, 56, "crash / flute / dbass GAIN 13, 2.49 s measured against SR 56's 2.20 s"},
    {17, 54, "guit / piano / cuica GAIN 17, 0.95 s measured against SR 54's 0.93 s"},
}};

// --- helpers -------------------------------------------------------------------------------------------

const char* passFail(int failuresBefore) {
  return akseq::chip::test::g_failures == failuresBefore ? "PASS" : "FAIL";
}

void printArray(const char* label, const std::uint8_t* values, std::size_t count) {
  std::printf("  %s:", label);
  for (std::size_t i = 0; i < count; ++i) std::printf(" %u", static_cast<unsigned>(values[i]));
  std::printf("\n");
}

// =====================================================================================================
// [1] THE MEASURED SUSTAIN ANCHORS, THE HOLD, AND THE CLAMPS
// =====================================================================================================
void testSustainAnchors() {
  std::printf("\n[1] GAIN -> PSX sustain-rate: the measured anchors, the hold, and the clamps\n");
  int failuresBefore = akseq::chip::test::g_failures;
  AKSEQ_CHECK_EQ(snes::kPsxSustainRateForGainRate.size(), std::size_t{32});
  // Rate 0 is a HOLD on the S-DSP (the envelope never leaves its level), so the PSX operand is "never
  // ticks", 127 -- docs/45 Section 5.1 and the bank builder's hold write.
  AKSEQ_CHECK_EQ(snes::psxSustainRateForGainRate(0), std::uint8_t{127});
  for (const SustainAnchor& anchor : kSustainAnchors) {
    std::printf("  GAIN rate %2d -> sustain rate %3u  (%s)\n", anchor.gainRate,
                static_cast<unsigned>(snes::psxSustainRateForGainRate(
                    static_cast<unsigned>(anchor.gainRate))),
                anchor.source);
    AKSEQ_CHECK_EQ(snes::psxSustainRateForGainRate(static_cast<unsigned>(anchor.gainRate)),
                   static_cast<std::uint8_t>(anchor.psxSustainRate));
  }
  // The clamping contract the old callers relied on: the table is 32 wide and a larger rate saturates at
  // the last entry rather than reading out of bounds.
  AKSEQ_CHECK_EQ(snes::psxSustainRateForGainRate(31), std::uint8_t{29});
  AKSEQ_CHECK_EQ(snes::psxSustainRateForGainRate(32), std::uint8_t{29});
  AKSEQ_CHECK_EQ(snes::psxSustainRateForGainRate(255), std::uint8_t{29});
  // And the mode pair every writer uses (docs/46 Section 3.1 bit meanings): hold only for rate 0.
  AKSEQ_CHECK_EQ(snes::psxSustainModeForGainRate(0), std::uint8_t{0x01});
  for (unsigned rate = 1; rate <= 23u; ++rate) {
    AKSEQ_CHECK_EQ(snes::psxSustainModeForGainRate(rate), std::uint8_t{0x06});
  }
  std::printf("%s [1] anchors/hold/clamps\n", passFail(failuresBefore));
}

// =====================================================================================================
// [2] THE SUSTAIN FIT'S DOCUMENTED SHAPE, THE 24/25 COLLISION, AND THE INVERSE ROUND TRIPS
// =====================================================================================================
void testSustainShapeAndInverse() {
  std::printf("\n[2] sustain fit: documented non-monotone shape, the 24/25 collision, exact round trips\n");
  int failuresBefore = akseq::chip::test::g_failures;
  printArray("sustain-rate fit (GAIN 0..31)", snes::kPsxSustainRateForGainRate.data(), 32);
  // THE TABLE IS NOT SORTED, AND THE TEST SAYS SO RATHER THAN PRETENDING. The PSX sustain operand is a
  // single 7-bit byte: each GAIN rate was calibrated to the nearest reachable operand, so the trend falls
  // while individual steps bump up (docs in the header). A "helpful" sort would move every FF4 decay; the
  // documented bump 73 -> 75 between rates 3 and 4 is pinned here so that mistake fails.
  AKSEQ_CHECK(snes::kPsxSustainRateForGainRate[3] == 73);
  AKSEQ_CHECK(snes::kPsxSustainRateForGainRate[4] == 75);
  AKSEQ_CHECK(snes::kPsxSustainRateForGainRate[4] > snes::kPsxSustainRateForGainRate[3]);
  // The trend itself: the slow end is the hold and the fastest rate is the smallest operand.
  AKSEQ_CHECK(snes::kPsxSustainRateForGainRate[0] == 127);
  AKSEQ_CHECK(snes::kPsxSustainRateForGainRate[23] < snes::kPsxSustainRateForGainRate[1]);
  // No two rates 0..23 share an operand: that is what makes the exact inverse round-trip below possible.
  for (int left = 0; left <= 23; ++left) {
    for (int right = left + 1; right <= 23; ++right) {
      AKSEQ_CHECK(snes::kPsxSustainRateForGainRate[static_cast<std::size_t>(left)] !=
                  snes::kPsxSustainRateForGainRate[static_cast<std::size_t>(right)]);
    }
  }
  // THE WHOLE TABLE, as the shipped values (docs/46's docs/45 cross-check anchors plus the FF4 bank builder
  // calibration). A moved entry that keeps the round trip self-consistent would otherwise pass: the round trip
  // below proves the inverse matches the forward table, not that either is the measured one. An INTENTIONAL
  // adjustment of the matrix updates this one list in the same change.
  constexpr std::array<std::uint8_t, 32> kShippedSustainFit = {
      127, 79, 76, 73, 75, 68, 69, 71, 64, 66, 60, 62, 63, 56, 58, 59,
      52,  54, 55, 48, 49, 51, 44, 46, 40, 40, 43, 36, 37, 39, 34, 29};
  for (std::size_t rate = 0; rate < kShippedSustainFit.size(); ++rate) {
    AKSEQ_CHECK_EQ(snes::kPsxSustainRateForGainRate[rate], kShippedSustainFit[rate]);
  }
  // THE EXACT INVERSE, for every rate the FF4 driver can actually reach ($18C0 = 0xA0..0xB7).
  for (unsigned rate = 0; rate <= 23u; ++rate) {
    AKSEQ_CHECK_EQ(snes::gainRateForPsxSustainRate(
                       static_cast<int>(snes::psxSustainRateForGainRate(rate))),
                   rate);
  }
  // THE 24/25 COLLISION, pinned in both directions: the forward fit maps the two hardware rates to the same
  // operand, so the exact pass cannot tell them apart and the driver's own 23-rate ceiling turns the answer
  // into 23. This is the ONE information loss inside the matrix's domain, and it is documented in the
  // header rather than discovered again later.
  AKSEQ_CHECK_EQ(snes::kPsxSustainRateForGainRate[24], std::uint8_t{40});
  AKSEQ_CHECK_EQ(snes::kPsxSustainRateForGainRate[25], std::uint8_t{40});
  AKSEQ_CHECK_EQ(snes::gainRateForPsxSustainRate(40), 23u);
  // The nearest pass: a hand-edited operand no rate produced. 45 is one away from rate 23's 46 and rate 22's
  // 44; the FIRST (lowest) rate wins the tie, which is the old code's rule and is kept.
  AKSEQ_CHECK_EQ(snes::gainRateForPsxSustainRate(45), 22u);
  // The mask the old callers applied: a reader that passes the raw byte with the mode bit set still lands.
  AKSEQ_CHECK_EQ(snes::gainRateForPsxSustainRate(54 | 0x80), 17u);
  // An operand that IS the hold reads as GAIN rate 0.
  AKSEQ_CHECK_EQ(snes::gainRateForPsxSustainRate(127), 0u);
  std::printf("%s [2] sustain shape/inverse\n", passFail(failuresBefore));
}

// =====================================================================================================
// [3] THE DECAY-FIELD FIT: MONOTONE, ITS THREE PINNED ANCHORS, AND THE CODEC FACADE
// =====================================================================================================
void testDecayFieldFit() {
  std::printf("\n[3] GAIN -> PSX decay field: monotone, the pinned anchors, the public facade\n");
  int failuresBefore = akseq::chip::test::g_failures;
  printArray("decay-field fit (GAIN 0..31)", snes::kPsxDecayFieldForGainRate.data(), 32);
  // Monotone non-increasing: a FASTER GAIN rate must never ask for a SLOWER PSX decay. The two scales run in
  // the same direction; the old linear span ran them in opposite directions and this is the check that
  // catches a revert (docs/45 Section 5.1, and the sweep in tests/akao_bank_collections.cpp re-derives it).
  AKSEQ_CHECK_EQ(snes::kPsxDecayFieldForGainRate[0], std::uint8_t{15});
  for (unsigned rate = 1; rate <= 31u; ++rate) {
    AKSEQ_CHECK(snes::kPsxDecayFieldForGainRate[rate] <= snes::kPsxDecayFieldForGainRate[rate - 1]);
  }
  AKSEQ_CHECK_EQ(snes::kPsxDecayFieldForGainRate[31], std::uint8_t{7});
  // The three anchors the reports quote (tests/akao_bank_collections.cpp pins the same numbers through the
  // public API; this pins them at the matrix, where the drift would start).
  AKSEQ_CHECK_EQ(snes::kPsxDecayFieldForGainRate[3], std::uint8_t{15});
  AKSEQ_CHECK_EQ(snes::kPsxDecayFieldForGainRate[17], std::uint8_t{13});
  AKSEQ_CHECK_EQ(snes::kPsxDecayFieldForGainRate[23], std::uint8_t{11});
  // THE WHOLE TABLE, as the shipped argmin of the measured sweep. The anchors above are necessary but not
  // sufficient: the refactor that moved this table into the matrix mis-transcribed FOURTEEN entries between
  // index 13 and 31, every anchor still passed, and tests/akao_bank_collections.cpp's argmin pin caught it.
  // This literal is the regression pin so a transcription slip is caught here first; an INTENTIONAL adjustment
  // of the matrix updates this one list (and the sweep test's model behind it) in the same change.
  constexpr std::array<std::uint8_t, 32> kShippedDecayFit = {
      15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 14, 14,
      14, 13, 13, 13, 12, 12, 12, 11, 11, 11, 10, 10, 10, 9,  8,  7};
  for (std::size_t rate = 0; rate < kShippedDecayFit.size(); ++rate) {
    AKSEQ_CHECK_EQ(snes::kPsxDecayFieldForGainRate[rate], kShippedDecayFit[rate]);
  }
  // THE MATRIX AND THE CODEC'S PUBLIC SPELLING ARE ONE FIT: every rate agrees, and the facade clamps above
  // the table exactly as it did before the fit moved into the header.
  for (unsigned rate = 0; rate <= 31u; ++rate) {
    AKSEQ_CHECK_EQ(snes::psxDecayFieldForGainRate(rate), snes::psxDecayFieldForFf4GainRate(rate));
  }
  AKSEQ_CHECK_EQ(snes::psxDecayFieldForGainRate(255), 7u);
  std::printf("%s [3] decay-field fit/facade\n", passFail(failuresBefore));
}

// =====================================================================================================
// [4] THE DECAY-FIELD INVERSE, RE-DERIVED FROM THE MEASURED LAWS IN THIS TEST
// =====================================================================================================
void testDecayFieldInverse() {
  std::printf("\n[4] PSX decay field -> GAIN rate: re-derived from the measured laws here\n");
  int failuresBefore = akseq::chip::test::g_failures;
  // The sweep the inverse is a fit of: the measured PSX decay time of each field (sustain level 0, which is
  // what 0xB0 {field, 0} asks for) against the measured S-DSP GAIN law. Printed so a reader can see the
  // spacing rather than take the answer on trust.
  std::printf("  %5s %12s %5s\n", "field", "PSX ms", "rate");
  int previousRate = -1;
  for (int field = 0; field <= 15; ++field) {
    const double psxMs = play::ff4DecayToSilenceMs(
        0, static_cast<unsigned>(field));  // 0 = the SPU's native rate
    // RE-DERIVATION, the independent half: nearest log-ratio among the measured GAIN law, exactly the fit's
    // rule. If the SPU model or the GAIN law changes, this check fails and says so, instead of a stale
    // derived rate reaching an FF4 export.
    int best = 1;
    double bestError = std::numeric_limits<double>::infinity();
    for (int rate = 1; rate <= 23; ++rate) {
      const double error = std::fabs(
          std::log(play::ff4GainDecayToSilenceMs(static_cast<unsigned>(rate)) / psxMs));
      if (error < bestError) {
        bestError = error;
        best = rate;
      }
    }
    const int matrix = snes::gainRateForPsxDecayField(field);
    std::printf("  %5d %12.1f %5d\n", field, psxMs, matrix);
    AKSEQ_CHECK_EQ(matrix, best);
    // A slower field can never derive a faster GAIN rate: the two measured time axes are ordered the same
    // way, so the inverse must be monotone too (this is what the target bake's derived rates rely on).
    if (previousRate >= 0) AKSEQ_CHECK(matrix <= previousRate);
    previousRate = matrix;
  }
  // Out-of-range fields clamp instead of reading a negative/oversized index.
  AKSEQ_CHECK_EQ(snes::gainRateForPsxDecayField(-4), snes::gainRateForPsxDecayField(0));
  AKSEQ_CHECK_EQ(snes::gainRateForPsxDecayField(99), snes::gainRateForPsxDecayField(15));
  // THE DOCUMENTED ASYMMETRY: forward-then-inverse is NOT the identity for a saturated slow rate. Rate 3 ->
  // decay field 15 (the slowest there is), and the inverse of field 15 is the GAIN rate whose measured time is
  // nearest to 8.2 s = rate 12 -- not rate 3. Pinned so a future adjustment of one end has to face the other;
  // the long decays are carried by the sustain segment, not by this field (see the matrix header).
  AKSEQ_CHECK_EQ(snes::kPsxDecayFieldForGainRate[3], std::uint8_t{15});
  AKSEQ_CHECK_EQ(snes::gainRateForPsxDecayField(snes::kPsxDecayFieldForGainRate[3]), 12);
  std::printf("  asymmetry: GAIN 3 -> decay field 15 -> GAIN %d (saturation, documented)\n",
              snes::gainRateForPsxDecayField(snes::kPsxDecayFieldForGainRate[3]));
  std::printf("%s [4] decay-field inverse\n", passFail(failuresBefore));
}

// =====================================================================================================
// [5] THE docs/46 TABLES ARE RE-EXPORTED, NOT COPIED
// =====================================================================================================
void testDocs46ReExport() {
  std::printf("\n[5] the docs/46 ADSR tables: same objects, not copies\n");
  int failuresBefore = akseq::chip::test::g_failures;
  // SAME OBJECT, BY ADDRESS. A copy would pass a value comparison today and drift tomorrow; this catches the
  // copy itself.
  AKSEQ_CHECK(&snes::kSdspAttackToPsxLinear == &snes::kFf5AttackRateToFf7);
  AKSEQ_CHECK(&snes::kSdspAttackToPsxExponential == &snes::kFf5AttackRateToFf7Exp);
  AKSEQ_CHECK(&snes::kSdspDecayToPsx == &snes::kFf5DecayRateToFf7);
  AKSEQ_CHECK(&snes::kSdspSustainRateToPsx == &snes::kFf5SustainRateToFf7);
  // The widths and the documented corners (docs/46 Sections 5.1, 5.3, 5.4): SNES AR 15 is the instant attack,
  // AR 0 the slowest; SNES SR 0 is the hold (PS1 127), SR 31 the fastest (PS1 30); DR 7 -> PS1 8.
  AKSEQ_CHECK_EQ(snes::kSdspAttackToPsxLinear.size(), std::size_t{16});
  AKSEQ_CHECK_EQ(snes::kSdspAttackToPsxLinear[0], std::uint8_t{65});
  AKSEQ_CHECK_EQ(snes::kSdspAttackToPsxLinear[15], std::uint8_t{0});
  AKSEQ_CHECK_EQ(snes::kSdspAttackToPsxExponential[0], std::uint8_t{62});
  AKSEQ_CHECK_EQ(snes::kSdspDecayToPsx.size(), std::size_t{8});
  AKSEQ_CHECK_EQ(snes::kSdspDecayToPsx[7], std::uint8_t{8});
  AKSEQ_CHECK_EQ(snes::kSdspSustainRateToPsx.size(), std::size_t{32});
  AKSEQ_CHECK_EQ(snes::kSdspSustainRateToPsx[0], std::uint8_t{127});
  AKSEQ_CHECK_EQ(snes::kSdspSustainRateToPsx[31], std::uint8_t{30});
  // The mode bits the matrix's own writers use exist in the docs/46 header too, with the values docs/46
  // Section 3.1 gives; the matrix's constants above are the FF4/PSX-side spelling of the same bits.
  AKSEQ_CHECK_EQ(snes::kFf5AttackModeExponential, 0x04u);
  AKSEQ_CHECK_EQ(snes::kFf5SustainModeDecrease, 0x06u);
  std::printf("%s [5] docs/46 re-export\n", passFail(failuresBefore));
}

// =====================================================================================================
// [6] gainRateForPsxAdsr: THE REDUCTION, ITS FLAGS, AND A MUTATION CONTROL
// =====================================================================================================
void testPsxAdsrReduction() {
  std::printf("\n[6] PS1 ADSR -> GAIN rate: reduction, flags, and single-field mutation control\n");
  int failuresBefore = akseq::chip::test::g_failures;
  const auto fields = [](std::uint8_t attackRate, std::uint8_t decay, std::uint8_t sustainLevel,
                         std::uint8_t sustainRate, std::uint8_t attackMode) {
    return std::array<std::uint8_t, 8>{attackRate, decay, sustainLevel, sustainRate, 0x04, attackMode,
                                       0x01, 0x04};
  };

  // A HOLD: 100% sustain and "never ticks". Nothing is folded and the answer is the S-DSP GAIN hold.
  const snes::PsxAdsrGainRate hold = snes::gainRateForPsxAdsr(fields(0x00, 0x0F, 0x0F, 0x7F, 0x00));
  AKSEQ_CHECK_EQ(hold.gainRate, std::uint8_t{0});
  AKSEQ_CHECK(!hold.droppedAttack);
  AKSEQ_CHECK(!hold.sustainLevelFolded);

  // A DECAYING SUSTAIN: the PSX sustain operand is the bank's image of the GAIN rate, so its inverse is the
  // answer. The anchors must come back through this path, which is the one the PS1 -> FF4 bake uses.
  for (const SustainAnchor& anchor : kSustainAnchors) {
    const snes::PsxAdsrGainRate derived =
        snes::gainRateForPsxAdsr(fields(0x00, 0x0F, 0x0F, static_cast<std::uint8_t>(anchor.psxSustainRate),
                                        0x00));
    AKSEQ_CHECK_EQ(derived.gainRate, static_cast<std::uint8_t>(anchor.gainRate));
    AKSEQ_CHECK(!derived.sustainLevelFolded);
  }

  // A SUSTAIN RATE OF 127 WITH A FLOOR BELOW 100%: the envelope decays during the DECAY segment and holds at
  // the floor, so the decay stage's measured time is what is kept, and the floor is reported as folded.
  const snes::PsxAdsrGainRate floorOnly = snes::gainRateForPsxAdsr(fields(0x00, 0x0D, 0x08, 0x7F, 0x00));
  AKSEQ_CHECK(floorOnly.sustainLevelFolded);
  AKSEQ_CHECK_EQ(floorOnly.gainRate,
                 static_cast<std::uint8_t>(snes::gainRateForPsxDecayField(0x0D)));
  std::printf("  sustain-rate 127 with decay field 13 and sustain level 8 -> GAIN rate %u (folded)\n",
              static_cast<unsigned>(floorOnly.gainRate));

  // THE ATTACK FLAG: FF4's shape is the linear rate-0 instant attack; anything else is information the fold
  // drops, and the flag has to say so.
  const snes::PsxAdsrGainRate instant = snes::gainRateForPsxAdsr(fields(0x00, 0x0F, 0x0F, 0x7F, 0x00));
  const snes::PsxAdsrGainRate slowAttack = snes::gainRateForPsxAdsr(fields(0x10, 0x0F, 0x0F, 0x7F, 0x00));
  const snes::PsxAdsrGainRate exponentialAttack =
      snes::gainRateForPsxAdsr(fields(0x00, 0x0F, 0x0F, 0x7F, 0x04));
  AKSEQ_CHECK(!instant.droppedAttack);
  AKSEQ_CHECK(slowAttack.droppedAttack);
  AKSEQ_CHECK(exponentialAttack.droppedAttack);
  std::printf("  attack rate 0x10 -> droppedAttack %d; rate 0 exponential mode -> droppedAttack %d\n",
              static_cast<int>(slowAttack.droppedAttack),
              static_cast<int>(exponentialAttack.droppedAttack));

  // THE MUTATION CONTROL, ONE FIELD AT A TIME. A slower PSX sustain decay (a LARGER operand; 127 = hold) is
  // a slower musical decay, so it must derive a LOWER FF4 GAIN rate -- a larger GAIN rate on the S-DSP is a
  // FASTER decrease. The test changes ONLY the sustain-rate operand between the two reductions, so a change
  // that ignored the field (or inverted the direction) fails.
  const snes::PsxAdsrGainRate fastDecay = snes::gainRateForPsxAdsr(fields(0x00, 0x0F, 0x0F, 46, 0x00));
  const snes::PsxAdsrGainRate slowDecay = snes::gainRateForPsxAdsr(fields(0x00, 0x0F, 0x0F, 73, 0x00));
  std::printf("  sustain rate 46 -> GAIN %u; sustain rate 73 (slower) -> GAIN %u\n",
              static_cast<unsigned>(fastDecay.gainRate), static_cast<unsigned>(slowDecay.gainRate));
  AKSEQ_CHECK_EQ(fastDecay.gainRate, std::uint8_t{23});
  AKSEQ_CHECK_EQ(slowDecay.gainRate, std::uint8_t{3});
  AKSEQ_CHECK(slowDecay.gainRate < fastDecay.gainRate);
  // And the decay-stage path moves in the same direction when its field is the one that changes: a slower
  // decay field (larger measured time) derives a lower/lower-or-equal GAIN rate.
  const snes::PsxAdsrGainRate quickDecayField = snes::gainRateForPsxAdsr(fields(0x00, 0x05, 0x08, 0x7F, 0x00));
  const snes::PsxAdsrGainRate slowDecayField = snes::gainRateForPsxAdsr(fields(0x00, 0x0F, 0x08, 0x7F, 0x00));
  std::printf("  decay field 5 -> GAIN %u; decay field 15 (slower) -> GAIN %u\n",
              static_cast<unsigned>(quickDecayField.gainRate),
              static_cast<unsigned>(slowDecayField.gainRate));
  AKSEQ_CHECK(slowDecayField.gainRate <= quickDecayField.gainRate);
  std::printf("%s [6] PS1 ADSR -> GAIN reduction\n", passFail(failuresBefore));
}

// =====================================================================================================
// [7] CROSS-MODULE AGREEMENT: THE FF4 BANK BUILDER'S STORED FIELD IS THE MATRIX'S ENTRY
// =====================================================================================================
void testBankBuilderAgreement() {
  std::printf("\n[7] drift-catcher: ff4InstrumentAdsrFields stores the matrix's field and mode\n");
  int failuresBefore = akseq::chip::test::g_failures;
  // docs/45 Section 3's canonical GAIN rate per FF4 instrument id. The list is in THIS test (documentation,
  // not code) so a change to either the matrix or the bank builder has to face it.
  struct InstrumentRate {
    int instrumentId;
    int gainRate;
  };
  constexpr std::array<InstrumentRate, 22> kInstrumentRates = {{
      {1, 3},   {2, 17},  {3, 17},  {4, 3},   {5, 0},   {6, 0},   {7, 13},  {8, 0},
      {9, 13},  {10, 0},  {11, 10}, {12, 0},  {13, 0},  {14, 0},  {15, 0},  {16, 13},
      {17, 0},  {18, 0},  {19, 0},  {20, 17}, {21, 0},  {22, 0},
  }};
  for (const InstrumentRate& instrument : kInstrumentRates) {
    const std::array<std::uint8_t, 8> stored =
        play::ff4InstrumentAdsrFields(instrument.instrumentId);
    const unsigned rate = static_cast<unsigned>(instrument.gainRate);
    const std::uint8_t expectedSustainRate = snes::psxSustainRateForGainRate(rate);
    const std::uint8_t expectedMode = snes::psxSustainModeForGainRate(rate);
    std::printf("  instrument %2d: GAIN %2d -> stored SR %3u mode 0x%02X (matrix %3u / 0x%02X)\n",
                instrument.instrumentId, instrument.gainRate, static_cast<unsigned>(stored[3]),
                static_cast<unsigned>(stored[6]), static_cast<unsigned>(expectedSustainRate),
                static_cast<unsigned>(expectedMode));
    // THE DRIFT-CATCHER. A hardcoded copy in the bank builder passes this while it AGREES; two copies that
    // disagree fail, which is exactly how the FF4 bake and the bank builder were allowed to diverge before
    // the matrix existed. The day the bank builder is refactored to call the matrix this still has to pass
    // (the stored FIELD is the contract either way).
    AKSEQ_CHECK_EQ(stored[3], expectedSustainRate);
    AKSEQ_CHECK_EQ(stored[6], expectedMode);
    // The reverse reading: run the bank builder's own stored envelope back through the matrix and the
    // canonical rate must come out, so the round trip FF4 -> PSX -> FF4 is the identity on FF4's instruments.
    AKSEQ_CHECK_EQ(snes::gainRateForPsxAdsr(stored).gainRate,
                   static_cast<std::uint8_t>(instrument.gainRate));
  }
  // The release is part of the same envelope contract: FF4's note-off is the fixed quick cut, and the header
  // names the number both the make and the import write.
  AKSEQ_CHECK_EQ(play::ff4AdsrFields()[4], snes::kPsxQuickCutReleaseRate);
  AKSEQ_CHECK_EQ(play::ff4InstrumentAdsrFields(1)[4], snes::kPsxQuickCutReleaseRate);
  std::printf("%s [7] bank-builder agreement\n", passFail(failuresBefore));
}

// =====================================================================================================
// [8] THE FF4 PER-INSTRUMENT GAIN READOUT (docs/193)
// =====================================================================================================
//
// FF4's GAIN rate is FIXED CALIBRATION DATA for the game's instrument bank (docs/45 section 3), not a song
// setting: docs/27 section 2/5 records that the driver routine which loads the initial per-voice GAIN byte is
// unlocated, so the app only READS it (the Instruments pane's readout). This pins:
//   * the 22 measured rates, including the holds and the ids outside the table;
//   * that the readout's rate and the ADSR fields the SAME bank plays agree for every instrument (the
//     drift-catcher: a rate edited without its envelope, or the reverse, fails here);
//   * the -60 dB time the readout quotes, computed by the chip law the codec's decay model already uses.
void testFf4GainRateReadout() {
  std::printf("\n[8] FF4 per-instrument GAIN rate readout (docs/193)\n");
  int failuresBefore = akseq::chip::test::g_failures;
  // docs/45 section 3: the three decaying groups, the one slower group, and the holds.
  AKSEQ_CHECK_EQ(play::ff4InstrumentGainRate(1), 3u);   // strings
  AKSEQ_CHECK_EQ(play::ff4InstrumentGainRate(4), 3u);   // harp
  AKSEQ_CHECK_EQ(play::ff4InstrumentGainRate(2), 17u);  // guit
  AKSEQ_CHECK_EQ(play::ff4InstrumentGainRate(3), 17u);  // piano
  AKSEQ_CHECK_EQ(play::ff4InstrumentGainRate(20), 17u); // cuica
  AKSEQ_CHECK_EQ(play::ff4InstrumentGainRate(7), 13u);  // flute
  AKSEQ_CHECK_EQ(play::ff4InstrumentGainRate(9), 13u);  // dbass
  AKSEQ_CHECK_EQ(play::ff4InstrumentGainRate(16), 13u); // crash
  AKSEQ_CHECK_EQ(play::ff4InstrumentGainRate(11), 10u); // bpianostr
  for (const int id : {5, 6, 8, 10, 12, 13, 14, 15, 17, 18, 19, 21, 22}) {
    AKSEQ_CHECK_EQ(play::ff4InstrumentGainRate(id), 0u);  // a rate-0 HOLD, not "unknown"
  }
  // Ids outside 1..22 answer the hold value; the BANK's own unknown marker (0xFF) is what tells them apart,
  // which is why this function cannot be used as an "is this an FF4 row" test.
  AKSEQ_CHECK_EQ(play::ff4InstrumentGainRate(0), 0u);
  AKSEQ_CHECK_EQ(play::ff4InstrumentGainRate(23), 0u);

  // THE READOUT AND THE ENVELOPE THE BANK PLAYS DESCRIBE THE SAME INSTRUMENT. `ff4InstrumentAdsrFields` folds
  // the rate into the PSX sustain-rate/sustain-mode pair (73 for rate 3, 54 for 17, 56 for 13, 60 for 10, and
  // the hold pair 127/1 for rate 0); the grouping must be identical or the pane would say "rate 17" over an
  // instrument the player renders as a rate-13 decay.
  for (int id = 1; id <= 22; ++id) {
    const unsigned rate = play::ff4InstrumentGainRate(id);
    const std::array<std::uint8_t, 8> fields = play::ff4InstrumentAdsrFields(id);
    const std::uint8_t wantedSustainRate =
        rate == 3 ? 73 : rate == 17 ? 54 : rate == 13 ? 56 : rate == 10 ? 60 : 127;
    AKSEQ_CHECK_EQ(fields[3], wantedSustainRate);
    AKSEQ_CHECK_EQ(fields[6], static_cast<std::uint8_t>(rate == 0 ? 1 : 6));
  }

  // THE -60 dB TIME THE READOUT QUOTES: the same chip law the codec's decay model uses, from the 32-entry
  // period table (rate 0 is a HOLD and answers infinity).
  AKSEQ_CHECK(std::isinf(play::ff4GainRateChipLawSilenceMs(0)));
  AKSEQ_CHECK(std::abs(play::ff4GainRateChipLawSilenceMs(3) - 70735.0) < 10.0);   // 10.24 s tau
  AKSEQ_CHECK(std::abs(play::ff4GainRateChipLawSilenceMs(13) - 7074.0) < 5.0);    // 1.024 s tau
  AKSEQ_CHECK(std::abs(play::ff4GainRateChipLawSilenceMs(17) - 2653.0) < 5.0);    // 0.384 s tau
  for (unsigned rate = 1; rate < 31; ++rate) {
    AKSEQ_CHECK(play::ff4GainRateChipLawSilenceMs(rate + 1) < play::ff4GainRateChipLawSilenceMs(rate));
  }
  // The period table saturates at rate 31, so a larger value must clamp rather than read out of bounds.
  AKSEQ_CHECK_EQ(play::ff4GainRateChipLawSilenceMs(32), play::ff4GainRateChipLawSilenceMs(31));
  std::printf("%s [8] per-instrument GAIN readout\n", passFail(failuresBefore));
}

}  // namespace

int main() {
  std::printf("conversion_table: THE SNES <-> PlayStation envelope conversion matrix\n");
  testSustainAnchors();
  testSustainShapeAndInverse();
  testDecayFieldFit();
  testDecayFieldInverse();
  testDocs46ReExport();
  testPsxAdsrReduction();
  testBankBuilderAgreement();
  testFf4GainRateReadout();
  return akseq::chip::test::finish("test_conversion_table");
}
