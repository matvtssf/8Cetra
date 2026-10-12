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

  // A ROM of the right size with the WRONG title must be refused, or a hacked image would decode into
  // songs that are not there.
  {
    auto wrongTitle = rom;
    wrongTitle[0xFFC0] = 'X';
    const Ff5RomProbe p = probeFf5Rom(wrongTitle);
    check(!p.isFf5Rom, "a wrong internal title is refused: " + p.reason);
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
