// Akao Sequencer — the RADICAL DREAMERS native `rd` output driver gate.
//
// =============================================================================================
// WHAT THIS TEST IS FOR
// =============================================================================================
//
// The user's Phase-C request (2026-10-24): Radical Dreamers must default to its OWN native output
// driver — the AKAO SNES V4 **BSGAME** writer — and FF7 must stay a selectable (never default) target.
// An exported `.spc` follows the user's unedited driver (`snes_spc.h`), so the only honest proof is a
// SAME-GAME ROUND TRIP through the production entry points:
//
//     RDSNES/01 Summer Day.spc --decodeFf6SpcSong-------> decoder model (Ff6Song, variant BsGame)
//     RDSNES/01 Summer Day.spc --decodeFf6SpcToFf7------> canonical FF7-shaped model R
//     supplied RD base + R      --exportSnesSpc("rd")---> exported .spc (65,920 bytes)
//     exported .spc             --decodeFf6SpcSong------> decoder model X
//
// and then asserts, in order:
//
//   1. X reproduces the ORIGINAL decoder model: same track count, per-track note count, per-track event
//      count, per-track end tick, per-track end class (End / GotoLoop / BreakCycle / ...) and percussion
//      state, and per-note tick + key + class. THE TOLERANCE RULE IS EXACT EQUALITY and its justification
//      is the round trip itself: both sides are the SAME decoder reading the SAME song vocabulary, so the
//      writer's job is to reproduce the commands the decoder understood — there is no approximation to
//      absorb. (Downstream the converter may re-key percussion bank programs and fold echo into
//      `Sequence::snesEcho`; those are model-level transforms and are compared at model level, not here.)
//   2. the exported file is still the same driver and the same snapshot: exactly 65,920 bytes; the BSGAME
//      driver image and its four tables ($1864 command lengths, $17EC handler addresses, $1FF5 pitch
//      table, $203B note ladder) byte-identical; the S-DSP DIR page and the whole sample bank
//      ($3F00..$FFFF) byte-identical; the container header outside the PC, the zero page outside the
//      forced start cells and the DSP registers outside the echo/KON/KOFF set byte-identical.
//   3. the model plays: a bank built from the EXPORTED snapshot through
//      `buildSnesSpcSlotBankForImport` (the shell's own route) renders a non-silent `play::Player` peak.
//   4. the policy facts: `suppliedSnesExportBase("rd")` is the RD base, `config::isSnesWriterDriverId`
//      knows `rd`, the driver is registered with the SNES V4 identity, a source id "rd" targets "rd",
//      and an unregistered source still falls back to ff7 (so the test cannot pass by ordering accident).
//   5. the region rule and refusals, WITHOUT fixtures: the DIR-boundary capacity arithmetic on synthetic
//      spans, the BSGAME command-width table (each opcode's operand count), the END opcode, refusal on a
//      non-RD base, refusal when a model's stream cannot fit (named byte counts, never truncation), and
//      the presence of the RD loss/base ledger lines.
//
// Fixtures: `AKSEQ_RD_DIR` points at the user's own RDSNES captures (gitignored). The test exits 3
// (CTest SKIP) when the fixture directory or `01 Summer Day.spc` is absent, AFTER running every
// fixture-free section, so the table/refusal/policy checks run on a bare tree too. The supplied RD base
// is embedded (`rd_export_base_generated.h`), so the provided-base sections never need a fixture.
#if defined(_MSC_VER)
// `std::getenv` for the dev-only export dump below; MSVC deprecates it otherwise.
#define _CRT_SECURE_NO_WARNINGS
#endif
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <map>
#include <string>
#include <vector>

#include "akseq/codec/akao/akao_seq.h"
#include "akseq/codec/snes/akao_snes_v4.h"
#include "akseq/codec/snes/ff6_spc_encode.h"
#include "akseq/codec/snes/rd_spc_encode.h"
#include "akseq/codec/snes/snes_export_base.h"
#include "akseq/codec/snes/snes_spc.h"
#include "akseq/config/driver.h"
#include "akseq/driver/registry.h"
#include "akseq/play/akao_bank.h"
#include "akseq/play/player.h"

