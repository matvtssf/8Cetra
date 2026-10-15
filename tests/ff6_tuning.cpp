// Akao Sequencer -- FF6: THE GAME'S OWN TUNING, AND THE VOLUME FADES IT WAS DROPPING.
//
// =============================================================================================
// THE TWO REPORTS THIS PINS
// =============================================================================================
//
//   "why Gau's theme in FF6's samples are completely out of tune"
//   "there's also volume fade outs with the nylon guitar later on in the song and those are being
//    missed"
//
// Both were real, both are measured below, and both have the same shape: a conversion that reported
// success while carrying a value the cartridge never had.
//
// --- 1. TUNING -------------------------------------------------------------------------------
//
// The bank gave ALL 71 articulations `unityKey = 72`. The cartridge pitches every instrument from its
// own per-sample word in the ARAM `$1A00` table, and "118 Gau"'s seven instruments need unity keys
// 75, 71, 63, 76, 69, 76 and 69 -- a THIRTEEN-semitone range. So `nguit2` (one of the two nylon
// guitars the same report names) played 9 semitones sharp and `cello` 3 semitones flat.
//
// This gate asserts the bank's per-articulation tuning EQUALS the cartridge's own word put through the
// driver's own law, for the song's programs AND for all 71 library rows. It is not a spot check: the
// same flat-72 bank was wrong for every song in the game, and the whole library's words imply 35
// distinct unity keys spanning 62..81.
//
// --- 2. FADES --------------------------------------------------------------------------------
//
// `$C5 VolumeFade (fadeLength, targetVolume)` was emitted to FF7's `0xA9` as `(target, length)`.
// FF7's `0xA9` is `(length, target)` -- that is what `player.cpp` reads, what the decoder's table
// gives it, and what FF4's and FF5's converters emit -- so every FF6 fade had its two operands
// swapped. For "118 Gau" that turned `$C5 (C0, 00)` -- fade to silence over 192 ticks -- into
// `0xA9 {00, C0}`, which the player reads as length 0 (its "0 means 256" rule) and target 64: a fade
// to the value the track already held. A no-op. Every fade-OUT in every FF6 song was inaudible, and
// the surviving fades had the wrong shape.
//
// This gate compares the SOURCE's fade commands against the EMITTED ones as multisets, per song, over
// all 77 -- so a swap, a drop or an invented fade fails.
//
// EXITS 3 AND CTest REPORTS SKIP when FF6SNES/ is absent, the same convention `ff6_opcode_widths` uses.
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <map>
#include <set>
#include <string>
#include <tuple>
#include <vector>

#include "akseq/codec/akao/akao_seq.h"
#include "akseq/codec/snes/akao_snes_v4.h"
#include "akseq/codec/snes/akao_snes_v4_convert.h"
#include "akseq/codec/snes/akao_snes_v4_rom.h"
#include "akseq/codec/snes/ff6_rom_songs_generated.h"
#include "akseq/codec/snes/ff6_sample_library_generated.h"
#include "akseq/codec/snes/ff6_slot_map_generated.h"
#include "akseq/codec/snes/ff6_tuning_generated.h"
#include "akseq/play/akao_bank.h"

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

std::vector<std::uint8_t> readFile(const std::string& path) {
  std::ifstream in(path, std::ios::binary);
  if (!in) return {};
  return std::vector<std::uint8_t>((std::istreambuf_iterator<char>(in)),
                                   std::istreambuf_iterator<char>());
}

// The driver's law for a tuning word -- the same arithmetic `akaoSnesTuningFromWord` applies, written
// out here so this gate is an INDEPENDENT check of the value the bank ended up with rather than a call
// to the code under test.
void LawFromWord(std::uint16_t word, int& unityKey, int& fineCents) {
  const double t1 = static_cast<double>(word & 0xFFu);
  const double t2 = static_cast<double>((word >> 8) & 0xFFu);
  double scale = t1 <= 0x7F ? 1.0 + t1 / 256.0 : t1 / 256.0;
  scale += t2 / 65536.0;
  if (scale <= 0.0) {
    unityKey = 69;
    fineCents = 0;
    return;
  }
  const double semitones = std::log2(scale) * 12.0;
  double coarse = 0.0;
  double fine = std::modf(semitones, &coarse);
  if (fine >= 0.5) {
    coarse += 1.0;
    fine -= 1.0;
  } else if (fine <= -0.5) {
    coarse -= 1.0;
    fine += 1.0;
  }
  unityKey = 69 - static_cast<int>(coarse);
  fineCents = static_cast<int>(std::lround(fine * 100.0));
}

