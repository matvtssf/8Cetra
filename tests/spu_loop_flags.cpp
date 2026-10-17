// Akao Sequencer — what END-without-REPEAT does to a voice, pinned on the REAL One-Winged Angel bank.
//
// THE LEAD THIS SETTLES, AND THE MEASUREMENT ERROR BEHIND IT. A scratch analysis reported that
// articulation 42 - the six-voice swell the player keys at 1:10 - "has END+START (flag 0x05) AT BLOCK 0,
// so the swell is muted at its first block", and published a census of the whole section as
// END 3351 / REPEAT 3029 / START 3020 / END-without-REPEAT 1342. Both figures come from reading the
// sample section at image +0x1010. That address is the SPU RAM DESTINATION, not the image offset:
// `psfinfo --bank` reports the section at image +0xE0010 (483,216 bytes, SPU dest 0x1010), so that
// analysis read 0xDF000 bytes early - executable/sequence bytes, not samples. The tell is in its own
// numbers: those bytes include flag values like 0x5D and 0xE1, and VGMTrans' reader rejects anything
// with bits 3-7 set (`isValidFlagByte`: `(b & 0xF8) == 0`).
//
// This test reads the section from `AkaoBank::samples` - the bytes the Player actually uploads - so it
// cannot make that mistake, and it asserts the property that makes the mistake impossible: every one of
// the 30,201 flag bytes is a valid ADPCM flag byte.
//
// WHAT THE HARDWARE DOES (nocash, PSXSPX "SPU ADPCM Samples", psxspx-spu-adpcm-samples.htm, quoted):
//   bit 0  Loop End     0=No change, 1=Set ENDX flag and Jump to [1F801C0Eh+N*10h]
//   bit 1  Loop Repeat  0=Force Release and set ADSR Level to Zero; only if Bit0=1
//   bit 2  Loop Start   0=No change, 1=Copy current address to [1F801C0Eh+N*10h]
//   "Code 1 = End+Mute (jump to Loop-address, set ENDX flag, Release, Env=0000h)"
//   "Code 3 = End+Repeat (jump to Loop-address, set ENDX flag)"
// VGMTrans' own reader (formats/common/PSXSPU.cpp, PSXSamp::decodeToNativePcm) reads the same three
// bits, and treats bit 2 as "this can be the loop point, but in wd, this info is stored in the instrset"
// - i.e. the articulation record's loop point is the authority, which is what Player.cpp does.
//
// MEASURED over the bank's own section, and asserted below:
//   30,201 blocks; flag values are ONLY 0x00 (11605), 0x01 (29), 0x02 (18503), 0x03 (64)
//   END = 93 = one per articulation, ALWAYS the record's last block
//   END-without-REPEAT = 29 = the one-shots; START (bit 2) = 0 blocks, anywhere
//   the split is 64 endless loops (0x03) against 29 one-shots (0x01)
//   the 93 articulation starts are the ONLY 16-zero-byte blocks in the section
// So in this bank the End+Mute path is reached exactly 29 times, every one of them at a record's final
// block. Articulation 42 is NOT one of them: its only END block is 0x03, so a voice keyed on it loops
// for as long as the note is held.
//
// WHAT THIS TEST CATCHES AND WHAT IT DOES NOT:
//   * It catches the frame/offset error above (the all-valid-flag-bytes check fails on the wrong bytes),
//     any change to the flag census, and any change to the End+Mute semantics - driving a REAL
//     articulation through the production voice pipeline and requiring the looped one to still be `on`
//     and still sounding after its END block has been crossed, and the one-shot to be muted by its own.
//   * It does NOT say the AUDIO is right, only that the right blocks are played and the voice's
//     on/off decision follows the flags. It also says nothing about why the mix at 1:10 is quieter than
//     at 1:08: that is dynamics and arrangement, not this decision.
//
// Fixture-dependent: exits 3 when the fixtures are absent (docs/04 4.5 - a skipped gate is never a pass).

#include "akseq/chip/spu_voice.h"
#include "akseq/play/akao_bank.h"
#include "akseq/psf/psf_file.h"

#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <string>
#include <vector>

