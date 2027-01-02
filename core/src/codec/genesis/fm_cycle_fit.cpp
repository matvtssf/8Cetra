#include "fm_cycle_fit.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <complex>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <numeric>
#include <vector>

namespace akseq::codec::genesis {
namespace {

constexpr double kPi = 3.14159265358979323846;
constexpr double kEps = 1.0e-12;
constexpr int kPhaseLen = 1024;
constexpr int kVolMaxLevel = 0x1FFF;
constexpr int kMaxMultiple = 30;
constexpr int kTimbreSize = 10;
constexpr int kFbIndex = 8;
constexpr int kAlgIndex = 9;

constexpr int kAlgorithmRouting[8][6] = {
    {1, 2, 3, 0, 0, 0},  // 0: 1>2>3>4
    {0, 5, 3, 0, 0, 0},  // 1: (1+2)>3>4
    {0, 2, 6, 0, 0, 0},  // 2: (1+(2>3))>4
    {1, 0, 7, 0, 0, 0},  // 3: ((1>2)+3)>4
    {1, 0, 3, 0, 1, 0},  // 4: (1>2)+(3>4)
    {1, 1, 1, 0, 1, 1},  // 5: (1>2)+(1>3)+(1>4)
    {1, 0, 0, 0, 1, 1},  // 6: (1>2)+3+4
    {0, 0, 0, 1, 1, 1},  // 7: 1+2+3+4
};

constexpr std::uint8_t kAlgorithmCarrierMask[8] = {
    0x08u, 0x08u, 0x08u, 0x08u, 0x0Au, 0x0Eu, 0x0Eu, 0x0Fu};

constexpr int kLogSinRom[256] = {
    0x859, 0x6c3, 0x607, 0x58b, 0x52e, 0x4e4, 0x4a6, 0x471,
    0x443, 0x41a, 0x3f5, 0x3d3, 0x3b5, 0x398, 0x37e, 0x365,
    0x34e, 0x339, 0x324, 0x311, 0x2ff, 0x2ed, 0x2dc, 0x2cd,
    0x2bd, 0x2af, 0x2a0, 0x293, 0x286, 0x279, 0x26d, 0x261,
    0x256, 0x24b, 0x240, 0x236, 0x22c, 0x222, 0x218, 0x20f,
    0x206, 0x1fd, 0x1f5, 0x1ec, 0x1e4, 0x1dc, 0x1d4, 0x1cd,
    0x1c5, 0x1be, 0x1b7, 0x1b0, 0x1a9, 0x1a2, 0x19b, 0x195,
    0x18f, 0x188, 0x182, 0x17c, 0x177, 0x171, 0x16b, 0x166,
    0x160, 0x15b, 0x155, 0x150, 0x14b, 0x146, 0x141, 0x13c,
    0x137, 0x133, 0x12e, 0x129, 0x125, 0x121, 0x11c, 0x118,
    0x114, 0x10f, 0x10b, 0x107, 0x103, 0x0ff, 0x0fb, 0x0f8,
    0x0f4, 0x0f0, 0x0ec, 0x0e9, 0x0e5, 0x0e2, 0x0de, 0x0db,
    0x0d7, 0x0d4, 0x0d1, 0x0cd, 0x0ca, 0x0c7, 0x0c4, 0x0c1,
    0x0be, 0x0bb, 0x0b8, 0x0b5, 0x0b2, 0x0af, 0x0ac, 0x0a9,
    0x0a7, 0x0a4, 0x0a1, 0x09f, 0x09c, 0x099, 0x097, 0x094,
    0x092, 0x08f, 0x08d, 0x08a, 0x088, 0x086, 0x083, 0x081,
    0x07f, 0x07d, 0x07a, 0x078, 0x076, 0x074, 0x072, 0x070,
    0x06e, 0x06c, 0x06a, 0x068, 0x066, 0x064, 0x062, 0x060,
    0x05e, 0x05c, 0x05b, 0x059, 0x057, 0x055, 0x053, 0x052,
    0x050, 0x04e, 0x04d, 0x04b, 0x04a, 0x048, 0x046, 0x045,
    0x043, 0x042, 0x040, 0x03f, 0x03e, 0x03c, 0x03b, 0x039,
    0x038, 0x037, 0x035, 0x034, 0x033, 0x031, 0x030, 0x02f,
    0x02e, 0x02d, 0x02b, 0x02a, 0x029, 0x028, 0x027, 0x026,
    0x025, 0x024, 0x023, 0x022, 0x021, 0x020, 0x01f, 0x01e,
    0x01d, 0x01c, 0x01b, 0x01a, 0x019, 0x018, 0x017, 0x017,
    0x016, 0x015, 0x014, 0x014, 0x013, 0x012, 0x011, 0x011,
    0x010, 0x00f, 0x00f, 0x00e, 0x00d, 0x00d, 0x00c, 0x00c,
    0x00b, 0x00a, 0x00a, 0x009, 0x009, 0x008, 0x008, 0x007,
    0x007, 0x007, 0x006, 0x006, 0x005, 0x005, 0x005, 0x004,
    0x004, 0x004, 0x003, 0x003, 0x003, 0x002, 0x002, 0x002,
    0x002, 0x001, 0x001, 0x001, 0x001, 0x001, 0x001, 0x001,
    0x000, 0x000, 0x000, 0x000, 0x000, 0x000, 0x000, 0x000,
};

constexpr int kExpRom[256] = {
    0x000, 0x003, 0x006, 0x008, 0x00b, 0x00e, 0x011, 0x014,
    0x016, 0x019, 0x01c, 0x01f, 0x022, 0x025, 0x028, 0x02a,
    0x02d, 0x030, 0x033, 0x036, 0x039, 0x03c, 0x03f, 0x042,
    0x045, 0x048, 0x04b, 0x04e, 0x051, 0x054, 0x057, 0x05a,
    0x05d, 0x060, 0x063, 0x066, 0x069, 0x06c, 0x06f, 0x072,
    0x075, 0x078, 0x07b, 0x07e, 0x082, 0x085, 0x088, 0x08b,
    0x08e, 0x091, 0x094, 0x098, 0x09b, 0x09e, 0x0a1, 0x0a4,
    0x0a8, 0x0ab, 0x0ae, 0x0b1, 0x0b5, 0x0b8, 0x0bb, 0x0be,
    0x0c2, 0x0c5, 0x0c8, 0x0cc, 0x0cf, 0x0d2, 0x0d6, 0x0d9,
    0x0dc, 0x0e0, 0x0e3, 0x0e7, 0x0ea, 0x0ed, 0x0f1, 0x0f4,
    0x0f8, 0x0fb, 0x0ff, 0x102, 0x106, 0x109, 0x10c, 0x110,
    0x114, 0x117, 0x11b, 0x11e, 0x122, 0x125, 0x129, 0x12c,
    0x130, 0x134, 0x137, 0x13b, 0x13e, 0x142, 0x146, 0x149,
    0x14d, 0x151, 0x154, 0x158, 0x15c, 0x160, 0x163, 0x167,
    0x16b, 0x16f, 0x172, 0x176, 0x17a, 0x17e, 0x181, 0x185,
    0x189, 0x18d, 0x191, 0x195, 0x199, 0x19c, 0x1a0, 0x1a4,
    0x1a8, 0x1ac, 0x1b0, 0x1b4, 0x1b8, 0x1bc, 0x1c0, 0x1c4,
    0x1c8, 0x1cc, 0x1d0, 0x1d4, 0x1d8, 0x1dc, 0x1e0, 0x1e4,
    0x1e8, 0x1ec, 0x1f0, 0x1f5, 0x1f9, 0x1fd, 0x201, 0x205,
    0x209, 0x20e, 0x212, 0x216, 0x21a, 0x21e, 0x223, 0x227,
    0x22b, 0x230, 0x234, 0x238, 0x23c, 0x241, 0x245, 0x249,
    0x24e, 0x252, 0x257, 0x25b, 0x25f, 0x264, 0x268, 0x26d,
    0x271, 0x276, 0x27a, 0x27f, 0x283, 0x288, 0x28c, 0x291,
    0x295, 0x29a, 0x29e, 0x2a3, 0x2a8, 0x2ac, 0x2b1, 0x2b5,
    0x2ba, 0x2bf, 0x2c4, 0x2c8, 0x2cd, 0x2d2, 0x2d6, 0x2db,
    0x2e0, 0x2e5, 0x2e9, 0x2ee, 0x2f3, 0x2f8, 0x2fd, 0x302,
    0x306, 0x30b, 0x310, 0x315, 0x31a, 0x31f, 0x324, 0x329,
    0x32e, 0x333, 0x338, 0x33d, 0x342, 0x347, 0x34c, 0x351,
    0x356, 0x35b, 0x360, 0x365, 0x36a, 0x370, 0x375, 0x37a,
    0x37f, 0x384, 0x38a, 0x38f, 0x394, 0x399, 0x39f, 0x3a4,
    0x3a9, 0x3ae, 0x3b4, 0x3b9, 0x3bf, 0x3c4, 0x3c9, 0x3cf,
    0x3d4, 0x3da, 0x3df, 0x3e4, 0x3ea, 0x3ef, 0x3f5, 0x3fa,
};

struct RomTables {
  std::array<int, kPhaseLen> wave{};
  std::array<int, kVolMaxLevel + 1> vol{};
  RomTables() {
    for (int i = 0; i < kPhaseLen; ++i) {
      const int quarter = (i & 0x100) ? ((~i) & 0xFF) : (i & 0xFF);
      const int att = kLogSinRom[quarter];
      const int sign = (i >> 9) & 1;
      wave[static_cast<std::size_t>(i)] = att | (sign << 15);
    }
    for (int level = 0; level <= kVolMaxLevel; ++level) {
      vol[static_cast<std::size_t>(level)] =
          ((kExpRom[(level & 0xFF) ^ 0xFF] | 0x400) << 2) >> (level >> 8);
    }
  }
};

const RomTables& romTables() {
  static const RomTables t;
  return t;
}

inline int multipleOf(int mul) noexcept {
  const int doubled = mul * 2;
  return doubled == 0 ? 1 : doubled;
}

inline bool isCarrier(int alg, int op) noexcept {
  return (kAlgorithmCarrierMask[alg & 7] & (1u << op)) != 0u;
}

struct Rng {
  std::uint32_t s = 0x2612u;
  explicit Rng(std::uint32_t seed) : s(seed == 0u ? 0x9E3779B9u : seed) {}
  std::uint32_t next() noexcept {
    std::uint32_t x = s;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    s = x;
    return x;
  }
  double uniform01() noexcept { return static_cast<double>(next() & 0xFFFFFFu) / 16777216.0; }
  int range(int lo, int hi) noexcept {
    if (hi <= lo) return lo;
    return lo + static_cast<int>(next() % static_cast<std::uint32_t>(hi - lo + 1));
  }
};

using Timbre = std::array<int, kTimbreSize>;

void normaliseCarrierTls(Timbre& t) noexcept {
  const int alg = t[kAlgIndex] & 7;
  int cmin = 127;
  for (int op = 0; op < 4; ++op) {
    if (isCarrier(alg, op)) cmin = std::min(cmin, t[static_cast<std::size_t>(4 + op)]);
  }
  double peakSum = 0.0;
  for (int op = 0; op < 4; ++op) {
    if (isCarrier(alg, op)) {
      const int relTl = std::max(0, t[static_cast<std::size_t>(4 + op)] - cmin);
      peakSum += std::pow(10.0, -0.75 * static_cast<double>(relTl) / 20.0);
    }
  }
  int headroomTl = 0;
  if (peakSum > 1.02) {
    headroomTl = std::clamp(
        static_cast<int>(std::ceil(20.0 * std::log10(peakSum) / 0.75)), 0, 20);
  }
  const int shift = cmin - headroomTl;
  if (shift == 0) return;
  for (int op = 0; op < 4; ++op) {
    if (isCarrier(alg, op)) {
      t[static_cast<std::size_t>(4 + op)] =
          std::clamp(t[static_cast<std::size_t>(4 + op)] - shift, 0, 127);
    }
  }
}

void forceAudible(Timbre& t) noexcept {
  const int alg = t[kAlgIndex] & 7;
  bool silent = true;
  for (int op = 0; op < 4; ++op) {
    if (isCarrier(alg, op) && t[static_cast<std::size_t>(4 + op)] <= 100) {
      silent = false;
      break;
    }
  }
  if (!silent) return;
  for (int op = 0; op < 4; ++op) {
    if (isCarrier(alg, op)) t[static_cast<std::size_t>(4 + op)] = 0;
  }
}

void fftInPlace(std::vector<std::complex<double>>& a, const std::vector<int>& bitrev,
                const std::vector<std::complex<double>>& tw, double invN) {
  const int n = static_cast<int>(a.size());
  for (int i = 0; i < n; ++i) {
    const int r = bitrev[static_cast<std::size_t>(i)];
    if (r > i) std::swap(a[static_cast<std::size_t>(i)], a[static_cast<std::size_t>(r)]);
  }
  for (int len = 2; len <= n; len <<= 1) {
    const int half = len >> 1;
    const int step = n / len;
    for (int base = 0; base < n; base += len) {
      for (int j = 0; j < half; ++j) {
        const std::complex<double> u = a[static_cast<std::size_t>(base + j)];
        const std::complex<double> v =
            a[static_cast<std::size_t>(base + j + half)] * tw[static_cast<std::size_t>(j * step)];
        a[static_cast<std::size_t>(base + j)] = u + v;
        a[static_cast<std::size_t>(base + j + half)] = u - v;
      }
    }
  }
  const int bins = n / 2 + 1;
  for (int k = 0; k < bins; ++k) a[static_cast<std::size_t>(k)] *= invN;
}

struct ScoreTerm {
  double total = 1.0e9;
  double magnitudeDb = 100.0;
  double correlation = 0.0;
  double outOfBandDb = 0.0;
};

class FastCycleScorer {
 public:
  FastCycleScorer(const std::vector<double>& targetCycle, const CycleFitConfig& cfg)
      : cfg_(cfg), targetPoints_(static_cast<int>(targetCycle.size())) {
    const int halfTarget = std::max(1, targetPoints_ / 2);
    const int needed = std::max(4 * halfTarget, 64);
    int pts = 64;
    while (pts < needed) pts *= 2;
    points_ = std::min(std::max(pts, cfg_.points), 512);
    fundInc_ = (1 << 20) / points_;
    hc_ = std::min(halfTarget, points_ / 2);

    // Target DFT bins 1..hc_
    targetDb_.assign(static_cast<std::size_t>(hc_), -120.0);
    std::vector<double> amp(static_cast<std::size_t>(hc_), 0.0);
    double sum2 = 0.0;
    double maxAmp = 0.0;
    for (int k = 1; k <= hc_; ++k) {
      double re = 0.0;
      double im = 0.0;
      for (int t = 0; t < targetPoints_; ++t) {
        const double ang = -2.0 * kPi * k * t / targetPoints_;
        re += targetCycle[static_cast<std::size_t>(t)] * std::cos(ang);
        im += targetCycle[static_cast<std::size_t>(t)] * std::sin(ang);
      }
      const double a = 2.0 * std::hypot(re, im) / std::max(1, targetPoints_);
      amp[static_cast<std::size_t>(k - 1)] = a;
      sum2 += a * a;
      maxAmp = std::max(maxAmp, a);
    }
    const double rms = std::max(std::sqrt(sum2), kEps);
    double highSum2 = 0.0;
    for (int k = 7; k < hc_; ++k) {
      const double a = amp[static_cast<std::size_t>(k)];
      highSum2 += a * a;
    }
    targetHighRatio_ = sum2 > kEps ? highSum2 / sum2 : 0.0;
    magWeight_.assign(static_cast<std::size_t>(hc_), 0.0);
    double wSum = 0.0;
    for (int k = 0; k < hc_; ++k) {
      targetDb_[static_cast<std::size_t>(k)] =
          20.0 * std::log10(std::max(amp[static_cast<std::size_t>(k)], kEps) / rms);
      const bool active = targetDb_[static_cast<std::size_t>(k)] > cfg_.dbFloor &&
                          !(k == hc_ - 1 && targetPoints_ % 2 == 0);
      if (active) {
        const double w = 1.0 / (1.0 + 0.08 * static_cast<double>(k));
        magWeight_[static_cast<std::size_t>(k)] = w;
        wSum += w;
      }
    }
    weightTotal_ = std::max(wSum, kEps);

    // Centred, unit-norm target cycle for polarity-invariant correlation.
    targetCentred_.assign(static_cast<std::size_t>(targetPoints_), 0.0);
    const double mean = std::accumulate(targetCycle.begin(), targetCycle.end(), 0.0) /
                        std::max(1, targetPoints_);
    double tnorm2 = 0.0;
    for (int t = 0; t < targetPoints_; ++t) {
      const double v = targetCycle[static_cast<std::size_t>(t)] - mean;
      targetCentred_[static_cast<std::size_t>(t)] = v;
      tnorm2 += v * v;
    }
    const double tnorm = std::max(std::sqrt(tnorm2), kEps);
    for (double& v : targetCentred_) v /= tnorm;

    // Fold matrix (harmonics 1..foldCols -> targetPoints_)
    const int half = targetPoints_ / 2;
    const int kmax = std::min(half, points_ / 2);
    foldKmax_ = kmax;
    foldCols_ = (kmax < half) ? kmax : std::max(0, kmax - 1);
    foldCos_.assign(static_cast<std::size_t>(foldCols_ * targetPoints_), 0.0);
    foldSin_.assign(static_cast<std::size_t>(foldCols_ * targetPoints_), 0.0);
    for (int j = 0; j < foldCols_; ++j) {
      const int idx = j + 1;
      for (int t = 0; t < targetPoints_; ++t) {
        const double ang = 2.0 * kPi * static_cast<double>(t) * idx / targetPoints_;
        foldCos_[static_cast<std::size_t>(j * targetPoints_ + t)] = std::cos(ang);
        foldSin_[static_cast<std::size_t>(j * targetPoints_ + t)] = std::sin(ang);
      }
    }
    ensureWindow(points_);
    ensureWindow(points_ * 2);
  }

