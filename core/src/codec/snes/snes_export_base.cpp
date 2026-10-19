// The supplied SPC export bases: see `snes_export_base.h` for what they are and why they exist.
//
// THE GENERATED HEADERS ARE INCLUDED HERE AND NOWHERE ELSE. Each is ~414 KB of byte initialisers; keeping
// them out of the public header means only this one translation unit pays that compile cost, and the rest
// of the build sees a two-line function instead of three 65,920-byte arrays.
#include "akseq/codec/snes/snes_export_base.h"

#include "akseq/codec/snes/ff4_export_base_generated.h"
#include "akseq/codec/snes/ff5_export_base_generated.h"
#include "akseq/codec/snes/ff6_export_base_generated.h"

#include <array>
#include <cstddef>

namespace akseq::codec::snes {
namespace {

// The three images are the same shape by construction: the generator emits exactly the `.spc` container
// (0x100 header + 0x10000 ARAM + 0x80 DSP = 65,920 bytes), which is the size `SpcSnapshot::fromBytes`
// validates. Assert it here, at the point the arrays enter the build, so a regenerated/truncated header is
// a compile error rather than a runtime surprise in the writer.
constexpr std::size_t kSuppliedBaseBytes = 65920;
static_assert(kFf4ExportBase.size() == kSuppliedBaseBytes);
static_assert(kFf5ExportBase.size() == kSuppliedBaseBytes);
static_assert(kFf6ExportBase.size() == kSuppliedBaseBytes);

// THE CONTAINER SIGNATURE, checked at compile time. `SpcSnapshot::fromBytes` refuses an image that does not
// begin "SNES-SPC700 Sound File Data"; the supplied bases are written by the same tool that records the
// source sha256, but a hand-edited generated header should fail HERE, not halfway through an export.
constexpr bool startsWithSpcSignature(const std::array<std::uint8_t, kSuppliedBaseBytes>& image) {
  constexpr char kSignature[] = "SNES-SPC700 Sound File Data";
  for (std::size_t i = 0; i + 1 < sizeof(kSignature); ++i) {
    if (image[i] != static_cast<std::uint8_t>(kSignature[i])) return false;
  }
  return true;
}
static_assert(startsWithSpcSignature(kFf4ExportBase), "the FF4 supplied base is not an .spc image");
static_assert(startsWithSpcSignature(kFf5ExportBase), "the FF5 supplied base is not an .spc image");
static_assert(startsWithSpcSignature(kFf6ExportBase), "the FF6 supplied base is not an .spc image");

}  // namespace

std::span<const std::uint8_t> suppliedSnesExportBase(std::string_view driverId) {
  // The ids are the driver registry's own (`driver::outputDriverById`), not a second naming scheme: "ff4",
  // "ff5" and "ff6" are exactly the three AKAO SNES output drivers this build registers (builtin_outputs.cpp).
  if (driverId == "ff4") return std::span<const std::uint8_t>(kFf4ExportBase);
  if (driverId == "ff5") return std::span<const std::uint8_t>(kFf5ExportBase);
  if (driverId == "ff6") return std::span<const std::uint8_t>(kFf6ExportBase);
  // FF7 is a host-image patcher, FF8/FF9 write PSF containers: they do not follow a `.spc` snapshot.
  return {};
}

}  // namespace akseq::codec::snes
