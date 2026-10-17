// 8Cetra — the ONE translation unit that owns the generated FF5 ROM table bytes (audit CORE-11).
//
// THE PROBLEM. `ff5_rom_songs_generated.h` is ~960 KB of byte arrays (67 zero pages, the shared driver
// image, per-song low patches, the 77 KB song blob and 66 sample directories). It used to be included by
// the PUBLIC header `akao_snes_v3_rom.h`, so every TU that named an FF5 ROM type parsed all of it — and
// because the arrays were inline constexpr, each of those TUs also paid for the constant data.
//
// THE FIX. The public header now declares the record types and the historical names as
// `std::span`/views, and this file includes the generated arrays once, then defines those spans. Callers
// keep writing `kFf5RomSongs[i]`, `.size()` and `.empty()`; only the storage moved, and exactly one object
// file carries it.
//
// DO NOT include ff5_rom_songs_generated.h anywhere else. Regenerate with tools/make_ff5_table.py, which
// emits the arrays with the same `...Data` suffixes this file expects.

#include "akseq/codec/snes/akao_snes_v3_rom.h"

#include "akseq/codec/snes/ff5_rom_songs_generated.h"

namespace akseq::codec::snes {

// The historical public names, now views over the generated arrays. Their sizes come from the arrays, so
// there is no second copy of the "67 songs / 66 directories" facts in hand-written code.
const std::span<const Ff5RomSong> kFf5RomSongs{kFf5RomSongsData};
const std::span<const std::uint8_t> kFf5DriverImage{kFf5DriverImageData};
const std::span<const std::array<std::uint8_t, 256>> kFf5ZeroPages{kFf5ZeroPagesData};
const std::span<const std::vector<Ff5LowPatch>> kFf5LowPatches{kFf5LowPatchesData};
const std::span<const std::uint8_t> kFf5SongData{kFf5SongDataRaw};
const std::span<const std::array<std::uint8_t, 256>> kFf5SampleDirectories{kFf5SampleDirectoriesData};

}  // namespace akseq::codec::snes