  ScoreTerm score(const Timbre& raw) const {
    ++evaluations;
    Timbre t = raw;
    bool doubling = false;
    for (int op = 0; op < 4; ++op) {
      if (t[static_cast<std::size_t>(op)] == 0 && t[static_cast<std::size_t>(4 + op)] < 127) {
        doubling = true;
        break;
      }
    }
    normaliseCarrierTls(t);
    const int length = doubling ? points_ * 2 : points_;
    const Window& win = doubling ? win2_ : win1_;
    const RomTables& rom = romTables();

    const int alg = t[kAlgIndex] & 7;
    const int* rt = kAlgorithmRouting[alg];
    const int in2 = rt[0], in3 = rt[1], in4 = rt[2];
    const int s1 = rt[3], s2 = rt[4], s3 = rt[5];
    const int ls[4] = {t[4] << 5, t[5] << 5, t[6] << 5, t[7] << 5};
    const int fbv = t[kFbIndex] & 7;
    const int* ph[4];
    for (int op = 0; op < 4; ++op) {
      const int mult = multipleOf(t[static_cast<std::size_t>(op)]);
      ph[op] = &win.phase[static_cast<std::size_t>((mult - 1) * length)];
    }

    auto& slots = scratchSlots_;
    const std::size_t lenSz = static_cast<std::size_t>(length);
    if (slots.size() < 8u * lenSz) slots.resize(8u * lenSz);
    std::fill(slots.begin(), slots.begin() + static_cast<std::ptrdiff_t>(lenSz), 0);

    // Operator 1 (with 6 settle periods when feedback > 0)
    int* out1 = &slots[lenSz];
    if (fbv > 0) {
      const int shift = 10 - fbv;
      const int total = length * 7;
      const int start = total - length;
      int mem0 = 0, mem1 = 0, prev = 0;
      for (int n = 0; n < total; ++n) {
        mem0 = mem1;
        mem1 = prev;
        const int opmod = (mem0 + mem1) >> shift;
        const int wf = rom.wave[static_cast<std::size_t>((ph[0][n % length] + opmod) & 0x3FF)];
        int level = (wf & 0x7FFF) + ls[0];
        if (level > kVolMaxLevel) level = kVolMaxLevel;
        const int v = rom.vol[static_cast<std::size_t>(level)];
        prev = (wf & 0x8000) ? -v : v;
        if (n >= start) out1[n - start] = prev;
      }
    } else {
      for (int i = 0; i < length; ++i) {
        const int wf = rom.wave[static_cast<std::size_t>(ph[0][i] & 0x3FF)];
        int level = (wf & 0x7FFF) + ls[0];
        if (level > kVolMaxLevel) level = kVolMaxLevel;
        const int v = rom.vol[static_cast<std::size_t>(level)];
        out1[i] = (wf & 0x8000) ? -v : v;
      }
    }

    auto evalOp = [&](int op, int inSlot, int* dst) {
      const int* mod = &slots[static_cast<std::size_t>(inSlot) * lenSz];
      const int* base = ph[op];
      for (int i = 0; i < length; ++i) {
        const int wf = rom.wave[static_cast<std::size_t>((base[i] + (mod[i] >> 1)) & 0x3FF)];
        int level = (wf & 0x7FFF) + ls[op];
        if (level > kVolMaxLevel) level = kVolMaxLevel;
        const int v = rom.vol[static_cast<std::size_t>(level)];
        dst[i] = (wf & 0x8000) ? -v : v;
      }
    };

    int* out2 = &slots[2u * lenSz];
    evalOp(1, in2, out2);
    int* out12 = &slots[5u * lenSz];
    for (int i = 0; i < length; ++i) out12[i] = out1[i] + out2[i];

    int* out3 = &slots[3u * lenSz];
    evalOp(2, in3, out3);
    int* out13 = &slots[6u * lenSz];
    int* out23 = &slots[7u * lenSz];
    for (int i = 0; i < length; ++i) {
      out13[i] = out1[i] + out3[i];
      out23[i] = out2[i] + out3[i];
    }

    if (scratchOut4_.size() < lenSz) scratchOut4_.resize(lenSz);
    evalOp(3, in4, scratchOut4_.data());

    if (scratchFft_.size() != lenSz) scratchFft_.resize(lenSz);
    int clippedSamples = 0;
    for (int i = 0; i < length; ++i) {
      int res = scratchOut4_[static_cast<std::size_t>(i)] >> 5;
      if (s1) res += out1[i] >> 5;
      if (s2) res += out2[i] >> 5;
      if (s3) res += out3[i] >> 5;
      if (res < -257 || res > 256) ++clippedSamples;
      res = std::clamp(res, -257, 256);
      // YM2612 9-bit DAC discontinuity.
      res = res < 0 ? res - 3 : res + 4;
      scratchFft_[static_cast<std::size_t>(i)] = {static_cast<double>(res), 0.0};
    }
    const double clipPen =
        400.0 * (static_cast<double>(clippedSamples) / static_cast<double>(std::max(1, length)));

    fftInPlace(scratchFft_, win.bitrev, win.tw, 1.0 / static_cast<double>(length));

    const int stride = doubling ? 2 : 1;
    double sum2 = 0.0;
    if (scratchAmp_.size() < static_cast<std::size_t>(hc_)) {
      scratchAmp_.resize(static_cast<std::size_t>(hc_));
    }
    for (int k = 1; k <= hc_; ++k) {
      const double a = std::abs(scratchFft_[static_cast<std::size_t>(k * stride)]) * 2.0;
      scratchAmp_[static_cast<std::size_t>(k - 1)] = a;
      sum2 += a * a;
    }
    const double rms = std::max(std::sqrt(sum2), kEps);
    double mag2 = 0.0;
    double nullAcc = 0.0;
    double excessHighAcc = 0.0;
    double excessHighWeightSum = 0.0;
    for (int k = 0; k < hc_; ++k) {
      const double db = 20.0 * std::log10(std::max(scratchAmp_[static_cast<std::size_t>(k)], kEps) / rms);
      const double d = targetDb_[static_cast<std::size_t>(k)] - db;
      mag2 += magWeight_[static_cast<std::size_t>(k)] * d * d;
      if (cfg_.nullWeight > 0.0) {
        const double tRef = std::max(targetDb_[static_cast<std::size_t>(k)], cfg_.nullFloorDb);
        const double excess = std::max(0.0, db - tRef);
        nullAcc += excess * excess;
      }
      if (k >= 3) {
        const double tRef = std::max(targetDb_[static_cast<std::size_t>(k)], -55.0);
        const double excess = std::max(0.0, db - tRef);
        const double ramp = (k >= 7) ? 2.5 : (1.0 + 0.375 * static_cast<double>(k - 3));
        excessHighAcc += ramp * excess * excess;
        excessHighWeightSum += ramp;
      }
    }
    const double magDb = std::sqrt(mag2 / weightTotal_);
    const double nullPen =
        (cfg_.nullWeight > 0.0 && hc_ > 0)
            ? cfg_.nullWeight * std::sqrt(nullAcc / static_cast<double>(hc_))
            : 0.0;
    const double excessHighPen =
        excessHighWeightSum > 0.0
            ? 0.75 * std::sqrt(excessHighAcc / std::max(1.0, excessHighWeightSum))
            : 0.0;
    double harshReg = 0.0;
    if (targetHighRatio_ < 0.08) {
      if (fbv >= 6 && t[4] < 32) {
        harshReg += 0.35 * static_cast<double>(fbv - 5) * static_cast<double>(32 - t[4]) / 16.0;
      }
      for (int op = 0; op < 4; ++op) {
        if (isCarrier(alg, op)) continue;
        const int mul = t[static_cast<std::size_t>(op)];
        const int tl = t[static_cast<std::size_t>(4 + op)];
        if (mul >= 9 && tl < 44) {
          harshReg += 0.06 * static_cast<double>(mul - 8) * static_cast<double>(44 - tl) / 16.0;
        }
      }
    }

    // Out-of-band energy (includes sub-harmonic energy when MUL=0 doubling is active).
    double totalE = 0.0;
    double outE = 0.0;
    for (int k = 1; k <= length / 2; ++k) {
      const double a2 = std::norm(scratchFft_[static_cast<std::size_t>(k)]) * 4.0;
      totalE += a2;
      const bool inBand = (k % stride == 0) && ((k / stride) <= hc_);
      if (!inBand) outE += a2;
    }
    const double oobDb = 10.0 * std::log10(std::max(outE, kEps) / std::max(totalE, kEps));
    const double oobPen = cfg_.outOfBandWeight * std::max(0.0, oobDb - cfg_.outOfBandFreeDb);

    // Fold to targetPoints_ and run polarity-invariant circular correlation.
    if (scratchCyc_.size() < static_cast<std::size_t>(targetPoints_)) {
      scratchCyc_.resize(static_cast<std::size_t>(targetPoints_));
    }
    std::fill(scratchCyc_.begin(), scratchCyc_.begin() + targetPoints_, 0.0);
    for (int j = 0; j < foldCols_; ++j) {
      const std::complex<double> h = scratchFft_[static_cast<std::size_t>((j + 1) * stride)];
      const double re = h.real();
      const double im = h.imag();
      const double* cs = &foldCos_[static_cast<std::size_t>(j * targetPoints_)];
      const double* sn = &foldSin_[static_cast<std::size_t>(j * targetPoints_)];
      for (int i = 0; i < targetPoints_; ++i) {
        scratchCyc_[static_cast<std::size_t>(i)] += 2.0 * (re * cs[i] - im * sn[i]);
      }
    }
    double mean = 0.0;
    for (int i = 0; i < targetPoints_; ++i) mean += scratchCyc_[static_cast<std::size_t>(i)];
    mean /= std::max(1, targetPoints_);
    double norm2 = 0.0;
    for (int i = 0; i < targetPoints_; ++i) {
      scratchCyc_[static_cast<std::size_t>(i)] -= mean;
      norm2 += scratchCyc_[static_cast<std::size_t>(i)] * scratchCyc_[static_cast<std::size_t>(i)];
    }
    const double norm = std::max(std::sqrt(norm2), kEps);
    double bestCorr = 0.0;
    for (int shift = 0; shift < targetPoints_; ++shift) {
      double dot = 0.0;
      for (int i = 0; i < targetPoints_; ++i) {
        int src = i - shift;
        if (src < 0) src += targetPoints_;
        dot += scratchCyc_[static_cast<std::size_t>(i)] * targetCentred_[static_cast<std::size_t>(src)];
      }
      bestCorr = std::max(bestCorr, std::abs(dot / norm));
    }

    const double phaseScale = 12.0 * std::max(0.0, cfg_.waveformWeight);
    const double hw = std::max(0.1, cfg_.harmonicWeight);
    ScoreTerm res;
    res.magnitudeDb = magDb;
    res.correlation = bestCorr;
    res.outOfBandDb = oobDb;
    res.total = hw * magDb + oobPen + nullPen + excessHighPen + clipPen + harshReg +
                phaseScale * (1.0 - bestCorr);
    return res;
  }