// AUDIT 04 T-16: require the fixture definition instead of silently compiling an empty fixture path.
#ifndef AKSEQ_FIXTURE_DIR
#error "AKSEQ_FIXTURE_DIR is not defined: build this test through CMake (tests/CMakeLists.txt)"
#endif

namespace {

namespace fs = std::filesystem;
using akseq::chip::spu::ChipState;
using akseq::chip::spu::kBlockBytes;
using akseq::chip::spu::kSamplesPerBlock;
using akseq::chip::spu::Voice;

#ifdef AKSEQ_FIXTURE_DIR
const char* kFixtureDir = AKSEQ_FIXTURE_DIR;
#else
const char* kFixtureDir = "FF7PSF";
#endif

constexpr unsigned kRate = 44100;  // the SPU's own clock

int g_checks = 0;
int g_failures = 0;

void check(bool condition, const std::string& what) {
  ++g_checks;
  if (!condition) {
    ++g_failures;
    std::printf("  FAIL: %s\n", what.c_str());
  }
}

void say(const std::string& what) { std::printf("  %s\n", what.c_str()); }

// One articulation played at its natural rate through the production voice pipeline (Voice::keyOn,
// Voice::advanceTick and the ADSR clock, via render()), with no transposition and no other voice.
struct Pass {
  long double early = 0;  // energy in the first quarter of the render
  long double middle = 0;
  long double late = 0;  // energy in the last quarter
  bool on = false;       // the voice's own `on` at the end
  bool endx = false;     // it crossed an END block (so the decision under test was reached)
  std::size_t blocks = 0;
};

Pass runArticulation(const akseq::play::AkaoBank& bank, std::size_t index, double seconds) {
  ChipState state;
  state.outputRate = kRate;
  state.oversample = 1;
  state.setMainVolume(0x3FFF, 0x3FFF);
  bank.upload(state.ram);

  const akseq::play::AkaoArticulation& art = bank.articulations[index];
  Voice& voice = state.voices[0];
  voice.startBlock = static_cast<std::uint16_t>(art.spuStart / kBlockBytes);
  voice.loop.repeatAddress = art.spuLoop / kBlockBytes;  // exactly Player.cpp's seeding
  voice.configure(art.adsr);
  voice.pitch = 0x1000;  // natural rate: 1 source sample per output sample
  voice.setVolume(0x3FFF, 0x3FFF);
  voice.keyOn(state.ram);

  const std::size_t frames = static_cast<std::size_t>(seconds * kRate);
  std::vector<std::int16_t> out(frames * 2, 0);
  akseq::chip::spu::render(state, out.data(), frames);

  Pass pass;
  const std::size_t quarter = frames / 4;
  for (std::size_t f = 0; f < frames; ++f) {
    const long double left = out[f * 2];
    const long double right = out[f * 2 + 1];
    const long double energy = left * left + right * right;
    if (f < quarter) pass.early += energy;
    else if (f >= frames - quarter) pass.late += energy;
    else if (f >= quarter && f < quarter * 2) pass.middle += energy;
  }
  pass.early /= static_cast<long double>(quarter);
  pass.middle /= static_cast<long double>(quarter);
  pass.late /= static_cast<long double>(quarter);
  pass.on = voice.on;
  pass.endx = voice.loop.endx;
  pass.blocks = static_cast<std::size_t>(art.spuStart / kBlockBytes);
  return pass;
}

// The flag map over THE RAM THE VOICES ACTUALLY READ, FOLLOWING THE CHAIN.
//
// IT USED TO READ `bank.samples` AND BOUND EACH RECORD BY "THE NEXT DISTINCT ARTICULATION START", and
// both halves of that stopped being true when the second sample collection arrived:
//
//   * `bank.samples` is collection 1 only, and the two collections OVERLAP in RAM, so after `upload`
//     the bytes at an articulation's address are the LATER collection's. A map built from the image
//     describes bytes no voice plays - it reported collection 1's stub at 0x38560 while the voice
//     reads collection 2's 99,428-sample choir there.
//   * THE SPU DOES NOT KNOW ABOUT ARTICULATIONS. A voice starts at a block and follows the chain until
//     a block sets the END bit; where the next articulation begins is not part of the walk. That bound
//     was harmless while every record was self-contained, and became wrong the moment collection 2's
//     choir was longer than the distance to the next start inside its span.
//
// So this walks exactly what the hardware walks: from the start block, one block at a time, until a
// flag byte with bit 0 set. `endWithoutRepeat` is the END+Mute that stops a voice for good; the
// `kChainCap` is a guard against a chain that never ends, not an expected size.
struct RecordSpan {
  std::size_t blocks = 0;
  std::size_t endBlocks = 0;
  std::size_t endWithoutRepeat = 0;
  std::size_t lastBlock = 0;
  std::uint8_t lastFlag = 0;
};

constexpr std::size_t kChainCap = 200000;

RecordSpan spanOf(const akseq::chip::spu::Ram& ram, const akseq::play::AkaoBank& bank,
                  std::size_t index) {
  const std::uint32_t start = bank.articulations[index].spuStart;
  const std::size_t firstBlock = start / kBlockBytes;
  const std::size_t ramBlocks = ram.size() / kBlockBytes;

  RecordSpan span;
  for (std::size_t b = firstBlock; b < ramBlocks && span.blocks < kChainCap; ++b) {
    const std::uint8_t flag = ram.read(static_cast<std::uint32_t>(b * kBlockBytes) + 1);
    ++span.blocks;
    span.lastBlock = span.blocks - 1;
    span.lastFlag = flag;
    if ((flag & 1u) != 0) {
      ++span.endBlocks;
      if ((flag & 2u) == 0) ++span.endWithoutRepeat;
      break;
    }
  }
  return span;
}

}  // namespace

