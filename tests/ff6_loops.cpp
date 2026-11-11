// Akao Sequencer -- FF6: THE EXACT LOOP, CHECKED ON THE BUILT BANK AND THROUGH THE REAL VOICE.
//
// =============================================================================================
// WHAT THIS PINS, AND WHY IT IS NOT ANOTHER SEAM STATISTIC
// =============================================================================================
//
// The user's report, twice: the imported FF6 samples' loops "start before an actual original loop point" and
// "on an odd part of the waveform", and the strings "are clicking when they play". The old conversion
// resampled 32000 -> 44100 and then SEARCHED for a loop point that landed acceptably on two incommensurate
// grids, so FF6's flute came out 34.92 periods long -- 3.5 samples out of phase -- splicing the wrong phase
// every 35 ms. The project's seam statistic called that clean (the step at a phase slip is 0.22x the body's own
// median step), which is why four earlier verdicts were wrong, and it is why the acceptance here is
// STRUCTURAL: an alignment and a splice that are exact or not, with the rendered wrap as the one statistic
// that is allowed to speak for the ear.
//
//   [1] ALIGNMENT. The PSX repeat address is a 16-byte block (28 samples), so the loop start AND the row's end
//       must both be whole blocks. An unaligned end is the one that gets missed: `encodeSpuAdpcm` zero-pads the
//       final block and the loop runs to the sample end, so up to 27 zeros land at the TAIL OF THE LOOP.
//   [2] NO MATERIAL IS DROPPED. `storedSamples / storedRate` must equal the source's duration
//       (`sourceSamples / 32000`) to within one stored block. A bank that is smaller than the un-resampled
//       source can only be smaller by discarding material -- a subagent did exactly that once, and the flute's
//       1968 source samples became 252 (docs/49 section 16.2).
//   [3] THE WIRING MATCHES THE SOLVE. Each row's stored rate, loop offset and stored length are compared
//       against `planExactLoop` re-run here from the ROM through `decodeBrr`, so a builder that solved
//       correctly and then stored something else fails.
//   [4] THE STRINGS REGRESSION. `strings` (library index 21) is the row the user reported clicking. Its loop
//       must remain EXACTLY ONE SOURCE BODY at the cartridge's own loop start, which is what makes the wrap a
//       copy join. A period-menu experiment stored it at 28000 Hz spliced on a 50-sample "period" and measured
//       6.1x the body's own step at 52.6% of peak -- an audible click -- so this row is pinned by name.
//   [5] THROUGH THE REAL VOICE. The flute is rendered with the actual SPU voice and the step at its wrap is
//       compared against the step the CARTRIDGE's own loop makes at the same join. A phase-slipped loop moves
//       that step; an exact one reproduces it.
//
// EXITS 3 AND CTest REPORTS SKIP when FF6SNES/ is absent, the same convention the other FF6 gates use. A
// skipped gate is never a passing one.
#include "akseq/chip/spu_voice.h"
#include "akseq/codec/snes/ff6_rom_songs_generated.h"
#include "akseq/codec/snes/ff6_sample_library_generated.h"
#include "akseq/play/akao_bank.h"
#include "akseq/play/loop_alignment.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

namespace snes = akseq::codec::snes;

namespace {

int g_checks = 0;
int g_failures = 0;

void Check(bool ok, const std::string& what) {
  ++g_checks;
  if (!ok) {
    ++g_failures;
    std::printf("  FAIL  %s\n", what.c_str());
  }
}

std::vector<std::uint8_t> ReadFile(const std::string& path) {
  std::ifstream in(path, std::ios::binary);
  if (!in) return {};
  return std::vector<std::uint8_t>((std::istreambuf_iterator<char>(in)),
                                   std::istreambuf_iterator<char>());
}

}  // namespace

