// Akao Sequencer - RADICAL DREAMERS headerless-ROM test (docs/137).
//
// TWO KINDS OF SECTION, on purpose:
//   * FIXTURE-FREE pins the cartridge's STRUCTURE from the generated header: the song table's address and
//     entry width, the record arithmetic, the fixture ordering, the SFX bank geometry, the fingerprint
//     sizes. Those run on any machine, with no ROM and no snapshots.
//   * FIXTURE-GATED sections need `RDSNES/` (gitignored) and say SKIP by returning 3 when it is absent:
//     the live probe, the 24-row song list with the first/last titles, all 24 game-table pointers, the
//     24/24 snapshot match, the synthesised-`.spc` round trip through the BSGAME decoder, and the SFX rows.
#include <algorithm>
#include <array>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

#include "akseq/codec/snes/akao_snes_rd_rom.h"
#include "akseq/codec/snes/ff6_spc_encode.h"
#include "akseq/play/akao_bank.h"

namespace {

int gChecks = 0;
int gFailures = 0;

void Check(bool ok, const std::string& what) {
  ++gChecks;
  if (!ok) {
    ++gFailures;
    std::printf("  FAIL  %s\n", what.c_str());
  }
}

std::vector<std::uint8_t> readFile(const std::filesystem::path& path) {
  std::ifstream in(path, std::ios::binary);
  if (!in) return {};
  return std::vector<std::uint8_t>((std::istreambuf_iterator<char>(in)),
                                   std::istreambuf_iterator<char>());
}

std::uint16_t u16(const std::vector<std::uint8_t>& bytes, std::size_t at) {
  return static_cast<std::uint16_t>(bytes[at] | (static_cast<std::uint16_t>(bytes[at + 1]) << 8));
}

std::string hexValue(std::uint32_t value, int digits) {
  char buffer[16];
  std::snprintf(buffer, sizeof buffer, "0x%0*X", digits, static_cast<unsigned>(value));
  return std::string(buffer);
}

// The fixture ROM's file name. The header test must not depend on the module's own idea of the name, so it
// is written here once; if the fixture is missing the sections SKIP rather than fail.
constexpr char kRomFile[] = "BS Radical Dreamers - Le Tresor Interdit (Japan) [T-En by Demiforce v1.4] [n].sfc";

// --- fixture-free: the generated table's own structure ------------------------------------------

void structuralPins() {
  std::printf("rd_rom: structural pins (fixture-free)\n");
  using namespace akseq::codec::snes;

  Check(kRdRomFileBytes == 0x200000u, "the measured cartridge is 2 MiB");
  Check(std::string(kRdRomSha256).size() == 64, "the generated header carries a sha256 of the ROM");
  Check(kRdRomDriverRomBase == 0x0D0BFCu, "driver ROM base is 0x0D0BFC (ARAM $0200)");
  Check(kRdRomDriverAramBase == 0x0200, "driver ARAM base is $0200");
  Check(kRdRomVcmdLengthsAram == 0x1864, "the command-length table sits at ARAM $1864");
  Check(kRdRomNoteLadderAram == 0x203B, "the note ladder sits at ARAM $203B");
  Check(kRdRomPitchTableAram == 0x1FF5, "the pitch table sits at ARAM $1FF5");
  Check(kRdRomVcmdLengths.size() == 60, "60 command lengths for $C4..$FF");
  Check(kRdRomNoteLadder.size() == 14 && kRdRomNoteLadder[0] == 0xC0, "14-byte note ladder, first entry $C0");
  Check(kRdRomPitchTable.size() == 12 && kRdRomPitchTable[11] == 0x1000, "12-word pitch table ending at $1000");
  Check(kRdRomFirstCommand == 0xC4, "the first command opcode is $C4");
  Check(kRdRomEndOpcodes.size() == 6, "six End opcodes ($EB, $EC-$EF, $FF)");

  Check(kRdRomSongTableRom == 0x0D4208u, "the game song table is at ROM 0x0D4208");
  Check(kRdRomSongCount == 24, "24 songs");
  Check(kRdRomSongTableEntryBytes == 3, "each song-table entry is 3 bytes (u16 offset, bank)");
  Check(kRdRomSongTable.size() == 24 * 3, "the generated table bytes are 24 x 3");
  Check(kRdRomSongTableBank == 0xCF, "the song table names bank $CF");
  Check(kRdRomSongBankRomBase == 0x0F0000u, "bank $CF maps to file offset 0x0F0000");
  Check(kRdRomSongsBlockRom == 0x0FB192u, "the 24 records are one contiguous block from 0x0FB192");
  Check(kRdRomSongRecordHeaderBytes == 0x24, "a record header is 0x24 bytes");
  Check(kRdRomSongRecordLengthBytes == 2, "a record starts with a u16 length word");

  Check(kRdRomSfxLengthRom == 0x0D348Bu, "the resident SFX bank's length word is at ROM 0x0D348B");
  Check(kRdRomSfxBankRom == 0x0D348Du, "the resident SFX bank payload is at ROM 0x0D348D");
  Check(kRdRomSfxBankAram == 0x3300, "the SFX bank is loaded to ARAM $3300");
  Check(kRdRomSfxBankBytes == 0x0C00u, "the SFX bank is 0xC00 bytes");
  Check(kRdRomSfxTableAram == 0x3304, "the SFX pointer table starts at ARAM $3304");
  Check(kRdRomSfxTableRom == 0x0D3491u, "the SFX pointer table is at ROM 0x0D3491 (bank + 4)");
  Check(kRdRomSfxSlots == 112, "the SFX table holds 112 u16 slots");
  Check(kRdRomSfxListedRows == 109, "109 slots are populated");
  Check(kRdRomSfxVerifiedRows == kRdRomSfxListedRows, "every populated SFX stream walks to an End opcode");
  Check(kRdRomSfxFirstId == 0 && kRdRomSfxLastId == 111, "the populated slots span 0..111");
  Check(kRdRomSfxRomAramDelta == 0x0D018Du, "SFX ROM = ARAM + 0x0D018D");

  // THE FIXTURE ORDER: first row is song 01, last is song 24, and recordIndex 0 is "Huh" (record 24).
  Check(kRdRomSongs.front().fixtureNumber == 1, "the list starts at fixture number 1");
  Check(std::string(kRdRomSongs.front().title) == "01 Summer Day", "first title is 01 Summer Day");
  Check(kRdRomSongs.front().recordIndex == 1, "song 01 is game song id 1");
  Check(kRdRomSongs.back().fixtureNumber == 24, "the list ends at fixture number 24");
  Check(std::string(kRdRomSongs.back().title) == "24 Huh", "last title is 24 Huh");
  Check(kRdRomSongs.back().recordIndex == 0, "song 24 is game song id 0 (the table's first record)");

  // RECORD ARITHMETIC, restated so a moved number is caught here rather than by a decode that looks fine.
  std::array<bool, 24> seenRecord{};
  for (const akseq::codec::snes::RdRomGeneratedSong& song : kRdRomSongs) {
    const std::string tag = "song " + std::to_string(song.fixtureNumber);
    Check(song.fixtureNumber >= 1 && song.fixtureNumber <= 24, tag + ": fixture number in 1..24");
    Check(song.recordIndex >= 0 && song.recordIndex < 24, tag + ": game song id in 0..23");
    if (song.recordIndex >= 0 && song.recordIndex < 24) seenRecord[static_cast<std::size_t>(song.recordIndex)] = true;
    Check(!song.title.empty(), tag + ": a title");
    Check(std::string(song.titleSource).find("fixture") != std::string::npos, tag + ": title provenance names the fixtures");
    Check(std::string(song.matchedFixtureSha256).size() == 64, tag + ": the matched snapshot's sha256");
    Check(song.headerRom == song.recordRom + kRdRomSongRecordLengthBytes, tag + ": the header follows the length word");
    Check(song.regionRom == song.headerRom + kRdRomSongRecordHeaderBytes, tag + ": the region follows the 0x24-byte header");
    Check(song.regionRom == kRdRomSongBankRomBase + song.romBase, tag + ": region = bank $CF + romBase");
    Check(song.span == static_cast<std::uint32_t>(song.endAddr) - song.romBase, tag + ": span = endAddr - romBase");
    Check(song.regionRom + song.span <= kRdRomSongBankRomBase + 0x10000u, tag + ": the region stays inside bank $CF");
    Check(song.recordRom >= kRdRomSongsBlockRom && song.recordRom < 0x100000u, tag + ": the record is inside the block");
    Check(song.trackPointers[0] == song.romBase, tag + ": the first track pointer is the region base");
    bool pointersInRegion = true;
    for (const std::uint16_t pointer : song.trackPointers) {
      if (pointer < song.romBase || pointer > song.endAddr) pointersInRegion = false;
    }
    Check(pointersInRegion, tag + ": every track pointer is inside the record's own region");
    // The generated 24 x 3 table and the generated per-song rows must agree with each other.
    const std::size_t entry = static_cast<std::size_t>(song.recordIndex) * kRdRomSongTableEntryBytes;
    Check(kRdRomSongTable[entry] == static_cast<std::uint8_t>(song.recordRom - kRdRomSongBankRomBase),
          tag + ": table offset low byte agrees with the record");
    Check(kRdRomSongTable[entry + 1] == static_cast<std::uint8_t>((song.recordRom - kRdRomSongBankRomBase) >> 8),
          tag + ": table offset high byte agrees with the record");
    Check(kRdRomSongTable[entry + 2] == kRdRomSongTableBank, tag + ": table bank byte is $CF");
  }
  const bool permutation = std::all_of(seenRecord.begin(), seenRecord.end(), [](bool seen) { return seen; });
  Check(permutation, "the 24 rows cover every game song id exactly once");

  // THE RESIDENT BLOCKS the synthesised image carries.
  Check(kRdRomResidentBlocks.size() == 3, "three resident blocks (SFX bank, BRR samples, DIR prefix)");
  bool blocksFit = true;
  bool dirBlockSeen = false;
  bool sampleBlockSeen = false;
  for (const akseq::codec::snes::RdRomRomBlock& block : kRdRomResidentBlocks) {
    if (block.rom + block.bytes > kRdRomFileBytes) blocksFit = false;
    if (static_cast<std::uint32_t>(block.aram) + block.bytes > 0x10000u) blocksFit = false;
    if (block.aram == 0x2200) dirBlockSeen = true;
    if (block.aram == 0x3F00) sampleBlockSeen = true;
  }
  Check(blocksFit, "every resident block fits in the ROM and in ARAM");
  Check(dirBlockSeen, "the static DIR prefix is one of the resident blocks (ARAM $2200)");
  Check(sampleBlockSeen, "the seven resident BRR samples are one of the resident blocks (ARAM $3F00)");
  Check(!kRdRomDspConstants.empty(), "the measured S-DSP boot profile is not empty");
  bool dirIs0x22 = false;
  for (const akseq::codec::snes::RdRomDspConstant& constant : kRdRomDspConstants) {
    if (constant.reg == 0x5D && constant.value == 0x22) dirIs0x22 = true;
  }
  Check(dirIs0x22, "the measured S-DSP profile sets DIR ($5D) = $22");

  // THE .spc HEADER PREFIX the synthesis copies: the signature block both paths share.
  Check(std::memcmp(kRdRomSpcHeaderPrefix.data(), "SNES-SPC700 Sound File Data", 23) == 0,
        "the .spc header prefix carries the SPC signature");
}

// --- fixture-free: a non-RD image is refused BY REASON -------------------------------------------

void nonRdImagesRefused() {
  std::printf("rd_rom: refusing non-RD images (fixture-free)\n");
  using namespace akseq::codec::snes;

  const RdRomProbe empty = probeRdRom({});
  Check(!empty.isRdRom && !empty.reason.empty(), "an empty image is refused with a reason");

  const std::vector<std::uint8_t> small(0x100000, 0);
  const RdRomProbe smallProbe = probeRdRom(small);
  Check(!smallProbe.isRdRom, "a 1 MiB image is refused");
  Check(smallProbe.reason.find("bytes") != std::string::npos, "the refusal names the size");

  const std::vector<std::uint8_t> blank(0x200000, 0);
  const RdRomProbe blankProbe = probeRdRom(blank);
  Check(!blankProbe.isRdRom, "a 2 MiB image of zeros is refused");
  Check(blankProbe.reason.find("0 times") != std::string::npos,
        "the refusal names the missing driver fingerprint");
  Check(rdSongsForImage(blank).empty(), "a refused image offers no songs");
  Check(listRdSoundEffects(blank).empty(), "a refused image offers no sound effects");
  Check(!buildRdSpcFromRom(blank, 0, nullptr).ok(), "a refused image cannot synthesise a snapshot");
}

// --- fixture-gated ------------------------------------------------------------------------------

// Fills `rows` with every `.spc` under `dir`, sorted by name (so 01..24).
std::vector<std::filesystem::path> listSnapshots(const std::filesystem::path& dir) {
  std::vector<std::filesystem::path> files;
  std::error_code ec;
  for (const auto& entry : std::filesystem::directory_iterator(dir, ec)) {
    if (!entry.is_regular_file(ec)) continue;
    if (entry.path().extension() == ".spc") files.push_back(entry.path());
  }
  std::sort(files.begin(), files.end());
  return files;
}

// The record id of a row by title, so the "longest record" pin below does not hard-code a number that a
// future regeneration could legitimately change order on.
int recordsIndexForTitle(const std::vector<akseq::codec::snes::RdRomSong>& songs, const std::string& title) {
  for (const akseq::codec::snes::RdRomSong& song : songs) {
    if (song.title == title) return song.recordIndex;
  }
  return songs.empty() ? 0 : songs.front().recordIndex;
}

int fixtureSections(const std::filesystem::path& dir) {
  using namespace akseq::codec::snes;
  const std::vector<std::uint8_t> rom = readFile(dir / kRomFile);
  if (rom.empty()) {
    std::printf("rd_rom: SKIP (RDSNES fixture ROM not found under %s)\n", dir.string().c_str());
    return 3;
  }

  // ---- the probe: identity by the driver and the song table, never by a header --------------------
  std::printf("rd_rom: probe (fixture)\n");
  const RdRomProbe probe = probeRdRom(rom);
  Check(probe.isRdRom, "the headerless image is identified as RD (driver fingerprint + song table)");
  if (!probe.isRdRom) {
    std::printf("  probe reason: %s\n", probe.reason.c_str());
    return 1;
  }
  Check(probe.driverRomBase == kRdRomDriverRomBase, "the driver base is the measured 0x0D0BFC");
  Check(probe.songTableRom == kRdRomSongTableRom, "the song table is at the measured 0x0D4208");
  Check(probe.songsBlockRom == kRdRomSongsBlockRom, "the record block starts at the measured 0x0FB192");
  Check(probe.songCount == kRdRomSongCount, "all 24 song ids resolve");
  Check(probe.title.find("RADICAL DREAMERS") != std::string::npos,
        "the image's internal title is read as a FACT (never as the probe's test)");

  // ---- the music list ----------------------------------------------------------------------------
  std::printf("rd_rom: music list (fixture)\n");
  const std::vector<RdRomSong> songs = rdSongsForImage(rom);
  Check(songs.size() == kRdRomSongCount, "24 songs are listed");
  Check(!songs.empty() && songs.front().title == "01 Summer Day", "first row is 01 Summer Day");
  Check(!songs.empty() && songs.back().title == "24 Huh", "last row is 24 Huh");
  Check(!songs.empty() && songs.front().recordIndex == 1, "song 01 carries game song id 1");
  Check(!songs.empty() && songs.back().recordIndex == 0, "song 24 carries game song id 0");
  bool allVerified = true;
  bool allPointersResolve = true;
  bool tableMatchesGenerated = true;
  for (const RdRomSong& song : songs) {
    if (!song.verified) {
      allVerified = false;
      std::printf("  unverified row %s: %s\n", song.title.c_str(), song.caveat.c_str());
    }
    // THE GAME'S OWN TABLE, read here independently of the module: id*3 -> (offset, bank) -> record.
    const std::size_t entry = probe.songTableRom + static_cast<std::size_t>(song.recordIndex) * 3;
    if (entry + 3 > rom.size() || rom[entry + 2] != kRdRomSongTableBank) {
      allPointersResolve = false;
      continue;
    }
    const std::uint32_t target = kRdRomSongBankRomBase + u16(rom, entry);
    if (target != song.recordRom) {
      allPointersResolve = false;
      continue;
    }
    if (u16(rom, song.recordRom) != 0x24 + song.span) tableMatchesGenerated = false;
  }
  Check(allVerified, "every listed song is verified against the image");
  Check(allPointersResolve, "all 24 game-table pointers resolve to the record the list reports");
  Check(tableMatchesGenerated, "every record's length word is 0x24 + the listed span");
  RdRomSong first;
  RdRomSong outOfRange;
  Check(rdRomSongAt(rom, 0, &first) && first.title == "01 Summer Day", "rdRomSongAt(0) is song 01");
  Check(!rdRomSongAt(rom, songs.size(), &outOfRange), "rdRomSongAt past the end is refused");

  // ---- 24/24: each snapshot reproduces one record, and the driver window matches the cartridge -----
  std::printf("rd_rom: snapshot match (fixture)\n");
  const std::vector<std::filesystem::path> snapshots = listSnapshots(dir);
  Check(snapshots.size() == 24, "24 .spc snapshots are present");
  int matchedRecords = 0;
  int driverMatches = 0;
  for (const std::filesystem::path& path : snapshots) {
    const std::vector<std::uint8_t> spc = readFile(path);
    if (spc.size() < 0x10180) continue;
    const std::span<const std::uint8_t> aram(spc.data() + 0x100, 0x10000);
    const std::uint16_t romBase = static_cast<std::uint16_t>(aram[0x2400] | (aram[0x2401] << 8));
    const RdRomSong* match = nullptr;
    for (const RdRomSong& song : songs) {
      if (song.romBase == romBase) match = &song;
    }
    if (match == nullptr) {
      Check(false, path.filename().string() + ": its ARAM $2400 header matches no ROM record");
      continue;
    }
    ++matchedRecords;
    Check(std::memcmp(aram.data() + 0x2400, rom.data() + match->headerRom, 0x24) == 0,
          path.filename().string() + ": ARAM $2400 is the ROM record's header");
    Check(match->regionRom + match->span <= rom.size() &&
              std::memcmp(aram.data() + 0x2424, rom.data() + match->regionRom, match->span) == 0,
          path.filename().string() + ": ARAM $2424 is the ROM record's track region");
    // THE DRIVER WINDOW: the boot half of the driver image is byte-identical to the cartridge in every
    // snapshot (the rest is runtime-patched state, which the synthesis takes from the ROM).
    // ARAM - is the boot half of the driver image: byte-identical to the cartridge in every
    // snapshot. Above it the snapshots hold runtime-patched code and data, which is why the synthesis takes
    // those bytes from the ROM rather than from a capture.
    if (std::memcmp(aram.data() + 0x200, rom.data() + probe.driverRomBase, 0x1100) == 0) ++driverMatches;
  }
  Check(matchedRecords == 24, "24/24 snapshots reproduce a ROM record exactly");
  Check(driverMatches == 24, "24/24 snapshots carry the cartridge's driver image at ARAM $0200");
  std::printf("  matched %d/24 records, %d/24 driver windows\n", matchedRecords, driverMatches);

  // ---- the synthesised .spc, decoded through the SAME BSGAME walk the snapshot route uses -----------
  std::printf("rd_rom: synthesised .spc round trip (fixture)\n");
  // Song 01, the last row (24 Huh) and the longest record (15 Ending) are the pins: first, last, largest.
  const std::array<int, 3> pins = {songs.front().recordIndex, songs.back().recordIndex,
                                   recordsIndexForTitle(songs, "15 Ending ~ Le Tresor Interdit")};
  int decodedPins = 0;
  for (const int recordIndex : pins) {
    std::string detail;
    const auto spc = buildRdSpcFromRom(rom, recordIndex, &detail);
    Check(spc.ok(), "buildRdSpcFromRom(song id " + std::to_string(recordIndex) + ")");
    if (!spc.ok()) {
      std::printf("  error: %s\n", spc.error.detail.c_str());
      continue;
    }
    Check(spc.value.size() == 0x10180, "the snapshot is the complete 65,920-byte .spc");
    Check(std::memcmp(spc.value.data(), "SNES-SPC700 Sound File Data", 26) == 0, "the .spc signature is real");
    Check(u16(spc.value, 0x24) == 0, "PC = 0 is the synthesised-image provenance marker");
    Check(spc.value[0x10100 + 0x5D] == 0x22, "DSP DIR is $22");
    Check(detail.find("per-song sample packets are NOT reconstructed") != std::string::npos,
          "the detail string states the sample limitation");
    // The record and the driver really are where the synthesis says.
    const RdRomSong* row = nullptr;
    for (const RdRomSong& song : songs) {
      if (song.recordIndex == recordIndex) row = &song;
    }
    if (row == nullptr) continue;
    const std::span<const std::uint8_t> synth(spc.value.data() + 0x100, 0x10000);
    Check(std::memcmp(synth.data() + 0x2400, rom.data() + row->headerRom, 0x24) == 0,
          "the synthesised ARAM carries the ROM header at $2400");
    Check(std::memcmp(synth.data() + 0x200, rom.data() + probe.driverRomBase, 0x1FC0) == 0,
          "the synthesised ARAM carries the ROM driver image at $0200");
    // DECODE BOTH: the synthesised image and the fixture snapshot of the same song, with the same walk.
    const auto fromSynth = decodeFf6AramSong(synth);
    Check(fromSynth.ok(), "the synthesised image decodes");
    if (!fromSynth.ok()) {
      std::printf("  decode error: %s\n", fromSynth.error.detail.c_str());
      continue;
    }
    Check(fromSynth.value.variant == Ff6Variant::BsGame, "the decoder identifies the image as BSGAME");
    const std::filesystem::path* fixturePath = nullptr;
    for (const std::filesystem::path& path : snapshots) {
      const std::vector<std::uint8_t> spcFixtures = readFile(path);
      if (spcFixtures.size() < 0x10180) continue;
      if (static_cast<std::uint16_t>(spcFixtures[0x100 + 0x2400] | (spcFixtures[0x100 + 0x2401] << 8)) == row->romBase) {
        fixturePath = &path;
      }
    }
    if (fixturePath == nullptr) {
      Check(false, "the fixture snapshot for this song was not found");
      continue;
    }
    const std::vector<std::uint8_t> fixture = readFile(*fixturePath);
    const std::span<const std::uint8_t> fixtureAram(fixture.data() + 0x100, 0x10000);
    const auto fromFixture = decodeFf6AramSong(fixtureAram);
    Check(fromFixture.ok(), "the fixture snapshot decodes");
    if (!fromFixture.ok()) continue;
    ++decodedPins;
    Check(fromSynth.value.tracks.size() == fromFixture.value.tracks.size(),
          "synthesised and fixture agree on the track count");
    Check(fromSynth.value.noteCount == fromFixture.value.noteCount,
          "synthesised and fixture agree on the note count");
    Check(fromSynth.value.restCount == fromFixture.value.restCount, "synthesised and fixture agree on rests");
    Check(fromSynth.value.tieCount == fromFixture.value.tieCount, "synthesised and fixture agree on ties");
    // THE SHELL'S BANK ROUTE: buildSnesSpcSlotBankForImport over the synthesised image. The only sample
    // data a ROM-only synthesis carries is the seven resident BRR samples reached by DIR slots 0-6, so the
    // bank must cover exactly those; if it cannot, the shell has to say "no ROM samples" rather than
    // silently falling back to the FF7 bank.
    std::string bankDetail;
    const auto bank = akseq::play::buildSnesSpcSlotBankForImport(spc.value, &bankDetail);
    Check(bank != nullptr, "the synthesised image builds a slot bank");
    if (bank != nullptr) {
      Check(bank->articulations.size() >= 7, "the bank carries the seven resident DIR slots 0-6");
      bool programIsSlot = bank->programMap.size() >= 7;
      for (std::size_t slot = 0; programIsSlot && slot < 7; ++slot) {
        if (bank->programMap[slot] != static_cast<std::int32_t>(slot)) programIsSlot = false;
      }
      Check(programIsSlot, "the bank's program map keys PROGRAM == SLOT for the resident slots");
      std::printf("  bank: %zu articulation(s), %zu program-map entries; %s\n", bank->articulations.size(),
                  bank->programMap.size(), bankDetail.c_str());
    }
    // AND THE CONVERTER ROUTE, which is what the shell's export consumes.
    const auto sequence = decodeRdRomSongToFf7(rom, recordIndex);
    Check(sequence.ok(), "decodeRdRomSongToFf7");
    if (sequence.ok()) Check(!sequence.value.tracks.empty(), "the converted sequence has tracks");
    std::printf("  song id %2d: %s -> %zu tracks, %zu notes (fixture agrees)\n", recordIndex,
                row->title.c_str(), fromSynth.value.tracks.size(), fromSynth.value.noteCount);
  }
  Check(decodedPins == 3, "three songs round-tripped through the decoder");

  // ---- the sound effects -------------------------------------------------------------------------
  std::printf("rd_rom: sound effects (fixture)\n");
  const std::vector<SnesImportSong> effects = listRdSoundEffects(rom);
  Check(effects.size() == kRdRomSfxListedRows, "109 populated SFX slots are listed");
  Check(!effects.empty() && effects.front().index == kRdRomSfxFirstId, "the first row is slot 0");
  Check(!effects.empty() && effects.front().title == "Sound Effect 00", "the first row is named positionally");
  Check(!effects.empty() && effects.back().index == kRdRomSfxLastId, "the last row is slot 111");
  Check(!effects.empty() && effects.back().title == "Sound Effect 6F", "the last row is Sound Effect 6F");
  bool streamsInBank = true;
  bool allWalk = true;
  for (const SnesImportSong& effect : effects) {
    if (!effect.verified) allWalk = false;
    if (effect.address < kRdRomSfxBankRom || effect.address >= kRdRomSfxBankRom + kRdRomSfxBankBytes) streamsInBank = false;
    if (effect.length == 0) streamsInBank = false;
  }
  Check(streamsInBank, "every effect's address is a real ROM offset inside the resident bank");
  Check(allWalk, "every listed effect walks to an End opcode");
  if (!effects.empty()) {
    // ONE PLAYABLE ENTRY: build its snapshot and decode it with the SAME BSGAME walk.
    std::string detail;
    const auto sfxSpc = buildRdSfxSpcFromRom(rom, effects.front().index, &detail);
    Check(sfxSpc.ok(), "buildRdSfxSpcFromRom(slot 0)");
    if (sfxSpc.ok()) {
      Check(sfxSpc.value.size() == 0x10180, "the effect snapshot is a complete .spc");
      Check(u16(sfxSpc.value, 0x24) == 0, "PC = 0 marks the effect snapshot as synthesised");
      const std::span<const std::uint8_t> synth(sfxSpc.value.data() + 0x100, 0x10000);
      const auto decoded = decodeFf6AramSong(synth);
      Check(decoded.ok(), "the effect snapshot decodes through the BSGAME decoder");
      if (decoded.ok()) {
        Check(!decoded.value.tracks.empty(), "the effect has at least one track");
        Check(decoded.value.noteCount >= 1, "the effect has at least one note");
        std::printf("  slot %d: %zu track(s), %zu note(s), %zu event(s)\n", effects.front().index,
                    decoded.value.tracks.size(), decoded.value.noteCount,
                    decoded.value.tracks.empty() ? 0 : decoded.value.tracks.front().events.size());
      }
      Check(detail.find("id-to-game mapping is NOT traced") != std::string::npos,
            "the detail string states the effect-id limitation");
    }
    const auto converted = decodeRdRomSoundEffect(rom, effects.front().index, {});
    Check(converted.ok(), "decodeRdRomSoundEffect(slot 0)");
    if (converted.ok()) Check(!converted.value.tracks.empty(), "the converted effect has tracks");
    // The rows are the driver's slots, not a dense numbering: an absent slot has no row and cannot be built.
    int absentSlot = -1;
    for (std::size_t slot = 0; slot < kRdRomSfxSlots; ++slot) {
      if (u16(rom, kRdRomSfxTableRom + 2 * slot) == 0) {
        absentSlot = static_cast<int>(slot);
        break;
      }
    }
    Check(absentSlot >= 0, "the bank has at least one absent slot (so the row numbering is testable)");
    if (absentSlot >= 0) {
      Check(!buildRdSfxSpcFromRom(rom, absentSlot, nullptr).ok(), "an absent slot cannot build a snapshot");
    }
  }
  Check(!buildRdSpcFromRom(rom, 24, nullptr).ok(), "a game song id past the table is refused");
  Check(!buildRdSfxSpcFromRom(rom, 112, nullptr).ok(), "an effect slot past 111 is refused");

  // ---- a non-RD cartridge is refused by name -----------------------------------------------------
  std::printf("rd_rom: non-RD cartridge refused (fixture)\n");
  const std::filesystem::path ff6 = dir.parent_path() / "FF6SNES" / "Final Fantasy VI (Japan).sfc";
  const std::vector<std::uint8_t> ff6Rom = readFile(ff6);
  if (ff6Rom.empty()) {
    std::printf("  (FF6SNES cartridge not present; the fixture-free refusal section covers this)\n");
  } else {
    const RdRomProbe ff6Probe = probeRdRom(ff6Rom);
    Check(!ff6Probe.isRdRom, "an FF6 cartridge is refused");
    Check(!ff6Probe.reason.empty(), "the refusal carries a reason");
    Check(rdSongsForImage(ff6Rom).empty(), "an FF6 cartridge offers no RD songs");
    Check(listRdSoundEffects(ff6Rom).empty(), "an FF6 cartridge offers no RD sound effects");
    std::printf("  FF6 refusal reason: %s\n", ff6Probe.reason.c_str());
  }

  std::printf("  ROM sha256 %s\n", kRdRomSha256);
  return 0;
}

}  // namespace

int main() {
  std::printf("rd_rom: RADICAL DREAMERS headerless-ROM test (docs/137)\n");
  structuralPins();
  nonRdImagesRefused();
  const char* dirText = AKSEQ_RD_DIR;
  if (dirText == nullptr || dirText[0] == '\0') {
    std::printf("rd_rom: SKIP (no AKSEQ_RD_DIR)\n");
    return 3;
  }
  const int skipped = fixtureSections(std::filesystem::path(dirText));
  if (skipped == 3) return 3;
  std::printf("rd_rom: %d checks, %d failure(s)\n", gChecks, gFailures);
  if (gFailures != 0 || skipped != 0) return 1;
  std::printf("rd_rom: PASS\n");
  return 0;
}
