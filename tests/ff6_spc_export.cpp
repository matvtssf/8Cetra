// Akao Sequencer -- the FF6 (AKAO SNES V4) .spc reader and output-encoder gate.
//
// =============================================================================================
// WHAT THIS TEST IS FOR
// =============================================================================================
//
// The user's rule for the SNES output drivers (`docs/87` section 1) is "the exported file follows the
// unedited driver": a snapshot is copied wholesale and only the song's own bytes, its pointers and the
// S-DSP echo registers are rewritten. That rule is only checkable if the exported BYTES can be read
// back and compared with the model they were encoded from, so this test is built as a round trip
// through the production entry points:
//
//     FF6SNES/Final Fantasy VI (Japan).sfc --decodeFf6RomSongToFf7-->  model R
//     FF6SNES/ff6-<tag>.spc                --SpcSnapshot/ARAM reader--> model Snap
//     R + the snapshot as base             --exportFf6Spc-----------> exported .spc
//     exported .spc                        --decodeFf6SpcToFf7----->  model X
//
// and then asserts:
//
//   1. R and Snap agree (the two containers hold the same song bytes; if they do not, the difference
//      is REPORTED rather than smoothed into the gate);
//   2. X reproduces R: same track count, same note/tie/rest count, same per-event key and tick, and
//      the same tempo within 1 % -- the round-trip clause of `docs/87` section 6;
//   3. the exported file is still the same driver and the same snapshot: the ARAM outside the song's
//      own region (driver image, zero page, sample directory, sample bank), the SPC700 registers and
//      the DSP block are byte-identical to the base, and the base still probes as FF6;
//   4. the DSP echo registers follow `sequence.snesEcho` when the model carries one, and the title is
//      written to the ID666 field.
//
// THE FIXTURE MAPPING, stated rather than implied. `ff6_rom_songs_generated.h` lists the 77 ROM songs
// in its own order, and the fixture set names its snapshots with the song's catalogue tag:
//
//     generated index 0  "316 The Prelude"      -> FF6SNES/ff6-316.spc
//     generated index 2  "201 Terra"            -> FF6SNES/ff6-201.spc
//     generated index 18 "101b Opening Theme (part 2)" -> FF6SNES/ff6-101b.spc
//
// i.e. `ff6-<the title's first whitespace-free token, less any trailing '.'>`; the one title whose
// token would be "3.15" has no `ff6-3.15.spc`, so that song is not used here. The test ASSERTS the
// mapping it used by checking the snapshot's own V4 header against the ROM's for the same song, so a
// reordered generated table or a renamed fixture fails loudly instead of testing the wrong song.
//
// IT NEEDS THE FIXTURES, so it exits 3 (CTest SKIP) when `FF6SNES/Final Fantasy VI (Japan).sfc` or the
// snapshot is absent -- the same convention every fixture-backed test here uses. It also needs one
// FF5SNES snapshot for the "this is not FF6" check and skips that section, saying so, when absent.
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <string>
#include <vector>

#include "akseq/codec/akao/akao_seq.h"
#include "akseq/codec/snes/akao_snes_v4_convert.h"
#include "akseq/codec/snes/akao_snes_v4_rom.h"
#include "akseq/codec/snes/ff6_rom_songs_generated.h"
#include "akseq/codec/snes/ff6_spc_encode.h"
#include "akseq/codec/snes/snes_spc.h"
#include "akseq/psf/psf_file.h"

namespace {

using akseq::codec::snes::kFf6RomSongCount;
using akseq::codec::snes::kFf6RomSongs;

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

// Two uppercase hex digits, for messages about single zero-page bytes.
std::string hexByte(std::uint8_t value) {
  char buffer[4];
  std::snprintf(buffer, sizeof(buffer), "%02X", static_cast<unsigned>(value));
  return std::string(buffer);
}

// The fixture mapping documented above, in one place. `generatedIndex` is the index into
// `kFf6RomSongs`; the snapshot name is the title's first token.
std::string snapshotNameFor(std::size_t generatedIndex) {
  if (generatedIndex >= kFf6RomSongCount) return {};
  std::string title = kFf6RomSongs[generatedIndex].title;
  const std::size_t space = title.find(' ');
  if (space != std::string::npos) title.resize(space);
  return "ff6-" + title + ".spc";
}

using akseq::codec::akao::Category;
using akseq::codec::akao::Event;
using akseq::codec::akao::Sequence;
using akseq::codec::akao::Track;

// One note/rest/tie event's identity, for the round-trip comparison. `deltaTime` is the WRITTEN span
// and is what the FF6 encoder reproduces; `duration` carries the driver's two-tick cut and is derived
// from it, so comparing it too is a check that the cut stayed in step.
struct NoteKey {
  std::int32_t tick = 0;
  std::int32_t deltaTime = 0;
  std::int32_t key = -1;
  std::uint8_t opcode = 0;
  bool operator==(const NoteKey& other) const {
    return tick == other.tick && deltaTime == other.deltaTime && key == other.key &&
           opcode == other.opcode;
  }
};

std::vector<NoteKey> noteKeyList(const Track& track) {
  std::vector<NoteKey> out;
  for (const Event& e : track.events) {
    if (e.category != Category::Note && e.category != Category::Tie &&
        e.category != Category::Rest) {
      continue;
    }
    out.push_back(NoteKey{e.tick, e.deltaTime, e.key, e.opcode});
  }
  return out;
}

std::string describe(const NoteKey& k) {
  return "tick " + std::to_string(k.tick) + " delta " + std::to_string(k.deltaTime) + " key " +
         std::to_string(k.key) + " op 0x" + std::to_string(static_cast<int>(k.opcode));
}

// A real FF7 PSF, through the same container reader and decoder the shell uses, into the FF7-shaped
// model every output driver consumes. Used by section 9 (the FF7 -> FF6 conversion regression).
bool loadFf7Song(const std::string& path, Sequence* out, std::string* detail) {
  auto chain = akseq::psf::loadChain(path);
  if (!chain.ok()) {
    *detail = "chain: " + chain.error.detail;
    return false;
  }
  auto flat = akseq::psf::flatten(chain.value);
  if (!flat.ok()) {
    *detail = "flatten: " + flat.error.detail;
    return false;
  }
  auto decoded = akseq::codec::akao::decode(flat.value.image, flat.value.loadVma);
  if (!decoded.ok()) {
    *detail = "decode: " + decoded.error.detail;
    return false;
  }
  *out = std::move(decoded.value);
  return true;
}

}  // namespace

