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
// For `listSnesSongs`, whose `sampleIds` is what the FF4 adapter's rows must equal. The shared schema
// deliberately does not carry that field, so the comparison needs FF4's own list on one side.
#include "akseq/codec/snes/akao_snes_v1.h"
// For `probeFf5Rom`/`probeFf6Rom` themselves, which the identity checks below ask directly.
#include "akseq/codec/snes/akao_snes_v3_rom.h"
#include "akseq/codec/snes/akao_snes_v4_rom.h"

#include <cstdio>
#include <cstring>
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
#ifdef AKSEQ_FF6_DIR
  const std::string ff6Dir = argc > 3 ? argv[3] : AKSEQ_FF6_DIR;
#else
  const std::string ff6Dir = argc > 3 ? argv[3] : "FF6SNES";
#endif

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
  bool okFf6 = false;
  const auto ff6Rom = readFile(ff6Dir + "/Final Fantasy VI (Japan).sfc", &okFf6);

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

  // --- WHERE EACH SONG LIVES, WHICH IS WHAT THE SONG LIST PRINTS ---------------------------------
  //
  // The user, 2026-10-14: "the rom offset and bytes looks incorrect too". They were: the shell handed the
  // dialog 0/0 for FF5 and FF6 ("a table entry, not a ROM address"), so every song of two games printed
  // `0x0` and `0`. These checks pin the real answer for each driver AND which KIND of address it is,
  // because the two games answer differently and the difference is the point:
  //   * FF4 — a ROM file offset: its song catalog is in the cartridge, so `listSnesSongs` reads it there.
  //   * FF5 — an ARAM base: the ROM has no song table at all (ff5_rom_songs_generated.h's provenance note,
  //     tested at both byte alignments), and `akao_snes_v3_rom.cpp:102` copies the song to `aramBase`.
  // A zero here is a failure, not a placeholder: it is the value the user saw.
  {
    std::size_t aram = 0, zeroLength = 0;
    for (const auto& s : songs) {
      if (s.addressIsAram) ++aram;
      if (s.length == 0) ++zeroLength;
    }
    check(aram == songs.size(),
          "every FF5 song reports an ARAM address, not a fabricated ROM offset (" + std::to_string(aram) +
              " of " + std::to_string(songs.size()) + ")");
    check(zeroLength == 0, "no FF5 song reports a zero length");
    // Song 0 is "Ahead on our Way": the block now begins at the song's RELOCATION HEADER, 0x1C00, and
    // runs to its end plus a tail -- 1,488 bytes. It used to begin at 0x1B80 (the sample directory below
    // the header) and run 1,554 bytes, because the capture started at the lowest LIVE track cursor and
    // walked back only to the first $FF; on `110 Pirates Ahoy!` that $FF sits INSIDE the header ($1C05),
    // so the ROM route received half a header, decoded from live cursors, and played the song mid-pass.
    // `121 Royal Palace` was worse: its live cursors are stale pointers into another song's data, so the
    // captured block WAS that other region and the import decoded 1..22 notes per track. The generator
    // now takes the region from the header itself (docs/44 section 14); these two numbers pin that.
    check(songs[0].address == 0x1C00u,
          "FF5 song 0's block starts at its relocation header 0x1C00, got 0x" + [&] {
            char buf[16];
            std::snprintf(buf, sizeof buf, "%X", songs[0].address);
            return std::string(buf);
          }());
    check(songs[0].length == 1488u,
          "FF5 song 0 is 1,488 bytes of header + song data (got " + std::to_string(songs[0].length) + ")");
  }
  {
    std::size_t romOffsets = 0, zeroLength = 0;
    for (const auto& s : ff4Songs) {
      if (!s.addressIsAram) ++romOffsets;
      if (s.length == 0) ++zeroLength;
    }
    check(romOffsets == ff4Songs.size(), "every FF4 song reports a real ROM offset");
    check(zeroLength == 0, "no FF4 song reports a zero length");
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

  // --- mappingRows: the question whose absence made the FF5 modal invisible to the gate ----------------
  //
  // `--selftest-snes-modal` used to decide "would this song ask?" by testing the FF4 per-song SAMPLE
  // MANIFEST, which FF5 songs do not have -- so every FF5 song was skipped and the check reported FAIL for a
  // reason unrelated to what it measures. It now asks the DRIVER, and these assertions are what hold that:
  // the answer must be non-empty for a song the modal would ask about, and empty (not an error) for an index
  // that names nothing.
  std::printf("=== mappingRows: only the driver knows where its rows come from ===\n");
  for (const auto& d : drivers) {
    check(d.mappingRows != nullptr, std::string("driver ") + d.id + " can report its mapping rows");
  }
  // FF5: the first verified song selects programs, so its row list is non-empty. That is the fact the
  // self-test's "considered" count needs, and without it the gate would silently see zero songs again.
  const int probeIndex = verifiedIndex;
  if (probeIndex >= 0 && forFf5->mappingRows != nullptr) {
    const auto rows = forFf5->mappingRows(ff5Rom, probeIndex);
    check(!rows.empty(), "an FF5 ROM song reports the rows its modal would show: " +
                             std::to_string(rows.size()));
    // THE ROWS ARE PROGRAMS, not library indices: an FF5 program is a sample SLOT, and those live in
    // 0..41. A row outside that range would be a library index leaking through the wrong key space --
    // exactly the mismatch that left the modal showing placeholders for five rounds.
    bool inRange = true;
    for (const int r : rows) {
      if (r < 0 || r >= 42) inRange = false;
    }
    check(inRange, "every reported row is a program in 0..41, not a library index");
  }
  if (forFf5->mappingRows != nullptr) {
    check(forFf5->mappingRows(ff5Rom, -1).empty(), "a negative index reports no rows rather than failing");
    check(forFf5->mappingRows(ff5Rom, 99999).empty(), "an out-of-range index reports no rows");
  }
  if (forFf4->mappingRows != nullptr && !ff4Songs.empty()) {
    // COMPARED AGAINST FF4'S OWN LIST, not against `SnesImportSong`: the shared song record deliberately
    // does not carry `sampleIds`, because that field is FF4's per-song manifest and putting it there would
    // make one game's ids look meaningful in another. The rows are the manifest, and this is the check that
    // the adapter did not quietly change them.
    const auto ff4Entries = codec::snes::listSnesSongs(ff4Rom);
    const auto ff4Rows = forFf4->mappingRows(ff4Rom, ff4Songs.front().index);
    check(!ff4Entries.empty() && ff4Rows == ff4Entries.front().sampleIds,
          "the FF4 driver's rows are the song's own sample manifest");
  }

  // --- nameForRow: the join that took five faults to get right, now the driver's ------------------------
  //
  // The caller resolving FF5's names itself is what produced a block of code in `ui/shell.cpp` whose comments
  // record FIVE separate faults. Moving the join into the driver is only worth anything if the driver
  // actually answers, so this asserts it does -- and asserts the negative, that a row outside the key space
  // yields NO name rather than a wrong one.
  std::printf("=== nameForRow: two different joins, one contract ===\n");
  for (const auto& d : drivers) {
    check(d.nameForRow != nullptr, std::string("driver ") + d.id + " can name its rows");
  }
  if (forFf5->nameForRow != nullptr && probeIndex >= 0) {
    const auto rows = forFf5->mappingRows(ff5Rom, probeIndex);
    std::size_t named = 0;
    for (const int r : rows) {
      if (!forFf5->nameForRow(ff5Rom, probeIndex, r).empty()) ++named;
    }
    // NOT `named == rows.size()`: a row can legitimately be unnamed, and the caller falls back to its own
    // placeholder label. What must not happen is EVERY row being unnamed, which is the state that left the
    // modal showing "#32 Instrument 32" for five rounds.
    check(named > 0, "the FF5 driver names at least one of its rows (" + std::to_string(named) + " of " +
                         std::to_string(rows.size()) + ")");
    check(forFf5->nameForRow(ff5Rom, probeIndex, -1).empty(), "a negative row is not named");
    check(forFf5->nameForRow(ff5Rom, probeIndex, 42).empty(), "a row past the slot space is not named");
    check(forFf5->nameForRow(ff5Rom, -1, 0).empty(), "a negative song index names nothing");
  }
  if (forFf4->nameForRow != nullptr && !ff4Songs.empty()) {
    const auto ff4Rows = forFf4->mappingRows(ff4Rom, ff4Songs.front().index);
    if (!ff4Rows.empty()) {
      // FF4's names come from its own file and built-in table, so a row it lists should be nameable.
      const std::string n = forFf4->nameForRow(ff4Rom, ff4Songs.front().index, ff4Rows.front());
      check(!n.empty(), "the FF4 driver names its first row: '" + n + "'");
    }
  }

  if (okFf6) {
    std::printf("=== FF6 import driver ===\n");
    const auto* forFf6 = codec::snes::akaoSnesDriverForRom(ff6Rom);
    check(forFf6 != nullptr && std::string(forFf6->id) == "ff6",
          "the FF6 ROM resolves to the FF6 driver");

    const auto ff6Songs = forFf6->listSongs(ff6Rom);
    check(ff6Songs.size() == 77, "FF6 lists all 77 songs");

    // ---- THE PROBE IS CONTENT, NOT THE GAME'S NAME ------------------------------------------------
    //
    // These four checks are the point of this round's probe change, and each says a different thing:
    //   * a RENAMED image of the same music system IMPORTS, because the cartridge's internal name is not a
    //     fact about the driver it carries. Before this change the title compare refused it, which is the
    //     defect a translated or differently-dumped copy of a supported game hits;
    //   * it is still recognised as the image the generated table describes, so it keeps its real titles;
    //   * it still resolves to the FF6 driver through the registry;
    //   * and the OTHER games' images are still REFUSED, because the driver's own note ladder and the V4
    //     song-header format are what claim an image -- the gate was removed, not the discrimination.
    {
      auto renamed = ff6Rom;
      const char* replacement = "NOT FINAL FANTASY";
      for (std::size_t i = 0; i < 21; ++i) renamed[0xFFC0 + i] = ' ';
      std::memcpy(renamed.data() + 0xFFC0, replacement, std::strlen(replacement));
      const codec::snes::Ff6RomProbe p = codec::snes::probeFf6Rom(renamed);
      check(p.isFf6Rom, "a renamed FF6 image is accepted, because the DRIVER is the identity: " + p.reason);
      check(p.tableMatches, "and it is still the image the generated table describes");
      const auto* renamedDriver = codec::snes::akaoSnesDriverForRom(renamed);
      check(renamedDriver != nullptr && std::string(renamedDriver->id) == "ff6",
            "so the renamed image still resolves to the FF6 driver");
    }
    check(codec::snes::akaoSnesDriverById("ff6")->probeRom(ff4Rom) == false,
          "the FF6 probe refuses an FF4 ROM");
    check(codec::snes::akaoSnesDriverById("ff6")->probeRom(ff5Rom) == false,
          "the FF6 probe refuses an FF5 ROM");
    // AND THE OTHER TWO PROBES REFUSE THIS ONE, which is a ROUTING fact rather than a probe fact:
    // `MainWindow::openRom` asks FF5's probe FIRST, directly, before the registry gets a turn -- so an FF5
    // probe that claimed this image would swallow the FF6 import before its branch could run.
    check(codec::snes::probeFf5Rom(ff6Rom).isFf5Rom == false,
          "the FF5 probe refuses the FF6 ROM, so the shell's FF5-first branch cannot swallow it");
    check(codec::snes::probeSnesRom(ff6Rom).valid == false,
          "the FF4 probe refuses the FF6 ROM, so the fall-through cannot claim it either");
    // THE DRIVER'S ADDRESS IS FOUND BY CONTENT. The search must land on the address research recorded,
    // which is the same fact from the other side: the probe did not assume it.
    check(codec::snes::findFf6DriverRomBase(ff6Rom) == codec::snes::kFf6DriverRomBase,
          "the driver window is found at 0x050710 by searching for its note ladder");

    // ---- AN IMAGE THE GENERATED TABLE DOES NOT DESCRIBE: THE DISCOVERY PATH ------------------------
    //
    // This is the case the round exists for. A cartridge that is NOT the FF6 image cannot use the table --
    // its offsets and titles belong to that one image -- so the driver must LIST what the format's own
    // predicate finds in it, give the rows POSITIONAL titles rather than another game's names, and DECODE
    // a song from those discovered headers. Damaging one byte of one header is a controlled way to produce
    // such an image: the driver is untouched, so the probe must still accept it.
    {
      auto foreign = ff6Rom;
      // One byte of the first table entry's track-region address. That is enough to make
      // `ff6ImageIsTheGeneratedTable` false while leaving the driver and every other header intact.
      foreign[codec::snes::kFf6RomSongs[0].romHeader] ^= 0x01;
      const codec::snes::Ff6RomProbe p = codec::snes::probeFf6Rom(foreign);
      check(p.isFf6Rom, "an image the generated table does NOT describe is still accepted: " + p.reason);
      check(!p.tableMatches, "and it is reported as not being the table's image");
      const auto* foreignDriver = codec::snes::akaoSnesDriverForRom(foreign);
      check(foreignDriver != nullptr && std::string(foreignDriver->id) == "ff6",
            "so it resolves to the V4 driver through the registry");
      const auto listed =
          foreignDriver != nullptr ? foreignDriver->listSongs(foreign)
                                   : std::vector<codec::snes::SnesImportSong>{};
      check(!listed.empty(), "and the driver lists the headers it found in it");
      bool positional = !listed.empty();
      for (const auto& s : listed) {
        if (s.title.rfind("Song ", 0) != 0) positional = false;
      }
      check(positional, "with positional titles rather than FF6's names at FF6's offsets");
      if (!listed.empty() && foreignDriver->nameForRow != nullptr) {
        check(foreignDriver->nameForRow(foreign, 0, 32).empty(),
              "and no FF6 sample name is attached to a foreign image's rows");
      }
      // AND A REAL SONG DECODES THROUGH THE DISCOVERED LIST. The index is found by ADDRESS, because the
      // discovered order is the image's own; the song is one the table also knows, so the result can be
      // compared with the table route rather than merely "something came out".
      if (foreignDriver != nullptr) {
        std::size_t index = listed.size();
        for (std::size_t i = 0; i < listed.size(); ++i) {
          if (listed[i].address == codec::snes::kFf6RomSongs[1].romHeader) index = i;
        }
        check(index < listed.size(), "the discovered list contains 103 Awakening at its own address");
        if (index < listed.size()) {
          codec::snes::SnesImportOptions discoveryOpts;
          auto discovered = foreignDriver->decodeRomSong(foreign, static_cast<int>(index), discoveryOpts);
          check(discovered.ok(), std::string("and it decodes through the discovered header: ") +
                                     (discovered.ok() ? "ok" : discovered.error.detail));
          if (discovered.ok()) {
            check(!discovered.value.tracks.empty(),
                  "the discovered header's song has tracks");
            // THE SAME SONG, THE SAME MUSIC AS THE TABLE ROUTE. If the discovery had mis-laid a header the
            // note count would move, so this is the check that the generic path is not merely running.
            auto viaTable = forFf6->decodeRomSong(ff6Rom, 1, discoveryOpts);
            check(viaTable.ok(), "the same song decodes through the table route");
            if (viaTable.ok()) {
              std::size_t discoveredNotes = 0, tableNotes = 0;
              for (const auto& t : discovered.value.tracks) {
                discoveredNotes += t.events.size();
              }
              for (const auto& t : viaTable.value.tracks) {
                tableNotes += t.events.size();
              }
              check(discoveredNotes == tableNotes,
                    "and the discovered route finds the same event count (" +
                        std::to_string(discoveredNotes) + " vs " + std::to_string(tableNotes) + ")");
            }
          }
        }
      }
    }

    // Test Edgar & Sabin (index 6)
    const int edgarIndex = 6;
    const auto edgarRows = forFf6->mappingRows(ff6Rom, edgarIndex);
    check(edgarRows.size() == 6, "Edgar & Sabin has 6 mapping rows: " + std::to_string(edgarRows.size()));
    const std::vector<int> expectedEdgarRows = {32, 33, 34, 35, 36, 37};
    check(edgarRows == expectedEdgarRows, "Edgar & Sabin mapping rows match {32..37}");

    check(forFf6->nameForRow(ff6Rom, edgarIndex, 32) == "trumpet", "row 32 is trumpet");
    check(forFf6->nameForRow(ff6Rom, edgarIndex, 33) == "strings", "row 33 is strings");
    check(forFf6->nameForRow(ff6Rom, edgarIndex, 34) == "horn", "row 34 is horn");
    check(forFf6->nameForRow(ff6Rom, edgarIndex, 35) == "crash", "row 35 is crash");
    check(forFf6->nameForRow(ff6Rom, edgarIndex, 36) == "timpani", "row 36 is timpani");
    check(forFf6->nameForRow(ff6Rom, edgarIndex, 37) == "trombone", "row 37 is trombone");

    // Test decode with replaceSoundbank = true: ProgramChange must retain FF6 sample IDs (32..37)
    // even if instrumentMapping has remapped them to FF7 programs
    codec::snes::SnesImportOptions replaceOpts;
    replaceOpts.replaceSoundbank = true;
    replaceOpts.instrumentMapping.push_back({32, 28}); // Map trumpet to FF7 program 28
    replaceOpts.instrumentMapping.push_back({33, 40}); // Map strings to FF7 program 40
    auto decReplace = forFf6->decodeRomSong(ff6Rom, edgarIndex, replaceOpts);
    check(decReplace.ok(), "decode Edgar & Sabin with replaceSoundbank = true succeeded");
    if (decReplace.ok()) {
      int trk0Prog = -1;
      for (const auto& e : decReplace.value.tracks[0].events) {
        if (e.opcode == 0xA1 && e.category == codec::akao::Category::Control) {
          trk0Prog = e.operand;
          break;
        }
      }
      check(trk0Prog == 32,
            "in replaceSoundbank mode, track 0 retains FF6 sample id 32 (got " +
                std::to_string(trk0Prog) + ")");
    }

    // Test decode with replaceSoundbank = false: ProgramChange must use instrumentMapping
    codec::snes::SnesImportOptions mapOpts;
    mapOpts.replaceSoundbank = false;
    mapOpts.instrumentMapping.push_back({32, 28});
    auto decMap = forFf6->decodeRomSong(ff6Rom, edgarIndex, mapOpts);
    check(decMap.ok(), "decode Edgar & Sabin with replaceSoundbank = false succeeded");
    if (decMap.ok()) {
      int trk0Prog = -1;
      for (const auto& e : decMap.value.tracks[0].events) {
        if (e.opcode == 0xA1 && e.category == codec::akao::Category::Control) {
          trk0Prog = e.operand;
          break;
        }
      }
      check(trk0Prog == 28,
            "in mapping mode, track 0 uses mapped FF7 program 28 (got " +
                std::to_string(trk0Prog) + ")");
    }
  }

  std::printf("\nchecks: %d passed, %d failed\n", checks - failures, failures);
  return failures == 0 ? 0 : 1;
}
