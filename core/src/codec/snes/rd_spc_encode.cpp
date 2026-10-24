// Akao Sequencer — the RADICAL DREAMERS (AKAO SNES V4 **BSGAME**) `.spc` output driver.
//
// The header `rd_spc_encode.h` records WHY this target exists, the measured ARAM layout and the region
// capacity rule; `snes_spc.h` records the shared "follow the user's unedited driver" contract. This file
// is the ct-shaped `rd` entry point plus the structural probe/report it needs:
//
//   * `probeRdSpc` — an independent structural check of the base (the four BSGAME tables, the sequence-init
//     block and the V4 song header). The shared encoder also probes (`probeFf6SpcAram` + BsGame); this one
//     exists so the `rd` id can name a foreign base in ITS OWN words before the shared encoder runs, and so
//     the per-driver region capacity is measured from the S-DSP directory the driver itself reads.
//   * `exportRdSpc` — validate the base, require `Ff6Variant::BsGame`, call the shared V4 encoder, check the
//     shared capacity against the measured RD rule, and append the RD-specific report lines (base tables,
//     instrument pages, region rule, start state, sample trade). It writes no byte of its own: the exported
//     file is the base snapshot with the song's bytes replaced exactly as `ff6_spc_encode.cpp` decides.
#include "akseq/codec/snes/rd_spc_encode.h"

#include "akseq/codec/snes/ff6_spc_encode.h"  // the shared V4 encoder/decoder entry points
#include "akseq/codec/snes/snes_export_base.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