int main() {
  using namespace akseq;
  using namespace akseq::codec::snes;

  const std::string ff6Dir = AKSEQ_FF6_DIR;
  const std::string romPath = ff6Dir + "/Final Fantasy VI (Japan).sfc";
  const std::vector<std::uint8_t> rom = readFile(romPath);
  if (rom.empty()) {
    std::printf("ff6_spc_export: SKIP - %s not present\n", romPath.c_str());
    return 3;
  }

  // The song this gate round-trips. Index 0 is `316 The Prelude`, the song docs/49 uses for its
  // worked examples and the one the measured ARAM anchors above were re-taken on; its snapshot exists
  // in both naming schemes.
  constexpr std::size_t kSongIndex = 0;
  const std::string snapshotPath = ff6Dir + "/" + snapshotNameFor(kSongIndex);
  const std::vector<std::uint8_t> snapshotBytes = readFile(snapshotPath);
  if (snapshotBytes.empty()) {
    std::printf("ff6_spc_export: SKIP - %s not present\n", snapshotPath.c_str());
    return 3;
  }
  auto baseParsed = SpcSnapshot::fromBytes(snapshotBytes);
  if (!baseParsed.ok()) {
    Check(false, "the base snapshot parses: " + baseParsed.error.detail);
    std::printf("ff6_spc_export: %d check(s), %d failure(s)\n", g_checks, g_failures);
    return 1;
  }
  const SpcSnapshot& base = baseParsed.value;

  // ---- 1. THE PROBE, on a real FF6 snapshot ----------------------------------------------------
  //
  // Every value here is an independent measurement from docs/49: the driver ladder at ARAM $17D1
  // (so base $0200), the header at $1C00, the track region at $1C24, and 316's own header values.
  std::printf("== 1. probe: a real FF6 snapshot ==\n");
  {
    const Ff6AramProbe probe = probeFf6SpcAram(base.aram());
    Check(probe.isFf6, "probeFf6SpcAram accepts a real FF6 snapshot: " + probe.reason);
    Check(probe.driverAramBase == 0x0200,
          "the V4 driver is found at ARAM $0200 (found $" + std::to_string(probe.driverAramBase) + ")");
    Check(probe.headerAram == 0x1C00 && probe.trackRegionAram == 0x1C24,
          "the song header is at $1C00 and the track region at $1C24");
    Check(probe.trackRegionAddr == 0x5CC6 && probe.endAddr == 0x641E && probe.span == 1880,
          "316 The Prelude's V4 header reads D=$5CC6 E=$641E span=1880 (got D=$" +
              std::to_string(probe.trackRegionAddr) + " E=$" + std::to_string(probe.endAddr) +
              " span=" + std::to_string(probe.span) + ")");
    Check(probe.tracksPresent == 8, "all eight track pointers are non-NULL");
    // The second pointer set is MEASURED, not read as a semantic (docs/49 section 14.5as). For this
    // song the two sets are identical, which is true of 75 of the 77 songs.
    Check(probe.altPointers == probe.trackPointers,
          "the header's second pointer set equals the first for this song (docs/49 section 14.5as)");
  }

  // ---- 2. THE PROBE REJECTS A DIFFERENT SNES DRIVER --------------------------------------------
  //
  // The user's rule is "do not accept a V3 or V1 snapshot": an export must not patch an FF6 song into
  // an FF5 driver's image. The FF5 fixture set is present in this checkout; if it is not, the check
  // is skipped and SAID so rather than passing silently.
  std::printf("== 2. probe: a foreign (FF5) snapshot is refused ==\n");
  {
    const std::string ff5Dir = std::string(AKSEQ_SOURCE_DIR) + "/FF5SNES";
    const std::vector<std::uint8_t> ff5Bytes = readFile(ff5Dir + "/101 Ahead on our Way.spc");
    if (ff5Bytes.empty()) {
      std::printf("  SKIP  no FF5SNES fixture to refuse\n");
    } else {
      auto ff5 = SpcSnapshot::fromBytes(ff5Bytes);
      Check(ff5.ok(), "the FF5 fixture parses as a .spc");
      if (ff5.ok()) {
        const Ff6AramProbe probe = probeFf6SpcAram(ff5.value.aram());
        Check(!probe.isFf6, "probeFf6SpcAram REFUSES an FF5 (V3) snapshot");
        Check(!probe.reason.empty(), "the refusal names the test that failed: " + probe.reason);
        auto decoded = decodeFf6SpcToFf7(ff5.value);
        Check(!decoded.ok(), "decodeFf6SpcToFf7 refuses an FF5 snapshot rather than decoding noise");
      }
    }
  }

  // ---- 3. THE READER DECODES THE SNAPSHOT, AND AGREES WITH THE ROM DECODE ----------------------
  //
  // The strongest available statement that the ARAM reader is honest: its model and the ROM path's
  // model must be the same music. The snapshot's song bytes and the ROM's are the same bytes
  // (docs/49 section 3), so any difference is a defect in the reader - or a real difference between
  // the two captures, which must be REPORTED rather than absorbed by loosening the gate.
  std::printf("== 3. reader: the snapshot decodes to the same model as the ROM ==\n");
  Sequence seqRom;
  Sequence seqSnap;
  {
    auto romSeq = decodeFf6RomSongToFf7(rom, kSongIndex);
    Check(romSeq.ok(), "the ROM song decodes: " + (romSeq.ok() ? std::string("ok") : romSeq.error.detail));
    auto snapSeq = decodeFf6SpcToFf7(base);
    Check(snapSeq.ok(),
          "the snapshot's ARAM decodes: " + (snapSeq.ok() ? std::string("ok") : snapSeq.error.detail));
    if (romSeq.ok() && snapSeq.ok()) {
      seqRom = std::move(romSeq.value);
      seqSnap = std::move(snapSeq.value);
      Check(seqRom.tracks.size() == seqSnap.tracks.size(),
            "the two decodes have the same track count (" + std::to_string(seqRom.tracks.size()) +
                " vs " + std::to_string(seqSnap.tracks.size()) + ")");
      Check(seqRom.noteCount == seqSnap.noteCount,
            "the two decodes have the same note count (" + std::to_string(seqRom.noteCount) +
                " vs " + std::to_string(seqSnap.noteCount) + ")");
      std::size_t compared = 0;
      std::size_t different = 0;
      const std::size_t tracks = std::min(seqRom.tracks.size(), seqSnap.tracks.size());
      for (std::size_t t = 0; t < tracks; ++t) {
        const std::vector<NoteKey> a = noteKeyList(seqRom.tracks[t]);
        const std::vector<NoteKey> b = noteKeyList(seqSnap.tracks[t]);
        if (a.size() != b.size()) {
          Check(false, "track " + std::to_string(t) + " note-event counts differ (" +
                           std::to_string(a.size()) + " vs " + std::to_string(b.size()) + ")");
        }
        const std::size_t n = std::min(a.size(), b.size());
        for (std::size_t i = 0; i < n; ++i) {
          ++compared;
          if (a[i] == b[i]) continue;
          ++different;
          if (different <= 5) {
            Check(false, "track " + std::to_string(t) + " event " + std::to_string(i) +
                             ": ROM " + describe(a[i]) + " vs snapshot " + describe(b[i]));
          }
        }
      }
      Check(different == 0, "every note/rest/tie event agrees between the ROM and snapshot decodes (" +
                                std::to_string(compared) + " compared, " +
                                std::to_string(different) + " different)");
      // A reader that returned an empty sequence would pass a naive "no differences" check.
      Check(compared > 0, "the comparison actually had events to compare");
      std::printf("  ROM: %zu track(s), %zu note(s); snapshot: %zu track(s), %zu note(s); "
                  "%zu event(s) compared\n",
                  seqRom.tracks.size(), seqRom.noteCount, seqSnap.tracks.size(),
                  seqSnap.noteCount, compared);
    }
  }

  // ---- 4. THE EXPORT --------------------------------------------------------------------------
  //
  // Through `exportSnesSpc("ff6", ...)`, the dispatch the output-driver contract names, so the test
  // exercises the entry point the application uses rather than the driver only.
  std::printf("== 4. export: the model into the user's snapshot ==\n");
  SpcExportOptions options;
  options.title = "ff6-spc-export gate";
  options.maxTracks = 8;
  SpcExportResult exportResult;
  std::vector<std::uint8_t> exportedBytes;
  {
    auto exported = exportSnesSpc("ff6", seqRom, snapshotBytes, options);
    Check(exported.ok(),
          "exportSnesSpc(\"ff6\") exports: " + (exported.ok() ? std::string("ok") : exported.error.detail));
    if (exported.ok()) {
      exportResult = std::move(exported.value);
      exportedBytes = exportResult.spc;
      Check(exportedBytes.size() == kSpcSnapshotSize,
            "the exported file is exactly 0x10200 bytes (got " + std::to_string(exportedBytes.size()) + ")");
      Check(exportResult.tracksWritten == static_cast<int>(seqRom.tracks.size()),
            "every model track is written (" + std::to_string(exportResult.tracksWritten) + " of " +
                std::to_string(seqRom.tracks.size()) + ")");
      Check(exportResult.droppedTracks == 0, "no track is dropped");
      Check(exportResult.notesWritten > 0,
            "the note count is reported (" + std::to_string(exportResult.notesWritten) + " note(s), " +
                std::to_string(exportResult.eventsWritten) + " V4 event(s))");
      // THE DROP REPORT MUST NAME THE CLASSES, not just a count. The FF6 import model necessarily
      // carries the meter pair and the PSX reverb-depth prologue, so at least three drops are expected
      // and each has a name; a report that only printed "3 event(s) dropped" would be the silence
      // docs/84 section 3 forbids.
      Check(exportResult.droppedEvents > 0,
            "the losses are counted (" + std::to_string(exportResult.droppedEvents) + " event(s))");
      bool namedMeter = false;
      bool namedReverbDepth = false;
      bool namedFc = false;
      bool namedProgram = false;
      bool namedLfo = false;
      for (const std::string& line : exportResult.diagnostics) {
        if (line.find("meter event") != std::string::npos) namedMeter = true;
        if (line.find("reverb-depth prologue") != std::string::npos) namedReverbDepth = true;
        if (line.find("$FC") != std::string::npos) namedFc = true;
        if (line.find("program") != std::string::npos) namedProgram = true;
        if (line.find("x ") != std::string::npos) namedLfo = true;
      }
      Check(namedMeter, "the report names the meter events it cannot carry");
      Check(namedReverbDepth, "the report names the PSX reverb-depth prologue it drops");
      Check(namedFc, "the report states the $FC rule (docs/51)");
      Check(namedLfo, "the report carries per-class counts");
      (void)namedProgram;
      // The full report, so the log says what was given up rather than only that something was.
      for (const std::string& line : exportResult.diagnostics) {
        std::printf("  report: %s\n", line.c_str());
      }
    }
  }
  if (exportedBytes.empty()) {
    std::printf("ff6_spc_export: %d check(s), %d failure(s) (export failed; later sections skipped)\n",
                g_checks, g_failures);
    return 1;
  }

  // ---- 5. THE EXPORTED FILE IS STILL THE SAME DRIVER AND THE SAME SNAPSHOT ---------------------
  //
  // The user's rule (docs/87 section 1): the file is the snapshot with the SONG's bytes replaced. So
  // every region that is not the song's must be byte-identical, and the exported file must still pass
  // the FF6 probe. This is the "follow the unedited driver" clause turned into an assertion.
  std::printf("== 5. the exported file keeps the base's driver, samples and registers ==\n");
  SpcSnapshot exportedSnapshot;
  Ff6AramProbe exportedProbe;
  {
    auto parsed = SpcSnapshot::fromBytes(exportedBytes);
    Check(parsed.ok(), "the exported bytes parse as a .spc");
    if (!parsed.ok()) return 1;
    exportedSnapshot = std::move(parsed.value);
    exportedProbe = probeFf6SpcAram(exportedSnapshot.aram());
    const Ff6AramProbe baseProbe = probeFf6SpcAram(base.aram());
    Check(exportedProbe.isFf6, "the exported file still probes as FF6: " + exportedProbe.reason);
    Check(exportedProbe.driverAramBase == baseProbe.driverAramBase,
          "the driver image is still where the base had it ($" +
              std::to_string(exportedProbe.driverAramBase) + ")");
    Check(exportedProbe.headerAram == baseProbe.headerAram &&
              exportedProbe.trackRegionAram == baseProbe.trackRegionAram,
          "the song keeps the base's V4 layout (header $1C00, track region $1C24)");
    Check(exportedProbe.trackRegionAddr == baseProbe.trackRegionAddr,
          "the header's D is the base's own (the driver's relocation pairs with it)");
    Check(exportedProbe.tracksPresent == exportResult.tracksWritten,
          "the header names exactly the tracks that were written (" +
              std::to_string(exportedProbe.tracksPresent) + ")");
    Check(exportedProbe.span > 0, "the rewritten region has a span");

    // THE ARAM COMPARISON. The song's own region (and, inside the header, the pointers and E) may
    // differ; NOTHING ELSE may. The comparison is taken from the probes rather than from constants, so
    // it cannot silently cover the wrong bytes.
    const std::span<const std::uint8_t> aramBase = base.aram();
    const std::span<const std::uint8_t> aramOut = exportedSnapshot.aram();
    std::size_t differingBelowHeader = 0;
    std::vector<std::uint32_t> differingZeroPage;
    for (std::uint32_t a = 0; a < baseProbe.headerAram; ++a) {
      if (aramBase[a] == aramOut[a]) continue;
      // THE SONG-START FLAGS (the FF4 round's PC-redirect rule, applied to V4). The export redirects the
      // container's PC into the driver's own song-reload routine at ARAM $0A3F, and that routine's reload
      // path is selected by two pieces of the base song's zero page: `dp $C4` (which of the header's two
      // pointer sets is copied; $10/$20 is the writer's own mirrored set) and `dp $C6 != dp $C7` (the
      // requested/current song ids: equal takes the warm-restart path). Those three bytes may be forced,
      // and the assertions below say exactly what they must read; every other byte below the header must
      // still be the base's.
      if (a == 0xC4u || a == 0xC6u || a == 0xC7u) {
        differingZeroPage.push_back(a);
        continue;
      }
      ++differingBelowHeader;
    }
    Check(differingBelowHeader == 0,
          "everything below the song header (driver image, tables, zero page, sample directory) is "
          "byte-identical apart from the two song-start flags (" +
              std::to_string(differingBelowHeader) + " differing byte(s))");
    Check(aramOut[0xC4] == 0x10 || aramOut[0xC4] == 0x20,
          "dp $C4 names one of the V4 header's two pointer sets ($10 or $20, got $" +
              hexByte(aramOut[0xC4]) + ")");
    Check(aramOut[0xC6] != aramOut[0xC7],
          "dp $C6 and dp $C7 differ (the reload path is taken, got $" + hexByte(aramOut[0xC6]) +
              " vs $" + hexByte(aramOut[0xC7]) + ")");
    for (const std::uint32_t forced : differingZeroPage) {
      std::printf("  note  the start path forced dp $%02X (base $%02X -> export $%02X)\n",
                  static_cast<unsigned>(forced), static_cast<unsigned>(aramBase[forced]),
                  static_cast<unsigned>(aramOut[forced]));
    }
    const std::uint32_t baseRegionEnd = baseProbe.trackRegionAram + baseProbe.span;
    const std::uint32_t outRegionEnd = exportedProbe.trackRegionAram + exportedProbe.span;
    const std::uint32_t firstFree = std::max(baseRegionEnd, outRegionEnd);
    std::size_t differingAboveRegion = 0;
    std::uint32_t aboveBytes = 0;
    for (std::uint32_t a = firstFree; a < 0x10000; ++a) {
      ++aboveBytes;
      if (aramBase[a] != aramOut[a]) ++differingAboveRegion;
    }
    Check(aboveBytes > 0, "there is sample/fill data above the song region to compare");
    Check(differingAboveRegion == 0,
          "everything above both song regions (the sample bank and the fill) is byte-identical (" +
              std::to_string(differingAboveRegion) + " of " + std::to_string(aboveBytes) +
              " differing byte(s))");
    // THE ECHO TRUST DECISION (the Lead/echo-locales rule, 2026-10-18). `seqRom` came from the ROM path,
    // whose converter fills `snesEcho` with CORPUS DEFAULTS -- its `source` begins "FF6 converter:", the
    // provenance tag the exporter keys on. In that case the writer must KEEP the base snapshot's DSP
    // block: the base's EFB and FIR are this song's measured registers, while the model's are a default
    // and an identity filter, and "do not overwrite a snapshot's FIR with identity" is the rule. So the
    // WHOLE DSP block must be the base's, byte for byte. (An EXACT, snapshot-derived state is exercised
    // in section 7.)
    Check(seqRom.snesEcho.present && seqRom.snesEcho.source.rfind("FF6 converter:", 0) == 0,
          "the ROM path's echo state is provenance-tagged as the converter's defaults");
    std::size_t differingDsp = 0;
    std::size_t firstDifferingDsp = 0;
    for (std::size_t r = 0; r < exportedSnapshot.dsp().size(); ++r) {
      if (base.dsp()[r] != exportedSnapshot.dsp()[r]) {
        ++differingDsp;
        if (firstDifferingDsp == 0 && r != 0) firstDifferingDsp = r;
      }
    }
    Check(differingDsp == 0,
          "the model's echo state is corpus defaults, so the base's whole S-DSP block is kept (" +
              std::to_string(differingDsp) + " differing register(s), first $" +
              std::to_string(firstDifferingDsp) + ")");
    bool namedKept = false;
    for (const std::string& line : exportResult.diagnostics) {
      if (line.find("corpus defaults") != std::string::npos &&
          line.find("base snapshot's DSP block is kept") != std::string::npos) {
        namedKept = true;
      }
    }
    Check(namedKept, "the report says the model's echo is corpus defaults and the base's block was kept");
    // The container header: PC and the SPC700 registers; the ID666 title is the writer's.
    //
    // THE PC IS THE START-SONG LOADER, deliberately not the base's. A `.spc` resumes the APU at the PC
    // the file stores, and the base snapshot's PC is mid-song (the register-refresh loop), which is why
    // the export redirects it into the driver's own song-reload routine at ARAM $0A3F (the same rule the
    // FF4 writer applies with its $1530 loader). The address is asserted here as a measured fact about
    // the FF6 driver image, not read back from the writer.
    Check(exportedSnapshot.pc() == 0x0A3Fu,
          "the exported SPC700 PC is the driver's song-reload routine ($0A3F, got $" +
              hexByte(static_cast<std::uint8_t>(exportedSnapshot.pc() >> 8)) +
              hexByte(static_cast<std::uint8_t>(exportedSnapshot.pc() & 0xFF)) + ")");
    Check(exportedSnapshot.pc() != base.pc(),
          "the exported PC is not the base snapshot's mid-song PC ($" +
              hexByte(static_cast<std::uint8_t>(base.pc() >> 8)) +
              hexByte(static_cast<std::uint8_t>(base.pc() & 0xFF)) + ")");
    bool headerPreserved = true;
    for (std::size_t b = 0; b < 0x2E && headerPreserved; ++b) {
      if (b == 0x25 || b == 0x26) continue;  // the redirected PC (offset 0x25/0x26)
      if (snapshotBytes[b] != exportedBytes[b]) headerPreserved = false;
    }
    for (std::size_t b = 0x4E; b < 0x100 && headerPreserved; ++b) {
      if (snapshotBytes[b] != exportedBytes[b]) headerPreserved = false;
    }
    Check(headerPreserved,
          "the container header is the base's except the redirected PC and the ID666 title field");
    bool namedStart = false;
    for (const std::string& line : exportResult.diagnostics) {
      if (line.find("FF6 song start") != std::string::npos &&
          line.find("0A3F") != std::string::npos) {
        namedStart = true;
      }
    }
    Check(namedStart, "the report names the song-reload routine and the PC it wrote (ARAM $0A3F)");
    Check(exportedSnapshot.title() == options.title,
          "the ID666 title is the caller's (\"" + exportedSnapshot.title() + "\")");
  }

  // ---- 6. THE ROUND TRIP: THE EXPORTED BYTES DECODE BACK TO THE SAME MUSIC ----------------------
  //
  // The clause docs/87 section 6 calls the round-trip gate: read the exported file back with the ARAM
  // reader and compare it with the model it was encoded from. Every note/rest/tie event must agree on
  // key, tick, written span and opcode -- the encoder emits one V4 byte per model event, so this is an
  // equality rather than a counted difference -- and the tempo must agree within 1 %.
  std::printf("== 6. round trip: the exported bytes decode to the same model ==\n");
  {
    auto reread = decodeFf6SpcToFf7(exportedSnapshot);
    Check(reread.ok(), "the exported snapshot decodes: " +
                           (reread.ok() ? std::string("ok") : reread.error.detail));
    if (reread.ok()) {
      const Sequence& seqOut = reread.value;
      Check(seqOut.tracks.size() == seqRom.tracks.size(),
            "same track count (" + std::to_string(seqOut.tracks.size()) + " vs " +
                std::to_string(seqRom.tracks.size()) + ")");
      Check(seqOut.noteCount == seqRom.noteCount,
            "same note count (" + std::to_string(seqOut.noteCount) + " vs " +
                std::to_string(seqRom.noteCount) + ")");
      std::size_t compared = 0;
      std::size_t different = 0;
      const std::size_t tracks = std::min(seqOut.tracks.size(), seqRom.tracks.size());
      for (std::size_t t = 0; t < tracks; ++t) {
        const std::vector<NoteKey> before = noteKeyList(seqRom.tracks[t]);
        const std::vector<NoteKey> after = noteKeyList(seqOut.tracks[t]);
        if (before.size() != after.size()) {
          Check(false, "track " + std::to_string(t) + " note-event counts differ (" +
                           std::to_string(before.size()) + " vs " + std::to_string(after.size()) + ")");
        }
        const std::size_t n = std::min(before.size(), after.size());
        for (std::size_t i = 0; i < n; ++i) {
          ++compared;
          if (before[i] == after[i]) continue;
          ++different;
          if (different <= 5) {
            Check(false, "track " + std::to_string(t) + " event " + std::to_string(i) + ": model " +
                             describe(before[i]) + " vs re-decoded " + describe(after[i]));
          }
        }
      }
      Check(different == 0,
            "every note/rest/tie event round-trips on key, tick, written span and opcode (" +
                std::to_string(compared) + " compared, " + std::to_string(different) + " different)");
      Check(compared > 0, "the comparison actually had events to compare");

      // THE TEMPO, within 1 %: the model's 0xE8 events carry the period the player uses, and the
      // encoder inverts the same law the importer used, so every site must land back on its period.
      std::vector<std::uint16_t> tempoBefore;
      std::vector<std::uint16_t> tempoAfter;
      for (const Track& track : seqRom.tracks) {
        for (const Event& e : track.events) {
          if (e.opcode == 0xE8) {
            tempoBefore.push_back(static_cast<std::uint16_t>(e.raw[0] | (e.raw[1] << 8)));
          }
        }
      }
      for (const Track& track : seqOut.tracks) {
        for (const Event& e : track.events) {
          if (e.opcode == 0xE8) {
            tempoAfter.push_back(static_cast<std::uint16_t>(e.raw[0] | (e.raw[1] << 8)));
          }
        }
      }
      Check(!tempoBefore.empty(), "the model carries a tempo event to compare");
      Check(tempoBefore.size() == tempoAfter.size(),
            "the same number of tempo events came back (" + std::to_string(tempoAfter.size()) +
                " vs " + std::to_string(tempoBefore.size()) + ")");
      std::size_t tempoOff = 0;
      const std::size_t tempoCount = std::min(tempoBefore.size(), tempoAfter.size());
      for (std::size_t i = 0; i < tempoCount; ++i) {
        const double a = static_cast<double>(tempoBefore[i]);
        const double b = static_cast<double>(tempoAfter[i]);
        const double tolerance = std::max(1.0, a * 0.01);
        if (std::abs(a - b) > tolerance) ++tempoOff;
      }
      Check(tempoOff == 0,
            "every tempo event agrees within 1 % of its period (" + std::to_string(tempoOff) +
                " outside)");
      if (!tempoBefore.empty()) {
        std::printf("  tempo period: model %u -> exported %u\n",
                    static_cast<unsigned>(tempoBefore.front()),
                    static_cast<unsigned>(tempoAfter.empty() ? 0 : tempoAfter.front()));
      }
    }
  }

  // ---- 7. THE ECHO REGISTERS FOLLOW `sequence.snesEcho` WHEN ITS PROVENANCE IS EXACT -------------
  //
  // Section 5 covered the DEFAULTS path (the ROM converter's state is kept out of the exported DSP
  // block). This section carries an EXACT, snapshot-provenanced state -- the shape `decodeFf6SpcToFf7`
  // fills from a real `.spc` -- to prove the writer path works and to pin the register map: EON $4D,
  // EVOL $2C/$3C, EDL $7D, EFB $0D, FIR $0F..$7F, FLG bit 5.
  std::printf("== 7. echo: an EXACT SnesEchoState is written to the S-DSP block ==\n");
  {
    Sequence echoModel = seqRom;
    echoModel.snesEcho.present = true;
    echoModel.snesEcho.delay = 5;
    echoModel.snesEcho.feedback = 70;
    echoModel.snesEcho.volume = 25;
    echoModel.snesEcho.fir = {0x7F, 0x20, 0x10, 0xF0, 0x00, 0x00, 0xE0, 0x80};
    echoModel.snesEcho.routingMask = 0x55;
    echoModel.snesEcho.enabled = true;
    echoModel.snesEcho.source = "FF6 snapshot DSP registers (ff6_spc_export test)";
    auto exported = exportFf6Spc(echoModel, base, options);
    Check(exported.ok(),
          "the export with a SnesEchoState succeeds: " +
              (exported.ok() ? std::string("ok") : exported.error.detail));
    if (exported.ok()) {
      auto parsed = SpcSnapshot::fromBytes(exported.value.spc);
      Check(parsed.ok(), "the echo export parses");
      if (parsed.ok()) {
        const SpcSnapshot& echoOut = parsed.value;
        Check(echoOut.dspReg(0x7D) == 5, "EDL ($7D) is the state's delay");
        Check(echoOut.dspReg(0x0D) == 70, "EFB ($0D) is the state's feedback");
        Check(echoOut.dspReg(0x2C) == 25 && echoOut.dspReg(0x3C) == 25,
              "EVOL ($2C/$3C) is the state's volume on both sides");
        bool firOk = true;
        for (std::size_t tap = 0; tap < echoModel.snesEcho.fir.size(); ++tap) {
          if (echoOut.dspReg(static_cast<std::uint8_t>(0x0F + 0x10 * tap)) !=
              echoModel.snesEcho.fir[tap]) {
            firOk = false;
          }
        }
        Check(firOk, "the FIR taps ($0F..$7F) are the state's coefficient vector");
        Check((echoOut.dspReg(0x6C) & 0x20) == 0,
              "FLG bit 5 is CLEAR when the state says echo enabled (the bit is 'writes disabled')");
        Check(echoOut.dspReg(0x4D) == echoModel.snesEcho.routingMask,
              "EON ($4D) is the exact state's routing mask ($55)");
        // The base's non-echo DSP registers are untouched (ESA $6D, DIR $5D).
        Check(echoOut.dspReg(0x6D) == base.dspReg(0x6D) && echoOut.dspReg(0x5D) == base.dspReg(0x5D),
              "the echo buffer's page (ESA $6D) and the directory page (DIR $5D) stay the base's");
        // And DISABLED sets the hardware's disable bit.
        echoModel.snesEcho.enabled = false;
        auto disabled = exportFf6Spc(echoModel, base, options);
        Check(disabled.ok(), "the export with echo disabled succeeds");
        if (disabled.ok()) {
          auto parsedDisabled = SpcSnapshot::fromBytes(disabled.value.spc);
          Check(parsedDisabled.ok() &&
                    (parsedDisabled.value.dspReg(0x6C) & 0x20) != 0,
                "FLG bit 5 is SET when the state says echo disabled");
        }
        // THE DEFAULTS PATH, directly: the same values with the converter's provenance tag must be
        // IGNORED -- the base's block is kept instead of overwriting its FIR with an identity filter.
        echoModel.snesEcho.enabled = true;
        echoModel.snesEcho.source = "FF6 converter: corpus defaults (test)";
        auto defaultsExport = exportFf6Spc(echoModel, base, options);
        Check(defaultsExport.ok(), "the export with a defaults-provenanced state succeeds");
        if (defaultsExport.ok()) {
          auto parsedDefaults = SpcSnapshot::fromBytes(defaultsExport.value.spc);
          Check(parsedDefaults.ok(), "the defaults export parses");
          if (parsedDefaults.ok()) {
            const SpcSnapshot& defaultsOut = parsedDefaults.value;
            bool sameDsp = true;
            for (std::size_t r = 0; r < base.dsp().size(); ++r) {
              if (base.dsp()[r] != defaultsOut.dsp()[r]) sameDsp = false;
            }
            Check(sameDsp,
                  "a defaults-provenanced SnesEchoState leaves the base's whole S-DSP block alone");
            Check(defaultsOut.dspReg(0x0D) == base.dspReg(0x0D) &&
                      defaultsOut.dspReg(0x4D) == base.dspReg(0x4D),
                  "the base's EFB ($46) and EON survive the defaults state");
          }
        }
      }
    }
  }

  // ---- 8. THE REFUSALS: CAPACITY AND THE TRACK CUT --------------------------------------------
  std::printf("== 8. refusals: the song region's capacity, and the eight-channel cut ==\n");
  {
    const Ff6AramProbe baseProbe = probeFf6SpcAram(base.aram());
    // A base with almost no room: keep the layout and the driver but claim a tiny track region (a valid
    // V4 header whose span covers the eight pointers' small offsets), then fill everything after it so
    // the capacity scan sees data that is not the song's (a listener's sample upload, in a real file).
    // The point is the REFUSAL path: the writer must name its byte counts and write nothing.
    SpcSnapshot tight = base;
    const std::uint16_t header = baseProbe.headerAram;
    const std::uint16_t d = baseProbe.trackRegionAddr;
    tight.writeAramWord(static_cast<std::uint16_t>(header + 2),
                        static_cast<std::uint16_t>(d + 0x10));  // E = D + 16
    for (int t = 0; t < 8; ++t) {
      const auto pointer = static_cast<std::uint16_t>(d + 2 * t);
      tight.writeAramWord(static_cast<std::uint16_t>(header + 4 + 2 * t), pointer);
      tight.writeAramWord(static_cast<std::uint16_t>(header + 20 + 2 * t), pointer);
    }
    const std::uint32_t tinyEnd = baseProbe.trackRegionAram + 0x10;
    for (std::uint32_t a = tinyEnd + 2; a < 0x10000; ++a) {
      tight.writeAram(static_cast<std::uint16_t>(a), 0x00);
    }
    const Ff6AramProbe tightProbe = probeFf6SpcAram(tight.aram());
    Check(tightProbe.isFf6, "the artificially small base still probes as FF6");
    const std::uint16_t tightCapacity = ff6SpcSongRegionCapacity(tight, tightProbe);
    Check(tightCapacity == static_cast<std::uint16_t>(0x10 + 2),
          "the capacity scan stops at the first non-$FF byte after the inter-song gap (got " +
              std::to_string(tightCapacity) + ", expected 18)");
    auto refused = exportFf6Spc(seqRom, tight, options);
    Check(!refused.ok(), "a song larger than the base's region is REFUSED rather than overwriting data");
    if (!refused.ok()) {
      const std::string& detail = refused.error.detail;
      Check(refused.error.code == akseq::base::Code::EventLimit, "the refusal is an EventLimit");
      Check(detail.find("needs") != std::string::npos && detail.find("byte(s)") != std::string::npos,
            "the refusal names the byte counts: " + detail);
    }
    // THE EIGHT-CHANNEL CUT: the caller's maxTracks is honoured and the rest are reported.
    SpcExportOptions twoTracks = options;
    twoTracks.maxTracks = 2;
    auto cut = exportFf6Spc(seqRom, base, twoTracks);
    Check(cut.ok(), "an export limited to two tracks succeeds");
    if (cut.ok()) {
      Check(cut.value.tracksWritten == 2, "only the first two tracks are written");
      Check(cut.value.droppedTracks == static_cast<int>(seqRom.tracks.size()) - 2,
            "the remaining tracks are counted as dropped (" +
                std::to_string(cut.value.droppedTracks) + ")");
      const Ff6AramProbe cutProbe = probeFf6SpcAram(SpcSnapshot::fromBytes(cut.value.spc).value.aram());
      Check(cutProbe.isFf6 && cutProbe.tracksPresent == 2,
            "the cut export's header names exactly two tracks");
    }
  }

  // ---- 9. FF7 -> FF6: A LOOPED FF7 SONG EXPORTS ONTO A REAL FF6 SNAPSHOT ------------------------
  //
  // THE REGRESSION THIS EXISTS FOR (the user's 2026-10-18 conversion request). An FF7 song's loop is an
  // unconditional `0xEE Jump` whose operand is a BYTE OFFSET; the writer's repeat-group pass skips the
  // later copies of identical event runs, so a jump back into such a run had no emitted byte to point at
  // and the WHOLE export refused with "a branch destination (model event offset 396) does not correspond
  // to an encoded event". Every looped FF7 song failed that way, while FF5 accepted the same songs by
  // dropping their jump classes -- so the user could convert FF7 music to FF4/FF5 but not to FF6. The
  // fix (layoutSong) resolves every destination through the model and forbids the repeat pass from
  // hiding one; only a genuinely unrepresentable branch degrades, and it is NAMED. This section exports
  // two real looped FF7 songs onto a real FF6 snapshot, requires the file, re-imports it with the ARAM
  // reader, and requires the report to say how the loop was carried.
  std::printf("== 9. FF7 -> FF6: a looped FF7 song exports and re-imports ==\n");
  {
    // THE DEGRADATION CONTRACT, fixture-free: a branch whose destination names no model event must NOT
    // refuse the export. It falls through, is counted under its named class, and the file is written --
    // a full refusal is the outcome the user's conversion request rules out. (A model event offset is
    // the sequence's own byte offset, so 0x7FFF here cannot match a walked event.)
    {
      Sequence synthetic;
      synthetic.tracks.resize(1);
      Track& track = synthetic.tracks[0];
      Event note;
      note.offset = 0;
      note.opcode = 0x00;  // a note: pitch class 0, length index 0
      note.category = Category::Note;
      note.tick = 0;
      note.deltaTime = 192;
      note.duration = 190;
      note.key = 60;
      track.events.push_back(note);
      Event jump;
      jump.offset = 3;
      jump.opcode = 0xEE;  // unconditional Jump to a destination that is not an event
      jump.category = akseq::codec::akao::Category::Jump;
      jump.operandBytes = 2;
      jump.raw = {0xFF, 0x7F};
      jump.target = 0x7FFF;
      jump.tick = 192;
      track.events.push_back(jump);
      Event end;
      end.offset = 6;
      end.opcode = 0xA0;
      end.category = Category::End;
      end.tick = 192;
      track.events.push_back(end);
      SpcExportOptions syntheticOptions = options;
      syntheticOptions.title = "degraded-branch";
      auto degradedExport = exportFf6Spc(synthetic, base, syntheticOptions);
      Check(degradedExport.ok(),
            "a branch with an unrepresentable destination DEGRADES instead of refusing the export: " +
                (degradedExport.ok() ? std::string("ok") : degradedExport.error.detail));
      if (degradedExport.ok()) {
        bool named = false;
        for (const std::string& line : degradedExport.value.diagnostics) {
          if (line.find("unrepresentable branch destination") != std::string::npos) named = true;
        }
        Check(named, "the degraded branch is named in the report");
        Check(degradedExport.value.tracksWritten == 1 &&
                  degradedExport.value.notesWritten == 1,
              "the rest of the track still exports (" +
                  std::to_string(degradedExport.value.tracksWritten) + " track(s), " +
                  std::to_string(degradedExport.value.notesWritten) + " note(s))");
        const auto parsed = SpcSnapshot::fromBytes(degradedExport.value.spc);
        Check(parsed.ok() && probeFf6SpcAram(parsed.value.aram()).isFf6,
              "the degraded export is still a valid FF6 snapshot");
        if (parsed.ok()) {
          const auto rereadSynthetic = decodeFf6SpcToFf7(parsed.value);
          Check(rereadSynthetic.ok(), "the degraded export re-imports");
        }
      }
    }
    const Ff6AramProbe baseProbe = probeFf6SpcAram(base.aram());
    struct Ff7Case {
      const char* file;
      const char* label;
    };
    const Ff7Case cases[] = {{"101 The Prelude.minipsf", "101 The Prelude"},
                             {"103 Mako Reactor.minipsf", "103 Mako Reactor"}};
    bool anyFixture = false;
    for (const Ff7Case& ff7Case : cases) {
      const std::string path = std::string(AKSEQ_FF7_DIR) + "/" + ff7Case.file;
      if (readFile(path).empty()) {
        std::printf("  SKIP  %s not present\n", path.c_str());
        continue;
      }
      anyFixture = true;
      Sequence ff7Model;
      std::string detail;
      Check(loadFf7Song(path, &ff7Model, &detail),
            std::string(ff7Case.label) + ": the FF7 song imports (" + detail + ")");
      if (ff7Model.tracks.empty()) continue;
      // The model must actually carry the construct this regression is about, or the case proves
      // nothing about it.
      std::size_t jumpEvents = 0;
      std::size_t countedLoopEvents = 0;
      for (const Track& track : ff7Model.tracks) {
        for (const Event& e : track.events) {
          if (e.opcode == 0xEE) ++jumpEvents;
          if (e.opcode == 0xC8 || e.opcode == 0xC9) ++countedLoopEvents;
        }
      }
      Check(jumpEvents > 0, std::string(ff7Case.label) +
                                ": the model carries the unconditional Jump loop this regression is "
                                "about (" + std::to_string(jumpEvents) + " jump(s))");
      SpcExportOptions conversion = options;
      conversion.title = ff7Case.label;
      auto exported = exportFf6Spc(ff7Model, base, conversion);
      Check(exported.ok(),
            std::string(ff7Case.label) +
                ": a LOOPED FF7 song EXPORTS to FF6 (before the fix this was a total refusal: " +
                (exported.ok() ? std::string("ok") : exported.error.detail) + ")");
      if (!exported.ok()) continue;
      Check(exported.value.tracksWritten > 0 && exported.value.tracksWritten <= 8,
            std::string(ff7Case.label) + ": the S-DSP's eight voices bound the written tracks (" +
                std::to_string(exported.value.tracksWritten) + ")");
      Check(exported.value.notesWritten > 0,
            std::string(ff7Case.label) + ": notes are written (" +
                std::to_string(exported.value.notesWritten) + ")");
      // THE BRANCH/LOOP CONVERSION MUST BE REPORTED, and this song must not have needed the
      // degraded fall-through.
      bool namedJumpLoop = false;
      bool namedDegraded = false;
      for (const std::string& line : exported.value.diagnostics) {
        if (line.find("unconditional Jump (0xEE) written as $F6 Goto") != std::string::npos) {
          namedJumpLoop = true;
        }
        if (line.find("unrepresentable branch destination") != std::string::npos) {
          namedDegraded = true;
        }
      }
      Check(namedJumpLoop, std::string(ff7Case.label) +
                               ": the report names the 0xEE Jump -> $F6 Goto loop conversion");
      Check(!namedDegraded, std::string(ff7Case.label) +
                                ": no branch needed the degraded fall-through on this song");
      if (countedLoopEvents > 0) {
        std::printf("  %s: model had %zu counted-loop event(s)\n", ff7Case.label,
                    countedLoopEvents);
      }
      // RE-IMPORT: the exported snapshot, read back with the project's own FF6 ARAM reader.
      auto outSnapshot = SpcSnapshot::fromBytes(exported.value.spc);
      Check(outSnapshot.ok(), std::string(ff7Case.label) + ": the exported snapshot parses");
      if (!outSnapshot.ok()) continue;
      const Ff6AramProbe outProbe = probeFf6SpcAram(outSnapshot.value.aram());
      Check(outProbe.isFf6, std::string(ff7Case.label) + ": the exported file probes as FF6: " +
                                outProbe.reason);
      Check(outProbe.tracksPresent == exported.value.tracksWritten,
            std::string(ff7Case.label) + ": the header names exactly the written tracks (" +
                std::to_string(outProbe.tracksPresent) + ")");
      auto reread = decodeFf6SpcToFf7(outSnapshot.value);
      Check(reread.ok(), std::string(ff7Case.label) + ": the exported FF7 song RE-IMPORTS (" +
                             (reread.ok() ? std::string("ok") : reread.error.detail) + ")");
      if (reread.ok()) {
        Check(reread.value.tracks.size() == static_cast<std::size_t>(exported.value.tracksWritten),
              std::string(ff7Case.label) + ": the re-imported model has the written track count (" +
                  std::to_string(reread.value.tracks.size()) + ")");
        Check(reread.value.noteCount > 0, std::string(ff7Case.label) +
                                              ": the re-imported model has notes (" +
                                              std::to_string(reread.value.noteCount) + ")");
        // THE LOOP MUST STILL BE A LOOP AFTER THE TRIP: every written track whose FF7 model carried a
        // loop (a jump or an FF6-style bracket) must re-import with its loop flag set. A conversion that
        // wrote the notes but dropped the back-edge would pass the note checks above and fail this.
        std::size_t modelLoopedTracks = 0;
        for (std::size_t t = 0; t < static_cast<std::size_t>(exported.value.tracksWritten) &&
                                t < ff7Model.tracks.size();
             ++t) {
          bool loops = false;
          for (const Event& e : ff7Model.tracks[t].events) {
            if (e.opcode == 0xEE || e.opcode == 0xCA || e.opcode == 0xC8) loops = true;
          }
          if (loops) ++modelLoopedTracks;
        }
        std::size_t rereadLoopedTracks = 0;
        for (const Track& track : reread.value.tracks) {
          if (track.loops) ++rereadLoopedTracks;
        }
        Check(rereadLoopedTracks == modelLoopedTracks,
              std::string(ff7Case.label) + ": every model loop survives as a re-imported loop (" +
                  std::to_string(rereadLoopedTracks) + " of " + std::to_string(modelLoopedTracks) +
                  " written track(s))");
        std::printf("  %s: loops %zu of %zu written track(s) re-imported as looping\n",
                    ff7Case.label, rereadLoopedTracks, modelLoopedTracks);
        // THE LOOP'S DESTINATION MUST STAY INSIDE ITS OWN TRACK. MEASURED DEFECT THIS GATES (2026-10-19):
        // the FF7-shaped model's loop is an `0xEE Jump` whose target is an ABSOLUTE offset in the SOURCE
        // sequence image. For a song whose tracks all loop to the song start (FF7 999 Unused: targets
        // 11..44 while the track starts are 40, 201, 344, ...), the writer's global label table resolved
        // the target to an event in TRACK 0, so every written `$F6` pointed into ANOTHER track's bytes. The
        // V4 driver then reads the neighbour's stream until it happens to re-reach a visited address: the
        // re-import measured 633 notes against the 551 the sequencer plays, with per-track counts wrong on
        // tracks 5-8 (track 7: 1 played, 69 re-decoded). The fix writes such a jump as the track's OWN
        // `$F6` loop. The observable is a per-track NOTE COUNT: with the destination inside the track the
        // re-import returns the same notes per track; a cross-track jump adds another track's notes.
        const auto notesOnTrack = [](const akseq::codec::akao::Sequence& sequence, std::size_t track) {
          if (track >= sequence.tracks.size()) return std::size_t{0};
          std::size_t notes = 0;
          for (const Event& e : sequence.tracks[track].events) {
            if (e.category == Category::Note) ++notes;
          }
          return notes;
        };
        const std::size_t comparedTracks =
            std::min({reread.value.tracks.size(), ff7Model.tracks.size(),
                      static_cast<std::size_t>(exported.value.tracksWritten)});
        // COUNTED LOOPS ARE EXEMPT FROM THE EXACT COUNT. A model `0xC8..0xC9` pair is written as one V4
        // `$E2`/`$E3` bracket with a pass count, and the decoder expands every pass (`$E2 n` plays the body
        // n+1 times), so a counted-loop track legitimately re-decodes with MORE notes than the single-pass
        // model it came from. The cross-track defect this gates is specific to `0xEE`/`$F6` destinations,
        // whose correct target is an in-track byte; an exact count is the right observable there.
        const auto trackHasCountedLoop = [](const akseq::codec::akao::Sequence& sequence, std::size_t track) {
          if (track >= sequence.tracks.size()) return false;
          for (const Event& e : sequence.tracks[track].events) {
            if (e.opcode == 0xC8 || e.opcode == 0xC9) return true;
          }
          return false;
        };
        std::size_t tracksWithExactNotes = 0;
        std::size_t tracksCompared = 0;
        std::string countMismatch;
        for (std::size_t t = 0; t < comparedTracks; ++t) {
          if (trackHasCountedLoop(ff7Model, t)) continue;
          ++tracksCompared;
          const std::size_t model = notesOnTrack(ff7Model, t);
          const std::size_t back = notesOnTrack(reread.value, t);
          if (model == back) {
            ++tracksWithExactNotes;
          } else if (countMismatch.empty()) {
            countMismatch = "track " + std::to_string(t + 1) + ": " + std::to_string(model) +
                            " model note(s), " + std::to_string(back) + " re-decoded";
          }
        }
        Check(tracksWithExactNotes == tracksCompared,
              std::string(ff7Case.label) +
                  ": every written track without a counted loop re-decodes with the model's own note "
                  "count - the loop stays in its own track (" + std::to_string(tracksWithExactNotes) +
                  " of " + std::to_string(tracksCompared) + ")" +
                  (countMismatch.empty() ? "" : "; first mismatch: " + countMismatch));
      }
      // THE UNEDITED DRIVER: the driver image and everything else below the song header, and the
      // sample/fill data above both song regions, are the base's byte for byte.
      std::size_t belowHeaderDiff = 0;
      for (std::uint32_t a = 0; a < baseProbe.headerAram; ++a) {
        if (base.aram()[a] != outSnapshot.value.aram()[a]) ++belowHeaderDiff;
      }
      Check(belowHeaderDiff == 0,
            std::string(ff7Case.label) +
                ": the driver image and runtime tables below the song are the base's (" +
                std::to_string(belowHeaderDiff) + " differing byte(s))");
      const std::uint32_t baseRegionEnd = baseProbe.trackRegionAram + baseProbe.span;
      const std::uint32_t outRegionEnd = outProbe.trackRegionAram + outProbe.span;
      const std::uint32_t firstFree = std::max(baseRegionEnd, outRegionEnd);
      std::size_t aboveDiff = 0;
      for (std::uint32_t a = firstFree; a < 0x10000; a = static_cast<std::uint32_t>(a + 1)) {
        if (base.aram()[a] != outSnapshot.value.aram()[a]) ++aboveDiff;
      }
      Check(aboveDiff == 0, std::string(ff7Case.label) +
                                ": the sample data above both song regions is the base's (" +
                                std::to_string(aboveDiff) + " differing byte(s))");
      std::printf("  %s: %d track(s), %d note(s), %d V4 event(s), %d dropped, re-imported %zu "
                  "track(s)/%zu note(s)\n",
                  ff7Case.label, exported.value.tracksWritten, exported.value.notesWritten,
                  exported.value.eventsWritten, exported.value.droppedEvents,
                  reread.ok() ? reread.value.tracks.size() : 0,
                  reread.ok() ? reread.value.noteCount : 0);
    }
    if (!anyFixture) {
      std::printf("  SKIP  no FF7PSF fixture to convert from\n");
    }
  }

  // ---- 10. THE LFO ROUND TRIP: THE MEASURED LAW IN BOTH DIRECTIONS ------------------------------
  //
  // THE DEFECT THIS PINS, AND WHY IT IS COUPLED TO THE IMPORT. The direct measurement (docs/82 3.1,
  // 2026-10-19) recast FF6's two `$C9` operands: raw[1] is the FREQUENCY knob (f = 102.63/raw1, tempo-
  // independent) and raw[2] & $3F is the AMPLITUDE knob (pitch-relative cents). FF7's rate law is
  // loop-aware - f = 243.75 / (code x the shape's loop) - so the exporter must read the model shape's OWN
  // loop and invert the measured frequency law; it must also invert the measured AMPLITUDE law through the
  // player's depth law. The previous exporter inverted the obsolete increment law and the old depth anchor.
  //
  // THE MODEL THIS SECTION EXPORTS is exactly what the importer emits for the corpus's common FF6 setting
  // (frequency operand 18 -> 5.70 Hz, amplitude operand 23 -> 18.0 cents, delay 48 -> ramped onset):
  //   0xB4 {delay 48, rate code 3, shape 8}  -> f = 243.75/(3 x 16) = 5.078 Hz on the triangle's grid,
  //                                             and form 08 is the ramped triangle (the measured onset)
  //   0xB5 {depth 15}                        -> the player renders 17.2 cents p-p
  // The inverse must emit raw[1] = lround(102.63 / 5.078) = 20 and raw[2] = 22 (the amplitude operand whose
  // measured cents are nearest the model depth's 17.2). The OLD inverse would have emitted a rate operand
  // two orders of magnitude away, which is why import and export landed together. The RAMP does not travel
  // through the FF6 operands: the V4 driver produces it itself from the non-zero delay.
  std::printf("== 10. LFO: the measured frequency and amplitude laws are mutual inverses ==\n");
  {
    Sequence lfoModel;
    lfoModel.ppqn = 48;
    lfoModel.tracks.resize(1);
    Track& lfoTrack = lfoModel.tracks[0];
    auto pushControl = [&](std::uint8_t opcode, std::uint8_t a, std::uint8_t b, std::uint8_t c,
                           std::uint32_t offset, std::int32_t tick) {
      Event e;
      e.offset = offset;
      e.opcode = opcode;
      e.category = Category::Control;
      e.operandBytes = 3;
      e.raw = {a, b, c};
      e.tick = tick;
      lfoTrack.events.push_back(e);
    };
    // The event pair the importer emits for FF6 frequency operand 18 / amplitude operand 23 / delay 48:
    // 0xB4 {delay 48, rate code 3, shape 8 (ramped triangle)}, 0xB5 {depth 15}. (The code is the shape-9
    // grid point nearest the source frequency - form 08 shares its 16-entry loop; the exporter must invert
    // THAT loop and the measured amplitude law.)
    pushControl(0xB4, 48, 3, 8, 0, 0);
    pushControl(0xB5, 15, 0, 0, 4, 0);
    Event lfoNote;
    lfoNote.offset = 6;
    lfoNote.opcode = 0x00;
    lfoNote.category = Category::Note;
    lfoNote.tick = 0;
    lfoNote.deltaTime = 192;
    lfoNote.duration = 190;
    lfoNote.key = 60;
    lfoTrack.events.push_back(lfoNote);
    Event lfoEnd;
    lfoEnd.offset = 9;
    lfoEnd.opcode = 0xA0;
    lfoEnd.category = Category::End;
    lfoEnd.tick = 192;
    lfoTrack.events.push_back(lfoEnd);
    lfoTrack.endTick = 192;
    lfoTrack.reachedEnd = true;

    SpcExportOptions lfoOptions = options;
    lfoOptions.title = "lfo-roundtrip";
    auto lfoExport = exportFf6Spc(lfoModel, base, lfoOptions);
    Check(lfoExport.ok(), "the shape-9 vibrato model exports: " +
                              (lfoExport.ok() ? std::string("ok") : lfoExport.error.detail));
    if (lfoExport.ok()) {
      auto outParsed = SpcSnapshot::fromBytes(lfoExport.value.spc);
      Check(outParsed.ok(), "the LFO export parses as a .spc");
      if (outParsed.ok()) {
        const Ff6AramProbe outProbe = probeFf6SpcAram(outParsed.value.aram());
        Check(outProbe.isFf6, "the LFO export is still an FF6 snapshot: " + outProbe.reason);
        // Locate the one `$C9` the encoder wrote, inside the song region only.
        std::uint32_t c9 = 0;
        int hits = 0;
        if (outProbe.isFf6) {
          const std::uint16_t capacity = ff6SpcSongRegionCapacity(outParsed.value, outProbe);
          const std::uint32_t begin = outProbe.trackRegionAram;
          const std::uint32_t end =
              begin + std::min<std::uint32_t>(capacity, 0x10000u - begin);
          for (std::uint32_t at = begin; at + 3 < end; ++at) {
            if (outParsed.value.readAram(static_cast<std::uint16_t>(at)) == 0xC9) {
              if (hits == 0) c9 = at;
              ++hits;
            }
          }
        }
        Check(hits == 1, "the export wrote exactly one $C9 (" + std::to_string(hits) + ")");
        if (hits == 1) {
          // FF6 `$C9` order: delay, raw[1] (frequency operand), raw[2] (amplitude operand).
          const int gotDelay = outParsed.value.readAram(static_cast<std::uint16_t>(c9 + 1));
          const int gotFrequency = outParsed.value.readAram(static_cast<std::uint16_t>(c9 + 2));
          const int gotAmplitude = outParsed.value.readAram(static_cast<std::uint16_t>(c9 + 3));
          std::printf("  exported $C9 = delay %d, frequency operand %d, amplitude operand %d "
                      "(want 48, 20, 22)\n", gotDelay, gotFrequency, gotAmplitude);
          Check(gotDelay == 48, "the delay operand survives the round trip (" +
                                    std::to_string(gotDelay) + ")");
          // 102.63 / 5.078 Hz = 20.21 -> operand 20. A 2-entry-loop inverse or an increment-based one
          // would write a completely different number here, which is what this check exists for.
          Check(gotFrequency == 20, "the frequency operand is the measured inverse, 20 (102.63/5.078 Hz; "
                                    "got " + std::to_string(gotFrequency) + ")");
          Check(gotAmplitude == 22, "the amplitude operand is the measured inverse of depth 15, 22 (got " +
                                        std::to_string(gotAmplitude) + ")");
          // And the file's own law values confirm it: 102.63/20 = 5.13 Hz (17.9 cents from the model's
          // 5.078) and amplitude operand 22 = 17.2 cents (within a tenth of a cent of depth 15's 17.2).
          const double fileHz = akseq::codec::snes::kFf6LfoHalfClockHz / std::max(1, gotFrequency);
          const double modelHz = 243.75 / (3.0 * 16.0);
          Check(std::fabs(1200.0 * std::log2(fileHz / modelHz)) < 30.0,
                "the exported frequency operand re-reads the model's frequency within 30 cents");
          Check(std::fabs(akseq::codec::snes::ff6LfoAmplitudeCentsPp(gotAmplitude) -
                          akseq::codec::snes::ff7LfoRenderedCentsPp(15)) < 0.5,
                "the exported amplitude operand re-reads the model depth's cents p-p within 0.5 cents");
        }
        // AND THE OTHER DIRECTION: the exported snapshot, re-imported, must describe the same LFO the
        // model asked for - same shape, same depth, same delay, and the same rate to within the
        // shape-9 grid step.
        auto reread = decodeFf6SpcToFf7(outParsed.value);
        Check(reread.ok(), "the exported snapshot re-imports: " +
                               (reread.ok() ? std::string("ok") : reread.error.detail));
        if (reread.ok()) {
          int rateCode = -1, shape = -1, depth = -1, delay = -1;
          for (const Track& track : reread.value.tracks) {
            for (const Event& e : track.events) {
              if (e.opcode == 0xB4 && rateCode < 0) {
                delay = e.raw[0];
                rateCode = e.raw[1];
                shape = e.raw[2];
              }
              if (e.opcode == 0xB5 && depth < 0) depth = e.raw[0];
            }
          }
          // The re-import sees delay 48 (non-zero), so the measured onset ramp selects form 08 - the same
          // ramped triangle the model carried. The RAMP is therefore a property of the written operands,
          // which is why it needs no model event of its own.
          Check(shape == 8, "the re-imported event is the RAMPLED triangle shape 8 (the delay is non-zero)");
          Check(rateCode == 3, "the re-imported rate code is the ramped triangle's grid point for the "
                               "written frequency (3 = 5.078 Hz; got " + std::to_string(rateCode) + ")");
          Check(depth == 15, "the re-imported depth is the measured amplitude mapping of the written "
                             "operand 22 (15; got " + std::to_string(depth) + ")");
          Check(delay == 48, "the re-imported delay is the model's 48 (" + std::to_string(delay) + ")");
          // The grid check, in cents: the emitted code's frequency must be the nearest point on the
          // ramped triangle's 16-entry loop to the model's intended 243.75/(3 x 16) Hz.
          const double intendedHz = 243.75 / (3.0 * 16.0);
          const double gotHz = 243.75 / (static_cast<double>(rateCode) * 16.0);
          const double cents = std::fabs(1200.0 * std::log2(gotHz / intendedHz));
          Check(cents <= 1200.0 * std::log2(3.0 / 2.0) + 1.0,
                "the re-imported rate code is the nearest 16-entry-loop grid point to the model's frequency (" +
                    std::to_string(cents) + " cents away, one grid step)");
        }
      }
    }
  }

  // ---- 11. THE PAN-LFO BAKE: A MODEL PAN LFO BECOMES A `$C7 PanFade` CHAIN ---------------------
  //
  // THE USER'S 2026-10-20 RULING: "Panbrello must be baked with pan slides that FF4/5/6snes use if those
  // are the output drivers". FF6's sequence language has no pan-LFO command and cannot write a pan
  // register between notes, so a model pan LFO (`0xBD` depth + `0xBC` rate/shape) is expanded into a chain
  // of the driver's own `$C7 PanFade` at a bounded tick stride, riding the event ticks the track already
  // has. This injects an LFO into the measured FF6 song's model, exports it, and checks the written stream
  // and the report. Without the bake the events are DROPPED ("FF6 has no pan LFO") and neither check can
  // pass.
  std::printf("== 11. pan LFO: baked into the target's own $C7 PanFade chain ==\n");
  {
    Sequence withPan = seqRom;
    Event depth;
    depth.offset = 0xFFFF0001u;
    depth.opcode = 0xBD;
    depth.operandBytes = 1;
    depth.category = Category::Control;
    depth.mnemonic = "PanLfoDepth";
    depth.raw[0] = 90;  // half-depth in the model's 0..127 pan units
    depth.tick = 0;
    Event arm;
    arm.offset = 0xFFFF0002u;
    arm.opcode = 0xBC;
    arm.operandBytes = 2;
    arm.category = Category::Control;
    arm.mnemonic = "PanLfo";
    arm.raw[0] = 17;  // rate code: 243.75 / (17 * 16) = 0.896 Hz on the 16-entry triangle
    arm.raw[1] = 9;   // the plain triangle form
    arm.tick = 0;
    withPan.tracks[0].events.insert(withPan.tracks[0].events.begin(), arm);
    withPan.tracks[0].events.insert(withPan.tracks[0].events.begin(), depth);
    const auto panExport = exportSnesSpc("ff6", withPan, snapshotBytes, options);
    Check(panExport.ok(), "a model carrying a pan LFO exports: " +
                              (panExport.ok() ? std::string("ok") : panExport.error.detail));
    if (panExport.ok()) {
      bool namedBake = false;
      bool namedDrop = false;
      for (const std::string& line : panExport.value.diagnostics) {
        if (line.find("baked into this target's own $C7 PanFade chain") != std::string::npos) {
          namedBake = true;
        }
        if (line.find("PanLfo") != std::string::npos &&
            line.find("baked") == std::string::npos) {
          namedDrop = true;
        }
      }
      Check(namedBake, "the report names the pan LFO as a $C7 PanFade chain, with its byte cost");
      Check(!namedDrop, "and it is not reported as a dropped PanLfo class any more");
      const auto rereadPan = SpcSnapshot::fromBytes(panExport.value.spc);
      Check(rereadPan.ok(), "the baked export parses");
      if (rereadPan.ok()) {
        const auto panModel = decodeFf6SpcToFf7(rereadPan.value);
        Check(panModel.ok(), "the baked export re-imports");
        if (panModel.ok()) {
          int fades = 0;
          int firstPan = -1;
          int minPan = 127;
          int maxPan = 0;
          for (const Track& track : panModel.value.tracks) {
            for (const Event& e : track.events) {
              if (e.opcode != 0xAB) continue;
              ++fades;
              if (firstPan < 0) firstPan = static_cast<int>(e.raw[1] & 0x7F);
              minPan = std::min(minPan, static_cast<int>(e.raw[1] & 0x7F));
              maxPan = std::max(maxPan, static_cast<int>(e.raw[1] & 0x7F));
            }
          }
          std::printf("  baked %d PanFade step(s); pan range %d..%d\n", fades, minPan, maxPan);
          Check(fades >= 2,
                "the written stream carries the pan LFO as more than one $C7 PanFade step, not a single "
                "one-way slide (" + std::to_string(fades) + " step(s))");
          Check(maxPan > minPan,
                "and the chain MOVES the pan (range " + std::to_string(minPan) + ".." +
                    std::to_string(maxPan) + "), which a single static pan would not");
        }
      }
    }
  }

  std::printf("ff6_spc_export: %d check(s), %d failure(s)\n", g_checks, g_failures);
  return g_failures == 0 ? 0 : 1;
}