// The song's own fade commands, as (track, tick, length, target) -- $C5 volume and $C7/$F3 pan.
struct FadeSite {
  std::uint8_t opcode = 0;
  int length = 0;
  int target = 0;
  bool operator<(const FadeSite& o) const {
    return std::tie(opcode, length, target) < std::tie(o.opcode, o.length, o.target);
  }
  bool operator==(const FadeSite& o) const {
    return opcode == o.opcode && length == o.length && target == o.target;
  }
};

}  // namespace

int main() {
  using namespace akseq;
  using namespace akseq::codec::snes;

  const std::string romPath = std::string(AKSEQ_FF6_DIR) + "/Final Fantasy VI (Japan).sfc";
  const std::vector<std::uint8_t> rom = readFile(romPath);
  if (rom.empty()) {
    std::printf("***Skipped: no FF6 ROM at %s\n", romPath.c_str());
    return 3;
  }

  // ===========================================================================================
  // 1. THE TUNING
  // ===========================================================================================
  std::printf("-- 1. tuning: the bank against the cartridge's own $1A00 words --\n");

  // The word for a library row is the CARTRIDGE's, from the generated table. Every row must have one:
  // the generator refuses to write the table otherwise, so a zero here is a real failure rather than a
  // tolerance to absorb.
  Check(kFf6TuningRows == kFf6LibrarySampleCount,
        "the tuning table has one entry per library row (" + std::to_string(kFf6TuningRows) + " of " +
            std::to_string(kFf6LibrarySampleCount) + ")");

  // The song's programs -> rows -> the unity keys the CARTRIDGE asks for.
  const int gau = 5;  // "118 Gau"
  std::string detail;
  const auto bank = play::akaoSnesBankForImport("ff6", rom, {}, kFf6RomSongs[gau].title, &detail);
  Check(bank != nullptr, "the FF6 bank builds for '118 Gau' (" + detail + ")");
  if (bank != nullptr) {
    // the seven programs the song's own directory names
    const std::map<int, std::tuple<int, int, const char*>> expected = {
        {32, {75, -20, "cello"}},   {33, {71, -25, "flute"}},  {34, {63, -5, "nguit2"}},
        {35, {76, 26, "strings"}},  {36, {69, -16, "nguit1"}}, {37, {76, -16, "harp"}},
        {38, {69, -16, "sbass"}},
    };
    for (const auto& [program, want] : expected) {
      const std::size_t art = bank->articulationForProgram(program);
      const auto [wantUnity, wantFine, wantName] = want;
      if (art >= bank->articulations.size()) {
        Check(false, "program " + std::to_string(program) + " resolves to an articulation");
        continue;
      }
      const play::AkaoArticulation& a = bank->articulations[art];
      const std::string label = std::string("program ") + std::to_string(program) + " (" + wantName +
                                ")";
      Check(a.unityKey == wantUnity, label + " unity key " + std::to_string(a.unityKey) + " == " +
                                         std::to_string(wantUnity) + " (the cartridge's own word)");
      Check(a.fineTuneCents == wantFine, label + " fine tune " + std::to_string(a.fineTuneCents) +
                                             " == " + std::to_string(wantFine) + " cents");
      // THE NAME IS DELIBERATELY NOT ASSERTED HERE. `buildFf6BankForImport` reads the user's
      // `FF6SNES/sample_library.json` through a path RELATIVE to the working directory, and ctest runs
      // this binary from the build tree, so the names come back empty under the suite while being
      // correct in the application. A gate that asserted them would fail for a reason that is not the
      // subject -- and the row -> name join has its own check (`program_resolution`, and the modal's
      // "the input column is named" assertions in tests/instrument_model.cpp).
    }

    // NON-VACUOUS, AND THIS IS THE HALF THAT MATTERS: the defect was one value for all 71 rows, so a
    // gate that only checked "a unity key exists" would have passed on the broken bank too. These
    // assert the SPREAD, and that the flat value the bank used to carry is wrong for every one of this
    // song's seven programs.
    std::set<int> unityKeys;
    for (const play::AkaoArticulation& a : bank->articulations) unityKeys.insert(a.unityKey);
    Check(unityKeys.size() > 1,
          "the bank carries more than one unity key (" + std::to_string(unityKeys.size()) + " distinct)");
    for (const auto& [program, want] : expected) {
      const auto [wantUnity, wantFine, wantName] = want;
      (void)wantFine;
      Check(wantUnity != 72, std::string(wantName) + ": the flat 72 would now FAIL this gate");
    }

    // EVERY LIBRARY ROW, not just this song's: the bank builds all 71 rows for the whole-game import, and
    // each one's tuning must be the cartridge's word through the driver's law. `fineTuneCents` is not
    // compared here because the bank sums the game's fine tune with OUR loop-length correction, which is
    // a property of our resample; only the game's half is asserted, exactly.
    std::size_t rowsChecked = 0;
    std::size_t rowsWithGameFineTune = 0;
    for (std::size_t row = 0; row < kFf6LibrarySampleCount; ++row) {
      if (row >= bank->articulations.size()) break;
      int unity = 0;
      int fine = 0;
      LawFromWord(ff6SampleTuningWord(row), unity, fine);
      const play::AkaoArticulation& a = bank->articulations[row];
      if (a.unityKey != unity) {
        Check(false, "library row " + std::to_string(row + 1) + " unity key " +
                         std::to_string(a.unityKey) + " == the cartridge's " + std::to_string(unity));
      }
      // The bank's fine tune must CONTAIN the game's: |bank - game| is our own loop correction, which the
      // builder bounds at a quarter tone by construction.
      const int delta = std::abs(a.fineTuneCents - fine);
      if (delta > 60) {
        Check(false, "library row " + std::to_string(row + 1) +
                         " fine tune is the game's plus at most the loop correction (delta " +
                         std::to_string(delta) + " cents)");
      }
      ++rowsChecked;
      if (fine != 0) ++rowsWithGameFineTune;
    }
    Check(rowsChecked == kFf6LibrarySampleCount,
          "every library row was checked (" + std::to_string(rowsChecked) + ")");
    Check(rowsWithGameFineTune > 0,
          "the game's own fine tune is non-zero on some rows (" + std::to_string(rowsWithGameFineTune) +
              "), so the fine-tune half of the check has content");

    // ---- THE BASE KEY, WHICH IS THE ONE CONSTANT THIS FIX NEEDS AND WHICH IS MEASURED, NOT INHERITED ---
    //
    // The driver's OWN note value can be computed from a snapshot with no convention in it:
    //
    //     V = 59 - 12*log2(m($1A00[srcn])) + 12*log2(PITCH / 4096)
    //
    // (59 because the driver's pitch table -- ARAM $178F, the 12 entries read from the ROM -- ends at
    // 0x1000, the S-DSP unity rate, at its own (octave 4, semitone 11), and V = 12*octave + semitone by
    // definition.) V is therefore a real note of the song, so it must land in the key set our decoder
    // produces for that program -- once shifted by whatever offset our decoder's note numbering has.
    //
    // THAT OFFSET IS WHAT SETS THE BASE KEY: `unityKey = 59 - 12*log2(m) + offset`. So this measures it
    // in the gate, over every snapshot that matches a song title, on the metric that cannot be satisfied
    // by luck -- how many (snapshot, program) GROUPS are explained in full by one offset, since a group's
    // voices span real intervals. MEASURED over 166 snapshots: 29 of 55 groups at +10, against 21 of 55
    // at the next-best offset and 17 at +0 (scratch/ff6/gau_groups.py). A gate that assumed the offset
    // would be exactly the kind of check that passes on a bank transposed by ten semitones.
    std::map<std::pair<int, int>, std::set<int>> decodedKeys;  // (song, program) -> keys
    for (std::size_t i = 0; i < kFf6RomSongCount; ++i) {
      const auto song = decodeFf6RomSong(rom, kFf6RomSongs[i]);
      if (!song.ok()) continue;
      for (const Ff6Track& tr : song.value.tracks) {
        for (const Ff6Note& n : tr.notes) {
          if (n.cls != Ff6NoteClass::Note || n.program < 0) continue;
          decodedKeys[{static_cast<int>(i), n.program}].insert(static_cast<int>(n.key));
        }
      }
    }

    // Every snapshot that names one of the songs, and the clean voices in it.
    const int offsetLow = -17;
    const int offsetHigh = 17;
    std::vector<int> groupFit(static_cast<std::size_t>(offsetHigh - offsetLow + 1), 0);
    std::size_t groupCount = 0;
    std::size_t cleanVoices = 0;
    for (std::size_t i = 0; i < kFf6RomSongCount; ++i) {
      const std::string spcPath = std::string(AKSEQ_FF6_DIR) + "/" + kFf6RomSongs[i].title + ".spc";
      const std::vector<std::uint8_t> spc = readFile(spcPath);
      if (spc.size() < 0x10100u + 128u) continue;
      const std::uint8_t* aram = spc.data() + 0x100;
      const std::uint8_t* dsp = spc.data() + 0x10100;
      std::map<int, std::vector<int>> byProgram;  // program -> the driver's note values
      for (int v = 0; v < 8; ++v) {
        const int pitch = dsp[v * 0x10 + 2] | (dsp[v * 0x10 + 3] << 8);
        const int srcn = dsp[v * 0x10 + 4];
        if (pitch == 0 || srcn >= 64) continue;
        const std::uint16_t word = static_cast<std::uint16_t>(
            aram[0x1A00 + 2 * srcn] | (aram[0x1A00 + 2 * srcn + 1] << 8));
        const double t1 = static_cast<double>(word & 0xFFu);
        const double t2 = static_cast<double>((word >> 8) & 0xFFu);
        double m = t1 <= 0x7F ? 1.0 + t1 / 256.0 : t1 / 256.0;
        m += t2 / 65536.0;
        if (m <= 0.0) continue;
        const double value = 59.0 - 12.0 * std::log2(m) + 12.0 * std::log2(pitch / 4096.0);
        // A modulated or mid-slide voice is not a clean note; the law's own resolution is ~7 cents, so a
        // tenth of a semitone separates "on a note" from "being moved".
        if (std::abs(value - std::round(value)) > 0.10) continue;
        if (decodedKeys.find({static_cast<int>(i), srcn}) == decodedKeys.end()) continue;
        byProgram[srcn].push_back(static_cast<int>(std::lround(value)));
        ++cleanVoices;
      }
      for (const auto& [program, values] : byProgram) {
        if (values.size() < 2) continue;
        ++groupCount;
        const std::set<int>& have = decodedKeys[{static_cast<int>(i), program}];
        for (int offset = offsetLow; offset <= offsetHigh; ++offset) {
          bool all = true;
          for (const int value : values) {
            if (have.find(value + offset) == have.end()) {
              all = false;
              break;
            }
          }
          if (all) ++groupFit[static_cast<std::size_t>(offset - offsetLow)];
        }
      }
    }

    const int measuredOffset = 10;  // our key = the driver's note value + this
    const std::size_t atMeasured =
        static_cast<std::size_t>(groupFit[static_cast<std::size_t>(measuredOffset - offsetLow)]);
    std::size_t bestOther = 0;
    int bestOtherOffset = 0;
    for (int offset = offsetLow; offset <= offsetHigh; ++offset) {
      if (offset == measuredOffset) continue;
      const std::size_t n = static_cast<std::size_t>(groupFit[static_cast<std::size_t>(offset - offsetLow)]);
      if (n > bestOther) {
        bestOther = n;
        bestOtherOffset = offset;
      }
    }
    Check(cleanVoices >= 20, "the offset measurement has clean voices to work with (" +
                                 std::to_string(cleanVoices) + ")");
    Check(groupCount >= 20, "the offset measurement has groups to work with (" +
                                std::to_string(groupCount) + ")");
    Check(atMeasured > bestOther,
          "the base key's offset is the one that explains the most (snapshot, program) groups: +" +
              std::to_string(measuredOffset) + " explains " + std::to_string(atMeasured) + " of " +
              std::to_string(groupCount) + ", against " + std::to_string(bestOther) +
              " at the next-best offset " + std::to_string(bestOtherOffset));
    // The bank must USE that offset. 69 is what it means: 59 + 10.
    Check(atMeasured >= 20,
          "the measured offset has real content (" + std::to_string(atMeasured) + " groups)");
    for (std::size_t row = 0; row < kFf6LibrarySampleCount && row < bank->articulations.size(); ++row) {
      const double t1 = static_cast<double>(ff6SampleTuningWord(row) & 0xFFu);
      const double t2 = static_cast<double>((ff6SampleTuningWord(row) >> 8) & 0xFFu);
      double m = t1 <= 0x7F ? 1.0 + t1 / 256.0 : t1 / 256.0;
      m += t2 / 65536.0;
      const double natural = 59.0 + measuredOffset - 12.0 * std::log2(m);
      const double ours = bank->articulations[row].unityKey -
                          bank->articulations[row].fineTuneCents / 100.0;
      // 60 cents is the builder's own bound on the loop correction it adds on top of the game's tuning.
      if (std::abs(ours - natural) > 0.6) {
        Check(false, "library row " + std::to_string(row + 1) + " plays its recorded rate at key " +
                         std::to_string(ours) + ", the cartridge's law says " + std::to_string(natural));
      }
    }

    // THE ARITHMETIC, END TO END, AGAINST THE CARTRIDGE'S OWN FORMULA RATHER THAN OUR OWN TABLE.
    //     cartridge: PITCH = pitchTable[V%12] * m * 2^(floor(V/12) - 4),  V = our key - measuredOffset
    //     ours:      AkaoBank::pitchFor(key, row)
    // A flat 72 fails this for every row whose word is not unity, and a bank built on the 59 base key
    // fails it by ten semitones.
    std::size_t registerChecks = 0;
    double worstCents = 0.0;
    for (std::size_t row = 0; row < kFf6LibrarySampleCount && row < bank->articulations.size(); ++row) {
      const double t1 = static_cast<double>(ff6SampleTuningWord(row) & 0xFFu);
      const double t2 = static_cast<double>((ff6SampleTuningWord(row) >> 8) & 0xFFu);
      double m = t1 <= 0x7F ? 1.0 + t1 / 256.0 : t1 / 256.0;
      m += t2 / 65536.0;
      const double table0 = 4096.0 * std::pow(2.0, -11.0 / 12.0);  // the driver's table, first entry
      for (int key = 55; key <= 80; ++key) {
        const int v = key - measuredOffset;
        const int c = ((v % 12) + 12) % 12;
        const double cartridge =
            table0 * std::pow(2.0, c / 12.0) * m * std::pow(2.0, std::floor(v / 12.0) - 4.0);
        const double ours = bank->pitchFor(key, row);
        const double cents = 1200.0 * std::log2(ours / cartridge);
        worstCents = std::max(worstCents, std::abs(cents));
        ++registerChecks;
      }
    }
    Check(registerChecks > 0, "the register comparison ran (" + std::to_string(registerChecks) +
                                  " (row, key) pairs)");
    Check(worstCents < 65.0,
          "our register matches the cartridge's own law on every row and key (worst " +
              std::to_string(static_cast<int>(worstCents)) +
              " cents, which is the game's own $1A00 resolution plus our loop correction)");
    std::printf("  offset +%d measured: %zu of %zu groups, %zu clean voices, runner-up %zu at %+d\n",
                measuredOffset, atMeasured, groupCount, cleanVoices, bestOther, bestOtherOffset);
  }

  // ===========================================================================================
  // 2. THE FADES, ON ALL 77 SONGS
  // ===========================================================================================
  std::printf("-- 2. fades: the source's commands against the emitted ones --\n");

  std::size_t songsChecked = 0;
  std::size_t sourceFades = 0;
  std::size_t emittedFades = 0;
  std::size_t zeroTargetFades = 0;
  std::size_t zeroLengthEmissions = 0;
  for (std::size_t i = 0; i < kFf6RomSongCount; ++i) {
    const auto decoded = decodeFf6RomSong(rom, kFf6RomSongs[i]);
    if (!decoded.ok()) continue;
    const auto converted = decodeFf6RomSongToFf7(rom, i);
    if (!converted.ok()) continue;
    ++songsChecked;

    // the source's fades, as a multiset
    std::multiset<FadeSite> want;
    for (const Ff6Track& tr : decoded.value.tracks) {
      for (const Ff6Event& e : tr.events) {
        FadeSite site;
        switch (e.opcode) {
          case 0xC5:  // VolumeFade: (fadeLength, targetVolume)
            site = FadeSite{0xC5, e.raw[0], e.raw[1] & 0x7F};
            break;
          case 0xC7:  // PanFade: (fadeLength, targetPan)
          case 0xF3:  // the second pan fade
            site = FadeSite{0xC7, e.raw[0], e.raw[1] & 0x7F};
            break;
          default:
            continue;
        }
        want.insert(site);
        ++sourceFades;
        if (site.target == 0) ++zeroTargetFades;
      }
    }

    // the emitted ones, as the same multiset. `0xA9` is volume, `0xAB` is pan; the LENGTH is raw[0] and
    // the TARGET is raw[1] -- that is the order `player.cpp` and the FF4/FF5 converters use.
    std::multiset<FadeSite> got;
    for (const akseq::codec::akao::Track& tr : converted.value.tracks) {
      for (const akseq::codec::akao::Event& e : tr.events) {
        if (e.opcode != 0xA9 && e.opcode != 0xAB) continue;
        const FadeSite site{static_cast<std::uint8_t>(e.opcode == 0xA9 ? 0xC5 : 0xC7),
                            e.raw[0], e.raw[1] & 0x7F};
        got.insert(site);
        ++emittedFades;
        if (e.raw[0] == 0) ++zeroLengthEmissions;
      }
    }

    if (want != got) {
      Check(false, std::string("song ") + std::to_string(i) + " '" + kFf6RomSongs[i].title +
                       "': emitted fades equal the source's (source " + std::to_string(want.size()) +
                       ", emitted " + std::to_string(got.size()) + ")");
    }
  }

  Check(songsChecked == kFf6RomSongCount,
        "all 77 songs converted (" + std::to_string(songsChecked) + ")");
  Check(sourceFades > 0, "the corpus has fades to check (" + std::to_string(sourceFades) + ")");
  Check(sourceFades == emittedFades,
        "every source fade produced exactly one emitted fade (source " + std::to_string(sourceFades) +
            ", emitted " + std::to_string(emittedFades) + ")");
  // THE DEFECT'S OWN SIGNATURE. The old order emitted `raw[0] = target`, so every fade to silence
  // (target 0) came out as a ZERO LENGTH -- which the player reads as 256 and which makes the fade a
  // no-op against a target it already held. A non-zero count here means the swap is back.
  Check(zeroLengthEmissions == 0,
        "no emitted fade carries a zero length, which is what the swapped operands produced (" +
            std::to_string(zeroLengthEmissions) + ")");
  Check(zeroTargetFades > 0,
        "the corpus contains fade-outs to silence, so the check above has content (" +
            std::to_string(zeroTargetFades) + " site(s))");

  std::printf("\n%d check(s), %d failure(s)\n", g_checks, g_failures);
  return g_failures == 0 ? 0 : 1;
}
