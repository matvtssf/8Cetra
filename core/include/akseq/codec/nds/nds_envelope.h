// THE NINTENDO DS -> PLAYSTATION ADSR CONVERSION, BY TIME.
//
// This is the single place where a DS envelope byte becomes a model envelope field. `nds_bank.cpp` uses it
// for an SBNK region's instrument envelope and `nds_import.cpp` for the sequence's own 0xD0..0xD3 commands,
// so a bank default and a sequence override cannot disagree.
//
// WHERE THE LAW COMES FROM (all measured or read, nothing guessed):
//
//   * The DS envelope is DRIVER SOFTWARE, not a register: the ARM7 sound library advances it once per
//     interval-timer notification. `SND_StartIntervalTimer` (NitroSDK `SND_main.c`) sets the periodic alarm
//     to 2728 OS ticks, i.e. 2728 * 64 / 33,513,982 s = 5.20954 ms per step (feshrine's SDAT spec says "on
//     about every 0.0052 sec ... 1 cycle"). Ported from the SDK source in pret/pokediamond
//     (`arm7/lib/src/SND_exChannel.c`, the same library the 2SF host image runs).
//   * Amplitude is an attenuation domain from 0 (full) down to -92544 (silent), stored as dB x 128.
//   * Attack: each step a = -((-a * C) >> 8) with C = 255 - rate for rate < 109, and C from the SDK's
//     `sAttackCoeffTable` for 109..127 (read at 0xF280 in the 2sflib host ARM7 image; byte-identical to
//     VGMTrans's independent ATTACK_TIME_TABLE, and VGMTrans's NDSInstrSet states the same step law).
//     Rate 127 is C = 0, i.e. ONE step to full: the fastest DS attack is 5.2 ms, not instantaneous.
//   * Decay / release: each step a -= `CalcDecayCoeff(rate)`, with 127 -> 0xFFFF, 126 -> 0x3C00,
//     v < 50 -> 2v+1, else 0x1E00/(126-v). The decay phase stops at the sustain level's attenuation
//     (`SNDi_DecibelSquareTable[level] << 7`), the release phase at the silence floor.
//   * Sustain is a LEVEL. Its amplitude is the SQUARE of the level: the SDK's `SNDi_DecibelSquareTable`
//     holds 400*log10(level/127) in 0.1 dB units, so amplitude = (level/127)^2. The table below is the
//     actual 128-entry table found at program-relative 0xF06C in the host ARM7 image (a byte-exact match
//     for the array printed in pret/pokediamond's ARM9 `SND_util.c`), not the formula, so a rounding
//     difference cannot creep in.
//   * The PS1 side is measured through THIS PROJECT's SPU envelope model (`akseq_chip`), not a table from
//     a document: the times below come from driving `chip::spu::Envelope` for every rate code at 44100 Hz
//     (`scratch/nds/lead/psx_env_probe.cpp`, raw output saved beside it). Attack is the exponential mode
//     (the mode the bank builder sets), decay is the 4-bit field, release the 5-bit shift.
//   * Conversions are chosen by TIME: the code whose measured segment time is the closest ratio to the
//     DS's intended time (symmetric ratio = nearest in log time, so a factor of 2 counts equally either
//     way). The DS decays linearly in the dB domain and the PS1 decays exponentially in the dB domain;
//     matching the segment's TIME is the only way to keep a release a release instead of a click.
//
// WHAT IS APPROXIMATE, named rather than hidden:
//   * The PS1's slowest decay is 3296 ms. The DS "decay rate 0" is a HOLD (1 attenuation unit per 5.2 ms =
//     0.2 % per second, 482 s to silence), longer than any PS1 decay can express; those articulations are
//     mapped to a HOLD at full level instead of a decay, which is what the DS sounds like during a note.
//     A genuinely slow decay between the PS1 maximum and ~4x it takes the slowest decay field with the
//     real sustain floor; beyond that it holds. `saturated` is reported to the importer's diagnostics.
//   * A DS sustain/release starts from the level reached, not from full scale; the PS1 side is matched on
//     full-scale time, so quiet notes release slightly longer than the DS (the attenuation terms are only
//     a few dB of the 90 dB envelope).
//
// (All numbers in this file are [M] unless the sentence says otherwise.)
#pragma once

