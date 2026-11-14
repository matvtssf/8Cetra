// Akao Sequencer — GameCube JAudio: the disc-image byte stream (raw ISO/GCM or RVZ).
//
// WHY AN INTERFACE. The set loader (`gc_set.h`) reads three things from a disc: the boot header, the FST region,
// and the audio files the FST names. For a raw ISO/GCM that is a file seek; for RVZ (Dolphin's WIA-v2 container:
// zstd-compressed clusters possibly reordered by the "RVZ packing" PRNG) the bytes live behind a decompression
// layer. Both present the SAME contract — `read(isoOffset, out)` — so `buildSetFromDiscImageFile` never knows
// which container it is reading, and the 1.4 GiB image is still never held whole.
//
// THE RVZ READER IS OURS, MEASURED (docs/194). It was ported from the session's validated Python reader
// (`scratch/gc/rvz.py`, used to extract the three Collector's Edition discs) and reads the documented RVZ
// layout with zstd decompression from the pinned `zstd` dependency. It is not Dolphin's code (Dolphin is
// GPL-3.0; this implementation is written from the format description and the measured layout).
//
// SUPPORTED: GameCube RVZ (disc type 2), compression `none` (0) and `zstd` (5), with or without the packing
// layer. Refused BY NAME: Wii RVZ (the partition model is a different reader), other compression methods
// (bzip2/LZMA/LZ4 — RVZ itself only uses zstd, but WIA siblings can carry them), truncated/corrupt tables.

#pragma once

#include "akseq/base/error.h"

#include <cstdint>
#include <filesystem>
#include <memory>
#include <span>
#include <string>

namespace akseq::codec::gc {

using base::Code;
using base::Error;

template <class T>
using Result = base::Result<T>;

// One GameCube disc image's ISO byte stream. `size()` is the DECOMPRESSED logical size (the ISO size RVZ's
// header states), so every FST offset and file length means what it means on a raw image.
class GcDiscImage {
 public:
  virtual ~GcDiscImage() = default;

  [[nodiscard]] virtual std::uint64_t size() const noexcept = 0;

  // Fills `out` with the bytes at logical ISO offset `offset`. False = a short read or an offset outside the
  // image; the caller turns that into its own named refusal (a set loader records the file and offset).
  [[nodiscard]] virtual bool read(std::uint64_t offset, std::span<std::uint8_t> out) = 0;

  // "iso"/"gcm"/"rvz" — for reports and the provenance line, never for a decision (the magic decides).
  [[nodiscard]] virtual std::string_view formatName() const noexcept = 0;
};

// Open a disc image: recognises a raw ISO/GCM by the GameCube boot magic at 0x1C and an RVZ by "RVZ\x01".
// Named refusals for: a file that is neither, a truncated/invalid RVZ, a Wii RVZ, and an RVZ whose compression
// method is not zstd/none.
[[nodiscard]] Result<std::unique_ptr<GcDiscImage>> openGcDiscImage(const std::filesystem::path& path);

}  // namespace akseq::codec::gc
