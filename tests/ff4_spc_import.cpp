// Akao Sequencer -- AN INDIVIDUAL FF4 `.spc`: the song decodes, and the sample bank comes from the
// snapshot's OWN loaded-sample record table at ARAM $1F00 (docs/108).
//
// THE USER'S REQUEST, verbatim: "can we please start supporting individual SPC files PSF files? (without
// psflibs) ... individual SPCs and PSFs will only take the sample libraries from those files."
//
// Until this round the FF4 open path refused a lone `.spc` ("FF4 music opens from its ROM on this card; a
// single .spc has no song table, so the song cannot be identified yet"). The song DOES decode from the
// snapshot (`decodeSpcToFf7`); what was missing was a bank, because `buildFf4Bank` needs the cartridge's
// sample table. The driver keeps its loaded samples in ARAM: sixteen (start, loop) records at $1F00, which
// is what this test pins.
//
// WHAT EACH SECTION EARNS, and what it would do if the code were wrong:
//
//   [1] THE PRELUDE'S BANK. `buildFf4SpcBankForImport` must build a playable bank with articulations, real
//       sample bytes, and the identity program map `0x40+k -> row k`. If the record table were read at the
//       wrong address, or the DIR table were used instead (its seven resident boot samples are not the
//       song's instruments, docs/24 section 1.3), the count and the map would not match the measured table.
//   [2] THREE MORE SNAPSHOTS. Each must build, with rows the bank itself can address, looped + one-shot
//       equal to the articulation count, and the report line's own numbers equal to the rows'. A bank that
//       silently dropped a record, or reported a count it did not build, fails here.
//   [3] THE PROGRAM NUMBERS THE DECODER ACTUALLY EMITS. `decodeSpcToFf7` with `replaceSoundbank = true`
//       and an EMPTY `songSampleIds` emits the raw `0xDB` operand (the record index + 0x40, because a
//       snapshot carries no sample manifest), so every `ProgramChange` operand must resolve through the
//       bank's `programMap`. Printed is the program set and the row each program reaches.
//   [4] THE RECORD ORDER, AGAINST THE CARTRIDGE. Docs/24 section 4.0 measured The Prelude's record table as
//       samples 4, 1, 7 and its ROM sample manifest as 4, 1, 7 -- so record order IS program-slot order for
//       the programs the song uses. This section proves it by searching the cartridge's BRR table for each
//       record's bytes. If the cartridge fixture is absent, the test says the order evidence is PARTIAL and
//       asserts only that the mapped records cover every `0xDB` slot the sequence uses; it never claims an
//       order it did not measure.
//   [5] REFUSALS. A snapshot whose $1F00 page is zeroed, or whose record table starts with the terminator,
//       must return null with a detail line and no crash. A truncated file must be refused by the snapshot
//       parser, not read as ARAM.
//
// FIXTURES. The fixture directory comes from CMake (`AKSEQ_FF4_DIR`). If it is absent or holds no `.spc`
// file the test prints "SKIP: ..." and returns 3, which CTest reports as SKIPPED -- never a pass.
#include "akseq/codec/akao/akao_seq.h"
#include "akseq/codec/snes/akao_snes_v1.h"
#include "akseq/codec/snes/akao_snes_v3.h"  // probeSd2Spc/probeFf5Spc: the dispatch gates section [6] pins
#include "akseq/codec/snes/snes_spc.h"
#include "akseq/play/akao_bank.h"
#include "akseq/play/player.h"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace akao = akseq::codec::akao;
namespace snes = akseq::codec::snes;
namespace play = akseq::play;

#ifndef AKSEQ_FF4_DIR
#define AKSEQ_FF4_DIR "FF4SNES"
#endif
constexpr const char* kFf4Dir = AKSEQ_FF4_DIR;

