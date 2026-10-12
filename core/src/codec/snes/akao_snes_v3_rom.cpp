// Akao Sequencer — FF5 ROM song loading. See the header for why a table of ours is the honest answer
// to "FF5 stores no song table".

#include "akseq/codec/snes/akao_snes_v3_rom.h"

#include <cstring>
#include <string>

namespace akseq::codec::snes {
namespace {

// A `.spc` is a 256-byte header, then 64 KiB of ARAM, then the DSP's 128 registers.
constexpr std::size_t kSpcHeaderBytes = 0x100;
constexpr std::size_t kAramBytes = 0x10000;
constexpr std::size_t kDspBytes = 0x80;
constexpr std::size_t kSpcTotal = kSpcHeaderBytes + kAramBytes + kDspBytes;

// The region the driver image occupies, from docs/44 section 2.5 and the decoder's own static-range
// list. Copying beyond it would overwrite song data or the sample area.
constexpr std::uint32_t kDriverAramLow = 0x0000;
constexpr std::uint32_t kDriverAramHigh = 0x1900;

// `base::Result<T>` carries the value and an Error, with no factory helper, so failures are built
// here rather than repeated at each return.
template <class T>
base::Result<T> failed(base::Code code, std::string detail) {
  base::Result<T> r;
  r.error.code = code;
  r.error.detail = std::move(detail);
  return r;
}

}  // namespace

Ff5RomProbe probeFf5Rom(std::span<const std::uint8_t> rom) {
  Ff5RomProbe p;
  if (rom.size() < 0x100000) {
    p.reason = "not a 1 MB+ Super Famicom image";
    return p;
  }
  // THE TITLE IS NECESSARY BUT NOT SUFFICIENT. It is the same bytes the sample-extraction profile
  // trusts, and it is the only identifier that survives a renamed dump.
  const bool titled = std::memcmp(rom.data() + 0xFFC0, "FINAL FANTASY 5", 15) == 0;
  if (!titled) {
    p.reason = "the internal title is not FINAL FANTASY 5";
    return p;
  }
  // AND THE DRIVER MUST BE WHERE THE ADDRESSING ASSUMES. Every offset in the table is a file
  // position, and the loader copies the driver from a fixed base; if a different revision put either
  // somewhere else, decoding would produce plausible nonsense instead of failing. Check the base by
  // requiring the first bytes of the driver image to look like the driver rather than padding.
  const std::uint32_t base = kFf5RomDriverBase;
  if (base + 4 > rom.size()) {
    p.reason = "the image is too small to hold the driver at 0x4044F";
    return p;
  }
  const std::uint8_t* d = rom.data() + base;
  // A stretch of zeroes means we are not looking at the driver.
  int nonzero = 0;
  for (int i = 0; i < 64; ++i) {
    if (d[i] != 0) ++nonzero;
  }
  if (nonzero < 32) {
    p.reason = "the driver region at 0x4044F is mostly empty";
    return p;
  }
  p.isFf5Rom = true;
  p.songCount = kFf5RomSongs.size();
  p.reason = "Final Fantasy V, driver image present at 0x4044F";
  return p;
}

base::Result<std::vector<std::uint8_t>> buildFf5SpcFromRom(std::span<const std::uint8_t> rom,
                                                          const Ff5RomSong& song) {
  if (!probeFf5Rom(rom).isFf5Rom) {
    return failed<std::vector<std::uint8_t>>(
        base::Code::BadSignature, "not the FF5 ROM this song table is valid for");
  }
  if (song.romOffset + song.byteCount > rom.size()) {
    return failed<std::vector<std::uint8_t>>(
        base::Code::TrackOutOfRange, "song data runs past the end of the image");
  }
  if (static_cast<std::uint32_t>(song.aramBase) + song.byteCount > kAramBytes) {
    return failed<std::vector<std::uint8_t>>(
        base::Code::TrackOutOfRange, "song data would run past the end of ARAM");
  }

  std::vector<std::uint8_t> spc(kSpcTotal, 0);

  // --- the DRIVER IMAGE ---------------------------------------------------------------------------
  // Copied from the ROM at the fixed base. The tables the decoder locates by signature (the note
  // lengths at $192F, the dispatch tables at $182B/$1887) all live inside this region, which is why
  // the decoder's "locate by pattern, fall back to documented values" logic works on a ROM song
  // exactly as it does on a snapshot.
  for (std::uint32_t aram = kDriverAramLow; aram < kDriverAramHigh; ++aram) {
    const std::uint32_t off = kFf5RomDriverBase + aram;
    if (off >= rom.size()) break;
    spc[kSpcHeaderBytes + aram] = rom[off];
  }

  // --- the SONG -----------------------------------------------------------------------------------
  // To the ARAM address the driver used. The eight track pointers inside the sequence are ABSOLUTE
  // ARAM addresses, so placing this anywhere else makes every one of them wrong.
  for (std::uint32_t i = 0; i < song.byteCount; ++i) {
    spc[kSpcHeaderBytes + song.aramBase + i] = rom[song.romOffset + i];
  }

  // --- the header ---------------------------------------------------------------------------------
  // `loadSpc` validates the SIGNATURE and the size, then reads the title, the PC and the ARAM/DSP
  // blocks. Writing the real signature is what lets a synthesised image go through the SAME loader and
  // therefore the same decoder as a snapshot, rather than needing a second decode path that could
  // drift from the first.
  static constexpr char kSpcSignature[] = "SNES-SPC700 Sound File Data";
  std::memcpy(spc.data(), kSpcSignature, sizeof(kSpcSignature) - 1);
  const std::string title(song.title);
  const std::size_t n = title.size() < 31 ? title.size() : 31;
  std::memcpy(spc.data() + 0x2E, title.data(), n);
  // PC is left 0: a ROM song has no captured PC, and nothing in the decode path reads it.
  //
  // The DSP register file is left zeroed for the same reason: its contents are runtime state, not
  // song data. Anything that DOES read it - the converter takes its reverb decision from the echo
  // registers - therefore sees the documented default rather than a captured value, which is why the
  // snapshot path remains the better input whenever a snapshot exists.
  base::Result<std::vector<std::uint8_t>> out;
  out.value = std::move(spc);
  return out;
}

base::Result<akseq::codec::akao::Sequence> decodeFf5RomSongToFf7(
    std::span<const std::uint8_t> rom, std::size_t songIndex, const Ff5ConvertOptions& options) {
  if (songIndex >= kFf5RomSongs.size()) {
    return failed<akseq::codec::akao::Sequence>(base::Code::TrackOutOfRange, "song index is outside 0.." + std::to_string(kFf5RomSongs.size() - 1));
  }
  auto spc = buildFf5SpcFromRom(rom, kFf5RomSongs[songIndex]);
  if (!spc.ok()) return failed<akseq::codec::akao::Sequence>(spc.error.code, spc.error.detail);
  return decodeFf5SpcToFf7(*spc, options);
}

}  // namespace akseq::codec::snes
