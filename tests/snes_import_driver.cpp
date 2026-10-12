// The SNES import-driver registry, checked against the real images.
//
// WHAT THIS ESTABLISHES, and why each part matters rather than being ceremony:
//
//   1. EVERY driver is well formed -- an id, a name, and at least one way in. A registry entry with a null
//      probe would be silently skipped and its game would look unsupported.
//   2. THE PROBES DISCRIMINATE. Both games are asked about both images. A registry where FF4 claimed an FF5
//      ROM would be worse than no registry, because `akaoSnesDriverForRom` returns the FIRST claim and the
//      songs would then decode through the wrong codec -- which is precisely the class of defect the schema
//      exists to prevent.
//   3. THE SONG LIST CARRIES ITS DRIVER ID AND ITS VERIFIED FLAG. That is the field whose absence made an
//      FF5 song report PlayStation hardware, and the flag that lets the shell route an unverified song to
//      the snapshot beside its ROM.
//   4. DECODE ROUTES THROUGH THE SAME FUNCTION THE APPLICATION CALLS, so a song decoded here is a song the
//      application would accept.
//
// SKIP_RETURN_CODE 3 when the fixtures are absent, in line with the other SNES checks.
#include "akseq/codec/snes/akao_snes_import_driver.h"

#include <cstdio>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

using namespace akseq;

static int failures = 0;
static int checks = 0;

static void check(bool ok, const std::string& what) {
  ++checks;
  if (ok) return;
  ++failures;
  std::printf("FAIL  %s\n", what.c_str());
}

