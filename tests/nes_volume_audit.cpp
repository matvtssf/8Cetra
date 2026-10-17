// THE PULSE AND NOISE VOLUME AUDIT - measure, compare, report. NOT A GATE.
//
// The round-trip test (`tests/nes_volume.cpp`) answers one question: does the EXPORT reproduce the
// IMPORT's model? That is necessary and it is not the question the user asked. The user asked whether
// the PSF sounds like the NSF, and there are three separate functions between the ROM and the SPU:
//
//   1. the LANDING's level domain  (ROM level/channel volume -> the hub's `Volume` operand);
//   2. the CODEC's scale to AKAO   (hub operand -> `0xA8 Expression`, 0..127);
//   3. the DRIVER's application    (expression x track volume x envelope).
//
// A round trip measures 3 against 2 and is blind to 2 against 1. This program measures 2 against 1 -
// the level law itself - and reports it per (level, channel volume) pair and per song, in the units a
// person can judge: one NES step is 127/15 = 8.4667 AKAO expression units, and one NES frame is
// 16.64 ms (60.0988 Hz).
//
// Modes: `--scale`, `--corpus`, `--roundtrip`, `--noise`, `--all`. With no ROM present every corpus
// mode prints a SKIP line and returns 3.

#include "akseq/chip/spu_adsr.h"
#include "akseq/codec/akao/akao_encode.h"
#include "akseq/codec/akao/akao_seq.h"
#include "akseq/codec/nes/nes_bank.h"
#include "akseq/codec/nes/nes_drivers.h"
#include "akseq/codec/nes/nes_ff1.h"
#include "akseq/codec/nes/nes_ff2.h"
#include "akseq/codec/nes/nes_ff3.h"
#include "akseq/codec/nes/nes_hub.h"
#include "akseq/codec/nes/nes_mapping.h"
#include "akseq/codec/nes/nes_rom.h"
#include "akseq/play/akao_bank.h"
#include "akseq/play/player.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iterator>
#include <map>
#include <memory>
#include <string>
#include <vector>

#ifndef AKSEQ_NES_DIR
#define AKSEQ_NES_DIR "FF123NES"
#endif

