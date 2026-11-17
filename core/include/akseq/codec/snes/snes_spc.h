// Akao Sequencer — writing EDITED songs back into a .spc snapshot (the FF4/FF5/FF6 output drivers).
//
// WHY THIS EXISTS. The user, 2026-10-18: "we need to do output drivers for FF4, 5 and 6 ... We have a
// definitive documentation and chart that explains how each driver works, we should now be able to
// output edited / new SPC files with these drivers ... when SPCs are exported when those drivers are
// used, they follow the unedited driver."
//
// THE RULE THAT SHAPES THE WHOLE DESIGN: the exported file FOLLOWS THE USER'S OWN UNEDITED DRIVER. This
// module never embeds, portmanteaus or redistributes a game's driver: the caller supplies a real `.spc`
// snapshot of the same game (the document the song came from, or the user's own file), and the exporter
// copies its ARAM wholesale — driver code, lookup tables, sample bank, directory, zero page — and
// replaces ONLY the song's own bytes plus the handful of pointer/DSP registers the song owns. That is
// the same legal and practical rule `docs/83 Section 6` states for FF8/FF9, holding here without the
// driver ever leaving the user's own container.
//
// THE CANONICAL MODEL IS FF7-SHAPED (akao::Sequence), as it is for every output driver (docs/84). Each
// per-driver encoder inverts the corresponding importer/converter:
//
//   FF4  docs/24, docs/27, docs/31, docs/45           akako_snes_v1.cpp / akako_snes_v1.h
//   FF5  docs/44, docs/58, docs/52                    akako_snes_v3.cpp / v3_convert.cpp
//   FF6  docs/49, docs/50, docs/55, docs/51           akako_snes_v4.cpp / v4_convert.cpp
//   CT   docs/94                                      the same V4 writer, `Ff6Variant::ChronoTrigger`
//   RD   docs/137                                     the same V4 writer, `Ff6Variant::BsGame`
//
// and the byte-level effect map is `docs/77-driver-effect-map.md` (the "chart" the user named). The
// per-driver header comment in `ff4_spc_encode.cpp`, `ff5_spc_encode.cpp` and `ff6_spc_encode.cpp`
// records which cells of docs/77 each encoder obeys.
//
// WHAT A DRIVER NEEDS FROM ITS BASE (and what the caller must therefore hand it):
//   * the 8 track-voice mapping the SNES S-DSP has: 8 voices, 64 KiB of ARAM, no pan register
//     (docs/77 Section 3.8) — hence 8 tracks, one voice each;
//   * the driver's own ROM-agnostic tables (note-length ladders, command-width tables) are already in
//     the base image, and are NOT re-emitted;
//   * the sample bank and its directory are the base's, untouched, because this build cannot build a
//     BRR bank out of a PlayStation ADPCM one. A song whose samples did not come from this family is
//     refused by name rather than exported to silence.
#pragma once

#include "akseq/base/error.h"
#include "akseq/codec/akao/akao_seq.h"
// The V4 variant enum: the `ct` output driver is the V4 writer bound to Chrono Trigger's rearranged copy.
#include "akseq/codec/snes/akao_snes_v4.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <map>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace akseq::codec::snes {

// --- the SPC container ------------------------------------------------------------------------------
//
// docs/24 Section 1 and the project's own `kSpc*` constants: a 0x100-byte header (signature, PC and the
// SPC700 registers at 0x25..0x2B, the 32-byte ID666 song title at 0x2E), then the 64 KiB of ARAM, then
// the 128 S-DSP registers. `loadSpc` already pins the read side; this is the write side of the same
// layout, kept beside it so a mismatch is a test failure rather than a file an emulator shrugs at.
inline constexpr std::size_t kSpcSnapshotSize = 0x100 + 0x10000 + 0x80;  // 0x10200 bytes

// A writable snapshot. Deliberately a plain value type: a driver may copy it, patch it and return bytes,
// and no file or UI is involved (docs/83 Section 2 rule 1).
class SpcSnapshot {
 public:
  SpcSnapshot() : bytes_(kSpcSnapshotSize, 0) {}

  // Parse a user's snapshot. Same rules as `loadSpc`: size and signature, no guessing.
  [[nodiscard]] static base::Result<SpcSnapshot> fromBytes(std::span<const std::uint8_t> bytes);

  [[nodiscard]] std::span<std::uint8_t> aram() noexcept;
  [[nodiscard]] std::span<const std::uint8_t> aram() const noexcept;
  [[nodiscard]] std::span<std::uint8_t> dsp() noexcept;
  [[nodiscard]] std::span<const std::uint8_t> dsp() const noexcept;