static std::vector<std::uint8_t> readFile(const std::string& p, bool* ok) {
  std::ifstream f(p, std::ios::binary);
  if (!f) { *ok = false; return {}; }
  *ok = true;
  return std::vector<std::uint8_t>(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
}

int main(int argc, char** argv) {
  const std::string dir = argc > 1 ? argv[1] : AKSEQ_FF5_DIR;
  const std::string ff4Dir = argc > 2 ? argv[2] : AKSEQ_FF4_DIR;

  bool ok = false;
  const auto ff5Rom = readFile(dir + "/Final Fantasy V (Japan).sfc", &ok);
  if (!ok) { std::printf("SKIP: FF5 ROM not found\n"); return 3; }
  bool ok4 = false;
  const auto ff4Rom = readFile(ff4Dir + "/Final Fantasy IV (Japan).sfc", &ok4);
  bool ok5 = false;
  const auto ff5Spc = readFile(dir + "/101 Ahead on our Way.spc", &ok5);
  bool ok6 = false;
  const auto ff4Spc = readFile(ff4Dir + "/01 The Prelude.spc", &ok6);
  if (!ok4 || !ok5 || !ok6) { std::printf("SKIP: fixtures incomplete\n"); return 3; }

  std::printf("=== the registry is well formed ===\n");
  const auto drivers = codec::snes::snesImportDrivers();
  check(drivers.size() >= 2, "at least FF4 and FF5 are registered");
  for (const auto& d : drivers) {
    check(d.id != nullptr && d.id[0] != '\0', "a driver has an id");
    check(d.displayName != nullptr && d.displayName[0] != '\0',
          std::string("driver ") + d.id + " has a display name");
    check(d.probeRom != nullptr || d.probeSpc != nullptr,
          std::string("driver ") + d.id + " can read something");
  }

  std::printf("=== the probes discriminate ===\n");
  const auto* forFf5 = codec::snes::akaoSnesDriverForRom(ff5Rom);
  const auto* forFf4 = codec::snes::akaoSnesDriverForRom(ff4Rom);
  check(forFf5 != nullptr && std::string(forFf5->id) == "ff5",
        "the FF5 ROM resolves to the FF5 driver, not to whichever probe ran first");
  check(forFf4 != nullptr && std::string(forFf4->id) == "ff4", "the FF4 ROM resolves to the FF4 driver");
  // THE NEGATIVE CASES ARE THE POINT: a driver must not claim the other game's image.
  check(codec::snes::akaoSnesDriverById("ff5")->probeRom(ff4Rom) == false,
        "the FF5 probe refuses an FF4 ROM");
  check(codec::snes::akaoSnesDriverById("ff4")->probeRom(ff5Rom) == false,
        "the FF4 probe refuses an FF5 ROM");

  const auto* spcFf5 = codec::snes::akaoSnesDriverForSpc(ff5Spc);
  const auto* spcFf4 = codec::snes::akaoSnesDriverForSpc(ff4Spc);
  check(spcFf5 != nullptr && std::string(spcFf5->id) == "ff5", "an FF5 snapshot resolves to FF5");
  check(spcFf4 != nullptr && std::string(spcFf4->id) == "ff4", "an FF4 snapshot resolves to FF4");

  std::printf("=== an unknown id resolves to nothing rather than to a default ===\n");
  check(codec::snes::akaoSnesDriverById("ff9") == nullptr, "an unregistered id is null");
  std::vector<std::uint8_t> junk(0x200000, 0x00);
  check(codec::snes::akaoSnesDriverForRom(junk) == nullptr, "an unrecognised ROM resolves to no driver");

  std::printf("=== the song list carries its driver and its verified flag ===\n");
  const auto songs = forFf5->listSongs(ff5Rom);
  check(!songs.empty(), "the FF5 driver enumerates songs");
  check(songs.size() == 67, "the FF5 driver enumerates all 67: " + std::to_string(songs.size()));
  std::size_t tagged = 0, verified = 0;
  for (const auto& s : songs) {
    if (s.driverId == "ff5") ++tagged;
    if (s.verified) ++verified;
  }
  check(tagged == songs.size(), "every song carries its driver id (" + std::to_string(tagged) + ")");
  check(verified > 0 && verified < songs.size(),
        "the verified flag is a proper subset, so the shell can route: " + std::to_string(verified) +
            " of " + std::to_string(songs.size()));
  const auto ff4Songs = forFf4->listSongs(ff4Rom);
  check(!ff4Songs.empty(), "the FF4 driver enumerates songs");
  for (const auto& s : ff4Songs) {
    if (s.driverId != "ff4") { check(false, "an FF4 song is tagged with the wrong driver"); break; }
  }

  std::printf("=== decode goes through the same call the application uses ===\n");
  codec::snes::SnesImportOptions opts;
  // A VERIFIED SONG, so the ROM route is the one being exercised.
  int verifiedIndex = -1;
  for (const auto& s : songs) {
    if (s.verified) { verifiedIndex = s.index; break; }
  }
  check(verifiedIndex >= 0, "a verified song exists to decode");
  if (verifiedIndex >= 0) {
    auto seq = forFf5->decodeRomSong(ff5Rom, verifiedIndex, opts);
    check(seq.ok(), std::string("a verified FF5 ROM song decodes: ") +
                        (seq.ok() ? "ok" : seq.error.detail));
    if (seq.ok()) check(!seq.value.tracks.empty(), "the decoded song has tracks");
  }
  auto spcSeq = spcFf5->decodeSpc(ff5Spc, opts);
  check(spcSeq.ok(), std::string("an FF5 snapshot decodes: ") +
                         (spcSeq.ok() ? "ok" : spcSeq.error.detail));

  // AN OUT-OF-RANGE INDEX IS REFUSED WITH A MESSAGE, not by returning an empty song.
  auto bad = forFf5->decodeRomSong(ff5Rom, 9999, opts);
  check(!bad.ok(), "an out-of-range song index is refused");
  if (!bad.ok()) check(bad.error.detail.find("outside") != std::string::npos,
                       "the refusal says why: " + bad.error.detail);

  std::printf("\nchecks: %d passed, %d failed\n", checks - failures, failures);
  return failures == 0 ? 0 : 1;
}
