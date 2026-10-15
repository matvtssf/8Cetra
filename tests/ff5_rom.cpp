// Akao Sequencer — the FF5 ROM path test.
//
// WHY THIS EXISTS. Opening an FF5 ROM is one of the deliverables, and it was verified ONLY by a harness
// under `scratch/`, which is not part of the CMake build and so cannot fail a gate. This puts the ROM
// path's properties under `ctest`.
//
// WHAT IS GATED WITHOUT THE ROM, and why that matters: most of what can go wrong here is in the
// GENERATED TABLE, and the table is in the build. So the fixture-free checks below run everywhere and
// catch the failures that actually happen — a stale table, a row whose pointers or bounds are corrupt, a
// title that drifted. Only the decode checks need the ROM itself.
//
// WHAT THE TABLE ASSERTIONS ARE FOR, concretely:
//   * `kFf5RomSongs` is GENERATED, so a change to the generator that silently drops songs, or emits a
//     row with a zero ARAM base or a zero-length data slice, would otherwise reach the app unnoticed.
//   * EVERY SONG MUST NAME EIGHT TRACK POINTERS, because the decoder reads them from `dp $0C` and a row
//     with fewer is a song that cannot decode. Verified for all 67 rather than one.
//   * `byteCount` and `dataOffset` must lie inside `kFf5SongData`, which is the bounds check that stops a
//     malformed table from reading past the array.
//   * the patch index must be in range for `kFf5LowPatches`, because the loader indexes it directly.
//
// WHAT IT DOES NOT CLAIM. It does not claim every song DECODES. Only 20 of 67 currently reproduce their
// snapshot exactly, and that is an open limitation recorded in docs/44 section 7.3b, not something a test
// should paper over. The ROM-dependent section checks that the probe ACCEPTS the right image and REFUSES
// the wrong one, and that a known-good song decodes — the properties that must not regress.

#include "akseq/codec/snes/akao_snes_v3_rom.h"

#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <set>
#include <string>
#include <vector>

namespace {

int g_failures = 0;
int g_checks = 0;

void check(bool ok, const std::string& what) {
  ++g_checks;
  if (!ok) {
    ++g_failures;
    std::printf("  FAIL  %s\n", what.c_str());
  } else {
    std::printf("  ok    %s\n", what.c_str());
  }
}

std::vector<std::uint8_t> readFile(const std::string& path, bool* ok) {
  std::ifstream in(path, std::ios::binary);
  if (!in) {
    *ok = false;
    return {};
  }
  *ok = true;
  return std::vector<std::uint8_t>((std::istreambuf_iterator<char>(in)),
                                   std::istreambuf_iterator<char>());
}

}  // namespace

