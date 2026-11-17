// THE CARTRIDGE'S OWN NAME, READ FROM ITS OWN INTERNAL HEADER.
//
// WHY THIS EXISTS. The Song List's GAME row is the SOURCE's name: an ISO says "Final Fantasy VII disc 1", and
// a cartridge should say what the cartridge says it is. Only the FF4 route ever filled that in (its probe
// reads the title at 0x7FC0), so every other SNES cartridge fell back to the driver registry's localized
// title - "CHRONO TRIGGER (V4-CT)" where the cartridge itself prints "CHRONO TRIGGER" - and, worse, the
// unread title could be STALE: `romInfo_` was only assigned on the FF4 path, so after opening an FF4 image
// every later ROM's GAME row kept naming the FF4 cartridge, whose internal title is literally
// "FINAL FANTASY 4" (user report, 2026-11-16).
//
// The SNES internal header's name field is the first 21 bytes of the 0x40-byte header block at
// 0x7FC0 (LoROM) or 0xFFC0 (HiROM), after an optional 512-byte copier header. WHICH offset is the header is
// a measured fact on the image, not a guess: the map-mode byte at +0x15 is one of the values a real header
// uses and the checksum/complement pair at +0x1C/+0x1E must sum to 0xFFFF. Exactly one of the two windows
// satisfies that on every fixture this tree carries; on a headered image the raw offset moves by 512.
#pragma once

#include <cstdint>
#include <span>
#include <string>

namespace akseq::codec::snes {

// The cartridge's internal title, trailing NULs and spaces trimmed, or an EMPTY string when no header
// validates or the name field is not text. Empty is the contract's "this image did not tell us", and the
// callers then keep the localized catalogue title rather than showing bytes as a name.
[[nodiscard]] std::string snesCartridgeTitle(std::span<const std::uint8_t> rom);

}  // namespace akseq::codec::snes