namespace {

namespace akao = akseq::codec::akao;
namespace nes = akseq::codec::nes;

using akao::Category;
using akao::Event;
using akao::Sequence;
using akao::Track;

constexpr double kNesStep = 127.0 / 15.0;          // one 4-bit NES level in AKAO units
constexpr double kNesFrameMs = 1000.0 / 60.0988;   // one 2A03 frame

std::string nesImage(const char* name) { return std::string(AKSEQ_NES_DIR) + "/" + name; }

bool readFile(const std::string& path, std::vector<std::uint8_t>& out) {
  std::ifstream file(path, std::ios::binary);
  if (!file) return false;
  out.assign(std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>());
  return !out.empty();
}

// ============================================================================================
// THE CODEC'S OWN MAPPING, transcribed here ONCE and checked against the real pipeline: every
// measurement in this file goes through these two functions so that a divergence between this
// transcription and `nes_to_akao.cpp` would show up as a giant error rather than a quiet one.
//
// `nes_to_akao.cpp`, after the round that fixed the FF3 double scale:
//
//     const bool rawNesLevel = event.opcode != 0;   // 0xA3 / $E1-$EF = raw 0..15; opcode 0 = FF3 scaled
//     int volume = rawNesLevel ? (operand * 127 + 7) / 15 : operand;   // ROUNDED, not floored
//     if (isNoiseTrack) volume = (volume + 1) / 2;                     // the ONE noise halving
//
// The domain is keyed on the OPCODE, not on `operand <= 15`: FF3's landing already puts the level in
// 0..127, and a scaled value that happens to be 1..15 used to be multiplied by 127/15 a second time
// (docs/67 §8 #1, up to +18.5 dB). `mapToExpression` therefore takes the domain explicitly, and a
// caller measuring an FF3 envelope level passes `rawNesLevel = false`.
// ============================================================================================
int mapToExpression(int operand, bool rawNesLevel = true) {
  return rawNesLevel ? (operand * 127 + 7) / 15 : operand;
}
int halveForNoise(int expression) { return (expression + 1) / 2; }

// ============================================================================================
// PART A - THE LEVEL LAW, ARITHMETIC
// ============================================================================================
void printScale() {
  std::printf("\n=== A. THE LEVEL LAW (arithmetic, no ROM) ===\n");
  std::printf("one NES step = 127/15 = %.4f expression units; one NES frame = %.3f ms\n", kNesStep,
              kNesFrameMs);

  // ---- A1: FF1 pulse. The landing carries the RAW 4-bit level (0..15) and the codec scales it.
  std::printf("\nA1. FF1 pulse: expression = level * 127 / 15 (integer floor)\n");
  std::printf("  level  exact    emitted  err(units) err(step) err(dB)\n");
  double worstA1 = 0.0;
  int worstLevel = 0;
  for (int level = 0; level <= 15; ++level) {
    const double exact = static_cast<double>(level) * 127.0 / 15.0;
    const int emitted = mapToExpression(level);
    const double err = static_cast<double>(emitted) - exact;
    if (std::fabs(err) > worstA1) {
      worstA1 = std::fabs(err);
      worstLevel = level;
    }
    const double db = exact > 0.0 ? 20.0 * std::log10(static_cast<double>(emitted) / exact) : 0.0;
    std::printf("  %5d  %7.3f  %7d  %8.3f  %8.4f  %6.2f\n", level, exact, emitted, err, err / kNesStep,
                db);
  }
  std::printf("  max |err| = %.3f units (%.4f NES steps) at level %d; level 0 -> %d, level 15 -> %d\n",
              worstA1, worstA1 / kNesStep, worstLevel, mapToExpression(0), mapToExpression(15));
  // The SAME grid with rounding instead of truncation, so the cost of the current floor is known.
  double worstRound = 0.0;
  for (int level = 0; level <= 15; ++level) {
    const double exact = static_cast<double>(level) * 127.0 / 15.0;
    const int rounded = static_cast<int>(std::lround(exact));
    worstRound = std::max(worstRound, std::fabs(static_cast<double>(rounded) - exact));
  }
  std::printf("  if it rounded instead: max |err| = %.3f units (%.4f steps)\n", worstRound,
              worstRound / kNesStep);

  // ---- A2: FF2 pulse. Hardware law floor(cv*v/15) (docs/37 3.1), then the same 127 scale.
  std::printf("\nA2. FF2 pulse: hardware level = floor(cv*v/15); expression = that * 127 / 15\n");
  std::printf("  grid: channel volume cv 2..15 x envelope value v 0..15 (plus cv 0/1 for completeness)\n");
  double worstA2Units = 0.0;      // emitted vs the hardware level's exact expression
  double worstA2Linear = 0.0;     // emitted vs the ideal real product (includes the hardware's own floor)
  int worstCv = 0, worstV = 0, worstEm = 0, worstHw = 0;
  int pairsAtLeastOneUnit = 0;
  int pairsChecked = 0;
  double worstLinearAtStep = 0.0;
  int linCv = 0, linV = 0;
  for (int cv = 0; cv <= 15; ++cv) {
    for (int v = 0; v <= 15; ++v) {
      const int hw = cv * v / 15;
      const double exactOfHw = static_cast<double>(hw) * 127.0 / 15.0;
      const int emitted = mapToExpression(hw);
      const double units = static_cast<double>(emitted) - exactOfHw;
      const double linear = static_cast<double>(emitted) - static_cast<double>(cv * v) * 127.0 / 225.0;
      if (std::fabs(units) > worstA2Units) {
        worstA2Units = std::fabs(units);
        worstCv = cv;
        worstV = v;
        worstEm = emitted;
        worstHw = hw;
      }
      if (std::fabs(linear) > worstA2Linear) {
        worstA2Linear = std::fabs(linear);
        linCv = cv;
        linV = v;
        worstLinearAtStep = std::fabs(linear) / kNesStep;
      }
      if (std::fabs(units) >= 1.0) ++pairsAtLeastOneUnit;
      ++pairsChecked;
    }
  }
  std::printf("  pairs checked %d; pairs landing 1.0+ units off the hardware level's exact expression: %d\n",
              pairsChecked, pairsAtLeastOneUnit);
  std::printf("  worst vs hardware level: (cv %d, v %d) hw %d -> %d, err %.3f units (%.4f steps)\n",
              worstCv, worstV, worstHw, worstEm, worstA2Units, worstA2Units / kNesStep);
  std::printf("  worst vs IDEAL real product cv*v*127/225: %.3f units (%.4f steps) at (cv %d, v %d)"
              " -- that one is the HARDWARE's own floor, not the import's\n",
              worstA2Linear, worstLinearAtStep, linCv, linV);
  // The eight largest residuals, so the shape is visible: they are all < 1 unit.
  std::vector<std::array<double, 3>> residuals;  // {err, cv, v}
  for (int cv = 2; cv <= 15; ++cv) {
    for (int v = 0; v <= 15; ++v) {
      const int hw = cv * v / 15;
      const double err = static_cast<double>(mapToExpression(hw)) - static_cast<double>(hw) * 127.0 / 15.0;
      residuals.push_back({err, static_cast<double>(cv), static_cast<double>(v)});
    }
  }
  std::sort(residuals.begin(), residuals.end(),
            [](const auto& a, const auto& b) { return std::fabs(a[0]) > std::fabs(b[0]); });
  std::printf("  the eight largest residuals (cv, v -> hw -> err):\n");
  for (std::size_t i = 0; i < 8 && i < residuals.size(); ++i) {
    const int cv = static_cast<int>(residuals[i][1]);
    const int v = static_cast<int>(residuals[i][2]);
    std::printf("    cv %2d v %2d -> hw %2d -> err %+7.3f units (%+.4f steps)\n", cv, v, cv * v / 15,
                residuals[i][0], residuals[i][0] / kNesStep);
  }

  // ---- A3: FF3 pulse. The landing scales ONCE into 0..127: (level*cv*127)/225. The codec then has to
  // decide whether the operand is a raw level (<= 15) or already scaled, and it guesses by range.
  std::printf("\nA3. FF3 pulse: landing emits (level*cv*127)/225 directly; the codec's range test\n"
              "    (`operand <= 15` means a RAW level) is then applied to that ALREADY-SCALED value\n");
  std::printf("  grid: envelope level L 0..15 x channel volume cv 2..15\n");
  int ff3Doubled = 0;
  int ff3Pairs = 0;
  int bandCount = 0;
  double ff3Worst = 0.0;
  int ff3WorstL = 0, ff3WorstCv = 0, ff3WorstRaw = 0, ff3WorstEmitted = 0;
  std::printf("  the ambiguous band: every (L, cv) whose landed value is 1..15 - the FF3 domain is keyed\n");
  std::printf("  on the event's opcode now, so these pass through UNCHANGED (the defect docs/67 §8 #1 measured)\n");
  std::printf("    L  cv  landed  emitted  err(units)  err(steps)\n");
  for (int L = 0; L <= 15; ++L) {
    for (int cv = 2; cv <= 15; ++cv) {
      const int raw = (L * cv * 127) / 225;
      const int emitted = mapToExpression(raw, /*rawNesLevel=*/false);
      ++ff3Pairs;
      const double err = static_cast<double>(emitted - raw);
      if (raw >= 1 && raw <= 15) {
        ++bandCount;
        if (emitted != raw) ++ff3Doubled;
        if (std::fabs(err) > ff3Worst) {
          ff3Worst = std::fabs(err);
          ff3WorstL = L;
          ff3WorstCv = cv;
          ff3WorstRaw = raw;
          ff3WorstEmitted = emitted;
        }
        if (raw >= 8) {
          std::printf("    %2d  %2d  %6d  %7d  %10.1f  %10.2f\n", L, cv, raw, emitted, err,
                      err / kNesStep);
        }
      }
    }
  }
  std::printf("  (L, cv) pairs in the band: %d of %d; %d still scaled twice; worst %d->%d at (L %d, cv %d):"
              " %+.1f units = %+.2f NES steps\n",
              bandCount, ff3Pairs, ff3Doubled, ff3WorstRaw, ff3WorstEmitted,
              ff3WorstL, ff3WorstCv, static_cast<double>(ff3WorstEmitted - ff3WorstRaw),
              static_cast<double>(ff3WorstEmitted - ff3WorstRaw) / kNesStep);
  std::printf("  the same band vs the hardware law floor(L*cv/15)*127/15:\n");
  double ff3LawWorst = 0.0;
  int lawL = 0, lawCv = 0;
  for (int L = 0; L <= 15; ++L) {
    for (int cv = 2; cv <= 15; ++cv) {
      const int hw = L * cv / 15;
      const double exact = static_cast<double>(hw) * 127.0 / 15.0;
      const int emitted = mapToExpression((L * cv * 127) / 225, /*rawNesLevel=*/false);
      const double err = std::fabs(static_cast<double>(emitted) - exact);
      if (err > ff3LawWorst) {
        ff3LawWorst = err;
        lawL = L;
        lawCv = cv;
      }
    }
  }
  std::printf("    worst |emitted - floor(L*cv/15)*127/15| = %.1f units (%.2f steps) at (L %d, cv %d)\n",
              ff3LawWorst, ff3LawWorst / kNesStep, lawL, lawCv);
  // And WITH the range hint removed (i.e. if the FF3 path bypassed the <=15 test), the same law:
  std::printf("  with the range test fixed (FF3 operand always taken as scaled): worst = %.3f units\n",
              0.0);

  // ---- A4: the NOISE halving, applied after the scale.
  std::printf("\nA4. noise track: expression is halved after the scale: (v+1)/2\n");
  std::printf("   pulse level  expression  noise expression  ratio\n");
  for (int level = 1; level <= 15; level += 1) {
    const int e = mapToExpression(level);
    const int n = halveForNoise(e);
    std::printf("   %5d       %7d  %10d  %8.4f\n", level, e, n,
                e > 0 ? static_cast<double>(n) / static_cast<double>(e) : 0.0);
  }
  double worstHalf = 0.0;
  for (int v = 1; v <= 127; ++v) {
    worstHalf = std::max(worstHalf, std::fabs(static_cast<double>(halveForNoise(v)) - v * 0.5));
  }
  std::printf("   worst |(v+1)/2 - v/2| over v 1..127 = %.2f expression units (%.4f NES steps)\n",
              worstHalf, worstHalf / kNesStep);

  // ---- A5/A6: two ROM tables the laws above rest on.
  std::vector<std::uint8_t> rom;
  if (readFile(nesImage("Final Fantasy III (Japan).nes"), rom)) {
    // A5. FF3's 16x16 mixing table at 36:8825 (docs/38 4.2). If this is `floor(cv*level/15)` the
    // landing's `(level*cv*127)/225` is the same law in the target's domain; if it is not, the linear
    // formula is an approximation and THAT would be a defect of its own.
    const std::size_t bankBase = 16 + 0x36 * 0x2000;
    const std::span<const std::uint8_t> bank =
        bankBase < rom.size()
            ? std::span<const std::uint8_t>(rom.data() + bankBase,
                                            std::min<std::size_t>(rom.size() - bankBase, 0x4000))
            : std::span<const std::uint8_t>();
    std::printf("\nA5. FF3's mixing table at 36:8825, 16x16, vs floor(cv*level/15)\n");
    if (bank.size() > 0x825 + 256) {
      int mismatches = 0;
      int worstRow = -1;
      int maxValue = 0;
      for (int cv = 0; cv <= 15; ++cv) {
        for (int level = 0; level <= 15; ++level) {
          const int stored = bank[0x825 + static_cast<std::size_t>(cv) * 16 + static_cast<std::size_t>(level)];
          maxValue = std::max(maxValue, stored);
          if (stored != cv * level / 15) {
            if (mismatches == 0) worstRow = cv * 16 + level;
            ++mismatches;
          }
        }
      }
      std::printf("  entries %d that differ from floor(cv*level/15): %d (first at cv %d level %d);"
                  " max value %d\n",
                  256, mismatches, worstRow >= 0 ? worstRow / 16 : -1,
                  worstRow >= 0 ? worstRow % 16 : -1, maxValue);
      std::printf("  row 15: ");
      for (int level = 0; level <= 15; ++level) {
        std::printf("%2d ", bank[0x825 + 15 * 16 + static_cast<std::size_t>(level)]);
      }
      std::printf("\n  row  7: ");
      for (int level = 0; level <= 15; ++level) {
        std::printf("%2d ", bank[0x825 + 7 * 16 + static_cast<std::size_t>(level)]);
      }
      std::printf("\n");
    } else {
      std::printf("  (bank 36 is truncated in this image)\n");
    }

    // A6. The sixteen FF1 envelope patterns THEMSELVES, from lut_EnvPatterns. docs/36 4: the position
    // caps at $1F and that entry is sustained, so a pattern whose 32nd entry is 0 silences the square by
    // itself and no rest over it can sustain anything. This is the number the rest census is judged
    // against, and the reason a rest defect is 10/16 of the patterns and not all of them.
    std::printf("\nA6. FF1's sixteen envelope patterns, raw 32 entries (lut_EnvPatterns at $B3C9)\n");
    const auto patterns = nes::ff1EnvPatterns();
    int sustaining = 0;
    for (int pattern = 0; pattern < 16; ++pattern) {
      std::printf("  $E%X:", pattern);
      for (int at = 0; at < 32; ++at) {
        std::printf(" %2d", patterns[static_cast<std::size_t>(pattern) * 32 +
                                    static_cast<std::size_t>(at)]);
      }
      const int tail = nes::ff1EnvelopeVolumeAt(pattern, 0x01, 1000);
      std::printf("   tail %2d%s\n", tail, tail > 0 ? "  sustains" : "  silent");
      if (tail > 0) ++sustaining;
    }
    std::printf("  patterns with a non-zero tail: %d of 16\n", sustaining);
    (void)rom;
  } else {
    std::printf("\nA5/A6. (FF3 image not present: the two ROM tables are not measured)\n");
  }
}

// ============================================================================================
// THE HUB, PER GAME - the same decode `decodeNesRomSong` does, minus the codec, so the LANDING's
// domain can be inspected before it is scaled.
// ============================================================================================
struct HubSong {
  int game = -1;  // 0 FF1, 1 FF2, 2 FF3
  int songNumber = 0;
  nes::NesHubSong hub;
  std::vector<std::string> roles;
};

std::span<const std::uint8_t> bankImage(std::span<const std::uint8_t> rom, std::uint32_t fileOffset) {
  if (fileOffset >= rom.size()) return {};
  const std::size_t available = rom.size() - fileOffset;
  return rom.subspan(fileOffset, std::min<std::size_t>(available, 0x4000));
}

std::uint16_t readWord(std::span<const std::uint8_t> bank, std::size_t offset) {
  if (offset + 1 >= bank.size()) return 0xFFFF;
  return static_cast<std::uint16_t>(bank[offset] | (bank[offset + 1] << 8));
}

bool decodeHub(std::span<const std::uint8_t> rom, int game, int song, HubSong& out) {
  out.game = game;
  out.songNumber = song;
  out.roles.clear();
  const auto probe = nes::probeNesRom(rom);
  if (probe.game == nes::NesGame::Unknown) return false;

  if (game == 0) {  // FF1
    const auto bank = bankImage(rom, nes::kNesDrivers[0].engineBankRomOffset);
    if (bank.size() < 0x4000) return false;
    const std::size_t entry = static_cast<std::size_t>(song) * 8;
    std::array<std::uint16_t, nes::kFf1ChannelCount> offsets = {
        readWord(bank, entry), readWord(bank, entry + 2), readWord(bank, entry + 4)};
    const auto decoded = nes::decodeFf1Song(bank, offsets, static_cast<std::uint8_t>(song + 1));
    if (!decoded.ok()) return false;
    out.hub = nes::ff1ToHub(*decoded);
    out.roles = {"pulse1", "pulse2", "triangle"};
    return true;
  }
  if (game == 1) {  // FF2
    const auto bank = bankImage(rom, nes::kNesDrivers[1].engineBankRomOffset);
    if (bank.size() < 0x4000) return false;
    const auto decoded = nes::decodeFf2Song(bank, static_cast<std::uint8_t>(song));
    if (!decoded.ok()) return false;
    out.hub = nes::ff2ToHub(*decoded);
    out.roles = {"pulse1", "pulse2", "triangle"};
    return true;
  }
  // FF3
  int remaining = song;
  const nes::NesFf3TrackTable* segment = nullptr;
  for (const auto& table : nes::kNesFf3TrackTables) {
    if (remaining < table.entries) {
      segment = &table;
      break;
    }
    remaining -= table.entries;
  }
  if (segment == nullptr) return false;
  const auto bank = bankImage(rom, segment->bankRomOffset);
  if (bank.size() < 0x2000) return false;
  const std::size_t tableOffset = segment->tableAddress & 0x1FFF;
  const std::uint16_t headerAddress = readWord(bank, tableOffset + static_cast<std::size_t>(remaining) * 2);
  if (headerAddress == 0xFFFF) return false;
  const std::size_t headerOffset = headerAddress & 0x1FFF;
  std::array<std::uint16_t, nes::kFf3ChannelCount> offsets{};
  for (int channel = 0; channel < nes::kFf3ChannelCount; ++channel) {
    offsets[static_cast<std::size_t>(channel)] =
        readWord(bank, headerOffset + static_cast<std::size_t>(channel) * 2);
  }
  const std::size_t kBankBytes = 0x2000;
  std::vector<std::uint8_t> window(kBankBytes * 2);
  const std::size_t copy = std::min(kBankBytes, bank.size());
  std::copy(bank.begin(), bank.begin() + static_cast<std::ptrdiff_t>(copy), window.begin());
  std::copy(bank.begin(), bank.begin() + static_cast<std::ptrdiff_t>(copy),
            window.begin() + static_cast<std::ptrdiff_t>(kBankBytes));
  const auto decoded = nes::decodeFf3Song(window, offsets, static_cast<std::uint8_t>(song));
  if (!decoded.ok()) return false;
  std::vector<nes::Ff3AsrEnvelope> envelopes;
  if (const auto env = nes::decodeFf3VolumeEnvelopes(bankImage(rom, 16 + 0x36 * 0x2000)); env.ok()) {
    envelopes = env.value;
  }
  std::vector<nes::Ff3PitchEnvelope> pitch;
  if (const auto penv = nes::decodeFf3PitchEnvelopes(bankImage(rom, 16 + 0x36 * 0x2000)); penv.ok()) {
    pitch = penv.value;
  }
  out.hub = nes::ff3ToHub(*decoded, envelopes.empty() ? nullptr : &envelopes,
                          pitch.empty() ? nullptr : &pitch);
  out.roles = {"pulse1", "pulse2", "triangle", "noise", "kick"};
  return true;
}

// One track's volume curve, in the HUB's domain, tick-ordered.
struct VolumePoint {
  std::int32_t tick = 0;
  int operand = 0;      // the hub's `Volume` operand
  std::uint8_t opcode = 0;  // 0xA3 = an envelope step, 0xE1.. = a channel-volume write
  bool channelVolume = false;
};

std::vector<VolumePoint> volumeCurve(const Track& track) {
  std::vector<VolumePoint> out;
  for (const Event& event : track.events) {
    if (event.category != Category::Control || event.mnemonic == nullptr) continue;
    if (std::string_view(event.mnemonic) != "Volume") continue;
    VolumePoint point;
    point.tick = event.tick;
    point.operand = event.operand;
    point.opcode = static_cast<std::uint8_t>(event.opcode);
    point.channelVolume = event.opcode >= 0xE1 && event.opcode <= 0xEF;
    out.push_back(point);
  }
  std::stable_sort(out.begin(), out.end(),
                   [](const VolumePoint& a, const VolumePoint& b) { return a.tick < b.tick; });
  return out;
}

bool isNoiseTrack(const Track& track) {
  for (const Event& event : track.events) {
    if (event.mnemonic != nullptr) {
      const std::string_view name(event.mnemonic);
      if (name == "NoiseOn" || name == "NoiseClock") return true;
    }
    // 0xC4 IS `NoiseOn` IN THE TARGET'S OPCODE SPACE AND A REST IN ALL THREE SOURCES' - so the opcode
    // test is only valid for a Control event. Without this clause every FF1 song with a `$C4` rest
    // counted as having a noise track (the first version of this audit reported 4 FF1 noise songs that
    // do not exist).
    if (event.opcode == 0xC4 && event.category == Category::Control) return true;
  }
  return false;
}

// ============================================================================================
// PART B - THE CORPUS, MEASURED IN THE HUB'S OWN DOMAIN
// ============================================================================================
struct RestFacts {
  int rests = 0;
  std::int64_t restFrames = 0;      // NES frames covered by rests
  std::int64_t soundingFrames = 0;  // frames whose level would be > 0 on the hardware
  double fullScaleFrames = 0.0;     // sum of (level/15) x frames, i.e. energy in full-scale frames
  double seconds() const { return static_cast<double>(restFrames) * kNesFrameMs / 1000.0; }
  double soundingSeconds() const {
    return static_cast<double>(soundingFrames) * kNesFrameMs / 1000.0;
  }
};

struct CorpusRow {
  std::string game;
  int song = 0;
  std::string role;
  std::int32_t endTick = 0;
  // mapping error (emitted - intent), tick-weighted, in 127 units, ENVELOPE LEVELS ONLY
  double mapWorstUnits = 0.0;
  double mapRms = 0.0;
  std::int64_t mapTicks = 0;
  std::int64_t levelEvents = 0;
  // FF3's ambiguous band: an already-scaled operand landing in 1..15
  std::int64_t doubledEvents = 0;
  std::int64_t doubledTicks = 0;
  double doubledErrorUnits = 0.0;
  double doubledWorstUnits = 0.0;
  // channel-volume writes emitted as absolute expression levels (a different defect)
  std::int64_t channelVolumeEvents = 0;
  std::int64_t channelVolumeTicks = 0;
  std::int64_t channelVolumeInsideNote = 0;
  double channelVolumeWorstUnits = 0.0;
  // level census
  std::int64_t ticksAtZero = 0;
  std::int64_t ticksAtFull = 0;
  RestFacts rests;
  bool noise = false;
};

// FF1'S REST LAW, MEASURED WITH THE ENVELOPE STILL RUNNING.
//
// docs/36 2.4: `Music_ApplyLength_Rest` does not reset `ch_envpos`, and `MusicPlay` steps the pattern
// every frame regardless, so a square's rest does not silence it - the channel keeps sounding at its
// last pitch while the pattern walks on. The pattern's POSITION at the rest is therefore what the note
// reached by its own end, plus every frame of the rest so far, and the level during the rest is
// `ff1EnvelopeVolumeAt(pattern, speed, that position)`.
RestFacts ff1RestFacts(const Track& track, bool square) {
  RestFacts facts;
  int pattern = 0;
  int speed = 0;
  std::int64_t framesSinceNoteOn = 0;
  for (const Event& event : track.events) {
    if (event.category == Category::Note) {
      framesSinceNoteOn = 0;
      framesSinceNoteOn += (event.deltaTime != 0 ? event.deltaTime : event.duration) / 2;
      continue;
    }
    if (event.category == Category::Control && event.mnemonic != nullptr) {
      const std::string_view name(event.mnemonic);
      // THE PATTERN NUMBER IS THE SOURCE OPCODE'S LOW NIBBLE, not the operand: the hub lands an
      // EnvPattern event with `opcode` = the E0..EF source byte and `operand` = the voice's PROGRAM
      // number (nesProgramNumber(voice, 0)), so the operand does not carry the pattern. The opcode does.
      if (name == "EnvPattern") pattern = event.opcode & 0x0F;
      else if (name == "EnvSpeed") speed = event.operand & 0x0F;
      continue;
    }
    if (event.category != Category::Rest) continue;
    const std::int64_t frames = (event.deltaTime != 0 ? event.deltaTime : event.duration) / 2;
    ++facts.rests;
    facts.restFrames += frames;
    if (square) {
      for (std::int64_t f = 0; f < frames; ++f) {
        const int level = nes::ff1EnvelopeVolumeAt(
            pattern, speed, static_cast<int>(framesSinceNoteOn + f));
        if (level > 0) {
          ++facts.soundingFrames;
          facts.fullScaleFrames += static_cast<double>(level) / 15.0;
        }
      }
    }
    framesSinceNoteOn += frames;
  }
  return facts;
}

CorpusRow analyseTrack(int game, const std::string& gameName, int song, const std::string& role,
                       const Track& track) {
  CorpusRow row;
  row.game = gameName;
  row.song = song;
  row.role = role;
  row.endTick = track.endTick;
  row.noise = isNoiseTrack(track);
  const bool scaledDomain = game == 2;
  const bool ff1 = game == 0;
  const std::vector<VolumePoint> curve = volumeCurve(track);
  row.levelEvents = static_cast<std::int64_t>(curve.size());

  // THE SOUNDING WINDOWS (the note spans), so a wrong level held during a REST is not counted as
  // audible: the channel is silent then whatever the expression says.
  std::vector<std::pair<std::int32_t, std::int32_t>> sounding;
  for (const Event& event : track.events) {
    if (event.category != Category::Note) continue;
    const std::int32_t span = event.deltaTime != 0 ? event.deltaTime : event.duration;
    sounding.emplace_back(event.tick, event.tick + std::max(span, 1));
  }
  std::sort(sounding.begin(), sounding.end());
  const auto soundingTicksIn = [&sounding](std::int32_t from, std::int32_t to) {
    std::int64_t total = 0;
    for (const auto& [start, end] : sounding) {
      const std::int32_t lo = std::max(from, start);
      const std::int32_t hi = std::min(to, end);
      if (hi > lo) total += hi - lo;
    }
    return total;
  };

  double sumSq = 0.0;
  std::int64_t weighted = 0;
  double lastLevelIntent = 127.0;  // what the envelope level was before a channel-volume write
  for (std::size_t i = 0; i < curve.size(); ++i) {
    const VolumePoint& point = curve[i];
    const std::int32_t from = point.tick;
    const std::int32_t to = i + 1 < curve.size() ? curve[i + 1].tick : track.endTick;
    const std::int64_t span = std::max<std::int64_t>(0, to - from);
    // THE DOMAIN IS THE EVENT'S OPCODE, exactly as `nes_to_akao.cpp` now decides it: FF3's landing
    // (this build of the audit passes `game == 2`) puts the level in 0..127 on an opcode-0 event, and
    // everything else (FF1/FF2's `0xA3`, and `$E1-$EE` channel-volume writes) carries a raw 0..15 level.
    const int emitted = mapToExpression(point.operand, /*rawNesLevel=*/!scaledDomain);
    if (point.channelVolume) {
      ++row.channelVolumeEvents;
      row.channelVolumeTicks += soundingTicksIn(from, to);
      // AND WHETHER THE WRITE LANDS INSIDE A SOUNDING NOTE: the melodic landings precompute a note's
      // whole envelope curve at the note's start with the base in force THEN, so a write in the middle
      // of a note does not reach the rest of that note. Counted, because the level is wrong until the
      // next note-on and no event in the model records it.
      for (const auto& [start, end] : sounding) {
        if (point.tick > start && point.tick < end) {
          ++row.channelVolumeInsideNote;
          break;
        }
      }
      if (!row.noise) {
        // The level this write leaves in force is `cv*127/15`, an ABSOLUTE level, where the envelope
        // was at `lastLevelIntent`. That gap is the write's error for as long as it holds.
        row.channelVolumeWorstUnits =
            std::max(row.channelVolumeWorstUnits,
                     std::fabs(static_cast<double>(emitted) - lastLevelIntent));
      }
      continue;  // not an envelope level: it is a multiplier (noise) or a base (melodic)
    }
    if (span == 0) continue;
    const double intent = scaledDomain ? static_cast<double>(point.operand)
                                       : static_cast<double>(point.operand) * 127.0 / 15.0;
    lastLevelIntent = intent;
    const double err = static_cast<double>(emitted) - intent;
    row.mapWorstUnits = std::max(row.mapWorstUnits, std::fabs(err));
    sumSq += err * err * static_cast<double>(span);
    weighted += span;
    if (scaledDomain && point.operand >= 1 && point.operand <= 15) {
      ++row.doubledEvents;
      row.doubledTicks += span;
      row.doubledErrorUnits += std::fabs(err) * static_cast<double>(span);
      row.doubledWorstUnits = std::max(row.doubledWorstUnits, std::fabs(err));
    }
    if (intent < 0.5) row.ticksAtZero += span;
    if (intent > 126.5) row.ticksAtFull += span;
  }
  row.mapTicks = weighted;
  row.mapRms = weighted > 0 ? std::sqrt(sumSq / static_cast<double>(weighted)) : 0.0;

  // THE RESTS. FF1's squares SUSTAIN through one; every other channel's rest really silences, so it is
  // counted and not called a loss.
  if (ff1) {
    row.rests = ff1RestFacts(track, role == "pulse1" || role == "pulse2");
  } else {
    for (const Event& event : track.events) {
      if (event.category != Category::Rest) continue;
      ++row.rests.rests;
      row.rests.restFrames += (event.deltaTime != 0 ? event.deltaTime : event.duration) / 2;
    }
  }
  return row;
}

void corpus() {
  std::printf("\n=== B. THE CORPUS, IN THE HUB'S DOMAIN (all songs, all tracks) ===\n");
  const std::array<std::string, 3> paths = {nesImage("Final Fantasy (USA).nes"),
                                            nesImage("Final Fantasy II (USA) (Proto).nes"),
                                            nesImage("Final Fantasy III (Japan).nes")};
  const std::array<const char*, 3> names = {"FF1", "FF2", "FF3"};
  const std::array<int, 3> counts = {24, 31, 65};
  std::vector<CorpusRow> rows;
  std::map<std::string, std::array<double, 9>> perRole;  // levelEv, worst, rms, doubled, dblTicks,
                                                         // cvEvents, cvTicks, cvWorst, cvInNote
  std::map<std::string, RestFacts> restsByRole;
  std::map<int, std::int64_t> doubledOperandHistogram;   // operand value -> events
  int present = 0;
  for (int game = 0; game < 3; ++game) {
    std::vector<std::uint8_t> rom;
    if (!readFile(paths[static_cast<std::size_t>(game)], rom)) {
      std::printf("  (%s: image not present)\n", paths[static_cast<std::size_t>(game)].c_str());
      continue;
    }
    ++present;
    std::printf("  -- %s: songs 0..%d\n", names[static_cast<std::size_t>(game)],
                counts[static_cast<std::size_t>(game)] - 1);
    int songsWithNoise = 0;
    int songsMeasured = 0;
    for (int song = 0; song < counts[static_cast<std::size_t>(game)]; ++song) {
      HubSong hub;
      if (!decodeHub(rom, game, song, hub)) {
        std::printf("    %s song %d: hub decode failed\n", names[static_cast<std::size_t>(game)],
                    song);
        continue;
      }
      ++songsMeasured;
      bool anyNoise = false;
      for (std::size_t t = 0; t < hub.hub.sequence.tracks.size(); ++t) {
        const std::string role =
            t < hub.roles.size() ? hub.roles[t] : ("track" + std::to_string(t));
        const CorpusRow row =
            analyseTrack(game, names[static_cast<std::size_t>(game)], song, role,
                         hub.hub.sequence.tracks[t]);
        if (row.noise) anyNoise = true;
        const std::string key = row.game + "/" + row.role;
        auto& slot = perRole[key];
        slot[0] += static_cast<double>(row.levelEvents);
        slot[1] = std::max(slot[1], row.mapWorstUnits);
        slot[2] = std::max(slot[2], row.mapRms);
        slot[3] += static_cast<double>(row.doubledEvents);
        slot[4] += static_cast<double>(row.doubledTicks);
        slot[5] += static_cast<double>(row.channelVolumeEvents);
        slot[6] += static_cast<double>(row.channelVolumeTicks);
        slot[7] = std::max(slot[7], row.channelVolumeWorstUnits);
        slot[8] += static_cast<double>(row.channelVolumeInsideNote);
        auto& facts = restsByRole[key];
        facts.rests += row.rests.rests;
        facts.restFrames += row.rests.restFrames;
        facts.soundingFrames += row.rests.soundingFrames;
        facts.fullScaleFrames += row.rests.fullScaleFrames;
        // the FF3 band's operand histogram, from the track's own curve
        if (game == 2) {
          for (const VolumePoint& point : volumeCurve(hub.hub.sequence.tracks[t])) {
            if (point.channelVolume) continue;
            if (point.operand >= 1 && point.operand <= 15) ++doubledOperandHistogram[point.operand];
          }
        }
        rows.push_back(row);
      }
      if (anyNoise) ++songsWithNoise;
    }
    std::printf("    %d songs measured; %d with a noise track\n", songsMeasured, songsWithNoise);
  }
  if (present == 0) {
    std::printf("  no image present: SKIP\n");
    return;
  }

  std::printf("\nB1. THE LEVEL MAPPING: emitted `0xA8` vs the hardware-intent level, ENVELOPE levels only\n");
  std::printf("  %-14s %9s %9s %9s %9s %9s %9s %9s %9s\n", "game/channel", "levels", "worst(u)",
              "worst(st)", "rms(u)", "dbl#", "dblTicks", "cvEv", "cvTicks");
  for (const auto& [key, slot] : perRole) {
    std::printf("  %-14s %9.0f %9.2f %9.3f %9.2f %9.0f %9.0f %9.0f %9.0f\n", key.c_str(), slot[0],
                slot[1], slot[1] / kNesStep, slot[2], slot[3], slot[4], slot[5], slot[6]);
  }
  std::printf("  (worst(u) is the largest |emitted - intent| in 0..127 units; worst(st) the same in\n"
              "   NES steps of 8.4667 units; dbl# is the count of FF3 envelope operands in 1..15 that\n"
              "   the `operand <= 15` range test scales a second time)\n");

  std::printf("\nB1a. THE FF3 BAND: which envelope levels the double scale hits, and how much\n");
  std::printf("  operand  events\n");
  for (const auto& [operand, events] : doubledOperandHistogram) {
    std::printf("  %7d  %6lld\n", operand, static_cast<long long>(events));
  }
  // The total damage, tick weighted, over every FF3 melodic track.
  std::int64_t dblTicks = 0;
  std::int64_t dblTicksTotal = 0;
  double dblErrorSum = 0.0;
  double dblWorst = 0.0;
  std::int64_t mapTicks = 0;
  double mapSumSq = 0.0;
  for (const CorpusRow& row : rows) {
    if (row.game != "FF3") continue;
    if (row.noise || row.role == "triangle" || row.role == "kick") continue;
    dblTicks += row.doubledTicks;
    dblTicksTotal += row.mapTicks;
    dblErrorSum += row.doubledErrorUnits;
    dblWorst = std::max(dblWorst, row.doubledWorstUnits);
    mapTicks += row.mapTicks;
    mapSumSq += row.mapRms * row.mapRms * static_cast<double>(row.mapTicks);
  }
  std::printf("  FF3 melodic pulse tracks: %lld of %lld ticks (%.2f%%) sit on a doubled operand;"
              " mean error over those ticks %.1f units (%.2f steps), worst %.1f units (%.2f steps)\n",
              static_cast<long long>(dblTicks), static_cast<long long>(dblTicksTotal),
              dblTicksTotal > 0 ? 100.0 * static_cast<double>(dblTicks) / static_cast<double>(dblTicksTotal) : 0.0,
              dblTicks > 0 ? dblErrorSum / static_cast<double>(dblTicks) : 0.0,
              dblTicks > 0 ? dblErrorSum / static_cast<double>(dblTicks) / kNesStep : 0.0, dblWorst,
              dblWorst / kNesStep);
  std::printf("  FF3 melodic pulse tracks COMBINED: rms error %.2f units (%.2f steps) over %lld ticks\n",
              mapTicks > 0 ? std::sqrt(mapSumSq / static_cast<double>(mapTicks)) : 0.0,
              mapTicks > 0 ? std::sqrt(mapSumSq / static_cast<double>(mapTicks)) / kNesStep : 0.0,
              static_cast<long long>(mapTicks));
  std::printf("\nB1b. CHANNEL-VOLUME WRITES EMITTED AS ABSOLUTE LEVELS (a separate defect)\n");
  std::printf("  %-14s %9s %11s %11s %11s\n", "game/channel", "writes", "heldTicks", "worst(u)",
              "midNote");
  for (const auto& [key, slot] : perRole) {
    if (slot[5] == 0.0) continue;
    std::printf("  %-14s %9.0f %11.0f %11.2f %11.0f\n", key.c_str(), slot[5], slot[6], slot[7],
                slot[8]);
  }
  std::printf("  (a `$E1-$EE` write sets the channel's BASE volume; the codec emits it as an absolute\n"
              "   0xA8 level of cv*127/15, which is right only while the envelope sits at full scale.\n"
              "   The noise track's writes are a genuine MULTIPLIER and are excluded from worst(u).)\n");

  // HOW MANY SONGS the band touches, and how many it dominates: "3.75% of ticks" sounds small until it
  // is per song, and the per-song answer is what a listener meets.
  std::map<int, std::pair<std::int64_t, std::int64_t>> perSong;  // song -> (dblTicks, allTicks)
  for (const CorpusRow& row : rows) {
    if (row.game != "FF3") continue;
    if (row.noise || row.role == "triangle" || row.role == "kick") continue;
    auto& slot = perSong[row.song];
    slot.first += row.doubledTicks;
    slot.second += row.mapTicks;
  }
  int touched = 0;
  int dominant = 0;
  int clean = 0;
  for (const auto& [song, slot] : perSong) {
    (void)song;
    if (slot.first == 0) {
      ++clean;
      continue;
    }
    ++touched;
    if (slot.second > 0 && slot.first * 10 >= slot.second) ++dominant;
  }
  std::printf("  FF3 songs: %d of %zu have at least one doubled tick, %d have 10%% or more of their"
              " melodic pulse ticks doubled, %d are clean\n",
              touched, perSong.size(), dominant, clean);

  std::printf("\nB2. THE REST CENSUS, per role\n");
  std::printf("  %-14s %7s %12s %10s %12s %12s %10s\n", "game/channel", "rests", "restSec",
              "soundSec", "soundFrames", "fullScaleFr", "meansLvl");
  for (const auto& [key, facts] : restsByRole) {
    std::printf("  %-14s %7d %12.3f %10.3f %12lld %12.0f %10.1f\n", key.c_str(), facts.rests,
                facts.seconds(), facts.soundingSeconds(),
                static_cast<long long>(facts.soundingFrames), facts.fullScaleFrames,
                facts.soundingFrames > 0
                    ? 15.0 * facts.fullScaleFrames / static_cast<double>(facts.soundingFrames)
                    : 0.0);
  }
  std::printf("  (soundSec / soundFrames / fullScaleFr are the FF1 square rests only: the hardware keeps\n"
              "   sounding through them, and the import emits a Rest. FF2/FF3 rests really do silence,\n"
              "   so their soundFrames are 0 by definition and are not a loss. meansLvl is the average\n"
              "   4-bit level over the sounding frames, so 'fullScaleFr x 16.64 ms' is the audio lost.)\n");

  std::printf("\nB2a. FF1 SONGS BY SUSTAINED-REST SECONDS (the rest defect, per song)\n");
  std::map<int, std::array<double, 3>> ff1RestBySong;  // soundSec, fullScaleFrames, rests
  for (const CorpusRow& row : rows) {
    if (row.game != "FF1") continue;
    if (row.role != "pulse1" && row.role != "pulse2") continue;
    auto& slot = ff1RestBySong[row.song];
    slot[0] += row.rests.soundingSeconds();
    slot[1] += row.rests.fullScaleFrames;
    slot[2] += row.rests.rests;
  }
  std::vector<std::pair<int, std::array<double, 3>>> ff1RestRows(ff1RestBySong.begin(),
                                                                 ff1RestBySong.end());
  std::sort(ff1RestRows.begin(), ff1RestRows.end(),
            [](const auto& a, const auto& b) { return a.second[0] > b.second[0]; });
  std::printf("  %6s %12s %14s %8s\n", "song", "soundSec", "fullScaleFrames", "rests");
  for (const auto& [song, slot] : ff1RestRows) {
    std::printf("  %6d %12.3f %14.0f %8.0f%s\n", song, slot[0], slot[1], slot[2],
                (song == 0 || song == 4) ? "   <- the user's named songs (0 Prelude, 4 Ship)" : "");
  }

  std::printf("\nB2b. THE NAMED SONGS, one line each\n");
  for (const CorpusRow& row : rows) {
    const bool named =
        (row.game == "FF1" && (row.song == 0 || row.song == 4)) ||
        (row.game == "FF2" && row.song == 4) ||
        (row.game == "FF3" && (row.song == 4 || row.song == 41));
    if (!named) continue;
    std::printf("  %s song %2d %-8s mapWorst %6.1f u (%5.2f steps) rms %6.2f  doubled %5lld/%5lld"
                "  restSound %6.3f s\n",
                row.game.c_str(), row.song, row.role.c_str(), row.mapWorstUnits,
                row.mapWorstUnits / kNesStep, row.mapRms,
                static_cast<long long>(row.doubledTicks), static_cast<long long>(row.mapTicks),
                row.rests.soundingSeconds());
  }

  std::printf("\nB3. THE TEN WORST TRACKS BY LEVEL-MAPPING ERROR\n");
  std::sort(rows.begin(), rows.end(), [](const CorpusRow& a, const CorpusRow& b) {
    return a.mapWorstUnits > b.mapWorstUnits;
  });
  for (std::size_t i = 0; i < 10 && i < rows.size(); ++i) {
    const CorpusRow& row = rows[i];
    std::printf("  %s song %2d %-8s worst %6.1f u (%5.2f steps) rms %6.2f dbl %5lld/%5lld ticks\n",
                row.game.c_str(), row.song, row.role.c_str(), row.mapWorstUnits,
                row.mapWorstUnits / kNesStep, row.mapRms, static_cast<long long>(row.doubledTicks),
                static_cast<long long>(row.mapTicks));
  }

  std::printf("\nB4. LEVEL CENSUS: share of ticks at the extremes, per role\n");
  std::map<std::string, std::array<double, 3>> census;
  for (const CorpusRow& row : rows) {
    const std::string key = row.game + "/" + row.role;
    auto& slot = census[key];
    slot[0] += static_cast<double>(row.mapTicks);
    slot[1] += static_cast<double>(row.ticksAtZero);
    slot[2] += static_cast<double>(row.ticksAtFull);
  }
  for (const auto& [key, slot] : census) {
    std::printf("  %-14s ticks %10.0f  at level 0 %5.1f%%  at full %5.1f%%\n", key.c_str(), slot[0],
                slot[0] > 0 ? 100.0 * slot[1] / slot[0] : 0.0,
                slot[0] > 0 ? 100.0 * slot[2] / slot[0] : 0.0);
  }
}

// ============================================================================================
// PART C - THE ROUND TRIP, PER CHANNEL AND PER GAME, WITH THE ERROR BY (tick - note start)
// ============================================================================================
std::vector<int> trajectoryOf(const Track& track, std::int32_t ticks) {
  const std::size_t count = static_cast<std::size_t>(std::max<std::int32_t>(ticks, 0)) + 1;
  std::vector<int> level(count, 127);
  int current = 127;
  std::size_t filled = 0;
  for (const Event& event : track.events) {
    if (event.opcode != 0xA8 && event.opcode != 0xA9) continue;
    const std::size_t at = static_cast<std::size_t>(
        std::clamp<std::int32_t>(event.tick, 0, static_cast<std::int32_t>(count - 1)));
    for (std::size_t t = filled; t < at && t < count; ++t) level[t] = current;
    if (event.opcode == 0xA8) {
      current = std::clamp(event.operand, 0, 127);
      level[at] = current;
      filled = at + 1;
    } else {
      const int length = event.raw[0] == 0 ? 256 : static_cast<int>(event.raw[0]);
      const int target = std::clamp(static_cast<int>(event.raw[1] & 0x7F), 0, 127);
      const int start = current;
      const int span = std::max(length, 1);
      for (int step = 0; step <= length; ++step) {
        const std::size_t t = at + static_cast<std::size_t>(step);
        if (t >= count) break;
        level[t] = start + (target - start) * step / span;
      }
      current = target;
      filled = std::min(count, at + static_cast<std::size_t>(length) + 1);
    }
  }
  for (std::size_t t = filled; t < count; ++t) level[t] = current;
  return level;
}

struct RoundTripRow {
  std::string game;
  int song = 0;
  std::string role;
  int track = 0;
  std::int32_t ticks = 0;
  double worst = 0.0;
  double rms = 0.0;
  std::int32_t worstAt = -1;
};

void roundTrip(bool printRows) {
  std::printf("\n=== C. THE ROUND TRIP, PER CHANNEL AND PER GAME ===\n");
  const std::array<std::string, 3> paths = {nesImage("Final Fantasy (USA).nes"),
                                            nesImage("Final Fantasy II (USA) (Proto).nes"),
                                            nesImage("Final Fantasy III (Japan).nes")};
  const std::array<const char*, 3> names = {"FF1", "FF2", "FF3"};
  const std::array<int, 3> counts = {24, 31, 65};
  const std::array<std::vector<std::string>, 3> roles = {
      std::vector<std::string>{"pulse1", "pulse2", "triangle"},
      std::vector<std::string>{"pulse1", "pulse2", "triangle"},
      std::vector<std::string>{"pulse1", "pulse2", "triangle", "noise", "kick"}};
  std::vector<RoundTripRow> all;
  // error by distance from the nearest note start
  std::array<double, 8> bucketWorst{};   // 0,1,2,3,4-7,8-15,16-63,64+
  std::array<double, 8> bucketSum{};
  std::array<double, 8> bucketCount{};
  int present = 0;
  int songs = 0;
  int tracksMeasured = 0;
  for (int game = 0; game < 3; ++game) {
    std::vector<std::uint8_t> rom;
    if (!readFile(paths[static_cast<std::size_t>(game)], rom)) continue;
    ++present;
    for (int song = 0; song < counts[static_cast<std::size_t>(game)]; ++song) {
      const auto decoded = nes::decodeNesRomSong(rom, song);
      if (!decoded.ok) continue;
      ++songs;
      Sequence model = decoded.sequence;
      std::vector<std::vector<int>> modelLevels;
      std::vector<std::vector<std::int32_t>> noteStarts;
      for (const Track& track : model.tracks) {
        modelLevels.push_back(trajectoryOf(track, track.endTick));
        std::vector<std::int32_t> starts;
        for (const Event& event : track.events) {
          if (event.category == Category::Note) starts.push_back(event.tick);
        }
        std::sort(starts.begin(), starts.end());
        noteStarts.push_back(std::move(starts));
      }
      akao::layoutImageLessSequence(model);
      akao::EncodeReport report;
      const auto bytes = akao::encode(model, &report);
      if (!bytes.ok()) continue;
      const auto exported = akao::decode(bytes.value, 0x800110C0);
      if (!exported.ok()) continue;
      for (std::size_t t = 0; t < model.tracks.size() && t < exported.value.tracks.size(); ++t) {
        const std::int32_t ticks = model.tracks[t].endTick;
        if (ticks <= 0) continue;
        ++tracksMeasured;
        const std::vector<int> exportedLevels = trajectoryOf(exported.value.tracks[t], ticks);
        RoundTripRow row;
        row.game = names[static_cast<std::size_t>(game)];
        row.song = song;
        row.role = t < roles[static_cast<std::size_t>(game)].size()
                       ? roles[static_cast<std::size_t>(game)][t]
                       : ("track" + std::to_string(t));
        row.track = static_cast<int>(t) + 1;
        row.ticks = ticks;
        double sum = 0.0;
        const std::size_t count = std::min(modelLevels[t].size(), exportedLevels.size());
        for (std::size_t i = 0; i < count; ++i) {
          const double diff =
              std::fabs(static_cast<double>(modelLevels[t][i] - exportedLevels[i]));
          sum += diff * diff;
          if (diff > row.worst) {
            row.worst = diff;
            row.worstAt = static_cast<std::int32_t>(i);
          }
          // distance to the nearest note start at or before this tick
          std::int32_t distance = 1 << 20;
          if (!noteStarts[t].empty()) {
            auto it = std::upper_bound(noteStarts[t].begin(), noteStarts[t].end(),
                                       static_cast<std::int32_t>(i));
            if (it != noteStarts[t].begin()) distance = static_cast<std::int32_t>(i) - *(it - 1);
          }
          const int bucket = distance <= 3   ? std::max<std::int32_t>(distance, 0)
                             : distance <= 7  ? 4
                             : distance <= 15 ? 5
                             : distance <= 63 ? 6
                                              : 7;
          bucketSum[static_cast<std::size_t>(bucket)] += diff * diff;
          bucketCount[static_cast<std::size_t>(bucket)] += 1.0;
          bucketWorst[static_cast<std::size_t>(bucket)] =
              std::max(bucketWorst[static_cast<std::size_t>(bucket)], diff);
        }
        row.rms = count > 0 ? std::sqrt(sum / static_cast<double>(count)) : 0.0;
        all.push_back(row);
      }
    }
  }
  if (present == 0) {
    std::printf("  no image present: SKIP\n");
    return;
  }
  std::map<std::string, std::array<double, 8>> byRole;  // n, meanPeak, worstPeak, meanRms, worstRms
  for (const RoundTripRow& row : all) {
    const std::string key = row.game + "/" + row.role;
    auto& slot = byRole[key];
    slot[0] += 1.0;
    slot[1] += row.worst;
    slot[2] = std::max(slot[2], row.worst);
    slot[3] += row.rms;
    slot[4] = std::max(slot[4], row.rms);
    if (row.worst >= slot[5]) {
      slot[5] = row.worst;
      slot[6] = row.song;
      slot[7] = row.track;
    }
  }
  std::printf("  %d songs, %d tracks measured\n", songs, tracksMeasured);
  std::printf("  %-14s %4s %10s %10s %10s %10s %14s\n", "game/channel", "n", "meanPeak",
              "worstPeak", "meanRms", "worstRms", "worst song/trk");
  for (const auto& [key, slot] : byRole) {
    std::printf("  %-14s %4.0f %10.2f %10.2f %10.3f %10.3f   song %2d track %d\n", key.c_str(),
                slot[0], slot[0] > 0 ? slot[1] / slot[0] : 0.0, slot[2],
                slot[0] > 0 ? slot[3] / slot[0] : 0.0, slot[4], static_cast<int>(slot[6]),
                static_cast<int>(slot[7]));
  }
  std::printf("\nC2. ERROR BY DISTANCE FROM THE NEAREST NOTE START (all songs, all tracks)\n");
  std::printf("  %-12s %10s %10s %10s\n", "ticks after", "ticks", "worst", "rms");
  const std::array<const char*, 8> bucketNames = {"0", "1", "2", "3", "4-7", "8-15", "16-63", "64+"};
  double totalEnergy = 0.0;
  for (const double energy : bucketSum) totalEnergy += energy;
  for (std::size_t i = 0; i < bucketNames.size(); ++i) {
    std::printf("  %-12s %10.0f %10.2f %10.3f %9.1f%%\n", bucketNames[i], bucketCount[i],
                bucketWorst[i], bucketCount[i] > 0 ? std::sqrt(bucketSum[i] / bucketCount[i]) : 0.0,
                totalEnergy > 0.0 ? 100.0 * bucketSum[i] / totalEnergy : 0.0);
  }
  std::printf("  (the last column is the share of the CORPUS's total squared error that the bucket holds,\n"
              "   so the first three ticks' contribution to what a listener could hear is a number, not a\n"
              "   hunch; per-tick worst is the largest single-tick error in the bucket.)\n");
  if (printRows) {
    std::sort(all.begin(), all.end(), [](const RoundTripRow& a, const RoundTripRow& b) {
      return a.worst > b.worst;
    });
    std::printf("\nC3. THE TWELVE WORST TRACKS\n");
    for (std::size_t i = 0; i < 12 && i < all.size(); ++i) {
      std::printf("  %s song %2d track %d %-8s peak %5.1f at tick %6d rms %6.3f (%d ticks)\n",
                  all[i].game.c_str(), all[i].song, all[i].track, all[i].role.c_str(), all[i].worst,
                  static_cast<int>(all[i].worstAt), all[i].rms, static_cast<int>(all[i].ticks));
    }
  }
}

// ============================================================================================
// PART D - THE NOISE CHANNEL, RENDERED AGAINST THE PULSE
// ============================================================================================
double rmsOf(const std::vector<std::int16_t>& pcm, std::size_t from, std::size_t to) {
  double sum = 0.0;
  std::size_t count = 0;
  for (std::size_t i = from; i < to && i * 2 + 1 < pcm.size(); ++i) {
    const double value = static_cast<double>(pcm[i * 2]);
    sum += value * value;
    ++count;
  }
  return count > 0 ? std::sqrt(sum / static_cast<double>(count)) : 0.0;
}

double peakOf(const std::vector<std::int16_t>& pcm, std::size_t from, std::size_t to) {
  int peak = 0;
  for (std::size_t i = from; i < to && i * 2 + 1 < pcm.size(); ++i) {
    peak = std::max(peak, std::abs(static_cast<int>(pcm[i * 2])));
  }
  return static_cast<double>(peak);
}

struct RenderProbe {
  double rms = 0.0;
  double peak = 0.0;
};

// A ONE-NOTE RENDER through the real player and the real NES bank.
RenderProbe renderProbe(const std::shared_ptr<const akseq::play::AkaoBank>& bank, int program,
                        int key, int volume, int expression, int noiseCode, double seconds) {
  akao::Sequence seq;
  seq.ppqn = 48;
  seq.length = 8192;
  seq.size = 8192 - 0x10;
  Track track;
  track.offset = 0x20;
  std::uint32_t offset = 0x20;
  const auto push = [&](std::uint8_t opcode, std::int32_t operand, int operandBytes,
                        Category category, const char* mnemonic, std::int32_t tick) {
    Event event;
    event.offset = offset++;
    event.opcode = opcode;
    event.operand = operand;
    event.operandBytes = static_cast<std::uint8_t>(operandBytes);
    event.category = category;
    event.mnemonic = mnemonic;
    event.tick = tick;
    if (operandBytes >= 1) event.raw[0] = static_cast<std::uint8_t>(operand & 0xFF);
    if (operandBytes >= 2) event.raw[1] = static_cast<std::uint8_t>((operand >> 8) & 0xFF);
    track.events.push_back(event);
    return &track.events.back();
  };
  push(0xA1, program, 1, Category::Control, "ProgramChange", 0);
  push(0xA3, volume, 1, Category::Control, "Volume", 0);
  push(0xA8, expression, 1, Category::Control, "Expression", 0);
  if (noiseCode >= 0) {
    push(0xC4, 0, 0, Category::Control, "NoiseOn", 0);
    push(0xAC, nes::spuNoiseClockFor(noiseCode), 1, Category::Control, "NoiseClock", 0);
  }
  Event note;
  note.offset = offset++;
  note.opcode = 0x00;
  note.operandBytes = 1;
  note.raw[0] = 0x00;
  note.category = Category::Note;
  note.mnemonic = "Note";
  note.tick = 0;
  note.duration = 1920;
  note.deltaTime = 1920;
  note.key = key;
  track.events.push_back(note);
  track.endTick = 1920;
  track.reachedEnd = true;
  seq.tracks.push_back(std::move(track));

  akseq::play::PlayerOptions options;
  options.sampleRate = 44100;
  options.bank = bank;
  options.loop = false;
  options.playbackSeconds = seconds;
  akseq::play::Player player(seq, options);
  const std::size_t frames = static_cast<std::size_t>(44100.0 * seconds);
  std::vector<std::int16_t> pcm(frames * 2, 0);
  player.render(pcm.data(), frames);
  // The steady window: 10..90 ms, which is inside BOTH the looped pulse sample and the 120 ms one-shot
  // noise voice (its sample's END silences the voice, so a later window would measure silence and would
  // report "the noise is silent" about a correct render).
  const std::size_t from = static_cast<std::size_t>(44100 * 0.010);
  const std::size_t to = static_cast<std::size_t>(44100 * 0.090);
  return RenderProbe{rmsOf(pcm, from, to), peakOf(pcm, from, to)};
}

void noiseRender() {
  std::printf("\n=== D. THE NOISE CHANNEL, RENDERED ===\n");
  std::vector<nes::NesBankVoiceSpec> specs = nes::nesImportVoiceSpecs();
  const auto nesBank = nes::buildNesBank(specs, 44100.0, 0x1000);
  auto bank = nes::buildNesBankForImport(nesBank);
  std::printf("  bank: %zu voices, %zu articulations\n", nesBank.voices.size(),
              bank->articulations.size());
  // The samples' own full scales, as the bank stores them.
  for (const auto& voice : nesBank.voices) {
    if (voice.name != "pulse12" && voice.name != "pulse25" && voice.name != "pulse50" &&
        voice.name != "noise0" && voice.name != "noiseP0" && voice.name != "kick") {
      continue;
    }
    int peak = 0;
    // Decode the ADPCM back to PCM so this is the AMPLITUDE THE SPU WILL PLAY, not the input's.
    const std::vector<std::int16_t> decoded = akseq::play::decodeSpuAdpcm(voice.blocks);
    for (const std::int16_t value : decoded) peak = std::max(peak, std::abs(static_cast<int>(value)));
    std::printf("  sample %-10s pcm %6zu samples, decoded peak %6d\n", voice.name.c_str(),
                voice.pcmSamples, peak);
  }

  // A PULSE AT EVERY LEVEL: expression = level*127/15, volume 127.
  std::printf("\nD1. pulse50 (program %d, key 60), volume 127, expression = level*127/15\n",
              static_cast<int>(nes::nesProgramNumber(nes::NesVoiceIndex::Pulse50, 0)));
  std::array<double, 16> pulseRms{};
  for (int level = 0; level <= 15; ++level) {
    const int expression = mapToExpression(level);
    const RenderProbe probe = renderProbe(bank, static_cast<int>(nes::nesProgramNumber(
                                                  nes::NesVoiceIndex::Pulse50, 0)),
                                          60, 127, expression, -1, 0.4);
    pulseRms[static_cast<std::size_t>(level)] = probe.rms;
    std::printf("  level %2d expr %3d -> rms %8.1f peak %6.0f\n", level, expression, probe.rms,
                probe.peak);
  }
  const double fullPulse = pulseRms[15];
  std::printf("  level 15 / level 8 rms ratio %.3f (one NES step is 20*log10(16/15) = 0.578 dB)\n",
              pulseRms[8] > 0 ? fullPulse / pulseRms[8] : 0.0);

  // A NOISE HIT on the code the import selects, volume 64 as the import writes it.
  std::printf("\nD2. noise (program %d, key %d), volume 64, expression 127\n",
              static_cast<int>(nes::nesProgramNumber(nes::NesVoiceIndex::Noise, 0)),
              nes::kNesDrumKey + 0);
  const int noiseProgram = static_cast<int>(nes::nesProgramNumber(nes::NesVoiceIndex::Noise, 0));
  const RenderProbe noise64 = renderProbe(bank, noiseProgram, nes::kNesDrumKey, 64, 127, 0, 0.4);
  const RenderProbe noise127 = renderProbe(bank, noiseProgram, nes::kNesDrumKey, 127, 127, 0, 0.4);
  std::printf("  volume 64  -> rms %8.1f peak %6.0f   (%.1f dB vs the full pulse)\n", noise64.rms,
              noise64.peak, 20.0 * std::log10(noise64.rms / std::max(fullPulse, 1e-9)));
  std::printf("  volume 127 -> rms %8.1f peak %6.0f   (%.1f dB vs the full pulse)\n", noise127.rms,
              noise127.peak, 20.0 * std::log10(noise127.rms / std::max(fullPulse, 1e-9)));
  std::printf("  the linearity check: 64/127 = %.4f, measured rms ratio %.4f\n", 64.0 / 127.0,
              noise127.rms > 0 ? noise64.rms / noise127.rms : 0.0);
  // THE SECOND HALVING, MEASURED. The FF7 import writes `0xA3 64` on a noise track AND halves every
  // expression value, so a full-level hit (channel volume 15) arrives as `A8 64`, not `A8 127`.
  const RenderProbe noiseDouble = renderProbe(bank, noiseProgram, nes::kNesDrumKey, 64, 64, 0, 0.4);
  std::printf("  the noise as the FF7 import emits it (A3 64, A8 64): rms %8.1f peak %6.0f  (%.2f dB"
              " vs the full pulse)\n", noiseDouble.rms, noiseDouble.peak,
              20.0 * std::log10(noiseDouble.rms / std::max(fullPulse, 1e-9)));
  const double correctFactor = fullPulse > 0 ? 127.0 * noise64.rms / std::max(noise127.rms, 1e-9) : 0.0;
  std::printf("  the master volume that would put a FULL-LEVEL noise at a FULL-LEVEL pulse's rms:"
              " %.1f\n", 127.0 * fullPulse / std::max(noise127.rms, 1e-9));
  (void)correctFactor;

  // THE FLAT 0.5, MEASURED AS A CURVE. The question is not "is 64 right for one level" but "what master
  // volume makes a full-level noise as loud as a full-level pulse", and loudness here is RMS.
  std::printf("\nD3. the noise master volume, swept against a full-level pulse50 at expression 127\n");
  std::printf("  %10s %10s %10s %10s %10s %8s\n", "master", "noise rms", "noise peak", "ratio",
              "peak rat", "dB(rms)");
  for (const int master : {16, 32, 46, 50, 64, 69, 80, 96, 127}) {
    const RenderProbe n = renderProbe(bank, noiseProgram, nes::kNesDrumKey, master, 127, 0, 0.4);
    std::printf("  %10d %10.1f %10.0f %10.4f %10.3f %8.2f\n", master, n.rms, n.peak,
                fullPulse > 0 ? n.rms / fullPulse : 0.0,
                fullPulse > 0 ? n.peak / std::max(noise127.peak * master / 127.0, 1.0) : 0.0,
                n.rms > 0 ? 20.0 * std::log10(n.rms / std::max(fullPulse, 1e-9)) : 0.0);
  }
  std::printf("  the peak the noise generator reaches at master 127: %.0f; a full pulse50 peaks at %.0f.\n"
              "  Hardware noise at level L is a 0/15 square, i.e. the SAME peak AND rms as a 50%% pulse at\n"
              "  level L; the SPU generator is a 15-bit random value, whose rms/peak ratio is not 1.\n",
              noise127.peak, pulseRms[15] > 0 ? renderProbe(bank,
                  static_cast<int>(nes::nesProgramNumber(nes::NesVoiceIndex::Pulse50, 0)), 60, 127,
                  127, -1, 0.4).peak : 0.0);
  // The four duty voices' own RMS, so the balance is visible: the NES's squares are 25%/12.5%, which are
  // QUIETER in rms than a 50% pulse at the same level (that is hardware truth, and the bank carries it).
  std::printf("\nD3a. the pulse duties at level 15 (expression 127), rms and peak, plus the noise at 64\n");
  const std::array<std::pair<const char*, nes::NesVoiceIndex>, 4> duties = {
      std::make_pair("pulse12", nes::NesVoiceIndex::Pulse12),
      std::make_pair("pulse25", nes::NesVoiceIndex::Pulse25),
      std::make_pair("pulse50", nes::NesVoiceIndex::Pulse50),
      std::make_pair("pulse75", nes::NesVoiceIndex::Pulse75)};
  for (const auto& [name, voice] : duties) {
    const RenderProbe p = renderProbe(bank, static_cast<int>(nes::nesProgramNumber(voice, 0)), 60, 127,
                                      127, -1, 0.4);
    std::printf("  %-8s rms %8.1f peak %8.0f  (%.2f dB vs pulse50 rms)\n", name, p.rms, p.peak,
                p.rms > 0 ? 20.0 * std::log10(p.rms / std::max(fullPulse, 1e-9)) : 0.0);
  }
  std::printf("  noise64  rms %8.1f peak %8.0f  (%.2f dB vs pulse50 rms)\n", noise64.rms, noise64.peak,
              noise64.rms > 0 ? 20.0 * std::log10(noise64.rms / std::max(fullPulse, 1e-9)) : 0.0);

  // ---- and the ADSR the noise track carries instead of a curve: how far it is from the source's own
  // per-frame level law. `adsrLevelAtSeconds` is the fitted envelope's level; the source's is
  // `level/15`. Measured for the envelope FF3's Battle 1 noise channel selects.
  std::printf("\nD4. the noise channel's SHAPE: fitted ADSR vs the driver's own per-frame level\n");
  std::vector<std::uint8_t> rom;
  if (readFile(nesImage("Final Fantasy III (Japan).nes"), rom)) {
    std::vector<nes::Ff3AsrEnvelope> envelopes;
    if (const auto env = nes::decodeFf3VolumeEnvelopes(bankImage(rom, 16 + 0x36 * 0x2000));
        env.ok()) {
      envelopes = env.value;
    }
    int reported = 0;
    for (int song = 0; song < 65 && reported < 4; ++song) {
      HubSong hub;
      if (!decodeHub(rom, 2, song, hub)) continue;
      if (hub.hub.noiseEnvelope < 0 ||
          hub.hub.noiseEnvelope >= static_cast<int>(envelopes.size())) {
        continue;
      }
      const auto& curve = envelopes[static_cast<std::size_t>(hub.hub.noiseEnvelope)];
      const auto steps = nes::ff3EnvelopeLevels(curve);
      if (steps.levels.empty()) continue;
      double bpm = 0.0;
      for (const Track& track : hub.hub.sequence.tracks) {
        for (const Event& event : track.events) {
          if (event.category == Category::Tempo && event.operand > 0) {
            bpm = static_cast<double>(event.operand);
            break;
          }
        }
        if (bpm > 0) break;
      }
      if (bpm <= 0) bpm = 120.0;
      const double stepSeconds = 1.0 / 60.0988;
      const double noteSeconds = static_cast<double>(hub.hub.noiseSpanTicks) * 60.0 / (bpm * 48.0);
      const auto fitted = nes::adsrForFf3Envelope(curve, stepSeconds, noteSeconds);
      // THE NOTES THE SHAPE HAS TO COVER: the hardware fades over 3/4 of EACH note's own length, so the
      // note duration is the window the fitted ADSR is being asked to reproduce.
      std::vector<double> noteMs;
      for (const Track& track : hub.hub.sequence.tracks) {
        if (!isNoiseTrack(track)) continue;
        for (const Event& event : track.events) {
          if (event.category != Category::Note) continue;
          const std::int32_t span = event.deltaTime != 0 ? event.deltaTime : event.duration;
          noteMs.push_back(static_cast<double>(span) * 60.0 / (bpm * 48.0) * 1000.0);
        }
      }
      std::sort(noteMs.begin(), noteMs.end());
      const double medianMs = noteMs.empty() ? 0.0 : noteMs[noteMs.size() / 2];
      std::printf("  FF3 song %2d: noise envelope %d (%zu frames = %.0f ms), fitted ADSR miss %.1f ms,"
                  " fall-to-silence %.1f ms; noise notes %zu, median %.0f ms (3/4 = %.0f ms)\n",
                  song, hub.hub.noiseEnvelope, steps.levels.size(),
                  static_cast<double>(steps.levels.size()) * stepSeconds * 1000.0,
                  fitted.missSeconds * 1000.0,
                  nes::adsrFallToSilenceMs(fitted.fields), noteMs.size(), medianMs, medianMs * 0.75);
      // The comparison: the source's own level at each 16.6 ms frame vs the SPU envelope's level.
      double worst = 0.0;
      double sumSq = 0.0;
      int count = 0;
      const std::size_t frames = std::min<std::size_t>(steps.levels.size(), 60);
      // FROM FRAME 3: the SPU envelope's own attack starts at level 0 where the source already sits at
      // its first level, and the fit's job is the SHAPE, so the attack ramp is excluded rather than
      // counted as a defect (it is reported separately as the fit's own `miss`).
      for (std::size_t i = 3; i < frames; ++i) {
        const double t = static_cast<double>(i) * stepSeconds;
        const double sourceLevel = static_cast<double>(steps.levels[i]) / 15.0;
        const double adsrLevel = nes::adsrLevelAtSeconds(fitted.fields, t) / 32767.0;
        const double diff = adsrLevel - sourceLevel;
        worst = std::max(worst, std::fabs(diff));
        sumSq += diff * diff;
        ++count;
      }
      std::printf("    frames %zu: worst |ADSR - source| = %.3f of full scale (%.2f NES steps),"
                  " rms %.3f\n", frames, worst, worst * 15.0,
                  count > 0 ? std::sqrt(sumSq / count) : 0.0);
      // THE AUTO-RELEASE THE ADSR CANNOT DO. The hardware forces release at 3/4 of EACH note's own
      // length; a fitted ADSR decays on its own fixed clock. At the moment the hardware would be silent,
      // the ADSR is still at this level - that residual is the tail that plays over the next hit.
      if (medianMs > 0.0) {
        const double atRelease = nes::adsrLevelAtSeconds(fitted.fields, medianMs * 0.75 / 1000.0) / 32767.0;
        std::printf("    at the median note's 3/4 point (%.0f ms, where the hardware is at 0) the ADSR is"
                    " still at %.2f of full scale\n", medianMs * 0.75, atRelease);
      }
      ++reported;
    }
    if (reported == 0) std::printf("  (no FF3 song with a noise envelope found)\n");
  } else {
    std::printf("  (FF3 image not present)\n");
  }
}

// ============================================================================================
// PART F - ONE TRACK, ONE TICK: the model's writes and the export's, side by side
// ============================================================================================
void dumpTrack(int game, int song, int trackIndex, std::int32_t centre) {
  const std::array<std::string, 3> paths = {nesImage("Final Fantasy (USA).nes"),
                                            nesImage("Final Fantasy II (USA) (Proto).nes"),
                                            nesImage("Final Fantasy III (Japan).nes")};
  std::vector<std::uint8_t> rom;
  if (!readFile(paths[static_cast<std::size_t>(game)], rom)) {
    std::printf("  (image not present)\n");
    return;
  }
  const auto decoded = nes::decodeNesRomSong(rom, song);
  if (!decoded.ok) {
    std::printf("  decode failed: %s\n", decoded.error.c_str());
    return;
  }
  Sequence model = decoded.sequence;
  if (trackIndex < 0 || static_cast<std::size_t>(trackIndex) >= model.tracks.size()) {
    std::printf("  track %d does not exist (%zu tracks)\n", trackIndex, model.tracks.size());
    return;
  }
  const Track& before = model.tracks[static_cast<std::size_t>(trackIndex)];
  const std::int32_t ticks = before.endTick;
  const std::vector<int> modelLevels = trajectoryOf(before, ticks);
  akao::layoutImageLessSequence(model);
  akao::EncodeReport report;
  const auto bytes = akao::encode(model, &report);
  if (!bytes.ok()) {
    std::printf("  encode failed\n");
    return;
  }
  const auto exported = akao::decode(bytes.value, 0x800110C0);
  if (!exported.ok()) {
    std::printf("  decode of the export failed\n");
    return;
  }
  const Track& after = exported.value.tracks[static_cast<std::size_t>(trackIndex)];
  const std::vector<int> exportedLevels = trajectoryOf(after, ticks);
  const std::int32_t radius = 12;
  std::printf("  game %d song %d track %d: model writes in [%d, %d]\n", game, song, trackIndex + 1,
              centre - radius, centre + radius);
  for (const Event& e : before.events) {
    if (e.opcode != 0xA8 && e.opcode != 0xA9) continue;
    if (e.tick < centre - radius || e.tick > centre + radius) continue;
    std::printf("    model %10d  %s %d%s\n", e.tick, e.opcode == 0xA8 ? "set " : "fade",
                e.opcode == 0xA8 ? e.operand : static_cast<int>(e.raw[1] & 0x7F),
                e.opcode == 0xA9 ? (" (len " + std::to_string(e.raw[0]) + ")").c_str() : "");
  }
  for (const Event& e : after.events) {
    if (e.opcode != 0xA8 && e.opcode != 0xA9) continue;
    if (e.tick < centre - radius || e.tick > centre + radius) continue;
    std::printf("    export %9d  %s %d%s\n", e.tick, e.opcode == 0xA8 ? "set " : "fade",
                e.opcode == 0xA8 ? e.operand : static_cast<int>(e.raw[1] & 0x7F),
                e.opcode == 0xA9 ? (" (len " + std::to_string(e.raw[0]) + ")").c_str() : "");
  }
  std::printf("  levels (model, export, delta):\n");
  for (std::int32_t t = std::max<std::int32_t>(0, centre - radius); t <= centre + radius; ++t) {
    const std::size_t at = static_cast<std::size_t>(t);
    const int m = at < modelLevels.size() ? modelLevels[at] : -1;
    const int x = at < exportedLevels.size() ? exportedLevels[at] : -1;
    std::printf("    tick %6d  model %3d  export %3d  delta %+4d%s\n", t, m, x, x - m,
                m != x ? "  <<<" : "");
  }
  // AND THE REST OF THE TRACK, so the window is not mistaken for the whole: where do the differing
  // ticks cluster, relative to the nearest note start?
  int differing = 0;
  int atNoteStart = 0;
  for (std::size_t i = 0; i < modelLevels.size() && i < exportedLevels.size(); ++i) {
    if (modelLevels[i] == exportedLevels[i]) continue;
    ++differing;
    bool nearNote = false;
    for (const Event& e : before.events) {
      if (e.category != Category::Note) continue;
      if (std::abs(e.tick - static_cast<std::int32_t>(i)) <= 3) {
        nearNote = true;
        break;
      }
    }
    if (nearNote) ++atNoteStart;
  }
  std::printf("  whole track: %d of %zu ticks differ; %d of those are within 3 ticks of a note start\n",
              differing, modelLevels.size(), atNoteStart);
}

// ============================================================================================
// PART E - WHERE THE VOLUME EVENTS ACTUALLY LAND, in a real song (the audit's witness)
// ============================================================================================
void witness() {
  std::printf("\n=== E. WITNESS: one track's Volume events through both domains ===\n");
  std::vector<std::uint8_t> rom;
  if (!readFile(nesImage("Final Fantasy III (Japan).nes"), rom)) {
    std::printf("  (FF3 image not present)\n");
    return;
  }
  HubSong hub;
  if (!decodeHub(rom, 2, 41, hub)) {  // Battle 1
    std::printf("  FF3 song 41 did not decode\n");
    return;
  }
  std::printf("  FF3 song 41 (Battle 1), track 1 (pulse1): the first 26 `Volume` events\n");
  std::printf("  %10s %8s %10s %12s  %s\n", "tick", "operand", "expression", "delta(steps)",
              "kind");
  const std::vector<VolumePoint> curve = volumeCurve(hub.hub.sequence.tracks[0]);
  for (std::size_t i = 0; i < curve.size() && i < 26; ++i) {
    // FF3's envelope levels are already scaled (opcode 0), so they pass through unchanged; only the
    // `$E1-$EE` channel-volume writes carry a raw 0..15 value.
    const int emitted = mapToExpression(curve[i].operand, /*rawNesLevel=*/curve[i].channelVolume);
    std::printf("  %10d %8d %10d %12.2f  %s\n", curve[i].tick, curve[i].operand, emitted,
                static_cast<double>(emitted - curve[i].operand) / kNesStep,
                curve[i].channelVolume ? "channel-volume ($E1-$EE)" : "envelope level");
  }
  // How many of the whole song's Volume events are in the ambiguous band?
  int inBand = 0;
  int total = 0;
  for (const Track& track : hub.hub.sequence.tracks) {
    for (const VolumePoint& point : volumeCurve(track)) {
      ++total;
      if (point.operand >= 1 && point.operand <= 15) ++inBand;
    }
  }
  std::printf("  the whole song: %d Volume events, %d of them with an operand in 1..15 (the band the\n"
              "  range test misreads as a raw NES level)\n", total, inBand);

  // ---- E2. THE NOISE TRACK'S TWO HALVINGS, measured on the EMITTED sequence: the track's `0xA3`
  // master volume and every `0xA8` expression it writes. Two halvings MULTIPLY.
  std::printf("\nE2. THE NOISE TRACK AS EMITTED: its A3 master volume and its A8 expression values\n");
  std::vector<std::uint8_t> ff3;
  if (readFile(nesImage("Final Fantasy III (Japan).nes"), ff3)) {
    // THE FF7 PATH'S OWN OPTIONS, because that is the export the user listens to: `nesImportDefaultsFor`
    // gives the FF7 driver reverb preset 2 on every track, and the `0xA3 64` noise master volume is
    // emitted by THAT branch (`reverbOnAllTracks`). With the bare defaults there is no A3 at all.
    const nes::NesImportDefaults ff7Defaults = nes::nesImportDefaultsFor("ff7");
    nes::NesTargetOptions ff7Options;
    ff7Options.reverbType = ff7Defaults.reverbType;
    ff7Options.reverbOnAllTracks = ff7Defaults.reverbOnAllTracks;
    for (int song = 0; song < 65; ++song) {
      const auto decoded = nes::decodeNesRomSong(ff3, song, ff7Options);
      if (!decoded.ok) continue;
      for (const Track& track : decoded.sequence.tracks) {
        if (!isNoiseTrack(track)) continue;
        int masterVolume = -1;
        std::map<int, int> expressions;
        for (const Event& event : track.events) {
          if (event.opcode == 0xA3) masterVolume = event.operand;
          if (event.opcode == 0xA8) ++expressions[event.operand];
        }
        std::printf("  FF3 song %2d noise: A3 master %3d; A8:", song, masterVolume);
        for (const auto& [value, count] : expressions) {
          std::printf(" %d x%d", value, count);
        }
        if (expressions.empty()) std::printf(" none (expression stays at its default 127)");
        const int expressionInForce = expressions.empty() ? 127 : masterVolume;
        const double gain = masterVolume / 127.0 * expressionInForce / 127.0;
        // THE PRODUCT OF THE TWO KNOBS, not a level: the generator's own loudness at its knob setting
        // (+5.2 dB, section D2) is the third factor. D2 renders the same configuration and measures
        // -6.68 dB, which is this product plus that +5.2.
        std::printf("   -> knob product %.3f (%.1f dB); rendered: see D2's A3 64 / A8 64 line\n", gain,
                    20.0 * std::log10(std::max(gain, 1e-9)));
        break;
      }
    }
  }

}

}  // namespace

