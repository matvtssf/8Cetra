// Akao Sequencer - the FF6 (AKAO SNES V4) .spc snapshot probe/reader, and the SPC output encoder.
//
// =============================================================================================
// WHAT THIS FILE OWNS
// =============================================================================================
//
//   * `probeFf6SpcAram` / `decodeFf6AramSongToFf7` / `decodeFf6SpcToFf7` - the READ side of a snapshot:
//     find the V4 driver in ARAM, find the loaded song's 36-byte V4 header, and decode its tracks to
//     the FF7-shaped `akao::Sequence`. The header `ff6_spc_encode.h` records the design (and why the
//     decode reuses the ROM walk instead of forking it).
//   * `exportFf6Spc` - the WRITE side (declared in `snes_spc.h`): validate the base as FF6, copy it
//     wholesale, and replace the song's own bytes plus the pointers/DSP registers the song owns.
//
// =============================================================================================
// THE READER'S ANCHORS, ALL MEASURED RATHER THAN ASSUMED
// =============================================================================================
//
// On a real FF6 snapshot (`FF6SNES/316 The Prelude.spc`), re-measured while this file was written:
//
//     ARAM $1C00..$1C23 == the ROM's 36-byte V4 header  (0 of 36 mismatches)
//     ARAM $1C24..        == the ROM's track region      (0 of 100 mismatches at 0x085CC6)
//     the note ladder occurs at ARAM $17D1 and NOWHERE else in the 64 KiB (one hit)
//     ARAM $0ACD is `e8 24 8d 1c` -- the sequence-init routine's ARAM base immediate (docs/49 section 3)
//
// and the V4 header's first field `D` is the TRACK REGION's window-relative address, not the header's
// (docs/49 section 3's correction), which is why the synthetic image below is laid out as
// `header, then region` and why its "window" is derived rather than set to 0.
#include "akseq/codec/snes/ff6_spc_encode.h"

#include "akseq/chip/psx_reverb.h"
#include "akseq/codec/snes/akao_snes_v3_convert.h"  // the docs/46 ADSR tables, inverted here
#include "akseq/codec/snes/akao_snes_v4_rom.h"
#include "akseq/codec/snes/ff6_rom_songs_generated.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <map>
#include <string>
#include <vector>