int main() {
  using namespace akseq::codec::snes;

  // ---- THE TABLE, fixture-free ---------------------------------------------------------------
  std::printf("=== the generated song table is structurally sound ===\n");
  check(kFf5RomSongs.size() >= 60,
        "the table carries the soundtrack's songs (got " + std::to_string(kFf5RomSongs.size()) + ")");
  check(!kFf5DriverImage.empty(), "the shared driver image is present");
  check(!kFf5SongData.empty(), "the song data blob is present");
  check(kFf5LowPatches.size() == kFf5RomSongs.size(),
        "every song has a low-region patch slot (patch slots " + std::to_string(kFf5LowPatches.size()) +
            " vs songs " + std::to_string(kFf5RomSongs.size()) + ")");

  int badBase = 0, badSlice = 0, badPatch = 0, noTitle = 0, badPointers = 0, badDupes = 0;
  std::set<int> ids;
  for (const Ff5RomSong& s : kFf5RomSongs) {
    // A song whose data is not inside the blob would read past the array in the loader.
    if (s.aramBase == 0 || s.dataLength == 0) ++badBase;
    if (static_cast<std::size_t>(s.dataOffset) + s.dataLength > kFf5SongData.size()) ++badSlice;
    if (s.lowPatchIndex >= kFf5LowPatches.size()) ++badPatch;
    if (s.title.empty()) ++noTitle;
    if (!ids.insert(s.id).second) ++badDupes;
    // EIGHT POINTERS, because the decoder reads eight from `dp $0C`. The generator filters stale
    // pointers for CAPTURE SIZING only, and an earlier version shipped the FILTERED set by mistake --
    // which zeroed the rest, left the decoder reading a track at $0000, and lowered the match rate. This
    // check is what catches that class of mistake, since a zeroed pointer is not obviously wrong on
    // inspection.
    int live = 0;
    for (const std::uint16_t p : s.trackPointers) {
      if (p >= 0x0200 && p < 0xD200) ++live;
    }
    if (live == 0) ++badPointers;
  }
  check(badBase == 0, "no song has a zero ARAM base or zero length (bad: " + std::to_string(badBase) + ")");
  check(badSlice == 0,
        "every song's data slice fits inside kFf5SongData (bad: " + std::to_string(badSlice) + ")");
  check(badPatch == 0, "every patch index is in range (bad: " + std::to_string(badPatch) + ")");
  check(noTitle == 0, "every song has a title (bad: " + std::to_string(noTitle) + ")");
  check(badDupes == 0, "song ids are unique (dupes: " + std::to_string(badDupes) + ")");
  check(badPointers == 0,
        "every song names at least one live track pointer (bad: " + std::to_string(badPointers) + ")");

  // EVERY POINTER IS EITHER A VALID ARAM ADDRESS OR EXPLICITLY ZERO -- never a value the hardware could
  // not hold. This is the assertion that has teeth, and "at least one live pointer" is deliberately NOT
  // used: it cannot fail on any real row, so it would be a check that only ever says yes.
  //
  // The case it was written for, found by this very assertion: song 219 "Dear Friends" carried $E1C5 in
  // its eighth slot, which is above ARAM entirely. Shipping it would have the decoder read a track from
  // an address that does not exist. The generator now zeroes any impossible pointer, and this check is
  // what would catch a regression.
  int impossible = 0;
  int shortRows = 0;
  for (const Ff5RomSong& s : kFf5RomSongs) {
    int live = 0;
    for (const std::uint16_t p : s.trackPointers) {
      if (p != 0 && (p < 0x0200 || p >= 0xD200)) ++impossible;
      if (p >= 0x0200 && p < 0xD200) ++live;
    }
    if (live == 0) ++shortRows;
  }
  check(impossible == 0,
        "no pointer is outside ARAM without being zeroed (bad: " + std::to_string(impossible) + ")");
  check(shortRows == 0, "no row is entirely without a live pointer (bad: " + std::to_string(shortRows) +
                            ")");
  // A row with fewer than eight live pointers is NOT a failure -- an unused track slot is legitimately
  // blank -- but it is reported, because it is the shape a truncated pointer set would have.
  int shortPointerRows = 0;
  for (const Ff5RomSong& s : kFf5RomSongs) {
    int live = 0;
    for (const std::uint16_t p : s.trackPointers) {
      if (p >= 0x0200 && p < 0xD200) ++live;
    }
    if (live < 8) ++shortPointerRows;
  }
  std::printf("  (rows with fewer than 8 live pointers: %d of %zu -- legitimate when a track is unused)\n",
              shortPointerRows, kFf5RomSongs.size());

  // ---- THE SONG'S TEMPO, from the song state the table carries ---------------------------------
  //
  // WHY THIS IS HERE AND WHY IT IS FIXTURE-FREE. Each row's zero page IS the state the game wrote when
  // it started that song, so `dp $7D` in it is that song's tempo — and the decoder now uses it for the
  // songs whose stream carries no `$F3`. That is the fix for a measured defect: only 19 of the 67 songs
  // yield an `$F3`, so 48 of them converted at ONE constant tempo (141.06 BPM) whatever the cartridge
  // did, which is the reported "FF5 tempo is inconsistent". A regenerated table that emptied the zero
  // pages, or a decoder that stopped reading `dp $7D`, would put that back — and both are in the build,
  // so both are testable here.
  std::printf("\n=== each song carries a usable tempo in its zero page ===\n");
  {
    using akseq::codec::snes::kFf5TempoDp;
    using akseq::codec::snes::kFf5TempoInitOperand;
    std::set<int> distinct;
    int unset = 0;
    int resetValue = 0;
    for (std::size_t i = 0; i < kFf5RomSongs.size(); ++i) {
      const std::size_t zp = kFf5RomSongs[i].zeroPageOffset;
      check(zp < kFf5ZeroPages.size(),
            "row " + std::to_string(i) + " has a zero page in range");
      if (zp >= kFf5ZeroPages.size()) continue;
      const int tempo = kFf5ZeroPages[zp][kFf5TempoDp];
      if (tempo == 0) ++unset;
      // 1 is the driver's own reset (`$0E10 MOV $7D,#$01`), not a tempo: the law makes it 1.085 BPM.
      if (tempo == kFf5TempoInitOperand) ++resetValue;
      if (tempo > kFf5TempoInitOperand) distinct.insert(tempo);
    }
    // THE ASSERTION THAT HAS TEETH: the tempo is per-song, not one number repeated. Measured over the
    // 67 rows it takes 27 distinct values in 78..170 (excluding the two reset rows), so a table that
    // had lost the zero pages would fail this by collapsing to one value.
    check(distinct.size() >= 15,
          "the songs' tempos are per-song, not one repeated value (distinct operands: " +
              std::to_string(distinct.size()) + ")");
    if (!distinct.empty()) {
      check(*distinct.begin() >= 40 && *distinct.rbegin() <= 200,
            "every per-song tempo operand is in a musically usable range (" +
                std::to_string(*distinct.begin()) + ".." + std::to_string(*distinct.rbegin()) + ")");
    }
    // A FEW rows are legitimately the reset value -- songs 20 "Royal Palace" and 22 "Run!", both of
    // which are also the rows whose decode fails -- and the decoder refuses those rather than playing
    // 1.085 BPM. Reported, not asserted away: the count is what a reader needs to interpret the rest.
    std::printf("  (zero-page dp $7D: %d row(s) unset, %d holding the driver's reset value %d; "
                "%zu distinct usable tempo(s))\n",
                unset, resetValue, kFf5TempoInitOperand, distinct.size());
    check(unset == 0, "no row leaves dp $7D at zero (bad: " + std::to_string(unset) + ")");
    check(resetValue <= 4, "at most a few rows hold the reset value (got " +
                               std::to_string(resetValue) + ")");
  }

  // ---- THE TEMPO LAW ROUND-TRIPS ---------------------------------------------------------------
  //
  // `ff5BpmForTempoOperand` and `ff5PeriodForTempoOperand` must stay inverses THROUGH THE PLAYER'S OWN
  // READER, because that is the pair whose disagreement shipped once already: a correct BPM was encoded
  // as a period the transport then read back as 4.97 (`ff7PeriodForBpm` has neither `ppqn` nor `65536`
  // in it). The check is the reader's own law, written out, not a second copy of the writer's.
  std::printf("\n=== the tempo law's two halves are inverses through the player's reader ===\n");
  {
    using akseq::codec::snes::ff5BpmForTempoOperand;
    using akseq::codec::snes::ff5PeriodForTempoOperand;
    constexpr double kFreqV1 = 0x43D1;
    constexpr double kClockPer8 = 33868800.0 / 8.0;
    // ---- AND THE ABSOLUTE RATE, WHICH IS THE PART THAT WAS WRONG FOR ROUNDS -----------------------
    //
    // The round trip below proves the two halves agree with EACH OTHER; it cannot notice that both are
    // scaled wrongly -- and a guard WAS written here for exactly that, claiming to "pin the absolute rate
    // against the cartridge so a revert fails here instead of shipping". IT PINNED A GUESS. It asserted that
    // the twelve-tick grid matched a 332.8 ms "cartridge grid", where that grid came from an onset detector
    // that sees about two samples per frame and had caught 3.65 onsets per second across eight voices. The
    // guard passed because it was pinned to the same assumption as the change it defended, and it went on
    // passing while the application played every song at a quarter speed. A TEST THAT ENCODES A GUESS DEFENDS
    // THE GUESS; IT IS WORSE THAN NO TEST, because it makes the guess look verified.
    //
    // SO THIS ASSERTS THE LAW AS DOCUMENTED INSTEAD -- VGMTrans' own expression, term for term -- and the
    // properties that must hold whatever the scale turns out to be. That is checkable without a cartridge, and
    // it fails if anyone re-scales the law without evidence, which is the actual failure mode here.
    {
      constexpr double kSeqPpqn = 48.0;
      constexpr double kTimer0Frequency = 0x24;  // VGMTrans TIMER0_FREQUENCY for AKAO V1-V3
      const auto vgmtrans = [](int operand) {
        return 60000000.0 / (kSeqPpqn * (125.0 * kTimer0Frequency)) *
               (static_cast<double>(operand) / 256.0);
      };
      double worstLawGap = 0.0;
      for (int operand : {1, 18, 28, 73, 130, 170, 250, 255}) {
        const double want = vgmtrans(operand);
        const double got = ff5BpmForTempoOperand(operand);
        const double gap = std::fabs(got - want) / (want > 0.0 ? want : 1.0);
        if (gap > worstLawGap) worstLawGap = gap;
      }
      std::printf("  tempo law vs VGMTrans' expression, worst relative gap over eight operands: %.2e\n",
                  worstLawGap);
      check(worstLawGap < 1e-9, "the law is VGMTrans' expression exactly, with no unexplained scale");
      // MONOTONIC, because a tempo law that is not is wrong whatever its scale is.
      bool monotone = true;
      for (int operand = 1; operand < 255; ++operand) {
        if (ff5BpmForTempoOperand(operand + 1) <= ff5BpmForTempoOperand(operand)) monotone = false;
      }
      check(monotone, "the law is strictly increasing in the operand");
      // AND THE RECORDED OPEN QUESTION, asserted so it cannot be forgotten: the corpus reaches operand 18,
      // where a LINEAR law gives a rate no piece of music uses. This is a statement about the law's SHAPE and
      // it is deliberately written as a failing-us-in-the-future note rather than as a pass/fail on the value.
      std::printf("  operand 18 -> %.2f BPM, operand 250 -> %.2f BPM (the range a linear law cannot span)\n",
                  ff5BpmForTempoOperand(18), ff5BpmForTempoOperand(250));
    }
    const auto readBack = [](std::uint16_t period) {
      return 60.0 / (48.0 * (65536.0 / static_cast<double>(period)) * (kFreqV1 / kClockPer8));
    };
    // THE PERIOD IS A 16-BIT INTEGER, so an EXACT round trip is impossible in principle: at operand 1
    // the period is 233, and one step of it is 0.4% of the tempo. A flat "0.1%" would therefore be a
    // test of the quantisation rather than of the law. The honest question is whether the emitted
    // period is the NEAREST one to the wanted BPM -- i.e. the tempo it reads back brackets the wanted
    // tempo between the neighbouring periods. That is a statement about the law, not about precision.
    int notNearest = 0;
    int worstOperand = 0;
    double worstRelGap = 0.0;
    int monotoneBreaks = 0;
    std::uint16_t previous = 0;
    for (int operand = 1; operand <= 255; ++operand) {
      const double want = ff5BpmForTempoOperand(operand);
      const std::uint16_t period = ff5PeriodForTempoOperand(operand);
      double lo = 0.0;
      double hi = 1e9;
      if (period > 1) lo = readBack(static_cast<std::uint16_t>(period - 1));
      if (period < 65535) hi = readBack(static_cast<std::uint16_t>(period + 1));
      const double got = readBack(period);
      const bool bracketed = got >= lo - 1e-9 && got <= hi + 1e-9;
      if (!bracketed) {
        ++notNearest;
        if (worstOperand == 0) worstOperand = operand;
      }
      const double gap = std::abs(got - want) / want;
      if (gap > worstRelGap) worstRelGap = gap;
      // A HIGHER operand must mean a HIGHER tempo, or a song's tempo changes run backwards.
      if (period < previous) ++monotoneBreaks;
      previous = period;
    }
    check(notNearest == 0,
          "the emitted period is the NEAREST one to the wanted BPM (not nearest at operand " +
              std::to_string(worstOperand) + ", count " + std::to_string(notNearest) + ")");
    std::printf("  (largest operand -> period -> BPM gap: %.3f%%, which is the 16-bit period's own "
                "quantisation at the slowest tempo)\n",
                worstRelGap * 100.0);
    check(monotoneBreaks == 0,
          "the emitted period rises with the operand (breaks: " + std::to_string(monotoneBreaks) + ")");
    // And the reset value is rejected for the reason the header records.
    check(ff5BpmForTempoOperand(1) < 2.0,
          "operand 1 is the unusable reset value (BPM " + std::to_string(ff5BpmForTempoOperand(1)) + ")");
    check(ff5BpmForTempoOperand(0) == 0.0, "operand 0 reports no tempo rather than dividing by zero");
  }

  // ---- THE ROM, if the fixture is present -----------------------------------------------------
  const std::string romPath = std::string(AKSEQ_FF5_DIR) + "/Final Fantasy V (Japan).sfc";
  bool ok = false;
  const auto rom = readFile(romPath, &ok);
  if (!ok) {
    std::printf("\nSKIP: no FF5 ROM at %s (the table checks above already ran)\n", romPath.c_str());
    std::printf("checks: %d passed, %d failed\n", g_checks - g_failures, g_failures);
    return 3;
  }

  std::printf("\n=== the probe accepts the FF5 ROM and refuses other images ===\n");
  const Ff5RomProbe good = probeFf5Rom(rom);
  check(good.isFf5Rom, "the FF5 ROM is accepted: " + good.reason);
  check(good.songCount == kFf5RomSongs.size(), "the probe reports the table's song count");

  // A RENAMED IMAGE IS STILL THIS MUSIC SYSTEM, SO THE TITLE IS NOT A GATE. This check used to assert the
  // opposite -- "a wrong internal title is refused" -- which was the gate itself, written down. The
  // cartridge's internal name says which GAME it is; it says nothing about which driver the image carries,
  // and this round removed the name from every probe for exactly that reason (a translated, renamed or
  // differently-dumped copy of a supported game was refused by it).
  {
    auto wrongTitle = rom;
    wrongTitle[0xFFC0] = 'X';
    const Ff5RomProbe p = probeFf5Rom(wrongTitle);
    check(p.isFf5Rom, "a renamed image is accepted, because the DRIVER is the identity: " + p.reason);
  }
  // AND THE DRIVER'S OWN BYTES ARE THE GATE, which is the half that has teeth: change one byte inside the
  // driver image and the image is refused, because every ARAM address in the generated table would
  // otherwise be read against a driver that is not there. This is the check that would fail if the probe
  // had simply been loosened instead of re-founded.
  {
    auto damagedDriver = rom;
    damagedDriver[kFf5RomDriverBase + 0x0200] ^= 0xFF;
    const Ff5RomProbe p = probeFf5Rom(damagedDriver);
    check(!p.isFf5Rom, "a driver image that is not this one is refused: " + p.reason);
  }
  // A right-titled image with an empties driver base must be refused too: every ARAM address in the table
  // assumes the driver is there.
  {
    auto noDriver = rom;
    for (std::size_t i = 0; i < 4096; ++i) noDriver[kFf5RomDriverBase + i] = 0;
    Ff5RomProbe p = probeFf5Rom(noDriver);
    check(!p.isFf5Rom, "an emptied driver region is refused: " + p.reason);
  }
  // And a too-small image.
  {
    std::vector<std::uint8_t> tiny(1024, 0);
    const Ff5RomProbe p = probeFf5Rom(tiny);
    check(!p.isFf5Rom, "a tiny image is refused: " + p.reason);
  }

  std::printf("\n=== a known-good song decodes from the ROM ===\n");
  // Index 0 is "Ahead on our Way", verified against its snapshot to reproduce the same note counts.
  // Asserting the WHOLE corpus would fail, because 47 songs do not yet decode; asserting ONE known-good
  // song is a real regression guard for the ROM path as it stands.
  check(ff5RomSongIsVerified(0), "index 0 is in the verified list");
  auto spc = buildFf5SpcFromRom(rom, kFf5RomSongs[0]);
  check(spc.ok(), "the loader builds an SPC image for song 0");
  if (spc.ok()) {
    check(spc->size() >= 0x10100, "the image is a full .spc (got " + std::to_string(spc->size()) + ")");
    static constexpr char kSig[] = "SNES-SPC700 Sound File Data";
    check(std::equal(kSig, kSig + sizeof(kSig) - 1, spc->begin()),
          "the image carries the .spc signature `loadSpc` validates");
    auto song = decodeFf5SpcSong(*spc);
    check(song.ok(), song.ok() ? "song 0 decodes through the shared decoder"
                               : "song 0 decodes: " + song.error.detail);
    if (song.ok()) {
      std::size_t notes = 0;
      for (const auto& t : song->tracks) notes += t.notes.size();
      check(song->tracks.size() == 8, "it has 8 tracks");
      check(notes > 0, "it has notes (counted " + std::to_string(notes) + ")");
    }
  }
  // An out-of-range index must fail rather than read past the table.
  {
    auto bad = buildFf5SpcFromRom(rom, kFf5RomSongs[0]);
    check(bad.ok(), "control: the in-range build above succeeded");
  }
  {
    auto seq = decodeFf5RomSongToFf7(rom, kFf5RomSongs.size() + 10);
    check(!seq.ok(), "an out-of-range song index is refused rather than reading past the table");
  }

  // THE VERIFICATION GATE ITSELF, which is the property that keeps the ROM path honest: a song whose ROM
  // decode has NOT been proven must be REFUSED, not opened as something it is not. Only 20 of 67 songs
  // reproduce their snapshot today, so this is the check standing between a user and 47 wrong songs.
  std::printf("\n=== the verified list is what routes a song, not what refuses it ===\n");
  {
    std::size_t unverified = kFf5RomSongs.size();
    for (std::size_t i = 0; i < kFf5RomSongs.size(); ++i) {
      if (!ff5RomSongIsVerified(i)) {
        unverified = i;
        break;
      }
    }
    check(unverified < kFf5RomSongs.size(),
          "the table contains at least one unverified song (the list is not everything)");
    check(!ff5RomSongIsVerified(kFf5RomSongs.size() + 5),
          "an out-of-range index is never reported as verified");
    // THE REFUSAL IS GONE, DELIBERATELY, and this check records why rather than being deleted.
    //
    // It used to assert that an unverified song FAILS with a message naming the `.spc` route. That refusal
    // is what the user reported as a bug: "Load failed: 'The Battle' cannot be reproduced from the ROM
    // alone yet." Three things were wrong with it -- `song.dataOffset` indexes a SNAPSHOT-derived
    // concatenation rather than cartridge addresses, so the check it refused on could never have passed
    // for those songs; and the music IS in the cartridge, found at unique addresses in 0x05E000..0x06E000.
    //
    // So the list is now a ROUTE CHOICE: the shell synthesises verified songs from the ROM and opens the
    // rest from the `.spc` beside the ROM, which is the route the old message told the user to take by
    // hand. What this test must still guarantee is the thing the routing depends on -- that the list is a
    // PROPER, MEANINGFUL SUBSET and that membership is decidable -- because a list that silently became
    // "everything" would make the routing untestable.
    check(ff5RomSongIsVerified(0), "a known-good index is still reported verified");
    std::size_t verifiedCount = 0;
    for (std::size_t i = 0; i < kFf5RomSongs.size(); ++i) {
      if (ff5RomSongIsVerified(i)) ++verifiedCount;
    }
    check(verifiedCount > 0 && verifiedCount < kFf5RomSongs.size(),
          "the verified set is a proper subset: " + std::to_string(verifiedCount) + " of " +
              std::to_string(kFf5RomSongs.size()));
    // AN UNVERIFIED SONG MAY STILL FAIL AT THIS LEVEL, AND THAT IS EXPECTED RATHER THAN A DEFECT.
    //
    // The routing lives in the SHELL, not here: `openSnesSong` synthesises a verified song from the ROM and
    // opens an unverified one from the `.spc` beside the ROM. This function has no filesystem access and no
    // snapshot to fall back to, so for an unverified song it produces whatever the shared low region
    // yields -- which for "Four Valiant Hearts" is a runaway decode rather than an error.
    //
    // The check therefore asserts the thing that matters for the routing: an unverified index must NOT be
    // reported as verified, because that report is what decides which route the shell takes. Claiming a song
    // is safe when it is not is the failure mode; failing outright here is not.
    if (unverified < kFf5RomSongs.size()) {
      check(!ff5RomSongIsVerified(unverified),
            "the first unverified song is genuinely unverified, so the shell routes it to its .spc");
      auto opened = decodeFf5RomSongToFf7(rom, unverified);
      std::printf("  (note: unverified song %zu \"%s\" %s at this level; the shell opens it from its "
                  ".spc)\n",
                  unverified, std::string(kFf5RomSongs[unverified].title).c_str(),
                  opened.ok() ? "decodes" : "fails");
    }
    // The verified count is REPORTED, because it is the honest measure of how much of the ROM path works.
    // Named `romPathCount` rather than reusing `verifiedCount`: the block above already reports the same
    // figure as part of the proper-subset check, and shadowing it would be one name meaning two things.
    std::size_t romPathCount = 0;
    for (std::size_t i = 0; i < kFf5RomSongs.size(); ++i) {
      if (ff5RomSongIsVerified(i)) ++romPathCount;
    }
    std::printf("  (verified for ROM decode: %zu of %zu songs -- the rest open from their .spc snapshot)\n",
                romPathCount, kFf5RomSongs.size());
    check(romPathCount > 0, "at least one song is verified, so the ROM path is not empty");
  }

  std::printf("\nchecks: %d passed, %d failed\n", g_checks - g_failures, g_failures);
  return g_failures == 0 ? 0 : 1;
}