  // The SPC700 execution state the snapshot resumes with. A base snapshot already carries a live PC (it
  // is where the dumper caught the driver), and following the unedited driver means leaving it alone;
  // these exist for the honest case where a caller synthesised the image and must say what it resumes.
  [[nodiscard]] std::uint16_t pc() const noexcept;
  void setPc(std::uint16_t pc) noexcept;
  void setRegisters(std::uint8_t a, std::uint8_t x, std::uint8_t y, std::uint8_t p,
                    std::uint8_t sp) noexcept;

  [[nodiscard]] std::string title() const;
  // The ID666 song title, 32 bytes, NUL padded and NUL terminated when shorter. Latin-1 is the
  // convention the reader uses; a UTF-8 title is stored as its UTF-8 bytes, byte for byte.
  void setTitle(std::string_view title);

  [[nodiscard]] std::uint8_t readAram(std::uint16_t address) const noexcept;
  void writeAram(std::uint16_t address, std::uint8_t value) noexcept;
  void writeAramWord(std::uint16_t address, std::uint16_t value) noexcept;
  // Range-checked bulk write. False means the write would have left ARAM and NOTHING was written.
  [[nodiscard]] bool writeAramBlock(std::uint16_t address,
                                    std::span<const std::uint8_t> bytes) noexcept;

  void setDsp(std::uint8_t reg, std::uint8_t value) noexcept;
  [[nodiscard]] std::uint8_t dspReg(std::uint8_t reg) const noexcept;

  // The finished file: exactly `kSpcSnapshotSize` bytes.
  [[nodiscard]] std::vector<std::uint8_t> toBytes() const;

 private:
  // Heap-backed rather than inline `std::array<uint8_t, 65920>` so chaining `Result<SpcSnapshot>`
  // across UI preview / auto-bank / slot-bank / decode does not stack-overflow on Windows.
  std::vector<std::uint8_t> bytes_;
};

// --- the export contract -------------------------------------------------------------------------------

// What the caller may steer. Everything here is a fact about the SONG AND TARGET, never about a file.
struct SpcExportOptions {
  // The S-DSP has eight voices; a track beyond the eighth cannot be sounded (docs/77 Section 3.8).
  // The exporter writes the first `maxTracks` tracks and reports the rest — the caller's export modal is
  // what offers "consolidate the tracks" BEFORE it gets here (the user's 2026-10-18 request), so a
  // build that arrives with more tracks than this has already been told it is losing them.
  int maxTracks = 8;

  // The FF7-shaped model numbers programs in ITS OWN space (the importer's mapping produced those
  // numbers). The target driver's program change operand is the game's own sample slot/sample id, so
  // the caller supplies the map it used on import (reversed) or the identity map for an import that
  // kept the source's numbers (`replaceSoundbank` / identity mapping). Empty = identity.
  std::map<int, int> programMap;

  // TARGET SAMPLE SLOT -> THE DRIVER'S PER-SLOT PITCH-SCALE BYTE, when the caller has one (the PS1 -> BRR
  // transcode returns `Ps1TranscodeResult::slotTuning`). The FF4 driver reads the byte at `$FF00 +
  // $DB operand` and multiplies the note's period by it (byte 0x00 = unity, 0x01..0x7F = 1 + b/256,
  // 0x80..0xFF = b/256). Empty means "write the driver's unity byte 0x00 for every used slot", which is
  // what a sample written at the driver's natural-rate key needs. Only the FF4 writer consumes it.
  std::map<int, int> slotTuning;

  // Written into the container's ID666 title. Empty leaves the base's title alone.
  std::string title;

  // The SNES echo state: when the model carries one (FF4/5/6 snapshots do — docs/31, docs/44 §5.2,
  // docs/50), the exporter writes it into the S-DSP's echo registers so the exported snapshot's echo
  // follows the song rather than the file it was patched from. Set false only for a test that wants the
  // base's DSP block untouched.
  bool writeEchoState = true;

  // The base snapshot's title (`Options.title`) is the SONG title; this is the GAME name written to
  // the ID666 game field, when the caller has one. Empty keeps the base's.
  std::string gameTitle;

  // WHICH V4 VARIANT THIS TARGET'S UNMODIFIED DRIVER MUST BE. The `ct` output driver writes for Chrono
  // Trigger's rearranged V4-CT driver, so its base must be a CT snapshot: any other base would silently run
  // the wrong game's driver (an FF6 base boots FF6's V4 and misreads CT's `$F9-$FD` command lengths). The
  // writer refuses by name instead. `ff6` leaves this false and keeps its long-standing behaviour of
  // accepting either V4 base, because writing a CT snapshot through the `ff6` id was the documented route
  // before the `ct` target existed (docs/94 §6E).
  bool requireVariant = false;
  Ff6Variant expectedVariant = Ff6Variant::FinalFantasy6;