  mutable std::uint64_t evaluations = 0;

 private:
  struct Window {
    std::vector<int> phase;
    std::vector<int> bitrev;
    std::vector<std::complex<double>> tw;
  };

  void ensureWindow(int length) {
    Window& w = (length == points_) ? win1_ : win2_;
    w.phase.resize(static_cast<std::size_t>(kMaxMultiple * length));
    for (int m = 0; m < kMaxMultiple; ++m) {
      const std::int64_t inc = (static_cast<std::int64_t>(fundInc_) * (m + 1)) >> 1;
      for (int i = 0; i < length; ++i) {
        w.phase[static_cast<std::size_t>(m * length + i)] =
            static_cast<int>((((static_cast<std::int64_t>(i + 1) * inc) & 0xFFFFF) >> 10) & 0x3FF);
      }
    }
    int bits = 0;
    while ((1 << bits) < length) ++bits;
    w.bitrev.resize(static_cast<std::size_t>(length));
    for (int i = 0; i < length; ++i) {
      int r = 0;
      for (int b = 0; b < bits; ++b) {
        if (i & (1 << b)) r |= 1 << (bits - 1 - b);
      }
      w.bitrev[static_cast<std::size_t>(i)] = r;
    }
    w.tw.resize(static_cast<std::size_t>(length / 2));
    for (int k = 0; k < length / 2; ++k) {
      const double ang = -2.0 * kPi * static_cast<double>(k) / static_cast<double>(length);
      w.tw[static_cast<std::size_t>(k)] = {std::cos(ang), std::sin(ang)};
    }
  }

