// Akao Sequencer - FF6 song loading FROM THE ROM. See the header for why this is shorter than FF5's.

#include "akseq/codec/snes/akao_snes_v4_rom.h"

#include <cstring>
#include <string>

namespace akseq::codec::snes {
namespace {

template <class T>
base::Result<T> failed(base::Code code, std::string detail) {
  base::Result<T> r;
  r.error.code = code;
  r.error.detail = std::move(detail);
  return r;
}

}  // namespace

Ff6RomProbe probeFf6Rom(std::span<const std::uint8_t> rom) {
  Ff6RomProbe p;
  // FF6 is a 3 MiB HiROM image, and the smallest thing that could hold the driver window plus the song
  // windows is 1 MiB. The size is a cheap gate before the title is even read.
  if (rom.size() < 0x100000) {
    p.reason = "not a 1 MB+ Super Famicom image";
    return p;
  }
  // THE INTERNAL TITLE. `FINAL FANTASY 6` at 0xFFC0 -- thirteen bytes plus the terminator, and the
  // compare stops at the name's length so the trailing copyright byte is not part of the test. The title
  // is NECESSARY BUT NOT SUFFICIENT: it survives a renamed dump, and on its own it would accept a hacked
  // image whose driver had moved, which would make every ARAM address in the table wrong.
  constexpr char kTitle[] = "FINAL FANTASY 6";
  p.title.assign(reinterpret_cast<const char*>(rom.data() + 0xFFC0), sizeof(kTitle) - 1);
  if (std::memcmp(rom.data() + 0xFFC0, kTitle, sizeof(kTitle) - 1) != 0) {
    p.reason = "the internal title is not FINAL FANTASY 6";
    return p;
  }
  // AND THE DRIVER MUST BE WHERE THE ADDRESSING ASSUMES. The window at 0x050710 is 5,888 bytes of the
  // driver's code and static tables, and all four of the round's anchors are inside it. A stretch of
  // zeroes here means this is not the image the table was built against.
  if (kFf6DriverRomBase + kFf6DriverImageBytes > rom.size()) {
    p.reason = "the image is too small to hold the driver window at 0x050710";
    return p;
  }
  int nonzero = 0;
  for (std::uint32_t i = 0; i < 128; ++i) {
    if (rom[kFf6DriverRomBase + i] != 0) ++nonzero;
  }
  if (nonzero < 64) {
    p.reason = "the driver window at 0x050710 is mostly empty";
    return p;
  }
  // THE NOTE LADDER IS THE FOURTH CHECK, AND IT IS THE ONE THAT MAKES THIS A PROBE RATHER THAN A GUESS.
  // docs/49 section 2.1 pins the whole ROM/ARAM mapping with tables whose content is independently known;
  // the ladder at 0x051CE1 is one of them, and it is fourteen bytes with a distinctive non-monotone
  // shape. An image that has the title but not the ladder is a different revision or a romhack, and
  // decoding it would produce plausible music from the wrong addresses.
  static constexpr std::uint8_t kLadder[14] = {0xC0, 0x60, 0x40, 0x48, 0x30, 0x20,
                                               0x24, 0x18, 0x10, 0x0C, 0x08, 0x06,
                                               0x04, 0x03};
  if (std::memcmp(rom.data() + kFf6RomNoteLadder, kLadder, sizeof(kLadder)) != 0) {
    p.reason =
        "the note ladder at 0x051CE1 is not FF6's: this image has the title but not the driver the "
        "song table was built against";
    return p;
  }
  p.isFf6Rom = true;
  p.songCount = kFf6RomSongCount;
  p.reason = "Final Fantasy VI, driver window and note ladder both present at the proven offsets";
  return p;
}

bool ff6RomSongIsComplete(std::size_t songIndex) noexcept {
  if (songIndex >= kFf6RomSongCount) return false;
  return kFf6RomSongs[songIndex].trackCount > 0;
}

base::Result<akseq::codec::akao::Sequence> decodeFf6RomSongToFf7(
    std::span<const std::uint8_t> rom, std::size_t songIndex, const Ff6ConvertOptions& options) {
  if (songIndex >= kFf6RomSongCount) {
    return failed<akseq::codec::akao::Sequence>(
        base::Code::TrackOutOfRange,
        "song index " + std::to_string(songIndex) + " is outside 0.." +
            std::to_string(kFf6RomSongCount - 1));
  }
  // REFUSE A DIFFERENT IMAGE RATHER THAN DECODING IT. The table is ours, so a table/ROM mismatch is
  // exactly the failure this check exists for, and the probe names which of its four checks failed.
  const Ff6RomProbe probe = probeFf6Rom(rom);
  if (!probe.isFf6Rom) {
    return failed<akseq::codec::akao::Sequence>(base::Code::BadSignature,
                                               "not the FF6 ROM this song table is valid for: " +
                                                   probe.reason);
  }
  auto decoded = decodeFf6RomSong(rom, kFf6RomSongs[songIndex]);
  if (!decoded.ok()) {
    return failed<akseq::codec::akao::Sequence>(decoded.error.code, decoded.error.detail);
  }
  // THE TITLE AND ID TRAVEL INTO THE SEQUENCE, so a caller that holds only the Sequence can still say
  // where it came from. The id is the song's ordinal in the table, which is a real song index and not a
  // zero: an exported PSF whose header id is 0 does not play.
  Ff6ConvertOptions effective = options;
  if (effective.songId == 1 && songIndex != 0) {
    effective.songId = static_cast<int>(songIndex) + 1;
  }
  return convertFf6SongToFf7(decoded.value, effective);
}

}  // namespace akseq::codec::snes