  // IS THE BASE 8CETRA'S OWN SUPPLIED REFERENCE SNAPSHOT? `suppliedSnesExportBase(driverId)` hands the
  // writer one complete unedited capture of the game, but it is ONE song's capture (the one with the largest
  // usable song region). A same-game export whose base came from there is writing into a DIFFERENT song's
  // driver state: the driver code, command tables and `$1F00` tuning page are global, but CT's `$1F80`
  // per-program envelopes and `$F120` percussion kit are that capture's, not the exported song's. The
  // writer keeps the base's tables (it does not fabricate pairs) and the report NAMES that fact instead of
  // letting the file sound subtly wrong. The caller sets this by comparing the bytes it passed with
  // `suppliedSnesExportBase` — the writer never opens a file or reaches into the driver registry.
  bool baseIsSuppliedReference = false;
};

struct SpcExportResult {
  // The .spc file bytes, exactly `kSpcSnapshotSize` long.
  std::vector<std::uint8_t> spc;
  int tracksWritten = 0;
  int notesWritten = 0;
  // Every event the encoder wrote, counted so a caller can see the conversion happened.
  int eventsWritten = 0;
  // THE SONG-REGION BUDGET, measured on the base: `regionBytesUsed` is the written track region's span and
  // `regionBytesAvailable` is the base's usable capacity (its own span plus the free `$FF` fill before the
  // snapshot's sample data). The export report prints them as used/available; a song that needs more than
  // the capacity is refused by name in the encoder, never truncated (the user's memory constraint).
  int regionBytesUsed = 0;
  int regionBytesAvailable = 0;
  // The tracks beyond `maxTracks`, and the events the target vocabulary cannot carry. A non-empty
  // diagnostic set is normal for a conversion; silence about a loss is not (docs/84 Section 3).
  int droppedTracks = 0;
  int droppedEvents = 0;
  std::vector<std::string> diagnostics;
};

// THE PER-DRIVER ENCODERS. Each takes the canonical model and the caller's UNEDITED snapshot of the same
// game, and returns a new snapshot. Declared here, together, so the dispatch below cannot silently omit
// one and a test can call a single driver directly. `exportRdSpc` (the `rd` id) is the ct-shaped wrapper:
// it validates the base as Radical Dreamers' own V4-BSGAME snapshot and binds the shared V4 encoder to
// `Ff6Variant::BsGame` (`rd_spc_encode.cpp`), which is the same design `snes_spc.cpp` uses for `ct`.
[[nodiscard]] base::Result<SpcExportResult> exportFf4Spc(const codec::akao::Sequence& sequence,
                                                         const SpcSnapshot& base,
                                                         const SpcExportOptions& options);
[[nodiscard]] base::Result<SpcExportResult> exportFf5Spc(const codec::akao::Sequence& sequence,
                                                         const SpcSnapshot& base,
                                                         const SpcExportOptions& options);
[[nodiscard]] base::Result<SpcExportResult> exportFf6Spc(const codec::akao::Sequence& sequence,
                                                         const SpcSnapshot& base,
                                                         const SpcExportOptions& options);
[[nodiscard]] base::Result<SpcExportResult> exportRdSpc(const codec::akao::Sequence& sequence,
                                                        const SpcSnapshot& base,
                                                        const SpcExportOptions& options);

// THE ONE ENTRY POINT the output drivers call. `driverId` is a stable driver id ("ff4", "ff5", "ff6",
// "ct", "rd"); an id this build has no encoder for is `UnsupportedValue` with the id named. `baseSpc` is
// the user's unedited snapshot; the container is validated here and again structurally by the driver's
// own probe.
[[nodiscard]] base::Result<SpcExportResult> exportSnesSpc(std::string_view driverId,
                                                          const codec::akao::Sequence& sequence,
                                                          std::span<const std::uint8_t> baseSpc,
                                                          const SpcExportOptions& options);

// --- shared prose the per-driver encoders must report --------------------------------------------------
//
// Every encoder names its losses. These helpers keep the wording identical across the three so the
// export dialog, the report line and the docs can be compared without a translation table.
[[nodiscard]] std::string droppedTracksLine(int dropped);
[[nodiscard]] std::string droppedEventsLine(int dropped);

// NO "no pan" HELPER: AN EARLIER VERSION OF THIS HEADER HAD ONE AND IT WAS WRONG. It claimed "SNES AKAO
// has no per-voice pan command (docs/77 Section 3.8)", but docs/77 Section 1's own PAN ROW gives FF4
// `$F3` pan/pan-fade, FF5 `$D4` pan and FF6 `$C6` pan, and all three decoders map them to the model's
// 0xAA/0xAB. All three encoders therefore CARRY pan (and say so in their reports); a dropped-pan sentence
// would have been a false loss claim. The FF4 encoder caught this against its decoder before it shipped
// (its file header records the contradiction), which is why the helper is gone rather than reworded.

}  // namespace akseq::codec::snes