int main() {
  const fs::path file = fs::path(kFixtureDir) / "416 One-Winged Angel.minipsf";
  if (!fs::exists(file)) {
    std::printf("SKIP: %s is absent; point the build at the fixtures with -DAKSEQ_FIXTURE_DIR=<dir>\n",
                file.string().c_str());
    return 3;
  }

  auto chain = akseq::psf::loadChain(file);
  if (!chain.ok()) {
    std::printf("FAIL: loadChain(%s)\n", file.string().c_str());
    return 1;
  }
  auto program = akseq::psf::flatten(chain.value);
  if (!program.ok()) {
    std::printf("FAIL: flatten\n");
    return 1;
  }
  const auto found = akseq::play::AkaoBank::find(program.value.image);
  if (!found.has_value()) {
    std::printf("FAIL: no AKAO sample bank in %s\n", file.string().c_str());
    return 1;
  }
  const akseq::play::AkaoBank& bank = *found;

  // THE RAM THE VOICES READ. `upload` writes every collection in order, so the later one owns the
  // addresses the two share - and every flag-map claim below is made against this rather than against
  // an image section, because this is what a voice is actually pointed at.
  akseq::chip::spu::Ram ram;
  bank.upload(ram);

  std::printf("spu-loop-flags: %s\n", file.filename().string().c_str());
  std::printf("  bank: %zu articulation(s), section %u bytes at SPU 0x%05X (image +0x%X)\n",
              bank.articulationCount(), bank.sampleSize, bank.spuDest, bank.sampleOffsetInImage);

  // --- 1. The flag census over the bytes the Player uploads ------------------------------------
  const std::size_t blocks = bank.samples.size() / kBlockBytes;
  std::size_t counts[8] = {};
  bool everyFlagByteValid = true;
  std::size_t zeroBlocks = 0;
  for (std::size_t b = 0; b < blocks; ++b) {
    const std::uint8_t flag = bank.samples[b * kBlockBytes + 1];
    // VGMTrans' isValidFlagByte: 0x00-0x07 are the only values an ADPCM flag byte may take. Reading
    // the section from the wrong image offset puts 0x5D/0xE1-class bytes here and fails this check.
    if ((flag & 0xF8u) != 0) everyFlagByteValid = false;
    ++counts[flag & 7u];

    bool allZero = true;
    for (std::size_t k = 0; k < kBlockBytes; ++k) {
      if (bank.samples[b * kBlockBytes + k] != 0) {
        allZero = false;
        break;
      }
    }
    if (allZero) ++zeroBlocks;
  }

  std::printf("  census over %zu blocks: 0x00 %zu, 0x01 %zu, 0x02 %zu, 0x03 %zu, 0x04..0x07 %zu\n",
              blocks, counts[0], counts[1], counts[2], counts[3],
              counts[4] + counts[5] + counts[6] + counts[7]);
  say("END " + std::to_string(counts[1] + counts[3]) + ", END-without-REPEAT " + std::to_string(counts[1]) +
      ", START " + std::to_string(counts[4] + counts[5] + counts[6] + counts[7]));

  check(blocks == 30201, "the section is 30,201 blocks (revert the offset and this changes)");
  check(everyFlagByteValid, "every flag byte is 0x00-0x07, as VGMTrans' reader requires");
  check(counts[0] == 11605, "0x00 (normal) blocks: 11605");
  check(counts[1] == 29, "0x01 (End+Mute) blocks: 29, one per one-shot articulation");
  check(counts[2] == 18503, "0x02 (repeat only, ignored by the hardware) blocks: 18503");
  check(counts[3] == 64, "0x03 (End+Repeat) blocks: 64, one per endless-loop articulation");
  const std::size_t primaryArtCount = bank.collections.empty() ? bank.articulationCount()
                                                              : bank.collections[0].articulationCount();
  check(counts[1] + counts[3] == primaryArtCount,
        "END blocks = one per articulation (93)");
  check(counts[4] + counts[5] + counts[6] + counts[7] == 0,
        "the loop-start bit (bit 2) is set in ZERO blocks, so the record's spuLoop is the only "
        "repeat address this bank ever uses");
  check(zeroBlocks == primaryArtCount,
        "the 93 articulation starts are the only 16-zero-byte blocks in the section");

  // --- 1b. The same census over the RAM the voices read, which is not collection 1's bytes ---------
  // The overlap is the reason: collection 2 lands on top of collection 1 between 0x38560 and 0x75A40,
  // so an articulation whose sample lives there reads collection 2's data. This counts what a voice
  // would meet if it were pointed at every start in the merged bank - and unlike the image census,
  // EVERY one of the 93 reaches an END, because a chain walk does not stop at the next articulation.
  {
    std::size_t cleanEnd = 0;
    std::size_t noEnd = 0;
    std::size_t muted = 0;
    std::size_t looping = 0;
    for (std::size_t i = 0; i < bank.articulationCount(); ++i) {
      const RecordSpan s = spanOf(ram, bank, i);
      if (s.endBlocks == 1 && s.lastBlock == s.blocks - 1) ++cleanEnd;
      if (s.endBlocks == 0) ++noEnd;
      if (s.endWithoutRepeat != 0) ++muted;
      if (s.endBlocks == 1 && s.endWithoutRepeat == 0) ++looping;
    }
    std::printf("  RAM chain map: %zu clean END, %zu no END, %zu END+Mute (one-shot), %zu END+REPEAT (loop)\n",
                cleanEnd, noEnd, muted, looping);
    check(cleanEnd == bank.articulationCount(),
          "every articulation's chain in RAM reaches its END on its own last block");
    check(noEnd == 0, "no articulation's chain runs off the end of RAM");
    // THE CHOIRS ARE ONE-SHOTS, and their length is the measured one: 3551 blocks x 28 samples is
    // 99,428 samples = 2.255 s at 44.1 kHz, which is the figure the captured real SPU RAM gives for
    // collection 2's first sample. Two independent routes to the same number.
    // Now assigned their own sample numbers 93..98 so they never overwrite legitimate samples (53..58).
    const RecordSpan choirOne = spanOf(ram, bank, 93);
    std::printf("  art 93 (the first choir): %zu blocks = %zu samples, flag 0x%02X\n", choirOne.blocks,
                choirOne.blocks * 28, choirOne.lastFlag);
    check(choirOne.blocks == 3551, "art 93's chain is 3551 blocks");
    check(choirOne.lastFlag == 0x01, "art 93's END is END+Mute (0x01), so the voice stops for good");
    bool allChoirsMute = true;
    for (std::size_t i = 93; i <= 98; ++i) {
      if (spanOf(ram, bank, i).endWithoutRepeat == 0) allChoirsMute = false;
    }
    check(allChoirsMute, "all six choir articulations (93..98) end with END+Mute");
  }

  // --- 2. Every record's END flag is its LAST block, and nothing in a record mutes early --------
  std::size_t endsAtLastBlock = 0;
  std::size_t recordsWithEarlyMute = 0;
  for (std::size_t i = 0; i < bank.articulationCount(); ++i) {
    const RecordSpan span = spanOf(ram, bank, i);
    if (span.endBlocks == 1 && span.lastBlock == span.blocks - 1) ++endsAtLastBlock;
    if (span.blocks > 0 && span.endWithoutRepeat != 0 && span.lastBlock != span.blocks - 1) {
      ++recordsWithEarlyMute;
    }
  }
  check(endsAtLastBlock == bank.articulationCount(),
        "every articulation's END flag is on its record's LAST block");
  check(recordsWithEarlyMute == 0,
        "no articulation is muted anywhere but its final block (the 'muted at block 0' claim)");

  // --- 3. Articulation 42, the six-voice swell at 1:10, is an ENDLESS LOOP -----------------------
  const RecordSpan choir = spanOf(ram, bank, 42);
  std::printf("  art 42: %zu blocks, END at block %zu with flag 0x%02X, END-without-REPEAT %zu\n",
              choir.blocks, choir.lastBlock, choir.lastFlag, choir.endWithoutRepeat);
  check(choir.blocks == 717, "articulation 42 spans 717 blocks");
  check(choir.endBlocks == 1 && choir.lastBlock == 716, "its END flag is block 716, the last");
  check(choir.lastFlag == 0x03, "its END flag is 0x03 (End+Repeat), NOT 0x01");
  check(choir.endWithoutRepeat == 0,
        "art 42 contains no End+Mute block at all, so the mute path cannot touch it");

  // --- 4. The same thing through the production voice pipeline ----------------------------------
  // 1.5 s at the natural rate covers art 42's 0.455 s of source three times over, so its loop has
  // wrapped.
  //
  // ART 93 IS RENDERED FOR LONG ENOUGH TO REACH ITS END *AND* TO GET PAST IT WHOLLY.
  // Art 93 is the 3551-block choir (99,428 samples = 2.255 s), so 1.2 s stops halfway and the voice
  // never meets its END+Mute at all - `endx` false, `on` true. And 3.0 s is still too short to check
  // that the silence is EXACT: `late` is the last quarter, which would begin at 2.25 s, five ms
  // BEFORE the mute, so the strict check below needs a window whose last quarter starts after it.
  const Pass swell = runArticulation(bank, 42, 1.5);
  const Pass oneShot = runArticulation(bank, 93, 4.0);
  std::printf("  art 42 render: energy early/middle/late %.0Lf / %.0Lf / %.0Lf, on=%d endx=%d\n",
              swell.early, swell.middle, swell.late, swell.on ? 1 : 0, swell.endx ? 1 : 0);
  std::printf("  art 93 render: energy early/middle/late %.0Lf / %.0Lf / %.0Lf, on=%d endx=%d\n",
              oneShot.early, oneShot.middle, oneShot.late, oneShot.on ? 1 : 0, oneShot.endx ? 1 : 0);

  check(swell.endx, "art 42 really crossed an END block in the render");
  check(swell.on, "art 42 is STILL ON after its END+REPEAT loop (it does not die)");
  check(swell.late > 0, "art 42 is still producing output in the last quarter of a 1.5 s render");
  check(swell.late * 4 > swell.middle,
        "art 42's late output is within 6 dB of its middle output (a sustained pad, not a one-shot)");

  check(oneShot.endx, "art 93 crossed its END block (needs a render longer than its 2.255 s)");
  check(!oneShot.on, "art 93's END-without-REPEAT muted the voice");
  check(oneShot.late == 0, "art 93 is EXACTLY silent after the mute");
  check(oneShot.early > 0, "art 93 produced sound before the mute, so the silence above is the mute");

  std::printf("  %d check(s), %d failure(s)\n", g_checks, g_failures);
  if (g_failures != 0) return 1;
  std::printf("PASS: spu-loop-flags\n");
  return 0;
}