namespace akseq::codec::snes {
namespace {

// --- the SPC700 address space, and the V4 driver's own anchors ---------------------------------

constexpr std::uint32_t kAramBytes = 0x10000;  // 64 KiB, the SPC700's whole address space
constexpr std::uint32_t kV4HeaderBytes = 0x24; // the 36-byte V4 header (docs/49 section 14.5ad)

// WHERE THE FF6 DRIVER PUTS THE LOADED SONG. These are FF6's own numbers, not choices: the
// sequence-init routine at ARAM `$0AC3` ends in the literal pair `mov a,#$24 / mov y,#$1c` (ARAM
// `$0ACD`/`$0ACF`), and it relocates every track pointer to that base. The probe READS that immediate
// and reports the base it found rather than trusting this constant; the constant is what FF6's own
// driver carries, and a driver whose immediate disagrees is not FF6's and is refused by name.
constexpr std::uint32_t kSongInitRoutineAram = 0x0AC3;
constexpr std::uint32_t kSongInitImmediateAram = 0x0ACD;
constexpr std::array<std::uint8_t, 4> kSongInitImmediate{0xE8, 0x24, 0x8D, 0x1C};  // a=#$24, y=#$1c

// The two-byte inter-song gap the ROM has after a song's track region (docs/49 section 14.5ad:
// "0x24 + span + 2"). A snapshot carries those bytes too; they are the first two bytes the WRITER may
// reuse when a rewritten stream is longer than the base's, and the capacity scan below skips them
// before looking for data that is NOT the song's.
constexpr std::uint32_t kInterSongGapBytes = 2;

std::uint16_t readU16(std::span<const std::uint8_t> bytes, std::size_t at) noexcept {
  return static_cast<std::uint16_t>(bytes[at] | (static_cast<std::uint16_t>(bytes[at + 1]) << 8));
}

void writeU16(std::span<std::uint8_t> bytes, std::size_t at, std::uint16_t value) noexcept {
  bytes[at] = static_cast<std::uint8_t>(value & 0xFF);
  bytes[at + 1] = static_cast<std::uint8_t>(value >> 8);
}

bool bytesEqual(std::span<const std::uint8_t> bytes, std::size_t at,
                std::span<const std::uint8_t> needle) noexcept {
  if (at + needle.size() > bytes.size()) return false;
  return std::equal(needle.begin(), needle.end(), bytes.begin() + static_cast<std::ptrdiff_t>(at));
}

template <class T>
base::Result<T> failed(base::Code code, std::string detail) {
  base::Result<T> r;
  r.error.code = code;
  r.error.detail = std::move(detail);
  return r;
}

std::string hex16(std::uint32_t value) {
  char buf[16];
  std::snprintf(buf, sizeof buf, "%04X", static_cast<unsigned>(value));
  return std::string(buf);
}

// THE DRIVER'S THREE STATIC TABLES, checked against the documented values. A ladder that is present
// but whose command-length/pitch tables are NOT at the addresses the ladder implies is not the driver
// this build knows how to read: the ladder's position fixes the driver's base, and every table's
// address is `base + (aram - $0200)` (docs/49 section 2.1). The three checks together are what makes
// "I found the ladder" into "I found the driver".
bool driverTablesMatch(std::span<const std::uint8_t> aram, std::uint32_t base,
                       std::string* reason) {
  const auto ladder = ff6DocumentedNoteLengths();
  const auto commandLengths = ff6DocumentedCommandLengths();
  const auto pitchTable = ff6DocumentedPitchTable();
  if (base + kFf6DriverImageBytes > aram.size()) {
    if (reason != nullptr) *reason = "the ladder is too near the end of ARAM to be the driver image";
    return false;
  }
  const std::uint32_t commandAt = base + kFf6CommandLengthsInDriver;
  if (!bytesEqual(aram, commandAt, commandLengths)) {
    if (reason != nullptr) {
      *reason = "the V4 note ladder is at ARAM $" + hex16(base + kFf6NoteLadderInDriver) +
                ", but the command-length table is not at $" + hex16(commandAt) +
                " -- this is not the FF6 (V4) driver";
    }
    return false;
  }
  const std::uint32_t pitchAt = base + kFf6PitchTableInDriver;
  std::array<std::uint8_t, 24> pitchBytes{};
  for (std::size_t i = 0; i < pitchTable.size(); ++i) {
    writeU16(pitchBytes, 2 * i, pitchTable[i]);
  }
  if (!bytesEqual(aram, pitchAt, pitchBytes)) {
    if (reason != nullptr) {
      *reason = "the V4 note ladder is at ARAM $" + hex16(base + kFf6NoteLadderInDriver) +
                ", but the pitch table is not at $" + hex16(pitchAt) +
                " -- this is not the FF6 (V4) driver";
    }
    return false;
  }
  (void)ladder;
  return true;
}

}  // namespace

// --- the probe ---------------------------------------------------------------------------------

Ff6AramProbe probeFf6SpcAram(std::span<const std::uint8_t> aram) {
  Ff6AramProbe probe;
  if (aram.size() < kAramBytes) {
    probe.reason = "a .spc's ARAM is 65536 bytes; this image has " + std::to_string(aram.size());
    return probe;
  }

  // 1. THE DRIVER'S OWN FINGERPRINT, searched over the whole 64 KiB. This is the same fourteen-byte
  //    non-monotone ladder `findFf6DriverRomBase` searches for in a cartridge, and docs/49 section 2.1
  //    measured that it occurs exactly once in the FF6 image and nowhere in FF4's or FF5's. In a
  //    snapshot it occurs exactly once, at ARAM $17D1 (re-measured here for 316 The Prelude).
  const auto ladder = ff6DocumentedNoteLengths();
  const auto found = std::search(aram.begin(), aram.end(), ladder.begin(), ladder.end());
  if (found == aram.end()) {
    probe.reason = "the AKAO SNES V4 driver's note ladder is not in this snapshot's ARAM";
    return probe;
  }
  const std::size_t ladderAt = static_cast<std::size_t>(found - aram.begin());
  if (ladderAt < kFf6NoteLadderInDriver) {
    probe.reason = "the V4 note ladder is at ARAM $" + hex16(static_cast<std::uint32_t>(ladderAt)) +
                   ", too low to be the driver image at $0200";
    return probe;
  }
  probe.driverAramBase =
      static_cast<std::uint16_t>(ladderAt - kFf6NoteLadderInDriver);

  // 2. THE DRIVER, not just its ladder: the command-length and pitch tables must be where the
  //    ladder's position says they are.
  {
    std::string reason;
    if (!driverTablesMatch(aram, probe.driverAramBase, &reason)) {
      probe.reason = std::move(reason);
      return probe;
    }
  }

  // 3. THE SONG'S ARAM BASE, read from the driver's own sequence-init immediate. FF6's driver says
  //    `#$24`/`#$1c`; a V4 driver that relocates elsewhere is not one this reader knows the song
  //    location for, and saying so is better than decoding whichever bytes follow.
  if (kSongInitImmediateAram + kSongInitImmediate.size() > aram.size() ||
      !bytesEqual(aram, kSongInitImmediateAram, kSongInitImmediate)) {
    probe.reason = "the V4 driver is present at ARAM $" + hex16(probe.driverAramBase) +
                   ", but its sequence-init routine does not set the song base to $1C24 (ARAM $0ACD "
                   "is not `e8 24 8d 1c`), so this snapshot's song location is unknown";
    return probe;
  }
  probe.trackRegionAram = static_cast<std::uint16_t>(0x1C24);
  probe.headerAram = static_cast<std::uint16_t>(probe.trackRegionAram - kV4HeaderBytes);

  // 4. THE SONG HEADER. The 36 bytes at $1C00 are the V4 header: D (the track region's address), E (the
  //    end address), the eight track pointers, and the second pointer set. The predicate below is the
  //    format's own (docs/49 section 11), with two differences stated:
  //      * `span >= 0x10` is the ROM CENSUS's rule, not the format's. It exists there to keep a
  //        whole-image scan from matching chance bytes; here the driver identity has already been
  //        proven, so a legitimately tiny song (or a freshly exported one) must not be refused. The
  //        bound used is the smallest a song can be: one byte of track region.
  //      * a pointer equal to E is NULL and is how an unused track is encoded.
  const std::uint32_t header = probe.headerAram;
  if (header + kV4HeaderBytes > aram.size()) {
    probe.reason = "the song header at ARAM $" + hex16(header) + " runs past the end of ARAM";
    return probe;
  }
  probe.trackRegionAddr = readU16(aram, header);
  probe.endAddr = readU16(aram, header + 2);
  probe.span = static_cast<std::uint16_t>(
      (static_cast<std::uint32_t>(probe.endAddr) - probe.trackRegionAddr) & 0xFFFFu);
  if (probe.span < 1) {
    probe.reason = "the song header at ARAM $" + hex16(header) +
                   " describes an empty track region (D = $" + hex16(probe.trackRegionAddr) +
                   ", E = $" + hex16(probe.endAddr) + ")";
    return probe;
  }
  if (static_cast<std::uint32_t>(probe.trackRegionAram) + probe.span > kAramBytes) {
    probe.reason = "the song's track region (ARAM $" + hex16(probe.trackRegionAram) + " + " +
                   std::to_string(probe.span) + " bytes) runs past the end of ARAM";
    return probe;
  }
  if (probe.trackRegionAram <
      probe.driverAramBase + static_cast<std::uint32_t>(kFf6DriverImageBytes)) {
    probe.reason = "the song's track region overlaps the driver image";
    return probe;
  }

  probe.tracksPresent = 0;
  for (int t = 0; t < kFf6TrackCount; ++t) {
    const std::size_t at = header + 4 + 2 * static_cast<std::size_t>(t);
    probe.trackPointers[static_cast<std::size_t>(t)] = readU16(aram, at);
    probe.altPointers[static_cast<std::size_t>(t)] = readU16(aram, header + 20 + 2 * static_cast<std::size_t>(t));
    const std::uint32_t pointer = probe.trackPointers[static_cast<std::size_t>(t)];
    if (pointer == probe.endAddr) continue;  // NULL, not invalid (docs/49 section 11)
    if (((pointer - probe.trackRegionAddr) & 0xFFFFu) >= probe.span) {
      probe.reason = "track " + std::to_string(t) + "'s pointer ($" + hex16(pointer) +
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

  probe.isFf6 = true;
  probe.reason = "the V4 driver is at ARAM $" + hex16(probe.driverAramBase) +
                 " and the song header at $" + hex16(header) + " names " +
                 std::to_string(probe.tracksPresent) + " track(s), D = $" +
                 hex16(probe.trackRegionAddr) + ", span " + std::to_string(probe.span);
  return probe;
}

// --- the reader --------------------------------------------------------------------------------

std::uint16_t ff6SpcSongRegionCapacity(const SpcSnapshot& snapshot,
                                       const Ff6AramProbe& probe) noexcept {
  if (!probe.isFf6) return 0;
  const std::span<const std::uint8_t> aram = snapshot.aram();
  const std::uint32_t regionStart = probe.trackRegionAram;
  std::uint32_t originalEnd = regionStart + probe.span;
  if (originalEnd > kAramBytes) originalEnd = kAramBytes;
  // The ROM's two-byte inter-song gap is the song's, not the driver's or the samples'; it is included
  // in the capacity because the driver reads nothing there (its region ends at E), and the first byte
  // that is NOT `$FF` after it is where the snapshot's sample/data region begins.
  std::uint32_t scan = std::min<std::uint32_t>(originalEnd + kInterSongGapBytes,
                                               static_cast<std::uint32_t>(aram.size()));
  while (scan < aram.size() && aram[scan] == 0xFF) ++scan;
  if (scan <= regionStart) return 0;
  return static_cast<std::uint16_t>(scan - regionStart);
}

base::Result<akao::Sequence> decodeFf6AramSongToFf7(std::span<const std::uint8_t> aram,
                                                    const Ff6ConvertOptions& options) {
  const Ff6AramProbe probe = probeFf6SpcAram(aram);
  if (!probe.isFf6) {
    return failed<akao::Sequence>(base::Code::BadSignature,
                                  "not an FF6 (AKAO SNES V4) snapshot this build can read: " +
                                      probe.reason);
  }

  // THE SYNTHETIC IMAGE THE ROM DECODER WALKS. Its layout must satisfy `buildFf6AramImage`'s
  // conditions: the header sits 0x24 bytes BEFORE the region it describes, and `window + D` equals the
  // region's offset. `window` is the one unknown - in a cartridge it is the 64 KiB bank base - so it is
  // DERIVED from where the header has to sit: `headerLocal + 0x24 - D`, which is non-negative by
  // construction because `headerLocal = max(0, D - 0x24)`.
  const std::uint32_t d = probe.trackRegionAddr;
  const std::uint32_t headerLocal = d >= kV4HeaderBytes ? d - kV4HeaderBytes : 0;
  const std::uint32_t regionLocal = headerLocal + kV4HeaderBytes;
  if (regionLocal < d) {
    // Impossible by construction, but a reader must not rely on arithmetic it has not checked.
    return failed<akao::Sequence>(base::Code::CorruptHeader,
                                  "the ARAM song header cannot be placed in the decoder's ROM-shaped "
                                  "view (D = $" +
                                      hex16(d) + ")");
  }
  const std::uint32_t imageBytes = regionLocal + probe.span;
  std::vector<std::uint8_t> image(imageBytes, 0);
  std::memcpy(image.data() + headerLocal, aram.data() + probe.headerAram, kV4HeaderBytes);
  std::memcpy(image.data() + regionLocal, aram.data() + probe.trackRegionAram, probe.span);

  Ff6RomSong song;
  song.title = "";
  song.romHeader = headerLocal;
  song.romTrackRegion = regionLocal;
  song.window = regionLocal - d;  // derived: the synthetic image's "window base"
  song.trackRegionAddr = probe.trackRegionAddr;
  song.endAddr = probe.endAddr;
  song.span = probe.span;
  song.trackCount = static_cast<std::uint8_t>(probe.tracksPresent);
  song.index12IsTie = 1;

  Ff6DecodeOptions decodeOptions;
  decodeOptions.cpuJumpBranch = options.cpuJumpBranch;
  auto decoded = decodeFf6RomSong(image, song, decodeOptions, kFf6DriverBaseUnknown);
  if (!decoded.ok()) {
    return failed<akao::Sequence>(decoded.error.code, decoded.error.detail);
  }
  auto converted = convertFf6SongToFf7(decoded.value, options);
  if (!converted.ok()) {
    return failed<akao::Sequence>(converted.error.code, converted.error.detail);
  }
  converted.value.diagnostics.push_back(
      "decoded from a .spc snapshot's ARAM: the V4 driver at $" + hex16(probe.driverAramBase) +
      ", the song header at $1C00 and the track region at $1C24 (the driver's own sequence-init "
      "immediate), " + std::to_string(probe.tracksPresent) + " track(s), span " +
      std::to_string(probe.span) + " byte(s); the driver's static tables were checked against the "
      "documented copies before the decode ran");
  return converted;
}

base::Result<akao::Sequence> decodeFf6SpcToFf7(const SpcSnapshot& snapshot,
                                               const Ff6ConvertOptions& options) {
  return decodeFf6AramSongToFf7(snapshot.aram(), options);
}

// --- the encoder (skeleton; the bytecode writer follows in the next increment) ------------------

base::Result<SpcExportResult> exportFf6Spc(const codec::akao::Sequence& sequence,
                                           const SpcSnapshot& base,
                                           const SpcExportOptions& options) {
  (void)sequence;
  (void)base;
  (void)options;
  return {SpcExportResult{},
          base::Error{base::Code::UnsupportedValue,
                      "the FF6 SPC encoder is not implemented yet (skeleton in ff6_spc_encode.cpp)"}};
}

}  // namespace akseq::codec::snes