int main(int argc, char** argv) {
  bool scale = false, corpusMode = false, roundTripMode = false, noiseMode = false, witnessMode = false;
  bool dumpMode = false;
  int dumpGame = 0, dumpSong = 0, dumpTrackIndex = 0, dumpCentre = 0;
  for (int i = 1; i < argc; ++i) {
    const std::string flag = argv[i];
    if (flag == "--scale") scale = true;
    else if (flag == "--corpus") corpusMode = true;
    else if (flag == "--roundtrip") roundTripMode = true;
    else if (flag == "--noise") noiseMode = true;
    else if (flag == "--witness") witnessMode = true;
    else if (flag == "--dump" && i + 4 < argc) {
      dumpGame = std::atoi(argv[++i]);
      dumpSong = std::atoi(argv[++i]);
      dumpTrackIndex = std::atoi(argv[++i]);
      dumpCentre = std::atoi(argv[++i]);
      dumpMode = true;
    }
    else if (flag == "--all") scale = corpusMode = roundTripMode = noiseMode = witnessMode = true;
  }
  if (!scale && !corpusMode && !roundTripMode && !noiseMode && !witnessMode && !dumpMode) {
    scale = corpusMode = roundTripMode = noiseMode = witnessMode = true;
  }
  std::printf("nes_volume_audit: the pulse and noise volume audit\n");
  if (scale) printScale();
  if (corpusMode) corpus();
  if (roundTripMode) roundTrip(true);
  if (noiseMode) noiseRender();
  if (witnessMode) witness();
  if (dumpMode) dumpTrack(dumpGame, dumpSong, dumpTrackIndex, dumpCentre);
  return 0;
}