namespace {

int g_passed = 0;
int g_failed = 0;

void check(bool ok, const std::string& what) {
  if (ok) {
    ++g_passed;
    std::printf("PASS  %s\n", what.c_str());
    return;
  }
  ++g_failed;
  std::printf("FAIL  %s\n", what.c_str());
}

std::vector<std::uint8_t> readAll(const std::string& path) {
  std::ifstream in(path, std::ios::binary);
  return std::vector<std::uint8_t>(std::istreambuf_iterator<char>(in),
                                   std::istreambuf_iterator<char>());
}

bool fileExists(const std::string& path) {
  std::ifstream probe(path, std::ios::binary);
  return static_cast<bool>(probe);
}

std::vector<std::string> listSnapshots(const std::string& dir) {
  std::vector<std::string> files;
  std::error_code error;
  for (const auto& entry : std::filesystem::directory_iterator(dir, error)) {
    if (error) break;
    if (!entry.is_regular_file(error)) {
      error.clear();
      continue;
    }
    if (entry.path().extension() == ".spc") files.push_back(entry.path().string());
  }
  std::sort(files.begin(), files.end());
  return files;
}

std::string findSnapshot(const std::vector<std::string>& files, const std::string& name) {
  for (const std::string& file : files) {
    if (std::filesystem::path(file).filename().string() == name) return file;
  }
  return {};
}

// The cartridge fixture can sit at the fixture root (the tree's layout) or below it; the direct path is
// tried first so the common case costs no directory walk.
std::string findFf4Rom(const std::string& dir) {
  const std::string direct = (std::filesystem::path(dir) / "Final Fantasy IV (Japan).sfc").string();
  if (fileExists(direct)) return direct;
  std::error_code error;
  for (std::filesystem::recursive_directory_iterator it(dir, error), end; it != end; it.increment(error)) {
    if (error) break;
    if (!it->is_regular_file(error)) {
      error.clear();
      continue;
    }
    if (it->path().extension() == ".sfc") return it->path().string();
  }
  return {};
}

// --- the snapshot's own record table, read independently of the implementation under test ------------
//
// 16 four-byte records at ARAM $1F00 (u16 LE start, u16 LE loop), the list ended by a start of 0xFFFF.
// This is the documented layout of docs/24 section 4.0; the test reads it so the expectations below do
// not come from the function being tested.
struct Ff4Record {
  std::uint16_t start = 0;
  std::uint16_t loop = 0;
};

std::vector<Ff4Record> readRecordTable(const std::vector<std::uint8_t>& spc) {
  std::vector<Ff4Record> records;
  const std::size_t aramOffset = snes::kSpcAramOffset;
  if (spc.size() < aramOffset + snes::kSpcAramSize) return records;
  const std::uint8_t* aram = spc.data() + aramOffset;
  for (std::size_t k = 0; k < 16u; ++k) {
    const std::size_t at = 0x1F00u + k * 4u;
    const std::uint16_t start =
        static_cast<std::uint16_t>(aram[at] | (static_cast<std::uint16_t>(aram[at + 1u]) << 8));
    const std::uint16_t loop =
        static_cast<std::uint16_t>(aram[at + 2u] | (static_cast<std::uint16_t>(aram[at + 3u]) << 8));
    if (start == 0xFFFFu) break;
    records.push_back(Ff4Record{start, loop});
  }
  return records;
}

// THE BRR STREAM'S OWN BYTE EXTENT, walked from `start` to the END-flagged block. The bank's
// `sourceBrrBytes` must be this number: it is what the cross-SNES export copies verbatim.
std::size_t brrStreamBytes(const std::uint8_t* aram, std::size_t start) {
  std::size_t length = 0;
  for (std::size_t at = start; at + 9u <= snes::kSpcAramSize; at += 9u) {
    length += 9u;
    if ((aram[at] & 1u) != 0u) break;
  }
  return length;
}

// --- the cartridge side: docs/24 section 4.0's sample table, read structurally ------------------------
//
// The sound header at ROM 0x024000 holds 24-bit bank-relative pointers to three per-sample tables; the
// BRR-pointer table (base + 3) gives each sample's payload, the loop table (base + 9) its loop byte
// offset. `addPtrOffset` is the VGMTrans bank fixup docs/24 names, transcribed here so the test reads the
// cartridge the documented way instead of borrowing the untested builder's own copy.
std::uint32_t readLe16(const std::vector<std::uint8_t>& rom, std::size_t at) {
  return static_cast<std::uint32_t>(rom[at]) | (static_cast<std::uint32_t>(rom[at + 1u]) << 8);
}

std::uint32_t readLe24(const std::vector<std::uint8_t>& rom, std::size_t at) {
  return static_cast<std::uint32_t>(rom[at]) | (static_cast<std::uint32_t>(rom[at + 1u]) << 8) |
         (static_cast<std::uint32_t>(rom[at + 2u]) << 16);
}

std::uint32_t addPtrOffset(std::uint32_t value) {
  const std::uint32_t low = value & 0xFFu;
  std::uint32_t midHigh = (value >> 8) & 0xFFFFu;
  if (midHigh < 0x0040u) {
    midHigh += 0x04C0u;
  } else if (midHigh < 0x00C0u) {
    midHigh += 0x0540u;
  } else if (midHigh < 0x0140u) {
    midHigh += 0x05C0u;
  } else if (midHigh < 0x01C0u) {
    midHigh += 0x0640u;
  } else {
    midHigh += 0x06C0u;
  }
  midHigh &= 0xFFFFu;
  const std::uint32_t full = (midHigh << 8) | low;
  const std::uint32_t bank = (full >> 16) & 0xFFu;
  const std::uint32_t address = full & 0xFFFFu;
  return bank * 0x8000u + (address - 0x8000u);
}

struct RomSample {
  std::vector<std::uint8_t> payload;  // the BRR blocks only (the u16 length delimiter excluded)
  std::uint16_t loopByte = 0;         // the loop table's byte offset into the payload
};

struct Ff4RomTables {
  bool ok = false;
  std::vector<RomSample> samples;  // 1-based sample ids; entry 0 unused
  std::uint32_t catalog = 0;       // 24-bit song-pointer table, resolved
  std::uint32_t manifestTable = 0; // 32 bytes per song, 16 u16 sample ids
};

Ff4RomTables readFf4RomTables(const std::vector<std::uint8_t>& rom) {
  Ff4RomTables tables;
  constexpr std::uint32_t kSoundBase = 0x024000u;
  if (rom.size() < kSoundBase + 0x1000u) return tables;
  const std::uint32_t brrTable = addPtrOffset(readLe24(rom, kSoundBase + 3u));
  const std::uint32_t loopTable = addPtrOffset(readLe24(rom, kSoundBase + 9u));
  tables.catalog = addPtrOffset(readLe24(rom, kSoundBase + 0u));
  tables.manifestTable = addPtrOffset(readLe24(rom, kSoundBase + 6u));
  if (brrTable + 23u * 3u > rom.size() || loopTable + 23u * 4u > rom.size() ||
      tables.catalog + 70u * 3u > rom.size() || tables.manifestTable + 70u * 32u > rom.size()) {
    return tables;
  }
  tables.samples.resize(23);
  for (std::size_t id = 1; id <= 22; ++id) {
    const std::uint32_t raw = readLe24(rom, brrTable + id * 3u);
    if (raw == 0) continue;
    const std::uint32_t at = addPtrOffset(raw);
    if (at + 2u > rom.size()) return Ff4RomTables{};
    const std::size_t length = readLe16(rom, at);
    if (length < 9u || at + 2u + length > rom.size()) return Ff4RomTables{};
    tables.samples[id].payload.assign(rom.begin() + static_cast<std::ptrdiff_t>(at + 2u),
                                      rom.begin() + static_cast<std::ptrdiff_t>(at + 2u + length));
    tables.samples[id].loopByte = static_cast<std::uint16_t>(readLe16(rom, loopTable + id * 4u + 2u));
  }
  tables.ok = !tables.samples[1].payload.empty();
  return tables;
}

// WHICH CARTRIDGE SAMPLE THESE ARAM BYTES ARE, or 0 when none matches. Byte identity is the strongest
// available evidence and the one docs/24 section 1.3 measured for a snapshot's manifest samples.
int identifyCartridgeSample(const std::uint8_t* aram, std::size_t aramStart, const Ff4RomTables& tables) {
  if (aramStart >= snes::kSpcAramSize) return 0;
  for (std::size_t id = 1; id < tables.samples.size(); ++id) {
    const std::vector<std::uint8_t>& payload = tables.samples[id].payload;
    if (payload.empty() || aramStart + payload.size() > snes::kSpcAramSize) continue;
    if (std::memcmp(aram + aramStart, payload.data(), payload.size()) == 0) return static_cast<int>(id);
  }
  return 0;
}

// THE SONG INDEX THE SNAPSHOT WAS LOADED FROM: every FF4 song record in the cartridge begins with a
// two-byte prefix followed by the eight track pointers the driver reads at ARAM $2000, so the 16 bytes at
// ARAM $2000 locate the song in the catalog. Unique for The Prelude (measured: one hit in the ROM).
int findRomSongIndex(const std::vector<std::uint8_t>& rom, const Ff4RomTables& tables,
                     const std::uint8_t* aramHeader) {
  for (std::size_t song = 0; song < 70u; ++song) {
    const std::uint32_t script = addPtrOffset(readLe24(rom, tables.catalog + song * 3u));
    if (script < 2u || script + 18u > rom.size()) continue;
    if (std::memcmp(rom.data() + script + 2u, aramHeader, 16u) == 0) return static_cast<int>(song);
  }
  return -1;
}

std::vector<int> readRomManifest(const std::vector<std::uint8_t>& rom, const Ff4RomTables& tables,
                                 int songIndex) {
  std::vector<int> manifest;
  if (songIndex < 0 || songIndex >= 70) return manifest;
  for (std::size_t slot = 0; slot < 16u; ++slot) {
    manifest.push_back(static_cast<int>(
        readLe16(rom, tables.manifestTable + static_cast<std::size_t>(songIndex) * 32u + slot * 2u)));
  }
  return manifest;
}

// --- the snapshots this test builds banks for --------------------------------------------------------
struct TestedSnapshot {
  std::string name;
  std::string path;
  std::vector<std::uint8_t> bytes;
  std::shared_ptr<const play::AkaoBank> bank;
  std::string detail;
};

// The first unsigned integer at or after `at`. Used to read the published report line's own counts back
// out of it without sscanf (which MSVC deprecates and which the fixed format does not need).
struct ParsedNumber {
  std::size_t value = 0;
  std::size_t end = 0;
  bool found = false;
};

ParsedNumber numberAt(const std::string& text, std::size_t at) {
  ParsedNumber out;
  while (at < text.size() && (text[at] < '0' || text[at] > '9')) ++at;
  while (at < text.size() && text[at] >= '0' && text[at] <= '9') {
    out.value = out.value * 10 + static_cast<std::size_t>(text[at] - '0');
    out.found = true;
    ++at;
  }
  out.end = at;
  return out;
}

std::size_t countLoopedRows(const play::AkaoBank& bank) {
  std::size_t looped = 0;
  for (const play::AkaoArticulation& articulation : bank.articulations) {
    if (articulation.sourceBrrLoop != 0) ++looped;
  }
  return looped;
}

std::size_t countMappedPrograms(const play::AkaoBank& bank) {
  std::size_t mapped = 0;
  for (const std::int32_t row : bank.programMap) {
    if (row >= 0) ++mapped;
  }
  return mapped;
}

// Every ProgramChange operand a snapshot decodes to, through the exact import call (`replaceSoundbank`,
// empty `songSampleIds`). `ok` reports whether the snapshot decoded at all.
std::set<int> decodedProgramOperands(const std::vector<std::uint8_t>& bytes, bool* ok) {
  snes::SnesConvertOptions options;
  options.replaceSoundbank = true;
  const auto decoded = snes::decodeSpcToFf7(bytes, options);
  if (ok != nullptr) *ok = decoded.ok();
  std::set<int> programs;
  if (!decoded.ok()) return programs;
  for (const akao::Track& track : decoded.value.tracks) {
    for (const akao::Event& event : track.events) {
      if (event.opcode == 0xA1 && std::strcmp(event.mnemonic, "ProgramChange") == 0) {
        programs.insert(event.operand);
      }
    }
  }
  return programs;
}

// THE BANK'S OWN ROW INVARIANTS, independent of which snapshot it came from. A row whose addresses or
// source range are impossible would play silence or copy the wrong bytes, so each one is asserted.
bool rowsAreConsistent(const play::AkaoBank& bank) {
  if (bank.articulations.empty() || bank.samples.empty()) return false;
  if (bank.articulationNames.size() != bank.articulations.size()) return false;
  if (bank.sampleSize != bank.samples.size()) return false;
  std::uint32_t previousStart = 0;
  for (std::size_t i = 0; i < bank.articulations.size(); ++i) {
    const play::AkaoArticulation& articulation = bank.articulations[i];
    if (articulation.sourceBrrBytes == 0) return false;
    if (articulation.sourceBrrOffset + articulation.sourceBrrBytes > 0x10100u) return false;
    if (articulation.spuStart < bank.spuDest) return false;
    if (i == 0 && articulation.spuStart != bank.spuDest) return false;
    if (i > 0 && articulation.spuStart <= previousStart) return false;
    previousStart = articulation.spuStart;
    const bool looped = articulation.sourceBrrLoop != 0;
    if (looped && articulation.spuLoop <= articulation.spuStart) return false;
    if (!looped && articulation.spuLoop != articulation.spuStart) return false;
    if (articulation.adsrFields != play::ff4AdsrFields()) return false;
    if (articulation.storedRateHz == 0) return false;
    // A ROW'S NAME IS EITHER THE CARTRIDGE'S OR THE HONEST PLACEHOLDER, and which one it is is decided
    // by `sourceSampleId`: the bank resolves a record's bytes against the cartridge's own sample streams
    // (the content join), so an identified row must carry that sample's catalogue name and a record left
    // over from a previous song (unidentifiable) must keep `Sample NN`. Before this rule the builder named
    // every row `Sample NN`, which is the user's 2026-11-21 "sample names in the instrument jsons are
    // missing from the instrument tab".
    const bool placeholder = bank.articulationNames[i].rfind("Sample ", 0) == 0;
    if (placeholder == (articulation.sourceSampleId > 0)) return false;
    if (!placeholder) {
      const std::string catalogueName = snes::ff4SampleName(articulation.sourceSampleId);
      if (catalogueName.empty() || bank.articulationNames[i] != catalogueName) return false;
    }
  }
  if (bank.articulations.back().spuStart >= bank.spuDest + bank.sampleSize) return false;
  return true;
}

// `decodeSpcToFf7` with `replaceSoundbank = true` and an empty `songSampleIds`: the exact call the import
// path makes for a lone `.spc`. Print the program set and the row each program reaches, then assert that
// every program a ProgramChange names has a `programMap` entry -- i.e. the audio has a sample for it.
bool decodedProgramsResolve(const std::string& name, const std::vector<std::uint8_t>& bytes,
                            const play::AkaoBank& bank) {
  snes::SnesConvertOptions options;
  options.replaceSoundbank = true;
  std::printf("  %s: decodeSpcToFf7 ", name.c_str());
  const auto decoded = snes::decodeSpcToFf7(bytes, options);
  if (!decoded.ok()) {
    std::printf("FAILED (%s)\n", decoded.error.detail.c_str());
    return false;
  }
  std::set<int> programs;
  std::size_t programEvents = 0;
  for (const akao::Track& track : decoded.value.tracks) {
    for (const akao::Event& event : track.events) {
      if (event.opcode != 0xA1 || std::strcmp(event.mnemonic, "ProgramChange") != 0) continue;
      ++programEvents;
      programs.insert(event.operand);
    }
  }
  std::printf("%zu ProgramChange event(s), %zu distinct program(s):", programEvents, programs.size());
  bool allResolve = true;
  for (const int program : programs) {
    const bool resolvable = program >= 0 &&
                            static_cast<std::size_t>(program) < bank.programMap.size() &&
                            bank.programMap[static_cast<std::size_t>(program)] >= 0;
    if (!resolvable) {
      allResolve = false;
      std::printf(" 0x%02X->UNRESOLVED", program);
      continue;
    }
    const std::size_t row = static_cast<std::size_t>(bank.programMap[static_cast<std::size_t>(program)]);
    std::printf(" 0x%02X->row %zu", program, row);
  }
  std::printf("\n");
  check(!decoded.value.tracks.empty(), name + ": decodeSpcToFf7 produces tracks");
  check(programEvents > 0, name + ": the decoded sequence carries ProgramChange events");
  check(allResolve, name + ": every ProgramChange operand resolves through the bank's program map");
  return allResolve;
}

}  // namespace