  CycleFitConfig cfg_;
  int points_ = 128;
  int fundInc_ = 0;
  int targetPoints_ = 64;
  int hc_ = 32;
  std::vector<double> targetDb_;
  std::vector<double> magWeight_;
  double weightTotal_ = 1.0;
  double targetHighRatio_ = 0.0;
  std::vector<double> targetCentred_;
  int foldKmax_ = 0;
  int foldCols_ = 0;
  std::vector<double> foldCos_;
  std::vector<double> foldSin_;
  Window win1_{};
  Window win2_{};
  mutable std::vector<int> scratchSlots_;
  mutable std::vector<int> scratchOut4_;
  mutable std::vector<std::complex<double>> scratchFft_;
  mutable std::vector<double> scratchAmp_;
  mutable std::vector<double> scratchCyc_;
};

Timbre sampleTimbre(Rng& rng, int algorithm, bool allowMul0, bool fitFeedback) {
  Timbre t{};
  const int lo = allowMul0 ? 0 : 1;
  for (int op = 0; op < 4; ++op) {
    t[static_cast<std::size_t>(op)] = rng.range(lo, 15);
    const int regime = rng.range(0, 2);
    t[static_cast<std::size_t>(4 + op)] =
        regime == 0 ? rng.range(0, 23) : (regime == 1 ? rng.range(16, 87) : rng.range(72, 127));
  }
  t[kFbIndex] = (fitFeedback && rng.uniform01() >= 0.45) ? rng.range(1, 7) : 0;
  t[kAlgIndex] = algorithm & 7;
  forceAudible(t);
  return t;
}

Timbre mutateTimbre(Rng& rng, const Timbre& base, bool allowMul0, bool fitFeedback, int strength) {
  Timbre t = base;
  const int lo = allowMul0 ? 0 : 1;
  if (rng.uniform01() < 0.55) {
    t[static_cast<std::size_t>(rng.range(0, 3))] = rng.range(lo, 15);
  }
  if (rng.uniform01() < 0.35) {
    const int idx = rng.range(0, 3);
    t[static_cast<std::size_t>(idx)] = std::clamp(t[static_cast<std::size_t>(idx)] + rng.range(-2, 2), lo, 15);
  }
  if (rng.uniform01() < 0.75) {
    const int idx = rng.range(0, 3);
    t[static_cast<std::size_t>(4 + idx)] =
        std::clamp(t[static_cast<std::size_t>(4 + idx)] + rng.range(-strength, strength), 0, 127);
  }
  if (rng.uniform01() < 0.30) {
    t[static_cast<std::size_t>(4 + rng.range(0, 3))] = rng.range(0, 127);
  }
  if (rng.uniform01() < 0.25) {
    const int delta = rng.range(-strength, strength);
    for (int op = 0; op < 4; ++op) {
      t[static_cast<std::size_t>(4 + op)] = std::clamp(t[static_cast<std::size_t>(4 + op)] + delta, 0, 127);
    }
  }
  if (fitFeedback && rng.uniform01() < 0.25) {
    t[kFbIndex] = rng.range(0, 7);
  }
  return t;
}

ScoreTerm coordinateDescent(const FastCycleScorer& scorer, Timbre& best, bool allowMul0,
                            bool fitFeedback, int sweeps, int tlStep,
                            std::atomic<bool>* cancel) {
  ScoreTerm bestScore = scorer.score(best);
  const int lo = allowMul0 ? 0 : 1;
  const int step = std::max(1, tlStep);
  for (int sweep = 0; sweep < std::max(1, sweeps); ++sweep) {
    if (cancel != nullptr && cancel->load(std::memory_order_relaxed)) break;
    bool improved = false;
    // MUL 0..3
    for (int op = 0; op < 4; ++op) {
      const int orig = best[static_cast<std::size_t>(op)];
      int bestVal = orig;
      for (int v = lo; v <= 15; ++v) {
        if (v == orig) continue;
        best[static_cast<std::size_t>(op)] = v;
        const ScoreTerm s = scorer.score(best);
        if (s.total < bestScore.total - 1.0e-9) {
          bestScore = s;
          bestVal = v;
          improved = true;
        }
      }
      best[static_cast<std::size_t>(op)] = bestVal;
    }
    // TL 0..3
    for (int op = 0; op < 4; ++op) {
      const int orig = best[static_cast<std::size_t>(4 + op)];
      int bestVal = orig;
      for (int v = 0; v <= 127; v += step) {
        if (v == orig) continue;
        best[static_cast<std::size_t>(4 + op)] = v;
        const ScoreTerm s = scorer.score(best);
        if (s.total < bestScore.total - 1.0e-9) {
          bestScore = s;
          bestVal = v;
          improved = true;
        }
      }
      best[static_cast<std::size_t>(4 + op)] = bestVal;
    }
    // Feedback
    if (fitFeedback) {
      const int orig = best[kFbIndex];
      int bestVal = orig;
      for (int v = 0; v <= 7; ++v) {
        if (v == orig) continue;
        best[kFbIndex] = v;
        const ScoreTerm s = scorer.score(best);
        if (s.total < bestScore.total - 1.0e-9) {
          bestScore = s;
          bestVal = v;
          improved = true;
        }
      }
      best[kFbIndex] = bestVal;
    }
    if (!improved) break;
  }
  normaliseCarrierTls(best);
  return bestScore;
}

config::FmPatch timbreToPatch(const Timbre& t) {
  config::FmPatch p;
  p.algorithm = static_cast<std::uint8_t>(t[kAlgIndex] & 7);
  p.feedback = static_cast<std::uint8_t>(t[kFbIndex] & 7);
  for (int op = 0; op < 4; ++op) {
    config::FmOperator& o = p.operators[static_cast<std::size_t>(op)];
    o.mul = static_cast<std::uint8_t>(std::clamp(t[static_cast<std::size_t>(op)], 0, 15));
    o.totalLevel = static_cast<std::uint8_t>(std::clamp(t[static_cast<std::size_t>(4 + op)], 0, 127));
    o.attackRate = 31;
    o.decayRate = 0;
    o.sustainRate = 0;
    o.sustainLevel = 0;
    o.releaseRate = 12;
  }
  return p;
}

Timbre patchToTimbre(const config::FmPatch& p) {
  Timbre t{};
  for (int op = 0; op < 4; ++op) {
    t[static_cast<std::size_t>(op)] = p.operators[static_cast<std::size_t>(op)].mul & 15;
    t[static_cast<std::size_t>(4 + op)] = p.operators[static_cast<std::size_t>(op)].totalLevel & 127;
  }
  t[kFbIndex] = p.feedback & 7;
  t[kAlgIndex] = p.algorithm & 7;
  return t;
}

}  // namespace

CycleFitCandidate scoreCyclePatch(const std::vector<double>& targetCycle,
                                  const config::FmPatch& patch,
                                  const CycleFitConfig& config) {
  CycleFitCandidate out;
  out.algorithm = patch.algorithm & 7u;
  out.patch = patch;
  if (targetCycle.size() < 4) return out;
  FastCycleScorer scorer(targetCycle, config);
  const ScoreTerm s = scorer.score(patchToTimbre(patch));
  out.loss = s.total;
  out.magnitudeDb = s.magnitudeDb;
  out.correlation = s.correlation;
  out.outOfBandDb = s.outOfBandDb;
  out.evaluations = scorer.evaluations;
  return out;
}

CycleFitResult fitCycleToFm(const std::vector<double>& targetCycle,
                            const CycleFitConfig& config,
                            std::atomic<bool>* cancel) {
  CycleFitResult result;
  if (targetCycle.size() < 4) return result;
  FastCycleScorer scorer(targetCycle, config);
  Rng rng(config.seed);
  int mask = config.algorithmMask & 0xFF;
  if (mask == 0) mask = 0xFF;

  const int screenN = std::max(16, config.screenPerAlgorithm);
  const int poolKeep = std::clamp(config.poolSize, 2, 16);
  const int ilsStarts = std::max(0, config.ilsStarts);

  for (int alg = 0; alg < 8; ++alg) {
    if ((mask & (1 << alg)) == 0) continue;
    if (cancel != nullptr && cancel->load(std::memory_order_relaxed)) break;

    struct Entry {
      Timbre t{};
      ScoreTerm s{};
    };
    std::vector<Entry> pool;
    pool.reserve(static_cast<std::size_t>(poolKeep + 1));

    // Stage 1: Random screening for this algorithm.
    for (int i = 0; i < screenN; ++i) {
      if ((i & 63) == 0 && cancel != nullptr && cancel->load(std::memory_order_relaxed)) break;
      Timbre t = sampleTimbre(rng, alg, config.allowMul0, config.fitFeedback);
      const ScoreTerm s = scorer.score(t);
      if (static_cast<int>(pool.size()) < poolKeep || s.total < pool.back().s.total) {
        pool.push_back({t, s});
        std::stable_sort(pool.begin(), pool.end(), [](const Entry& a, const Entry& b) {
          return a.s.total < b.s.total;
        });
        if (static_cast<int>(pool.size()) > poolKeep) pool.pop_back();
      }
    }
    if (pool.empty()) continue;

    // Stage 2: Iterated local search with coarse coordinate descent (tl_step=4).
    const int perAlgIls = std::max(1, ilsStarts / 4);
    for (int it = 0; it < perAlgIls; ++it) {
      if (cancel != nullptr && cancel->load(std::memory_order_relaxed)) break;
      Timbre start;
      if (it % 3 == 2) {
        start = sampleTimbre(rng, alg, config.allowMul0, config.fitFeedback);
      } else {
        const std::size_t idx = static_cast<std::size_t>(
            rng.range(0, std::min<int>(static_cast<int>(pool.size()) - 1, 5)));
        start = mutateTimbre(rng, pool[idx].t, config.allowMul0, config.fitFeedback, 6);
      }
      const ScoreTerm s = coordinateDescent(
          scorer, start, config.allowMul0, config.fitFeedback, config.ilsSweeps,
          config.ilsTlStep, cancel);
      if (s.total < pool.back().s.total) {
        bool dup = false;
        for (const Entry& e : pool) {
          if (e.t == start) {
            dup = true;
            break;
          }
        }
        if (!dup) {
          pool.push_back({start, s});
          std::stable_sort(pool.begin(), pool.end(), [](const Entry& a, const Entry& b) {
            return a.s.total < b.s.total;
          });
          if (static_cast<int>(pool.size()) > poolKeep) pool.pop_back();
        }
      }
    }

    // Stage 3: Full-resolution coordinate descent (tl_step=1) on top finalists.
    const int finalists = std::min<int>(2, static_cast<int>(pool.size()));
    Entry best = pool.front();
    for (int i = 0; i < finalists; ++i) {
      if (cancel != nullptr && cancel->load(std::memory_order_relaxed)) break;
      Timbre cur = pool[static_cast<std::size_t>(i)].t;
      const ScoreTerm s = coordinateDescent(
          scorer, cur, config.allowMul0, config.fitFeedback, config.finalSweeps, 1, cancel);
      if (s.total < best.s.total) {
        best.t = cur;
        best.s = s;
      }
    }

    // Stage 4: Local +/-1..2 TL polish + carrier normalisation.
    for (int op = 0; op < 4; ++op) {
      for (int delta : {-2, -1, 1, 2}) {
        Timbre trial = best.t;
        trial[static_cast<std::size_t>(4 + op)] =
            std::clamp(trial[static_cast<std::size_t>(4 + op)] + delta, 0, 127);
        const ScoreTerm s = scorer.score(trial);
        if (s.total < best.s.total - 1.0e-9) {
          best.t = trial;
          best.s = s;
        }
      }
    }
    normaliseCarrierTls(best.t);

    CycleFitCandidate cand;
    cand.algorithm = static_cast<std::uint8_t>(alg);
    cand.loss = best.s.total;
    cand.magnitudeDb = best.s.magnitudeDb;
    cand.correlation = best.s.correlation;
    cand.outOfBandDb = best.s.outOfBandDb;
    cand.patch = timbreToPatch(best.t);
    result.perAlgorithm.push_back(std::move(cand));
  }

  std::stable_sort(result.perAlgorithm.begin(), result.perAlgorithm.end(),
                   [](const CycleFitCandidate& a, const CycleFitCandidate& b) {
                     return a.loss < b.loss;
                   });
  result.evaluations = scorer.evaluations;
  return result;
}

config::FmMorphKeyframe fitMorphSlice(
    const std::vector<double>& targetCycle, const config::FmPatch& basePatch,
    const std::array<std::uint8_t, 4>& prevTl, const std::array<std::uint8_t, 4>& prevMul,
    std::uint8_t prevFeedback, bool allowMulChange, std::uint32_t offsetMs) {
  config::FmMorphKeyframe kf;
  kf.offsetMs = offsetMs;
  kf.tl = prevTl;
  kf.mul = prevMul;
  kf.feedback = prevFeedback;
  if (targetCycle.size() < 4) return kf;

  CycleFitConfig cfg;
  cfg.points = 128;
  FastCycleScorer scorer(targetCycle, cfg);

  Timbre cur{};
  for (int op = 0; op < 4; ++op) {
    cur[static_cast<std::size_t>(op)] = prevMul[static_cast<std::size_t>(op)] & 15;
    cur[static_cast<std::size_t>(4 + op)] = prevTl[static_cast<std::size_t>(op)] & 127;
  }
  cur[kFbIndex] = prevFeedback & 7;
  cur[kAlgIndex] = basePatch.algorithm & 7;

  // Mild smoothness regularizer penalizes unnecessary TL jumps.
  auto regScore = [&](const Timbre& t) -> double {
    const double baseLoss = scorer.score(t).total;
    double l1 = 0.0;
    for (int op = 0; op < 4; ++op) {
      l1 += std::abs(t[static_cast<std::size_t>(4 + op)] -
                     static_cast<int>(prevTl[static_cast<std::size_t>(op)]));
    }
    l1 += std::abs(t[kFbIndex] - static_cast<int>(prevFeedback)) * 4.0;
    return baseLoss + 0.015 * l1;
  };

  double bestLoss = regScore(cur);
  for (int sweep = 0; sweep < 2; ++sweep) {
    const int step = sweep == 0 ? 4 : 1;
    bool improved = false;
    for (int op = 0; op < 4; ++op) {
      const int orig = cur[static_cast<std::size_t>(4 + op)];
      int bestVal = orig;
      const int lo = sweep == 0 ? 0 : std::max(0, orig - 6);
      const int hi = sweep == 0 ? 127 : std::min(127, orig + 6);
      for (int v = lo; v <= hi; v += step) {
        if (v == orig) continue;
        cur[static_cast<std::size_t>(4 + op)] = v;
        const double s = regScore(cur);
        if (s < bestLoss - 1.0e-6) {
          bestLoss = s;
          bestVal = v;
          improved = true;
        }
      }
      cur[static_cast<std::size_t>(4 + op)] = bestVal;
    }
    // Feedback sweep (capped so morph slices do not jump into chaotic FB 6..7 buzz).
    {
      const int orig = cur[kFbIndex];
      const int maxFb = std::max<int>(5, prevFeedback);
      int bestVal = orig;
      for (int v = 0; v <= maxFb; ++v) {
        if (v == orig) continue;
        cur[kFbIndex] = v;
        const double s = regScore(cur);
        if (s < bestLoss - 1.0e-6) {
          bestLoss = s;
          bestVal = v;
          improved = true;
        }
      }
      cur[kFbIndex] = bestVal;
    }
    // Optional modulator MUL change (never alter primary carrier unless algorithm 7).
    if (allowMulChange && sweep == 0) {
      const int alg = basePatch.algorithm & 7;
      for (int op = 0; op < 4; ++op) {
        if (isCarrier(alg, op)) continue;
        const int orig = cur[static_cast<std::size_t>(op)];
        int bestVal = orig;
        for (int v = 1; v <= 15; ++v) {
          if (v == orig) continue;
          cur[static_cast<std::size_t>(op)] = v;
          const double s = regScore(cur);
          if (s < bestLoss - 0.15) {  // require a real improvement to switch MUL
            bestLoss = s;
            bestVal = v;
            kf.hasMulChange = true;
            improved = true;
          }
        }
        cur[static_cast<std::size_t>(op)] = bestVal;
      }
    }
    if (!improved) break;
  }

  for (int op = 0; op < 4; ++op) {
    kf.tl[static_cast<std::size_t>(op)] =
        static_cast<std::uint8_t>(std::clamp(cur[static_cast<std::size_t>(4 + op)], 0, 127));
    kf.mul[static_cast<std::size_t>(op)] =
        static_cast<std::uint8_t>(std::clamp(cur[static_cast<std::size_t>(op)], 0, 15));
  }
  kf.feedback = static_cast<std::uint8_t>(cur[kFbIndex] & 7);
  return kf;
}

std::vector<double> extractFoldedCycle(const std::vector<float>& signal,
                                       std::size_t startFrame, std::size_t maxFrames,
                                       double periodSamples, int cyclePoints) {
  const int pts = std::max(16, cyclePoints);
  std::vector<double> out(static_cast<std::size_t>(pts), 0.0);
  if (signal.size() < 4 || startFrame >= signal.size() || !(periodSamples >= 4.0)) return out;
  const std::size_t avail = std::min(maxFrames, signal.size() - startFrame);
  if (avail < 4) return out;
  const int wholePeriods = std::max(1, std::min(8, static_cast<int>(std::floor(
                                                       static_cast<double>(avail) / periodSamples))));
  for (int p = 0; p < wholePeriods; ++p) {
    const double basePos = static_cast<double>(startFrame) + static_cast<double>(p) * periodSamples;
    for (int i = 0; i < pts; ++i) {
      const double pos = basePos + (static_cast<double>(i) * periodSamples) / static_cast<double>(pts);
      const std::size_t i0 = std::min(signal.size() - 1, static_cast<std::size_t>(std::max(0.0, pos)));
      const std::size_t i1 = std::min(signal.size() - 1, i0 + 1);
      const double frac = std::clamp(pos - static_cast<double>(i0), 0.0, 1.0);
      out[static_cast<std::size_t>(i)] +=
          static_cast<double>(signal[i0]) * (1.0 - frac) + static_cast<double>(signal[i1]) * frac;
    }
  }
  double mean = 0.0;
  for (double& v : out) {
    v /= static_cast<double>(wholePeriods);
    mean += v;
  }
  mean /= static_cast<double>(pts);
  double peak = 0.0;
  for (double& v : out) {
    v -= mean;
    peak = std::max(peak, std::abs(v));
  }
  if (peak > 1.0e-9) {
    for (double& v : out) v /= peak;
  }
  return out;
}

}  // namespace akseq::codec::genesis