int main() {
  using namespace akseq;
  using namespace akseq::play;

  const std::string romPath = std::string(AKSEQ_FF6_DIR) + "/Final Fantasy VI (Japan).sfc";
  const std::vector<std::uint8_t> rom = ReadFile(romPath);
  if (rom.empty()) {
    std::printf("***Skipped: no FF6 ROM at %s\n", romPath.c_str());
    return 3;
  }

  // "118 Gau" because it is the song whose seven instruments the tuning gate pins, so the two gates describe
  // the same bank. The builder walks the WHOLE library for every song, so the row set is not song-specific.
  std::string detail;
  const auto bank = akaoSnesBankForImport("ff6", rom, {}, "118 Gau", &detail);
  Check(bank != nullptr, "the FF6 bank builds for '118 Gau' (" + detail + ")");
  if (bank == nullptr) {
    std::printf("\n%d check(s), %d failure(s)\n", g_checks, g_failures);
    return 1;
  }

  std::printf("-- the bank: %zu articulation(s), %u bytes\n", bank->articulations.size(),
              bank->sampleSize);

  // ---- [1] + [2] + [3]: every row, against the arithmetic -------------------------------------------
  const auto RowEnd = [&](std::uint32_t start) {
    std::uint32_t end = bank->spuDest + bank->sampleSize;
    for (const AkaoArticulation& other : bank->articulations) {
      if (other.spuStart > start && other.spuStart < end) end = other.spuStart;
    }
    return end;
  };

  std::size_t loopedRows = 0;
  std::size_t oneShotRows = 0;
  std::size_t alignedRows = 0;
  std::size_t materialOkRows = 0;
  std::size_t wiringOkRows = 0;
  std::size_t rowsSeen = 0;
  std::size_t zonedRows = 0;
  std::size_t zonedLoopedRows = 0;
  for (std::size_t i = 0; i < bank->articulations.size() && i < snes::kFf6LibrarySampleCount; ++i) {
    const AkaoArticulation& a = bank->articulations[i];
    ++rowsSeen;
    // THE MULTI-ZONE NOISE ROW (docs/172 section 6): the resident-noise seed's row is the plan's
    // zoned instrument -- its sample is the appended zone recording at 44100 Hz with the loop at
    // block 0 -- so the exact-loop solve's per-row expectations do not describe it any more. The
    // install and its sample are pinned by tests/noise_key_zones.cpp; skipping here is the contract,
    // not a hole.
    if (bank->noiseSplitIndexForArticulation(i) >= 0) {
      ++zonedRows;
      if (snes::kFf6LibrarySamples[i].hasLoop != 0) ++zonedLoopedRows;
      continue;
    }
    const std::uint32_t end = RowEnd(a.spuStart);
    const std::uint32_t bytes = end > a.spuStart ? end - a.spuStart : 0;
    const std::size_t storedSamples = (bytes / 16u) * kPsxSamplesPerBlock;

    // [1] the two grids. `spuStart` and `spuLoop` are absolute SPU byte addresses, so a block boundary is a
    // multiple of 16 from `spuDest`, and the row's end is the next row's start (or the section end).
    const bool startOnGrid = (a.spuStart - bank->spuDest) % 16u == 0u;
    const bool loopOnGrid = (a.spuLoop - bank->spuDest) % 16u == 0u;
    const bool endOnGrid = (end - bank->spuDest) % 16u == 0u;
    if (startOnGrid && loopOnGrid && endOnGrid) ++alignedRows;

    const snes::Ff6LibrarySample& s = snes::kFf6LibrarySamples[i];
    if (s.romAddress == 0 || s.lengthBytes == 0 || s.romAddress + s.lengthBytes > rom.size() ||
        s.lengthBytes % 9 != 0) {
      continue;  // the builder skips these too; counted by rowsSeen
    }
    const BrrStream brr =
        decodeBrr(std::span<const std::uint8_t>(rom.data() + s.romAddress, s.lengthBytes));
    if (brr.pcm.size() < 32) continue;
    const std::size_t sourceTotal = brr.pcm.size();
    std::size_t sourceLoop = sourceTotal;
    if (s.hasLoop != 0) {
      std::size_t loopBlock = s.loopOffset / 9u;
      if (loopBlock >= sourceTotal / 16u) loopBlock = 0;
      sourceLoop = loopBlock * 16u;
    }
    const bool looped = s.hasLoop != 0;
    const std::size_t body = sourceTotal - sourceLoop;
    const ExactLoopPlan plan = looped ? planExactLoop(sourceTotal, sourceLoop, 0.0, kSnesSourceRate,
                                                      24000.0, 60000.0, 40)
                                      : ExactLoopPlan{};

    // [2] NO MATERIAL DROPPED, AND THE LOOP START SITS WHERE THE PLAN PUT IT.
    //
    // THE STORED STREAM MAY BE LONGER THAN THE SOURCE -- that is the whole-copy extension and it is the point.
    // It may never be SHORTER: a bank smaller than the un-resampled source can only be smaller by discarding
    // material, which is what a subagent did once when the flute's 1968 source samples became 252 and the whole
    // attack was gone (docs/49 section 16.2). The tolerance is one stored block, because the encoder pads the
    // final block to 28 samples.
    const double storedSeconds = static_cast<double>(storedSamples) / static_cast<double>(a.storedRateHz);
    const double sourceSeconds = static_cast<double>(sourceTotal) / kSnesSourceRate;
    const double slack = static_cast<double>(kPsxSamplesPerBlock) / static_cast<double>(a.storedRateHz);
    const bool coversSource = storedSeconds + slack >= sourceSeconds;
    // THE USER'S STEP 2: the loop start is not the cartridge's (it is a copy boundary AFTER it, which is where
    // the material continues), so what has to hold is that it is a whole number of bodies past the original
    // loop point -- never before it, which was the original complaint.
    const bool startIsCopyBoundary =
        !looped || (plan.solved && plan.startSource >= sourceLoop && body > 0 &&
                    (plan.startSource - sourceLoop) % body == 0);
    if (coversSource && startIsCopyBoundary) ++materialOkRows;

    if (looped) {
      ++loopedRows;
      const bool rateOk = plan.solved && a.storedRateHz == static_cast<std::uint32_t>(std::lround(plan.rate));
      const bool loopOk = plan.solved && (a.spuLoop - a.spuStart) == plan.startOutput / 28u * 16u;
      const bool lengthOk = plan.solved && storedSamples == plan.outputSamples;
      if (rateOk && loopOk && lengthOk) ++wiringOkRows;
      if (!plan.solved || !rateOk || !loopOk || !lengthOk) {
        Check(false, "library row " + std::to_string(i + 1) + " matches the solve (rate " +
                         std::to_string(a.storedRateHz) + ", loop offset " +
                         std::to_string(a.spuLoop - a.spuStart) + ", " + std::to_string(storedSamples) +
                         " stored samples)");
      }
    } else {
      ++oneShotRows;
      // [3] THE HYBRID RULE: a one-shot is not rate-converted, so it is stored at the cartridge's own 32000 Hz
      // at its own sample count (rounded up to a whole block by the encoder).
      const std::size_t expected = ((sourceTotal + kPsxSamplesPerBlock - 1) / kPsxSamplesPerBlock) *
                                   kPsxSamplesPerBlock;
      if (a.storedRateHz != 32000u || storedSamples != expected) {
        Check(false, "library row " + std::to_string(i + 1) + " is a one-shot stored at " +
                         std::to_string(a.storedRateHz) + " Hz in " + std::to_string(storedSamples) +
                         " samples (expected 32000 Hz, " + std::to_string(expected) + ")");
      }
    }
  }

  Check(rowsSeen == snes::kFf6LibrarySampleCount,
        "every library row produced an articulation (" + std::to_string(rowsSeen) + " of " +
            std::to_string(snes::kFf6LibrarySampleCount) + ")");
  const std::size_t evaluated = rowsSeen - zonedRows;
  Check(alignedRows == evaluated,
        "every row's start, loop start and end are whole 16-byte PSX blocks (" +
            std::to_string(alignedRows) + " of " + std::to_string(evaluated) + "; " +
            std::to_string(zonedRows) + " zoned noise row(s) skipped)");
  Check(materialOkRows == evaluated,
        "every row covers its source and keeps its loop start on a whole-copy boundary (" +
            std::to_string(materialOkRows) + " of " + std::to_string(evaluated) + "; " +
            std::to_string(zonedRows) + " zoned noise row(s) skipped)");
  Check(loopedRows == 43 - zonedLoopedRows,
        "the library's 43 looped rows are looped here (" + std::to_string(loopedRows) + ", minus " +
            std::to_string(zonedLoopedRows) + " zoned noise row(s) the plan re-sampled); the figure was 44 "
            "while the kick was mistakenly looped");
  Check(oneShotRows == 28, "and its 28 one-shots are one-shots (" + std::to_string(oneShotRows) + ")");
  Check(wiringOkRows == loopedRows,
        "every looped row's stored rate, loop offset and length match the solve (" +
            std::to_string(wiringOkRows) + " of " + std::to_string(loopedRows) + ")");

  // ---- [4] THE FLUTE, the row every figure in docs/49 is quoted against ------------------------------
  // Library index 15 (1-based), the row the tuning gate calls `flute` and this song reaches with program 33.
  {
    const std::size_t art = 14;
    const AkaoArticulation& a = bank->articulations[art];
    const std::uint32_t bytes = RowEnd(a.spuStart) - a.spuStart;
    std::printf("-- flute (art %zu): rate %u, %u bytes (%zu blocks), loop offset %u bytes (%zu blocks)\n",
                art, a.storedRateHz, bytes, static_cast<std::size_t>(bytes / 16u), a.spuLoop - a.spuStart,
                static_cast<std::size_t>((a.spuLoop - a.spuStart) / 16u));
    Check(a.storedRateHz == 32000u, "the flute keeps the SOURCE rate, so nothing is resampled at all");
    Check(bytes == 1344u, "the flute's stored row is 1344 bytes (84 blocks = 2352 samples)");
    Check(a.spuLoop - a.spuStart == 1216u, "its loop starts 1216 bytes (76 blocks = 2128 samples) in");
    // 224 samples of loop = 7 whole copies of the 32-sample body, which is what makes the wrap a copy join.
    const std::size_t loopSamples = static_cast<std::size_t>(bytes - (a.spuLoop - a.spuStart)) / 16u * 28u;
    Check(loopSamples == 224u, "and the loop is 224 samples = 7 whole source bodies");
    Check(bytes < 2560u, "which is smaller than the 2560 bytes the searching conversion stored");
  }

  // ---- [4b] THE STRINGS, the row the user heard clicking ---------------------------------------------
  // Library index 21 (1-based) = articulation 20. One body, at the cartridge's own loop start, at a rate above
  // the source (56000), so the join is the copy join the cartridge itself makes.
  {
    const std::size_t art = 20;
    const AkaoArticulation& a = bank->articulations[art];
    const snes::Ff6LibrarySample& s = snes::kFf6LibrarySamples[art];
    const BrrStream brr =
        decodeBrr(std::span<const std::uint8_t>(rom.data() + s.romAddress, s.lengthBytes));
    const std::size_t sourceLoop = (s.loopOffset / 9u) * 16u;
    const std::size_t bodySource = brr.pcm.size() - sourceLoop;
    const std::uint32_t bytes = RowEnd(a.spuStart) - a.spuStart;
    const std::size_t loopSamples = static_cast<std::size_t>(bytes - (a.spuLoop - a.spuStart)) / 16u * 28u;
    const double loopSourceSamples = loopSamples * kSnesSourceRate / static_cast<double>(a.storedRateHz);
    std::printf("-- strings (art %zu): rate %u, loop %zu samples = %.1f source samples (body %zu)\n", art,
                a.storedRateHz, loopSamples, loopSourceSamples, bodySource);
    Check(a.storedRateHz == 56000u, "strings is stored ABOVE the source rate (no band-limiting)");
    Check(std::fabs(loopSourceSamples - static_cast<double>(bodySource)) < 1.0,
          "and its loop is exactly ONE source body, so the wrap is the cartridge's own copy join (" +
              std::to_string(loopSourceSamples) + " vs " + std::to_string(bodySource) + " source samples)");
    // THE START IS THE CARTRIDGE'S OWN, mapped through the stored rate: `spuLoop` in output samples must be the
    // source loop start scaled by rate/32000. That is the user's first complaint -- "the loops start before an
    // actual original loop point" -- as an assertion.
    const double wantLoopOutput =
        static_cast<double>(sourceLoop) * static_cast<double>(a.storedRateHz) / kSnesSourceRate;
    const double haveLoopOutput =
        static_cast<double>((a.spuLoop - a.spuStart) / 16u) * static_cast<double>(kPsxSamplesPerBlock);
    Check(std::fabs(haveLoopOutput - wantLoopOutput) < 0.5,
          "at the cartridge's own loop start (" + std::to_string(haveLoopOutput) + " output samples vs " +
              std::to_string(wantLoopOutput) + " from source sample " + std::to_string(sourceLoop) + ")");
  }
  // ---- [4c] THE KICK, the row the user reported looping when it is a one-shot ------------------------
  //
  // THE USER'S REPORT (2026-10-18): "a percussive drum sample imported from FF6 looping (the kick) when
  // it's not supposed to". The cartridge answers it directly: the row's END-flagged BRR block is `0x05`
  // (END=1, LOOP=0), so the S-DSP plays it ONCE -- the runtime directory's interior loop field is not
  // what makes a voice repeat. MEASURED before the fix, the bank followed the directory and looped the
  // last 192 source samples (6 ms) for ever. This pins the one-shot three ways: the source bytes, the
  // encoded bank row, and the real voice.
  {
    const std::size_t art = 41;
    const AkaoArticulation& a = bank->articulations[art];
    const snes::Ff6LibrarySample& s = snes::kFf6LibrarySamples[art];
    const BrrStream brr =
        decodeBrr(std::span<const std::uint8_t>(rom.data() + s.romAddress, s.lengthBytes));
    const std::uint8_t endHeader = rom[s.romAddress + s.lengthBytes - 9u];
    const auto hex2 = [](unsigned value) {
      char text[8];
      std::snprintf(text, sizeof text, "%02X", value & 0xFFu);
      return std::string(text);
    };
    std::printf("-- kick (art %zu): END header 0x%s, %zu source samples, stored %u Hz, loop offset %u\n",
                art, hex2(endHeader).c_str(), brr.pcm.size(), a.storedRateHz, a.spuLoop - a.spuStart);
    Check((endHeader & 0x01u) != 0u, "the kick's last BRR block is END-flagged");
    Check((endHeader & 0x02u) == 0u,
          "and carries NO loop bit (END=1, LOOP=0), so the cartridge plays the kick once");
    Check(a.spuLoop == a.spuStart, "the kick articulation is a one-shot (spuLoop == spuStart)");
    Check(a.storedRateHz == 32000u, "the kick is stored at the cartridge's own rate, not resampled");

    // THE ENCODED ROW ENDS WITH END+MUTE, which is what stops a keyed voice for good -- the PS1
    // equivalent of the S-DSP's END-without-REPEAT, whose semantic tests/spu_loop_flags.cpp pins.
    const std::size_t startBlock = (a.spuStart - bank->spuDest) / 16u;
    std::uint8_t lastFlag = 0;
    std::size_t blocks = 0;
    for (std::size_t b = startBlock; b < bank->samples.size() / 16u; ++b) {
      lastFlag = bank->samples[b * 16u + 1u];
      ++blocks;
      if ((lastFlag & 0x01u) != 0u) break;
    }
    const std::size_t expectedSamples =
        ((brr.pcm.size() + kPsxSamplesPerBlock - 1) / kPsxSamplesPerBlock) * kPsxSamplesPerBlock;
    Check(blocks * kPsxSamplesPerBlock == expectedSamples,
          "the encoded kick is its one-shot length (" +
              std::to_string(blocks * kPsxSamplesPerBlock) + " stored samples vs " +
              std::to_string(expectedSamples) + ")");
    Check(lastFlag == 0x01u,
          "the encoded kick ends with End+Mute (0x01, got 0x" + hex2(lastFlag) +
              "), so the PS1 voice stops there");

    // THE REAL VOICE. At the natural rate the row is 2192 source samples = 68 ms; render half a second
    // and require the voice OFF and the output EXACTLY silent after the END -- which is what
    // "one-shot" means to the listener.
    chip::spu::ChipState state;
    state.setMainVolume(0x3FFF, 0x3FFF);
    state.ram.writeBlock(bank->spuDest / 16u, bank->samples.data(), bank->samples.size());
    chip::spu::Voice& voice = state.voices[0];
    // ABSOLUTE BLOCK ADDRESSES. `AkaoArticulation::spuStart`/`spuLoop` are absolute SPU byte addresses and
    // `Voice::startBlock`/`repeatAddress` are absolute 16-byte block indices into the same RAM the write
    // above landed at `spuDest`. (An earlier version of the flute check below subtracted `spuDest` here,
    // which pointed the voice 0x200 blocks -- one section -- before the row and rendered a DIFFERENT
    // sample while its statistics still passed; see the fix note there.)
    voice.startBlock = static_cast<std::uint16_t>(a.spuStart / 16u);
    voice.loop.repeatAddress = static_cast<std::uint16_t>(a.spuLoop / 16u);
    voice.pitch = static_cast<std::uint16_t>(chip::spu::kPitchUnity);
    voice.configure(a.adsr);
    voice.setVolume(0x3FFF, 0x3FFF);
    voice.keyOn(state.ram);
    const std::uint32_t frames = 22050;  // 0.5 s at 44.1 kHz: more than seven times the kick's length
    std::vector<std::int16_t> kickOut(static_cast<std::size_t>(frames) * 2, 0);
    chip::spu::render(state, kickOut.data(), frames);
    long double lateEnergy = 0.0;
    for (std::uint32_t f = frames / 2; f < frames; ++f) {
      const long double left = kickOut[static_cast<std::size_t>(f) * 2];
      const long double right = kickOut[static_cast<std::size_t>(f) * 2 + 1];
      lateEnergy += left * left + right * right;
    }
    std::printf("-- kick through the voice: on=%d endx=%d, late energy %.0Lf\n", voice.on ? 1 : 0,
                voice.loop.endx ? 1 : 0, lateEnergy);
    Check(voice.loop.endx, "the kick crossed its END block in the render");
    Check(!voice.on, "the kick's END+Mute switched the voice OFF (the one-shot case)");
    Check(lateEnergy == 0.0, "and the output is EXACTLY silent after it, so the kick cannot sustain");
  }
  Check(bank->sampleSize < 409152u,
        "the bank is smaller than the searching conversion's 409152 bytes (" +
            std::to_string(bank->sampleSize) + ")");

  // ---- [5] THE FLUTE THROUGH THE REAL VOICE ----------------------------------------------------------
  //
  // THE STEP AT THE WRAP, AGAINST THE STEP THE CARTRIDGE ITSELF MAKES THERE. The flute's stored loop is the
  // body repeated whole times at the source rate, so its wrap step must be the cartridge's own wrap step:
  // |body[0] - body[body-1]| in the decoded source. That is the phase-sensitive quantity -- a loop spliced at
  // the wrong phase reproduces a DIFFERENT step, which no threshold on its amplitude can distinguish.
  {
    const std::size_t art = 14;
    const AkaoArticulation& a = bank->articulations[art];
    const snes::Ff6LibrarySample& s = snes::kFf6LibrarySamples[art];
    const BrrStream brr =
        decodeBrr(std::span<const std::uint8_t>(rom.data() + s.romAddress, s.lengthBytes));
    const std::size_t sourceLoop = (s.loopOffset / 9u) * 16u;
    const double cartridgeJoin = std::fabs(static_cast<double>(brr.pcm[sourceLoop]) -
                                           static_cast<double>(brr.pcm[brr.pcm.size() - 1]));

    const std::vector<std::int16_t> pcm = decodeSpuAdpcm(bank->samples);
    const std::size_t startBlock = (a.spuStart - bank->spuDest) / 16u;
    // The row's own final block is the first one carrying the END flag, which `encodeSpuAdpcm` writes on the
    // last block of each row.
    std::size_t endBlock = startBlock;
    while (endBlock + 1 < bank->samples.size() / 16u &&
           (bank->samples[endBlock * 16u + 1] & 0x01u) == 0u) {
      ++endBlock;
    }
    const std::size_t startSample = startBlock * kPsxSamplesPerBlock;
    const std::size_t loopSample = (a.spuLoop - bank->spuDest) / 16u * kPsxSamplesPerBlock;
    const std::size_t endSample = (endBlock + 1) * kPsxSamplesPerBlock;
    Check(loopSample > startSample && endSample > loopSample,
          "the flute's row delimits inside the bank (start " + std::to_string(startSample) + ", loop " +
              std::to_string(loopSample) + ", end " + std::to_string(endSample) + ")");
    const double decodedWrap = std::fabs(static_cast<double>(pcm[loopSample]) -
                                         static_cast<double>(pcm[endSample - 1]));
    // THE CARTRIDGE'S OWN JOIN RATIO, ON THE SAME MATERIAL, AND IT IS NOT SMALL. The flute's own loop already
    // steps 3.27x the body's median sample step (measured: 9389 LSB against a 2874 LSB median), so any absolute
    // threshold below about 3.3x would flag the CARTRIDGE as clicking -- which is the second half of why four
    // verdicts in this thread disagreed with the ear. The comparison below is therefore against the material's
    // own join, and it is scale-free.
    std::vector<double> sourceSteps;
    for (std::size_t f = sourceLoop + 1; f < brr.pcm.size(); ++f) {
      sourceSteps.push_back(std::fabs(static_cast<double>(brr.pcm[f]) -
                                      static_cast<double>(brr.pcm[f - 1])));
    }
    std::sort(sourceSteps.begin(), sourceSteps.end());
    const double sourceTypical = sourceSteps.empty() ? 0.0 : sourceSteps[sourceSteps.size() / 2];
    const double cartridgeRatio = sourceTypical > 0.0 ? cartridgeJoin / sourceTypical : 0.0;

    std::vector<double> bodySteps;
    for (std::size_t f = loopSample + 1; f < endSample; ++f) {
      bodySteps.push_back(std::fabs(static_cast<double>(pcm[f]) - static_cast<double>(pcm[f - 1])));
    }
    std::sort(bodySteps.begin(), bodySteps.end());
    const double typical = bodySteps.empty() ? 0.0 : bodySteps[bodySteps.size() / 2];
    const double bankRatio = typical > 0.0 ? decodedWrap / typical : 0.0;
    std::printf("-- flute wrap: bank step %.0f (%.2fx its median %.0f) vs the cartridge's own join %.0f "
                "(%.2fx its median %.0f)\n",
                decodedWrap, bankRatio, typical, cartridgeJoin, cartridgeRatio, sourceTypical);
    Check(typical > 0.0 && std::fabs(bankRatio - cartridgeRatio) <= 1.0,
          "the flute's decoded wrap IS the cartridge's own join, phase included (ratio " +
              std::to_string(bankRatio) + " vs " + std::to_string(cartridgeRatio) + ")");

    // THE VOICE. Start the row, hold the envelope, and render long enough for three wraps. At unity pitch the
    // voice consumes one sample per output frame, so the wraps are at
    // (end - start) + k*(end - loop) frames.
    chip::spu::ChipState state;
    state.setMainVolume(0x3FFF, 0x3FFF);
    state.ram.writeBlock(bank->spuDest / 16u, bank->samples.data(), bank->samples.size());
    chip::spu::Voice voice;
    // ABSOLUTE, AND THIS WAS A LATENT TEST DEFECT FOUND WHILE FIXING THE KICK (2026-10-18). This used
    // `(a.spuStart - bank->spuDest) / 16`, but the upload above lands the section AT `spuDest` and
    // `Voice::startBlock` is an absolute block index -- so the voice was pointed one section (0x200
    // blocks) BEFORE the flute and rendered a different sample. The checks below still passed on a
    // wrap-step ratio that landed near the flute's by luck, which is exactly the "green light wired to
    // the wrong bytes" shape to avoid. Absolute addresses make the voice render the row the assertions
    // are about.
    voice.startBlock = static_cast<std::uint16_t>(a.spuStart / 16u);
    voice.loop.repeatAddress = static_cast<std::uint16_t>(a.spuLoop / 16u);
    voice.pitch = static_cast<std::uint16_t>(chip::spu::kPitchUnity);
    voice.configure(chip::spu::EnvelopeRegister::fromRegister(0x00000F3Fu));
    voice.setVolume(0x3FFF, 0x3FFF);
    voice.keyOn(state.ram);
    state.voices[0] = voice;

    const std::size_t period = endSample - loopSample;
    const std::uint32_t frames = static_cast<std::uint32_t>(endSample - startSample + 3 * period + 64);
    std::vector<std::int16_t> out(static_cast<std::size_t>(frames) * 2, 0);
    chip::spu::render(state, out.data(), frames);

    std::vector<double> steps(static_cast<std::size_t>(frames), 0.0);
    for (std::size_t f = 1; f < frames; ++f) {
      steps[f] = std::fabs(static_cast<double>(out[f * 2]) - static_cast<double>(out[(f - 1) * 2]));
    }
    // The wrap step is the largest near the predicted frame, because the voice's counter and the interpolator
    // can put the jump one frame either side of the arithmetic prediction.
    std::vector<double> wrapSteps;
    std::vector<double> otherSteps;
    for (std::size_t f = 1; f < frames; ++f) {
      bool nearWrap = false;
      for (int k = 0; k < 4; ++k) {
        const std::int64_t predicted = static_cast<std::int64_t>(endSample - startSample) +
                                       static_cast<std::int64_t>(k) * static_cast<std::int64_t>(period);
        if (std::llabs(static_cast<std::int64_t>(f) - predicted) <= 2) nearWrap = true;
      }
      (nearWrap ? wrapSteps : otherSteps).push_back(steps[f]);
    }
    std::sort(otherSteps.begin(), otherSteps.end());
    const double voiceTypical = otherSteps.empty() ? 0.0 : otherSteps[otherSteps.size() / 2];
    double voiceWrap = 0.0;
    for (const double step : wrapSteps) voiceWrap = std::max(voiceWrap, step);
    const double voiceRatio = voiceTypical > 0.0 ? voiceWrap / voiceTypical : 0.0;
    std::printf("-- flute through the voice: wrap step %.0f, body median %.0f, ratio %.2fx over %zu "
                "wrap(s)\n",
                voiceWrap, voiceTypical, voiceRatio, wrapSteps.size() / 5u);
    Check(voiceTypical > 0.0, "the rendered flute has a body to compare against");
    // THE ACCEPTANCE LINE, AND IT IS NOT A BARE "UNDER 4x" AND NOT A BARE "UNDER 1x": the yardstick is the step
    // the CARTRIDGE's own loop makes at this join (3.27x the body's median, above), because the material's own
    // loop is what the listener already accepts as correct. A phase-slipped loop moves this step by samples'
    // worth; an exact one reproduces it. This is the one statistic allowed to speak for the ear, and it is
    // exactly the test the searching conversion's flute would have failed had anyone compared it this way.
    Check(voiceTypical > 0.0 && voiceRatio <= cartridgeRatio + 1.0,
          "the rendered wrap is no worse than the cartridge's own join (ratio " +
              std::to_string(voiceRatio) + " vs " + std::to_string(cartridgeRatio) + ")");
  }

  std::printf("\n%d check(s), %d failure(s)\n", g_checks, g_failures);
  return g_failures == 0 ? 0 : 1;
}