int main(int argc, char** argv) {
  std::printf("ff4_spc_import: THE FF4 SNAPSHOT'S OWN SAMPLE BANK\n");
  const std::string dir = argc > 1 ? std::string(argv[1]) : std::string(kFf4Dir);
  std::error_code directoryError;
  if (!std::filesystem::is_directory(dir, directoryError)) {
    std::printf("SKIP: the FF4 fixture directory '%s' is absent, so no real snapshot can be checked\n",
                dir.c_str());
    return 3;
  }
  const std::vector<std::string> snapshots = listSnapshots(dir);
  if (snapshots.empty()) {
    std::printf("SKIP: '%s' holds no .spc file, so no real snapshot can be checked\n", dir.c_str());
    return 3;
  }
  std::printf("fixtures: %zu .spc file(s) in %s\n", snapshots.size(), dir.c_str());

  std::vector<TestedSnapshot> tested;

  // ===========================================================================
  // [1] THE PRELUDE: the bank from the snapshot's OWN record table
  // ===========================================================================
  std::printf("\n=== [1] 01 The Prelude: program 0x40+k is loaded record k ===\n");
  {
    TestedSnapshot prelude;
    prelude.name = "01 The Prelude.spc";
    prelude.path = findSnapshot(snapshots, prelude.name);
    check(!prelude.path.empty(), "FF4SNES/01 The Prelude.spc is present");
    if (!prelude.path.empty()) {
      prelude.bytes = readAll(prelude.path);
      check(prelude.bytes.size() >= snes::kSpcMinSize,
            "the snapshot holds at least 64 KiB of ARAM plus the DSP registers");
      const std::vector<Ff4Record> records = readRecordTable(prelude.bytes);
      check(records.size() == 6u,
            "the snapshot's own record table has the six records docs/24 section 4.0 measured (" +
                std::to_string(records.size()) + " read)");
      check(!records.empty() && records[0].start == 0x3000u && records[0].loop == 0x3000u &&
                records[1].start == 0x5331u && records[1].loop == 0x534Cu,
            "the first two records are (0x3000,0x3000) (0x5331,0x534C) as measured");
      prelude.bank = play::buildFf4SpcBankForImport(prelude.bytes, &prelude.detail);
      check(prelude.bank != nullptr, "buildFf4SpcBankForImport returns a bank");
      check(!prelude.detail.empty(), "the bank's detail line is set");
      if (prelude.bank != nullptr) {
        const play::AkaoBank& bank = *prelude.bank;
        std::printf("  detail: %s\n", prelude.detail.c_str());
        check(bank.articulationCount() > 0, "the bank holds at least one articulation");
        check(!bank.samples.empty(), "the bank holds non-empty SPU-ADPCM sample bytes");
        check(bank.sampleSize == bank.samples.size(), "sampleSize is the sample blob's own size");
        check(bank.spuDest == 0x2000u, "the bank's SPU destination is 0x2000 (the replacement section)");
        check(bank.programMapIsPerSong, "programMapIsPerSong is true: the map is this snapshot's song");
        check(bank.articulationCount() == records.size(),
              "every record became an articulation (" + std::to_string(bank.articulationCount()) +
                  " rows for " + std::to_string(records.size()) + " records)");
        // THE IDENTITY MAP, record by record: 0x40+k must select row k for every mapped k.
        std::size_t mapped = 0;
        bool identity = true;
        for (std::size_t record = 0; record < records.size(); ++record) {
          const std::size_t program = 0x40u + record;
          if (program >= bank.programMap.size()) {
            identity = false;
            continue;
          }
          if (bank.programMap[program] < 0) {
            identity = false;
            continue;
          }
          ++mapped;
          if (bank.programMap[program] != static_cast<std::int32_t>(record)) identity = false;
          std::printf("  program 0x%02zX -> articulation %zu (%s)\n", program,
                      static_cast<std::size_t>(bank.programMap[program]),
                      bank.nameForArticulation(static_cast<std::size_t>(bank.programMap[program])).c_str());
        }
        check(mapped == bank.articulationCount(),
              "every articulation is reachable by a program (" + std::to_string(mapped) + " of " +
                  std::to_string(bank.articulationCount()) + " mapped)");
        check(identity, "programMap[0x40+k] == k for every mapped record");
        check(countMappedPrograms(bank) == bank.articulationCount(),
              "no program slot was mapped twice and no row was left unreachable");
        check(rowsAreConsistent(bank), "the rows' addresses, source ranges, loops and names are consistent");
        // THE ROW'S SOURCE LOCATION IS THE RECORD'S OWN, because the cross-SNES export copies from it
        // verbatim: file offset = ARAM address + 0x100, byte count = the stream's extent to its END block,
        // loop byte = loop - start (0 for a one-shot).
        bool sourceLocationsOk = true;
        const std::uint8_t* aram = prelude.bytes.data() + snes::kSpcAramOffset;
        for (std::size_t record = 0; record < records.size() && record < bank.articulationCount(); ++record) {
          const play::AkaoArticulation& articulation = bank.articulations[record];
          const std::size_t streamBytes = brrStreamBytes(aram, records[record].start);
          if (static_cast<std::size_t>(articulation.sourceBrrOffset) !=
              static_cast<std::size_t>(records[record].start) + 0x100u) {
            sourceLocationsOk = false;
          }
          if (static_cast<std::size_t>(articulation.sourceBrrBytes) != streamBytes) {
            sourceLocationsOk = false;
          }
          const bool looped = records[record].loop > records[record].start;
          if (looped && articulation.sourceBrrLoop !=
                            static_cast<std::uint32_t>(records[record].loop - records[record].start)) {
            sourceLocationsOk = false;
          }
          if (!looped && articulation.sourceBrrLoop != 0u) sourceLocationsOk = false;
        }
        check(sourceLocationsOk,
              "each row's source BRR file offset, byte count and loop byte are the record's own");
        check(prelude.detail.find("program 0x40+k selects loaded record k") != std::string::npos,
              "the detail line names the program-slot rule");
        // THE TUNING IS READ FROM THE SNAPSHOT NOW (2026-10-26). The driver's ProgramChange handler
        // (`$0F13`, confirmed in the everything8215/ff4 SPC disassembly) reads one byte per slot from
        // ARAM `$FF40 + slot` - "set sample frequency multiplier" - so a lone `.spc` IS tunable and the
        // old "default unity key" claim was the out-of-tune defect. The line must name the new source.
        check(prelude.detail.find("row(s) tuned from the driver's own per-slot tuning table at ARAM $FF40") !=
                  std::string::npos,
              "the detail line states that the tuning comes from the snapshot's ARAM $FF40 table");
        // AND THE ROWS MUST ACTUALLY DIFFER: a bank that CLAIMED tuning while every row stayed at the
        // default 72 would pass the line check and change no pitch. Count the rows off the default.
        {
          std::size_t tunedRows = 0;
          for (std::size_t r = 0; r < bank.articulationCount(); ++r) {
            if (bank.articulations[r].unityKey != 72 || bank.articulations[r].fineTuneCents != 0) ++tunedRows;
          }
          check(tunedRows > 0, "at least one row's unity key or fine tune came from the $FF40 byte");
        }
        check(prelude.detail.find("Sample NN") != std::string::npos,
              "the detail line says the rows keep the Sample NN placeholder (no names are invented)");
        std::printf("  measured: %zu row(s), %zu looped, %zu one-shot, %u SPU bytes, %zu mapped program(s)\n",
                    bank.articulationCount(), countLoopedRows(bank),
                    bank.articulationCount() - countLoopedRows(bank), bank.sampleSize,
                    countMappedPrograms(bank));
        tested.push_back(std::move(prelude));
      }
    }
  }

  // ===========================================================================
  // [2] THREE MORE SNAPSHOTS: the bank builds and its report matches its rows
  // ===========================================================================
  std::printf("\n=== [2] three more snapshots ===\n");
  {
    const char* const candidates[] = {"02 Red Wings.spc", "08 Fight 1.spc", "43 The Final Battle.spc",
                                      "44 Epilogue (part 1).spc", "13 Fight 2.spc"};
    std::size_t built = 0;
    for (const char* const candidate : candidates) {
      if (built == 3) break;
      TestedSnapshot snapshot;
      snapshot.name = candidate;
      snapshot.path = findSnapshot(snapshots, snapshot.name);
      if (snapshot.path.empty()) {
        std::printf("  (fixture '%s' is absent; skipped)\n", candidate);
        continue;
      }
      snapshot.bytes = readAll(snapshot.path);
      std::printf("  %s\n", candidate);
      snapshot.bank = play::buildFf4SpcBankForImport(snapshot.bytes, &snapshot.detail);
      check(snapshot.bank != nullptr, snapshot.name + ": the bank builds from the snapshot's own ARAM");
      if (snapshot.bank == nullptr) {
        std::printf("  detail: %s\n", snapshot.detail.c_str());
        continue;
      }
      ++built;
      const play::AkaoBank& bank = *snapshot.bank;
      const std::size_t looped = countLoopedRows(bank);
      const std::size_t oneShots = bank.articulationCount() - looped;
      std::printf("  detail: %s\n", snapshot.detail.c_str());
      std::printf("  measured: %zu row(s), %zu looped, %zu one-shot, %u SPU bytes, %zu mapped program(s)\n",
                  bank.articulationCount(), looped, oneShots, bank.sampleSize,
                  countMappedPrograms(bank));
      check(bank.articulationCount() > 0 && !bank.samples.empty(),
            snapshot.name + ": the bank is playable (rows and sample bytes)");
      check(looped + oneShots == bank.articulationCount(),
            snapshot.name + ": looped + one-shot == articulationCount");
      check(rowsAreConsistent(bank), snapshot.name + ": the rows are internally consistent");
      check(countMappedPrograms(bank) == bank.articulationCount(),
            snapshot.name + ": every row is reachable by exactly one program");
      // THE REPORT MUST AGREE WITH THE ROWS. Parsing the published line is what makes "reported" a
      // measurement rather than a second guess.
      const std::string reportPrefix = "FF4 snapshot bank: ";
      const std::size_t openParen = snapshot.detail.find('(', reportPrefix.size());
      const std::size_t comma =
          openParen == std::string::npos ? std::string::npos : snapshot.detail.find(',', openParen + 1u);
      const ParsedNumber reportedCount = numberAt(snapshot.detail, reportPrefix.size());
      const ParsedNumber reportedLooped =
          openParen == std::string::npos ? ParsedNumber{} : numberAt(snapshot.detail, openParen + 1u);
      const ParsedNumber reportedOneShot =
          comma == std::string::npos ? ParsedNumber{} : numberAt(snapshot.detail, comma + 1u);
      const bool reportParsed = snapshot.detail.rfind(reportPrefix, 0) == 0 && reportedCount.found &&
                                reportedLooped.found && reportedOneShot.found;
      check(reportParsed && reportedCount.value == bank.articulationCount() &&
                reportedLooped.value == looped && reportedOneShot.value == oneShots,
            snapshot.name + ": the detail line's counts are the rows' own counts");
      // IDENTITY, IF NO RECORD WAS SKIPPED: these fixtures' record tables are fully usable, so the map
      // must be record k -> row k for every k.
      bool identity = true;
      for (std::size_t k = 0; k < bank.articulationCount(); ++k) {
        const std::size_t program = 0x40u + k;
        if (program >= bank.programMap.size() ||
            bank.programMap[program] != static_cast<std::int32_t>(k)) {
          identity = false;
        }
      }
      check(identity, snapshot.name + ": program 0x40+k maps to articulation k");
      tested.push_back(std::move(snapshot));
    }
    check(built == 3, "at least three more real snapshots built banks (" + std::to_string(built) +
                          " built)");
  }

  // ===========================================================================
  // [3] THE PROGRAM NUMBERS THE DECODER EMITS RESOLVE THROUGH THE BANK
  // ===========================================================================
  std::printf("\n=== [3] decodeSpcToFf7's ProgramChange operands reach the bank's rows ===\n");
  for (const TestedSnapshot& snapshot : tested) {
    if (snapshot.bank == nullptr) continue;
    decodedProgramsResolve(snapshot.name, snapshot.bytes, *snapshot.bank);
  }

  // ===========================================================================
  // [4] THE RECORD ORDER AGAINST THE CARTRIDGE (docs/24 sections 1.3 and 4.0)
  // ===========================================================================
  std::printf("\n=== [4] The Prelude: record k is cartridge sample manifest[k] ===\n");
  bool orderMeasured = false;
  {
    const std::string romPath = findFf4Rom(dir);
    if (romPath.empty()) {
      std::printf("  the FF4 cartridge (.sfc) is not in the fixture directory, so the record-order\n"
                  "  evidence CANNOT be measured here.\n");
    } else {
      std::printf("  cartridge: %s\n", romPath.c_str());
      const std::vector<std::uint8_t> rom = readAll(romPath);
      const Ff4RomTables tables = readFf4RomTables(rom);
      check(tables.ok, "the cartridge's FF4 BRR pointer table and loop table read");
      const TestedSnapshot* prelude = nullptr;
      for (const TestedSnapshot& snapshot : tested) {
        if (snapshot.name == "01 The Prelude.spc") prelude = &snapshot;
      }
      if (tables.ok && prelude != nullptr && !prelude->bytes.empty()) {
        const std::uint8_t* aram = prelude->bytes.data() + snes::kSpcAramOffset;
        const std::vector<Ff4Record> records = readRecordTable(prelude->bytes);
        check(records.size() >= 3, "the Prelude has at least three loaded records to identify");
        if (records.size() >= 3) {
          int ids[3] = {0, 0, 0};
          for (std::size_t r = 0; r < 3; ++r) {
            ids[r] = identifyCartridgeSample(aram, records[r].start, tables);
          }
          std::printf("  first three records start at 0x%04X 0x%04X 0x%04X and their BRR bytes are\n"
                      "  cartridge samples %d, %d, %d\n",
                      static_cast<unsigned>(records[0].start), static_cast<unsigned>(records[1].start),
                      static_cast<unsigned>(records[2].start), ids[0], ids[1], ids[2]);
          check(ids[0] == 4 && ids[1] == 1 && ids[2] == 7,
                "the first three records' BRR bytes are cartridge samples 4, 1, 7 in that order");
          check(records[0].loop == records[0].start,
                "record 0 (sample 4) is a one-shot: its loop address equals its start");
          check(records[1].loop - records[1].start == tables.samples[1].loopByte &&
                    records[2].loop - records[2].start == tables.samples[7].loopByte,
                "records 1 and 2 carry the cartridge loop-table offsets of samples 1 and 7 (27 and 369)");
          // THE MANIFEST ITSELF: locate the song by its ARAM $2000 track-pointer header, then read its
          // ROM manifest. This is the direct proof that record order IS program-slot order.
          const int songIndex = findRomSongIndex(rom, tables, aram + 0x2000u);
          check(songIndex >= 0, "the snapshot's ARAM $2000 header is found in the cartridge's song catalog");
          if (songIndex >= 0) {
            const std::vector<int> manifest = readRomManifest(rom, tables, songIndex);
            std::vector<int> used;
            for (const int sampleId : manifest) {
              if (sampleId != 0) used.push_back(sampleId);
            }
            std::printf("  ROM song index %d, sample manifest:", songIndex);
            for (const int sampleId : manifest) std::printf(" %d", sampleId);
            std::printf("\n");
            check(used.size() >= 3 && used[0] == 4 && used[1] == 1 && used[2] == 7,
                  "the cartridge manifest for this song starts 4, 1, 7 -- the record order IS the "
                  "manifest order, so program 0x40+k selects manifest slot k");
            check(used.size() <= records.size(),
                  "the manifest's used entries fit in the loaded records (" + std::to_string(used.size()) +
                      " of " + std::to_string(records.size()) + ")");
          }
          orderMeasured = true;
        }
      }
      // ---- THE SAME ORDER CHECK OVER EVERY SNAPSHOT, PLUS THE OTHER HALF OF THE PROOF ----------------
      //
      // One Prelude is evidence for one song; `program 0x40+k selects record k` is a claim about the
      // format, so both halves of it are measured over the fixture corpus. Per snapshot that locates in
      // the cartridge:
      //   1. record k's bytes ARE cartridge sample manifest[k] for every slot the manifest covers (record
      //      order == manifest order);
      //   2. every ProgramChange the snapshot decodes to selects a manifest-covered slot 0x40+k.
      // Together these say the bank's record k is the sample the sequence's program 0x40+k names, which is
      // exactly the mapping the bank is built on.
      //
      // THE ONE NAMED EXCEPTION, measured rather than wished away: the tree's `99 ` group is its sound-effect
      // group, and one of those snapshots (`99 Down the Well.spc`) decodes a `0xDB` operand BELOW 0x40. The
      // converter's own `operand-low` path treats such an operand as a direct sample id, and a music bank of
      // 0x40+k rows does not map it. So raw-id selections are COUNTED and PRINTED, and only the numbered
      // music snapshots are required to select nothing but manifest-covered 0x40+k slots.
      if (tables.ok) {
        std::printf("  sweeping every snapshot against its cartridge song's manifest...\n");
        std::size_t located = 0;
        std::size_t orderFailures = 0;
        std::size_t decodedSnapshots = 0;
        std::size_t decodeRefusals = 0;
        std::size_t programFailures = 0;
        std::size_t rawIdSelections = 0;
        std::size_t numberedMusicSnapshots = 0;
        std::size_t numberedMusicFailures = 0;
        for (const std::string& path : snapshots) {
          const std::vector<std::uint8_t> bytes = readAll(path);
          if (bytes.size() < snes::kSpcAramOffset + snes::kSpcAramSize) continue;
          const std::uint8_t* aram = bytes.data() + snes::kSpcAramOffset;
          const int songIndex = findRomSongIndex(rom, tables, aram + 0x2000u);
          if (songIndex < 0) continue;  // an edited/audition file: no cartridge song header to match
          ++located;
          const std::string shortName = std::filesystem::path(path).filename().string();
          // THE TREE'S OWN GROUPING: numbered names are the soundtrack; `99 ` is the effect group.
          const bool effectGroup = shortName.rfind("99 ", 0) == 0;
          if (!effectGroup) ++numberedMusicSnapshots;
          const std::vector<int> manifest = readRomManifest(rom, tables, songIndex);
          std::vector<int> used;
          for (const int sampleId : manifest) {
            if (sampleId != 0) used.push_back(sampleId);
          }
          const std::vector<Ff4Record> snapshotRecords = readRecordTable(bytes);
          bool orderOk = used.size() <= snapshotRecords.size();
          for (std::size_t k = 0; orderOk && k < used.size(); ++k) {
            const int actual = identifyCartridgeSample(aram, snapshotRecords[k].start, tables);
            if (actual == used[k]) continue;
            std::printf("  record order mismatch: %s (ROM song %d) record %zu is sample %d; manifest slot "
                        "%zu says %d\n",
                        shortName.c_str(), songIndex, k, actual, k, used[k]);
            orderOk = false;
          }
          if (!orderOk) ++orderFailures;
          bool decoded = false;
          const std::set<int> programs = decodedProgramOperands(bytes, &decoded);
          if (!decoded) {
            ++decodeRefusals;
            continue;
          }
          ++decodedSnapshots;
          bool manifestMiss = false;
          bool rawIdSeen = false;
          for (const int program : programs) {
            const int slot = program - 0x40;
            if (slot >= 0 && slot < 16 && manifest[static_cast<std::size_t>(slot)] != 0) continue;
            if (program < 0x40) {
              std::printf("  raw sample-id selection: %s (ROM song %d) selects program 0x%02X, below 0x40 -- "
                          "the converter's operand-low path for a direct sample id; a music bank of 0x40+k "
                          "rows does not map it\n",
                          shortName.c_str(), songIndex, program);
              rawIdSeen = true;
              continue;
            }
            std::printf("  manifest miss: %s (ROM song %d) selects program 0x%02X, which the manifest does "
                        "not cover\n",
                        shortName.c_str(), songIndex, program);
            manifestMiss = true;
          }
          if (manifestMiss) ++programFailures;
          if (rawIdSeen) ++rawIdSelections;
          if ((manifestMiss || rawIdSeen) && !effectGroup) ++numberedMusicFailures;
        }
        std::printf("  %zu snapshot(s) located in the cartridge; %zu record-order failure(s); %zu decoded "
                    "(%zu refused); %zu 0x40+k manifest miss(es); %zu raw-id selection(s); %zu numbered "
                    "music failure(s)\n",
                    located, orderFailures, decodedSnapshots, decodeRefusals, programFailures,
                    rawIdSelections, numberedMusicFailures);
        check(located > 0, "at least one snapshot's song is located in the cartridge");
        check(orderFailures == 0, "every located snapshot's records are its song's manifest order");
        check(programFailures == 0,
              "every 0x40+k program a decoded snapshot selects is covered by the manifest");
        check(numberedMusicSnapshots > 0 && numberedMusicFailures == 0,
              "every numbered music snapshot selects only manifest-covered 0x40+k program slots");
        orderMeasured = orderMeasured || located > 0;
      }
    }
  }
  if (!orderMeasured) {
    // FALLBACK, SAID PLAINLY: without the cartridge the ORDER cannot be proven, so the test asserts only
    // what a snapshot can prove -- that the mapped records cover every 0xDB slot the decoded song uses.
    std::printf("  ordering evidence is PARTIAL: the cartridge is unavailable, so the order was NOT measured.\n");
    std::size_t needed = 0;
    std::size_t mapped = 0;
    if (!tested.empty() && tested.front().bank != nullptr) {
      mapped = countMappedPrograms(*tested.front().bank);
      snes::SnesConvertOptions options;
      options.replaceSoundbank = true;
      const auto decoded = snes::decodeSpcToFf7(tested.front().bytes, options);
      if (decoded.ok()) {
        std::set<int> programs;
        for (const akao::Track& track : decoded.value.tracks) {
          for (const akao::Event& event : track.events) {
            if (event.opcode == 0xA1 && std::strcmp(event.mnemonic, "ProgramChange") == 0) {
              programs.insert(event.operand);
            }
          }
        }
        needed = programs.size();
      }
    }
    check(needed > 0 && mapped >= needed,
          "the mapped records cover every distinct 0xDB slot the song uses (" +
              std::to_string(mapped) + " mapped, " + std::to_string(needed) + " used)");
  }

  // ===========================================================================
  // [5] SNAPSHOTS WITH NO USABLE RECORD TABLE ARE REFUSED, NOT MINED
  // ===========================================================================
  std::printf("\n=== [5] no usable record table -> null with a reason, no crash ===\n");
  {
    const std::string preludePath = findSnapshot(snapshots, "01 The Prelude.spc");
    const std::vector<std::uint8_t> prelude = preludePath.empty() ? std::vector<std::uint8_t>{}
                                                                  : readAll(preludePath);
    check(!prelude.empty(), "the Prelude fixture is present for the refusal checks");
    if (!prelude.empty()) {
      // (a) the 64 bytes of the record table zeroed: sixteen zero-start records, no sample at all.
      std::vector<std::uint8_t> zeroed = prelude;
      std::fill(zeroed.begin() + static_cast<std::ptrdiff_t>(snes::kSpcAramOffset + 0x1F00u),
                zeroed.begin() + static_cast<std::ptrdiff_t>(snes::kSpcAramOffset + 0x1F40u),
                static_cast<std::uint8_t>(0));
      std::string zeroedDetail;
      const auto zeroedBank = play::buildFf4SpcBankForImport(zeroed, &zeroedDetail);
      check(zeroedBank == nullptr, "a snapshot whose $1F00 page is zeroed returns null");
      check(!zeroedDetail.empty(), "that refusal carries a detail line");
      std::printf("  zeroed $1F00 detail: %s\n", zeroedDetail.c_str());

      // (b) the table begins with the 0xFFFF terminator: a snapshot caught before any sample was loaded.
      std::vector<std::uint8_t> terminated = prelude;
      terminated[static_cast<std::size_t>(snes::kSpcAramOffset + 0x1F00u)] = 0xFFu;
      terminated[static_cast<std::size_t>(snes::kSpcAramOffset + 0x1F01u)] = 0xFFu;
      std::string terminatedDetail;
      const auto terminatedBank = play::buildFf4SpcBankForImport(terminated, &terminatedDetail);
      check(terminatedBank == nullptr, "a record table that starts with the 0xFFFF terminator returns null");
      check(!terminatedDetail.empty(), "that refusal carries a detail line");
      std::printf("  terminator-first detail: %s\n", terminatedDetail.c_str());

      // (c) a truncated file: not a snapshot at all, so the parser must refuse before any ARAM read.
      const std::vector<std::uint8_t> truncated(prelude.begin(),
                                                prelude.begin() + static_cast<std::ptrdiff_t>(0x50));
      std::string truncatedDetail;
      const auto truncatedBank = play::buildFf4SpcBankForImport(truncated, &truncatedDetail);
      check(truncatedBank == nullptr, "a truncated .spc returns null");
      check(!truncatedDetail.empty(), "the truncated-file refusal carries a detail line");
      std::printf("  truncated file detail: %s\n", truncatedDetail.c_str());

      // (d) the table intact but a bogus record start: the record is skipped, and when it is the ONLY
      // record the bank is refused rather than built from out-of-range bytes.
      std::vector<std::uint8_t> bogus = prelude;
      const std::size_t aramAt = static_cast<std::size_t>(snes::kSpcAramOffset);
      std::fill(bogus.begin() + static_cast<std::ptrdiff_t>(aramAt),
                bogus.begin() + static_cast<std::ptrdiff_t>(aramAt + 0x10000u),
                static_cast<std::uint8_t>(0));
      // record 0: start 0xFFFF terminator; record 1: 0 -> read as zero start; the rest of the table stays
      // zero, so nothing usable exists.
      bogus[aramAt + 0x1F00u] = 0xFFu;
      bogus[aramAt + 0x1F01u] = 0xFFu;
      std::string bogusDetail;
      const auto bogusBank = play::buildFf4SpcBankForImport(bogus, &bogusDetail);
      check(bogusBank == nullptr, "a cleared ARAM with only the terminator returns null, not a crash");
      check(!bogusDetail.empty(), "that refusal carries a detail line");
    }
  }

  // ===========================================================================
  // [6] THE SPARSE-HEADER CORPUS GATE (2026-10-24) — every FF4 snapshot is claimed by the FF4 reader
  // ===========================================================================
  //
  // THE DEFECT THIS SECTION PINS. 35 of the 67 FF4 snapshots in this tree use FEWER THAN EIGHT
  // tracks; the driver zeroes the unused $2000 pointer slots ("Theme of Love" and "Fanfare" have
  // six, "Cry in Sorrow (part 2)" two, "Crickets" one) and "Join the Party!" even carries a stale
  // in-area word after a zeroed gap. The strict eight-in-range-pointer shape therefore failed for
  // them, `probeSd2Spc` claimed the file as an "unsupported V3 minor (FFMQ / Hanjuku Hero)" — a
  // misdiagnosis of Final Fantasy IV's own snapshots — and the `.spc` open path refused a third of
  // the soundtrack while the ROM route (which never reads $2000) played the same songs. The probes
  // now accept the sparse header when the FF4 V1 driver's own image is in the snapshot
  // (`ff4DriverImageInAram`), and this section measures that claim over the whole corpus:
  //   * `probeSd2Spc` NEVER reports `isUnsupportedV3Minor` for an FF4 fixture;
  //   * `probeFf5Spc` reports `looksLikeFf4Header` for EVERY fixture;
  //   * `decodeSpcToFf7` decodes every fixture with a non-empty header, and the all-zero-header
  //     dump is refused with the decoder's OWN sentence ("no track pointers"), not a family claim.
  // Plus the user's comparison made exact: a sparse-header song's SPC decode and ROM decode must
  // hold the same number of notes.
  std::printf("\n=== [6] sparse headers: every FF4 snapshot claims the FF4 reader ===\n");
  {
    std::size_t sparse = 0;
    std::size_t minorClaims = 0;
    std::size_t headerClaims = 0;
    std::size_t decodedWithNotes = 0;
    std::size_t emptyHeaderRefusals = 0;
    std::size_t silentEffectDumps = 0;
    std::size_t unexpectedRefusals = 0;
    for (const std::string& path : snapshots) {
      const std::vector<std::uint8_t> bytes = readAll(path);
      if (bytes.size() < snes::kSpcAramOffset + snes::kSpcAramSize) continue;
      const std::string shortName = std::filesystem::path(path).filename().string();
      // THE TREE'S OWN GROUPING (section [4] uses it too): numbered names are the soundtrack; `99 `
      // is the sound-effect group, whose dumps can hold a track with tempo and rests and no notes
      // (measured: `99 Crickets.spc` decodes to one track of tempo + a 192-tick rest + End).
      const bool effectGroup = shortName.rfind("99 ", 0) == 0;
      const auto loaded = snes::loadSpc(bytes);
      check(loaded.ok(), shortName + ": loads as a snapshot");
      if (!loaded.ok()) continue;
      int nonZeroWords = 0;
      for (int i = 0; i < 8; ++i) {
        const unsigned v = static_cast<unsigned>(loaded.value.aram[0x2000u + 2u * i]) |
                           (static_cast<unsigned>(loaded.value.aram[0x2001u + 2u * i]) << 8);
        if (v != 0) ++nonZeroWords;
      }
      const bool emptyHeader = nonZeroWords == 0;
      if (nonZeroWords < 8) ++sparse;

      const snes::Sd2Probe sd2 = snes::probeSd2Spc(loaded.value);
      if (sd2.isUnsupportedV3Minor) {
        ++minorClaims;
        std::printf("  unsupported-minor claim: %s (%s)\n", shortName.c_str(), sd2.reason.c_str());
      }
      const snes::Ff5Probe ff5 = snes::probeFf5Spc(loaded.value);
      if (ff5.looksLikeFf4Header) {
        ++headerClaims;
      } else {
        std::printf("  no FF4 header claim: %s (%s)\n", shortName.c_str(), ff5.reason.c_str());
      }

      const auto decoded = snes::decodeSpcToFf7(bytes);
      if (decoded.ok()) {
        if (decoded.value.noteCount > 0) {
          ++decodedWithNotes;
        } else if (effectGroup) {
          ++silentEffectDumps;
          std::printf("  effect dump decodes with no notes (the dump's own content): %s\n",
                      shortName.c_str());
        } else {
          ++unexpectedRefusals;
          std::printf("  decoded with zero notes: %s\n", shortName.c_str());
        }
      } else if (emptyHeader &&
                 decoded.error.detail.find("no track pointers") != std::string::npos) {
        ++emptyHeaderRefusals;
      } else {
        ++unexpectedRefusals;
        std::printf("  unexpected decode refusal: %s (%s)\n", shortName.c_str(),
                    decoded.error.detail.c_str());
      }
    }
    std::printf("  %zu fixture(s): %zu with a sparse header (<8 non-zero pointers), %zu minor "
                "claim(s), %zu FF4-header claim(s), %zu decoded with notes, %zu empty-header "
                "refusal(s), %zu silent effect dump(s), %zu unexpected\n",
                snapshots.size(), sparse, minorClaims, headerClaims, decodedWithNotes,
                emptyHeaderRefusals, silentEffectDumps, unexpectedRefusals);
    check(sparse >= 30, "the corpus still holds its sparse-header fixtures (measured 35; got " +
                            std::to_string(sparse) + ")");
    check(minorClaims == 0,
          "no FF4 fixture is claimed as an unsupported V3 minor (the 'FFMQ / Hanjuku' misroute)");
    check(headerClaims == snapshots.size(),
          "every FF4 fixture is claimed by the FF4 header test (dense or sparse with the driver image)");
    check(decodedWithNotes + emptyHeaderRefusals + silentEffectDumps + unexpectedRefusals ==
              snapshots.size(),
          "every fixture either decodes or is a measured, named exception");
    check(unexpectedRefusals == 0, "no unexpected decode refusal anywhere in the corpus");

    // ---- ROM PARITY, THE USER'S OWN COMPARISON -------------------------------------------------
    // "SPCs don't play the songs like if you were to load the ROM": for a sparse-header song the
    // two routes must agree note for note. The ROM decode is the ground truth the Song List plays.
    const std::string romPath = findFf4Rom(dir);
    const std::string themePath = findSnapshot(snapshots, "04 Theme of Love.spc");
    if (romPath.empty() || themePath.empty()) {
      std::printf("  (ROM parity for '04 Theme of Love' skipped: %s)\n",
                  romPath.empty() ? "the cartridge fixture is absent" : "the snapshot is absent");
    } else {
      const std::vector<std::uint8_t> theme = readAll(themePath);
      const auto spcDecoded = snes::decodeSpcToFf7(theme);
      const std::vector<std::uint8_t> rom = readAll(romPath);
      int romIndex = -1;
      for (const snes::SnesSongEntry& entry : snes::listSnesSongs(rom)) {
        if (entry.title == "Theme of Love") romIndex = entry.index;
      }
      check(spcDecoded.ok() && spcDecoded.value.noteCount > 0,
            "'04 Theme of Love.spc' (six tracks, two zeroed slots) decodes with notes");
      check(romIndex >= 0, "the cartridge lists 'Theme of Love'");
      if (spcDecoded.ok() && romIndex >= 0) {
        const auto romDecoded = snes::decodeSnesSongToFf7(rom, romIndex);
        check(romDecoded.ok(), "the ROM route decodes the same song");
        if (romDecoded.ok()) {
          std::printf("  'Theme of Love': .spc %zu note(s), cartridge %zu note(s)\n",
                      spcDecoded.value.noteCount, romDecoded.value.noteCount);
          check(spcDecoded.value.noteCount == romDecoded.value.noteCount,
                "the sparse-header snapshot and the cartridge decode the same number of notes");
          check(spcDecoded.value.tracks.size() == romDecoded.value.tracks.size(),
                "the two routes agree on the track count (" +
                    std::to_string(spcDecoded.value.tracks.size()) + " vs " +
                    std::to_string(romDecoded.value.tracks.size()) + ")");
        }
      }
    }
  }

  // ===========================================================================
  // [9] THE 0xDC PROGRAM'S END DECAY IS RECORDED AS MODEL DATA
  // ===========================================================================
  //
  // The user's two reports: Fight 2 "has a note that is sustaining when it should be cut quickly", and The
  // Prelude's harps are "louder in our app than in the original". Both songs program their tracks with
  // `FF 00` - one flat volume step, then the driver's stepper reads the terminating 0x00 and CLEARS ADSR1
  // (`$11F7` in the everything8215/ff4 disassembly), decaying the voice on its `$DD` GAIN byte. The decay
  // is recorded as `Sequence::driverExpressionDecays` MODEL data, one entry per note, because a same-tick
  // control event in the STREAM makes the AKAO encoder push notes forward (measured: Main Theme track 5
  // note 26, +45 ticks) - and ff4_spc_export's note-for-note comparison must stay exact.
  std::printf("\n=== [9] the 0xDC end decay (model data) ===\n");
  for (const char* name : {"13 Fight 2.spc", "01 The Prelude.spc"}) {
    const std::filesystem::path path = std::filesystem::path(kFf4Dir) / name;
    std::vector<std::uint8_t> bytes = readAll(path.string());
    if (bytes.empty()) continue;
    snes::SnesConvertOptions options;
    options.replaceSoundbank = true;
    const auto decoded = snes::decodeSpcToFf7(bytes, options);
    check(decoded.ok(), std::string(name) + ": decodes");
    if (!decoded.ok()) continue;
    std::size_t notes = 0;
    for (const auto& track : decoded.value.tracks) {
      for (const auto& e : track.events) {
        if (e.category == akseq::codec::akao::Category::Note) ++notes;
      }
    }
    std::size_t deep = 0;
    int shallowest = 127;
    for (const auto& decay : decoded.value.driverExpressionDecays) {
      if (decay.to * 100 < decay.from * 80) ++deep;  // a droop past 20% is the audible pluck
      shallowest = std::min<int>(shallowest, static_cast<int>(decay.to));
      check(decay.from > decay.to, "a decay entry always decays");
      check(decay.to != 0, "a decay never reaches zero (an Expression of 0 would silence the track)");
    }
    std::printf("  %s: %zu note(s), %zu recorded decay(s), %zu deep, deepest target %d\n", name, notes,
                decoded.value.driverExpressionDecays.size(), deep, shallowest);
    check(notes > 0, std::string(name) + ": has notes to shape");
    check(!decoded.value.driverExpressionDecays.empty(),
          std::string(name) + ": its notes record the program's end decay");
    if (std::string(name).find("Prelude") != std::string::npos) {
      // The Prelude's harp voices run GAIN rate 19 (a 0.32 s time constant): a real pluck inside the gate.
      check(deep >= notes / 2,
            std::string(name) + ": the harps droop audibly inside their own gate, as the cartridge does");
    } else {
      // Fight 2's GAIN rates are 3 and 13 - 70 s and 7 s time constants - so only its few long notes on a
      // rate-13 voice may droop at all; every fight note must NOT be cut short.
      check(deep <= notes / 10,
            std::string(name) + ": only a small minority droop (its GAIN rates are near-holds)");
    }
  }

  // ---- [9b] THE PLAYER TURNS THE RECORDED DECAYS INTO AUDIBLE VOLUME CUES -------------------------
  //
  // Model data nobody consumes would pass every check above and change no sound. The Player converts each
  // entry into the same run of instant Volume cues an explicit 0xA9 produces - at least one restore cue plus
  // the ramp steps - so the recorded-decay count is a floor for the Volume-cue count on the same song.
  {
    const std::filesystem::path path = std::filesystem::path(kFf4Dir) / "01 The Prelude.spc";
    std::vector<std::uint8_t> bytes = readAll(path.string());
    if (!bytes.empty()) {
      snes::SnesConvertOptions options;
      options.replaceSoundbank = true;
      const auto decoded = snes::decodeSpcToFf7(bytes, options);
      if (decoded.ok()) {
        const std::size_t decays = decoded.value.driverExpressionDecays.size();
        akseq::play::PlayerOptions playerOptions;
        playerOptions.sampleRate = 8000;
        playerOptions.loop = false;
        akseq::play::Player player(decoded.value, playerOptions);
        std::vector<std::int16_t> pcm(8000u * 6u * 2u, 0);  // six seconds
        player.startCueTrace();
        player.render(pcm.data(), 8000u * 6u);
        std::vector<akseq::play::Player::CueRecord> recs(4096);
        std::size_t volumeCues = 0;
        std::uint64_t next = 0;
        std::uint64_t skipped = 0;
        while (true) {
          const std::size_t n = player.peekCues(next, recs.data(), recs.size(), &next, &skipped);
          for (std::size_t i = 0; i < n; ++i) {
            if (std::string(akseq::play::cueKindName(recs[i].kind)) == "Volume") {
              ++volumeCues;
            }
          }
          if (n < recs.size()) break;
        }
        std::printf("  Prelude render: %zu recorded decay(s) became %zu Volume cue(s)\n", decays,
                    volumeCues);
        check(volumeCues >= decays,
              "every recorded decay reaches the render as at least one Volume cue");
      }
    }
  }

  // ===========================================================================
  // Summary
  // ===========================================================================
  std::printf("\nchecks: %d passed, %d failed\n", g_passed, g_failed);
  if (g_failed != 0) {
    std::printf("ff4_spc_import: FAILED\n");
    return 1;
  }
  std::printf("ff4_spc_import: OK\n");
  return 0;
}