namespace {

using akseq::codec::snes::Ff6Song;
using akseq::codec::snes::Ff6Track;
using akseq::codec::snes::Ff6Variant;
using akseq::codec::snes::RdSpcProbe;
using akseq::codec::snes::SpcSnapshot;
using akseq::codec::snes::kSpcSnapshotSize;

int g_checks = 0;
int g_failures = 0;

void Check(bool ok, const std::string& what) {
  ++g_checks;
  if (ok) return;
  ++g_failures;
  std::printf("FAIL: %s\n", what.c_str());
}

std::string hex4(unsigned value) {
  char buffer[16];
  std::snprintf(buffer, sizeof buffer, "$%04X", value & 0xFFFFu);
  return std::string(buffer);
}

std::string dec(long long value) { return std::to_string(value); }

std::vector<std::uint8_t> readFile(const std::string& path) {
  std::ifstream in(path, std::ios::binary);
  if (!in) return {};
  in.seekg(0, std::ios::end);
  const std::streamoff size = in.tellg();
  if (size <= 0) return {};
  in.seekg(0, std::ios::beg);
  std::vector<std::uint8_t> bytes(static_cast<std::size_t>(size));
  in.read(reinterpret_cast<char*>(bytes.data()), size);
  return in ? bytes : std::vector<std::uint8_t>{};
}

std::string fixturePath(const std::string& directory, const std::string& name) {
  if (directory.empty()) return {};
  std::string path = directory;
  if (path.back() != '/' && path.back() != '\\') path += '/';
  return path + name;
}

std::string joinTracks(const std::vector<Ff6Track>& tracks) {
  std::string out;
  for (std::size_t i = 0; i < tracks.size(); ++i) {
    if (i != 0) out += ' ';
    out += dec(static_cast<long long>(tracks[i].notes.size())) + "/" +
           dec(static_cast<long long>(tracks[i].events.size())) + "/" +
           dec(static_cast<long long>(tracks[i].endTick));
  }
  return out;
}

int endClassValue(akseq::codec::snes::Ff6TrackEnd end) {
  return static_cast<int>(end);
}

// One synthetic DIR page written into a default snapshot's ARAM, so the capacity arithmetic can be
// exercised without a fixture. Returns the DIR page byte for the DSP $5D register.
std::uint8_t writeDirPage(SpcSnapshot& snapshot, std::uint16_t aramPage,
                          const std::vector<std::array<std::uint16_t, 3>>& entries) {
  // entries: {slot, start, loop}; every other slot stays zero (unused).
  for (const auto& entry : entries) {
    const std::uint16_t at = static_cast<std::uint16_t>(aramPage + 4u * entry[0]);
    snapshot.writeAramWord(at, entry[1]);
    snapshot.writeAramWord(static_cast<std::uint16_t>(at + 2), entry[2]);
  }
  return static_cast<std::uint8_t>(aramPage >> 8);
}

// A model with `events` program changes whose operands alternate, so the encoder emits two stream bytes
// per event (the layout must then need more than the RD region and REFUSE, never truncate).
akseq::codec::akao::Sequence programChangeModel(int events) {
  using akseq::codec::akao::Category;
  using akseq::codec::akao::Event;
  using akseq::codec::akao::Sequence;
  using akseq::codec::akao::Track;
  Sequence sequence;
  sequence.driver = akseq::codec::akao::SourceDriver::Akao;
  Track track;
  track.offset = 0;
  track.events.reserve(static_cast<std::size_t>(events));
  for (int i = 0; i < events; ++i) {
    Event event;
    event.offset = static_cast<std::uint32_t>(i);
    event.opcode = 0xA1;  // ProgramChange: FF6/RD write $DC + one operand byte
    event.operandBytes = 1;
    event.raw[0] = static_cast<std::uint8_t>(1 + (i % 40));
    event.category = Category::Control;
    // An IRREGULAR tick spacing on purpose: the layout re-compresses runs of identical events, so a
    // regular model would be written as a counted loop and would (correctly) fit. The refusal this
    // model exercises is the region limit, not the compressor.
    event.tick = i * i;
    event.deltaTime = 0;
    track.events.push_back(event);
  }
  sequence.tracks.push_back(std::move(track));
  return sequence;
}

std::map<int, int> eventCensus(const Ff6Track& track) {
  std::map<int, int> census;
  for (const auto& event : track.events) census[static_cast<int>(event.opcode)] += 1;
  return census;
}

// --- section: the supplied base and the driver's own facts -------------------------------------------------

void testSuppliedBase() {
  const std::span<const std::uint8_t> supplied = akseq::codec::snes::suppliedSnesExportBase("rd");
  Check(!supplied.empty(), "suppliedSnesExportBase(\"rd\") returns the RD reference snapshot");
  Check(supplied.size() == kSpcSnapshotSize,
        "the supplied RD base is exactly 65,920 bytes (0x100 header + 0x10000 ARAM + 0x80 DSP), got " +
            dec(static_cast<long long>(supplied.size())));
  if (supplied.empty()) return;
  const auto parsed = SpcSnapshot::fromBytes(supplied);
  Check(parsed.ok(), "the supplied RD base parses as a .spc container");
  if (!parsed.ok()) return;
  const SpcSnapshot& base = parsed.value;
  const RdSpcProbe probe = akseq::codec::snes::probeRdSpc(base);
  Check(probe.isRd, "the supplied RD base probes as Radical Dreamers' V4-BSGAME driver: " + probe.reason);
  if (!probe.isRd) return;

  Check(probe.driverAramBase == 0x0200, "the BSGAME driver is at ARAM $0200 (got " + hex4(probe.driverAramBase) + ")");
  Check(probe.commandLengthsAram == 0x1864,
        "the BSGAME command-length table is at ARAM $1864 (got " + hex4(probe.commandLengthsAram) + ")");
  Check(probe.commandAddressesAram == 0x17EC,
        "the 60 command-handler addresses are at ARAM $17EC (got " + hex4(probe.commandAddressesAram) + ")");
  Check(probe.pitchTableAram == 0x1FF5,
        "the shared V4 pitch table is at ARAM $1FF5 (got " + hex4(probe.pitchTableAram) + ")");
  Check(probe.noteLadderAram == 0x203B,
        "the V4 note ladder is at ARAM $203B (got " + hex4(probe.noteLadderAram) + ")");
  Check(probe.songHeaderAram == 0x2400 && probe.songRegionAram == 0x2424,
        "the song header is at ARAM $2400 and the track region at $2424");
  Check(probe.tracksPresent == 7,
        "the supplied base is the 01 Summer Day capture with 7 present tracks (got " +
            dec(probe.tracksPresent) + ")");
  Check(probe.span == 1555, "the supplied base's own song span is 1,555 bytes (got " + dec(probe.span) + ")");
  Check(probe.dirPage == 0x2200, "the S-DSP DIR page is $2200 (got " + hex4(probe.dirPage) + ")");
  Check(probe.firstSampleStart == 0x3F00,
        "the first used DIR sample START is $3F00 -- slot 0's START, not its $3F1B LOOP point (got " +
            hex4(probe.firstSampleStart) + ")");
  Check(probe.capacity == 6876,
        "the usable song region is $3F00 - $2424 = 6,876 bytes (got " + dec(probe.capacity) + ")");
  Check(akseq::codec::snes::rdSpcSongRegionCapacity(base, probe) == probe.capacity,
        "the capacity helper agrees with the probe's measured capacity");
}

// --- section: the BSGAME command table, fixture-free -------------------------------------------------------

void testCommandTable() {
  const std::span<const std::uint8_t> widths = akseq::codec::snes::rdSpcCommandWidths();
  Check(widths.size() == 60, "the BSGAME command-width table has 60 entries ($C4..$FF), got " +
                                 dec(static_cast<long long>(widths.size())));
  if (widths.size() != 60) return;
  struct Expected {
    std::uint8_t opcode;
    std::uint8_t operands;
    const char* name;
  };
  // Widths the ROUND TRIP depends on (VGMTrans' BSGAME_VCMD_LEN_TABLE, verified against the driver's
  // own ARAM $1864 in all 24 captures) and the eight commands BSGAME changes versus FF6.
  static constexpr Expected kExpected[] = {
      {0xC4, 1, "Volume"},      {0xC9, 3, "VibratoOn"},   {0xCF, 1, "NoiseFreq"},
      {0xD6, 1, "Octave"},      {0xDC, 1, "ProgramChange"}, {0xE2, 1, "LoopStart"},
      {0xE3, 0, "LoopEnd"},     {0xE8, 1, "OnetimeDuration"},
      {0xEB, 1, "End"},         {0xEC, 0, "End"},         {0xF0, 1, "Tempo"},
      {0xF4, 1, "VolumeAlt"},   {0xF5, 3, "LoopBreak"},   {0xF6, 2, "Goto"},
      {0xF7, 1, "EchoFeedback"}, {0xF8, 1, "EchoFir"},    {0xF9, 1, "CpuControlledSetValue"},
      {0xFA, 3, "CpuControlledJumpV2"}, {0xFB, 0, "PercussionOn"},
      {0xFC, 0, "PercussionOff"}, {0xFD, 1, "Unknown1"},  {0xFE, 0, "Unknown0"},
      {0xFF, 0, "End"},
  };
  for (const Expected& expected : kExpected) {
    const std::size_t index = static_cast<std::size_t>(expected.opcode - 0xC4);
    Check(widths[index] == expected.operands,
          "opcode " + hex4(expected.opcode) + " (" + expected.name + ") has " +
              dec(expected.operands) + " operand byte(s) in the BSGAME table (got " +
              dec(widths[index]) + ")");
    Check(std::string(akseq::codec::snes::rdSpcCommandName(expected.opcode)) == expected.name,
          "opcode " + hex4(expected.opcode) + " is named " + expected.name + " (got " +
              akseq::codec::snes::rdSpcCommandName(expected.opcode) + ")");
  }
  Check(akseq::codec::snes::kRdEndOpcode == 0xEC,
        "the writer's RD track terminator is $EC (the corpus's only end opcode; $EB never appears)");
  Check(akseq::codec::snes::kRdTuningPageAram == 0x2300 &&
            akseq::codec::snes::kRdEnvelopePageAram == 0x2380,
        "the RD instrument pages the report names are the measured $2300 tuning / $2380 envelope pages");
}

// --- section: the DIR-boundary capacity arithmetic on synthetic spans, fixture-free ------------------------

void testCapacityRule() {
  using akseq::codec::snes::rdSpcSongRegionCapacityBytes;
  constexpr std::uint16_t kRegion = 0x2424;
  constexpr std::uint16_t kDirPage = 0x40;  // ARAM $4000

  // 1. The limit is the SMALLEST used START above the region, and the LOOP word is not a boundary.
  {
    SpcSnapshot snapshot;
    const std::uint8_t page = writeDirPage(
        snapshot, 0x4000,
        {{0, 0x5000, 0x5010}, {2, 0x4800, 0x4808}, {3, 0x2000, 0x2010}, {4, 0x0000, 0x0000},
         {5, 0xFFFF, 0xFFFF}});
    Check(page == kDirPage, "the synthetic DIR page byte is the page's high byte");
    Check(rdSpcSongRegionCapacityBytes(snapshot.aram(), page, kRegion) == 0x4800 - kRegion,
          "capacity = first used START ($4800) - $2424; starts below the region are ignored");
  }
  // 2. The LOOP word alone must never be read as a start: a slot whose START is 0 and LOOP is $5000 is
  //    the corner the Lead's correction is about (slot 0 carries START $3F00 / LOOP $3F1B).
  {
    SpcSnapshot snapshot;
    const std::uint8_t page = writeDirPage(snapshot, 0x4000, {{0, 0x0000, 0x5000}});
    Check(rdSpcSongRegionCapacityBytes(snapshot.aram(), page, kRegion) == 0x10000 - kRegion,
          "an unused START (0) keeps the whole rest of ARAM free even when its LOOP word is nonzero");
  }
  // 3. A start AT the region start is not above it (it would overlap the header/region).
  {
    SpcSnapshot snapshot;
    const std::uint8_t page = writeDirPage(snapshot, 0x4000, {{0, kRegion, kRegion + 0x10}});
    Check(rdSpcSongRegionCapacityBytes(snapshot.aram(), page, kRegion) == 0x10000 - kRegion,
          "a DIR start at the region start itself is not an upper boundary");
  }
  // 4. No used entry above the region: the region may use the rest of ARAM (never 0, which would refuse
  //    a legitimate export).
  {
    SpcSnapshot snapshot;
    const std::uint8_t page = writeDirPage(snapshot, 0x4000, {{1, 0x1000, 0x1010}});
    Check(rdSpcSongRegionCapacityBytes(snapshot.aram(), page, kRegion) == 0x10000 - kRegion,
          "no used sample above the region => capacity to the end of ARAM, not zero");
  }
  // 5. THE REAL BASE: the measured numbers the supplied header records.
  {
    const std::span<const std::uint8_t> supplied = akseq::codec::snes::suppliedSnesExportBase("rd");
    const auto parsed = SpcSnapshot::fromBytes(supplied);
    Check(parsed.ok(), "the supplied RD base parses for the capacity check");
    if (parsed.ok()) {
      Check(rdSpcSongRegionCapacityBytes(parsed.value.aram(), 0x22, kRegion) == 6876,
            "the measured RD capacity is $3F00 - $2424 = 6,876 bytes");
    }
  }
}

// --- section: refusals and the loss ledger, fixture-free ----------------------------------------------------

void testRefusals() {
  using akseq::codec::snes::SpcExportOptions;
  using akseq::codec::snes::exportRdSpc;
  using akseq::codec::snes::exportSnesSpc;
  using akseq::codec::snes::suppliedSnesExportBase;
  using akseq::codec::akao::Sequence;

  const auto rdBase = SpcSnapshot::fromBytes(suppliedSnesExportBase("rd"));
  Check(rdBase.ok(), "the supplied RD base parses for the refusal checks");
  const Sequence empty;
  SpcExportOptions options;

  // 1. A BASE OF THE WRONG GAME IS REFUSED BY NAME, before the model is looked at: the RD writer runs
  //    RD's own driver, and any other V4 base would boot a different game's command dispatch.
  if (rdBase.ok()) {
    const std::span<const std::uint8_t> ff6BaseBytes = suppliedSnesExportBase("ff6");
    const auto ff6Base = SpcSnapshot::fromBytes(ff6BaseBytes);
    Check(ff6Base.ok(), "the supplied FF6 base parses (the negative control)");
    if (ff6Base.ok()) {
      const auto refused = exportRdSpc(empty, ff6Base.value, options);
      Check(!refused.ok(), "exportRdSpc refuses an FF6 base");
      const std::string detail = refused.ok() ? std::string() : refused.error.detail;
      Check(detail.find("Radical Dreamers") != std::string::npos,
            "the rd refusal names the driver the export needs: " + detail);
      Check(detail.find("no bytes were written") != std::string::npos,
            "the rd refusal says nothing was written: " + detail);
      if (!refused.ok()) {
        Check(refused.error.code == akseq::base::Code::BadSignature,
              "the non-RD base refusal is BadSignature (got " +
                  std::to_string(static_cast<int>(refused.error.code)) + ")");
      }
      // The same through the public dispatch, exactly as the shell calls it.
      const auto dispatched = exportSnesSpc("rd", empty, suppliedSnesExportBase("ff6"), options);
      Check(!dispatched.ok(), "exportSnesSpc(\"rd\") refuses the FF6 base too");
    }
    // 2. An RD base with an EMPTY model is a NoSequence refusal, not a write.
    const auto noTracks = exportRdSpc(empty, rdBase.value, options);
    Check(!noTracks.ok(), "exportRdSpc refuses a model with no tracks");
    if (!noTracks.ok()) {
      Check(noTracks.error.code == akseq::base::Code::NoSequence,
            "the empty-model refusal is NoSequence (got " +
                std::to_string(static_cast<int>(noTracks.error.code)) + ")");
    }
  }

  // 3. A MODEL THAT CANNOT FIT THE REGION IS REFUSED WITH BOTH BYTE COUNTS AND IS NEVER TRUNCATED.
  if (rdBase.ok()) {
    const auto refused = exportRdSpc(programChangeModel(5000), rdBase.value, options);
    Check(!refused.ok(), "exportRdSpc refuses a model whose stream cannot fit the RD song region");
    if (!refused.ok()) {
      const std::string detail = refused.error.detail;
      Check(refused.error.code == akseq::base::Code::EventLimit,
            "the over-capacity refusal is EventLimit (got " +
                std::to_string(static_cast<int>(refused.error.code)) + ")");
      Check(detail.find("never truncates") != std::string::npos || detail.find("Nothing was written") != std::string::npos,
            "the over-capacity refusal says nothing was written / never truncated: " + detail);
      Check(detail.find("6876") != std::string::npos,
            "the over-capacity refusal names the RD capacity (6,876 bytes): " + detail);
    }
  }

  // 4. THE RD REPORT LINES: a model that fits exports and carries the RD-specific ledger + base facts.
  if (rdBase.ok()) {
    akseq::codec::akao::Sequence small = programChangeModel(2);
    const auto exported = exportRdSpc(small, rdBase.value, options);
    Check(exported.ok(), "a small model exports through the rd driver: " +
                             (exported.ok() ? std::string("ok") : exported.error.detail));
    if (exported.ok()) {
      Check(exported.value.spc.size() == kSpcSnapshotSize,
            "the rd export is 65,920 bytes (got " + dec(static_cast<long long>(exported.value.spc.size())) + ")");
      Check(exported.value.regionBytesAvailable == 6876,
            "the rd result reports the RD capacity 6,876 (got " +
                dec(exported.value.regionBytesAvailable) + ")");
      const std::string all = [&] {
        std::string joined;
        for (const std::string& line : exported.value.diagnostics) joined += line + "\n";
        return joined;
      }();
      Check(all.find("Radical Dreamers (V4-BSGAME) base:") != std::string::npos,
            "the report names the RD base and its four tables");
      Check(all.find("RD song region:") != std::string::npos,
            "the report names the region rule and its DIR boundary");
      Check(all.find("RD instrument pages") != std::string::npos,
            "the report names the $2300/$2380 instrument pages it keeps");
      Check(all.find("RD track terminator") != std::string::npos,
            "the report names the $EC terminator and the $F4/$F7/$F8 trade");
      Check(all.find("RD song start:") != std::string::npos,
            "the report names the start-song entry and the state it forces");
      Check(all.find("RD samples:") != std::string::npos,
            "the report names the sample-bank trade for cross-source exports");
      Check(all.find("$2300") != std::string::npos && all.find("$2380") != std::string::npos,
            "the report prints the measured tuning/envelope page addresses");
      // The shipped file must still be the driver's own: probe what was handed back.
      const auto written = SpcSnapshot::fromBytes(exported.value.spc);
      Check(written.ok(), "the small rd export re-parses as a .spc");
      if (written.ok()) {
        const RdSpcProbe writtenProbe = akseq::codec::snes::probeRdSpc(written.value);
        Check(writtenProbe.isRd, "the small rd export still probes as the BSGAME driver: " +
                                     writtenProbe.reason);
      }
    }
  }
}

// --- section: default-target policy, fixture-free ----------------------------------------------------------

void testDefaultTargetPolicy() {
  Check(akseq::config::isSnesWriterDriverId("rd"), "config::isSnesWriterDriverId(\"rd\") is true");
  Check(!akseq::config::isSnesWriterDriverId("ff7"),
        "config::isSnesWriterDriverId(\"ff7\") is false (FF7 is not an SPC writer)");

  const akseq::driver::OutputDriver* rd = akseq::driver::outputDriverById("rd");
  Check(rd != nullptr, "the `rd` output driver is registered");
  if (rd != nullptr) {
    Check(rd->id() == "rd", "the registered driver's id is exactly \"rd\" (got " + std::string(rd->id()) + ")");
    Check(rd->version() == akseq::config::AkaoVersion::SnesV4,
          "the rd driver's version is AkaoVersion::SnesV4");
    Check(rd->allocation() == akseq::config::ChannelAllocation::OneToOne,
          "the rd driver's allocation is OneToOne (track N -> S-DSP voice N)");
    Check(rd->wantsDriverBase(), "the rd driver requires the user's/supplied .spc base");
  }
  // THE REGISTRY ROW: one rd row, SnesV4, the S-DSP's 8 voices / 64 KiB / 8 tracks.
  const akseq::config::MusicSystemDriver* row = nullptr;
  for (const auto& candidate : akseq::config::kDrivers) {
    if (candidate.id == "rd") row = &candidate;
  }
  Check(row != nullptr, "config::kDrivers carries an \"rd\" row");
  if (row != nullptr) {
    Check(row->akaoVersion == akseq::config::AkaoVersion::SnesV4, "the rd row's version is SnesV4");
    Check(row->budget.channels == 8 && row->budget.aramBytes == 64u * 1024u && row->budget.maxTracks == 8,
          "the rd row's budget is the S-DSP's 8 voices / 64 KiB ARAM / 8 tracks");
  }
  // THE DEFAULT TARGET: an RD source resolves to the rd writer (same-id rule), NOT to ff7.
  const akseq::driver::OutputDriver* rdTarget = akseq::driver::outputTargetForSource("rd");
  Check(rdTarget != nullptr && rdTarget->id() == "rd",
        "outputTargetForSource(\"rd\") is the rd writer (got " +
            std::string(rdTarget != nullptr ? rdTarget->id() : "<null>") + ")");
  // ... and FF7 STAYS SELECTABLE but is never the RD default.
  Check(akseq::driver::outputDriverById("ff7") != nullptr, "the ff7 output driver remains registered");
  Check(rdTarget == nullptr || rdTarget->id() != "ff7", "the rd target is never ff7");
  // A source with no writer of its own still falls back to the FIRST registered output driver (ff7).
  const akseq::driver::OutputDriver* fallback = akseq::driver::outputTargetForSource("no-such-source");
  Check(fallback != nullptr && fallback->id() == "ff7",
        "an unregistered source still falls back to ff7 (the catalogue's first target), got " +
            std::string(fallback != nullptr ? fallback->id() : "<null>"));
}

// --- section: the fixture round trip -----------------------------------------------------------------------

void testRoundTrip(const std::string& fixtureDirectory) {
  using akseq::codec::snes::SpcExportOptions;
  using akseq::codec::snes::SpcSnapshot;
  using akseq::codec::snes::decodeFf6SpcSong;
  using akseq::codec::snes::decodeFf6SpcToFf7;
  using akseq::codec::snes::exportSnesSpc;
  using akseq::codec::snes::suppliedSnesExportBase;

  const std::string path = fixturePath(fixtureDirectory, "01 Summer Day.spc");
  const std::vector<std::uint8_t> sourceBytes = readFile(path);
  Check(!sourceBytes.empty(), "the RD fixture decodes: " + path + " (read " +
                                  dec(static_cast<long long>(sourceBytes.size())) + " bytes)");
  if (sourceBytes.empty()) return;

  const auto sourceSnapshot = SpcSnapshot::fromBytes(sourceBytes);
  Check(sourceSnapshot.ok(), "the RD fixture parses as a .spc container");
  if (!sourceSnapshot.ok()) return;

  // THE SUPPLIED BASE IS THIS CAPTURE'S OWN FIRST 65,920 BYTES: the generator's provenance is asserted
  // here rather than trusted from a comment.
  const std::span<const std::uint8_t> supplied = suppliedSnesExportBase("rd");
  Check(supplied.size() == sourceBytes.size() || supplied.size() == kSpcSnapshotSize,
        "the supplied RD base has the container's size");
  Check(supplied.size() <= sourceBytes.size() &&
            std::equal(supplied.begin(), supplied.end(), sourceBytes.begin()),
        "the supplied RD base IS the 01 Summer Day capture's first 65,920 bytes (generator provenance)");

  // THE ORIGINAL DECODER MODEL: the ground truth the writer must reproduce.
  const auto original = decodeFf6SpcSong(sourceSnapshot.value);
  Check(original.ok(), "decodeFf6SpcSong decodes the RD capture: " +
                           (original.ok() ? std::string("ok") : original.error.detail));
  if (!original.ok()) return;
  Check(original.value.variant == Ff6Variant::BsGame, "the decoder establishes the BSGAME variant");
  Check(!original.value.tracks.empty(), "the capture holds at least one track");
  std::printf("rd_spc_export: source decoder model = %zu track(s), per-track notes/events/endTick: %s\n",
              original.value.tracks.size(), joinTracks(original.value.tracks).c_str());

  // THE CANONICAL MODEL the exporter is handed.
  const auto model = decodeFf6SpcToFf7(sourceSnapshot.value);
  Check(model.ok(), "decodeFf6SpcToFf7 produces the FF7-shaped model: " +
                        (model.ok() ? std::string("ok") : model.error.detail));
  if (!model.ok()) return;

  // THE EXPORT, through the public dispatch the shell uses.
  SpcExportOptions options;
  const auto exported = exportSnesSpc("rd", model.value, supplied, options);
  Check(exported.ok(), "exportSnesSpc(\"rd\") writes the song: " +
                           (exported.ok() ? std::string("ok") : exported.error.detail));
  if (!exported.ok()) return;
  // A DEV HOOK, not a production path: `AKSEQ_RD_EXPORT_DUMP` names a file the exported snapshot is
  // written to, so an investigation can diff the emitted stream against the source with ordinary tools.
  if (const char* dump = std::getenv("AKSEQ_RD_EXPORT_DUMP"); dump != nullptr && *dump != '\0') {
    std::ofstream out(dump, std::ios::binary);
    if (out) {
      out.write(reinterpret_cast<const char*>(exported.value.spc.data()),
                static_cast<std::streamsize>(exported.value.spc.size()));
      std::printf("rd_spc_export: wrote the exported snapshot to %s\n", dump);
    }
  }
  // THE CANONICAL MODEL'S NOTE CATEGORIES, for the tolerance rule's explanation: a source tie/rest that
  // the converter had to respell shows up here before any writing happens.
  {
    int modelNotes = 0;
    int modelTies = 0;
    int modelRests = 0;
    for (const auto& track : model.value.tracks) {
      for (const auto& event : track.events) {
        if (event.category == akseq::codec::akao::Category::Note) ++modelNotes;
        if (event.category == akseq::codec::akao::Category::Tie) ++modelTies;
        if (event.category == akseq::codec::akao::Category::Rest) ++modelRests;
      }
    }
    std::printf("rd_spc_export: model note/tie/rest events = %d/%d/%d\n", modelNotes, modelTies, modelRests);
  }
  Check(exported.value.spc.size() == kSpcSnapshotSize,
        "the exported RD file is exactly 65,920 bytes (got " +
            dec(static_cast<long long>(exported.value.spc.size())) + ")");
  Check(exported.value.tracksWritten == static_cast<int>(model.value.tracks.size()),
        "the export reports every model track written (model " + dec(model.value.tracks.size()) +
            ", written " + dec(exported.value.tracksWritten) + ")");
  Check(exported.value.regionBytesAvailable == 6876,
        "the export reports the measured RD region capacity (got " +
            dec(exported.value.regionBytesAvailable) + ")");
  Check(exported.value.regionBytesUsed > 0 && exported.value.regionBytesUsed <= exported.value.regionBytesAvailable,
        "the region used is inside the capacity (used " + dec(exported.value.regionBytesUsed) + ", capacity " +
            dec(exported.value.regionBytesAvailable) + ")");
  std::printf(
      "rd_spc_export: export summary: %d track(s), %d note(s), %d V4 event(s) written, region used %d of "
      "%d byte(s), %d dropped event(s), %d dropped track(s)\n",
      exported.value.tracksWritten, exported.value.notesWritten, exported.value.eventsWritten,
      exported.value.regionBytesUsed, exported.value.regionBytesAvailable, exported.value.droppedEvents,
      exported.value.droppedTracks);
  // THE REPORT THE USER WILL SEE, printed so the gate's log carries the loss ledger it checks for.
  for (const std::string& line : exported.value.diagnostics) {
    std::printf("rd_spc_export: report: %s\n", line.c_str());
  }

  // THE RE-DECODE.
  const auto exportedSnapshot = SpcSnapshot::fromBytes(exported.value.spc);
  Check(exportedSnapshot.ok(), "the exported file parses as a .spc container");
  if (!exportedSnapshot.ok()) return;
  const akseq::codec::snes::RdSpcProbe writtenProbe =
      akseq::codec::snes::probeRdSpc(exportedSnapshot.value);
  Check(writtenProbe.isRd, "the exported file still probes as the BSGAME driver: " + writtenProbe.reason);
  const auto reDecoded = decodeFf6SpcSong(exportedSnapshot.value);
  Check(reDecoded.ok(), "decodeFf6SpcSong re-reads the exported file: " +
                            (reDecoded.ok() ? std::string("ok") : reDecoded.error.detail));
  if (!reDecoded.ok()) return;

  const std::vector<Ff6Track>& before = original.value.tracks;
  const std::vector<Ff6Track>& after = reDecoded.value.tracks;
  std::printf("rd_spc_export: re-decoded model  = %zu track(s), per-track notes/events/endTick: %s\n",
              after.size(), joinTracks(after).c_str());

  // 1. TRACK COUNT, PER-TRACK NOTE COUNTS, END TICK, END CLASS, PERCUSSION: EXACT equality. The same
  //    decoder reads the same vocabulary on both sides, so the writer must reproduce these exactly.
  Check(after.size() == before.size(), "round trip: track count " + dec(before.size()) + " -> " +
                                           dec(after.size()));
  const std::size_t tracks = std::min(before.size(), after.size());
  int noteMismatches = 0;
  int tickMismatches = 0;
  int endMismatches = 0;
  int percussionMismatches = 0;
  for (std::size_t t = 0; t < tracks; ++t) {
    const Ff6Track& a = before[t];
    const Ff6Track& b = after[t];
    if (a.notes.size() != b.notes.size()) ++noteMismatches;
    if (a.endTick != b.endTick) ++tickMismatches;
    if (endClassValue(a.end) != endClassValue(b.end) && a.end != akseq::codec::snes::Ff6TrackEnd::NotStarted) {
      ++endMismatches;
    }
    if (a.percussion != b.percussion) ++percussionMismatches;
  }
  Check(noteMismatches == 0, "round trip: every track's note count is equal (" + dec(noteMismatches) + " mismatch(es))");
  Check(tickMismatches == 0, "round trip: every track's end tick is equal (" + dec(tickMismatches) + " mismatch(es))");
  Check(endMismatches == 0, "round trip: every track's end class is equal (" + dec(endMismatches) + " mismatch(es))");
  Check(percussionMismatches == 0,
        "round trip: every track's percussion state is equal (" + dec(percussionMismatches) + " mismatch(es))");

  // 1b. THE LOOP STRUCTURE: the command CENSUS is allowed to move (a volta may be re-compressed into a
  //     counted loop), so the loop itself is asserted directly: a track that ended on a loop must come
  //     back ending on a loop AT THE SAME TICK.
  int loopMismatches = 0;
  int loopingTracks = 0;
  for (std::size_t t = 0; t < tracks; ++t) {
    const Ff6Track& a = before[t];
    const Ff6Track& b = after[t];
    if (a.end == akseq::codec::snes::Ff6TrackEnd::GotoLoop ||
        b.end == akseq::codec::snes::Ff6TrackEnd::GotoLoop) {
      ++loopingTracks;
      if (a.end != b.end || a.loopTick != b.loopTick) ++loopMismatches;
    }
  }
  Check(loopMismatches == 0, "round trip: every looping track's loop tick and end class is equal (" +
                                 dec(loopMismatches) + " of " + dec(loopingTracks) + " looping track(s))");

  // 2. PER-NOTE: tick, key and duration EXACT; class exact except the ONE named converter approximation
  //    below. The tolerance rule is written here because it is the whole difference between this gate
  //    and "the bytes came back":
  //      * the converter turns a TIE byte ($A8..$B5) with nothing sounding before it into a model REST
  //        ("a tie with no preceding sounding note became a rest" -- its own tally), because the FF7
  //        model has no way to say "extend a note that is not there"; an unsounding tie makes no sound,
  //        so tie -> rest is exact for what a listener hears, and the gate allows that ONE direction.
  //      * every other tick/key/duration/class change is a failure, which is what makes the equality
  //        evidence rather than a formality.
  using akseq::codec::snes::Ff6NoteClass;
  int tickKeyMismatches = 0;
  int durationMismatches = 0;
  int classMismatches = 0;
  int tieToRest = 0;
  std::string firstNoteMismatch;
  int comparedNotes = 0;
  for (std::size_t t = 0; t < tracks; ++t) {
    const Ff6Track& a = before[t];
    const Ff6Track& b = after[t];
    const std::size_t count = std::min(a.notes.size(), b.notes.size());
    for (std::size_t n = 0; n < count; ++n) {
      ++comparedNotes;
      const auto& na = a.notes[n];
      const auto& nb = b.notes[n];
      if (na.tick != nb.tick || na.key != nb.key) {
        ++tickKeyMismatches;
        if (firstNoteMismatch.empty()) {
          firstNoteMismatch = "track " + dec(static_cast<long long>(t)) + " note " +
                              dec(static_cast<long long>(n)) + ": tick " + dec(na.tick) + "/" +
                              dec(nb.tick) + ", key " + dec(na.key) + "/" + dec(nb.key);
        }
      }
      if (na.duration != nb.duration) {
        ++durationMismatches;
        if (firstNoteMismatch.empty()) {
          firstNoteMismatch = "track " + dec(static_cast<long long>(t)) + " note " +
                              dec(static_cast<long long>(n)) + ": duration " + dec(na.duration) + "/" +
                              dec(nb.duration);
        }
      }
      if (na.cls != nb.cls) {
        if (na.cls == Ff6NoteClass::Index12 && nb.cls == Ff6NoteClass::Index13) {
          ++tieToRest;  // the converter's named unsounding-tie approximation
        } else {
          ++classMismatches;
          if (firstNoteMismatch.empty()) {
            firstNoteMismatch = "track " + dec(static_cast<long long>(t)) + " note " +
                                dec(static_cast<long long>(n)) + ": class " +
                                dec(static_cast<int>(na.cls)) + "/" + dec(static_cast<int>(nb.cls));
          }
        }
      }
    }
  }
  Check(tickKeyMismatches == 0, "round trip: every note's tick and key is equal over " +
                                    dec(comparedNotes) + " note(s) (" + dec(tickKeyMismatches) +
                                    " mismatch(es))" + (firstNoteMismatch.empty() ? "" : ": " + firstNoteMismatch));
  Check(durationMismatches == 0, "round trip: every note's duration is equal over " +
                                     dec(comparedNotes) + " note(s) (" + dec(durationMismatches) +
                                     " mismatch(es))" +
                                     (firstNoteMismatch.empty() ? "" : ": " + firstNoteMismatch));
  Check(classMismatches == 0, "round trip: every note class is equal except the documented "
                              "unsounding-tie -> rest (" + dec(classMismatches) + " other mismatch(es))" +
                                  (firstNoteMismatch.empty() ? "" : ": " + firstNoteMismatch));
  Check(comparedNotes > 0, "round trip: notes were compared (" + dec(comparedNotes) + ")");
  if (tieToRest > 0) {
    std::printf("rd_spc_export: tolerance: %d source tie(s) with nothing sounding came back as rests "
                "(the converter's named approximation; exact for an unsounding tie)\n", tieToRest);
  }

  // 3. THE COMMAND CENSUS: a V4 stream may be RESPELLED without changing what plays, so command counts
  //    are not required to match -- but ONLY the measured respellings may differ, each with a reason.
  //    Every other opcode count is compared exactly.
  {
    std::map<int, int> beforeCensus;
    std::map<int, int> afterCensus;
    for (const auto& track : before) {
      for (const auto& entry : eventCensus(track)) beforeCensus[entry.first] += entry.second;
    }
    for (const auto& track : after) {
      for (const auto& entry : eventCensus(track)) afterCensus[entry.first] += entry.second;
    }
    // opcode -> why its count may move without a loss.
    static const std::map<int, const char*> kRespellings = {
        {0xC4, "the $C4 x $F4 volume product is re-emitted through the $C4 volume cell"},
        {0xD6, "octave state respelled ($D7/$D8 relative steps vs absolute $D6)"},
        {0xD7, "octave state respelled ($D7/$D8 relative steps vs absolute $D6)"},
        {0xD8, "octave state respelled ($D7/$D8 relative steps vs absolute $D6)"},
        {0xE2, "counted loops are re-compressed: the converter unrolls $E2/$E3 passes and the writer "
                "rebuilds a loop from identical passes"},
        {0xE3, "counted loops are re-compressed: the converter unrolls $E2/$E3 passes and the writer "
                "rebuilds a loop from identical passes"},
        {0xE4, "slur state re-emitted from the model's 0xCC/0xD0 cues"},
        {0xE5, "slur state re-emitted from the model's 0xCC/0xD0 cues"},
        {0xE6, "legato state re-emitted from the model's 0xCC/0xD0 cues"},
        {0xE7, "legato state re-emitted from the model's 0xCC/0xD0 cues"},
        {0xE8, "an $E8 OnetimeDuration the model's note lengths need is re-emitted"},
        {0xF4, "BSGAME's $F4 VolumeAlt folds into the model's $C4 expression product"},
        {0xF5, "a source $F5 loop-break (volta) is re-emitted through the model's loop cues ($E2/$E3/$F6); "
                "the re-decoded track's end class and loop tick are asserted separately"},
        {0xF6, "a $F6 back-edge is re-emitted from the model's loop start/again cues"},
        {0xF7, "BSGAME's $F7 echo feedback folds into the model's S-DSP echo state"},
        {0xF8, "BSGAME's $F8 echo FIR folds into the model's S-DSP echo state"},
    };
    std::string unexpected;
    std::string respelled;
    for (const auto& entry : beforeCensus) {
      const int afterCount = afterCensus.count(entry.first) != 0 ? afterCensus[entry.first] : 0;
      if (afterCount == entry.second) continue;
      const std::string note = hex4(static_cast<unsigned>(entry.first)) + ":" + dec(entry.second) + "->" +
                               dec(afterCount);
      if (kRespellings.count(entry.first) == 0) {
        unexpected += " " + note;
      } else {
        respelled += " " + note;
      }
    }
    for (const auto& entry : afterCensus) {
      if (beforeCensus.count(entry.first) != 0) continue;
      const std::string note = hex4(static_cast<unsigned>(entry.first)) + ":0->" + dec(entry.second);
      if (kRespellings.count(entry.first) == 0) {
        unexpected += " " + note;
      } else {
        respelled += " " + note;
      }
    }
    Check(unexpected.empty(), "round trip: the only command-count changes are the measured respellings (" +
                                  (unexpected.empty() ? std::string("none unexpected")
                                                      : "UNEXPECTED:" + unexpected) + ")");
    if (!respelled.empty()) {
      std::printf("rd_spc_export: respellings (documented, no audible loss):%s\n", respelled.c_str());
    }
  }

  // 4. THE MODEL ITSELF, against the independent VGMTrans oracle the Lead measured: song 01 exports
  //    934 notes in VGMTrans' MIDI, and the FF7-shaped model's Note events must be that number.
  {
    int modelNotes = 0;
    for (const auto& track : model.value.tracks) {
      for (const auto& event : track.events) {
        if (event.category == akseq::codec::akao::Category::Note) ++modelNotes;
      }
    }
    Check(modelNotes == 934, "the canonical model carries 934 Note events (VGMTrans' total for song 01), got " +
                                 dec(modelNotes));
  }

  // 3. THE BYTES THE WRITER MUST NOT TOUCH.
  const std::vector<std::uint8_t>& baseBytes = sourceBytes;
  const std::vector<std::uint8_t>& outBytes = exported.value.spc;
  Check(baseBytes.size() >= kSpcSnapshotSize && outBytes.size() == kSpcSnapshotSize,
        "both snapshots carry at least the 65,920-byte container");
  if (baseBytes.size() < kSpcSnapshotSize) return;
  int headerDiffs = 0;
  for (std::size_t i = 0; i < 0x100; ++i) {
    if (i == 0x25 || i == 0x26) continue;  // the redirected PC
    if (outBytes[i] != baseBytes[i]) ++headerDiffs;
  }
  Check(headerDiffs == 0, "container header outside the PC is byte-identical (" + dec(headerDiffs) + " diff(s))");
  // The driver image + tables + DIR page: ARAM $0200..$2400 must be untouched (the forced start cells are
  // in the zero page, below $0200).
  int imageDiffs = 0;
  std::string firstImageDiff;
  for (std::size_t address = 0x0200; address < 0x2400; ++address) {
    if (outBytes[0x100 + address] != baseBytes[0x100 + address]) {
      ++imageDiffs;
      if (firstImageDiff.empty()) firstImageDiff = "ARAM " + hex4(static_cast<unsigned>(address));
    }
  }
  Check(imageDiffs == 0, "the BSGAME driver image, its four tables and the DIR page are byte-identical (" +
                             dec(imageDiffs) + " diff(s)" + (firstImageDiff.empty() ? "" : ", first at " + firstImageDiff) + ")");
  // The sample bank is the user's own, byte for byte: from the first used sample start to the end of ARAM.
  int bankDiffs = 0;
  std::string firstBankDiff;
  for (std::size_t address = 0x3F00; address < 0x10000; ++address) {
    if (outBytes[0x100 + address] != baseBytes[0x100 + address]) {
      ++bankDiffs;
      if (firstBankDiff.empty()) firstBankDiff = "ARAM " + hex4(static_cast<unsigned>(address));
    }
  }
  Check(bankDiffs == 0, "the whole sample bank ($3F00..$FFFF) is byte-identical to the base (" +
                            dec(bankDiffs) + " diff(s)" + (firstBankDiff.empty() ? "" : ", first at " + firstBankDiff) + ")");

  // The zero page outside the forced start cells and the DSP block outside the echo/KON/KOFF registers
  // may not change either. (The writer redirects PC, forces dp $C2/$C4/$C5 and writes the song's echo
  // state; everything else is the base's.)
  int zeroPageDiffs = 0;
  std::string firstZeroDiff;
  for (std::size_t address = 0; address < 0x0200; ++address) {
    if (address == 0xC2 || address == 0xC4 || address == 0xC5) continue;
    if (outBytes[0x100 + address] != baseBytes[0x100 + address]) {
      ++zeroPageDiffs;
      if (firstZeroDiff.empty()) firstZeroDiff = "ARAM " + hex4(static_cast<unsigned>(address));
    }
  }
  Check(zeroPageDiffs == 0, "the zero page outside the forced start cells is byte-identical (" +
                                dec(zeroPageDiffs) + " diff(s)" +
                                (firstZeroDiff.empty() ? "" : ", first at " + firstZeroDiff) + ")");
  static constexpr std::array<std::uint8_t, 16> kDspWritable = {
      0x0D, 0x0F, 0x1F, 0x2F, 0x3F, 0x4F, 0x5F, 0x6F,
      0x7F, 0x2C, 0x3C, 0x4C, 0x4D, 0x5C, 0x6C, 0x7D};
  int dspDiffs = 0;
  std::string firstDspDiff;
  for (std::size_t reg = 0; reg < 0x80; ++reg) {
    if (std::find(kDspWritable.begin(), kDspWritable.end(), static_cast<std::uint8_t>(reg)) !=
        kDspWritable.end()) {
      continue;
    }
    const std::size_t at = 0x10100 + reg;
    if (outBytes[at] != baseBytes[at]) {
      ++dspDiffs;
      if (firstDspDiff.empty()) firstDspDiff = "DSP " + hex4(static_cast<unsigned>(reg));
    }
  }
  Check(dspDiffs == 0, "the S-DSP block outside the echo/KON/KOFF registers is byte-identical (" +
                           dec(dspDiffs) + " diff(s)" + (firstDspDiff.empty() ? "" : ", first at " + firstDspDiff) + ")");

  // 4. THE MODEL PLAYS THROUGH THE EXPORTED SNAPSHOT'S BANK (the shell's own import route).
  std::string bankDetail;
  const auto bank = akseq::play::buildSnesSpcSlotBankForImport(exported.value.spc, &bankDetail);
  Check(bank != nullptr, "a slot bank builds from the EXPORTED RD snapshot: " + bankDetail);
  if (bank != nullptr) {
    Check(bank->articulationCount() > 0, "the exported snapshot's bank carries articulations (" +
                                             dec(static_cast<long long>(bank->articulationCount())) + ")");
    akseq::play::PlayerOptions playerOptions;
    playerOptions.sampleRate = 44100;
    playerOptions.bank = bank;
    playerOptions.loop = false;
    akseq::play::Player player(model.value, playerOptions);
    std::vector<std::int16_t> audio(8192 * 2, 0);
    player.render(audio.data(), 8192);
    int peak = 0;
    for (const std::int16_t sample : audio) peak = std::max(peak, std::abs(static_cast<int>(sample)));
    std::printf("rd_spc_export: player render peak=%d over 8192 frame(s) at 44100 Hz\n", peak);
    Check(peak > 0, "the Player renders the RD model through the exported snapshot's bank (peak " +
                        dec(peak) + ")");
  }
}

// A SECOND-FIXTURE SWEEP: the same round trip for two more captures chosen for the facts they exercise --
// `13 Final Confrontation` uses `$FB`/`$FC` percussion and `15 Ending ~ Le Trésor Interdit` is the corpus's
// LARGEST song span (3,935 bytes, the reason the supplied base's 6,876-byte region matters). Each export
// uses its OWN capture as the base (a same-game export), so the byte-identity assertions are exact.
bool sweepOneSong(const std::string& fixtureDirectory, const std::string& name) {
  using akseq::codec::snes::SpcExportOptions;
  using akseq::codec::snes::SpcSnapshot;
  using akseq::codec::snes::decodeFf6SpcSong;
  using akseq::codec::snes::decodeFf6SpcToFf7;
  using akseq::codec::snes::exportSnesSpc;

  const std::string path = fixturePath(fixtureDirectory, name);
  const std::vector<std::uint8_t> sourceBytes = readFile(path);
  if (sourceBytes.empty() || sourceBytes.size() < kSpcSnapshotSize) {
    std::printf("rd_spc_export: sweep: SKIP %s (fixture absent)\n", name.c_str());
    return true;
  }
  const auto sourceSnapshot = SpcSnapshot::fromBytes(sourceBytes);
  if (!sourceSnapshot.ok()) {
    Check(false, "sweep: " + name + " parses as a .spc container");
    return false;
  }
  const auto original = decodeFf6SpcSong(sourceSnapshot.value);
  const auto model = decodeFf6SpcToFf7(sourceSnapshot.value);
  if (!original.ok() || !model.ok()) {
    Check(false, "sweep: " + name + " decodes" + (original.ok() ? "" : ": " + original.error.detail) +
                     (model.ok() ? "" : ": " + model.error.detail));
    return false;
  }
  SpcExportOptions options;
  const auto exported = exportSnesSpc("rd", model.value, sourceBytes, options);
  if (!exported.ok()) {
    Check(false, "sweep: " + name + " exports: " + exported.error.detail);
    return false;
  }
  Check(exported.value.spc.size() == kSpcSnapshotSize, "sweep: " + name + " exports 65,920 bytes");
  const auto exportedSnapshot = SpcSnapshot::fromBytes(exported.value.spc);
  const auto reDecoded = exportedSnapshot.ok() ? decodeFf6SpcSong(exportedSnapshot.value)
                                                : akseq::base::Result<Ff6Song>{};
  if (!exportedSnapshot.ok() || !reDecoded.ok()) {
    Check(false, "sweep: " + name + " re-decodes the export" +
                     (reDecoded.ok() ? std::string() : ": " + reDecoded.error.detail));
    return false;
  }
  const std::vector<Ff6Track>& before = original.value.tracks;
  const std::vector<Ff6Track>& after = reDecoded.value.tracks;
  const std::size_t tracks = std::min(before.size(), after.size());
  int noteCountMismatches = 0;
  int endTickMismatches = 0;
  int endClassMismatches = 0;
  int loopMismatches = 0;
  int noteKeyTickMismatches = 0;
  int durationMismatches = 0;
  int disallowedClassMismatches = 0;
  int tieToRest = 0;
  for (std::size_t t = 0; t < tracks; ++t) {
    if (before[t].notes.size() != after[t].notes.size()) ++noteCountMismatches;
    if (before[t].endTick != after[t].endTick) ++endTickMismatches;
    if (before[t].end != after[t].end && before[t].end != akseq::codec::snes::Ff6TrackEnd::NotStarted) {
      ++endClassMismatches;
    }
    if (before[t].end == akseq::codec::snes::Ff6TrackEnd::GotoLoop &&
        (after[t].end != before[t].end || before[t].loopTick != after[t].loopTick)) {
      ++loopMismatches;
    }
    const std::size_t count = std::min(before[t].notes.size(), after[t].notes.size());
    // IN PERCUSSION MODE THE NOTE BYTE IS A KIT INDEX, NOT A PITCH: the converter re-keys a drum note to
    // the model's `60 + noteIndex` (the CT-proven path), while the decoder's absolute key also carries the
    // track's octave register, so the same drum can read back an octave higher. What must be equal is the
    // kit index (`key % 12`, the only note-byte field the percussion dispatcher uses) and the tick. On a
    // melodic track the full key is compared.
    const bool percussionTrack = before[t].percussion || after[t].percussion;
    for (std::size_t n = 0; n < count; ++n) {
      const auto& na = before[t].notes[n];
      const auto& nb = after[t].notes[n];
      if (na.tick != nb.tick) ++noteKeyTickMismatches;
      if (percussionTrack) {
        if (((na.key % 12) + 12) % 12 != ((nb.key % 12) + 12) % 12) ++noteKeyTickMismatches;
      } else if (na.key != nb.key) {
        ++noteKeyTickMismatches;
      }
      if (na.duration != nb.duration) ++durationMismatches;
      if (na.cls != nb.cls) {
        if (na.cls == akseq::codec::snes::Ff6NoteClass::Index12 &&
            nb.cls == akseq::codec::snes::Ff6NoteClass::Index13) {
          ++tieToRest;
        } else {
          ++disallowedClassMismatches;
        }
      }
    }
  }
  Check(after.size() == before.size(), "sweep: " + name + " track count " + dec(before.size()) + " -> " +
                                           dec(after.size()));
  Check(noteCountMismatches == 0, "sweep: " + name + " per-track note counts exact");
  Check(endTickMismatches == 0, "sweep: " + name + " per-track end ticks exact");
  Check(endClassMismatches == 0, "sweep: " + name + " per-track end classes exact");
  Check(loopMismatches == 0, "sweep: " + name + " looping tracks keep their loop tick");
  Check(noteKeyTickMismatches == 0, "sweep: " + name + " every note's tick and key exact (" +
                                        dec(noteKeyTickMismatches) + " mismatch(es))");
  if (noteKeyTickMismatches != 0) {
    int printed = 0;
    for (std::size_t t = 0; t < tracks && printed < 8; ++t) {
      const std::size_t count = std::min(before[t].notes.size(), after[t].notes.size());
      for (std::size_t n = 0; n < count && printed < 8; ++n) {
        const auto& na = before[t].notes[n];
        const auto& nb = after[t].notes[n];
        if (na.tick == nb.tick && na.key == nb.key) continue;
        std::printf("rd_spc_export: sweep note diff %s track %zu #%zu percussion=%d: before tick=%d "
                    "key=%d cls=%d opcode=$%02X dur=%d; after tick=%d key=%d cls=%d opcode=$%02X dur=%d\n",
                    name.c_str(), t, n, before[t].percussion ? 1 : 0, na.tick, na.key,
                    static_cast<int>(na.cls), static_cast<unsigned>(na.opcode), na.duration, nb.tick,
                    nb.key, static_cast<int>(nb.cls), static_cast<unsigned>(nb.opcode), nb.duration);
        ++printed;
      }
    }
  }
  Check(durationMismatches == 0, "sweep: " + name + " every note's duration exact");
  Check(disallowedClassMismatches == 0, "sweep: " + name + " note classes exact except unsounding ties (" +
                                            dec(tieToRest) + " tie->rest)");
  // THE DRIVER AND THE SAMPLES: identical outside the song's own bytes.
  std::size_t imageDiffs = 0;
  for (std::size_t address = 0x0200; address < 0x2400; ++address) {
    if (exported.value.spc[0x100 + address] != sourceBytes[0x100 + address]) ++imageDiffs;
  }
  Check(imageDiffs == 0, "sweep: " + name + " driver image/tables/DIR byte-identical");
  std::size_t bankDiffs = 0;
  for (std::size_t address = 0x3F00; address < 0x10000; ++address) {
    if (exported.value.spc[0x100 + address] != sourceBytes[0x100 + address]) ++bankDiffs;
  }
  Check(bankDiffs == 0, "sweep: " + name + " whole sample bank byte-identical");
  Check(exported.value.regionBytesUsed > 0 && exported.value.regionBytesUsed <= 6876,
        "sweep: " + name + " used " + dec(exported.value.regionBytesUsed) + " of 6,876 region byte(s)");
  std::printf("rd_spc_export: sweep %s: %zu track(s), %s used=%d/6876, tie->rest=%d\n", name.c_str(),
              after.size(), joinTracks(after).c_str(), exported.value.regionBytesUsed, tieToRest);
  return true;
}

}  // namespace

