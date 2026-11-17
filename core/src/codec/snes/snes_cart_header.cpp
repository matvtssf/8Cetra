// THE SNES INTERNAL HEADER'S NAME FIELD. See the header for what this is for and why the offset is a
// measurement rather than a guess.
#include "akseq/codec/snes/snes_cart_header.h"

#include <cstddef>

namespace akseq::codec::snes {
namespace {

constexpr std::size_t kTitleBytes = 21;
constexpr std::size_t kHeaderBytes = 0x40;
constexpr std::size_t kLoRomHeader = 0x7FC0;
constexpr std::size_t kHiRomHeader = 0xFFC0;
// A copier header is 512 bytes and leaves the ROM size at a multiple of 1024 plus 512. This is the same
// rule `cleanRom` applies in akako_snes_v1.cpp; the probe reads its title AFTER stripping it, and so does
// this reader.
constexpr std::size_t kCopierHeader = 512;

std::uint16_t readLe16(std::span<const std::uint8_t> rom, std::size_t at) {
  return static_cast<std::uint16_t>(rom[at]) |
         static_cast<std::uint16_t>(static_cast<std::uint16_t>(rom[at + 1]) << 8);
}

// The map-mode byte values a real internal header uses: LoROM/HiROM with and without the extra-RAM and
// fast variants. Anything else means the 0x7FC0/0xFFC0 window is code or sample data, not a header.
bool mapModeIsSnes(std::uint8_t mode) {
  switch (mode) {
    case 0x20: case 0x21: case 0x22: case 0x23: case 0x25:
    case 0x30: case 0x31: case 0x32: case 0x33: case 0x35:
      return true;
    default:
      return false;
  }
}

bool headerValid(std::span<const std::uint8_t> rom, std::size_t at) {
  if (at + kHeaderBytes > rom.size()) return false;
  if (!mapModeIsSnes(rom[at + 0x15])) return false;
  const std::uint32_t complement = readLe16(rom, at + 0x1C);
  const std::uint32_t checksum = readLe16(rom, at + 0x1E);
  return ((complement + checksum) & 0xFFFFu) == 0xFFFFu;
}

}  // namespace

std::string snesCartridgeTitle(std::span<const std::uint8_t> rom) {
  const std::size_t base = (rom.size() % 1024 == kCopierHeader) ? kCopierHeader : 0;
  std::size_t header = 0;
  bool found = false;
  for (const std::size_t candidate : {kLoRomHeader, kHiRomHeader}) {
    if (headerValid(rom, base + candidate)) {
      header = base + candidate;
      found = true;
      break;
    }
  }
  if (!found) return {};

  std::size_t length = 0;
  while (length < kTitleBytes && rom[header + length] != 0) ++length;
  std::string title(reinterpret_cast<const char*>(rom.data() + header), length);
  while (!title.empty() && title.back() == ' ') title.pop_back();
  // A CHECKSUM-VALID HEADER CAN STILL CARRY NON-TEXT. A few homebrew/patched images put Shift-JIS or raw
  // data in the name field; printing that as the game's name would be a defect, so the caller keeps the
  // localized catalogue title instead (empty here).
  for (const char c : title) {
    if (c < 0x20 || c > 0x7E) return {};
  }
  return title;
}

}  // namespace akseq::codec::snes