namespace akseq::codec::snes {
namespace {

constexpr std::uint32_t kAramBytes = 0x10000;
constexpr std::size_t kSpcAramOffset = 0x100;

std::uint16_t readU16(std::span<const std::uint8_t> bytes, std::size_t at) noexcept {
  return static_cast<std::uint16_t>(bytes[at] | (static_cast<std::uint16_t>(bytes[at + 1]) << 8));
}

bool bytesEqual(std::span<const std::uint8_t> bytes, std::size_t at,
                std::span<const std::uint8_t> needle) noexcept {
  if (at + needle.size() > bytes.size()) return false;
  return std::equal(needle.begin(), needle.end(),
                    bytes.begin() + static_cast<std::ptrdiff_t>(at));
}

std::string hex16(std::uint32_t value) {
  char buffer[16];
  std::snprintf(buffer, sizeof buffer, "%04X", static_cast<unsigned>(value & 0xFFFFu));
  return std::string(buffer);
}

template <class T>
base::Result<T> failed(base::Code code, std::string detail) {
  base::Result<T> result;
  result.error.code = code;
  result.error.detail = std::move(detail);
  return result;
}

// THE DIRECTORY'S REGION LIMIT, in one place: the smallest used DIR entry START above `regionStart`.
// `found` is false when the directory names no sample above the song (the whole rest of ARAM is free).
struct DirRegionFacts {
  std::uint16_t limit = 0xFFFF;
  bool found = false;
};

DirRegionFacts dirRegionFacts(std::span<const std::uint8_t> aram, std::uint8_t dirPageReg,
                              std::uint16_t regionStart) noexcept {
  DirRegionFacts facts;
  const std::uint32_t dirBase = static_cast<std::uint32_t>(dirPageReg) << 8;
  // THE DIR TABLE IS 64 ENTRIES (a 256-byte page). Reading past slot 63 would read the RD driver's
  // per-slot tuning page ($2300) as if it were a directory -- a measured trap, not a hypothetical.
  for (int slot = 0; slot < kRdDirSlots; ++slot) {
    const std::uint32_t at = dirBase + 4u * static_cast<std::uint32_t>(slot);
    if (at + 4u > static_cast<std::uint32_t>(aram.size())) break;
    const std::uint16_t start = readU16(aram, at);  // START word; the LOOP word at +2 is not a boundary
    if (start == 0 || start == 0xFFFF) continue;    // unused slot
    if (start <= regionStart) continue;             // below this song's region
    if (!facts.found || start < facts.limit) {
      facts.limit = start;
      facts.found = true;
    }
  }
  return facts;
}

}  // namespace

// --- the BSGAME command table ------------------------------------------------------------------

std::span<const std::uint8_t> rdSpcCommandWidths() noexcept {
  return ff6DocumentedCommandLengthsForVariant(Ff6Variant::BsGame);
}

const char* rdSpcCommandName(std::uint8_t opcode) noexcept {
  return ff6CommandNameForVariant(opcode, Ff6Variant::BsGame);
}

// --- the structural probe ----------------------------------------------------------------------

RdSpcProbe probeRdSpc(const SpcSnapshot& snapshot) {
  RdSpcProbe probe;
  const std::span<const std::uint8_t> aram = snapshot.aram();
  const std::span<const std::uint8_t> dsp = snapshot.dsp();
  if (aram.size() < kAramBytes) {
    probe.reason = "a .spc's ARAM is 65536 bytes; this image has " + std::to_string(aram.size());
    return probe;
  }

  // 1. THE DRIVER'S IDENTITY. The V4 note ladder is searched for (it occurs exactly once in every RD
  //    capture) and then the three tables are required at the BSGAME driver-relative offsets, exactly as
  //    the shared probe does: "I found the ladder" is not the same fact as "I found THIS driver".
  const std::span<const std::uint8_t> ladder = ff6DocumentedNoteLengths();
  const auto found = std::search(aram.begin(), aram.end(), ladder.begin(), ladder.end());
  if (found == aram.end()) {
    probe.reason = "the AKAO SNES V4 driver's note ladder is not in this snapshot's ARAM";
    return probe;
  }
  const std::size_t ladderAt = static_cast<std::size_t>(found - aram.begin());
  if (ladderAt < kBsGameNoteLadderInDriver) {
    probe.reason = "the V4 note ladder is at ARAM $" + hex16(static_cast<std::uint32_t>(ladderAt)) +
                   ", too low to be the BSGAME driver image loaded at $" + hex16(kRdDriverAramBase);
    return probe;
  }
  const std::uint32_t base = static_cast<std::uint32_t>(ladderAt - kBsGameNoteLadderInDriver);
  if (base != kRdDriverAramBase) {
    probe.reason = "the V4 note ladder is at ARAM $" + hex16(static_cast<std::uint32_t>(ladderAt)) +
                   ", which puts the BSGAME driver image at $" + hex16(base) +
                   " instead of the measured load base $" + hex16(kRdDriverAramBase) +
                   "; this build only reads the RD driver at its measured base";
    return probe;
  }
  probe.driverAramBase = static_cast<std::uint16_t>(base);
  probe.commandLengthsAram = static_cast<std::uint16_t>(base + kBsGameCommandLengthsInDriver);
  probe.commandAddressesAram = static_cast<std::uint16_t>(base + kBsGameCommandAddressesInDriver);
  probe.pitchTableAram = static_cast<std::uint16_t>(base + kBsGamePitchTableInDriver);
  probe.noteLadderAram = static_cast<std::uint16_t>(base + kBsGameNoteLadderInDriver);
  probe.songHeaderAram = kRdSongHeaderAram;
  probe.songRegionAram = kRdSongRegionAram;

  const std::span<const std::uint8_t> commandLengths =
      ff6DocumentedCommandLengthsForVariant(Ff6Variant::BsGame);
  if (!bytesEqual(aram, probe.commandLengthsAram, commandLengths)) {
    probe.reason = "the V4 note ladder is at ARAM $" + hex16(probe.noteLadderAram) +
                   ", but the BSGAME command-length table is not at $" +
                   hex16(probe.commandLengthsAram) + " -- this is not the Radical Dreamers (V4-BSGAME) "
                   "driver";
    return probe;
  }
  // The pitch table is the shared twelve-word V4 table; compare it as little-endian bytes.
  const std::span<const std::uint16_t> pitch = ff6DocumentedPitchTable();
  std::array<std::uint8_t, 24> pitchBytes{};
  for (std::size_t i = 0; i < pitch.size(); ++i) {
    pitchBytes[2 * i] = static_cast<std::uint8_t>(pitch[i] & 0xFF);
    pitchBytes[2 * i + 1] = static_cast<std::uint8_t>(pitch[i] >> 8);
  }
  if (!bytesEqual(aram, probe.pitchTableAram, pitchBytes)) {
    probe.reason = "the V4 note ladder is at ARAM $" + hex16(probe.noteLadderAram) +
                   ", but the V4 pitch table is not at $" + hex16(probe.pitchTableAram) +
                   " -- this is not the Radical Dreamers (V4-BSGAME) driver";
    return probe;
  }
  // The 60 command-handler pointers must all land inside the driver image: a table of plausible-looking
  // words elsewhere is exactly what a wrong base would produce.
  const std::uint32_t imageEnd = base + kBsGameDriverImageBytes;
  for (int command = 0; command < 60; ++command) {
    const std::uint16_t handler = readU16(aram, probe.commandAddressesAram + 2 * command);
    if (handler < base || handler >= imageEnd) {
      probe.reason = "the BSGAME command-handler table at ARAM $" + hex16(probe.commandAddressesAram) +
                     " names handler $" + hex16(handler) + ", outside the driver image ($" +
                     hex16(base) + "..$" + hex16(imageEnd - 1) + ") -- this is not the Radical Dreamers "
                     "(V4-BSGAME) driver";
      return probe;
    }
  }
  // The driver's own sequence-init block, which is what relocates tracks to $2424. Located by content at
  // its measured address: a revision that carries another loader is refused rather than redirected.
  if (!bytesEqual(aram, kRdSequenceInitAram, kRdSequenceInitBytes)) {
    probe.reason = "the BSGAME driver is at ARAM $" + hex16(base) +
                   ", but its sequence-init block is not at $" + hex16(kRdSequenceInitAram) +
                   " (`e5 00 24 c4 00 e5 01 24 c4 01 e8 24 8d 24 9a 00 da`), so the song region's "
                   "address is not the measured $2424";
    return probe;
  }

  // 2. THE SONG HEADER at $2400, the predicate the shared reader also applies: D/E, eight pointers where
  //    a pointer equal to E is NULL, and a non-empty span wholly inside ARAM and outside the driver.
  const std::uint16_t header = kRdSongHeaderAram;
  if (header + 0x24 > aram.size()) {
    probe.reason = "the V4 song header at ARAM $" + hex16(header) + " runs past the end of ARAM";
    return probe;
  }
  probe.trackRegionAddr = readU16(aram, header);
  probe.endAddr = readU16(aram, header + 2);
  probe.span = static_cast<std::uint16_t>(
      (static_cast<std::uint32_t>(probe.endAddr) - probe.trackRegionAddr) & 0xFFFFu);
  if (probe.span < 1) {
    probe.reason = "the V4 song header at ARAM $" + hex16(header) + " describes an empty track region "
                   "(D = $" + hex16(probe.trackRegionAddr) + ", E = $" + hex16(probe.endAddr) + ")";
    return probe;
  }
  if (static_cast<std::uint32_t>(kRdSongRegionAram) + probe.span > kAramBytes) {
    probe.reason = "the song's track region (ARAM $" + hex16(kRdSongRegionAram) + " + " +
                   std::to_string(probe.span) + " bytes) runs past the end of ARAM";
    return probe;
  }
  if (kRdSongRegionAram < imageEnd) {
    probe.reason = "the song's track region overlaps the driver image";
    return probe;
  }
  probe.tracksPresent = 0;
  for (int track = 0; track < kFf6TrackCount; ++track) {
    const std::size_t at = header + 4 + 2 * static_cast<std::size_t>(track);
    probe.trackPointers[static_cast<std::size_t>(track)] = readU16(aram, at);
    const std::uint32_t pointer = probe.trackPointers[static_cast<std::size_t>(track)];
    if (pointer == probe.endAddr) continue;  // NULL, not invalid (docs/49 section 11)
    if (((pointer - probe.trackRegionAddr) & 0xFFFFu) >= probe.span) {
      probe.reason = "track " + std::to_string(track) + "'s pointer ($" + hex16(pointer) +
                     ") is outside the song's own region (D = $" + hex16(probe.trackRegionAddr) +
                     ", E = $" + hex16(probe.endAddr) + ")";
      return probe;
    }
    ++probe.tracksPresent;
  }
  if (probe.tracksPresent == 0) {
    probe.reason = "every track pointer in the V4 header is NULL";
    return probe;
  }

  // 3. THE SAMPLE-DIRECTORY BOUNDARY, which is the writable region's end (see the header).
  if (dsp.size() < 0x5E) {
    probe.reason = "the .spc carries no S-DSP register block, so the sample directory is unknown";
    return probe;
  }
  const std::uint8_t dirPageReg = dsp[kRdDirPageDsp];
  probe.dirPage = static_cast<std::uint16_t>(dirPageReg) << 8;
  const DirRegionFacts dir = dirRegionFacts(aram, dirPageReg, kRdSongRegionAram);
  probe.firstSampleStart = dir.found ? dir.limit : 0xFFFF;
  probe.capacity = rdSpcSongRegionCapacityBytes(aram, dirPageReg, kRdSongRegionAram);
  if (!dir.found) {
    probe.reason = "the S-DSP sample directory at ARAM $" + hex16(probe.dirPage) +
                   " names no used sample above the song region, so the region has no measured end";
    return probe;
  }
  if (probe.span > probe.capacity) {
    probe.reason = "the base snapshot's own song region (" + std::to_string(probe.span) +
                   " bytes at ARAM $" + hex16(kRdSongRegionAram) + ") runs into the sample directory "
                   "(first used sample $" + hex16(probe.firstSampleStart) + ", capacity " +
                   std::to_string(probe.capacity) + " bytes); this is not a usable RD base";
    return probe;
  }

  probe.isRd = true;
  probe.reason = "the BSGAME driver is at ARAM $" + hex16(base) + " (command lengths $" +
                 hex16(probe.commandLengthsAram) + ", handler addresses $" +
                 hex16(probe.commandAddressesAram) + ", pitch table $" + hex16(probe.pitchTableAram) +
                 ", note ladder $" + hex16(probe.noteLadderAram) + "), the song header is at $" +
                 hex16(header) + " with " + std::to_string(probe.tracksPresent) + " track(s), D = $" +
                 hex16(probe.trackRegionAddr) + ", span " + std::to_string(probe.span) +
                 " byte(s), the DIR page is $" + hex16(probe.dirPage) + " and its first used sample "
                 "starts at $" + hex16(probe.firstSampleStart) + " (" + std::to_string(probe.capacity) +
                 " byte(s) of writable region)";
  return probe;
}

// --- the region capacity -----------------------------------------------------------------------

std::uint32_t rdSpcSongRegionCapacityBytes(std::span<const std::uint8_t> aram, std::uint8_t dirPage,
                                           std::uint16_t regionStart) noexcept {
  const DirRegionFacts dir = dirRegionFacts(aram, dirPage, regionStart);
  if (!dir.found) {
    if (regionStart >= kAramBytes) return 0;
    return kAramBytes - regionStart;
  }
  if (dir.limit <= regionStart) return 0;
  return static_cast<std::uint32_t>(dir.limit) - regionStart;
}

std::uint32_t rdSpcSongRegionCapacity(const SpcSnapshot& snapshot, const RdSpcProbe& probe) noexcept {
  if (!probe.isRd) return 0;
  const std::span<const std::uint8_t> dsp = snapshot.dsp();
  if (dsp.size() < 0x5E) return 0;
  return rdSpcSongRegionCapacityBytes(snapshot.aram(), dsp[kRdDirPageDsp], probe.songRegionAram);
}

// --- the `rd` entry point ----------------------------------------------------------------------

base::Result<SpcExportResult> exportRdSpc(const codec::akao::Sequence& sequence,
                                          const SpcSnapshot& base,
                                          const SpcExportOptions& options) {
  // 1. THE BASE IS THE USER'S OWN UNEDITED RD SNAPSHOT: its driver is the one the file runs. This probe
  //    is independent of the shared one on purpose -- a disagreement between them is a defect in one of
  //    them, and the export should not proceed on a base this file cannot identify.
  const RdSpcProbe probe = probeRdSpc(base);
  if (!probe.isRd) {
    return failed<SpcExportResult>(
        base::Code::BadSignature,
        "the rd output driver follows the user's own unedited Radical Dreamers (V4-BSGAME) snapshot, and "
        "this base is not one: " +
            probe.reason +
            ". An `rd` export needs a Radical Dreamers .spc capture as its driver base; no bytes were "
            "written.");
  }

  // 2. THE SHARED V4 ENCODER, with the BSGAME variant REQUIRED (the `ct` route, docs/94 §6E). The base
  //    probe has already established the variant, so this guard is a contract statement as much as a
  //    check: no FF6/CT base can be written through the `rd` id.
  SpcExportOptions rdOptions = options;
  rdOptions.requireVariant = true;
  rdOptions.expectedVariant = Ff6Variant::BsGame;
  base::Result<SpcExportResult> encoded = exportFf6Spc(sequence, base, rdOptions);
  if (!encoded.ok()) return encoded;

  // 3. THE CAPACITY THE SHARED ENCODER USED MUST BE THE RD RULE (the DIR boundary), not FF6's `$FF`-fill
  //    scan. If a future change to the shared encoder loses the BsGame branch, the export must FAIL here
  //    rather than silently under-report the region -- a song that fits would be refused by the wrong
  //    number, or worse, a rule that reads other data as `$FF` fill would let a write cross the samples.
  const std::uint32_t expectedCapacity = rdSpcSongRegionCapacity(base, probe);
  if (encoded.value.regionBytesAvailable != static_cast<int>(expectedCapacity)) {
    return failed<SpcExportResult>(
        base::Code::CorruptHeader,
        "the shared V4 encoder reported " + std::to_string(encoded.value.regionBytesAvailable) +
            " byte(s) of region capacity, but the RD rule (first used S-DSP sample-directory START $" +
            hex16(probe.firstSampleStart) + " minus the region start $" + hex16(probe.songRegionAram) +
            ") says " + std::to_string(expectedCapacity) +
            " byte(s). The shared encoder is not applying the BsGame capacity rule; no bytes were "
            "returned.");
  }

  // 4. THE RD-SPECIFIC REPORT. Everything here is a fact the shared encoder cannot know: which tables and
  //    pages this base carries, why the region ends where it does, what the start redirect sets, and the
  //    sample trade a cross-source export makes.
  SpcExportResult result = std::move(encoded.value);
  result.diagnostics.push_back(
      "Radical Dreamers (V4-BSGAME) base: the driver is at ARAM $" + hex16(probe.driverAramBase) +
      " with its command-length table at $" + hex16(probe.commandLengthsAram) +
      ", its 60 command-handler addresses at $" + hex16(probe.commandAddressesAram) +
      ", the shared V4 pitch table at $" + hex16(probe.pitchTableAram) + " and the V4 note ladder at $" +
      hex16(probe.noteLadderAram) + "; the song header is at $" + hex16(probe.songHeaderAram) +
      " and the track region at $" + hex16(probe.songRegionAram) + ". The driver image, its tables and "
      "the sequence-init block were checked before anything was written.");
  result.diagnostics.push_back(
      "RD song region: written at ARAM $" + hex16(probe.songRegionAram) + ", capacity " +
      std::to_string(probe.capacity) + " byte(s) ending at the first used S-DSP sample-directory START ($" +
      hex16(probe.firstSampleStart) + ", DIR page $" + hex16(probe.dirPage) +
      "). RD captures reuse the bytes after the song (the game's sequence-upload window), so this rule is "
      "the directory's own boundary rather than FF6's `$FF`-fill scan -- that scan would stop on unrelated "
      "data and understate the region.");
  result.diagnostics.push_back(
      "RD instrument pages kept byte-identical from the base snapshot: per-slot tuning at ARAM $" +
      hex16(kRdTuningPageAram) + " and per-program envelope at $" + hex16(kRdEnvelopePageAram) +
      " (the pages the driver's own instrument loader at $1D33 names), plus the DIR at $" +
      hex16(probe.dirPage) + " and the whole sample bank. This is the driver's real data for a same-game "
      "export; the writer does not re-emit an approximation of it.");
  result.diagnostics.push_back(
      "RD track terminator: every written track ends with $EC, the only terminator the 24-capture corpus "
      "carries (32 sites; $EB/$ED/$EE/$EF/$FF occur zero times). $F7/$F8 echo feedback/FIR are not "
      "re-emitted as opcodes: they are the song's S-DSP echo state, written into the DSP registers from "
      "sequence.snesEcho when this model's state is a snapshot capture. $F4 VolumeAlt is not recoverable "
      "from the canonical model (the driver multiplies two 7-bit volume cells; the model keeps the "
      "product), so the writer emits that product through the track's $C4 volume command and names the "
      "approximation in its own loss tally.");
  result.diagnostics.push_back(
      "RD song start: the container's SPC700 PC is redirected to ARAM $0D4C, the driver's own song-reload "
      "CALL site (the routine at $0DE2 clears the per-track state, copies the exported header's pointer "
      "bytes from $2403 + dp $C2 into dp $02..$11, sets dp $00/$01 = $2424 - D, relocates each non-NULL "
      "pointer and clears its runtime cells); it returns to $0D4F, which writes the song's start "
      "parameters, resets SP and jumps to the main loop $02A5. The start state forces dp $C2 = $10 "
      "(header pointer set), splits the dp $C4/$C5 song-id pair and clears the S-DSP KON register (sets "
      "KOFF = $FF): the container restores all 128 DSP registers, and every RD capture carries a nonzero "
      "KON, so without this a fresh load would key on the base song's held notes before the exported song "
      "starts.");
  result.diagnostics.push_back(
      "RD samples: the exported file plays the SUPPLIED RD base snapshot's own sample bank (the DIR at $" +
      hex16(probe.dirPage) + " and the BRR payloads are byte-identical to the base). A cross-source export "
      "(a model whose samples came from another game) does NOT transplant its samples into this bank -- "
      "there is no PS1 -> BRR transcode for RD in this round -- so its program operands address RD's "
      "resident slots and the trade is named here rather than hidden.");
  if (options.baseIsSuppliedReference) {
    result.diagnostics.push_back(
        "RD note: the driver base is 8Cetra's SUPPLIED RD reference snapshot (the capture with the "
        "largest usable song region; all 24 captures share the same DIR/sample bank, so the region numbers "
        "are identical). Its zero page and DSP block are that capture's; open the song from its own RD "
        "`.spc` to export against its own capture state.");
  }
  base::Result<SpcExportResult> done;
  done.value = std::move(result);
  return done;
}

}  // namespace akseq::codec::snes