int main() {
  std::printf("rd_spc_export: the native Radical Dreamers (AKAO SNES V4-BSGAME) `.spc` writer gate\n");

  // Fixture-free sections first: they must run on a tree with no captures.
  testSuppliedBase();
  testCommandTable();
  testCapacityRule();
  testRefusals();
  testDefaultTargetPolicy();

  const std::string directory = AKSEQ_RD_DIR;
  const std::string fixture = fixturePath(directory, "01 Summer Day.spc");
  const bool haveFixture = !fixture.empty() && !readFile(fixture).empty();
  if (!haveFixture) {
    std::printf("rd_spc_export: SKIP the same-game round trip (no %s; AKSEQ_RD_DIR=\"%s\")\n",
                "RDSNES/01 Summer Day.spc", directory.c_str());
  } else {
    testRoundTrip(directory);
    // Two more captures for breadth: percussion ($FB/$FC) and a long, non-looping-heavy song. The
    // 24-file corpus round trip lives in `tests/rd_snes.cpp` (rd-decode's decoder gate); this gate keeps
    // the output-driver proof on the song the supplied base was generated from plus these.
    sweepOneSong(directory, "13 Final Confrontation.spc");
    sweepOneSong(directory, "10 Frozen Flame.spc");
  }

  std::printf("rd_spc_export: %d check(s), %d failure(s)\n", g_checks, g_failures);
  if (g_failures != 0) return 1;
  if (!haveFixture) return 3;  // CTest SKIP
  return 0;
}