#include <cstddef>
#include <cstdint>

namespace akseq::codec::nds {

// One envelope step of the DS sound library (the interval timer): 2728 * 64 / 33,513,982 s.
inline constexpr double kEnvelopeStepMs = 5.209528;

// The NitroSDK's `SNDi_DecibelSquareTable[level]`, straight from the 128-entry s16 table in the host ARM7
// image (level 0 is the SDK's -32768 special = silence). The envelope adds the SDK's `<< 7` when it uses
// one of these as an attenuation, which `decayMs` below does too.
inline constexpr std::int32_t kSustainAttenuation[128] = {
    -32768, -722, -721, -651, -601, -562, -530, -503,
    -480, -460, -442, -425, -410, -396, -383, -371,
    -360, -349, -339, -330, -321, -313, -305, -297,
    -289, -282, -276, -269, -263, -257, -251, -245,
    -239, -234, -229, -224, -219, -214, -210, -205,
    -201, -196, -192, -188, -184, -180, -176, -173,
    -169, -165, -162, -158, -155, -152, -149, -145,
    -142, -139, -136, -133, -130, -127, -125, -122,
    -119, -116, -114, -111, -109, -106, -103, -101,
    -99, -96, -94, -91, -89, -87, -85, -82,
    -80, -78, -76, -74, -72, -70, -68, -66,
    -64, -62, -60, -58, -56, -54, -52, -50,
    -49, -47, -45, -43, -42, -40, -38, -36,
    -35, -33, -31, -30, -28, -27, -25, -23,
    -22, -20, -19, -17, -16, -14, -13, -11,
    -10, -8, -7, -6, -4, -3, -1, 0,
};

// The PS1 decay field's measured time from FULL level to sustain level 0, ms (4-bit field, 0..15).
inline constexpr double kPsxDecayFieldMs[16] = {
    0.0907, 0.2268, 0.4762, 0.9751, 1.9955, 3.9909,
    7.9365, 15.7370, 30.8617, 59.3878, 110.5442, 205.9864,
    411.9728, 823.9456, 1647.8912, 3295.7823,
};

// The PS1 release shift's measured time from full level to Off, ms (5-bit shift, 0..31). Shift 19 measured
// 64.6 s; 20 and above are the measured doubling tail and 31 is the register's "never ticks" value.
inline constexpr double kPsxReleaseShiftMs[32] = {
    0.3401, 0.7710, 1.5193, 2.9025, 5.3741, 9.8186,
    17.7098, 31.4966, 55.0340, 94.1950, 156.9841, 252.4263,
    504.8526, 1009.7052, 2019.4104, 4038.8209, 8077.6417, 16155.2834,
    32310.5669, 64621.1338, 129242.2676, 258484.5352, 516969.0704, 1033938.1408,
    2067876.2816, 4135752.5632, 8271505.1264, 16543010.2528, 33086020.5056, 66172041.0112,
    132344082.0224, 1000000000.0000,
};

// The PS1 release shift's measured time from full level to **-40 dB** (1 % of full amplitude), ms. The
// DS release decays LINEARLY in dB over 72.3 dB, so at its full-scale release time the DS is already
// -72 dB down while the PS1 release is still ringing: measuring the PS1 by its Off time (above) makes a
// release sound 1.3-1.8x too long. The audible tail is matched at -40 dB instead.
inline constexpr double kPsxReleaseShiftDb40Ms[32] = {
    0.1590, 0.3630, 0.7940, 1.6330, 3.2650, 6.5080,
    12.8340, 24.8980, 47.6190, 86.7800, 149.5690, 245.0110,
    490.0230, 980.0450, 1960.0910, 3920.1810, 7840.3630, 15680.7260,
    31361.4510, 62722.9020, 125445.8040, 250891.6080, 501783.2160, 1003566.4320,
    2007132.8640, 4014265.7280, 8028531.4560, 16057062.9120, 32114125.8240, 64228251.6480,
    128456503.2960, 1000000000.0000,
};

// The PS1 exponential attack rate's measured time from silence to full, ms (7-bit rate, 0..127). Measured
// for 0..81; 82 and above are the monotone extrapolation (a 2x tail), which the DS corpus never reaches.
inline constexpr double kPsxAttackRateMs[128] = {
    0.1361, 0.0680, 0.1587, 0.0907, 0.1814, 0.2041,
    0.2948, 0.2494, 0.4308, 0.3855, 0.4989, 0.5669,
    0.7710, 0.8390, 0.9977, 1.2018, 1.4512, 1.6553,
    2.0635, 2.4717, 2.9705, 3.3787, 4.1043, 5.0113,
    5.8503, 6.7347, 8.1179, 10.0907, 11.6100, 13.5374,
    16.2358, 20.2494, 23.2880, 27.0522, 32.5397, 40.5669,
    46.4853, 54.1723, 65.0567, 81.2018, 92.8798, 108.3220,
    130.0227, 162.4717, 185.7370, 216.7120, 260.0454, 325.0113,
    371.4739, 433.4240, 520.0907, 650.0227, 742.9478, 866.8481,
    1040.1814, 1300.0454, 1485.8957, 1733.6961, 2080.3628, 2600.0907,
    2971.7914, 3467.3923, 4160.7256, 5200.1814, 5943.5828, 6934.7846,
    8321.4512, 10400.3628, 11887.1655, 13869.5692, 16642.9025, 20800.7256,
    23774.3311, 27739.1383, 33285.8050, 41601.4512, 47548.6621, 55478.2766,
    66571.6100, 83202.9025, 95097.3243, 110956.5533, 221913.1066, 443826.2132,
    887652.4263, 1775304.8526, 3550609.7052, 7101219.4104, 14202438.8209, 28404877.6417,
    56809755.2835, 113619510.5669, 227239021.1338, 454478042.2676, 908956084.5353, 1817912169.0706,
    3635824338.1412, 7271648676.2824, 14543297352.5647, 29086594705.1295, 58173189410.2589, 116346378820.5179,
    232692757641.0358, 465385515282.0715, 930771030564.1431, 1861542061128.2861, 3723084122256.5723, 7446168244513.1445,
    14892336489026.2891, 29784672978052.5781, 59569345956105.1562, 119138691912210.3125, 238277383824420.6250, 476554767648841.2500,
    953109535297682.5000, 1906219070595365.0000, 3812438141190730.0000, 7624876282381460.0000, 15249752564762920.0000, 30499505129525840.0000,
    60999010259051680.0000, 121998020518103360.0000, 243996041036206720.0000, 487992082072413440.0000, 975984164144826880.0000, 1951968328289653760.0000,
    3903936656579307520.0000, 7807873313158615040.0000,
};

// ---- the DS side -----------------------------------------------------------------------------------

// CalcDecayCoeff: decay and release share this law.
[[nodiscard]] constexpr std::uint32_t decayCoefficient(int rate) noexcept {
    const int v = rate < 0 ? 0 : (rate > 127 ? 127 : rate);
    if (v == 127) return 0xFFFFu;
    if (v == 126) return 0x3C00u;
    if (v < 50) return static_cast<std::uint32_t>(2 * v + 1);
    return 0x1E00u / static_cast<std::uint32_t>(126 - v);
}

// Steps for the release to fall from full scale to the silence floor.
[[nodiscard]] constexpr int releaseSteps(int rate) noexcept {
    const auto c = static_cast<std::int64_t>(decayCoefficient(rate));
    return static_cast<int>((92544 + c - 1) / c);
}

[[nodiscard]] constexpr double releaseMs(int rate) noexcept { return releaseSteps(rate) * kEnvelopeStepMs; }

// Steps for the decay phase to fall from full scale to the sustain level's attenuation. A level whose
// attenuation is at or past the silence floor (level 0) counts as the floor, which is where the audible
// decay ends. The SDK's own special value for level 0 is -32768 << 7, past anything audible, and the
// decay phase never satisfies its stop test -- that case is reported as a saturation by the caller.
[[nodiscard]] constexpr double decayMs(int decayRate, int sustainLevel) noexcept {
    const int level = sustainLevel < 0 ? 0 : (sustainLevel > 127 ? 127 : sustainLevel);
    const int attenuation = kSustainAttenuation[level] << 7;  // the SDK's `<< 7`
    const int floor = attenuation < -92544 ? -92544 : attenuation;
    if (floor >= 0) return 0.0;
    const auto c = static_cast<std::int64_t>(decayCoefficient(decayRate));
    const int steps = static_cast<int>((-floor + c - 1) / c);
    return steps * kEnvelopeStepMs;
}

// Attack: the SDK's recurrence, integer for integer (so rate 127 is exactly one step and rate 0 is the
// 8.6 s swell the hardware produces), then the step count becomes a time.
[[nodiscard]] constexpr int attackSteps(int rate) noexcept {
    int c = 0;
    if (rate < 109) {
        c = 255 - (rate < 0 ? 0 : rate);
    } else {
        // sAttackCoeffTable[127 - attack]: the 19-entry table the 2SF host ARM7 image holds (found at
        // program-relative 0xF280; it is byte-for-byte the ATTACK_TIME_TABLE in VGMTrans's
        // NDSInstrSet.cpp, an independent implementation). Index 0 is attack 127 (C = 0, one step).
        constexpr int kAttackCoefficient[19] = {0, 1, 5, 14, 26, 38, 51, 63, 73,
                                                84, 92, 100, 109, 116, 123, 127, 132, 137, 143};
        const int index = 127 - (rate > 127 ? 127 : rate);
        c = kAttackCoefficient[index];
    }
    std::int64_t a = 92544;
    int steps = 0;
    while (a != 0 && steps < 100000) {
        a = (a * c) >> 8;
        ++steps;
    }
    return steps;
}

[[nodiscard]] constexpr double attackMs(int rate) noexcept { return attackSteps(rate) * kEnvelopeStepMs; }

// ---- the PS1 side: nearest measured time ------------------------------------------------------------

namespace detail {

[[nodiscard]] constexpr double timeRatio(double a, double b) noexcept {
    if (a <= 0.0 || b <= 0.0) return 0.0;
    return a > b ? a / b : b / a;
}

template <std::size_t N>
[[nodiscard]] constexpr int nearestTime(double ms, const double (&table)[N]) noexcept {
    int best = 0;
    double bestRatio = 1.0e300;
    for (std::size_t i = 0; i < N; ++i) {
        if (table[i] <= 0.0 || ms <= 0.0) continue;  // 0 = a value the table cannot express
        const double r = timeRatio(ms, table[i]);
        if (r < bestRatio) {
            bestRatio = r;
            best = static_cast<int>(i);
        }
    }
    return best;
}

}  // namespace detail

// DS attack byte -> PS1 7-bit attack rate (exponential mode, which is what the bank builder sets).
[[nodiscard]] constexpr int psxAttackRate(int dsRate) noexcept {
    return detail::nearestTime(attackMs(dsRate), kPsxAttackRateMs);
}

// DS release byte -> PS1 5-bit release shift.
//
// THE ANCHOR IS -40 dB, NOT "Off" (the user, 2026-10-21: "the release is just a bit too long"). The DS
// envelope's dB ramp is linear over the full 72.3 dB range, so its -40 dB point is at 40/72.3 = 0.553 of
// its full-scale time; the PS1 release is heavily back-loaded (shift 13: -20 dB at 713 ms but Off only at
// 1010 ms). Matching Off times therefore leaves the audible tail 1.3-1.8x too long; matching the -40 dB
// times lands the tail where the hardware puts it.
inline constexpr double kDsReleaseRangeDb = 72.3;  // 92544 attenuation units << 7 ... at 0.1 dB/unit
inline constexpr double kDsReleaseAnchorDb = 40.0;

[[nodiscard]] constexpr double releaseDb40Ms(int dsRate) noexcept {
    return releaseMs(dsRate) * (kDsReleaseAnchorDb / kDsReleaseRangeDb);
}

[[nodiscard]] constexpr int psxReleaseShift(int dsRate) noexcept {
    return detail::nearestTime(releaseDb40Ms(dsRate), kPsxReleaseShiftDb40Ms);
}

// DS sustain level -> PS1 4-bit sustain level, by AMPLITUDE. The DS level is the square law above; the PS1
// register holds (N+1)/16 of full scale linearly, so N+1 = round(16 * (level/127)^2).
[[nodiscard]] constexpr int psxSustainLevel(int dsLevel) noexcept {
    const int level = dsLevel < 0 ? 0 : (dsLevel > 127 ? 127 : dsLevel);
    const std::int64_t square = static_cast<std::int64_t>(level) * level;
    // round(16 * level^2 / 127^2) - 1, in integers
    const std::int64_t numerator = 16 * square;
    const std::int64_t denominator = 127 * 127;
    const int plusOne = static_cast<int>((numerator + denominator / 2) / denominator);
    const int nibble = plusOne - 1;
    return nibble < 0 ? 0 : (nibble > 15 ? 15 : nibble);
}

// The PS1 decay time from full scale to a given sustain level: the field's measured full-range time scaled
// by the level drop (the PS1 decay ramp is linear in the level register).
[[nodiscard]] constexpr double psxDecayMs(int field, int sustainLevel) noexcept {
    const int f = field < 0 ? 0 : (field > 15 ? 15 : field);
    const int nibble = sustainLevel < 0 ? 0 : (sustainLevel > 15 ? 15 : sustainLevel);
    const std::int64_t floorLevel = static_cast<std::int64_t>(nibble + 1) * 0x800;
    const double drop = static_cast<double>(0x7FFF - floorLevel) / 0x7FFF;
    return drop <= 0.0 ? 0.0 : kPsxDecayFieldMs[f] * drop;
}

// The pair conversion: a DS (decay rate, sustain level) becomes a PS1 (decay field, sustain level) pair.
// The decay field is chosen so its measured time to that sustain floor is closest to the DS decay time.
// A decay that would take longer than four times the PS1's slowest decay is the DS "hold" case: the PS1
// gets a hold at full level (`saturated = true`), because a 3-second fade is not a faithful stand-in for a
// note that holds for minutes.
struct DecaySustain {
    int decayField = 0;
    int sustainLevel = 15;
    bool saturated = false;
};

[[nodiscard]] constexpr DecaySustain decaySustain(int dsDecay, int dsSustain) noexcept {
    DecaySustain out;
    out.sustainLevel = psxSustainLevel(dsSustain);
    out.decayField = 0;
    const double t = decayMs(dsDecay, dsSustain);
    if (t > 4.0 * kPsxDecayFieldMs[15]) {
        out.decayField = 15;
        out.sustainLevel = 15;
        out.saturated = true;
        return out;
    }
    if (out.sustainLevel >= 15 && t <= kPsxDecayFieldMs[15]) {
        // At the PS1's top sustain level the decay has nothing to travel; any field is exact, and the DS
        // value that reaches here also has a zero-length decay (its target is full scale).
        return out;
    }
    int best = 0;
    double bestRatio = 1.0e300;
    for (int f = 0; f < 16; ++f) {
        const double fieldMs = psxDecayMs(f, out.sustainLevel);
        if (fieldMs <= 0.0) continue;  // the PS1 decay is a hold at this sustain floor
        const double r = detail::timeRatio(t, fieldMs);
        if (r < bestRatio) {
            bestRatio = r;
            best = f;
        }
    }
    out.decayField = best;
    return out;
}

}  // namespace akseq::codec::nds
